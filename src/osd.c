#include "osd.h"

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

static void text(struct deco *d, const char *s, int x, int baseline, int clip, uint32_t c)
{
    if (!s || !*s || clip <= 0)
        return;
    push_op(d, (struct deco_op){ .type = DOP_TEXT, .color = c, .r = { x, baseline, clip, 0 },
                                 .text = d->strings.len });
    buf_append(&d->strings, s, strlen(s) + 1);
}

/* Room for about 32 characters, the same for every readout. */
static int content_w(const struct osd_metrics *m, deco_measure_fn measure, void *mctx)
{
    return measure(mctx, "00000000000000000000000000000000");
}

static int tag_w(const struct osd_metrics *m, deco_measure_fn measure, void *mctx)
{
    return measure(mctx, "WI-FI") + 2 * m->pad;
}

void osd_size(const struct osd_metrics *m, const struct osd_view *v, deco_measure_fn measure,
              void *mctx, int *w, int *h)
{
    *w = 2 * m->border + tag_w(m, measure, mctx) + 2 * m->pad + content_w(m, measure, mctx);
    *h = 2 * m->border + 2 * m->pad + 2 * m->line + m->pad / 2;
}

void osd_build(struct deco *d, const struct theme *t, const struct osd_metrics *m,
               struct rect r, const struct osd_view *v, deco_measure_fn measure, void *mctx)
{
    d->n = 0;
    buf_clear(&d->strings);
    uint32_t bg = t->bar_bg, fg = t->bar_text, dim = t->bar_label;
    int b = m->border, pad = m->pad;
    rect(d, r.x, r.y, r.w, r.h, t->bar_border);
    rect(d, r.x + b, r.y + b, r.w - 2 * b, r.h - 2 * b, bg);

    /* The tag: a solid block down the left, like a header tag. */
    int tw = tag_w(m, measure, mctx);
    rect(d, r.x + b, r.y + b, tw, r.h - 2 * b, fg);
    int tag_text = measure(mctx, v->tag);
    text(d, v->tag, r.x + b + (tw - tag_text) / 2, r.y + (r.h - m->line) / 2 + m->ascent,
         tw, bg);

    int x = r.x + b + tw + pad, w = r.x + r.w - b - pad - x;
    int y1 = r.y + b + pad, base1 = y1 + m->ascent;
    int y2 = y1 + m->line + pad / 2;

    /* Line 1: what it is, and the value or a badge on the right. */
    int right = 0;
    if (v->badge && *v->badge) {
        int bw = measure(mctx, v->badge) + pad;
        rect(d, x + w - bw, y1, bw, m->line, t->alert);
        text(d, v->badge, x + w - bw + pad / 2, base1, bw, bg);
        right = bw + pad;
    } else if (v->value && *v->value) {
        int vw = measure(mctx, v->value);
        text(d, v->value, x + w - vw, base1, vw + 1, fg);
        right = vw + pad;
    }
    text(d, v->line1, x, base1, w - right, dim);

    if (v->max > 0) {
        /* The meter: one segment per 5%, spread over the width. */
        int n = v->max / OSD_SEGMENT_PERCENT;
        int lit = v->dark ? 0 : (v->level + OSD_SEGMENT_PERCENT / 2) / OSD_SEGMENT_PERCENT;
        int gap = m->line / 8 > 1 ? m->line / 8 : 1;
        int full = 100 / OSD_SEGMENT_PERCENT;
        int pitch = (w + gap - (n > full ? gap : 0)) / n;
        int sw = pitch - gap > 1 ? pitch - gap : 1;
        int mh = m->line - m->line / 4;
        for (int i = 0; i < n; i++) {
            uint32_t c = i < lit ? (i >= full ? t->alert : fg) : dim;
            /* Boost segments sit a little apart from the first 100%. */
            int sx = x + i * pitch + (i >= full ? gap : 0);
            if (sx + sw > x + w)
                break;
            rect(d, sx, y2 + (m->line - mh) / 2, sw, mh, c);
        }
    } else if (v->line2) {
        text(d, v->line2, x, y2 + m->ascent, w, dim);
    }
}
