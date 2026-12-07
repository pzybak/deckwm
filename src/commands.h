/* The command engine. Keybindings, the console's `:` mode, IPC and the
 * config file all run commands through here.
 *
 * A command string may hold several commands separated by ';'.
 */
#ifndef DECKWM_COMMANDS_H
#define DECKWM_COMMANDS_H

#include "words.h"

#include <stdbool.h>

struct buf;

struct cmd_ctx {
    bool dry_run;           /* validate only, change nothing */
    struct buf *err;        /* error message for the failing command */
};

typedef bool (*cmd_fn)(struct cmd_ctx *ctx, const struct words *w);

struct cmd_def {
    const char *name;
    int min_args, max_args;     /* not counting the name; -1 = unlimited */
    cmd_fn fn;
    const char *usage;
};

/* Run a command chain. Stops at the first failing command. On failure
 * returns false and, if err is non-NULL, stores a malloc'd message. */
bool cmd_run(const char *text, char **err);
/* Validate without side effects. Same contract as cmd_run. */
bool cmd_check(const char *text, char **err);

/* For helpers: record an error message (printf-style). Always returns
 * false so handlers can `return cmd_fail(ctx, ...)`. */
bool cmd_fail(struct cmd_ctx *ctx, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));

/* Table of all commands, terminated by an entry with name == NULL. Used
 * for completion in the console. */
extern const struct cmd_def cmd_table[];

#endif
