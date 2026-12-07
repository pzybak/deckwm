#include "restart.h"
#include "buf.h"
#include "floating.h"
#include "gridmap.h"
#include "ipc.h"
#include "json.h"
#include "log.h"
#include "wm.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define STATE_VERSION 1

static int saved_argc;
static char **saved_argv;

void restart_set_argv(int argc, char **argv)
{
    saved_argc = argc;
    saved_argv = argv;
}

/* ---------- save ---------- */

static void write_rect(struct json_writer *w, struct rect r)
{
    jw_arr_begin(w);
    jw_int(w, r.x);
    jw_int(w, r.y);
    jw_int(w, r.w);
    jw_int(w, r.h);
    jw_arr_end(w);
}

/* Profile slots still waiting for a window aren't kept: after the
 * restart nothing would fill them. */
static bool kept(const struct con *c)
{
    return c->type != CON_WINDOW || c->client || c->restore_win;
}

static void write_con(struct json_writer *w, const struct con *c)
{
    jw_obj_begin(w);
    jw_key(w, "percent");
    jw_num(w, c->percent);
    if (c->type == CON_WINDOW) {
        const struct client *cl = c->client;
        jw_key(w, "win");
        jw_int(w, cl ? cl->win : c->restore_win);
        jw_key(w, "fullscreen");
        jw_bool(w, c->fullscreen);
    } else {
        jw_key(w, "layout");
        jw_str(w, layout_name(c->layout));
        jw_key(w, "last_split");
        jw_str(w, layout_name(c->last_split));
        jw_key(w, "children");
        jw_arr_begin(w);
        const struct con *ch;
        list_for_each(ch, &c->children, link)
            if (kept(ch))
                write_con(w, ch);
        jw_arr_end(w);
        /* Focus order as indexes into children, most recent first. */
        jw_key(w, "focus");
        jw_arr_begin(w);
        const struct con *f;
        list_for_each(f, &c->focus, focus_link) {
            if (!kept(f))
                continue;
            int idx = 0;
            list_for_each(ch, &c->children, link) {
                if (ch == f)
                    break;
                if (kept(ch))
                    idx++;
            }
            jw_int(w, idx);
        }
        jw_arr_end(w);
    }
    jw_obj_end(w);
}

static void write_float(struct json_writer *w, const struct client *c)
{
    jw_obj_begin(w);
    jw_key(w, "win");
    jw_int(w, c->win);
    jw_key(w, "rect");
    write_rect(w, c->float_rect);
    jw_obj_end(w);
}

static void write_state(struct buf *out)
{
    struct json_writer w;
    jw_init(&w, out);
    jw_obj_begin(&w);
    jw_key(&w, "version"); jw_int(&w, STATE_VERSION);
    jw_key(&w, "clock"); jw_int(&w, (int64_t)wm.grid.clock);
    jw_key(&w, "current"); jw_arr_begin(&w);
    jw_int(&w, wm.cur->gx); jw_int(&w, wm.cur->gy); jw_arr_end(&w);
    jw_key(&w, "focus"); jw_int(&w, wm.focus ? wm.focus->win : 0);
    jw_key(&w, "outputs");
    jw_arr_begin(&w);
    const struct output *o;
    list_for_each(o, &wm.outputs, link) {
        if (!o->node)
            continue;
        jw_obj_begin(&w);
        jw_key(&w, "name"); jw_str(&w, o->name);
        jw_key(&w, "x"); jw_int(&w, o->node->gx);
        jw_key(&w, "y"); jw_int(&w, o->node->gy);
        jw_obj_end(&w);
    }
    jw_arr_end(&w);
    jw_key(&w, "nodes");
    jw_arr_begin(&w);
    const struct node *n;
    list_for_each(n, &wm.grid.nodes, link) {
        jw_obj_begin(&w);
        jw_key(&w, "x"); jw_int(&w, n->gx);
        jw_key(&w, "y"); jw_int(&w, n->gy);
        jw_key(&w, "name"); jw_str(&w, n->name);
        jw_key(&w, "slot"); jw_int(&w, n->slot);
        jw_key(&w, "pinned"); jw_bool(&w, n->pinned);
        jw_key(&w, "live"); jw_bool(&w, n->live);
        jw_key(&w, "born"); jw_int(&w, (int64_t)n->born);
        jw_key(&w, "tree"); write_con(&w, n->ws);
        jw_key(&w, "floating");
        jw_arr_begin(&w);
        const struct client *c;
        list_for_each(c, &n->floating, float_link)
            write_float(&w, c);
        jw_arr_end(&w);
        jw_obj_end(&w);
    }
    jw_arr_end(&w);
    jw_key(&w, "scratchpad");
    jw_arr_begin(&w);
    const struct client *c;
    list_for_each(c, &wm.scratchpad, float_link)
        write_float(&w, c);
    jw_arr_end(&w);
    jw_key(&w, "ice");
    jw_arr_begin(&w);
    for (size_t i = 0; i < ice_count(); i++) {
        const struct ice_state *s = ice_at(i);
        if (!s->c)
            continue;
        jw_obj_begin(&w);
        jw_key(&w, "name"); jw_str(&w, s->name);
        jw_key(&w, "win"); jw_int(&w, s->c->win);
        jw_key(&w, "shown"); jw_bool(&w, s->shown);
        jw_obj_end(&w);
    }
    jw_arr_end(&w);
    jw_obj_end(&w);
}

/* Path of the deckwm binary: the installed file even if it was replaced
 * since we started, so a restart after an upgrade runs the new version. */
static const char *self_path(char *buf, size_t len)
{
    ssize_t n = readlink("/proc/self/exe", buf, len - 1);
    if (n <= 0)
        return NULL;
    buf[n] = '\0';
    char *del = strstr(buf, " (deleted)");
    if (del && del[10] == '\0')
        *del = '\0';
    return access(buf, X_OK) == 0 ? buf : NULL;
}

void restart_exec(void)
{
    char exe[4096];
    const char *path = self_path(exe, sizeof exe);
    if (!path && saved_argv && strchr(saved_argv[0], '/') == NULL)
        path = saved_argv[0]; /* found through PATH by execvp */
    if (!path) {
        log_error("restart: cannot find the deckwm binary; not restarting");
        return;
    }

    /* deckwm's own windows die with this process; leave them out. */
    gridmap_before_restart();
    struct buf state = BUF_INIT;
    write_state(&state);
    int fd = memfd_create("deckwm-state", 0);
    if (fd < 0 || state.oom ||
        write(fd, state.data, state.len) != (ssize_t)state.len ||
        lseek(fd, 0, SEEK_SET) != 0) {
        log_error("restart: cannot save state: %s", strerror(errno));
        if (fd >= 0)
            close(fd);
        buf_free(&state);
        return;
    }
    buf_free(&state);

    /* Build argv: the original arguments minus any old --restore-fd. */
    char fdarg[16];
    snprintf(fdarg, sizeof fdarg, "%d", fd);
    char **argv = calloc((size_t)saved_argc + 3, sizeof *argv);
    if (!argv) {
        close(fd);
        return;
    }
    int k = 0;
    argv[k++] = saved_argv ? saved_argv[0] : (char *)"deckwm";
    for (int i = 1; i < saved_argc; i++) {
        if (!strcmp(saved_argv[i], "--restore-fd") && i + 1 < saved_argc) {
            i++;
            continue;
        }
        argv[k++] = saved_argv[i];
    }
    argv[k++] = "--restore-fd";
    argv[k++] = fdarg;
    argv[k] = NULL;

    log_info("restarting in place");
    /* Hand every window back to the root. Hidden ones are unmapped first
     * and stay Iconic, so nothing flashes and the new process knows they
     * belong to the session. */
    xcb_grab_server(wm.conn);
    struct client *c;
    list_for_each(c, &wm.clients, link) {
        if (!c->frame)
            continue;
        if (!c->visible)
            xcb_unmap_window(wm.conn, c->win);
        xcb_reparent_window(wm.conn, c->win, wm.root, (int16_t)c->x, (int16_t)c->y);
        xcb_change_save_set(wm.conn, XCB_SET_MODE_DELETE, c->win);
        xcb_destroy_window(wm.conn, c->frame);
    }
    xcb_ungrab_key(wm.conn, XCB_GRAB_ANY, wm.root, XCB_MOD_MASK_ANY);
    xcb_ungrab_server(wm.conn);
    /* Round-trip so the server has done all of the above before we go. */
    free(xcb_get_input_focus_reply(wm.conn, xcb_get_input_focus(wm.conn), NULL));
    ipc_fini();
    xcb_disconnect(wm.conn);

    execvp(path, argv);
    /* Nothing to go back to: the connection is gone. */
    fprintf(stderr, "deckwm: restart exec %s failed: %s\n", path, strerror(errno));
    _exit(1);
}

/* ---------- load ---------- */

struct pending {
    uint32_t win;
    enum { P_FLOAT, P_SCRATCH, P_ICE } kind;
    struct node *node;
    struct rect rect;
    char *ice;
    bool shown;
};

static struct {
    struct json *doc;
    struct pending *p;
    size_t np;
    uint32_t focus;
} rs;

static void add_pending(struct pending p)
{
    struct pending *a = realloc(rs.p, (rs.np + 1) * sizeof *a);
    if (!a)
        return;
    rs.p = a;
    rs.p[rs.np++] = p;
}

static struct rect read_rect(const struct json *j)
{
    return (struct rect){ (int)json_int(json_at(j, 0), 0), (int)json_int(json_at(j, 1), 0),
                          (int)json_int(json_at(j, 2), 1), (int)json_int(json_at(j, 3), 1) };
}

static void read_con(struct con *into, const struct json *j)
{
    enum layout l;
    if (layout_from_name(json_str(json_get(j, "layout"), "splith"), &l))
        into->layout = l;
    if (layout_from_name(json_str(json_get(j, "last_split"), "splith"), &l))
        into->last_split = l;
    const struct json *kids = json_get(j, "children");
    struct con **made = calloc(kids ? kids->len + 1 : 1, sizeof *made);
    if (!made)
        return;
    for (size_t i = 0; kids && i < kids->len; i++) {
        const struct json *k = kids->items[i];
        struct con *c;
        if (json_get(k, "win")) {
            c = con_new_window(NULL);
            c->restore_win = (uint32_t)json_int(json_get(k, "win"), 0);
            c->fullscreen = json_bool(json_get(k, "fullscreen"), false);
        } else {
            /* Build a split container the same way the tree does. */
            c = con_new_workspace();
            c->type = CON_SPLIT;
            read_con(c, k);
        }
        c->parent = into;
        c->percent = json_num(json_get(k, "percent"), 1.0);
        list_append(&into->children, &c->link);
        made[i] = c;
    }
    const struct json *focus = json_get(j, "focus");
    for (size_t i = 0; focus && i < focus->len; i++) {
        int64_t idx = json_int(focus->items[i], -1);
        if (idx >= 0 && kids && (size_t)idx < kids->len && made[idx] &&
            list_empty(&made[idx]->focus_link)) {
            list_append(&into->focus, &made[idx]->focus_link);
        }
    }
    /* Anything missing from the saved focus order goes last. */
    for (size_t i = 0; kids && i < kids->len; i++)
        if (made[i] && list_empty(&made[i]->focus_link))
            list_append(&into->focus, &made[i]->focus_link);
    free(made);
}

bool restart_load(int fd)
{
    struct buf b = BUF_INIT;
    char tmp[8192];
    ssize_t n;
    while ((n = read(fd, tmp, sizeof tmp)) > 0)
        buf_append(&b, tmp, (size_t)n);
    close(fd);
    const char *err = NULL;
    size_t off = 0;
    rs.doc = b.data ? json_parse(b.data, b.len, &err, &off) : NULL;
    buf_free(&b);
    if (!rs.doc || json_int(json_get(rs.doc, "version"), 0) != STATE_VERSION) {
        log_error("restart: unreadable saved state (%s); starting fresh",
                  err ? err : "wrong version");
        json_free(rs.doc);
        rs.doc = NULL;
        return false;
    }

    const struct json *nodes = json_get(rs.doc, "nodes");
    for (size_t i = 0; nodes && i < nodes->len; i++) {
        const struct json *j = nodes->items[i];
        struct node *nd = grid_ensure(&wm.grid, (int)json_int(json_get(j, "x"), 0),
                                      (int)json_int(json_get(j, "y"), 0));
        if (!nd)
            continue; /* the cap shrank; its windows land on the current node */
        const char *name = json_str(json_get(j, "name"), NULL);
        free(nd->name);
        nd->name = name ? strdup(name) : NULL;
        nd->slot = (int)json_int(json_get(j, "slot"), 0);
        nd->pinned = json_bool(json_get(j, "pinned"), false);
        nd->live = json_bool(json_get(j, "live"), false);
        nd->born = (uint64_t)json_int(json_get(j, "born"), 0);
        read_con(nd->ws, json_get(j, "tree"));
        const struct json *fl = json_get(j, "floating");
        for (size_t k = 0; fl && k < fl->len; k++)
            add_pending((struct pending){
                .win = (uint32_t)json_int(json_get(fl->items[k], "win"), 0),
                .kind = P_FLOAT, .node = nd,
                .rect = read_rect(json_get(fl->items[k], "rect")),
            });
    }
    const struct json *sp = json_get(rs.doc, "scratchpad");
    for (size_t k = 0; sp && k < sp->len; k++)
        add_pending((struct pending){
            .win = (uint32_t)json_int(json_get(sp->items[k], "win"), 0),
            .kind = P_SCRATCH, .rect = read_rect(json_get(sp->items[k], "rect")),
        });
    const struct json *ice = json_get(rs.doc, "ice");
    for (size_t k = 0; ice && k < ice->len; k++) {
        const char *nm = json_str(json_get(ice->items[k], "name"), NULL);
        if (!nm)
            continue;
        add_pending((struct pending){
            .win = (uint32_t)json_int(json_get(ice->items[k], "win"), 0),
            .kind = P_ICE, .ice = strdup(nm),
            .shown = json_bool(json_get(ice->items[k], "shown"), false),
        });
    }
    wm.grid.clock = (uint64_t)json_int(json_get(rs.doc, "clock"), 0);
    /* Put each output back on the node it showed, matched by name. */
    const struct json *outs = json_get(rs.doc, "outputs");
    for (size_t k = 0; outs && k < outs->len; k++) {
        const struct json *oj = outs->items[k];
        struct output *o = output_find(json_str(json_get(oj, "name"), ""));
        struct node *nd = grid_find(&wm.grid, (int)json_int(json_get(oj, "x"), -1),
                                    (int)json_int(json_get(oj, "y"), -1));
        if (!o || !nd)
            continue;
        if (o->node)
            o->node->output = NULL;
        if (nd->output)
            nd->output->node = NULL;
        o->node = nd;
        nd->output = o;
        nd->last_area = o->rect;
    }
    struct output *o;
    list_for_each(o, &wm.outputs, link)
        output_assign_free_node(o);
    const struct json *cur = json_get(rs.doc, "current");
    struct node *c = grid_find(&wm.grid, (int)json_int(json_at(cur, 0), -1),
                               (int)json_int(json_at(cur, 1), -1));
    if (c && c->output)
        wm_set_focus_output(c->output);
    rs.focus = (uint32_t)json_int(json_get(rs.doc, "focus"), 0);
    log_info("restart: restored %zu nodes", nodes ? nodes->len : 0);
    return true;
}

static struct con *find_placeholder(struct con *c, uint32_t win)
{
    if (c->type == CON_WINDOW)
        return (!c->client && c->restore_win == win) ? c : NULL;
    struct con *ch;
    list_for_each(ch, &c->children, link) {
        struct con *r = find_placeholder(ch, win);
        if (r)
            return r;
    }
    return NULL;
}

bool restart_claim(struct client *c)
{
    if (!rs.doc)
        return false;
    struct node *n;
    list_for_each(n, &wm.grid.nodes, link) {
        struct con *ph = find_placeholder(n->ws, c->win);
        if (ph) {
            ph->client = c;
            ph->restore_win = 0;
            c->con = ph;
            c->node = n;
            c->fullscreen = c->fullscreen || ph->fullscreen;
            ph->fullscreen = c->fullscreen;
            return true;
        }
    }
    for (size_t i = 0; i < rs.np; i++) {
        struct pending *p = &rs.p[i];
        if (p->win != c->win)
            continue;
        p->win = 0;
        c->floating = true;
        c->float_rect = p->rect;
        if (p->kind == P_FLOAT) {
            c->node = p->node;
            list_append(&p->node->floating, &c->float_link);
        } else if (p->kind == P_SCRATCH) {
            c->scratch = true;
            c->node = NULL;
            list_append(&wm.scratchpad, &c->float_link);
        } else if (!ice_restore(p->ice, c, p->shown)) {
            /* The panel is gone from the config: float it here. */
            c->node = wm.cur;
            list_append(&wm.cur->floating, &c->float_link);
        }
        return true;
    }
    return false;
}

static void collect_placeholders(struct con *c, struct con ***arr, size_t *n)
{
    struct con *ch;
    list_for_each(ch, &c->children, link) {
        if (ch->type != CON_WINDOW) {
            collect_placeholders(ch, arr, n);
        } else if (!ch->client && ch->restore_win) {
            struct con **a = realloc(*arr, (*n + 1) * sizeof *a);
            if (!a)
                return;
            *arr = a;
            a[(*n)++] = ch;
        }
    }
}

void restart_finish(void)
{
    if (!rs.doc)
        return;
    struct node *n, *tmp;
    list_for_each(n, &wm.grid.nodes, link) {
        /* Windows that closed during the restart leave placeholders;
         * collect first, since removal reshapes the tree. */
        struct con **gone = NULL;
        size_t ngone = 0;
        collect_placeholders(n->ws, &gone, &ngone);
        for (size_t i = 0; i < ngone; i++) {
            tree_remove_window(gone[i]);
            free(gone[i]);
        }
        free(gone);
        tree_cleanup(n->ws);
    }
    list_for_each_safe(n, tmp, &wm.grid.nodes, link)
        if (n != wm.cur)
            wm_refresh_node(n);
    wm_refresh_node(wm.cur);
    struct client *f = rs.focus ? client_find(rs.focus) : NULL;
    wm_arrange();
    wm_focus(f ? f : wm_next_focus_candidate());
    for (size_t i = 0; i < rs.np; i++)
        free(rs.p[i].ice);
    free(rs.p);
    json_free(rs.doc);
    memset(&rs, 0, sizeof rs);
}
