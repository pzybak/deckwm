#include "tree.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define MIN_PERCENT 0.05

/* ---------- basics ---------- */

static struct con *con_new(enum con_type type)
{
    struct con *c = calloc(1, sizeof *c);
    if (!c)
        abort(); /* the tree can't continue in a half-built state */
    c->type = type;
    c->layout = LAYOUT_SPLITH;
    c->last_split = LAYOUT_SPLITH;
    c->percent = 1.0;
    list_init(&c->children);
    list_init(&c->focus);
    list_init(&c->link);
    list_init(&c->focus_link);
    return c;
}

struct con *con_new_workspace(void)
{
    return con_new(CON_WORKSPACE);
}

struct con *con_new_window(void *client)
{
    struct con *c = con_new(CON_WINDOW);
    c->client = client;
    return c;
}

void con_free_tree(struct con *c)
{
    if (!c)
        return;
    struct con *ch, *tmp;
    list_for_each_safe(ch, tmp, &c->children, link)
        con_free_tree(ch);
    free(c);
}

bool con_is_leaf(const struct con *c)
{
    return c->type == CON_WINDOW;
}

size_t con_child_count(const struct con *c)
{
    return list_length(&c->children);
}

size_t con_window_count(const struct con *c)
{
    if (c->type == CON_WINDOW)
        return 1;
    size_t n = 0;
    const struct con *ch;
    list_for_each(ch, &c->children, link)
        n += con_window_count(ch);
    return n;
}

struct con *con_workspace(struct con *c)
{
    while (c && c->type != CON_WORKSPACE)
        c = c->parent;
    return c;
}

static struct con *focus_top(const struct con *c)
{
    if (list_empty(&c->focus))
        return NULL;
    return container_of(c->focus.next, struct con, focus_link);
}

struct con *con_focused_leaf(struct con *c)
{
    while (c && c->type != CON_WINDOW)
        c = focus_top(c);
    return c;
}

void tree_focus(struct con *c)
{
    for (struct con *x = c; x && x->parent; x = x->parent) {
        list_remove(&x->focus_link);
        list_insert(&x->parent->focus, &x->focus_link);
    }
}

static bool horizontal_layout(enum layout l)
{
    return l == LAYOUT_SPLITH || l == LAYOUT_TABBED;
}

static bool horizontal_dir(enum direction d)
{
    return d == DIR_LEFT || d == DIR_RIGHT;
}

static bool forward_dir(enum direction d)
{
    return d == DIR_RIGHT || d == DIR_DOWN;
}

static struct con *next_sibling(struct con *c)
{
    if (!c->parent || c->link.next == &c->parent->children)
        return NULL;
    return container_of(c->link.next, struct con, link);
}

static struct con *prev_sibling(struct con *c)
{
    if (!c->parent || c->link.prev == &c->parent->children)
        return NULL;
    return container_of(c->link.prev, struct con, link);
}

static struct con *sibling(struct con *c, bool forward)
{
    return forward ? next_sibling(c) : prev_sibling(c);
}

/* Give the remaining children of p shares that sum to 1. */
static void normalize(struct con *p)
{
    double sum = 0;
    size_t n = 0;
    struct con *ch;
    list_for_each(ch, &p->children, link) {
        sum += ch->percent;
        n++;
    }
    list_for_each(ch, &p->children, link)
        ch->percent = sum > 0 ? ch->percent / sum : 1.0 / (double)n;
}

/* Insert child into p after `after` (NULL = at the end, `p` = at the
 * front). The new child gets an equal share; focus order puts it last. */
static void attach(struct con *p, struct con *child, struct con *after)
{
    size_t n = con_child_count(p) + 1;
    double share = 1.0 / (double)n;
    struct con *ch;
    list_for_each(ch, &p->children, link)
        ch->percent *= 1.0 - share;
    child->percent = n == 1 ? 1.0 : share;
    child->parent = p;
    if (after == p)
        list_insert(&p->children, &child->link);
    else if (after)
        list_insert(&after->link, &child->link);
    else
        list_append(&p->children, &child->link);
    list_append(&p->focus, &child->focus_link);
}

static void detach(struct con *c)
{
    struct con *p = c->parent;
    list_remove(&c->link);
    list_remove(&c->focus_link);
    c->parent = NULL;
    if (p)
        normalize(p);
}

/* Put `repl` where `old` is: same parent, position, focus rank, share. */
static void replace(struct con *old, struct con *repl)
{
    repl->parent = old->parent;
    repl->percent = old->percent;
    list_insert(&old->link, &repl->link);
    list_remove(&old->link);
    list_insert(&old->focus_link, &repl->focus_link);
    list_remove(&old->focus_link);
    old->parent = NULL;
}

/* ---------- cleanup ---------- */

static void cleanup_rec(struct con *c)
{
    struct con *ch, *tmp;
    list_for_each_safe(ch, tmp, &c->children, link) {
        if (ch->type != CON_SPLIT)
            continue;
        cleanup_rec(ch);
        size_t n = con_child_count(ch);
        if (n == 0) {
            detach(ch);
            free(ch);
        } else if (n == 1) {
            struct con *only = container_of(ch->children.next, struct con, link);
            list_remove(&only->link);
            list_remove(&only->focus_link);
            list_init(&ch->children);
            list_init(&ch->focus);
            replace(ch, only);
            free(ch);
        }
    }
}

void tree_cleanup(struct con *ws)
{
    cleanup_rec(ws);
    /* A workspace holding only one split container takes over its layout
     * and children. */
    if (con_child_count(ws) != 1)
        return;
    struct con *only = container_of(ws->children.next, struct con, link);
    if (only->type != CON_SPLIT)
        return;
    ws->layout = only->layout;
    ws->last_split = only->last_split;
    list_remove(&only->link);
    list_remove(&only->focus_link);
    /* Move children keeping screen order, then rebuild focus order. */
    while (!list_empty(&only->children)) {
        struct con *g = container_of(only->children.next, struct con, link);
        list_remove(&g->link);
        g->parent = ws;
        list_append(&ws->children, &g->link);
    }
    while (!list_empty(&only->focus)) {
        struct con *g = container_of(only->focus.next, struct con, focus_link);
        list_remove(&g->focus_link);
        list_append(&ws->focus, &g->focus_link);
    }
    free(only);
}

/* ---------- insert / remove ---------- */

void tree_insert_window(struct con *ws, struct con *win)
{
    struct con *focused = con_focused_leaf(ws);
    if (!focused)
        attach(ws, win, NULL);
    else
        attach(focused->parent, win, focused);
    tree_focus(win);
}

struct con *tree_remove_window(struct con *win)
{
    struct con *ws = con_workspace(win);
    detach(win);
    if (!ws)
        return NULL;
    tree_cleanup(ws);
    return con_focused_leaf(ws);
}

/* ---------- layouts ---------- */

void tree_split(struct con *c, enum layout orientation)
{
    if (c->type == CON_WORKSPACE) {
        c->layout = c->last_split = orientation;
        return;
    }
    struct con *p = c->parent;
    if (con_child_count(p) == 1) {
        p->layout = p->last_split = orientation;
        return;
    }
    struct con *n = con_new(CON_SPLIT);
    n->layout = n->last_split = orientation;
    replace(c, n);
    attach(n, c, NULL);
    tree_focus(c);
}

static struct con *layout_target(struct con *c)
{
    return c->type == CON_WORKSPACE ? c : c->parent;
}

void tree_set_layout(struct con *c, enum layout layout)
{
    struct con *t = layout_target(c);
    if (layout == LAYOUT_SPLITH || layout == LAYOUT_SPLITV)
        t->last_split = layout;
    t->layout = layout;
}

void tree_toggle_split(struct con *c)
{
    struct con *t = layout_target(c);
    switch (t->layout) {
    case LAYOUT_SPLITH: t->layout = t->last_split = LAYOUT_SPLITV; break;
    case LAYOUT_SPLITV: t->layout = t->last_split = LAYOUT_SPLITH; break;
    default: t->layout = t->last_split; break;
    }
}

void tree_toggle_all(struct con *c)
{
    struct con *t = layout_target(c);
    switch (t->layout) {
    case LAYOUT_SPLITH: tree_set_layout(c, LAYOUT_SPLITV); break;
    case LAYOUT_SPLITV: tree_set_layout(c, LAYOUT_STACKED); break;
    case LAYOUT_STACKED: tree_set_layout(c, LAYOUT_TABBED); break;
    case LAYOUT_TABBED: tree_set_layout(c, LAYOUT_SPLITH); break;
    }
}

/* ---------- focus / move ---------- */

struct con *tree_neighbor(struct con *c, enum direction dir)
{
    bool horiz = horizontal_dir(dir), fwd = forward_dir(dir);
    for (struct con *x = c; x && x->parent; x = x->parent) {
        struct con *p = x->parent;
        if (horizontal_layout(p->layout) == horiz) {
            struct con *s = sibling(x, fwd);
            if (s)
                return con_is_leaf(s) ? s : con_focused_leaf(s);
        }
    }
    return NULL;
}

static void swap_with_next(struct con *a, struct con *b)
{
    /* a is directly before b: put a after b. */
    list_remove(&a->link);
    list_insert(&b->link, &a->link);
}

bool tree_move(struct con *c, enum direction dir)
{
    if (c->type == CON_WORKSPACE || !c->parent)
        return false;
    struct con *ws = con_workspace(c);
    bool horiz = horizontal_dir(dir), fwd = forward_dir(dir);
    struct con *p = c->parent;

    if (horizontal_layout(p->layout) == horiz) {
        struct con *s = sibling(c, fwd);
        if (s && con_is_leaf(s)) {
            if (fwd)
                swap_with_next(c, s);
            else
                swap_with_next(s, c);
            return true;
        }
        if (s) {
            /* Move into the neighboring container, at its near edge if it
             * runs the same way, otherwise next to its focused child. */
            detach(c);
            if (horizontal_layout(s->layout) == horiz) {
                attach(s, c, fwd ? s : NULL);
            } else {
                struct con *f = focus_top(s);
                attach(s, c, f ? f : NULL);
            }
            tree_cleanup(ws);
            tree_focus(c);
            return true;
        }
    }

    /* Leave the parent: find the nearest ancestor that runs the right way
     * and put c next to the branch that holds it. */
    struct con *branch = p;
    for (struct con *a = p->parent; a; branch = a, a = a->parent) {
        if (horizontal_layout(a->layout) != horiz)
            continue;
        detach(c);
        if (fwd)
            attach(a, c, branch);
        else
            attach(a, c, prev_sibling(branch) ? prev_sibling(branch) : a);
        tree_cleanup(ws);
        tree_focus(c);
        return true;
    }

    /* Reached the workspace. If it runs the same way, c is at the edge. */
    if (horizontal_layout(ws->layout) == horiz)
        return false;
    /* Otherwise re-orient: everything else goes into one container and c
     * goes beside it. */
    detach(c);
    if (!list_empty(&ws->children)) {
        struct con *rest = con_new(CON_SPLIT);
        rest->layout = ws->layout;
        rest->last_split = ws->last_split;
        while (!list_empty(&ws->children)) {
            struct con *g = container_of(ws->children.next, struct con, link);
            list_remove(&g->link);
            g->parent = rest;
            list_append(&rest->children, &g->link);
        }
        while (!list_empty(&ws->focus)) {
            struct con *g = container_of(ws->focus.next, struct con, focus_link);
            list_remove(&g->focus_link);
            list_append(&rest->focus, &g->focus_link);
        }
        rest->parent = ws;
        rest->percent = 1.0;
        list_append(&ws->children, &rest->link);
        list_append(&ws->focus, &rest->focus_link);
    }
    ws->layout = ws->last_split = horiz ? LAYOUT_SPLITH : LAYOUT_SPLITV;
    attach(ws, c, fwd ? NULL : ws);
    tree_cleanup(ws);
    tree_focus(c);
    return true;
}

bool tree_resize(struct con *c, bool horizontal, int ppt)
{
    enum layout want = horizontal ? LAYOUT_SPLITH : LAYOUT_SPLITV;
    struct con *x = c;
    while (x->parent && (x->parent->layout != want || con_child_count(x->parent) < 2))
        x = x->parent;
    if (!x->parent)
        return false;
    struct con *p = x->parent;
    size_t n = con_child_count(p);
    double old = x->percent;
    double max = 1.0 - MIN_PERCENT * (double)(n - 1);
    double nw = old + ppt / 100.0;
    if (nw < MIN_PERCENT)
        nw = MIN_PERCENT;
    if (nw > max)
        nw = max;
    if (fabs(nw - old) < 1e-9)
        return false;
    double rest_old = 1.0 - old, rest_new = 1.0 - nw;
    struct con *ch;
    list_for_each(ch, &p->children, link) {
        if (ch == x)
            continue;
        ch->percent = rest_old > 0 ? ch->percent * rest_new / rest_old
                                   : rest_new / (double)(n - 1);
        if (ch->percent < MIN_PERCENT / 2)
            ch->percent = MIN_PERCENT / 2;
    }
    x->percent = nw;
    normalize(p);
    return true;
}

/* ---------- geometry ---------- */

static struct rect inset(struct rect r, int d)
{
    if (r.w > 2 * d) { r.x += d; r.w -= 2 * d; }
    if (r.h > 2 * d) { r.y += d; r.h -= 2 * d; }
    return r;
}

static void layout_rec(struct con *c, struct rect r, bool visible, int pad,
                       struct rect full, const struct layout_params *p)
{
    c->visible = visible;
    if (c->type == CON_WINDOW) {
        c->rect = c->fullscreen ? full : inset(r, pad);
        return;
    }
    size_t n = con_child_count(c);
    struct con *ch;
    if (c->layout == LAYOUT_TABBED || c->layout == LAYOUT_STACKED) {
        r = inset(r, pad);
        c->rect = r;
        int head = c->layout == LAYOUT_TABBED ? p->tab_height : p->tab_height * (int)n;
        if (head > r.h - 1)
            head = r.h > 1 ? r.h - 1 : 0;
        struct rect inner = { r.x, r.y + head, r.w, r.h - head };
        struct con *top = focus_top(c);
        int i = 0;
        list_for_each(ch, &c->children, link) {
            ch->tab_index = i++;
            ch->tab_count = (int)n;
            layout_rec(ch, inner, visible && ch == top, 0, full, p);
        }
        return;
    }
    c->rect = r;
    bool horiz = c->layout == LAYOUT_SPLITH;
    int total = horiz ? r.w : r.h;
    double cum = 0;
    int start = 0, i = 0;
    list_for_each(ch, &c->children, link) {
        cum += ch->percent;
        int end = (i == (int)n - 1) ? total : (int)lround(cum * total);
        if (end < start)
            end = start;
        struct rect cr = horiz ? (struct rect){ r.x + start, r.y, end - start, r.h }
                               : (struct rect){ r.x, r.y + start, r.w, end - start };
        ch->tab_index = i;
        ch->tab_count = 0;
        layout_rec(ch, cr, visible, pad, full, p);
        start = end;
        i++;
    }
}

void tree_layout(struct con *ws, struct rect area, struct rect full,
                 const struct layout_params *p)
{
    int half = p->gap / 2;
    /* The edge gets the other half so edge spacing equals the gap. */
    struct rect a = inset(area, p->gap - half);
    layout_rec(ws, a, true, half, full, p);
}

/* ---------- names ---------- */

const char *layout_name(enum layout l)
{
    switch (l) {
    case LAYOUT_SPLITH: return "splith";
    case LAYOUT_SPLITV: return "splitv";
    case LAYOUT_TABBED: return "tabbed";
    case LAYOUT_STACKED: return "stacked";
    }
    return "?";
}

bool layout_from_name(const char *s, enum layout *out)
{
    if (!strcmp(s, "splith") || !strcmp(s, "default")) *out = LAYOUT_SPLITH;
    else if (!strcmp(s, "splitv")) *out = LAYOUT_SPLITV;
    else if (!strcmp(s, "tabbed")) *out = LAYOUT_TABBED;
    else if (!strcmp(s, "stacked") || !strcmp(s, "stacking")) *out = LAYOUT_STACKED;
    else return false;
    return true;
}

bool direction_from_name(const char *s, enum direction *out)
{
    if (!strcmp(s, "left")) *out = DIR_LEFT;
    else if (!strcmp(s, "right")) *out = DIR_RIGHT;
    else if (!strcmp(s, "up")) *out = DIR_UP;
    else if (!strcmp(s, "down")) *out = DIR_DOWN;
    else return false;
    return true;
}
