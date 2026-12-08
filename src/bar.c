#include "bar.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define UP "\xe2\x96\xb2"       /* ▲ */
#define DOWN "\xe2\x96\xbc"     /* ▼ */

static const char *const field_names[BF_COUNT] = {
    "grid", "cpu", "mem", "disk", "temp", "wifi", "vpn", "battery", "volume",
    "brightness", "notifications", "clock", "tray",
};

bool bar_field_from_name(const char *s, enum bar_field *out)
{
    for (int i = 0; i < BF_COUNT; i++)
        if (!strcmp(s, field_names[i])) {
            *out = (enum bar_field)i;
            return true;
        }
    return false;
}

bool bar_side_from_name(const char *s, enum bar_side *out)
{
    static const char *const sides[] = { "top", "bottom", "left", "right", "none" };
    for (int i = 0; i < 5; i++)
        if (!strcmp(s, sides[i])) {
            *out = (enum bar_side)i;
            return true;
        }
    return false;
}

static void rate(char *out, size_t len, double kbs)
{
    if (kbs < 1000)
        snprintf(out, len, "%.0fk", kbs);
    else
        snprintf(out, len, "%.1fM", kbs / 1024);
}

bool bar_field_text(enum bar_field f, const struct bar_input *in, char *label, size_t llen,
                    char *value, size_t vlen)
{
    const struct status *st = in->st;
    *label = *value = '\0';
    switch (f) {
    case BF_GRID:
        snprintf(label, llen, "%s", in->coords ? in->coords : "");
        snprintf(value, vlen, "%s", in->name ? in->name : "");
        return false;
    case BF_CPU:
        snprintf(label, llen, "CPU");
        snprintf(value, vlen, "%02.0f%%", st->cpu_percent);
        return st->cpu_percent >= 90;
    case BF_MEM:
        if (!st->mem_total_kb)
            return false;
        snprintf(label, llen, "MEM");
        double used = 100.0 * (double)(st->mem_total_kb - st->mem_avail_kb) /
                      (double)st->mem_total_kb;
        snprintf(value, vlen, "%02.0f%%", used);
        return used >= 90;
    case BF_DISK: {
        if (!st->disk_total_kb)
            return false;
        snprintf(label, llen, "DSK");
        double pct = 100.0 * (double)(st->disk_total_kb - st->disk_free_kb) /
                     (double)st->disk_total_kb;
        snprintf(value, vlen, "%02.0f%%", pct);
        return pct >= 95;
    }
    case BF_TEMP:
        if (st->temp_c < 0)
            return false;
        snprintf(label, llen, "TMP");
        snprintf(value, vlen, "%.0f\xc2\xb0" "C", st->temp_c);
        return st->temp_c >= 85;
    case BF_WIFI: {
        const struct wifi *w = &st->wifi;
        if (!w->present)
            return false;
        snprintf(label, llen, "%s", w->ssid[0] ? w->ssid : w->iface);
        if (!w->connected) {
            snprintf(value, vlen, "OFFLINE");
            return true;
        }
        /* Signal strength is drawn as a meter (bar_wifi_level), not text. */
        char rx[16], tx[16];
        rate(rx, sizeof rx, w->rx_kbs);
        rate(tx, sizeof tx, w->tx_kbs);
        snprintf(value, vlen, UP "%s " DOWN "%s", tx, rx);
        return false;
    }
    case BF_VPN:
        snprintf(label, llen, "VPN");
        snprintf(value, vlen, "%s", st->vpn[0] ? st->vpn : "OFF");
        return false;
    case BF_BATTERY: {
        const struct battery *b = &st->bat;
        if (!b->present)
            return false;
        snprintf(label, llen, "BAT");
        const char *arrow = b->state == BAT_CHARGING ? UP : b->state == BAT_DISCHARGING ? DOWN : "=";
        if (b->minutes_left >= 0 && b->state != BAT_FULL)
            snprintf(value, vlen, "%d%% %s%dh%02d", b->percent, arrow, b->minutes_left / 60,
                     b->minutes_left % 60);
        else
            snprintf(value, vlen, "%d%% %s", b->percent, arrow);
        return b->state == BAT_DISCHARGING && b->percent <= 15;
    }
    case BF_VOLUME:
        snprintf(label, llen, "VOL");
        if (!st->volume_known)
            snprintf(value, vlen, "--");
        else if (st->muted)
            snprintf(value, vlen, "MUTE");
        else
            snprintf(value, vlen, "%d%%", st->volume_percent);
        if (st->mic_muted)
            snprintf(value + strlen(value), vlen - strlen(value), " MIC OFF");
        return false;
    case BF_BRIGHTNESS:
        if (st->backlight_percent < 0)
            return false;
        snprintf(label, llen, "BRI");
        snprintf(value, vlen, "%d%%", st->backlight_percent);
        return false;
    case BF_NOTIFY:
        /* Only there when it has something to say: missed notifications
         * or do-not-disturb ("MSG 3", "MSG DND", "MSG DND 3"). */
        if (!in->dnd && in->notify_count <= 0)
            return false;
        snprintf(label, llen, "MSG");
        if (in->dnd && in->notify_count > 0)
            snprintf(value, vlen, "DND %d", in->notify_count);
        else if (in->dnd)
            snprintf(value, vlen, "DND");
        else
            snprintf(value, vlen, "%d", in->notify_count);
        return in->notify_count > 0 && !in->dnd;
    case BF_CLOCK: {
        time_t t = (time_t)in->now;
        struct tm tm;
        localtime_r(&t, &tm);
        strftime(value, vlen, in->seconds ? "%H:%M:%S" : "%H:%M", &tm);
        if (in->date) {
            char d[16];
            strftime(d, sizeof d, "%a %d", &tm);
            for (char *p = d; *p; p++)
                if (*p >= 'a' && *p <= 'z')
                    *p = (char)(*p - 32);
            snprintf(label, llen, "%s", d);
        }
        return false;
    }
    case BF_TRAY:
    case BF_COUNT:
        break;
    }
    return false;
}

int bar_wifi_level(const struct status *st)
{
    const struct wifi *w = &st->wifi;
    if (!w->present || !w->connected)
        return -1;
    if (w->signal_dbm) {
        int d = w->signal_dbm;
        return d >= -55 ? 4 : d >= -67 ? 3 : d >= -75 ? 2 : d >= -85 ? 1 : 0;
    }
    if (w->quality >= 0)
        return w->quality >= 80 ? 4 : w->quality >= 55 ? 3 : w->quality >= 30 ? 2
             : w->quality >= 10 ? 1 : 0;
    return -1;
}

/* ---------- drawing ---------- */

static void push_rect(struct deco *d, int x, int y, int w, int h, uint32_t c)
{
    if (w <= 0 || h <= 0 || c == THEME_NONE)
        return;
    if (d->n == d->cap) {
        size_t cap = d->cap ? d->cap * 2 : 64;
        struct deco_op *a = realloc(d->ops, cap * sizeof *a);
        if (!a)
            return;
        d->ops = a;
        d->cap = cap;
    }
    d->ops[d->n++] = (struct deco_op){ .type = DOP_RECT, .color = c, .r = { x, y, w, h } };
}

static void push_text(struct deco *d, const char *s, int x, int baseline, int clip, uint32_t c)
{
    if (!*s || clip <= 0)
        return;
    if (d->n == d->cap) {
        size_t cap = d->cap ? d->cap * 2 : 64;
        struct deco_op *a = realloc(d->ops, cap * sizeof *a);
        if (!a)
            return;
        d->ops = a;
        d->cap = cap;
    }
    d->ops[d->n++] = (struct deco_op){ .type = DOP_TEXT, .color = c, .r = { x, baseline, clip, 0 },
                                       .text = d->strings.len };
    buf_append(&d->strings, s, strlen(s) + 1);
}

static void minimap(struct deco *d, const struct theme *t, const struct bar_input *in,
                    int x, int y, int cw, int ch, int gapx)
{
    for (int i = 0; i < 9; i++) {
        int cx = x + (i % 3) * (cw + gapx), cy = y + (i / 3) * (ch + gapx);
        switch (in->cells[i]) {
        case CELL_OUT:
            break;
        case CELL_EMPTY:
            push_rect(d, cx, cy, cw, 1, t->bar_label);
            push_rect(d, cx, cy + ch - 1, cw, 1, t->bar_label);
            push_rect(d, cx, cy, 1, ch, t->bar_label);
            push_rect(d, cx + cw - 1, cy, 1, ch, t->bar_label);
            break;
        case CELL_WINDOWS:
            push_rect(d, cx, cy, cw, ch, t->bar_label);
            break;
        case CELL_CURRENT:
            push_rect(d, cx, cy, cw, ch, t->bar_text);
            break;
        case CELL_ALERT:
            push_rect(d, cx, cy, cw, ch, t->alert);
            break;
        }
    }
}

/* Four bars of rising height, lit up to the signal level. */
static int meter_width(const struct bar_metrics *m)
{
    int bw = m->ascent / 5 > 2 ? m->ascent / 5 : 2;
    return 4 * bw + 3 * (bw / 2 > 1 ? bw / 2 : 1);
}

static void meter(struct deco *d, const struct theme *t, const struct bar_metrics *m,
                  int x, int baseline, int level)
{
    int bw = m->ascent / 5 > 2 ? m->ascent / 5 : 2;
    int gap = bw / 2 > 1 ? bw / 2 : 1;
    int h = m->ascent;
    uint32_t lit = level <= 1 ? t->alert : t->bar_text;
    for (int i = 0; i < 4; i++) {
        int bh = h * (i + 1) / 4;
        push_rect(d, x + i * (bw + gap), baseline - bh, bw, bh, i < level ? lit : t->bar_label);
    }
}

static bool vertical(enum bar_side s)
{
    return s == BAR_LEFT || s == BAR_RIGHT;
}

int bar_thickness(const struct theme *t, const struct bar_metrics *m, enum bar_side side,
                  const struct bar_fields *f, deco_measure_fn measure, void *mctx)
{
    if (side == BAR_NONE)
        return 0;
    if (!vertical(side))
        return m->line + 2 * m->pad + m->border;
    /* Stacked: as narrow as the widest reading (traffic like "▼340k");
     * the clock is split over two lines so it doesn't set the width. */
    int a = measure(mctx, DOWN "340k"), b = measure(mctx, "00:00");
    return (a > b ? a : b) + m->pad + m->border;
}

void bar_build(struct deco *d, const struct theme *t, const struct bar_metrics *m,
               enum bar_side side, struct rect r, const struct bar_fields *f,
               const struct bar_input *in, deco_measure_fn measure, void *mctx,
               int *tray_x, int *tray_y)
{
    d->n = 0;
    buf_clear(&d->strings);
    *tray_x = *tray_y = -1;
    if (side == BAR_NONE)
        return;
    push_rect(d, r.x, r.y, r.w, r.h, t->bar_bg);
    /* The rule along the edge that faces the windows. */
    switch (side) {
    case BAR_TOP: push_rect(d, r.x, r.y + r.h - m->border, r.w, m->border, t->bar_border); break;
    case BAR_BOTTOM: push_rect(d, r.x, r.y, r.w, m->border, t->bar_border); break;
    case BAR_LEFT: push_rect(d, r.x + r.w - m->border, r.y, m->border, r.h, t->bar_border); break;
    case BAR_RIGHT: push_rect(d, r.x, r.y, m->border, r.h, t->bar_border); break;
    case BAR_NONE: break;
    }
    char label[96], value[96];

    if (!vertical(side)) {
        int inner_y = side == BAR_TOP ? r.y : r.y + m->border;
        int h = r.h - m->border;
        int base = inner_y + (h + m->ascent) / 2 - 1;
        int x = r.x + m->pad;
        /* Left: the grid. Right: everything else, then the tray. */
        int right_end = r.x + r.w - m->pad;
        for (int i = 0; i < f->n; i++) {
            if (f->f[i] != BF_GRID)
                continue;
            int ch = (h - 2 * m->pad - 4) / 3;
            if (ch < 3)
                ch = 3;
            int cw = ch * 2;
            minimap(d, t, in, x, inner_y + (h - (3 * ch + 4)) / 2, cw, ch, 2);
            x += 3 * cw + 4 + m->pad * 2;
            bar_field_text(BF_GRID, in, label, sizeof label, value, sizeof value);
            push_text(d, label, x, base, right_end - x, t->bar_text);
            x += measure(mctx, label);
            if (*value) {
                push_text(d, t->title_separator, x, base, right_end - x, t->bar_label);
                x += measure(mctx, t->title_separator);
                push_text(d, value, x, base, right_end - x, t->bar_text);
                x += measure(mctx, value);
            }
            x += m->pad * 2;
        }
        /* Tray goes at the far right. */
        int tray_w = 0;
        for (int i = 0; i < f->n; i++)
            if (f->f[i] == BF_TRAY && in->tray_count > 0)
                tray_w = in->tray_count * (in->tray_icon + m->pad) ;
        if (tray_w) {
            *tray_x = right_end - tray_w + m->pad;
            *tray_y = inner_y + (h - in->tray_icon) / 2;
            right_end -= tray_w;
        }
        /* Measure the right group, then draw it right-aligned. */
        int sepw = measure(mctx, t->separator);
        int total = 0, count = 0;
        for (int i = 0; i < f->n; i++) {
            if (f->f[i] == BF_GRID || f->f[i] == BF_TRAY)
                continue;
            bar_field_text(f->f[i], in, label, sizeof label, value, sizeof value);
            if (!*label && !*value)
                continue;
            total += (count ? sepw : 0) + measure(mctx, label) + (*label && *value ? measure(mctx, " ") : 0) +
                     measure(mctx, value);
            if (f->f[i] == BF_WIFI && bar_wifi_level(in->st) >= 0)
                total += meter_width(m) + measure(mctx, " ");
            count++;
        }
        int rx = right_end - total;
        if (rx < x)
            rx = x;
        count = 0;
        for (int i = 0; i < f->n; i++) {
            if (f->f[i] == BF_GRID || f->f[i] == BF_TRAY)
                continue;
            bool alert = bar_field_text(f->f[i], in, label, sizeof label, value, sizeof value);
            if (!*label && !*value)
                continue;
            if (count++) {
                push_text(d, t->separator, rx, base, right_end - rx, t->bar_label);
                rx += sepw;
            }
            if (*label) {
                push_text(d, label, rx, base, right_end - rx, t->bar_label);
                rx += measure(mctx, label) + (*value ? measure(mctx, " ") : 0);
            }
            int level = f->f[i] == BF_WIFI ? bar_wifi_level(in->st) : -1;
            if (level >= 0) {
                meter(d, t, m, rx, base, level);
                rx += meter_width(m) + measure(mctx, " ");
            }
            push_text(d, value, rx, base, right_end - rx, alert ? t->alert : t->bar_text);
            rx += measure(mctx, value);
        }
        return;
    }

    /* Stacked side bar: centered blocks (a dim label, then bright value
     * lines) divided by rules with equal space on both sides; the clock
     * sits at the bottom. */
    int inner_x = side == BAR_LEFT ? r.x : r.x + m->border;
    int w = r.w - m->border;
    int gap = m->pad;                       /* space above and below a rule */
    int clip = w - 2;
    int y = r.y + gap;
    struct vctx { struct deco *d; int inner_x, w, clip; deco_measure_fn measure; void *mctx; }
        vc = { d, inner_x, w, clip, measure, mctx };
#define CENTER(s, yy, color) do { \
        int cx_ = vc.inner_x + (vc.w - vc.measure(vc.mctx, (s))) / 2; \
        if (cx_ < vc.inner_x + 1) cx_ = vc.inner_x + 1; \
        push_text(vc.d, (s), cx_, (yy) + m->ascent, vc.inner_x + vc.w - cx_, (color)); \
    } while (0)
#define RULE(yy) push_rect(d, inner_x + gap / 2, (yy), w - gap, 1, t->bar_label)
    for (int i = 0; i < f->n; i++) {
        enum bar_field bf = f->f[i];
        if (bf == BF_CLOCK || bf == BF_TRAY)
            continue;
        if (bf == BF_GRID) {
            int cw = (w - 2 * (gap / 2) - 4) / 3;
            int ch = cw * 3 / 5;
            int mx = inner_x + (w - (3 * cw + 4)) / 2;
            minimap(d, t, in, mx, y, cw, ch, 2);
            y += 3 * ch + 4 + gap / 2;
            bar_field_text(BF_GRID, in, label, sizeof label, value, sizeof value);
            CENTER(label, y, t->bar_text);
            y += m->line;
            if (*value) {
                CENTER(value, y, t->bar_text);
                y += m->line;
            }
        } else {
            bool alert = bar_field_text(bf, in, label, sizeof label, value, sizeof value);
            if (!*label && !*value)
                continue;
            CENTER(label, y, t->bar_label);
            y += m->line;
            int level = bf == BF_WIFI ? bar_wifi_level(in->st) : -1;
            if (level >= 0) {
                meter(d, t, m, inner_x + (w - meter_width(m)) / 2, y + m->ascent, level);
                y += m->line;
            }
            /* Values wrap at spaces, one reading per line. */
            char *save = NULL, *tok = strtok_r(value, " ", &save);
            while (tok) {
                CENTER(tok, y, alert ? t->alert : t->bar_text);
                y += m->line;
                tok = strtok_r(NULL, " ", &save);
            }
        }
        y += gap / 2;
        RULE(y);
        y += gap / 2 + 1;
    }
    int bottom = r.y + r.h - gap;
    for (int i = 0; i < f->n; i++) {
        if (f->f[i] == BF_CLOCK) {
            /* Hours:minutes bright, then seconds, weekday and day of month
             * dim, one per line, so the clock doesn't widen the bar. */
            struct bar_input ci = *in;
            ci.seconds = false;
            bar_field_text(BF_CLOCK, &ci, label, sizeof label, value, sizeof value);
            char secs[16] = "";
            if (in->seconds) {
                time_t tt = (time_t)in->now;
                struct tm tm;
                localtime_r(&tt, &tm);
                snprintf(secs, sizeof secs, ":%02d", tm.tm_sec);
            }
            if (*label) {
                /* "MON 01": the day under the weekday. */
                char *day = strchr(label, ' ');
                if (day) {
                    *day++ = '\0';
                    bottom -= m->line;
                    CENTER(day, bottom, t->bar_label);
                }
                bottom -= m->line;
                CENTER(label, bottom, t->bar_label);
            }
            if (*secs) {
                bottom -= m->line;
                CENTER(secs, bottom, t->bar_label);
            }
            bottom -= m->line;
            CENTER(value, bottom, t->bar_text);
            bottom -= gap / 2 + 1;
            RULE(bottom);
            bottom -= gap / 2;
        }
        if (f->f[i] == BF_TRAY && in->tray_count > 0) {
            /* Icons stack upward above the clock, centered. */
            int th = in->tray_count * (in->tray_icon + gap) - gap;
            *tray_x = inner_x + (w - in->tray_icon) / 2;
            *tray_y = bottom - th;
            bottom -= th + gap;
        }
    }
#undef CENTER
#undef RULE
}

/* ---------- what changed ---------- */
static bool op_same(const struct deco *a, const struct deco_op *x, const struct deco *b,
                    const struct deco_op *y)
{
    if (x->type != y->type || x->color != y->color || x->r.x != y->r.x || x->r.y != y->r.y ||
        x->r.w != y->r.w || x->r.h != y->r.h)
        return false;
    if (x->type == DOP_TRI)
        return !memcmp(x->pts, y->pts, sizeof x->pts);
    if (x->type == DOP_TEXT)
        return !strcmp(deco_text(a, x), deco_text(b, y));
    return true;
}
/* The span an operation covers along the bar: x for a top or bottom bar,
 * y for a side bar. */
static void op_span(const struct deco *d, const struct deco_op *op, const struct bar_metrics *m,
                    bool vert, deco_measure_fn measure, void *mctx, int *lo, int *hi)
{
    switch (op->type) {
    case DOP_RECT:
        *lo = vert ? op->r.y : op->r.x;
        *hi = *lo + (vert ? op->r.h : op->r.w);
        return;
    case DOP_TRI:
        *lo = *hi = op->pts[vert ? 1 : 0];
        for (int i = vert ? 1 : 0; i < 6; i += 2) {
            if (op->pts[i] < *lo) *lo = op->pts[i];
            if (op->pts[i] > *hi) *hi = op->pts[i];
        }
        return;
    case DOP_TEXT:
        if (vert) {
            /* r.y is the baseline. */
            *lo = op->r.y - m->ascent;
            *hi = *lo + m->line;
        } else {
            int w = measure(mctx, deco_text(d, op));
            *lo = op->r.x;
            *hi = op->r.x + (w < op->r.w ? w : op->r.w);
        }
        return;
    }
}
bool bar_changed_area(const struct deco *old, const struct deco *cur, const struct bar_metrics *m,
                      enum bar_side side, struct rect r, deco_measure_fn measure, void *mctx,
                      struct rect *out)
{
    bool vert = vertical(side);
    int lo = 0, hi = 0;
    bool any = false;
    size_t n = old->n > cur->n ? old->n : cur->n;
    for (size_t i = 0; i < n; i++) {
        const struct deco_op *a = i < old->n ? &old->ops[i] : NULL;
        const struct deco_op *b = i < cur->n ? &cur->ops[i] : NULL;
        if (a && b && op_same(old, a, cur, b))
            continue;
        /* Both the old drawing and the new one must be repainted. */
        for (int k = 0; k < 2; k++) {
            const struct deco *d = k ? cur : old;
            const struct deco_op *op = k ? b : a;
            if (!op)
                continue;
            int l = 0, h = 0;
            op_span(d, op, m, vert, measure, mctx, &l, &h);
            if (!any || l < lo) lo = l;
            if (!any || h > hi) hi = h;
            any = true;
        }
    }
    if (!any)
        return false;
    lo -= m->pad;
    hi += m->pad;
    int start = vert ? r.y : r.x, end = start + (vert ? r.h : r.w);
    if (lo < start) lo = start;
    if (hi > end) hi = end;
    if (hi <= lo) {
        /* Something changed but nothing drawn moved: repaint it all. */
        lo = start;
        hi = end;
    }
    *out = vert ? (struct rect){ r.x, lo, r.w, hi - lo } : (struct rect){ lo, r.y, hi - lo, r.h };
    return true;
}
unsigned bar_status_parts(const struct bar_fields *f)
{
    unsigned parts = 0;
    for (int i = 0; i < f->n; i++) {
        switch (f->f[i]) {
        case BF_CPU:        parts |= STATUS_CPU; break;
        case BF_MEM:        parts |= STATUS_MEM; break;
        case BF_DISK:       parts |= STATUS_DISK; break;
        case BF_TEMP:       parts |= STATUS_TEMP; break;
        case BF_WIFI:       parts |= STATUS_WIFI; break;
        case BF_VPN:        parts |= STATUS_VPN; break;
        case BF_BATTERY:    parts |= STATUS_BATTERY; break;
        case BF_BRIGHTNESS: parts |= STATUS_BACKLIGHT; break;
        /* The rest come from elsewhere (grid, libpulse, notifications,
         * the clock, the tray). */
        case BF_GRID: case BF_VOLUME: case BF_NOTIFY: case BF_CLOCK: case BF_TRAY:
        case BF_COUNT:
            break;
        }
    }
    return parts;
}

void bar_status_text(const struct status *st, char *out, size_t len)
{
    struct bar_input in = { .st = st };
    char label[96], value[96];
    size_t at = 0;
    if (!len)
        return;
    *out = '\0';
    for (int f = BF_CPU; f <= BF_BRIGHTNESS && at < len; f++) {
        bool alert = bar_field_text((enum bar_field)f, &in, label, sizeof label, value, sizeof value);
        int n = snprintf(out + at, len - at, "%s\x1f%s\x1f%d\x1e", label, value, alert);
        if (n < 0)
            break;
        at += (size_t)n;
    }
    if (at < len)
        snprintf(out + at, len - at, "%d", bar_wifi_level(st));
}
