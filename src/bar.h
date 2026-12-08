/* The bar: a list of drawing operations (shared with deco.h) built from
 * status, grid and theme. No GL or X here. */
#ifndef DECKWM_BAR_H
#define DECKWM_BAR_H

#include "deco.h"
#include "status.h"
#include "theme.h"

enum bar_field {
    BF_GRID,            /* 3x3 minimap and the node's name */
    BF_CPU, BF_MEM, BF_DISK, BF_TEMP,
    BF_WIFI, BF_VPN, BF_BATTERY, BF_VOLUME, BF_BRIGHTNESS,
    BF_NOTIFY,          /* unread notifications / do-not-disturb */
    BF_CLOCK,
    BF_TRAY,
    BF_COUNT
};

enum bar_side { BAR_TOP, BAR_BOTTOM, BAR_LEFT, BAR_RIGHT, BAR_NONE };

#define BAR_MAX_FIELDS 16

struct bar_fields {
    enum bar_field f[BAR_MAX_FIELDS];
    int n;
};

/* Minimap cell states. */
enum cell { CELL_OUT, CELL_EMPTY, CELL_WINDOWS, CELL_CURRENT, CELL_ALERT };

struct bar_input {
    const struct status *st;
    enum cell cells[9];         /* row-major, the current node in the middle */
    const char *coords, *name;  /* "4,3", node name or NULL */
    int notify_count;
    bool dnd;
    bool seconds, date;
    long now;                   /* time_t */
    int tray_count, tray_icon;  /* icons and their size in px */
};

struct bar_metrics {
    int pad, ascent, line;      /* line = text line height */
    int border;
};

/* Thickness of a bar on this side: height for top/bottom, width for
 * left/right (which depends on the fields' text). */
int bar_thickness(const struct theme *t, const struct bar_metrics *m, enum bar_side side,
                  const struct bar_fields *f, deco_measure_fn measure, void *mctx);

/* Build the bar in rect r. *tray_x, *tray_y receive where the first tray
 * icon goes (icons then run along the bar). */
void bar_build(struct deco *d, const struct theme *t, const struct bar_metrics *m,
               enum bar_side side, struct rect r, const struct bar_fields *f,
               const struct bar_input *in, deco_measure_fn measure, void *mctx,
               int *tray_x, int *tray_y);

/* Wi-Fi signal as 0-4 bars, or -1 when offline or unknown. */
int bar_wifi_level(const struct status *st);

/* Label and value of one field ("BAT", "74% ▼3h12"). Returns true if the
 * value is alerting (low battery, muted mic, hot CPU, ...). Empty label
 * and value mean the field has nothing to show. */
bool bar_field_text(enum bar_field f, const struct bar_input *in, char *label, size_t llen,
                    char *value, size_t vlen);

/* Where two builds of the same bar (side, rect r) look different: a
 * strip across the bar covering every operation that changed, with a pad
 * of slack for glyphs that reach past their advance. False (and *out
 * untouched) if they draw the same. */
bool bar_changed_area(const struct deco *old, const struct deco *cur, const struct bar_metrics *m,
                      enum bar_side side, struct rect r, deco_measure_fn measure, void *mctx,
                      struct rect *out);
/* The status readings (CPU through brightness) as the bar shows them, in
 * one string: if it is the same as before, those fields look the same. */
void bar_status_text(const struct status *st, char *out, size_t len);
/* The status parts (STATUS_*) the fields show, so only those are read. */
unsigned bar_status_parts(const struct bar_fields *f);
bool bar_field_from_name(const char *s, enum bar_field *out);
bool bar_side_from_name(const char *s, enum bar_side *out);

#endif
