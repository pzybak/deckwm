/* IPC server: a Unix socket that answers deckwm-msg and other tools. */
#ifndef DECKWM_IPC_H
#define DECKWM_IPC_H

#include "buf.h"
#include "loop.h"

#include <stdbool.h>
#include <stdint.h>

/* Called for each request. Must write a JSON document to `reply`. */
typedef void (*ipc_handler)(uint32_t type, const char *payload, size_t len,
                            struct buf *reply);

/* Create and listen on the socket for `display`. Returns 0 or -1. */
int ipc_init(struct loop *loop, const char *display, ipc_handler handler);
void ipc_fini(void);
const char *ipc_path(void);

#endif
