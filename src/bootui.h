/* Drawing for the boot check panel (and :diag), and for profile slots
 * still waiting for their window. Drawing operations only, no X; boot.c
 * gathers the checks and startup.c the slots.
 */
#ifndef DECKWM_BOOTUI_H
#define DECKWM_BOOTUI_H

#include "deco.h"
#include "theme.h"

#include <stdbool.h>
#include <stddef.h>

enum check_state { CHECK_WAIT, CHECK_OK, CHECK_WARN, CHECK_FAIL, CHECK_NOTE };

struct check {
    enum check_state state;
    char label[16];         /* "config", "display"... */
    char text[200];
};

struct boot_view {
    const char *title;      /* header: version, user@host, display, time */
    const struct check *checks;
    size_t n;
    const char *foot_left, *foot_right;
};

struct boot_metrics {
    int pad, ascent, line, border;
};

/* The tag shown for a state: "OK", "WARN", "FAIL", "..", or "". */
const char *check_tag(enum check_state s);

/* Size for a view: a fixed width (about 64 characters of text) so the
 * panel doesn't jump as lines change; one row per check. */
void bootui_size(const struct boot_metrics *m, const struct boot_view *v,
                 deco_measure_fn measure, void *mctx, int *w, int *h);
void bootui_build(struct deco *d, const struct theme *t, const struct boot_metrics *m,
                  struct rect r, const struct boot_view *v, deco_measure_fn measure, void *mctx);

/* A tiled slot waiting for its window: a dashed outline with two lines
 * of text in the middle. Appends to d (does not clear it). */
void bootui_slot(struct deco *d, const struct theme *t, const struct boot_metrics *m,
                 struct rect r, const char *line1, const char *line2,
                 deco_measure_fn measure, void *mctx);

#endif
