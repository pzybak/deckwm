/* Shared by the lock screen helpers (auth_deckwm and saver_deckwm) that
 * xsecurelock runs: the window under $XSCREENSAVER_WINDOW, monitors,
 * deckwm's config, theme and fonts, the keyboard's state, rendering, and
 * the state file deckwm and the helpers share.
 */
#ifndef DECKWM_LOCKHELPER_H
#define DECKWM_LOCKHELPER_H

#include "config.h"
#include "deco.h"
#include "lockui.h"
#include "raster.h"
#include "theme.h"

#include <stdbool.h>
#include <xcb/xcb.h>

#define LH_MAX_MONITORS 8

struct lh {
    xcb_connection_t *conn;
    xcb_screen_t *screen;
    xcb_window_t parent, win;
    bool mapped_parent;
    xcb_gcontext_t gc;
    int w, h;
    struct rect mon[LH_MAX_MONITORS];
    int nmon;
    double dpi;
    struct config *cfg;
    struct theme *theme;
    struct font *small, *big;
    struct lock_metrics m;
    struct fx_params fx;
    struct image img;
    struct deco ops_small, ops_big;
};

/* Connect, find the window to draw under, load config/theme/fonts.
 * per_monitor: lay out on every monitor inside the window (the auth
 * helper's window spans the screen; a saver's is one monitor). */
bool lh_init(struct lh *h, bool per_monitor);
void lh_fini(struct lh *h);
/* Lay out and show a view on every monitor (shake/drift in the view). */
void lh_draw(struct lh *h, const struct lock_view *v);

/* Keyboard: is Caps Lock on, the current layout's short name, and
 * switching to the next layout. */
bool lh_caps(struct lh *h);
void lh_layout(struct lh *h, char *out, size_t len);
void lh_next_layout(struct lh *h);

/* The status line: battery and missed notifications. */
void lh_status(char *out, size_t len, const struct theme *t, int missed);

#endif
