#include "bootui.h"

#include <stdlib.h>
#include <string.h>

static void push_op(struct deco *d, struct deco_op op)
{
    if (d->n == d->cap) {
        size_t cap = d->cap ? d->cap * 2 : 64;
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

static void outline(struct deco *d, int x, int y, int w, int h, int b, uint32_t c)
{
    rect(d, x, y, w, b, c);
    rect(d, x, y + h - b, w, b, c);
    rect(d, x, y + b, b, h - 2 * b, c);
    rect(d, x + w - b, y + b, b, h - 2 * b, c);
}

static void text(struct deco *d, const char *s, int x, int baseline, int clip, uint32_t c)
{
    if (!s || !*s || clip <= 0)
        return;
    push_op(d, (struct deco_op){ .type = DOP_TEXT, .color = c, .r = { x, baseline, clip, 0 },
                                 .text = d->strings.len });
    buf_append(&d->strings, s, strlen(s) + 1);
}

const char *check_tag(enum check_state s)
{
    switch (s) {
    case CHECK_WAIT: return "..";
    case CHECK_OK: return "OK";
    case CHECK_WARN: return "WARN";
    case CHECK_FAIL: return "FAIL";
    case CHECK_NOTE: return "";
    }
    return "";
}

static int tag_w(const struct boot_metrics *m, deco_measure_fn measure, void *mctx)
{
    return measure(mctx, "FAIL") + m->pad;
}

static int label_w(deco_measure_fn measure, void *mctx)
{
    return measure(mctx, "compositor  ");
}

static int row_h(const struct boot_metrics *m)
{
    return m->line + m->line / 4;
}

void bootui_size(const struct boot_metrics *m, const struct boot_view *v,
                 deco_measure_fn measure, void *mctx, int *w, int *h)
{
    int content = measure(mctx, "000000000000000000000000000000000000000000000000000000000000");
    *w = 2 * m->border + 2 * m->pad + tag_w(m, measure, mctx) + m->pad + label_w(measure, mctx) +
         content;
    int head = m->line + m->pad;
    int foot = (v->foot_left || v->foot_right) ? m->pad + m->line : 0;
    *h = 2 * m->border + head + m->pad + (int)v->n * row_h(m) + foot + m->pad;
}

void bootui_build(struct deco *d, const struct theme *t, const struct boot_metrics *m,
                  struct rect r, const struct boot_view *v, deco_measure_fn measure, void *mctx)
{
    d->n = 0;
    buf_clear(&d->strings);
    uint32_t bg = t->bar_bg, fg = t->bar_text, dim = t->bar_label;
    int b = m->border, pad = m->pad;
    rect(d, r.x, r.y, r.w, r.h, t->bar_border);
    rect(d, r.x + b, r.y + b, r.w - 2 * b, r.h - 2 * b, bg);

    /* Header: a solid strip, like a focused window's title. */
    int head = m->line + pad;
    int x0 = r.x + b, inner = r.w - 2 * b;
    rect(d, x0, r.y + b, inner, head, fg);
    text(d, v->title, x0 + pad, r.y + b + pad / 2 + m->ascent, inner - 2 * pad, bg);

    int tw = tag_w(m, measure, mctx), lw = label_w(measure, mctx);
    int tx = x0 + pad, lx = tx + tw + pad, cx = lx + lw;
    int cw = x0 + inner - pad - cx;
    int y = r.y + b + head + pad;
    int rh = row_h(m), th = m->line;
    for (size_t i = 0; i < v->n; i++) {
        const struct check *c = &v->checks[i];
        int ty = y + (rh - th) / 2, base = ty + m->ascent;
        const char *tag = check_tag(c->state);
        int tag_text = measure(mctx, tag);
        int tag_x = tx + (tw - tag_text) / 2;
        /* Only problems stand out: FAIL is a solid alert block, WARN a
         * box, OK and waiting are plain. */
        if (c->state == CHECK_FAIL) {
            rect(d, tx, ty, tw, th, t->alert);
            text(d, tag, tag_x, base, tw, bg);
        } else if (c->state == CHECK_WARN) {
            outline(d, tx, ty, tw, th, b, fg);
            text(d, tag, tag_x, base, tw, fg);
        } else {
            text(d, tag, tag_x, base, tw, c->state == CHECK_OK ? dim : fg);
        }
        text(d, c->label, lx, base, lw - pad, dim);
        text(d, c->text, cx, base, cw, c->state == CHECK_NOTE ? dim : fg);
        y += rh;
    }
    if (v->foot_left || v->foot_right) {
        y += pad / 2;
        rect(d, x0 + pad, y, inner - 2 * pad, b, dim);
        int base = y + pad / 2 + m->ascent;
        int rw = v->foot_right ? measure(mctx, v->foot_right) : 0;
        if (v->foot_right)
            text(d, v->foot_right, x0 + inner - pad - rw, base, rw + 1, dim);
        text(d, v->foot_left, x0 + pad, base, inner - 3 * pad - rw, dim);
    }
}

void bootui_slot(struct deco *d, const struct theme *t, const struct boot_metrics *m,
                 struct rect r, const char *line1, const char *line2,
                 deco_measure_fn measure, void *mctx)
{
    uint32_t c = t->bar_label;
    int b = m->border > 0 ? m->border : 1;
    int dash = m->line / 2 > 2 ? m->line / 2 : 2, gap = dash * 2 / 3 > 1 ? dash * 2 / 3 : 1;
    for (int x = r.x; x < r.x + r.w; x += dash + gap) {
        int w = x + dash > r.x + r.w ? r.x + r.w - x : dash;
        rect(d, x, r.y, w, b, c);
        rect(d, x, r.y + r.h - b, w, b, c);
    }
    for (int y = r.y; y < r.y + r.h; y += dash + gap) {
        int h = y + dash > r.y + r.h ? r.y + r.h - y : dash;
        rect(d, r.x, y, b, h, c);
        rect(d, r.x + r.w - b, y, b, h, c);
    }
    int inner = r.w - 2 * m->pad - 2 * b;
    int y1 = r.y + r.h / 2 - m->line;
    const char *lines[2] = { line1, line2 };
    for (int i = 0; i < 2; i++) {
        if (!lines[i] || !*lines[i])
            continue;
        int w = measure(mctx, lines[i]);
        if (w > inner)
            w = inner;
        text(d, lines[i], r.x + (r.w - w) / 2, y1 + i * (m->line + m->pad / 2) + m->ascent,
             inner, c);
    }
}
