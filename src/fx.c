#include "fx.h"
#include "status.h"
#include "theme.h"

#include <math.h>

void fx_policy_init(struct fx_policy *p, bool enabled)
{
    *p = (struct fx_policy){ .user = enabled };
}

void fx_policy_set(struct fx_policy *p, bool on)
{
    p->user = on;
    /* The user decided: don't undo it when the battery recovers. */
    p->auto_off = false;
}

bool fx_policy_battery(struct fx_policy *p, const struct battery *b, int threshold_pct)
{
    bool low = threshold_pct > 0 && b && b->present && b->state == BAT_DISCHARGING &&
               b->percent <= threshold_pct;
    bool changed = false;
    if (low && !p->low && p->user) {
        p->user = false;
        p->auto_off = true;
        changed = true;
    } else if (!low && p->low && p->auto_off) {
        p->user = true;
        p->auto_off = false;
        changed = true;
    }
    p->low = low;
    return changed;
}

static float clampf(double v, double lo, double hi)
{
    return (float)(v < lo ? lo : v > hi ? hi : v);
}

struct fx_params fx_params_for(const struct theme *t, double scale)
{
    struct fx_params p = { 0 };
    if (!t)
        return p;
    if (scale <= 0)
        scale = 1;
    /* Strength 1: the darkest row of each scanline is 30% darker. */
    p.scan_dark = clampf(0.30 * t->scanlines, 0, 0.9);
    /* About one scanline per 0.5 mm, like a small CRT; never below 2 px
     * or the pattern turns into flat dimming. */
    p.scan_period = (int)lround(3.0 * scale);
    if (p.scan_period < 2)
        p.scan_period = 2;
    p.glow = clampf(0.35 * t->glow, 0, 3);
    p.vignette = clampf(0.35 * t->vignette, 0, 0.9);
    return p;
}

bool fx_params_any(const struct fx_params *p)
{
    return p->scan_dark > 0 || p->glow > 0 || p->vignette > 0;
}

double fx_ease(double t)
{
    if (t <= 0)
        return 0;
    if (t >= 1)
        return 1;
    double u = 1 - t;
    return 1 - u * u * u;
}

void fx_slide_offsets(int dx, int dy, int w, int h, double e, int *old_x, int *old_y,
                      int *new_x, int *new_y)
{
    /* Moving right means the view travels right, so content moves left:
     * the old view leaves to the left and the new one enters from the
     * right. */
    double ox = -dx * e * w, oy = -dy * e * h;
    *old_x = (int)lround(ox);
    *old_y = (int)lround(oy);
    *new_x = (int)lround(ox + dx * w);
    *new_y = (int)lround(oy + dy * h);
}
