#ifndef DECKWM_QUERY_H
#define DECKWM_QUERY_H

#include "buf.h"

#include <stddef.h>
#include <stdint.h>

/* ipc_handler implementation for the WM. */
void query_handle_ipc(uint32_t type, const char *payload, size_t len,
                      struct buf *reply);

#endif
