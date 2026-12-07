#include "config.h"
#include "osd.h"
#include "test.h"
#include "theme.h"

#include <string.h>

static int measure(void *ctx, const char *s)
{
    (void)ctx;
    return (int)strlen(s) * 8;
}

static struct theme *theme(void)
{
    char *errs[4];
    size_t nerr;
    return theme_parse("color bar.background #000000\ncolor bar.text #00ff00\n"
                       "color bar.label #008800\ncolor bar.border #00ff00\n"
                       "color alert #ff00ff\n", "t", errs, 4, &nerr);
}

/* Meter segments: small rects on the second line. */
static void count(const struct deco *d, const struct theme *t, int y_min, int *lit, int *unlit,
                  int *boost)
{
    *lit = *unlit = *boost = 0;
    for (size_t i = 0; i < d->n; i++) {
        const struct deco_op *op = &d->ops[i];
        if (op->type != DOP_RECT || op->r.y < y_min || op->r.w > 40)
            continue;
        if (op->color == t->bar_text) (*lit)++;
        else if (op->color == t->bar_label) (*unlit)++;
        else if (op->color == t->alert) (*boost)++;
    }
}

static bool has(const struct deco *d, const char *s, uint32_t color)
{
    for (size_t i = 0; i < d->n; i++)
        if (d->ops[i].type == DOP_TEXT && !strcmp(deco_text(d, &d->ops[i]), s) &&
            d->ops[i].color == color)
            return true;
    return false;
}

TEST(meter)
{
    struct theme *t = theme();
    struct osd_metrics m = { .pad = 6, .ascent = 12, .line = 16, .border = 1 };
    struct osd_view v = { .tag = "VOL", .line1 = "SPEAKERS | Built-in", .value = "70%",
                          .max = 150, .level = 70 };
    int w, h;
    osd_size(&m, &v, measure, NULL, &w, &h);
    struct deco d = { 0 };
    struct rect r = { 100, 800, w, h };
    osd_build(&d, t, &m, r, &v, measure, NULL);
    int lit, unlit, boost;
    int y2 = r.y + 1 + 6 + 16;
    count(&d, t, y2, &lit, &unlit, &boost);
    /* 5% per segment: 14 lit of 30. */
    CHECK_EQ_INT(lit, 14);
    CHECK_EQ_INT(unlit, 16);
    CHECK_EQ_INT(boost, 0);
    CHECK(has(&d, "VOL", t->bar_bg));
    CHECK(has(&d, "70%", t->bar_text));
    CHECK(has(&d, "SPEAKERS | Built-in", t->bar_label));
    /* Boosted: segments past 100% in the alert color. */
    v.level = 125;
    v.value = "125%";
    osd_build(&d, t, &m, r, &v, measure, NULL);
    count(&d, t, y2, &lit, &unlit, &boost);
    CHECK_EQ_INT(lit, 20);
    CHECK_EQ_INT(boost, 5);
    CHECK_EQ_INT(unlit, 5);
    /* Muted: all dark, a badge instead of the value. */
    v.dark = true;
    v.badge = "MUTED";
    osd_build(&d, t, &m, r, &v, measure, NULL);
    count(&d, t, y2, &lit, &unlit, &boost);
    CHECK_EQ_INT(lit, 0);
    CHECK_EQ_INT(unlit, 30);
    CHECK(has(&d, "MUTED", t->bar_bg));
    CHECK(!has(&d, "125%", t->bar_text));
    /* Brightness: 20 segments over the same width; the size never changes. */
    struct osd_view b = { .tag = "BRT", .line1 = "PANEL", .value = "40%", .max = 100,
                          .level = 40 };
    int w2, h2;
    osd_size(&m, &b, measure, NULL, &w2, &h2);
    CHECK(w2 == w && h2 == h);
    osd_build(&d, t, &m, r, &b, measure, NULL);
    count(&d, t, y2, &lit, &unlit, &boost);
    CHECK_EQ_INT(lit, 8);
    CHECK_EQ_INT(unlit, 12);
    /* No meter: the second line is text. Nothing leaves the box. */
    struct osd_view mic = { .tag = "MIC", .line1 = "Built-in Mic", .badge = "MIC OFF",
                            .line2 = "apps can't hear you" };
    osd_build(&d, t, &m, r, &mic, measure, NULL);
    CHECK(has(&d, "apps can't hear you", t->bar_label));
    for (size_t i = 0; i < d.n; i++) {
        const struct deco_op *op = &d.ops[i];
        if (op->type == DOP_RECT)
            CHECK(op->r.x >= r.x && op->r.x + op->r.w <= r.x + r.w && op->r.y >= r.y &&
                  op->r.y + op->r.h <= r.y + r.h);
        else
            CHECK(op->r.x + measure(NULL, deco_text(&d, op)) <= r.x + r.w);
    }
    deco_free(&d);
    theme_free(t);
}

TEST(config_directives)
{
    struct config *c = config_load_string("", "t");
    CHECK_EQ_INT(c->osd_position, OSD_BOTTOM);
    CHECK_EQ_INT(c->osd_timeout_ms, 1500);
    config_free(c);
    c = config_load_string("osd position top\nosd timeout 800\n", "t");
    CHECK_EQ_INT(c->osd_position, OSD_TOP);
    CHECK_EQ_INT(c->osd_timeout_ms, 800);
    CHECK_EQ_INT(c->nerrors, 0);
    config_free(c);
    c = config_load_string("osd position left\nosd timeout 50\nosd size 3\n", "t");
    CHECK_EQ_INT(c->nerrors, 3);
    config_free(c);
}

int main(void)
{
    RUN(meter);
    RUN(config_directives);
    return test_summary();
}
