#include "map.h"
#include "test.h"
#include "theme.h"
#include "tree.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static int measure(void *ctx, const char *s)
{
    (void)ctx;
    return (int)strlen(s) * 8;
}

static void label(void *ctx, const void *client, char *out, size_t len, bool *focused)
{
    (void)ctx;
    snprintf(out, len, "%s", (const char *)client);
    *focused = !strcmp(client, "B");
}

static bool near(double a, double b)
{
    return fabs(a - b) < 1e-6;
}

TEST(tree_drawing)
{
    /* A | (B over [C D tabbed]) */
    struct con *ws = con_new_workspace();
    struct con *a = con_new_window("A"), *b = con_new_window("B");
    tree_insert_window(ws, a);
    tree_insert_window(ws, b);
    tree_split(b, LAYOUT_SPLITV);
    struct con *c = con_new_window("C");
    tree_insert_window(ws, c);
    tree_split(c, LAYOUT_SPLITH);
    struct con *dd = con_new_window("D");
    tree_insert_window(ws, dd);
    tree_set_layout(dd, LAYOUT_TABBED);
    struct map_input in = { 0 };
    struct map_node *n = map_add_node(&in, 3, 2);
    map_add_tree(n, ws, label, NULL);
    CHECK_EQ_INT(n->nw, 3);
    CHECK_EQ_STR(n->w[0].label, "A");
    CHECK(near(n->w[0].x, 0) && near(n->w[0].w, 0.5) && near(n->w[0].h, 1));
    CHECK_EQ_STR(n->w[1].label, "B");
    CHECK(n->w[1].focused);
    CHECK(near(n->w[1].x, 0.5) && near(n->w[1].y, 0) && near(n->w[1].h, 0.5));
    /* The tabbed pair is one box named after its visible window. */
    CHECK_EQ_INT(n->w[2].group, 2);
    CHECK(!n->w[2].stacked);
    CHECK_EQ_STR(n->w[2].label, "D");
    CHECK(near(n->w[2].y, 0.5) && near(n->w[2].w, 0.5));
    con_free_tree(ws);
    map_input_free(&in);
}

static struct theme *theme(void)
{
    char *errs[4];
    size_t nerr;
    return theme_parse("color bar.background #000000\ncolor bar.text #00ff00\n"
                       "color bar.label #008800\ncolor bar.border #00ff00\n"
                       "color alert #ff00ff\ncolor urgent.header #003300\n",
                       "t", errs, 4, &nerr);
}

static bool has_text(const struct deco *d, const char *s)
{
    for (size_t i = 0; i < d->n; i++)
        if (d->ops[i].type == DOP_TEXT && !strcmp(deco_text(d, &d->ops[i]), s))
            return true;
    return false;
}

TEST(drawing)
{
    struct theme *t = theme();
    CHECK(t);
    struct map_input in = { .cols = 8, .rows = 6, .cur_gx = 4, .cur_gy = 2,
                            .aspect = 16.0 / 9, .interactive = true };
    struct map_node *here = map_add_node(&in, 3, 2);
    here->current = true;
    snprintf(here->name, sizeof here->name, "comms");
    here->slot = 1;
    struct map_win *w = map_add_win(here);
    *w = (struct map_win){ .x = 0, .y = 0, .w = 1, .h = 1, .focused = true };
    snprintf(w->label, sizeof w->label, "XTERM ~/src");
    struct map_node *cur = map_add_node(&in, 4, 2);
    snprintf(cur->elsewhere, sizeof cur->elsewhere, "HDMI-1");
    w = map_add_win(cur);
    *w = (struct map_win){ .x = 0, .y = 0, .w = 1, .h = 1 };
    struct map_node *kept = map_add_node(&in, 4, 0);
    kept->pinned = true;
    kept->slot = 9;
    struct map_node *urg = map_add_node(&in, 6, 2);
    urg->urgent = true;
    w = map_add_win(urg);
    *w = (struct map_win){ .x = 0, .y = 0, .w = 1, .h = 1 };
    in.live = 3;
    in.windows = 3;
    in.uppercase_class = false;
    struct map_metrics m = { .pad = 4, .ascent = 10, .line = 14, .border = 1 };
    struct rect r = { 0, 30, 1920, 1050 };
    struct deco d = { 0 };
    map_build(&d, t, &m, r, &in, measure, NULL);
    CHECK(has_text(&d, "MAP"));
    CHECK(has_text(&d, "5,3"));         /* cursor in the header */
    CHECK(has_text(&d, "4,3 comms"));
    CHECK(has_text(&d, "\xe2\x96\xb2 HERE"));
    CHECK(has_text(&d, "ON HDMI-1"));
    CHECK(has_text(&d, "URGENT"));
    CHECK(has_text(&d, "empty \xc2\xb7 pinned"));
    CHECK(has_text(&d, "XTERM ~/src"));
    /* Everything stays inside the panel. */
    for (size_t i = 0; i < d.n; i++) {
        const struct deco_op *op = &d.ops[i];
        CHECK(op->r.x >= r.x && op->r.y >= r.y - 20);
        if (op->type == DOP_RECT)
            CHECK(op->r.x + op->r.w <= r.x + r.w && op->r.y + op->r.h <= r.y + r.h);
    }
    /* Cells keep the 16:9 shape, and hit-testing finds them. */
    int gx = -1, gy = -1;
    int cells = 0;
    for (size_t i = 0; i < d.n; i++)
        if (d.ops[i].type == DOP_RECT && d.ops[i].color == t->bar_text && d.ops[i].r.w > 100 &&
            d.ops[i].r.h > 50)
            cells++;
    CHECK(cells >= 1); /* the inverted cursor cell */
    for (size_t i = 0; i < d.n; i++) {
        const struct deco_op *op = &d.ops[i];
        if (op->type == DOP_RECT && op->color == t->bar_text && op->r.w > 100 &&
            op->r.h > 50 && op->r.w < r.w / 4) {
            CHECK(abs(op->r.w * 9 - op->r.h * 16) <= 16 * 2);
            CHECK(map_cell_at(&m, r, &in, measure, NULL, op->r.x + 5, op->r.y + 5, &gx, &gy));
            CHECK_EQ_INT(gx, 4);
            CHECK_EQ_INT(gy, 2);
            break;
        }
    }
    CHECK(!map_cell_at(&m, r, &in, measure, NULL, 1, 31, &gx, &gy));

    /* A cap too big to fit still draws: the cells shrink, labels go. */
    in.cols = 60;
    in.rows = 40;
    map_build(&d, t, &m, r, &in, measure, NULL);
    CHECK(!has_text(&d, "4,3 comms"));
    for (size_t i = 0; i < d.n; i++)
        if (d.ops[i].type == DOP_RECT)
            CHECK(d.ops[i].r.x + d.ops[i].r.w <= r.x + r.w);
    /* The passive window has no cursor and no key line. */
    in.cols = 8;
    in.rows = 6;
    in.interactive = false;
    in.cur_gx = in.cur_gy = -1;
    map_build(&d, t, &m, (struct rect){ 0, 0, 480, 270 }, &in, measure, NULL);
    for (size_t i = 0; i < d.n; i++)
        if (d.ops[i].type == DOP_TEXT)
            CHECK(strstr(deco_text(&d, &d.ops[i]), "jack in") == NULL);
    /* Small cells (a map window at T490 sizes) still say which node. */
    struct map_metrics big = { .pad = 10, .ascent = 18, .line = 24, .border = 2 };
    map_build(&d, t, &big, (struct rect){ 0, 0, 935, 429 }, &in, measure, NULL);
    CHECK(has_text(&d, "comms"));
    CHECK(has_text(&d, "5,3"));
    deco_free(&d);
    map_input_free(&in);
    theme_free(t);
}

int main(void)
{
    RUN(tree_drawing);
    RUN(drawing);
    return test_summary();
}
