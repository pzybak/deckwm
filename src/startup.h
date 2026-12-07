/* The startup profile at login: build each node's layout with slots
 * waiting for their windows, start the apps, and put each new window in
 * the first waiting slot it matches (by launched process, then by
 * class). Slots that nothing fills within `profile timeout` go away.
 * Also `:snapshot`, which writes the current layout as a profile.
 */
#ifndef DECKWM_STARTUP_H
#define DECKWM_STARTUP_H

#include "bootui.h"
#include "deco.h"

#include <stdbool.h>
#include <stddef.h>

struct client;
struct font;
struct json_writer;

/* What a waiting tiled slot (a placeholder con) is waiting for. */
struct con_match {
    char *app;
};

/* Apply wm.config's profile (at login only, not after a restart). */
void startup_apply(void);
/* A new window: true if it went into a waiting slot (placed, not yet
 * arranged or focused). */
bool startup_claim(struct client *c);
/* Drop every waiting slot (before exit). */
void startup_fini(void);

/* Slots of the profile: total, filled, waiting. */
void startup_counts(size_t *total, size_t *filled, size_t *waiting);
/* The boot panel's profile line. False if there is no profile. */
bool startup_check(struct check *out, const char *sep);

/* `:snapshot`: write the current layout to the profile file. On success
 * *msg (malloc'd) says what was saved; on failure *err (malloc'd). */
bool startup_snapshot(char **msg, char **err);

/* For the compositor: waiting slots on shown nodes, or NULL. */
const struct deco *startup_ops(struct font **font);

void startup_dump(struct json_writer *w);

#endif
