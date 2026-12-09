#include "lockui.h"
#include "raster.h"
#include "test.h"
#include "theme.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

static int measure(void *ctx, const char *s)
{
    (void)ctx;
    int n = 0;
    for (const char *p = s; *p; p++)
        n += ((unsigned char)*p & 0xc0) != 0x80;
    return n * 10;
}

static int measure_big(void *ctx, const char *s)
{
    (void)ctx;
    return (int)strlen(s) * 80;
}

TEST(cells)
{
    /* Every change gives a different pattern of 2-6 cells: the count
     * says nothing about the password. */
    unsigned c = 0;
    uint32_t r = 12345;
    for (int i = 0; i < 200; i++) {
        unsigned n = lock_cells_next(c, r);
        CHECK(n != c);
        int bits = __builtin_popcount(n);
        CHECK(bits >= 2 && bits <= 6);
        CHECK(n < (1u << LOCK_CELLS));
        c = n;
        r = r * 1103515245u + 12345u;
    }
}

static struct theme *theme(void)
{
    char *errs[4];
    size_t nerr;
    return theme_parse("color background #000000\ncolor bar.background #000000\n"
                       "color bar.text #00ff00\ncolor bar.label #008800\n"
                       "color bar.border #00ff00\ncolor alert #ff00ff\n", "t", errs, 4, &nerr);
}

static const struct deco_op *find(const struct deco *d, const char *s)
{
    for (size_t i = 0; i < d->n; i++)
        if (d->ops[i].type == DOP_TEXT && strstr(deco_text(d, &d->ops[i]), s))
            return &d->ops[i];
    return NULL;
}

TEST(prompt)
{
    setenv("TZ", "UTC0", 1); /* now = 60 is Thursday January 01 */
    tzset();
    struct theme *t = theme();
    struct lock_metrics m = { .pad = 6, .border = 1, .ascent = 12, .line = 16,
                              .big_ascent = 120, .big_line = 160 };
    struct lock_view v = { .prompt = true, .user = "case", .now = 60, .status = "BAT 74%",
                           .layout = "us", .label = "password", .caps = true, .empty = false,
                           .cells = 0x2d, .failures = 2, .last_failure = 30 };
    struct deco s = { 0 }, b = { 0 };
    struct rect r = { 0, 0, 1920, 1080 };
    lock_build(&s, &b, t, &m, r, &v, measure, NULL, measure_big, NULL);
    /* Top line: LOCKED alone, no lock time or user@host; no key hints. */
    const struct deco_op *locked = find(&s, "LOCKED");
    CHECK(locked != NULL);
    for (size_t i = 0; i < s.n; i++)
        if (s.ops[i].type == DOP_TEXT && locked && s.ops[i].r.y == locked->r.y &&
            &s.ops[i] != locked)
            CHECK(!strcmp(deco_text(&s, &s.ops[i]), "BAT 74%"));
    CHECK(find(&s, "case") != NULL); /* the user block on the box */
    CHECK(find(&s, "THURSDAY JANUARY 01") != NULL);
    for (size_t i = 0; i < s.n; i++)
        if (s.ops[i].type == DOP_TEXT)
            CHECK(!strstr(deco_text(&s, &s.ops[i]), "layout") &&
                  !strstr(deco_text(&s, &s.ops[i]), "esc"));
    CHECK(find(&s, "BAT 74%") != NULL);
    CHECK(find(&s, "CAPS LOCK") != NULL);
    CHECK(find(&s, "2 failed tries") != NULL);
    CHECK(find(&s, "us") != NULL);
    CHECK(b.n == 1); /* the clock */
    /* Lit cells match the pattern, unlit the rest. */
    int lit = 0, unlit = 0;
    for (size_t i = 0; i < s.n; i++)
        if (s.ops[i].type == DOP_RECT && s.ops[i].r.w == 12 && s.ops[i].r.h == 12)
            s.ops[i].color == t->bar_text ? lit++ : unlit++;
    CHECK_EQ_INT(lit, 4);
    CHECK_EQ_INT(unlit, 4);
    /* Line 4 never overlaps: texts on the same baseline don't cross. */
    for (size_t i = 0; i < s.n; i++)
        for (size_t j = i + 1; j < s.n; j++) {
            const struct deco_op *a = &s.ops[i], *c = &s.ops[j];
            if (a->type != DOP_TEXT || c->type != DOP_TEXT || a->r.y != c->r.y)
                continue;
            int ae = a->r.x + measure(NULL, deco_text(&s, a));
            int ce = c->r.x + measure(NULL, deco_text(&s, c));
            CHECK(ae <= c->r.x || ce <= a->r.x);
        }
    /* A wrong password: an alert block and border. */
    v.caps = false;
    v.message = "wrong password";
    v.error = true;
    lock_build(&s, &b, t, &m, r, &v, measure, NULL, measure_big, NULL);
    const struct deco_op *msg = find(&s, "wrong password");
    CHECK(msg && msg->color == t->bar_bg);
    CHECK(find(&s, "CAPS LOCK") == NULL);
    /* The idle screen: no user, LOCKED and the status only. */
    v.prompt = false;
    lock_build(&s, &b, t, &m, r, &v, measure, NULL, measure_big, NULL);
    CHECK(find(&s, "case") == NULL);
    CHECK(find(&s, "LOCKED") != NULL);
    CHECK(find(&s, "any key") == NULL);
    CHECK(find(&s, "BAT 74%") != NULL);
    deco_free(&s);
    deco_free(&b);
    theme_free(t);
}

TEST(raster)
{
    struct image img;
    CHECK(image_init(&img, 40, 20));
    image_fill(&img, 0x808080);
    struct deco d = { 0 };
    d.ops = calloc(2, sizeof *d.ops);
    d.cap = 2;
    d.ops[d.n++] = (struct deco_op){ .type = DOP_RECT, .color = 0xff0000, .r = { 5, 5, 10, 5 } };
    d.ops[d.n++] = (struct deco_op){ .type = DOP_TRI, .color = 0x00ff00,
                                     .pts = { 20, 0, 39, 0, 39, 19 } };
    raster_ops(&img, &d, NULL, 0, 0);
    CHECK_EQ_INT(img.px[6 * 40 + 6], 0xff0000);
    CHECK_EQ_INT(img.px[1 * 40 + 38], 0x00ff00);
    CHECK_EQ_INT(img.px[18 * 40 + 21], 0x808080);
    /* Scanlines darken rows in a pattern; vignette the corners. */
    struct fx_params p = { .scan_dark = 0.3f, .scan_period = 4, .vignette = 0.5f };
    image_fill(&img, 0x808080);
    raster_effects(&img, &p);
    uint32_t mid0 = img.px[10 * 40 + 20], mid2 = img.px[12 * 40 + 20];
    CHECK(mid0 != mid2);
    CHECK((img.px[0] & 0xff) < (img.px[8 * 40 + 20] & 0xff));
    deco_free(&d);
    image_free(&img);
}

TEST(state_file)
{
    char dir[] = "/tmp/deckwm-lockui-XXXXXX";
    CHECK(mkdtemp(dir));
    setenv("XDG_RUNTIME_DIR", dir, 1);
    struct lock_state s = { .since = 100, .failures = 3, .last_failure = 150, .missed = 2 }, r;
    CHECK(lock_state_write(&s));
    CHECK(lock_state_read(&r));
    CHECK(r.since == 100 && r.failures == 3 && r.last_failure == 150 && r.missed == 2);
    char cmd[256];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir);
    CHECK(system(cmd) == 0);
    CHECK(!lock_state_read(&r));
}

int main(void)
{
    RUN(cells);
    RUN(prompt);
    RUN(raster);
    RUN(state_file);
    return test_summary();
}
