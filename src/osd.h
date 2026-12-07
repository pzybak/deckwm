/* The on-screen readout for laptop keys (volume, mic, brightness, Wi-Fi,
 * display): drawing operations only, no X. laptop.c decides what to
 * show and when.
 */
#ifndef DECKWM_OSD_H
#define DECKWM_OSD_H

#include "deco.h"
#include "theme.h"

#include <stdbool.h>

struct osd_view {
    const char *tag;        /* "VOL", "MIC", "BRT", "WI-FI", "DISP" */
    const char *line1;      /* "SPEAKERS ░ Built-in Audio" */
    const char *value;      /* right of line1, e.g. "70%" or "150% max"; may be NULL */
    const char *badge;      /* alert block instead of the value: "MUTED"; may be NULL */
    const char *line2;      /* text under line1 when there is no meter; may be NULL */
    int max;                /* meter range in percent (100, 150); 0 = no meter */
    int level;              /* meter value, percent */
    bool dark;              /* meter shown unlit (muted) */
};

struct osd_metrics {
    int pad, ascent, line, border;
};

/* Size for a view; the width is fixed per kind of meter so the readout
 * doesn't jump while the value changes. */
void osd_size(const struct osd_metrics *m, const struct osd_view *v, deco_measure_fn measure,
              void *mctx, int *w, int *h);
void osd_build(struct deco *d, const struct theme *t, const struct osd_metrics *m,
               struct rect r, const struct osd_view *v, deco_measure_fn measure, void *mctx);

/* Meter segments are 5% each; those past 100% are drawn in the alert
 * color (boosted sound distorts). */
#define OSD_SEGMENT_PERCENT 5

#endif
