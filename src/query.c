/* Answers IPC requests: JSON dumps of WM state and command execution. */
#include "query.h"
#include "ipc_proto.h"
#include "json.h"
#include "wm.h"

#include <string.h>

static void dump_tree(struct json_writer *w)
{
    jw_obj_begin(w);
    jw_key(w, "clients");
    jw_arr_begin(w);
    struct client *c;
    list_for_each(c, &wm.clients, link) {
        jw_obj_begin(w);
        jw_key(w, "window");
        jw_int(w, c->win);
        jw_key(w, "geometry");
        jw_obj_begin(w);
        jw_key(w, "x"); jw_int(w, c->x);
        jw_key(w, "y"); jw_int(w, c->y);
        jw_key(w, "w"); jw_int(w, c->w);
        jw_key(w, "h"); jw_int(w, c->h);
        jw_obj_end(w);
        jw_obj_end(w);
    }
    jw_arr_end(w);
    jw_obj_end(w);
}

static void run_command(const char *cmd, struct json_writer *w)
{
    /* Placeholder until the command engine lands. */
    while (*cmd == ' ')
        cmd++;
    jw_obj_begin(w);
    if (!strcmp(cmd, "nop") || !*cmd) {
        jw_key(w, "success");
        jw_bool(w, true);
    } else {
        jw_key(w, "success");
        jw_bool(w, false);
        jw_key(w, "error");
        jw_str(w, "unknown command");
    }
    jw_obj_end(w);
}

void query_handle_ipc(uint32_t type, const char *payload, size_t len,
                      struct buf *reply)
{
    struct json_writer w;
    jw_init(&w, reply);
    switch (type) {
    case IPC_COMMAND:
        run_command(payload, &w);
        break;
    case IPC_GET_TREE:
        dump_tree(&w);
        break;
    case IPC_GET_VERSION:
        jw_obj_begin(&w);
        jw_key(&w, "version");
        jw_str(&w, DECKWM_VERSION);
        jw_obj_end(&w);
        break;
    default:
        jw_obj_begin(&w);
        jw_key(&w, "success");
        jw_bool(&w, false);
        jw_key(&w, "error");
        jw_str(&w, "not implemented yet");
        jw_obj_end(&w);
        break;
    }
}
