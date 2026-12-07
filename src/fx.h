/* Effects and animation math with no X or GL calls: when effects are on,
 * how strong each one is, and where sliding things are at a given moment.
 * The compositor (comp.c) does the drawing.
 */
#ifndef DECKWM_FX_H
#define DECKWM_FX_H

#include <stdbool.h>

struct battery;
struct theme;

/* Effects on/off. `user` follows the config and `effects toggle`; a low
 * battery switches effects off once and puts them back when the battery
 * recovers (charger plugged in), unless the user changed them meanwhile. */
struct fx_policy {
    bool user;          /* what the user asked for */
    bool auto_off;      /* switched off by the battery rule */
    bool low;           /* battery currently below the threshold */
};

void fx_policy_init(struct fx_policy *p, bool enabled);
/* `effects on|off|toggle`. */
void fx_policy_set(struct fx_policy *p, bool on);
/* Feed the latest battery reading. threshold_pct 0 = never switch off.
 * Returns true if `user` changed. */
bool fx_policy_battery(struct fx_policy *p, const struct battery *b, int threshold_pct);

/* Shader parameters for a theme's `effect` strengths (0-10, 1 = the
 * reference look). All zero = nothing to draw. */
struct fx_params {
    float scan_dark;    /* darkening of the darkest scanline row, 0-0.9 */
    int scan_period;    /* scanline spacing, px */
    float glow;         /* bloom mix */
    float vignette;     /* darkening at the corners, 0-0.9 */
};

/* For one output at UI scale `scale`. */
struct fx_params fx_params_for(const struct theme *t, double scale);
bool fx_params_any(const struct fx_params *p);

/* Ease-out cubic: fast start, gentle stop. t is clamped to 0-1. */
double fx_ease(double t);

/* A node switch slides the old view out and the new one in, in the
 * direction of travel (dx, dy are -1, 0 or 1). At eased progress e, the
 * old view is drawn shifted by *old and the new one by *new, in px, for
 * a region w x h. */
void fx_slide_offsets(int dx, int dy, int w, int h, double e, int *old_x, int *old_y,
                      int *new_x, int *new_y);

#endif
