#include "console.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* ---------- items ---------- */

static char *dup_or_null(const char *s)
{
    return s ? strdup(s) : NULL;
}

struct citem *citem_add(struct citem_list *l, enum citem_kind kind, const char *name,
                        const char *label, const char *right, const char *extra)
{
    if (l->n == l->cap) {
        size_t cap = l->cap ? l->cap * 2 : 64;
        struct citem *v = realloc(l->v, cap * sizeof *v);
        if (!v)
            return NULL;
        l->v = v;
        l->cap = cap;
    }
    struct citem *it = &l->v[l->n];
    *it = (struct citem){ .kind = kind, .name = strdup(name ? name : ""),
                          .label = dup_or_null(label), .right = dup_or_null(right),
                          .extra = dup_or_null(extra) };
    if (!it->name)
        return NULL;
    l->n++;
    return it;
}

void citem_list_clear(struct citem_list *l)
{
    for (size_t i = 0; i < l->n; i++) {
        struct citem *it = &l->v[i];
        free(it->name);
        free(it->label);
        free(it->right);
        free(it->extra);
        free(it->key);
        free(it->run);
    }
    l->n = 0;
}

void citem_list_free(struct citem_list *l)
{
    citem_list_clear(l);
    free(l->v);
    l->v = NULL;
    l->cap = 0;
}

/* ---------- matching ---------- */

static char lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
}

/* Case-insensitive (ASCII) search for needle[0..n) in hay. Returns the
 * position or -1. */
static long find(const char *hay, const char *needle, size_t n)
{
    if (!hay)
        return -1;
    if (!n)
        return 0;
    for (const char *h = hay; *h; h++) {
        size_t i = 0;
        while (i < n && h[i] && lower(h[i]) == lower(needle[i]))
            i++;
        if (i == n)
            return (long)(h - hay);
    }
    return -1;
}

static bool word_start(const char *s, long pos)
{
    if (pos == 0)
        return true;
    char p = s[pos - 1];
    return p == ' ' || p == '-' || p == '_' || p == '.' || p == '/' || p == ':' ||
           p == '(' || p == '[';
}

static bool prefix_at(const char *h, const char *needle, size_t n)
{
    size_t i = 0;
    while (i < n && h[i] && lower(h[i]) == lower(needle[i]))
        i++;
    return i == n;
}

/* Does any word of hay start with needle? */
static bool word_prefix(const char *hay, const char *needle, size_t n)
{
    for (const char *h = hay; *h; h++)
        if (word_start(hay, h - hay) && prefix_at(h, needle, n))
            return true;
    return false;
}

int console_match(const struct citem *it, const char *query)
{
    int tier = 0;
    bool first = true;
    for (const char *q = query; *q;) {
        while (*q == ' ')
            q++;
        size_t n = strcspn(q, " ");
        if (!n)
            break;
        long in_name = find(it->name, q, n);
        if (in_name < 0 && find(it->label, q, n) < 0 && find(it->extra, q, n) < 0)
            return -1;
        if (first) {
            if (in_name < 0)
                tier = 3;
            else if (in_name == 0)
                tier = 0;
            else if (word_prefix(it->name, q, n))
                tier = 1;
            else
                tier = 2;
            first = false;
        }
        q += n;
    }
    return tier;
}

static const struct citem_list *sort_list;
static const int *sort_tier;
static bool sort_empty;

static int cmp_items(const void *a, const void *b)
{
    size_t i = *(const size_t *)a, j = *(const size_t *)b;
    const struct citem *x = &sort_list->v[i], *y = &sort_list->v[j];
    if (sort_empty) {
        if (x->group != y->group)
            return x->group < y->group ? -1 : 1;
    } else if (sort_tier[i] != sort_tier[j]) {
        return sort_tier[i] < sort_tier[j] ? -1 : 1;
    }
    if (x->hits != y->hits)
        return x->hits > y->hits ? -1 : 1;
    if (x->order != y->order)
        return x->order < y->order ? -1 : 1;
    int c = strcasecmp(x->name, y->name);
    if (c)
        return c;
    return i < j ? -1 : i > j;
}

size_t console_filter(const struct citem_list *l, const char *query, size_t *idx)
{
    int *tier = malloc((l->n ? l->n : 1) * sizeof *tier);
    if (!tier)
        return 0;
    const char *q = query;
    while (*q == ' ')
        q++;
    size_t n = 0;
    for (size_t i = 0; i < l->n; i++) {
        tier[i] = console_match(&l->v[i], q);
        if (tier[i] >= 0)
            idx[n++] = i;
    }
    sort_list = l;
    sort_tier = tier;
    sort_empty = !*q;
    qsort(idx, n, sizeof *idx, cmp_items);
    free(tier);
    return n;
}

/* ---------- input line ---------- */

static bool cont(char c)
{
    return ((unsigned char)c & 0xc0) == 0x80;
}

void cline_set(struct cline *c, const char *s)
{
    size_t n = strlen(s);
    if (n >= CLINE_MAX)
        n = CLINE_MAX - 1;
    while (n && cont(s[n]))
        n--;
    memcpy(c->s, s, n);
    c->s[n] = '\0';
    c->len = c->cur = n;
}

void cline_insert(struct cline *c, const char *u)
{
    size_t n = strlen(u);
    if (c->len + n >= CLINE_MAX)
        return;
    memmove(c->s + c->cur + n, c->s + c->cur, c->len - c->cur + 1);
    memcpy(c->s + c->cur, u, n);
    c->len += n;
    c->cur += n;
}

static size_t prev_pos(const struct cline *c, size_t p)
{
    if (!p)
        return 0;
    p--;
    while (p && cont(c->s[p]))
        p--;
    return p;
}

static size_t next_pos(const struct cline *c, size_t p)
{
    if (p >= c->len)
        return c->len;
    p++;
    while (p < c->len && cont(c->s[p]))
        p++;
    return p;
}

static void cut(struct cline *c, size_t from, size_t to)
{
    memmove(c->s + from, c->s + to, c->len - to + 1);
    c->len -= to - from;
    c->cur = from;
}

void cline_backspace(struct cline *c)
{
    if (c->cur)
        cut(c, prev_pos(c, c->cur), c->cur);
}

void cline_delete(struct cline *c)
{
    if (c->cur < c->len) {
        size_t cur = c->cur;
        cut(c, cur, next_pos(c, cur));
    }
}

void cline_left(struct cline *c) { c->cur = prev_pos(c, c->cur); }
void cline_right(struct cline *c) { c->cur = next_pos(c, c->cur); }
void cline_home(struct cline *c) { c->cur = 0; }
void cline_end(struct cline *c) { c->cur = c->len; }

void cline_kill_word(struct cline *c)
{
    size_t p = c->cur;
    while (p && c->s[p - 1] == ' ')
        p--;
    while (p && c->s[p - 1] != ' ')
        p--;
    cut(c, p, c->cur);
}

void cline_kill_start(struct cline *c)
{
    cut(c, 0, c->cur);
}

/* ---------- history ---------- */

void chist_free(struct chist *h)
{
    for (size_t i = 0; i < h->n; i++)
        free(h->v[i].key);
    free(h->v);
    h->v = NULL;
    h->n = 0;
}

static struct chist_entry *chist_find(const struct chist *h, const char *key)
{
    for (size_t i = 0; i < h->n; i++)
        if (!strcmp(h->v[i].key, key))
            return &h->v[i];
    return NULL;
}

static void chist_add(struct chist *h, const char *key, int count)
{
    struct chist_entry *e = chist_find(h, key);
    if (e) {
        e->count += count;
        return;
    }
    struct chist_entry *v = realloc(h->v, (h->n + 1) * sizeof *v);
    if (!v)
        return;
    h->v = v;
    v[h->n].key = strdup(key);
    v[h->n].count = count;
    if (v[h->n].key)
        h->n++;
}

void chist_parse(struct chist *h, const char *text)
{
    for (const char *line = text; line && *line;) {
        size_t n = strcspn(line, "\n");
        char *end;
        long count = strtol(line, &end, 10);
        if (end > line && *end == '\t' && count > 0 && count < 1000000) {
            size_t kl = n - (size_t)(end + 1 - line);
            char *key = strndup(end + 1, kl);
            if (key && *key)
                chist_add(h, key, (int)count);
            free(key);
        }
        line += n;
        if (*line)
            line++;
    }
}

static int by_count(const void *a, const void *b)
{
    const struct chist_entry *x = a, *y = b;
    if (x->count != y->count)
        return x->count > y->count ? -1 : 1;
    return strcmp(x->key, y->key);
}

char *chist_format(const struct chist *h, size_t max)
{
    struct chist_entry *v = malloc((h->n ? h->n : 1) * sizeof *v);
    if (!v)
        return NULL;
    memcpy(v, h->v, h->n * sizeof *v);
    qsort(v, h->n, sizeof *v, by_count);
    struct buf b = BUF_INIT;
    for (size_t i = 0; i < h->n && i < max; i++)
        buf_printf(&b, "%d\t%s\n", v[i].count, v[i].key);
    free(v);
    char *s = buf_steal(&b);
    return s;
}

int chist_get(const struct chist *h, const char *key)
{
    const struct chist_entry *e = key ? chist_find(h, key) : NULL;
    return e ? e->count : 0;
}

void chist_bump(struct chist *h, const char *key)
{
    if (key && *key && !strchr(key, '\n'))
        chist_add(h, key, 1);
}

/* ---------- drawing ---------- */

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
    if (!*s || clip <= 0)
        return;
    push_op(d, (struct deco_op){ .type = DOP_TEXT, .color = c, .r = { x, baseline, clip, 0 },
                                 .text = d->strings.len });
    buf_append(&d->strings, s, strlen(s) + 1);
}

#define ELLIPSIS "\xe2\x80\xa6" /* … */

/* s shortened with an ellipsis to fit w pixels, into out. */
static void fit(char *out, size_t outlen, const char *s, int w, deco_measure_fn measure,
                void *mctx)
{
    snprintf(out, outlen, "%s", s);
    if (measure(mctx, out) <= w)
        return;
    /* Character boundaries, then the longest prefix that fits with "…". */
    size_t len = strlen(out), nb = 0;
    size_t *bounds = malloc((len + 1) * sizeof *bounds);
    if (!bounds)
        return;
    for (size_t i = 1; i <= len; i++)
        if (i == len || !cont(out[i]))
            bounds[nb++] = i;
    char tmp[1100];
    size_t lo = 0, hi = nb; /* answer: bounds[k-1] for k in [0, nb], 0 = nothing */
    while (lo < hi) {
        size_t mid = (lo + hi + 1) / 2;
        snprintf(tmp, sizeof tmp, "%.*s" ELLIPSIS, (int)bounds[mid - 1], out);
        if (measure(mctx, tmp) <= w)
            lo = mid;
        else
            hi = mid - 1;
    }
    if (lo == 0)
        out[0] = '\0';
    else
        snprintf(out, outlen, "%.*s" ELLIPSIS, (int)bounds[lo - 1], s);
    free(bounds);
}

static int line_h(const struct console_metrics *m)
{
    return m->line + m->pad;
}

int console_height(const struct console_metrics *m, int rows)
{
    /* header, input, rows, footer; outer border and three rules */
    return (rows + 3) * line_h(m) + 5 * m->border;
}

static int rows_top(const struct console_metrics *m, struct rect r)
{
    return r.y + m->border + 2 * line_h(m) + 2 * m->border;
}

int console_row_at(const struct console_metrics *m, struct rect r, int rows, int y)
{
    int top = rows_top(m, r);
    if (y < top || y >= top + rows * line_h(m))
        return -1;
    return (y - top) / line_h(m);
}

void console_build(struct deco *d, const struct theme *t, const struct console_metrics *m,
                   struct rect r, const struct console_view *v, deco_measure_fn measure,
                   void *mctx)
{
    d->n = 0;
    buf_clear(&d->strings);
    uint32_t bg = t->bar_bg, fg = t->bar_text, dim = t->bar_label, edge = t->bar_border;
    int b = m->border, lh = line_h(m), pad = m->pad;
    int ix = r.x + b, iw = r.w - 2 * b;     /* inside the border */
    int tx = ix + pad, tw = iw - 2 * pad;   /* text area */
    int base_off = (lh - m->line) / 2 + m->ascent;
    char tmp[1024];

    rect(d, r.x, r.y, r.w, r.h, edge);
    rect(d, ix, r.y + b, iw, r.h - 2 * b, bg);

    /* Header: DECK block, mode, and matches/total on the right. */
    int y = r.y + b;
    int deck_w = measure(mctx, "DECK") + 2 * pad;
    rect(d, ix, y, deck_w, lh, fg);
    text(d, "DECK", ix + pad, y + base_off, deck_w, bg);
    char n1[32], n2[32];
    snprintf(n1, sizeof n1, "%zu", v->nmatch);
    snprintf(n2, sizeof n2, "/%zu", v->total);
    int w_label = measure(mctx, "matches "), w1 = measure(mctx, n1), w2 = measure(mctx, n2);
    int rx = ix + iw - pad - (w_label + w1 + w2);
    text(d, "matches ", rx, y + base_off, w_label + 1, dim);
    text(d, n1, rx + w_label, y + base_off, w1 + 1, fg);
    text(d, n2, rx + w_label + w1, y + base_off, w2 + 1, dim);
    text(d, v->mode, ix + deck_w + pad, y + base_off, rx - (ix + deck_w + 2 * pad), dim);
    y += lh;
    rect(d, ix, y, iw, b, dim);
    y += b;

    /* Input line: prompt, text scrolled so the cursor shows, block cursor. */
    const struct cline *ln = v->line;
    int pw = measure(mctx, v->prompt);
    text(d, v->prompt, tx, y + base_off, pw + 1, fg);
    int cw = measure(mctx, " ");
    if (cw < 2)
        cw = 2;
    int avail = tw - pw - cw;
    size_t start = 0;
    for (;;) {
        snprintf(tmp, sizeof tmp, "%.*s", (int)(ln->cur - start), ln->s + start);
        if (measure(mctx, tmp) <= avail || start >= ln->cur)
            break;
        start++;
        while (start < ln->cur && cont(ln->s[start]))
            start++;
    }
    int cx = tx + pw + measure(mctx, tmp);
    text(d, ln->s + start, tx + pw, y + base_off, tw - pw, fg);
    int ch_h = m->line;
    rect(d, cx, y + (lh - ch_h) / 2, cw, ch_h, fg);
    if (ln->cur < ln->len) {
        /* The character under the block, inverted. */
        size_t e = ln->cur + 1;
        while (e < ln->len && cont(ln->s[e]))
            e++;
        snprintf(tmp, sizeof tmp, "%.*s", (int)(e - ln->cur), ln->s + ln->cur);
        text(d, tmp, cx, y + base_off, cw + measure(mctx, tmp), bg);
    }
    y += lh;
    rect(d, ix, y, iw, b, dim);
    y += b;

    /* Rows. */
    int kind_w = v->show_kind ? measure(mctx, "WIN  ") : 0;
    for (int i = 0; i < v->rows; i++) {
        size_t k = v->first + (size_t)i;
        int ry = y + i * lh;
        if (k >= v->nmatch) {
            if (v->nmatch == 0 && i == 0)
                text(d, "no matches", tx, ry + base_off, tw, dim);
            continue;
        }
        const struct citem *it = &v->items->v[v->idx[k]];
        bool sel = k == v->sel;
        uint32_t c_main = sel ? bg : fg, c_dim = sel ? bg : dim;
        if (sel)
            rect(d, ix, ry, iw, lh, fg);
        int x = tx;
        if (v->show_kind) {
            text(d, it->kind == CI_WIN ? "WIN" : "APP", x, ry + base_off, kind_w, c_main);
            x += kind_w;
        }
        int right_w = 0;
        if (it->right && *it->right) {
            fit(tmp, sizeof tmp, it->right, tw * 45 / 100, measure, mctx);
            right_w = measure(mctx, tmp);
            text(d, tmp, tx + tw - right_w, ry + base_off, right_w + 1, c_dim);
        }
        int name_w = tx + tw - x - (right_w ? right_w + 2 * pad : 0);
        if (it->label && *it->label) {
            snprintf(tmp, sizeof tmp, "%s ", it->label);
            int lw = measure(mctx, tmp);
            text(d, tmp, x, ry + base_off, name_w, c_dim);
            x += lw;
            name_w -= lw;
        }
        fit(tmp, sizeof tmp, it->name, name_w, measure, mctx);
        text(d, tmp, x, ry + base_off, name_w, c_main);
    }
    y += v->rows * lh;
    rect(d, ix, y, iw, b, dim);
    y += b;

    /* Footer: key hints, or the error. */
    if (v->error && *v->error) {
        fit(tmp, sizeof tmp, v->error, tw, measure, mctx);
        if (t->alert == fg) {
            /* Single-color themes: alerts are inverted blocks. */
            rect(d, ix, y, iw, lh, t->alert);
            text(d, tmp, tx, y + base_off, tw, bg);
        } else {
            text(d, tmp, tx, y + base_off, tw, t->alert);
        }
    } else if (v->hint) {
        fit(tmp, sizeof tmp, v->hint, tw, measure, mctx);
        text(d, tmp, tx, y + base_off, tw, dim);
    }
}
