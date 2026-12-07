/* In-place restart: save the layout, re-execute deckwm, rebuild.
 *
 * The state travels as JSON in a memfd whose number is passed with
 * --restore-fd. Windows are handed back to the root before exec (hidden
 * ones unmapped and left Iconic) and adopted again by the new process,
 * which puts each one back where it was.
 */
#ifndef DECKWM_RESTART_H
#define DECKWM_RESTART_H

#include <stdbool.h>

struct client;

/* Remember argv so restart can exec the same command line. */
void restart_set_argv(int argc, char **argv);

/* Save state, release windows and exec. Only returns on failure (after
 * logging); the session is left as it was. */
void restart_exec(void);

/* New process: read state from fd and build nodes with placeholders.
 * Call after the grid exists and before adopting windows. */
bool restart_load(int fd);
/* During adoption: put c where the saved state says. Returns true if c
 * was placed (as tiled, floating, scratchpad or ICE). */
bool restart_claim(struct client *c);
/* After adoption: drop placeholders nobody claimed, restore focus. */
void restart_finish(void);

#endif
