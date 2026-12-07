/* deckwm IPC wire format, shared by the WM and deckwm-msg.
 *
 * Every message, in both directions, is a 12-byte header followed by the
 * payload:
 *     "DKWM"  4 bytes magic
 *     uint32  payload length (little endian)
 *     uint32  message type   (little endian)
 * Requests carry a command string (COMMAND) or nothing (GET_*). Replies
 * use the request's type and carry JSON.
 */
#ifndef DECKWM_IPC_PROTO_H
#define DECKWM_IPC_PROTO_H

#include <stddef.h>
#include <stdint.h>

#define IPC_MAGIC "DKWM"
#define IPC_HEADER_SIZE 12
#define IPC_MAX_PAYLOAD (16u * 1024u * 1024u)

enum ipc_type {
    IPC_COMMAND = 0,
    IPC_GET_TREE = 1,
    IPC_GET_OUTPUTS = 2,
    IPC_GET_GRID = 3,
    IPC_GET_STATUS = 4,
    IPC_GET_VERSION = 5,
    IPC_GET_DIAG = 6,
    /* dmenu: payload {"prompt": S, "items": [S...]}; the reply comes once
     * the user picks: {"success": true, "selection": S}, or success false
     * when cancelled. */
    IPC_DMENU = 7,
    IPC_TYPE_COUNT
};

const char *ipc_type_name(uint32_t type);
/* Returns the type for a name such as "get_tree", or -1. */
int ipc_type_from_name(const char *name);

void ipc_write_header(uint8_t out[IPC_HEADER_SIZE], uint32_t len, uint32_t type);

enum ipc_parse {
    IPC_PARSE_OK,         /* header valid, *len and *type set */
    IPC_PARSE_SHORT,      /* fewer than IPC_HEADER_SIZE bytes */
    IPC_PARSE_BAD_MAGIC,
    IPC_PARSE_TOO_LARGE,
};
enum ipc_parse ipc_read_header(const uint8_t *data, size_t avail,
                               uint32_t *len, uint32_t *type);

/* Default socket path for a display: $XDG_RUNTIME_DIR/deckwm/ipc-DISPLAY,
 * falling back to /tmp/deckwm-UID/ when XDG_RUNTIME_DIR is unset. Writes
 * the directory to dir (if non-NULL). Returns 0, or -1 if it won't fit. */
int ipc_socket_path(const char *display, char *path, size_t pathlen,
                    char *dir, size_t dirlen);

#endif
