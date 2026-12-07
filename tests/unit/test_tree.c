#include "buf.h"
#include "test.h"
#include "tree.h"

#include <stdio.h>
#include <stdlib.h>

/* Windows carry their name as the client pointer. */
static struct con *win(const char *name)
{
    return con_new_window((void *)name);
}

static void dump_rec(struct buf *b, const struct con *c)
{
    if (c->type == CON_WINDOW) {
        buf_puts(b, (const char *)c->client);
        return;
    }
    const char *l = layout_name(c->layout);
    buf_putc(b, c->type == CON_WORKSPACE ? 'W' : (char)(l[0] - 32));
    if (c->layout == LAYOUT_SPLITH) buf_putc(b, 'h');
    if (c->layout == LAYOUT_SPLITV) buf_putc(b, 'v');
    buf_putc(b, '[');
    const struct con *ch;
    bool first = true;
    list_for_each(ch, &c->children, link) {
        if (!first)
            buf_putc(b, ' ');
        first = false;
        dump_rec(b, ch);
    }
    buf_putc(b, ']');
}

/* Compact tree notation, e.g. "Wh[a Sv[b c]]". Split containers start
 * with S, tabbed with T, stacked with S as well but no h/v suffix. */
static char dumped[512];
static const char *dump(const struct con *ws)
{
    struct buf b = BUF_INIT;
    dump_rec(&b, ws);
    snprintf(dumped, sizeof dumped, "%s", b.data);
    buf_free(&b);
    return dumped;
}

static const char *focused(struct con *ws)
{
    struct con *f = con_focused_leaf(ws);
    return f ? (const char *)f->client : "(none)";
}

static struct con *find(struct con *c, const char *name)
{
    if (c->type == CON_WINDOW)
        return !strcmp(c->client, name) ? c : NULL;
    struct con *ch;
    list_for_each(ch, &c->children, link) {
        struct con *r = find(ch, name);
        if (r)
            return r;
    }
    return NULL;
}

static struct con *ws_with(const char *names)
{
    struct con *ws = con_new_workspace();
    static char storage[16][8];
    static int used;
    for (const char *p = names; *p; p++) {
        snprintf(storage[used % 16], sizeof storage[0], "%c", *p);
        tree_insert_window(ws, win(storage[used % 16]));
        used++;
    }
    return ws;
}

static const struct layout_params P = { .gap = 0, .tab_height = 20 };
static const struct rect AREA = { 0, 0, 1200, 600 };

TEST(insert_after_focused)
{
    struct con *ws = ws_with("abc");
    CHECK_EQ_STR(dump(ws), "Wh[a b c]");
    CHECK_EQ_STR(focused(ws), "c");
    tree_focus(find(ws, "a"));
    tree_insert_window(ws, win("d"));
    CHECK_EQ_STR(dump(ws), "Wh[a d b c]");
    CHECK_EQ_STR(focused(ws), "d");
    con_free_tree(ws);
}

TEST(split_wraps_or_reorients)
{
    struct con *ws = ws_with("a");
    tree_split(find(ws, "a"), LAYOUT_SPLITV);
    CHECK_EQ_STR(dump(ws), "Wv[a]");   /* single child: just re-orient */
    tree_insert_window(ws, win("b"));
    CHECK_EQ_STR(dump(ws), "Wv[a b]");
    tree_split(find(ws, "b"), LAYOUT_SPLITH);
    CHECK_EQ_STR(dump(ws), "Wv[a Sh[b]]");
    tree_insert_window(ws, win("c"));
    CHECK_EQ_STR(dump(ws), "Wv[a Sh[b c]]");
    con_free_tree(ws);
}

TEST(remove_collapses_containers)
{
    struct con *ws = ws_with("ab");
    tree_split(find(ws, "b"), LAYOUT_SPLITV);
    tree_insert_window(ws, win("c"));
    CHECK_EQ_STR(dump(ws), "Wh[a Sv[b c]]");
    struct con *c = find(ws, "c");
    struct con *next = tree_remove_window(c);
    free(c);
    CHECK_EQ_STR(dump(ws), "Wh[a b]");
    CHECK(next && !strcmp(next->client, "b"));
    struct con *a = find(ws, "a");
    tree_remove_window(a);
    free(a);
    struct con *b = find(ws, "b");
    next = tree_remove_window(b);
    free(b);
    CHECK_EQ_STR(dump(ws), "Wh[]");
    CHECK(next == NULL);
    con_free_tree(ws);
}

TEST(workspace_absorbs_lone_container)
{
    struct con *ws = ws_with("ab");
    tree_split(find(ws, "b"), LAYOUT_SPLITV);
    tree_insert_window(ws, win("c"));
    struct con *a = find(ws, "a");
    tree_remove_window(a);
    free(a);
    CHECK_EQ_STR(dump(ws), "Wv[b c]");
    CHECK_EQ_STR(focused(ws), "c");
    con_free_tree(ws);
}

TEST(focus_directions)
{
    /* a | (b over c) */
    struct con *ws = ws_with("ab");
    tree_split(find(ws, "b"), LAYOUT_SPLITV);
    tree_insert_window(ws, win("c"));
    struct con *a = find(ws, "a"), *b = find(ws, "b"), *c = find(ws, "c");
    CHECK(tree_neighbor(c, DIR_UP) == b);
    CHECK(tree_neighbor(b, DIR_DOWN) == c);
    CHECK(tree_neighbor(b, DIR_UP) == NULL);
    CHECK(tree_neighbor(c, DIR_LEFT) == a);
    /* Going right from a lands on the most recently focused of b/c. */
    CHECK(tree_neighbor(a, DIR_RIGHT) == c);
    tree_focus(b);
    CHECK(tree_neighbor(a, DIR_RIGHT) == b);
    CHECK(tree_neighbor(a, DIR_LEFT) == NULL);
    con_free_tree(ws);
}

TEST(move_swaps_and_enters)
{
    struct con *ws = ws_with("abc");
    struct con *a = find(ws, "a");
    CHECK(tree_move(a, DIR_RIGHT));
    CHECK_EQ_STR(dump(ws), "Wh[b a c]");
    CHECK(tree_move(a, DIR_RIGHT));
    CHECK_EQ_STR(dump(ws), "Wh[b c a]");
    CHECK(!tree_move(a, DIR_RIGHT));    /* edge of the node */
    CHECK(tree_move(a, DIR_LEFT));
    CHECK_EQ_STR(dump(ws), "Wh[b a c]");

    /* Moving into a vertical container goes next to its focused child. */
    tree_split(find(ws, "c"), LAYOUT_SPLITV);
    tree_insert_window(ws, win("d"));
    CHECK_EQ_STR(dump(ws), "Wh[b a Sv[c d]]");
    CHECK(tree_move(a, DIR_RIGHT));
    CHECK_EQ_STR(dump(ws), "Wh[b Sv[c d a]]");
    con_free_tree(ws);
}

TEST(move_out_of_container)
{
    struct con *ws = ws_with("ab");
    tree_split(find(ws, "b"), LAYOUT_SPLITV);
    tree_insert_window(ws, win("c"));
    struct con *c = find(ws, "c");
    CHECK(tree_move(c, DIR_RIGHT));
    CHECK_EQ_STR(dump(ws), "Wh[a b c]");
    CHECK_EQ_STR(focused(ws), "c");
    con_free_tree(ws);
}

TEST(move_reorients_workspace)
{
    struct con *ws = ws_with("abc");
    struct con *c = find(ws, "c");
    CHECK(tree_move(c, DIR_UP));
    CHECK_EQ_STR(dump(ws), "Wv[c Sh[a b]]");
    CHECK(!tree_move(c, DIR_UP));
    /* Moving back down enters the row below, as in i3. */
    CHECK(tree_move(c, DIR_DOWN));
    CHECK_EQ_STR(dump(ws), "Wh[a b c]");
    con_free_tree(ws);
}

TEST(geometry_splits)
{
    struct con *ws = ws_with("ab");
    tree_split(find(ws, "b"), LAYOUT_SPLITV);
    tree_insert_window(ws, win("c"));
    tree_layout(ws, AREA, AREA, &P);
    struct con *a = find(ws, "a"), *b = find(ws, "b"), *c = find(ws, "c");
    CHECK(a->rect.x == 0 && a->rect.w == 600 && a->rect.h == 600);
    CHECK(b->rect.x == 600 && b->rect.w == 600 && b->rect.y == 0 && b->rect.h == 300);
    CHECK(c->rect.y == 300 && c->rect.h == 300);
    CHECK(a->visible && b->visible && c->visible);
    con_free_tree(ws);
}

TEST(geometry_gaps_and_rounding)
{
    struct con *ws = ws_with("abc");
    struct layout_params g = { .gap = 8, .tab_height = 20 };
    struct rect area = { 0, 0, 1001, 600 };
    tree_layout(ws, area, area, &g);
    struct con *a = find(ws, "a"), *b = find(ws, "b"), *c = find(ws, "c");
    CHECK_EQ_INT(a->rect.x, 8);
    CHECK_EQ_INT(a->rect.y, 8);
    CHECK_EQ_INT(a->rect.h, 600 - 16);
    /* Gaps between windows equal the edge gap. */
    CHECK_EQ_INT(b->rect.x - (a->rect.x + a->rect.w), 8);
    CHECK_EQ_INT(c->rect.x - (b->rect.x + b->rect.w), 8);
    CHECK_EQ_INT(c->rect.x + c->rect.w, 1001 - 8);
    con_free_tree(ws);
}

TEST(tabbed_shows_focused_only)
{
    struct con *ws = ws_with("abc");
    tree_set_layout(find(ws, "a"), LAYOUT_TABBED);
    tree_focus(find(ws, "b"));
    tree_layout(ws, AREA, AREA, &P);
    struct con *a = find(ws, "a"), *b = find(ws, "b"), *c = find(ws, "c");
    CHECK(!a->visible && b->visible && !c->visible);
    CHECK_EQ_INT(b->rect.y, 20);
    CHECK_EQ_INT(b->rect.h, 580);
    CHECK_EQ_INT(b->tab_index, 1);
    CHECK_EQ_INT(b->tab_count, 3);
    /* Left/right walk the tabs. */
    CHECK(tree_neighbor(b, DIR_RIGHT) == c);
    CHECK(tree_neighbor(b, DIR_UP) == NULL);

    tree_set_layout(a, LAYOUT_STACKED);
    tree_layout(ws, AREA, AREA, &P);
    CHECK_EQ_INT(b->rect.y, 60);
    CHECK(tree_neighbor(b, DIR_DOWN) == c);
    tree_toggle_split(a);   /* back to the last split layout */
    CHECK_EQ_STR(dump(ws), "Wh[a b c]");
    con_free_tree(ws);
}

TEST(toggle_all_cycles)
{
    struct con *ws = ws_with("ab");
    struct con *a = find(ws, "a");
    tree_toggle_all(a);
    CHECK(ws->layout == LAYOUT_SPLITV);
    tree_toggle_all(a);
    CHECK(ws->layout == LAYOUT_STACKED);
    tree_toggle_all(a);
    CHECK(ws->layout == LAYOUT_TABBED);
    tree_toggle_all(a);
    CHECK(ws->layout == LAYOUT_SPLITH);
    con_free_tree(ws);
}

TEST(resize)
{
    struct con *ws = ws_with("ab");
    struct con *a = find(ws, "a"), *b = find(ws, "b");
    CHECK(tree_resize(a, true, 10));
    tree_layout(ws, AREA, AREA, &P);
    CHECK_EQ_INT(a->rect.w, 720);
    CHECK_EQ_INT(b->rect.w, 480);
    CHECK(!tree_resize(a, false, 10));     /* no vertical split to resize */
    for (int i = 0; i < 20; i++)
        tree_resize(a, true, 10);
    tree_layout(ws, AREA, AREA, &P);
    CHECK(b->rect.w >= 50);                /* never squeezed to nothing */
    con_free_tree(ws);
}

TEST(fullscreen_uses_output)
{
    struct con *ws = ws_with("ab");
    struct con *b = find(ws, "b");
    b->fullscreen = true;
    struct rect full = { 0, 0, 1200, 640 };
    struct layout_params g = { .gap = 8, .tab_height = 20 };
    tree_layout(ws, AREA, full, &g);
    CHECK(b->rect.x == 0 && b->rect.y == 0 && b->rect.w == 1200 && b->rect.h == 640);
    con_free_tree(ws);
}

int main(void)
{
    RUN(insert_after_focused);
    RUN(split_wraps_or_reorients);
    RUN(remove_collapses_containers);
    RUN(workspace_absorbs_lone_container);
    RUN(focus_directions);
    RUN(move_swaps_and_enters);
    RUN(move_out_of_container);
    RUN(move_reorients_workspace);
    RUN(geometry_splits);
    RUN(geometry_gaps_and_rounding);
    RUN(tabbed_shows_focused_only);
    RUN(toggle_all_cycles);
    RUN(resize);
    RUN(fullscreen_uses_output);
    return test_summary();
}
