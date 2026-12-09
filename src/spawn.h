#ifndef DECKWM_SPAWN_H
#define DECKWM_SPAWN_H

#include <stdbool.h>
#include <sys/types.h>

/* Run `cmd` with /bin/sh -c in a new session, detached from deckwm's
 * signal mask. Returns the child's pid, or -1. */
pid_t spawn_shell(const char *cmd);

/* The user's login shell: $SHELL, else the passwd entry, else /bin/sh
 * (only an absolute, executable path counts). */
const char *spawn_user_shell(void);
/* Run `cmd` with the user's shell -c (the console's `!` commands; config
 * exec lines stay /bin/sh). Returns the child's pid, or -1. */
pid_t spawn_user_shell_cmd(const char *cmd);
/* Run argv directly (no shell). Returns the child's pid, or -1. */
pid_t spawn_argv(char *const argv[]);

/* Is `pid` the launched process or started by it (shell wrappers fork)? */
bool spawn_descends_from(pid_t pid, pid_t ancestor);

#endif
