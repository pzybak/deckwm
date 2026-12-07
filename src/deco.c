#include "deco.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static struct deco_op *push(struct deco *d)
{
    if (d->n == d->cap) {
        size_t cap = d->cap ? d->cap * 2 : 32;
        struct deco_op *a = realloc(d->ops, cap * sizeof *a);
        if (!a)
            return NULL;
        d->ops = a;
        d->cap = cap;
    }
    struct deco_op *op = &d->ops[d->n++];
    memset(op, 0, sizeof *op);
    return op;
}

static void rect(struct deco *d, int x, int y, int w, int h, uint32_t color)
{
    if (w <= 0 || h <= 0 || color == THEME_NONE)
        return;
    struct deco_op *op = push(d);
    if (op)
        *op = (struct deco_op){ .type = DOP_RECT, .color = color, .r = { x, y, w, h } };
}

static void tri(struct deco *d, int x0, int y0, int x1, int y1, int x2, int y2, uint32_t color)
{
    if (color == THEME_NONE)
        return;
    struct deco_op *op = push(d);
    if (op)
        *op = (struct deco_op){ .type = DOP_TRI, .color = color,
                                .pts = { x0, y0, x1, y1, x2, y2 } };
}

static void quad(struct deco *d, int x0, int y0, int x1, int y1, int x2, int y2, int x3,
                 int y3, uint32_t color)
{
    tri(d, x0, y0, x1, y1, x2, y2, color);
    tri(d, x0, y0, x2, y2, x3, y3, color);
}

static void text(struct deco *d, const char *s, int x, int baseline, int clip_w, uint32_t color)
{
    if (!*s || clip_w <= 0)
        return;
    struct deco_op *op = push(d);
    if (!op)
        return;
    op->type = DOP_TEXT;
    op->color = color;
    op->r = (struct rect){ x, baseline, clip_w, 0 };
    op->text = d->strings.len;
    buf_append(&d->strings, s, strlen(s) + 1);
}

const char *deco_text(const struct deco *d, const struct deco_op *op)
{
    return d->strings.data + op->text;
}

void deco_free(struct deco *d)
{
    free(d->ops);
    buf_free(&d->strings);
    memset(d, 0, sizeof *d);
}

bool deco_field_text(const struct theme *t, enum field f, const struct deco_input *in,
                     char *out, size_t len)
{
    const struct proc_stats *s = in->stats;
    bool have = s && s->valid;
    char tmp[32];
    *out = '\0';
    switch (f) {
    case F_TAG:
        snprintf(out, len, "%02d", in->tag);
        return false;
    case F_CLASS: {
        snprintf(out, len, "%s", in->class ? in->class : "");
        if (t->uppercase_class)
            for (char *p = out; *p; p++)
                *p = (char)toupper((unsigned char)*p);
        return false;
    }
    case F_TITLE:
        snprintf(out, len, "%s", in->title ? in->title : "");
        return false;
    case F_PID:
        if (in->pid > 0)
            snprintf(out, len, "PID %d", (int)in->pid);
        return false;
    case F_CPU:
        if (!have)
            return false;
        snprintf(out, len, "CPU %.1f%%", s->cpu);
        return s->cpu >= t->alert_cpu;
    case F_MEM:
        if (!s || !s->have_last)
            return false;
        procstat_fmt_kb(tmp, sizeof tmp, (double)s->rss_kb);
        snprintf(out, len, "MEM %s", tmp);
        return (double)s->rss_kb / 1024.0 >= t->alert_mem_mb;
    case F_IO:
        if (!have || s->io_kbs < 0)
            return false;
        procstat_fmt_kb(tmp, sizeof tmp, s->io_kbs);
        snprintf(out, len, "IO %s/s", tmp);
        return s->io_kbs >= t->alert_io_kbs;
    case F_SIZE:
        if (in->cols > 0 && in->rows > 0)
            snprintf(out, len, "%d\xc3\x97%d", in->cols, in->rows);
        else
            snprintf(out, len, "%d\xc3\x97%d", in->client_w, in->client_h);
        return false;
    case F_COUNT:
        break;
    }
    return false;
}

/* A run of fields joined by the separator; alerting fields are drawn
 * separately so they can be highlighted. */
struct piece {
    char text[256];
    int alert;      /* 0 plain, 1 past its alert threshold, 2 joins as a title */
    enum field field;
};

static int collect(const struct theme *t, const struct field_list *fl,
                   const struct deco_input *in, struct piece *out, int max, bool left)
{
    int n = 0;
    for (int i = 0; i < fl->n && n < max; i++) {
        char v[256];
        bool alert = deco_field_text(t, fl->f[i], in, v, sizeof v);
        if (!*v)
            continue;
        out[n].alert = alert ? 1 : 0;
        out[n].field = fl->f[i];
        snprintf(out[n].text, sizeof out[n].text, "%s", v);
        /* class and title read as one name, joined by the title separator */
        if (left && n > 0 && fl->f[i] == F_TITLE && i > 0 && fl->f[i - 1] == F_CLASS)
            out[n].alert = 2; /* marker: join with title separator */
        n++;
    }
    return n;
}

static int draw_pieces(struct deco *d, const struct theme *t, struct piece *p, int n,
                       int x, int baseline, int clip_w, uint32_t fg, uint32_t bg_for_alert,
                       int box_y, int box_h, deco_measure_fn measure, void *mctx)
{
    bool inverted_alerts = t->alert == fg;
    int start = x;
    for (int i = 0; i < n; i++) {
        if (i > 0) {
            const char *sep = p[i].alert == 2 ? t->title_separator : t->separator;
            int remaining = clip_w - (x - start);
            text(d, sep, x, baseline, remaining, fg);
            x += measure(mctx, sep);
        }
        int remaining = clip_w - (x - start);
        if (remaining <= 0)
            break;
        bool alert = p[i].alert == 1;
        int w = measure(mctx, p[i].text);
        if (alert && inverted_alerts) {
            rect(d, x - 2, box_y, (w + 4 < remaining ? w + 4 : remaining), box_h, t->alert);
            text(d, p[i].text, x, baseline, remaining, bg_for_alert);
        } else {
            text(d, p[i].text, x, baseline, remaining, alert ? t->alert : fg);
        }
        x += w;
    }
    return x - start;
}

void deco_build(struct deco *d, const struct theme *t, const struct deco_metrics_px *m,
                const struct deco_input *in, deco_measure_fn measure, void *mctx)
{
    d->n = 0;
    buf_clear(&d->strings);
    const struct state_colors *st = in->urgent ? &t->urgent
                                  : in->focused ? &t->focused : &t->unfocused;
    struct rect f = in->frame;
    int b = m->border, h = m->header;
    bool chamfer = t->shape == FRAME_CHAMFER && m->chamfer > 0;
    int c = chamfer ? m->chamfer : 0;

    /* Header fill (inside the border). */
    if (st->header != THEME_NONE)
        rect(d, f.x, f.y, f.w, h, st->header);
    /* Outline and the rule under the header. */
    rect(d, f.x, f.y, f.w, b, st->border);
    rect(d, f.x, f.y + f.h - b, f.w, b, st->border);
    rect(d, f.x, f.y, b, f.h, st->border);
    rect(d, f.x + f.w - b, f.y, b, f.h, st->border);
    rect(d, f.x, f.y + h - b, f.w, b, st->border);

    /* Fields: work out alerts first so the corner notch can show them. */
    struct piece left[THEME_MAX_FIELDS], right[THEME_MAX_FIELDS], foot[THEME_MAX_FIELDS];
    int nl = collect(t, &t->header_left, in, left, THEME_MAX_FIELDS, true);
    int nr = collect(t, &t->header_right, in, right, THEME_MAX_FIELDS, false);
    int nf = collect(t, &t->footer_right, in, foot, THEME_MAX_FIELDS, false);
    bool any_alert = false;
    for (int i = 0; i < nr; i++)
        any_alert = any_alert || right[i].alert == 1;
    for (int i = 0; i < nf; i++)
        any_alert = any_alert || foot[i].alert == 1;

    int baseline = f.y + (h - b) / 2 + m->ascent / 2 + 1;
    uint32_t hdr_bg = st->header != THEME_NONE ? st->header : t->background;
    int x = f.x + b + m->pad + c;

    /* Tag: an inverted block, or plain text joined with the rest. */
    if (nl > 0 && t->header_left.n > 0 && t->header_left.f[0] == F_TAG && t->tag == TAG_INVERTED) {
        int tw = measure(mctx, left[0].text) + 2 * m->pad;
        rect(d, f.x, f.y, tw, h - b, st->tag);
        text(d, left[0].text, f.x + m->pad, baseline, tw, st->tag != THEME_NONE ? st->tagtext : st->text);
        x = f.x + tw + m->pad;
        memmove(left, left + 1, (size_t)(nl - 1) * sizeof *left);
        nl--;
        if (nl > 0 && left[0].alert == 2)
            left[0].alert = 0;
    }

    /* Right side first: it is short and must stay readable; the title
     * gets what is left. */
    int right_w = 0;
    int avail = f.x + f.w - b - m->pad - x;
    for (;;) {
        right_w = 0;
        for (int i = 0; i < nr; i++)
            right_w += measure(mctx, right[i].text) + (i ? measure(mctx, t->separator) : 0);
        /* Narrow window: drop right-side fields, first-listed first, until
         * the name gets at least 40% of the header. */
        if (nr == 0 || avail - right_w - 2 * m->pad >= avail * 2 / 5)
            break;
        /* Drop order: the PID first, then the last field that isn't
         * alerting. A field past its threshold is never dropped. */
        int drop = -1;
        for (int i = 0; i < nr; i++)
            if (right[i].field == F_PID)
                drop = i;
        for (int i = nr - 1; drop < 0 && i >= 0; i--)
            if (right[i].alert != 1)
                drop = i;
        if (drop < 0)
            break;
        memmove(right + drop, right + drop + 1, (size_t)(nr - drop - 1) * sizeof *right);
        nr--;
    }
    int right_x = f.x + f.w - b - m->pad - right_w;
    int left_clip = right_x - m->pad * 2 - x;
    if (nr > 0 && right_x > x + 40)
        draw_pieces(d, t, right, nr, right_x, baseline, right_w + 1, st->text, hdr_bg,
                    f.y + b, h - 2 * b, measure, mctx);
    else
        left_clip = f.x + f.w - b - m->pad - x;
    draw_pieces(d, t, left, nl, x, baseline, left_clip, st->text, hdr_bg, f.y + b,
                h - 2 * b, measure, mctx);

    /* Footer. */
    if (m->footer > 0 && nf > 0) {
        int fw = 0;
        for (int i = 0; i < nf; i++)
            fw += measure(mctx, foot[i].text) + (i ? measure(mctx, t->separator) : 0);
        int fb = f.y + f.h - b - (m->footer - m->ascent) / 2 - 1;
        int fx = f.x + f.w - b - m->pad - c - fw;
        draw_pieces(d, t, foot, nf, fx, fb, fw + 1, t->footer, t->background,
                    f.y + f.h - b - m->footer, m->footer, measure, mctx);
    }

    if (chamfer) {
        /* Cut the top-left and bottom-right corners, then draw the
         * diagonal edge. */
        tri(d, f.x, f.y, f.x + c, f.y, f.x, f.y + c, t->background);
        quad(d, f.x, f.y + c, f.x + c, f.y, f.x + c + b, f.y, f.x, f.y + c + b, st->border);
        int rx = f.x + f.w, by = f.y + f.h;
        tri(d, rx, by, rx - c, by, rx, by - c, t->background);
        quad(d, rx, by - c, rx - c, by, rx - c - b, by, rx, by - c - b, st->border);
        /* Something needs attention: light the notch along the cut. */
        if (any_alert || in->urgent) {
            int k = c / 2 + 3;
            quad(d, f.x, f.y + c + b, f.x + c + b, f.y, f.x + c + b + k, f.y,
                 f.x, f.y + c + b + k, t->alert);
        }
    }
}
