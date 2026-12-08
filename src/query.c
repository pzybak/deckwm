/* Answers IPC requests: JSON dumps of WM state and command execution. */
#include "query.h"
#include "boot.h"
#include "commands.h"
#include "comp.h"
#include "deck.h"
#include "floating.h"
#include "gridmap.h"
#include "ipc.h"
#include "laptop.h"
#include "lock.h"
#include "notifyd.h"
#include "ipc_proto.h"
#include "json.h"
#include "startup.h"
#include "wm.h"

#include <stdlib.h>
#include <string.h>

static void dump_client(struct json_writer *w, const struct client *c)
{
    jw_obj_begin(w);
    jw_key(w, "window"); jw_int(w, c->win);
    jw_key(w, "class"); jw_str(w, c->class);
    jw_key(w, "instance"); jw_str(w, c->instance);
    jw_key(w, "title"); jw_str(w, c->title);
    jw_key(w, "focused"); jw_bool(w, c == wm.focus);
    jw_key(w, "floating"); jw_bool(w, c->floating);
    jw_key(w, "fullscreen"); jw_bool(w, c->fullscreen);
    jw_key(w, "urgent"); jw_bool(w, c->urgent);
    jw_key(w, "visible"); jw_bool(w, c->visible);
    jw_key(w, "pid"); jw_int(w, c->pid);
    jw_key(w, "frame"); jw_int(w, c->frame);
    jw_key(w, "transient_for"); jw_int(w, c->transient_for);
    static const char *const types[] = {
        "normal", "dialog", "utility", "toolbar", "splash", "menu",
        "notification", "dock", "desktop",
    };
    jw_key(w, "type"); jw_str(w, types[c->type]);
    jw_key(w, "ice"); jw_str(w, c->ice ? c->ice->name : NULL);
    jw_key(w, "scratchpad"); jw_bool(w, c->scratch);
    char tmp[16];
    jw_key(w, "node"); jw_str(w, c->node ? grid_coords(c->node, tmp, sizeof tmp) : NULL);
    jw_key(w, "geometry");
    jw_obj_begin(w);
    jw_key(w, "x"); jw_int(w, c->x);
    jw_key(w, "y"); jw_int(w, c->y);
    jw_key(w, "w"); jw_int(w, c->w);
    jw_key(w, "h"); jw_int(w, c->h);
    jw_obj_end(w);
    jw_obj_end(w);
}

static void dump_rect(struct json_writer *w, const char *key, struct rect r)
{
    jw_key(w, key);
    jw_obj_begin(w);
    jw_key(w, "x"); jw_int(w, r.x);
    jw_key(w, "y"); jw_int(w, r.y);
    jw_key(w, "w"); jw_int(w, r.w);
    jw_key(w, "h"); jw_int(w, r.h);
    jw_obj_end(w);
}

static void dump_con(struct json_writer *w, const struct con *c)
{
    static const char *const types[] = { "workspace", "split", "window" };
    jw_obj_begin(w);
    jw_key(w, "type"); jw_str(w, types[c->type]);
    if (c->type == CON_WINDOW) {
        const struct client *cl = c->client;
        jw_key(w, "window"); jw_int(w, cl ? cl->win : 0);
        jw_key(w, "class"); jw_str(w, cl ? cl->class : NULL);
        jw_key(w, "placeholder"); jw_bool(w, !cl);
        jw_key(w, "waiting"); jw_str(w, c->match ? c->match->app : NULL);
        jw_key(w, "fullscreen"); jw_bool(w, c->fullscreen);
    } else {
        jw_key(w, "layout"); jw_str(w, layout_name(c->layout));
    }
    jw_key(w, "percent"); jw_num(w, c->percent);
    jw_key(w, "visible"); jw_bool(w, c->visible);
    jw_key(w, "selected"); jw_bool(w, c == wm_selected_con());
    dump_rect(w, "rect", c->rect);
    if (c->type != CON_WINDOW) {
        jw_key(w, "children");
        jw_arr_begin(w);
        const struct con *ch;
        list_for_each(ch, &c->children, link)
            dump_con(w, ch);
        jw_arr_end(w);
    }
    jw_obj_end(w);
}

static void dump_tree(struct json_writer *w)
{
    jw_obj_begin(w);
    jw_key(w, "tree");
    dump_con(w, wm.cur->ws);
    jw_key(w, "clients");
    jw_arr_begin(w);
    struct client *c;
    list_for_each(c, &wm.clients, link)
        dump_client(w, c);
    jw_arr_end(w);
    jw_obj_end(w);
}

static void dump_node(struct json_writer *w, const struct node *n)
{
    char tmp[16];
    jw_obj_begin(w);
    jw_key(w, "coords"); jw_str(w, grid_coords(n, tmp, sizeof tmp));
    jw_key(w, "x"); jw_int(w, n->gx + 1);
    jw_key(w, "y"); jw_int(w, n->gy + 1);
    jw_key(w, "name"); jw_str(w, n->name);
    jw_key(w, "label"); jw_str(w, wm_node_label(n, tmp, sizeof tmp));
    jw_key(w, "slot"); jw_int(w, n->slot);
    jw_key(w, "pinned"); jw_bool(w, n->pinned);
    jw_key(w, "live"); jw_bool(w, n->live);
    jw_key(w, "current"); jw_bool(w, n == wm.cur);
    size_t windows = con_window_count(n->ws) + list_length(&n->floating);
    bool urgent = false;
    const struct client *c;
    list_for_each(c, &wm.clients, link)
        if (c->node == n && c->urgent)
            urgent = true;
    jw_key(w, "windows"); jw_int(w, (int64_t)windows);
    jw_key(w, "urgent"); jw_bool(w, urgent);
    jw_obj_end(w);
}

static void dump_grid(struct json_writer *w)
{
    jw_obj_begin(w);
    jw_key(w, "cols"); jw_int(w, wm.grid.cols);
    jw_key(w, "rows"); jw_int(w, wm.grid.rows);
    jw_key(w, "current"); dump_node(w, wm.cur);
    jw_key(w, "nodes");
    jw_arr_begin(w);
    const struct node *n;
    list_for_each(n, &wm.grid.nodes, link)
        dump_node(w, n);
    jw_arr_end(w);
    jw_obj_end(w);
}

static void run_command(const char *cmd, struct json_writer *w)
{
    char *err = NULL;
    bool ok = cmd_run(cmd, &err);
    /* Round-trip so the server has applied every request the command made
     * before the caller sees the reply and inspects the screen. */
    free(xcb_get_input_focus_reply(wm.conn, xcb_get_input_focus(wm.conn), NULL));
    jw_obj_begin(w);
    jw_key(w, "success");
    jw_bool(w, ok);
    if (!ok) {
        jw_key(w, "error");
        jw_str(w, err ? err : "command failed");
    }
    jw_obj_end(w);
    free(err);
}

bool query_handle_ipc(uint32_t type, const char *payload, size_t len,
                      struct buf *reply)
{
    struct json_writer w;
    jw_init(&w, reply);
    switch (type) {
    case IPC_DMENU: {
        char *err = NULL;
        if (deck_dmenu(ipc_current_client(), payload, len, &err))
            return false; /* answered when the user picks */
        jw_obj_begin(&w);
        jw_key(&w, "success"); jw_bool(&w, false);
        jw_key(&w, "error"); jw_str(&w, err ? err : "dmenu failed");
        jw_obj_end(&w);
        free(err);
        break;
    }
    case IPC_COMMAND:
        run_command(payload, &w);
        break;
    case IPC_GET_TREE:
        dump_tree(&w);
        break;
    case IPC_GET_GRID:
        dump_grid(&w);
        break;
    case IPC_GET_OUTPUTS: {
        jw_obj_begin(&w);
        jw_key(&w, "outputs");
        jw_arr_begin(&w);
        const struct output *o;
        list_for_each(o, &wm.outputs, link) {
            char tmp[16];
            jw_obj_begin(&w);
            jw_key(&w, "name"); jw_str(&w, o->name);
            dump_rect(&w, "rect", o->rect);
            dump_rect(&w, "workarea", o->workarea);
            jw_key(&w, "scale"); jw_num(&w, o->scale);
            jw_key(&w, "dpi"); jw_num(&w, o->dpi);
            jw_key(&w, "mm_w"); jw_int(&w, o->mm_w);
            jw_key(&w, "mm_h"); jw_int(&w, o->mm_h);
            jw_key(&w, "primary"); jw_bool(&w, o->primary);
            jw_key(&w, "focused"); jw_bool(&w, o == wm.focus_out);
            jw_key(&w, "node");
            jw_str(&w, o->node ? grid_coords(o->node, tmp, sizeof tmp) : NULL);
            static const char *const sides[] = { "top", "bottom", "left", "right", "none" };
            jw_key(&w, "bar"); jw_str(&w, o->bar_rect.w ? sides[o->bar_side] : "none");
            dump_rect(&w, "bar_rect", o->bar_rect);
            jw_obj_end(&w);
        }
        jw_arr_end(&w);
        jw_obj_end(&w);
        break;
    }
    case IPC_GET_STATUS:
        /* The bar's sample leaves out what it doesn't show. */
        wm_status_refresh();
        status_dump(&w, &wm.status);
        break;
    case IPC_GET_DIAG:
        jw_obj_begin(&w);
        jw_key(&w, "compositor");
        comp_dump(&w);
        jw_key(&w, "console");
        deck_dump(&w);
        jw_key(&w, "map");
        gridmap_dump(&w);
        jw_key(&w, "osd");
        laptop_dump(&w);
        jw_key(&w, "notifications");
        notifyd_dump(&w);
        jw_key(&w, "lock");
        lock_dump(&w);
        jw_key(&w, "boot");
        boot_dump(&w);
        jw_key(&w, "profile");
        startup_dump(&w);
        jw_obj_end(&w);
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
    return true;
}
