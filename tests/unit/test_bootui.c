#include "bootui.h"
#include "log.h"
#include "test.h"
#include "theme.h"

#include <stdlib.h>
#include <string.h>

static int measure(void *ctx, const char *s)
{
    (void)ctx;
    int n = 0;
    for (const char *p = s; *p; p++)
        n += ((unsigned char)*p & 0xc0) != 0x80;
    return n * 10;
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
        if (d->ops[i].type == DOP_TEXT && !strcmp(deco_text(d, &d->ops[i]), s))
            return &d->ops[i];
    return NULL;
}

/* A filled rectangle of this color under the point. */
static bool rect_at(const struct deco *d, int x, int y, uint32_t color)
{
    for (size_t i = 0; i < d->n; i++) {
        const struct deco_op *o = &d->ops[i];
        if (o->type == DOP_RECT && o->color == color && x >= o->r.x && y >= o->r.y &&
            x < o->r.x + o->r.w && y < o->r.y + o->r.h && o->r.w > 4 && o->r.h > 4)
            return true;
    }
    return false;
}

TEST(panel)
{
    struct theme *t = theme();
    struct check c[4] = {
        { CHECK_OK, "display", "eDP-1  1920x1080" },
        { CHECK_FAIL, "config", "config:41: unknown directive" },
        { CHECK_WARN, "tools", "no brightnessctl" },
        { CHECK_WAIT, "profile", "1/2" },
    };
    struct boot_view v = { .title = "DECKWM 0.1.0", .checks = c, .n = 4,
                           .foot_left = "up in 1.8 s", .foot_right = "hides in 3 s" };
    struct boot_metrics m = { .pad = 6, .ascent = 14, .line = 18, .border = 1 };
    int w, h;
    bootui_size(&m, &v, measure, NULL, &w, &h);
    CHECK(w > 600);
    struct boot_view more = v;
    more.n = 3;
    int w2, h2;
    bootui_size(&m, &more, measure, NULL, &w2, &h2);
    CHECK_EQ_INT(w2, w); /* fixed width */
    CHECK(h2 < h);

    struct deco d = { 0 };
    bootui_build(&d, t, &m, (struct rect){ 100, 50, w, h }, &v, measure, NULL);
    CHECK(find(&d, "DECKWM 0.1.0"));
    CHECK(find(&d, "eDP-1  1920x1080"));
    CHECK(find(&d, "FAIL"));
    CHECK(find(&d, "WARN"));
    CHECK(find(&d, "OK"));
    CHECK(find(&d, ".."));
    CHECK(find(&d, "up in 1.8 s"));
    CHECK(find(&d, "hides in 3 s"));
    /* FAIL sits on an alert block, OK on none. */
    const struct deco_op *fail = find(&d, "FAIL");
    CHECK(fail && rect_at(&d, fail->r.x + 2, fail->r.y - 2, 0xff00ff));
    const struct deco_op *ok = find(&d, "OK");
    CHECK(ok && !rect_at(&d, ok->r.x + 2, ok->r.y - 2, 0xff00ff));
    /* Rows go down in order. */
    CHECK(find(&d, "config")->r.y > find(&d, "display")->r.y);
    /* Everything stays inside the panel. */
    for (size_t i = 0; i < d.n; i++) {
        const struct deco_op *o = &d.ops[i];
        if (o->type == DOP_RECT)
            CHECK(o->r.x >= 100 && o->r.y >= 50 && o->r.x + o->r.w <= 100 + w &&
                  o->r.y + o->r.h <= 50 + h);
    }
    deco_free(&d);
    theme_free(t);
}

TEST(slot)
{
    struct theme *t = theme();
    struct boot_metrics m = { .pad = 6, .ascent = 14, .line = 18, .border = 2 };
    struct deco d = { 0 };
    struct rect r = { 10, 20, 400, 300 };
    bootui_slot(&d, t, &m, r, "WAITING web 24s", "exec firefox", measure, NULL);
    CHECK(find(&d, "WAITING web 24s"));
    CHECK(find(&d, "exec firefox"));
    size_t dashes = 0;
    for (size_t i = 0; i < d.n; i++) {
        const struct deco_op *o = &d.ops[i];
        if (o->type != DOP_RECT)
            continue;
        dashes++;
        CHECK(o->r.x >= r.x && o->r.y >= r.y && o->r.x + o->r.w <= r.x + r.w &&
              o->r.y + o->r.h <= r.y + r.h);
    }
    CHECK(dashes > 20); /* dashed, not a solid outline */
    /* Text centered. */
    const struct deco_op *l1 = find(&d, "WAITING web 24s");
    CHECK(abs(l1->r.x + 75 - (r.x + r.w / 2)) <= 1);
    deco_free(&d);
    theme_free(t);
}

TEST(log_ring)
{
    log_set_level(LOG_ERROR + 1);
    unsigned w0 = log_count(LOG_WARN);
    for (int i = 0; i < LOG_KEEP + 3; i++)
        log_warn("warning %d", i);
    log_error("bad thing");
    log_info("not kept");
    CHECK_EQ_INT(log_count(LOG_WARN) - w0, LOG_KEEP + 3);
    CHECK_EQ_INT(log_count(LOG_ERROR), 1);
    CHECK_EQ_STR(log_recent(0)->msg, "bad thing");
    CHECK_EQ_STR(log_recent(1)->msg, "warning 18");
    CHECK(log_recent(LOG_KEEP - 1) != NULL);
    CHECK(log_recent(LOG_KEEP) == NULL);
}

int main(void)
{
    RUN(panel);
    RUN(slot);
    RUN(log_ring);
    return test_summary();
}
