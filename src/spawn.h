#ifndef DECKWM_SPAWN_H
#define DECKWM_SPAWN_H

#include <sys/types.h>

/* Run `cmd` with /bin/sh -c in a new session, detached from deckwm's
 * signal mask. Returns the child's pid, or -1. */
pid_t spawn_shell(const char *cmd);

/* Run argv directly (no shell). Returns the child's pid, or -1. */
pid_t spawn_argv(char *const argv[]);

#endif
