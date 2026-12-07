/* The lock screen's layout, no X: the password screen and the idle
 * screen as deco operations, in two lists because the clock uses a large
 * font. The helpers (lockhelper.c) render them on the CPU.
 */
#ifndef DECKWM_LOCKUI_H
#define DECKWM_LOCKUI_H

#include "deco.h"
#include "theme.h"

#include <stdbool.h>
#include <stdint.h>

/* Cells in the password indicator. It lights a new random pattern on
 * every change, so it shows that you typed but not how much. */
#define LOCK_CELLS 8

struct lock_view {
    bool prompt;                /* password screen; else the idle screen */
    const char *user, *host;
    long since, now;            /* time_t: locked at, and now */
    const char *status;         /* "BAT 74% ▼3h12 ░ MSG 2", may be "" */
    const char *layout;         /* keyboard layout, "us" */
    const char *label;          /* "password" (or what PAM asks) */
    bool caps;
    bool empty;                 /* nothing typed */
    unsigned cells;             /* lit cells, LOCK_CELLS bits */
    bool busy;                  /* checking the password */
    const char *message;        /* from PAM, or "wrong password"; may be NULL */
    bool error;
    int failures;
    long last_failure;
    int shake;                  /* px the prompt is pushed sideways */
    int drift_x, drift_y;       /* idle screen: burn-in protection offset */
};

struct lock_metrics {
    int pad, border;
    int ascent, line;           /* small font */
    int big_ascent, big_line;   /* the clock's font */
};

/* small: everything but the clock; big: the clock. r is one monitor. */
void lock_build(struct deco *small, struct deco *big, const struct theme *t,
                const struct lock_metrics *m, struct rect r, const struct lock_view *v,
                deco_measure_fn measure, void *mctx, deco_measure_fn measure_big,
                void *mctx_big);

/* A new random pattern for the indicator: 2-6 cells, different from
 * `old`. `rnd` is any random number. */
unsigned lock_cells_next(unsigned old, uint32_t rnd);

/* $XDG_RUNTIME_DIR/deckwm/lock-state, shared by deckwm (which starts the
 * lock) and the helpers (which count failed tries). */
struct lock_state {
    long since;
    int failures;
    long last_failure;
    int missed;
};
void lock_state_path(char *out, size_t len);
bool lock_state_read(struct lock_state *s);
bool lock_state_write(const struct lock_state *s);

#endif
