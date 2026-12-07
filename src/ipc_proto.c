#include "ipc_proto.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const char *const type_names[IPC_TYPE_COUNT] = {
    [IPC_COMMAND] = "command",
    [IPC_GET_TREE] = "get_tree",
    [IPC_GET_OUTPUTS] = "get_outputs",
    [IPC_GET_GRID] = "get_grid",
    [IPC_GET_STATUS] = "get_status",
    [IPC_GET_VERSION] = "get_version",
    [IPC_GET_DIAG] = "get_diag",
    [IPC_DMENU] = "dmenu",
};

const char *ipc_type_name(uint32_t type)
{
    return type < IPC_TYPE_COUNT ? type_names[type] : NULL;
}

int ipc_type_from_name(const char *name)
{
    for (int i = 0; i < IPC_TYPE_COUNT; i++)
        if (!strcmp(type_names[i], name))
            return i;
    return -1;
}

static void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static uint32_t get_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
           (uint32_t)p[3] << 24;
}

void ipc_write_header(uint8_t out[IPC_HEADER_SIZE], uint32_t len, uint32_t type)
{
    memcpy(out, IPC_MAGIC, 4);
    put_le32(out + 4, len);
    put_le32(out + 8, type);
}

enum ipc_parse ipc_read_header(const uint8_t *data, size_t avail,
                               uint32_t *len, uint32_t *type)
{
    if (avail < IPC_HEADER_SIZE)
        return IPC_PARSE_SHORT;
    if (memcmp(data, IPC_MAGIC, 4))
        return IPC_PARSE_BAD_MAGIC;
    *len = get_le32(data + 4);
    *type = get_le32(data + 8);
    if (*len > IPC_MAX_PAYLOAD)
        return IPC_PARSE_TOO_LARGE;
    return IPC_PARSE_OK;
}

int ipc_socket_path(const char *display, char *path, size_t pathlen,
                    char *dir, size_t dirlen)
{
    char d[256];
    const char *rt = getenv("XDG_RUNTIME_DIR");
    int n;
    if (rt && *rt)
        n = snprintf(d, sizeof d, "%s/deckwm", rt);
    else
        n = snprintf(d, sizeof d, "/tmp/deckwm-%u", (unsigned)getuid());
    if (n < 0 || (size_t)n >= sizeof d)
        return -1;

    /* Keep the display name filesystem-safe (":0.0" -> ":0.0", "/" -> "_"). */
    char disp[64];
    size_t i = 0;
    for (const char *s = display ? display : ""; *s && i < sizeof disp - 1; s++)
        disp[i++] = *s == '/' ? '_' : *s;
    disp[i] = '\0';
    if (!i)
        strcpy(disp, "default");

    n = snprintf(path, pathlen, "%s/ipc-%s", d, disp);
    if (n < 0 || (size_t)n >= pathlen)
        return -1;
    if (dir) {
        n = snprintf(dir, dirlen, "%s", d);
        if (n < 0 || (size_t)n >= dirlen)
            return -1;
    }
    return 0;
}
