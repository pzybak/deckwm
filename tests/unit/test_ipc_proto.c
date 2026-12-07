#include "ipc_proto.h"
#include "test.h"

#include <stdlib.h>

TEST(header_roundtrip)
{
    uint8_t h[IPC_HEADER_SIZE];
    ipc_write_header(h, 0x00A10203, IPC_GET_TREE);
    CHECK(!memcmp(h, "DKWM", 4));
    CHECK_EQ_INT(h[4], 0x03); /* little endian */
    CHECK_EQ_INT(h[6], 0xA1);
    uint32_t len = 0, type = 0;
    CHECK_EQ_INT(ipc_read_header(h, sizeof h, &len, &type), IPC_PARSE_OK);
    CHECK_EQ_INT(len, 0x00A10203);
    CHECK_EQ_INT(type, IPC_GET_TREE);
}

TEST(header_errors)
{
    uint8_t h[IPC_HEADER_SIZE];
    uint32_t len, type;
    ipc_write_header(h, 10, 0);
    CHECK_EQ_INT(ipc_read_header(h, 11, &len, &type), IPC_PARSE_SHORT);
    h[0] = 'X';
    CHECK_EQ_INT(ipc_read_header(h, sizeof h, &len, &type), IPC_PARSE_BAD_MAGIC);
    ipc_write_header(h, IPC_MAX_PAYLOAD + 1, 0);
    CHECK_EQ_INT(ipc_read_header(h, sizeof h, &len, &type), IPC_PARSE_TOO_LARGE);
}

TEST(type_names)
{
    CHECK_EQ_INT(ipc_type_from_name("get_tree"), IPC_GET_TREE);
    CHECK_EQ_INT(ipc_type_from_name("command"), IPC_COMMAND);
    CHECK_EQ_INT(ipc_type_from_name("nope"), -1);
    CHECK_EQ_STR(ipc_type_name(IPC_GET_GRID), "get_grid");
    CHECK(ipc_type_name(999) == NULL);
}

TEST(socket_path)
{
    char p[108], d[256];
    setenv("XDG_RUNTIME_DIR", "/run/user/1000", 1);
    CHECK_EQ_INT(ipc_socket_path(":0", p, sizeof p, d, sizeof d), 0);
    CHECK_EQ_STR(p, "/run/user/1000/deckwm/ipc-:0");
    CHECK_EQ_STR(d, "/run/user/1000/deckwm");
    CHECK_EQ_INT(ipc_socket_path("/tmp/launch/org:0", p, sizeof p, NULL, 0), 0);
    CHECK_EQ_STR(p, "/run/user/1000/deckwm/ipc-_tmp_launch_org:0");
    CHECK_EQ_INT(ipc_socket_path(":0", p, 10, NULL, 0), -1);
}

int main(void)
{
    RUN(header_roundtrip);
    RUN(header_errors);
    RUN(type_names);
    RUN(socket_path);
    return test_summary();
}
