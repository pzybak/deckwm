/* IPC server: a Unix socket that answers deckwm-msg and other tools. */
#ifndef DECKWM_IPC_H
#define DECKWM_IPC_H

#include "buf.h"
#include "loop.h"

#include <stdbool.h>
#include <stdint.h>

/* Called for each request. Writes a JSON document to `reply` and returns
 * true, or returns false to answer later with ipc_reply_later() (the
 * client's further requests wait until then). */
typedef bool (*ipc_handler)(uint32_t type, const char *payload, size_t len,
                            struct buf *reply);

/* Create and listen on the socket for `display`. Returns 0 or -1. */
int ipc_init(struct loop *loop, const char *display, ipc_handler handler);
void ipc_fini(void);
const char *ipc_path(void);

/* Inside the handler: an id for the client being served (never 0). */
uint64_t ipc_current_client(void);
/* Answer a deferred request. Does nothing if the client has gone. */
void ipc_reply_later(uint64_t client, uint32_t type, const struct buf *reply);
/* Called when a client with a deferred request disconnects. */
void ipc_set_gone_hook(void (*hook)(uint64_t client));

#endif
