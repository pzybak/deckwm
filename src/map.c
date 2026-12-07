#include "map.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------- model ---------- */

struct map_node *map_add_node(struct map_input *in, int gx, int gy)
{
    if (in->nnodes == in->capnodes) {
        int cap = in->capnodes ? in->capnodes * 2 : 16;
        struct map_node *v = realloc(in->nodes, (size_t)cap * sizeof *v);
        if (!v)
            return NULL;
        in->nodes = v;
        in->capnodes = cap;
    }
    struct map_node *n = &in->nodes[in->nnodes++];
    *n = (struct map_node){ .gx = gx, .gy = gy };
    return n;
}

struct map_win *map_add_win(struct map_node *n)
{
    if (n->nw == n->capw) {
        int cap = n->capw ? n->capw * 2 : 8;
        struct map_win *v = realloc(n->w, (size_t)cap * sizeof *v);
        if (!v)
            return NULL;
        n->w = v;
        n->capw = cap;
    }
    struct map_win *w = &n->w[n->nw++];
    *w = (struct map_win){ 0 };
    return w;
}

void map_input_free(struct map_input *in)
{
    for (int i = 0; i < in->nnodes; i++)
        free(in->nodes[i].w);
    free(in->nodes);
    in->nodes = NULL;
    in->nnodes = in->capnodes = 0;
}

static void walk(struct map_node *n, const struct con *c, double x, double y, double w,
                 double h, map_label_fn label, void *ctx)
{
    if (c->type == CON_WINDOW) {
        struct map_win *mw = map_add_win(n);
        if (!mw)
            return;
        *mw = (struct map_win){ .x = x, .y = y, .w = w, .h = h };
        if (c->client)
            label(ctx, c->client, mw->label, sizeof mw->label, &mw->focused);
        return;
    }
    if (list_empty(&c->children))
        return;
    if (c->layout == LAYOUT_TABBED || c->layout == LAYOUT_STACKED) {
        /* One box for the group, named after its visible window. */
        struct map_win *mw = map_add_win(n);
        if (!mw)
            return;
        *mw = (struct map_win){ .x = x, .y = y, .w = w, .h = h,
                                .group = (int)con_window_count(c),
                                .stacked = c->layout == LAYOUT_STACKED };
        const struct con *leaf = con_focused_leaf((struct con *)c);
        if (leaf && leaf->client)
            label(ctx, leaf->client, mw->label, sizeof mw->label, &mw->focused);
        return;
    }
    bool horiz = c->layout == LAYOUT_SPLITH;
    double sum = 0;
    const struct con *ch;
    list_for_each(ch, &c->children, link)
        sum += ch->percent > 0 ? ch->percent : 0;
    size_t count = con_child_count(c);
    double at = 0;
    list_for_each(ch, &c->children, link) {
        double share = sum > 0 ? (ch->percent > 0 ? ch->percent : 0) / sum : 1.0 / (double)count;
        if (horiz)
            walk(n, ch, x + at * w, y, share * w, h, label, ctx);
        else
            walk(n, ch, x, y + at * h, w, share * h, label, ctx);
        at += share;
    }
}

void map_add_tree(struct map_node *n, const struct con *ws, map_label_fn label, void *ctx)
{
    if (ws)
        walk(n, ws, 0, 0, 1, 1, label, ctx);
}

/* ---------- drawing ---------- */

static void push_op(struct deco *d, struct deco_op op)
{
    if (d->n == d->cap) {
        size_t cap = d->cap ? d->cap * 2 : 256;
        struct deco_op *a = realloc(d->ops, cap * sizeof *a);
        if (!a)
            return;
        d->ops = a;
        d->cap = cap;
    }
    d->ops[d->n++] = op;
}

static void rect(struct deco *d, int x, int y, int w, int h, uint32_t c)
{
    if (w > 0 && h > 0 && c != THEME_NONE)
        push_op(d, (struct deco_op){ .type = DOP_RECT, .color = c, .r = { x, y, w, h } });
}

static void frame(struct deco *d, int x, int y, int w, int h, int t, uint32_t c)
{
    if (w <= 2 * t || h <= 2 * t) {
        rect(d, x, y, w, h, c);
        return;
    }
    rect(d, x, y, w, t, c);
    rect(d, x, y + h - t, w, t, c);
    rect(d, x, y + t, t, h - 2 * t, c);
    rect(d, x + w - t, y + t, t, h - 2 * t, c);
}

/* Dashed outline: kept but empty (named or pinned). */
static void dashed(struct deco *d, int x, int y, int w, int h, int t, uint32_t c)
{
    int dash = 4 * t, gap = 3 * t;
    for (int i = 0; i < w; i += dash + gap) {
        int l = i + dash > w ? w - i : dash;
        rect(d, x + i, y, l, t, c);
        rect(d, x + i, y + h - t, l, t, c);
    }
    for (int i = 0; i < h; i += dash + gap) {
        int l = i + dash > h ? h - i : dash;
        rect(d, x, y + i, t, l, c);
        rect(d, x + w - t, y + i, t, l, c);
    }
}

static void text(struct deco *d, const char *s, int x, int baseline, int clip, uint32_t c)
{
    if (!*s || clip <= 0)
        return;
    push_op(d, (struct deco_op){ .type = DOP_TEXT, .color = c, .r = { x, baseline, clip, 0 },
                                 .text = d->strings.len });
    buf_append(&d->strings, s, strlen(s) + 1);
}

/* Where everything goes; shared by drawing and hit-testing. */
struct geom {
    int lh;                     /* text line */
    int head_y, foot_y;         /* header and footer rows (foot_y < 0: none) */
    int gx0, gy0;               /* top-left of the first cell */
    int cw, ch, gap;            /* cell size and the space between */
    int label_x, label_y;       /* column numbers' row, row numbers' column */
    bool numbers;
};

static void geometry(const struct map_metrics *m, struct rect r, const struct map_input *in,
                     deco_measure_fn measure, void *mctx, struct geom *g)
{
    int b = m->border;
    g->lh = m->line + m->pad;
    g->head_y = r.y + b;
    int top = g->head_y + g->lh + b;
    int bottom = r.y + r.h - b;
    g->foot_y = -1;
    if (in->interactive) {
        g->foot_y = bottom - g->lh;
        bottom = g->foot_y - b;
    }
    int cols = in->cols > 0 ? in->cols : 1, rows = in->rows > 0 ? in->rows : 1;
    /* Row and column numbers when there is room for them. */
    int num_w = measure(mctx, "88") + m->pad;
    int left = r.x + b, width = r.w - 2 * b;
    g->numbers = width > 8 * num_w && bottom - top > 6 * g->lh;
    if (g->numbers) {
        g->label_y = top;
        top += m->line;
        g->label_x = left;
        left += num_w;
        width -= num_w;
    }
    int height = bottom - top;
    /* Gaps of one pad; on a crowded grid, a sixth of a cell, at least 1 px. */
    g->gap = m->pad;
    if ((width - (cols + 1) * g->gap) / cols < 4 * g->gap)
        g->gap = width / (cols * 6) > 1 ? width / (cols * 6) : 1;
    int cw = (width - (cols + 1) * g->gap) / cols;
    int ch = (height - (rows + 1) * g->gap) / rows;
    /* Keep the screen's shape. */
    double a = in->aspect > 0 ? in->aspect : 16.0 / 9.0;
    if (cw > ch * a)
        cw = (int)(ch * a);
    else
        ch = (int)(cw / a);
    g->cw = cw > 1 ? cw : 1;
    g->ch = ch > 1 ? ch : 1;
    int used_w = cols * g->cw + (cols + 1) * g->gap;
    int used_h = rows * g->ch + (rows + 1) * g->gap;
    g->gx0 = left + (width - used_w) / 2 + g->gap;
    g->gy0 = top + (height - used_h) / 2 + g->gap;
}

static int cell_x(const struct geom *g, int gx) { return g->gx0 + gx * (g->cw + g->gap); }
static int cell_y(const struct geom *g, int gy) { return g->gy0 + gy * (g->ch + g->gap); }

struct rect map_cell_rect(const struct map_metrics *m, struct rect r,
                          const struct map_input *in, deco_measure_fn measure, void *mctx,
                          int gx, int gy)
{
    struct geom g;
    geometry(m, r, in, measure, mctx, &g);
    return (struct rect){ cell_x(&g, gx), cell_y(&g, gy), g.cw, g.ch };
}

bool map_cell_at(const struct map_metrics *m, struct rect r, const struct map_input *in,
                 deco_measure_fn measure, void *mctx, int x, int y, int *gx, int *gy)
{
    struct geom g;
    geometry(m, r, in, measure, mctx, &g);
    for (int j = 0; j < in->rows; j++)
        for (int i = 0; i < in->cols; i++) {
            int cx = cell_x(&g, i), cy = cell_y(&g, j);
            /* Half the gap counts, so near-misses still land. */
            if (x >= cx - g.gap / 2 && x < cx + g.cw + g.gap / 2 && y >= cy - g.gap / 2 &&
                y < cy + g.ch + g.gap / 2) {
                *gx = i;
                *gy = j;
                return true;
            }
        }
    return false;
}

static const struct map_node *node_at(const struct map_input *in, int gx, int gy)
{
    for (int i = 0; i < in->nnodes; i++)
        if (in->nodes[i].gx == gx && in->nodes[i].gy == gy)
            return &in->nodes[i];
    return NULL;
}

/* One node's cell. inv: drawn inverted (the cursor). */
static void draw_node(struct deco *d, const struct theme *t, const struct map_metrics *m,
                      const struct geom *g, const struct map_node *n, bool inv,
                      deco_measure_fn measure, void *mctx)
{
    int x = cell_x(g, n->gx), y = cell_y(g, n->gy), w = g->cw, h = g->ch;
    int b = m->border;
    uint32_t bg = t->bar_bg, fg = t->bar_text, dim = t->bar_label;
    uint32_t ink = inv ? bg : fg, ink_dim = inv ? bg : dim;
    bool empty = n->nw == 0;
    bool urgent = n->urgent && !inv;
    if (inv)
        rect(d, x, y, w, h, fg);
    else if (urgent && t->urgent.header != THEME_NONE)
        rect(d, x, y, w, h, t->urgent.header);
    uint32_t edge = n->current || inv || urgent ? ink : dim;
    if (empty && !n->current)
        dashed(d, x, y, w, h, b, edge);
    else
        frame(d, x, y, w, h, n->current ? 2 * b : b, edge);

    /* Sizes decide what fits: labels, window boxes, window names. */
    bool labels = h >= m->line + 3 * m->pad && w >= measure(mctx, "8,8 ") + 2 * m->pad;
    bool boxes = h >= 10 * b && w >= 10 * b;
    int top = y + b + 1;
    char tmp[96];
    if (labels) {
        int base = y + m->pad / 2 + m->ascent;
        int lw = w - 2 * m->pad;
        if (n->slot) {
            snprintf(tmp, sizeof tmp, "%d", n->slot);
            int sw = measure(mctx, tmp) + m->pad;
            int sx = x + w - b - sw - 1;
            if (n->pinned) {
                rect(d, sx, y + b + 1, sw, m->line, ink_dim == bg ? bg : (n->current ? fg : dim));
                text(d, tmp, sx + m->pad / 2, base, sw, inv ? fg : bg);
            } else {
                text(d, tmp, sx + m->pad / 2, base, sw, ink_dim);
            }
            lw -= sw + m->pad;
        }
        snprintf(tmp, sizeof tmp, "%d,%d%s%s", n->gx + 1, n->gy + 1, *n->name ? " " : "",
                 n->name);
        text(d, tmp, x + m->pad, base, lw, n->current || inv ? ink : ink_dim);
        top = y + m->line + m->pad / 2 + 1;
    } else if (h >= m->line + 2 * b && w >= measure(mctx, "8,8") + 4 * b) {
        /* Small cells (the map window): the name, else the coordinates. */
        if (*n->name && measure(mctx, n->name) <= w - 4 * b)
            snprintf(tmp, sizeof tmp, "%s", n->name);
        else
            snprintf(tmp, sizeof tmp, "%d,%d", n->gx + 1, n->gy + 1);
        text(d, tmp, x + 2 * b, y + b + m->ascent, w - 4 * b, n->current || inv ? ink : ink_dim);
        top = y + b + m->line;
    }
    /* The node's area below the label, as the screen is laid out. */
    int ax = x + 2 * b, ay = top, aw = w - 4 * b, ah = y + h - 2 * b - top;
    if (boxes && aw > 4 && ah > 4) {
        for (int pass = 0; pass < 2; pass++) {
            for (int i = 0; i < n->nw; i++) {
                const struct map_win *mw = &n->w[i];
                if (mw->floating != (pass == 1))
                    continue;
                int wx = ax + (int)(mw->x * aw), wy = ay + (int)(mw->y * ah);
                int ww = (int)(mw->w * aw) - 1, wh = (int)(mw->h * ah) - 1;
                if (ww < 2 || wh < 2)
                    continue;
                if (mw->floating)
                    rect(d, wx, wy, ww, wh, inv ? fg : bg);
                uint32_t c = mw->focused ? ink : ink_dim;
                frame(d, wx, wy, ww, wh, b, c);
                int ty = wy + b;
                if (mw->group && wh >= m->line + 2 * b && labels) {
                    /* A strip saying how many windows share the box. */
                    snprintf(tmp, sizeof tmp, "%s %d", mw->stacked ? "stack" : "tabs", mw->group);
                    int gw = measure(mctx, tmp) + m->pad;
                    if (gw < ww - 2 * b) {
                        rect(d, wx + b, wy + b, gw, m->line, c);
                        text(d, tmp, wx + b + m->pad / 2, wy + b + m->ascent - 1, gw,
                             inv ? fg : bg);
                        ty += m->line;
                    }
                }
                if (labels && wh - (ty - wy) >= m->line && ww > measure(mctx, "XX")) {
                    text(d, mw->label, wx + b + m->pad / 2, ty + m->ascent, ww - 2 * b - m->pad,
                         c);
                }
            }
        }
    }
    /* Markers along the bottom edge, on a strip of background. */
    const char *mark = NULL;
    uint32_t mark_c = ink;
    if (n->current) {
        mark = "\xe2\x96\xb2 HERE";
    } else if (*n->elsewhere) {
        snprintf(tmp, sizeof tmp, "ON %s", n->elsewhere);
        mark = tmp;
    } else if (n->urgent) {
        mark = "URGENT";
        mark_c = inv ? bg : t->alert;
    } else if (empty) {
        mark = n->pinned ? "empty \xc2\xb7 pinned" : "empty";
        mark_c = ink_dim;
    }
    if (mark && labels && h >= 2 * m->line + 3 * m->pad) {
        int mw = measure(mctx, mark) + m->pad;
        if (mw < w - 4 * b) {
            int mx = x + w - 2 * b - mw, my = y + h - 2 * b - m->line;
            rect(d, mx, my, mw, m->line, inv ? fg : bg);
            text(d, mark, mx + m->pad / 2, my + m->ascent - 1, mw, mark_c);
        }
    }
}

void map_build(struct deco *d, const struct theme *t, const struct map_metrics *m,
               struct rect r, const struct map_input *in, deco_measure_fn measure,
               void *mctx)
{
    d->n = 0;
    buf_clear(&d->strings);
    struct geom g;
    geometry(m, r, in, measure, mctx, &g);
    uint32_t bg = t->bar_bg, fg = t->bar_text, dim = t->bar_label;
    int b = m->border, pad = m->pad;
    int base_off = (g.lh - m->line) / 2 + m->ascent;
    rect(d, r.x, r.y, r.w, r.h, t->bar_border);
    rect(d, r.x + b, r.y + b, r.w - 2 * b, r.h - 2 * b, bg);

    /* Header: MAP block, the grid's size and use, the cursor. */
    char tmp[160];
    int mw = measure(mctx, "MAP") + 2 * pad;
    rect(d, r.x + b, g.head_y, mw, g.lh, fg);
    text(d, "MAP", r.x + b + pad, g.head_y + base_off, mw, bg);
    const char *sep = t->separator;
    snprintf(tmp, sizeof tmp, "grid %dx%d%s%d live node%s%s%d window%s", in->cols, in->rows, sep,
             in->live, in->live == 1 ? "" : "s", sep, in->windows, in->windows == 1 ? "" : "s");
    int right_w = 0;
    char cur[32] = "";
    if (in->cur_gx >= 0) {
        snprintf(cur, sizeof cur, "%d,%d", in->cur_gx + 1, in->cur_gy + 1);
        int lw = measure(mctx, "cursor "), cw = measure(mctx, cur);
        right_w = lw + cw;
        int rx = r.x + r.w - b - pad - right_w;
        text(d, "cursor ", rx, g.head_y + base_off, lw + 1, dim);
        text(d, cur, rx + lw, g.head_y + base_off, cw + 1, fg);
    }
    text(d, tmp, r.x + b + mw + pad, g.head_y + base_off,
         r.w - 2 * b - mw - 3 * pad - right_w, dim);
    rect(d, r.x + b, g.head_y + g.lh, r.w - 2 * b, b, dim);

    /* Column and row numbers. */
    if (g.numbers) {
        for (int i = 0; i < in->cols; i++) {
            snprintf(tmp, sizeof tmp, "%d", i + 1);
            int tw = measure(mctx, tmp);
            text(d, tmp, cell_x(&g, i) + (g.cw - tw) / 2, g.label_y + m->ascent, tw + 1,
                 i == in->cur_gx ? fg : dim);
        }
        for (int j = 0; j < in->rows; j++) {
            snprintf(tmp, sizeof tmp, "%d", j + 1);
            text(d, tmp, g.label_x + pad / 2, cell_y(&g, j) + (g.ch - m->line) / 2 + m->ascent,
                 measure(mctx, tmp) + 1, j == in->cur_gy ? fg : dim);
        }
    }

    /* Spots without a node: a dot, or the cursor's outline. */
    /* Dim like labels: the background grid color is too faint to read. */
    uint32_t dot = dim;
    int ds = b + 1;
    for (int j = 0; j < in->rows; j++)
        for (int i = 0; i < in->cols; i++) {
            if (node_at(in, i, j))
                continue;
            int cx = cell_x(&g, i), cy = cell_y(&g, j);
            if (i == in->cur_gx && j == in->cur_gy) {
                frame(d, cx, cy, g.cw, g.ch, b, fg);
                if (g.ch >= m->line + 2 * pad && g.cw > measure(mctx, "+ new node") + 2 * pad) {
                    text(d, "+ new node", cx + pad, cy + (g.ch - m->line) / 2 + m->ascent,
                         g.cw - 2 * pad, fg);
                }
            } else {
                rect(d, cx + g.cw / 2 - ds / 2, cy + g.ch / 2 - ds / 2, ds, ds, dot);
            }
        }
    for (int k = 0; k < in->nnodes; k++) {
        const struct map_node *n = &in->nodes[k];
        if (n->gx < 0 || n->gy < 0 || n->gx >= in->cols || n->gy >= in->rows)
            continue;
        draw_node(d, t, m, &g, n, n->gx == in->cur_gx && n->gy == in->cur_gy, measure, mctx);
    }

    if (g.foot_y >= 0) {
        rect(d, r.x + b, g.foot_y - b, r.w - 2 * b, b, dim);
        snprintf(tmp, sizeof tmp,
                 "\xe2\x86\x90\xe2\x86\x91\xe2\x86\x92\xe2\x86\x93 move%s\xe2\x86\xb5 jack in%s"
                 "\xe2\x87\xa7\xe2\x86\xb5 carry window%s1-9 key%s^1-9 pin%sn name%sesc",
                 sep, sep, sep, sep, sep, sep);
        text(d, tmp, r.x + b + pad, g.foot_y + base_off, r.w - 2 * b - 2 * pad, dim);
    }
}
