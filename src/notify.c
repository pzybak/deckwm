#include "notify.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ---------- text ---------- */

void notify_plain(const char *in, char *out, size_t len)
{
    size_t o = 0;
    if (!len)
        return;
    for (const char *p = in ? in : ""; *p && o + 1 < len;) {
        if (*p == '<') {
            /* Tags vanish; <br> becomes a line break. */
            const char *e = strchr(p, '>');
            if (!e)
                break;
            if (!strncmp(p, "<br", 3) && o + 1 < len)
                out[o++] = '\n';
            p = e + 1;
            continue;
        }
        if (*p == '&') {
            static const struct { const char *name, *text; } ent[] = {
                { "&amp;", "&" }, { "&lt;", "<" }, { "&gt;", ">" }, { "&quot;", "\"" },
                { "&apos;", "'" }, { "&#39;", "'" }, { "&nbsp;", " " },
            };
            bool done = false;
            for (size_t i = 0; i < sizeof ent / sizeof *ent && !done; i++) {
                size_t n = strlen(ent[i].name);
                if (!strncmp(p, ent[i].name, n)) {
                    size_t t = strlen(ent[i].text);
                    if (o + t < len) {
                        memcpy(out + o, ent[i].text, t);
                        o += t;
                    }
                    p += n;
                    done = true;
                }
            }
            if (done)
                continue;
        }
        out[o++] = *p++;
    }
    out[o] = '\0';
}

int notify_timeout(int app_ms, int default_ms, enum notify_urgency u)
{
    if (u == NU_CRITICAL)
        return 0;
    if (app_ms > 0)
        return app_ms;
    if (app_ms == 0)
        return 0;
    return u == NU_LOW ? default_ms * 3 / 5 : default_ms;
}

/* ---------- the list ---------- */

static void notif_free(struct notif *n)
{
    free(n->app);
    free(n->summary);
    free(n->body);
    for (int i = 0; i < 2 * n->nactions; i++)
        free(n->actions[i]);
    free(n->actions);
    memset(n, 0, sizeof *n);
}

static void notif_copy(struct notif *dst, const struct notif *src)
{
    *dst = *src;
    dst->app = strdup(src->app);
    dst->summary = strdup(src->summary);
    dst->body = strdup(src->body);
    dst->actions = src->nactions ? calloc((size_t)src->nactions * 2, sizeof *dst->actions) : NULL;
    for (int i = 0; dst->actions && i < 2 * src->nactions; i++)
        dst->actions[i] = strdup(src->actions[i]);
    if (!dst->actions)
        dst->nactions = 0;
}

static void hist_put(struct notify_list *l, const struct notif *n)
{
    if (!l->hist) {
        l->hist = calloc(NOTIFY_HISTORY, sizeof *l->hist);
        if (!l->hist)
            return;
    }
    /* A replaced notification keeps one entry. */
    for (size_t i = 0; i < l->nhist; i++) {
        if (l->hist[i].id == n->id) {
            notif_free(&l->hist[i]);
            memmove(&l->hist[i], &l->hist[i + 1], (l->nhist - i - 1) * sizeof *l->hist);
            l->nhist--;
            break;
        }
    }
    if (l->nhist == NOTIFY_HISTORY)
        notif_free(&l->hist[--l->nhist]);
    memmove(&l->hist[1], &l->hist[0], l->nhist * sizeof *l->hist);
    notif_copy(&l->hist[0], n);
    l->nhist++;
}

struct notif *notify_find(struct notify_list *l, uint32_t id)
{
    for (size_t i = 0; i < l->nshown; i++)
        if (l->shown[i].id == id)
            return &l->shown[i];
    return NULL;
}

uint32_t notify_add(struct notify_list *l, uint32_t replaces_id, const char *app,
                    const char *summary, const char *body, enum notify_urgency u,
                    int progress, char **actions, int nactions, long wall, uint64_t now,
                    int timeout_ms, bool show)
{
    struct notif n = { 0 };
    bool known = false;
    for (size_t i = 0; replaces_id && i < l->nhist && !known; i++)
        known = l->hist[i].id == replaces_id;
    n.id = replaces_id && (known || notify_find(l, replaces_id)) ? replaces_id
         : ++l->next_id ? l->next_id : ++l->next_id;
    n.app = strdup(app && *app ? app : "?");
    n.summary = strdup(summary ? summary : "");
    char *plain = malloc(strlen(body ? body : "") + 1);
    if (plain)
        notify_plain(body, plain, strlen(body ? body : "") + 1);
    n.body = plain ? plain : strdup("");
    n.urgency = u;
    n.progress = progress < 0 ? -1 : progress > 100 ? 100 : progress;
    n.wall = wall;
    n.deadline = timeout_ms > 0 ? now + (uint64_t)timeout_ms : 0;
    if (nactions > 0) {
        n.actions = calloc((size_t)nactions * 2, sizeof *n.actions);
        for (int i = 0; n.actions && i < 2 * nactions; i++)
            n.actions[i] = strdup(actions[i] ? actions[i] : "");
        n.nactions = n.actions ? nactions : 0;
    }
    hist_put(l, &n);
    uint32_t id = n.id;
    struct notif *old = notify_find(l, id);
    if (old) {
        /* Replacing keeps its place in the stack. */
        notif_free(old);
        *old = n;
        if (!show)
            notify_remove(l, id);
        return id;
    }
    if (!show) {
        notif_free(&n);
        return id;
    }
    if (l->nshown == l->capshown) {
        size_t cap = l->capshown ? l->capshown * 2 : 8;
        struct notif *v = realloc(l->shown, cap * sizeof *v);
        if (!v) {
            notif_free(&n);
            return id;
        }
        l->shown = v;
        l->capshown = cap;
    }
    memmove(&l->shown[1], &l->shown[0], l->nshown * sizeof *l->shown);
    l->shown[0] = n;
    l->nshown++;
    return n.id;
}

bool notify_remove(struct notify_list *l, uint32_t id)
{
    for (size_t i = 0; i < l->nshown; i++) {
        if (l->shown[i].id != id)
            continue;
        notif_free(&l->shown[i]);
        memmove(&l->shown[i], &l->shown[i + 1], (l->nshown - i - 1) * sizeof *l->shown);
        l->nshown--;
        return true;
    }
    return false;
}

size_t notify_expire(struct notify_list *l, uint64_t now, uint32_t *out, size_t max)
{
    size_t n = 0;
    /* Stop when out is full: the caller reports every id it gets (the
     * NotificationClosed signal), so a card removed without its id would
     * leave a client waiting forever. The rest go on the next call. */
    for (size_t i = 0; i < l->nshown && n < max;) {
        struct notif *c = &l->shown[i];
        if (!c->paused && c->deadline && c->deadline <= now) {
            out[n++] = c->id;
            notify_remove(l, c->id);
            continue;
        }
        i++;
    }
    return n;
}

void notify_pause(struct notif *n, bool pause, uint64_t now)
{
    if (!n || pause == n->paused || !n->deadline)
        return;
    if (pause) {
        n->left = n->deadline > now ? n->deadline - now : 0;
    } else {
        /* At least a second after the pointer leaves. */
        n->deadline = now + (n->left > 1000 ? n->left : 1000);
    }
    n->paused = pause;
}

uint64_t notify_next_deadline(const struct notify_list *l)
{
    uint64_t best = 0;
    for (size_t i = 0; i < l->nshown; i++) {
        const struct notif *c = &l->shown[i];
        if (!c->paused && c->deadline && (!best || c->deadline < best))
            best = c->deadline;
    }
    return best;
}

uint64_t notify_next_change(const struct notify_list *l, uint64_t now)
{
    uint64_t best = 0;
    for (size_t i = 0; i < l->nshown; i++) {
        const struct notif *c = &l->shown[i];
        if (c->paused || !c->deadline)
            continue;
        uint64_t t;
        if (c->deadline <= now)
            t = now;
        else if (i < NOTIFY_VISIBLE)
            /* The header shows ceil(left / 1000) seconds; it drops by one
             * when `left` reaches the next lower multiple of 1000. */
            t = now + (c->deadline - now - 1) % 1000 + 1;
        else
            /* Not drawn (behind "+N more"): only its expiry matters. */
            t = c->deadline;
        if (!best || t < best)
            best = t;
    }
    return best;
}

void notify_list_free(struct notify_list *l)
{
    for (size_t i = 0; i < l->nshown; i++)
        notif_free(&l->shown[i]);
    for (size_t i = 0; i < l->nhist; i++)
        notif_free(&l->hist[i]);
    free(l->shown);
    free(l->hist);
    memset(l, 0, sizeof *l);
}

/* ---------- drawing ---------- */

static void push_op(struct deco *d, struct deco_op op)
{
    if (d->n == d->cap) {
        size_t cap = d->cap ? d->cap * 2 : 128;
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
    rect(d, x, y, w, t, c);
    rect(d, x, y + h - t, w, t, c);
    rect(d, x, y + t, t, h - 2 * t, c);
    rect(d, x + w - t, y + t, t, h - 2 * t, c);
}

static void text(struct deco *d, const char *s, int x, int baseline, int clip, uint32_t c)
{
    if (!s || !*s || clip <= 0)
        return;
    push_op(d, (struct deco_op){ .type = DOP_TEXT, .color = c, .r = { x, baseline, clip, 0 },
                                 .text = d->strings.len });
    buf_append(&d->strings, s, strlen(s) + 1);
}

static bool cont(char c)
{
    return ((unsigned char)c & 0xc0) == 0x80;
}

/* The longest prefix of s (n bytes) that fits w, on a character
 * boundary; with ell, room is kept for "…". */
static size_t fit_bytes(const char *s, size_t n, int w, bool ell, deco_measure_fn measure,
                        void *mctx)
{
    /* Binary search over character boundaries 0 < b[1] < ... <= n. */
    size_t *bnd = malloc((n + 1) * sizeof *bnd), nb = 0;
    if (!bnd)
        return 0;
    for (size_t i = 1; i <= n; i++)
        if (i == n || !cont(s[i]))
            bnd[nb++] = i;
    char tmp[1100];
    size_t lo = 0, hi = nb; /* answer: the first k boundaries fit */
    while (lo < hi) {
        size_t mid = (lo + hi + 1) / 2;
        snprintf(tmp, sizeof tmp, "%.*s%s", (int)bnd[mid - 1], s, ell ? "\xe2\x80\xa6" : "");
        if (measure(mctx, tmp) <= w)
            lo = mid;
        else
            hi = mid - 1;
    }
    size_t r = lo ? bnd[lo - 1] : 0;
    free(bnd);
    return r;
}

/* Word-wrap s into at most maxl lines of width w; the last gets "…" if
 * text remains. Returns the number of lines written to lines[]. */
static int wrap(const char *s, int w, int maxl, char lines[][256], deco_measure_fn measure,
                void *mctx)
{
    int nl = 0;
    const char *p = s;
    while (*p && nl < maxl) {
        while (*p == ' ')
            p++;
        size_t para = strcspn(p, "\n");
        if (para > 250)
            para = 250;
        size_t take = fit_bytes(p, para, w, false, measure, mctx);
        if (take < para) {
            /* Break at the last space that fits, if there is one. */
            size_t sp = take;
            while (sp > 0 && p[sp] != ' ')
                sp--;
            if (sp > 0)
                take = sp;
        }
        if (!take && para) {
            take = 1;
            while (take < para && cont(p[take]))
                take++;
        }
        const char *rest = p + take;
        while (*rest == ' ' || *rest == '\n')
            rest++;
        if (nl == maxl - 1 && *rest) {
            size_t t2 = fit_bytes(p, take, w, true, measure, mctx);
            snprintf(lines[nl++], 256, "%.*s\xe2\x80\xa6", (int)t2, p);
            break;
        }
        snprintf(lines[nl++], 256, "%.*s", (int)take, p);
        p += take;
        if (*p == '\n')
            p++;
    }
    return nl;
}

static int card_w(const struct notify_metrics *m, struct rect area, deco_measure_fn measure,
                  void *mctx)
{
    int w = measure(mctx, "000000000000000000000000000000000000000000") + 2 * m->pad +
            2 * m->border;
    int max = area.w - 2 * m->gap;
    return w < max ? w : max;
}

void notify_build(struct deco *d, const struct theme *t, const struct notify_metrics *m,
                  struct rect area, enum notify_corner corner, const struct notify_list *l,
                  uint64_t now, deco_measure_fn measure, void *mctx, struct notify_hit *hits,
                  size_t maxhits, size_t *nhits, struct rect *bounds)
{
    d->n = 0;
    buf_clear(&d->strings);
    *nhits = 0;
    *bounds = (struct rect){ 0 };
    if (!l->nshown)
        return;
    uint32_t bg = t->bar_bg, fg = t->bar_text, dim = t->bar_label;
    int b = m->border, pad = m->pad, line = m->line;
    int cw = card_w(m, area, measure, mctx);
    int iw = cw - 2 * b - 2 * pad;
    bool right = corner == NC_TOP_RIGHT || corner == NC_BOTTOM_RIGHT;
    bool bottom = corner == NC_BOTTOM_RIGHT || corner == NC_BOTTOM_LEFT;
    int x = right ? area.x + area.w - m->gap - cw : area.x + m->gap;
    const char *sep = t->separator;
    size_t shown = l->nshown < NOTIFY_VISIBLE ? l->nshown : NOTIFY_VISIBLE;

    /* Heights first, so a bottom stack can grow upwards. */
    char body[NOTIFY_VISIBLE][3][256];
    int nbody[NOTIFY_VISIBLE], hgt[NOTIFY_VISIBLE];
    int total = 0;
    for (size_t k = 0; k < shown; k++) {
        const struct notif *n = &l->shown[k];
        nbody[k] = wrap(n->body, iw, 3, body[k], measure, mctx);
        int h = 2 * b + pad / 2 + line + pad / 2;              /* header */
        h += pad / 2 + line;                                   /* summary */
        h += nbody[k] * line;
        if (n->progress >= 0)
            h += pad / 2 + line;
        int buttons = 0;
        for (int a = 0; a < n->nactions; a++)
            buttons += strcmp(n->actions[2 * a], "default") != 0;
        if (buttons)
            h += pad / 2 + line + 2;
        h += pad;
        hgt[k] = h;
        total += h + m->gap;
    }
    bool more = l->nshown > NOTIFY_VISIBLE;
    if (more)
        total += line;
    int y = bottom ? area.y + area.h - m->gap - total + m->gap : area.y + m->gap;
    *bounds = (struct rect){ x, y, cw, total - m->gap };

    for (size_t k = 0; k < shown; k++) {
        const struct notif *n = &l->shown[k];
        int h = hgt[k];
        bool crit = n->urgency == NU_CRITICAL;
        rect(d, x, y, cw, h, crit ? t->alert : t->bar_border);
        rect(d, x + b, y + b, cw - 2 * b, h - 2 * b, bg);
        if (crit)
            frame(d, x + b, y + b, cw - 2 * b, h - 2 * b, b, t->alert);
        if (*nhits < maxhits)
            hits[(*nhits)++] = (struct notify_hit){ { x, y, cw, h }, n->id, -1 };

        /* Header: tag, app, time and countdown. */
        int hy = y + b, hh = line + pad;
        char app[64], tmp[300], right_s[64], clock[16];
        snprintf(app, sizeof app, "%s", n->app);
        for (char *p = app; *p; p++)
            if (*p >= 'a' && *p <= 'z')
                *p = (char)(*p - 32);
        time_t wt = (time_t)n->wall;
        struct tm tm;
        localtime_r(&wt, &tm);
        strftime(clock, sizeof clock, "%H:%M", &tm);
        if (!n->deadline)
            snprintf(right_s, sizeof right_s, "%s%sstays", clock, sep);
        else if (n->paused)
            snprintf(right_s, sizeof right_s, "%s%sheld", clock, sep);
        else
            snprintf(right_s, sizeof right_s, "%s%s%llus", clock, sep,
                     (unsigned long long)((n->deadline > now ? n->deadline - now : 0) + 999) / 1000);
        int rw = measure(mctx, right_s);
        int base = hy + pad / 2 + m->ascent;
        if (crit) {
            rect(d, x + b, hy, cw - 2 * b, hh, t->alert);
            snprintf(tmp, sizeof tmp, "CRITICAL%s%s", sep, app);
            text(d, tmp, x + b + pad, base, iw - rw - pad, bg);
            text(d, right_s, x + cw - b - pad - rw, base, rw + 1, bg);
        } else {
            int tw = measure(mctx, "MSG") + 2 * pad;
            rect(d, x + b, hy, tw, hh, n->urgency == NU_LOW ? dim : fg);
            text(d, "MSG", x + b + pad, base, tw, bg);
            text(d, app, x + b + tw + pad, base, iw - tw - rw - pad, dim);
            text(d, right_s, x + cw - b - pad - rw, base, rw + 1, dim);
        }
        int cy = hy + hh + pad / 2;

        /* Summary, then the body. */
        size_t sl = strlen(n->summary);
        size_t fb = fit_bytes(n->summary, sl > 250 ? 250 : sl, iw, false, measure, mctx);
        if (fb < sl) {
            fb = fit_bytes(n->summary, fb, iw, true, measure, mctx);
            snprintf(tmp, sizeof tmp, "%.*s\xe2\x80\xa6", (int)fb, n->summary);
        } else {
            snprintf(tmp, sizeof tmp, "%s", n->summary);
        }
        text(d, tmp, x + b + pad, cy + m->ascent, iw, fg);
        cy += line;
        for (int i = 0; i < nbody[k]; i++) {
            text(d, body[k][i], x + b + pad, cy + m->ascent, iw, dim);
            cy += line;
        }

        /* Progress meter with its value. */
        if (n->progress >= 0) {
            cy += pad / 2;
            snprintf(tmp, sizeof tmp, "%d%%", n->progress);
            int vw = measure(mctx, "100%") + pad;
            int mw = iw - vw;
            int mh = line / 2;
            int my = cy + (line - mh) / 2;
            rect(d, x + b + pad, my, mw * n->progress / 100, mh, fg);
            rect(d, x + b + pad + mw * n->progress / 100, my, mw - mw * n->progress / 100, mh,
                 dim);
            int tw = measure(mctx, tmp);
            text(d, tmp, x + cw - b - pad - tw, cy + m->ascent, tw + 1, fg);
            cy += line;
        }

        /* Buttons for the actions (the default one is the card itself). */
        int bx = x + b + pad;
        bool any = false;
        for (int a = 0; a < n->nactions; a++) {
            const char *key = n->actions[2 * a], *label = n->actions[2 * a + 1];
            if (!strcmp(key, "default"))
                continue;
            if (!any)
                cy += pad / 2;
            any = true;
            snprintf(tmp, sizeof tmp, "%s", label);
            for (char *p = tmp; *p; p++)
                if (*p >= 'a' && *p <= 'z')
                    *p = (char)(*p - 32);
            int bw = measure(mctx, tmp) + 2 * pad;
            if (bx + bw > x + cw - b - pad)
                break;
            frame(d, bx, cy, bw, line + 2, b, a == 0 ? fg : dim);
            text(d, tmp, bx + pad, cy + 1 + m->ascent, bw - pad, a == 0 ? fg : dim);
            if (*nhits < maxhits)
                hits[(*nhits)++] = (struct notify_hit){ { bx, cy, bw, line + 2 }, n->id, a };
            bx += bw + pad;
        }
        y += h + m->gap;
    }
    if (more) {
        char tmp[96];
        snprintf(tmp, sizeof tmp, "+%zu more%s:notifications", l->nshown - NOTIFY_VISIBLE, sep);
        int tw = measure(mctx, tmp);
        text(d, tmp, right ? x + cw - tw : x, y + m->ascent, tw + 1, dim);
    }
}
