#include "lockui.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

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

static void upper(char *s)
{
    for (; *s; s++)
        if (*s >= 'a' && *s <= 'z')
            *s = (char)(*s - 32);
}

unsigned lock_cells_next(unsigned old, uint32_t rnd)
{
    for (int tries = 0; tries < 16; tries++) {
        /* xorshift so one random number gives several tries */
        rnd ^= rnd << 13;
        rnd ^= rnd >> 17;
        rnd ^= rnd << 5;
        unsigned c = rnd & ((1u << LOCK_CELLS) - 1);
        int n = __builtin_popcount(c);
        if (n >= 2 && n <= 6 && c != old)
            return c;
    }
    return old == 0x5a ? 0xa5 : 0x5a;
}

void lock_state_path(char *out, size_t len)
{
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (rt && *rt)
        snprintf(out, len, "%s/deckwm/lock-state", rt);
    else
        snprintf(out, len, "/tmp/deckwm-%u/lock-state", (unsigned)getuid());
}

bool lock_state_read(struct lock_state *s)
{
    *s = (struct lock_state){ 0 };
    char path[512];
    lock_state_path(path, sizeof path);
    FILE *f = fopen(path, "r");
    if (!f)
        return false;
    char key[32];
    long v;
    while (fscanf(f, "%31s %ld", key, &v) == 2) {
        if (!strcmp(key, "since")) s->since = v;
        else if (!strcmp(key, "failures")) s->failures = (int)v;
        else if (!strcmp(key, "last")) s->last_failure = v;
        else if (!strcmp(key, "missed")) s->missed = (int)v;
    }
    fclose(f);
    return true;
}

bool lock_state_write(const struct lock_state *s)
{
    char path[512], tmp[540];
    lock_state_path(path, sizeof path);
    char *slash = strrchr(path, '/');
    if (slash) {
        *slash = '\0';
        mkdir(path, 0700);
        *slash = '/';
    }
    snprintf(tmp, sizeof tmp, "%s.%d", path, (int)getpid());
    FILE *f = fopen(tmp, "w");
    if (!f)
        return false;
    fprintf(f, "since %ld\nfailures %d\nlast %ld\nmissed %d\n", s->since, s->failures,
            s->last_failure, s->missed);
    bool ok = fclose(f) == 0;
    if (!ok || rename(tmp, path) < 0) {
        unlink(tmp);
        return false;
    }
    return true;
}

static void clock_text(char *out, size_t len, const char *fmt, long t)
{
    time_t tt = (time_t)t;
    struct tm tm;
    localtime_r(&tt, &tm);
    strftime(out, len, fmt, &tm);
}

static void idle_screen(struct deco *small, struct deco *big, const struct theme *t,
                        const struct lock_metrics *m, struct rect r, const struct lock_view *v,
                        deco_measure_fn measure, void *mctx, deco_measure_fn measure_big,
                        void *mctx_big)
{
    char clock[16], line[200];
    clock_text(clock, sizeof clock, "%H:%M", v->now);
    int cw = measure_big(mctx_big, clock);
    int cx = r.x + (r.w - cw) / 2 + v->drift_x, cy = r.y + r.h / 2 + v->drift_y;
    text(big, clock, cx, cy, cw + 1, t->bar_label);
    snprintf(line, sizeof line, "LOCKED%s%s%sany key", t->separator,
             v->status && *v->status ? v->status : "", v->status && *v->status ? t->separator : "");
    int lw = measure(mctx, line);
    text(small, line, r.x + (r.w - lw) / 2 + v->drift_x,
         cy + m->big_line - m->big_ascent + m->pad * 2 + m->ascent, lw + 1, t->bar_label);
}

void lock_build(struct deco *small, struct deco *big, const struct theme *t,
                const struct lock_metrics *m, struct rect r, const struct lock_view *v,
                deco_measure_fn measure, void *mctx, deco_measure_fn measure_big,
                void *mctx_big)
{
    small->n = big->n = 0;
    buf_clear(&small->strings);
    buf_clear(&big->strings);
    rect(small, r.x, r.y, r.w, r.h, t->background);
    if (!v->prompt) {
        idle_screen(small, big, t, m, r, v, measure, mctx, measure_big, mctx_big);
        return;
    }
    uint32_t bg = t->bar_bg, fg = t->bar_text, dim = t->bar_label;
    int pad = m->pad, b = m->border, line = m->line;
    const char *sep = t->separator;
    char tmp[256], since[16];

    /* Top line: locked since, who and where; the status on the right. */
    int ty = r.y + 2 * pad + m->ascent;
    clock_text(since, sizeof since, "%H:%M", v->since);
    int x = r.x + 2 * pad;
    int w1 = measure(mctx, "LOCKED ");
    text(small, "LOCKED ", x, ty, w1 + 1, dim);
    int w2 = measure(mctx, since);
    text(small, since, x + w1, ty, w2 + 1, fg);
    snprintf(tmp, sizeof tmp, "%s%s@%s", sep, v->user ? v->user : "?", v->host ? v->host : "?");
    text(small, tmp, x + w1 + w2, ty, r.w / 2, dim);
    if (v->status && *v->status) {
        int sw = measure(mctx, v->status);
        text(small, v->status, r.x + r.w - 2 * pad - sw, ty, sw + 1, dim);
    }

    /* The clock and the date. */
    char clock[16], date[64];
    clock_text(clock, sizeof clock, "%H:%M", v->now);
    clock_text(date, sizeof date, "%A %d %B", v->now);
    upper(date);
    int cw = measure_big(mctx_big, clock);
    int cbase = r.y + r.h * 3 / 10 + m->big_ascent / 2;
    text(big, clock, r.x + (r.w - cw) / 2, cbase, cw + 1, fg);
    int dw = measure(mctx, date);
    int dbase = cbase + (m->big_line - m->big_ascent) + pad + m->ascent;
    text(small, date, r.x + (r.w - dw) / 2, dbase, dw + 1, dim);

    /* The prompt box. */
    int bw = measure(mctx, "000000000000000000000000000000000000000000000000") + 2 * pad + 2 * b;
    if (bw > r.w - 4 * pad)
        bw = r.w - 4 * pad;
    int lh = line + pad;
    int bh = 2 * b + 4 * lh + b;
    int bx = r.x + (r.w - bw) / 2 + v->shake;
    int by = dbase + 3 * line;
    if (by + bh > r.y + r.h - pad)
        by = r.y + r.h - pad - bh;
    rect(small, bx, by, bw, bh, v->error ? t->alert : t->bar_border);
    rect(small, bx + b, by + b, bw - 2 * b, bh - 2 * b, bg);
    int ix = bx + b, iw = bw - 2 * b, tx = ix + pad, tw = iw - 2 * pad;
    int base_off = (lh - line) / 2 + m->ascent;

    /* Header: the user in a block, what is asked, the keyboard layout. */
    int y = by + b;
    snprintf(tmp, sizeof tmp, "%s", v->user ? v->user : "?");
    int uw = measure(mctx, tmp) + 2 * pad;
    rect(small, ix, y, uw, lh, fg);
    text(small, tmp, ix + pad, y + base_off, uw, bg);
    int lw = v->layout && *v->layout ? measure(mctx, v->layout) : 0;
    text(small, v->label && *v->label ? v->label : "password", ix + uw + pad, y + base_off,
         iw - uw - lw - 3 * pad, dim);
    if (lw)
        text(small, v->layout, ix + iw - pad - lw, y + base_off, lw + 1, dim);
    y += lh;
    rect(small, ix, y, iw, b, dim);
    y += b;

    /* The field: "> " and the cells, or what's happening. */
    int pw = measure(mctx, "> ");
    text(small, "> ", tx, y + base_off, pw + 1, fg);
    if (v->busy) {
        text(small, "checking\xe2\x80\xa6", tx + pw, y + base_off, tw - pw, dim);
    } else {
        int cell = line * 3 / 4, gap = cell / 3 > 1 ? cell / 3 : 1;
        int cy = y + (lh - cell) / 2;
        for (int i = 0; i < LOCK_CELLS; i++) {
            bool lit = !v->empty && (v->cells >> i & 1);
            rect(small, tx + pw + i * (cell + gap), cy, cell, cell, lit ? fg : dim);
        }
        if (v->empty) {
            /* A cursor where typing starts. */
            int cx = tx + pw + LOCK_CELLS * (cell + gap) + gap;
            rect(small, cx, y + (lh - line) / 2, measure(mctx, " ") > 2 ? measure(mctx, " ") : 2,
                 line, fg);
        }
    }
    y += lh;

    /* Line 3: the message (an error is an alert block), or CAPS LOCK. */
    if (v->message && *v->message) {
        int mw = measure(mctx, v->message) + 2 * pad;
        if (mw > tw)
            mw = tw;
        if (v->error) {
            rect(small, tx, y + (lh - line) / 2, mw, line, t->alert);
            text(small, v->message, tx + pad, y + base_off, mw - pad, bg);
        } else {
            text(small, v->message, tx, y + base_off, tw, dim);
        }
    } else if (v->caps) {
        int cwid = measure(mctx, "CAPS LOCK") + 2 * pad;
        rect(small, tx, y + (lh - line) / 2, cwid, line, t->alert);
        text(small, "CAPS LOCK", tx + pad, y + base_off, cwid, bg);
        text(small, "is on", tx + cwid + pad, y + base_off, tw - cwid - pad, dim);
    }
    y += lh;

    /* Line 4: failed tries; the keys on the right, shortened if both
     * don't fit. */
    char fails[96] = "", keys[96];
    if (v->failures > 0) {
        char last[16];
        clock_text(last, sizeof last, "%H:%M", v->last_failure);
        snprintf(fails, sizeof fails, "%d failed tr%s%slast %s", v->failures,
                 v->failures == 1 ? "y" : "ies", sep, last);
    }
    int fw = *fails ? measure(mctx, fails) + 2 * pad : 0;
    snprintf(keys, sizeof keys, "^U clear%s^S layout%sesc", sep, sep);
    if (fw + measure(mctx, keys) > tw)
        snprintf(keys, sizeof keys, "^S layout");
    if (fw + measure(mctx, keys) > tw)
        keys[0] = '\0';
    text(small, fails, tx, y + base_off, tw, dim);
    int kw = measure(mctx, keys);
    text(small, keys, tx + tw - kw, y + base_off, kw + 1, dim);
}
