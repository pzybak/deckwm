#include "wm.h"
#include "atoms.h"
#include "commands.h"
#include "config.h"
#include "keys.h"
#include "log.h"
#include "spawn.h"

#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <xcb/xcb_icccm.h>

struct wm wm;

extern const char deckwm_default_config[];

/* ICCCM WM_STATE values. */
enum { WM_STATE_WITHDRAWN = 0, WM_STATE_NORMAL = 1, WM_STATE_ICONIC = 3 };

static const char *const request_names[] = {
    [1] = "CreateWindow", [2] = "ChangeWindowAttributes",
    [3] = "GetWindowAttributes", [7] = "ReparentWindow", [8] = "MapWindow",
    [10] = "UnmapWindow", [12] = "ConfigureWindow", [14] = "GetGeometry",
    [15] = "QueryTree", [18] = "ChangeProperty", [20] = "GetProperty",
    [25] = "SendEvent", [33] = "GrabKey", [42] = "SetInputFocus",
};

static void log_x_error(const xcb_generic_error_t *e)
{
    const char *req = e->major_code < sizeof request_names / sizeof *request_names
                          ? request_names[e->major_code] : NULL;
    /* BadWindow (3), BadMatch (8) and BadDrawable (9) are normal races with
     * clients that just went away. */
    enum log_level lvl = (e->error_code == 3 || e->error_code == 8 ||
                          e->error_code == 9) ? LOG_DEBUG : LOG_WARN;
    log_msg(lvl, "X error %u on request %s (%u.%u), resource 0x%x",
            e->error_code, req ? req : "?", e->major_code, e->minor_code,
            e->resource_id);
}

struct client *wm_find_client(xcb_window_t win)
{
    struct client *c;
    list_for_each(c, &wm.clients, link)
        if (c->win == win)
            return c;
    return NULL;
}

/* ---------- client properties ---------- */

static void set_wm_state(xcb_window_t win, uint32_t state)
{
    uint32_t data[2] = { state, XCB_NONE };
    xcb_change_property(wm.conn, XCB_PROP_MODE_REPLACE, win, atoms.WM_STATE,
                        atoms.WM_STATE, 32, 2, data);
}

static char *get_string_prop(xcb_window_t win, xcb_atom_t prop, xcb_atom_t type)
{
    xcb_get_property_reply_t *r = xcb_get_property_reply(
        wm.conn, xcb_get_property(wm.conn, 0, win, prop, type, 0, 1024), NULL);
    if (!r)
        return NULL;
    char *s = NULL;
    int len = xcb_get_property_value_length(r);
    if (r->type != XCB_NONE && len > 0)
        s = strndup(xcb_get_property_value(r), (size_t)len);
    free(r);
    return s;
}

static void update_title(struct client *c)
{
    char *t = get_string_prop(c->win, atoms._NET_WM_NAME, atoms.UTF8_STRING);
    if (!t)
        t = get_string_prop(c->win, XCB_ATOM_WM_NAME, XCB_GET_PROPERTY_TYPE_ANY);
    free(c->title);
    c->title = t ? t : strdup("");
}

static void update_class(struct client *c)
{
    xcb_icccm_get_wm_class_reply_t r;
    free(c->instance);
    free(c->class);
    if (xcb_icccm_get_wm_class_reply(wm.conn, xcb_icccm_get_wm_class(wm.conn, c->win),
                                     &r, NULL)) {
        c->instance = strdup(r.instance_name ? r.instance_name : "");
        c->class = strdup(r.class_name ? r.class_name : "");
        xcb_icccm_get_wm_class_reply_wipe(&r);
    } else {
        c->instance = strdup("");
        c->class = strdup("");
    }
}

static void update_protocols(struct client *c)
{
    xcb_icccm_get_wm_protocols_reply_t r;
    c->can_delete = c->can_take_focus = false;
    if (!xcb_icccm_get_wm_protocols_reply(
            wm.conn, xcb_icccm_get_wm_protocols(wm.conn, c->win, atoms.WM_PROTOCOLS),
            &r, NULL))
        return;
    for (uint32_t i = 0; i < r.atoms_len; i++) {
        if (r.atoms[i] == atoms.WM_DELETE_WINDOW)
            c->can_delete = true;
        else if (r.atoms[i] == atoms.WM_TAKE_FOCUS)
            c->can_take_focus = true;
    }
    xcb_icccm_get_wm_protocols_reply_wipe(&r);
}

static void update_client_list(void)
{
    size_t n = list_length(&wm.clients), i = 0;
    xcb_window_t *wins = calloc(n ? n : 1, sizeof *wins);
    if (!wins)
        return;
    struct client *c;
    list_for_each(c, &wm.clients, link)
        wins[i++] = c->win;
    xcb_change_property(wm.conn, XCB_PROP_MODE_REPLACE, wm.root,
                        atoms._NET_CLIENT_LIST, XCB_ATOM_WINDOW, 32,
                        (uint32_t)n, wins);
    free(wins);
}

static void send_protocol(xcb_window_t win, xcb_atom_t proto)
{
    xcb_client_message_event_t ev = {
        .response_type = XCB_CLIENT_MESSAGE,
        .format = 32,
        .window = win,
        .type = atoms.WM_PROTOCOLS,
        .data.data32 = { proto, wm.last_time },
    };
    xcb_send_event(wm.conn, 0, win, XCB_EVENT_MASK_NO_EVENT, (const char *)&ev);
}

static void send_configure_notify(const struct client *c)
{
    xcb_configure_notify_event_t ev = {
        .response_type = XCB_CONFIGURE_NOTIFY,
        .event = c->win,
        .window = c->win,
        .x = (int16_t)c->x,
        .y = (int16_t)c->y,
        .width = (uint16_t)c->w,
        .height = (uint16_t)c->h,
    };
    xcb_send_event(wm.conn, 0, c->win, XCB_EVENT_MASK_STRUCTURE_NOTIFY,
                   (const char *)&ev);
}

static void client_place(struct client *c, int x, int y, int w, int h)
{
    w = w > 0 ? w : 1;
    h = h > 0 ? h : 1;
    if (c->x == x && c->y == y && c->w == w && c->h == h)
        return;
    c->x = x;
    c->y = y;
    c->w = w;
    c->h = h;
    uint32_t v[] = { (uint32_t)c->x, (uint32_t)c->y, (uint32_t)c->w,
                     (uint32_t)c->h, 0 };
    xcb_configure_window(wm.conn, c->win,
                         XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y |
                         XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT |
                         XCB_CONFIG_WINDOW_BORDER_WIDTH, v);
}

static void client_show(struct client *c, bool show)
{
    if (show == c->mapped)
        return;
    c->mapped = show;
    if (show) {
        xcb_map_window(wm.conn, c->win);
    } else {
        c->ignore_unmaps++;
        xcb_unmap_window(wm.conn, c->win);
    }
}

static void apply_rec(struct con *con)
{
    if (con->type == CON_WINDOW) {
        struct client *c = con->client;
        if (con->visible)
            client_place(c, con->rect.x, con->rect.y, con->rect.w, con->rect.h);
        client_show(c, con->visible);
        if (con->visible && con->fullscreen) {
            uint32_t above = XCB_STACK_MODE_ABOVE;
            xcb_configure_window(wm.conn, c->win, XCB_CONFIG_WINDOW_STACK_MODE, &above);
        }
        return;
    }
    struct con *ch;
    list_for_each(ch, &con->children, link)
        apply_rec(ch);
}

void wm_arrange(void)
{
    struct rect full = { 0, 0, wm.screen->width_in_pixels, wm.screen->height_in_pixels };
    tree_layout(wm.ws, full, full, &wm.lp);
    apply_rec(wm.ws);
}

struct con *wm_selected_con(void)
{
    if (wm.focus_con)
        return wm.focus_con;
    return wm.focus ? wm.focus->con : NULL;
}

/* ---------- focus and closing ---------- */

void wm_focus(struct client *c)
{
    wm.focus = c;
    wm.focus_con = NULL;
    if (c && c->con)
        tree_focus(c->con);
    if (!c) {
        xcb_set_input_focus(wm.conn, XCB_INPUT_FOCUS_POINTER_ROOT, wm.check_win,
                            XCB_CURRENT_TIME);
        xcb_window_t none = XCB_NONE;
        xcb_change_property(wm.conn, XCB_PROP_MODE_REPLACE, wm.root,
                            atoms._NET_ACTIVE_WINDOW, XCB_ATOM_WINDOW, 32, 1, &none);
        return;
    }
    /* Focus decides which tab of a tabbed/stacked container is shown, so
     * lay out first: the window must be mapped before it can take focus. */
    wm_arrange();
    xcb_set_input_focus(wm.conn, XCB_INPUT_FOCUS_POINTER_ROOT, c->win, XCB_CURRENT_TIME);
    if (c->can_take_focus)
        send_protocol(c->win, atoms.WM_TAKE_FOCUS);
    xcb_change_property(wm.conn, XCB_PROP_MODE_REPLACE, wm.root,
                        atoms._NET_ACTIVE_WINDOW, XCB_ATOM_WINDOW, 32, 1, &c->win);
}

static void set_net_wm_state(struct client *c)
{
    xcb_atom_t st[4];
    uint32_t n = 0;
    if (c->con && c->con->fullscreen)
        st[n++] = atoms._NET_WM_STATE_FULLSCREEN;
    xcb_change_property(wm.conn, XCB_PROP_MODE_REPLACE, c->win, atoms._NET_WM_STATE,
                        XCB_ATOM_ATOM, 32, n, st);
}

static void clear_fullscreen_rec(struct con *con, struct con *except)
{
    if (con->type == CON_WINDOW) {
        if (con != except && con->fullscreen) {
            con->fullscreen = false;
            set_net_wm_state(con->client);
        }
        return;
    }
    struct con *ch;
    list_for_each(ch, &con->children, link)
        clear_fullscreen_rec(ch, except);
}

void wm_set_fullscreen(struct client *c, bool on)
{
    if (!c->con || c->con->fullscreen == on)
        return;
    if (on)
        clear_fullscreen_rec(con_workspace(c->con), c->con);
    c->con->fullscreen = on;
    set_net_wm_state(c);
    wm_arrange();
}

void wm_close_client(struct client *c, bool force)
{
    if (c->can_delete && !force) {
        log_debug("asking 0x%08x to close", c->win);
        send_protocol(c->win, atoms.WM_DELETE_WINDOW);
    } else {
        log_debug("killing client of 0x%08x", c->win);
        xcb_kill_client(wm.conn, c->win);
    }
}

/* ---------- manage / unmanage ---------- */

static void manage(xcb_window_t win)
{
    if (wm_find_client(win) || win == wm.check_win)
        return;
    xcb_get_window_attributes_reply_t *attr = xcb_get_window_attributes_reply(
        wm.conn, xcb_get_window_attributes(wm.conn, win), NULL);
    if (!attr)
        return; /* already gone */
    bool skip = attr->override_redirect;
    free(attr);
    if (skip)
        return;

    struct client *c = calloc(1, sizeof *c);
    if (!c) {
        log_error("out of memory managing window 0x%x", win);
        return;
    }
    c->win = win;
    list_append(&wm.clients, &c->link);

    uint32_t mask = XCB_EVENT_MASK_STRUCTURE_NOTIFY |
                    XCB_EVENT_MASK_PROPERTY_CHANGE |
                    XCB_EVENT_MASK_ENTER_WINDOW;
    xcb_change_window_attributes(wm.conn, win, XCB_CW_EVENT_MASK, &mask);
    update_class(c);
    update_title(c);
    update_protocols(c);

    /* Unknown geometry until the first layout pass. */
    c->x = c->y = -1;
    c->w = c->h = 0;
    c->con = con_new_window(c);
    tree_insert_window(wm.ws, c->con);
    set_wm_state(win, WM_STATE_NORMAL);
    wm_arrange();
    wm_focus(c);
    update_client_list();
    log_debug("managed 0x%08x class=%s", win, c->class);
}

static void client_free(struct client *c)
{
    free(c->con);
    free(c->instance);
    free(c->class);
    free(c->title);
    free(c);
}

static void unmanage(struct client *c, bool destroyed)
{
    log_debug("unmanaged 0x%08x%s", c->win, destroyed ? " (destroyed)" : "");
    if (!destroyed)
        set_wm_state(c->win, WM_STATE_WITHDRAWN);
    list_remove(&c->link);
    struct con *next = tree_remove_window(c->con);
    bool had_focus = wm.focus == c;
    /* Cleanup may have freed the selected container. */
    wm.focus_con = NULL;
    client_free(c);
    if (had_focus)
        wm_focus(next ? next->client : NULL);
    wm_arrange();
    update_client_list();
}

/* ---------- event handlers ---------- */

static void on_map_request(const xcb_map_request_event_t *ev)
{
    manage(ev->window);
}

static void on_configure_request(const xcb_configure_request_event_t *ev)
{
    struct client *c = wm_find_client(ev->window);
    if (c) {
        /* Managed windows get the geometry we choose. Tell the client
         * where it really is, as ICCCM 4.1.5 requires. */
        send_configure_notify(c);
        return;
    }
    /* Unmanaged window: grant the request as asked. */
    uint32_t v[7];
    uint16_t mask = 0;
    int i = 0;
#define TAKE(flag, field)                     \
    if (ev->value_mask & (flag)) {            \
        mask |= (flag);                       \
        v[i++] = (uint32_t)(int32_t)ev->field; \
    }
    TAKE(XCB_CONFIG_WINDOW_X, x)
    TAKE(XCB_CONFIG_WINDOW_Y, y)
    TAKE(XCB_CONFIG_WINDOW_WIDTH, width)
    TAKE(XCB_CONFIG_WINDOW_HEIGHT, height)
    TAKE(XCB_CONFIG_WINDOW_BORDER_WIDTH, border_width)
    TAKE(XCB_CONFIG_WINDOW_SIBLING, sibling)
    TAKE(XCB_CONFIG_WINDOW_STACK_MODE, stack_mode)
#undef TAKE
    xcb_configure_window(wm.conn, ev->window, mask, v);
}

static void on_unmap_notify(const xcb_unmap_notify_event_t *ev)
{
    /* Each unmap arrives twice: once through the window's own
     * StructureNotify and once through the root's SubstructureNotify. A
     * client withdrawing itself (ICCCM 4.1.4) also sends a synthetic one
     * to the root. Count only the root's copy. */
    if (ev->event != wm.root)
        return;
    struct client *c = wm_find_client(ev->window);
    if (!c)
        return;
    if (c->ignore_unmaps > 0) {
        c->ignore_unmaps--;
        return;
    }
    unmanage(c, false);
}

static void on_destroy_notify(const xcb_destroy_notify_event_t *ev)
{
    struct client *c = wm_find_client(ev->window);
    if (c)
        unmanage(c, true);
}

static void on_property_notify(const xcb_property_notify_event_t *ev)
{
    wm.last_time = ev->time;
    struct client *c = wm_find_client(ev->window);
    if (!c)
        return;
    if (ev->atom == atoms._NET_WM_NAME || ev->atom == XCB_ATOM_WM_NAME)
        update_title(c);
    else if (ev->atom == XCB_ATOM_WM_CLASS)
        update_class(c);
    else if (ev->atom == atoms.WM_PROTOCOLS)
        update_protocols(c);
}

static void on_key(const xcb_key_press_event_t *ev, bool release)
{
    wm.last_time = ev->time;
    const char *cmd = keys_match(wm.config, ev->detail, ev->state, release);
    if (!cmd)
        return;
    log_debug("key %u state 0x%x%s: %s", ev->detail, ev->state,
              release ? " (release)" : "", cmd);
    char *err = NULL;
    if (!cmd_run(cmd, &err)) {
        log_warn("binding \"%s\" failed: %s", cmd, err ? err : "?");
        free(err);
    }
}

static void handle_event(xcb_generic_event_t *ev)
{
    uint8_t type = ev->response_type & ~0x80;
    if (type == keys_xkb_event_base() && type != 0) {
        keys_handle_xkb_event(ev, wm.config);
        return;
    }
    switch (type) {
    case 0:
        log_x_error((xcb_generic_error_t *)ev);
        break;
    case XCB_KEY_PRESS:
        on_key((xcb_key_press_event_t *)ev, false);
        break;
    case XCB_KEY_RELEASE:
        on_key((xcb_key_press_event_t *)ev, true);
        break;
    case XCB_MAP_REQUEST:
        on_map_request((xcb_map_request_event_t *)ev);
        break;
    case XCB_CONFIGURE_REQUEST:
        on_configure_request((xcb_configure_request_event_t *)ev);
        break;
    case XCB_UNMAP_NOTIFY:
        on_unmap_notify((xcb_unmap_notify_event_t *)ev);
        break;
    case XCB_DESTROY_NOTIFY:
        on_destroy_notify((xcb_destroy_notify_event_t *)ev);
        break;
    case XCB_PROPERTY_NOTIFY:
        on_property_notify((xcb_property_notify_event_t *)ev);
        break;
    default:
        break;
    }
}

/* Drain events xcb has already read into its queue, then flush requests.
 * Runs before every poll() so nothing sits unprocessed in xcb's buffer. */
static void x_prepare(void *data)
{
    xcb_generic_event_t *ev;
    while ((ev = xcb_poll_for_queued_event(wm.conn))) {
        handle_event(ev);
        free(ev);
    }
    xcb_flush(wm.conn);
    if (xcb_connection_has_error(wm.conn)) {
        log_error("lost connection to X server");
        loop_quit(wm.loop, 1);
    }
}

static void x_readable(void *data, int fd, short revents)
{
    xcb_generic_event_t *ev;
    while ((ev = xcb_poll_for_event(wm.conn))) {
        handle_event(ev);
        free(ev);
    }
    if (xcb_connection_has_error(wm.conn)) {
        log_error("lost connection to X server");
        loop_quit(wm.loop, 1);
    }
}

/* ---------- config ---------- */

static bool check_command(const char *command, char **err)
{
    return cmd_check(command, err);
}

struct config *wm_load_config(const char *path)
{
    config_set_command_check(check_command);
    char *found = NULL;
    if (!path)
        path = found = config_find();
    struct config *cfg;
    if (path) {
        log_info("loading config %s", path);
        cfg = config_load_file(path);
    } else {
        log_info("no config file found, using the built-in default");
        cfg = config_load_string(deckwm_default_config, "<built-in config>");
    }
    free(found);
    if (!cfg)
        return NULL;
    for (size_t i = 0; i < cfg->nerrors; i++)
        log_warn("%s:%d: %s", cfg->errors[i].file, cfg->errors[i].line,
                 cfg->errors[i].msg);
    return cfg;
}

static void run_execs(char **cmds, size_t n)
{
    for (size_t i = 0; i < n; i++)
        spawn_shell(cmds[i]);
}

void wm_reload(void)
{
    struct config *cfg = wm_load_config(wm.config_path);
    if (!cfg) {
        log_error("reload: out of memory, keeping the old config");
        return;
    }
    keys_grab(cfg);
    config_free(wm.config);
    wm.config = cfg;
    run_execs(cfg->exec_always, cfg->nexec_always);
    log_info("config reloaded (%zu bindings, %zu errors)", cfg->nbindings, cfg->nerrors);
}

/* ---------- setup ---------- */

static int become_wm(void)
{
    uint32_t mask = XCB_EVENT_MASK_SUBSTRUCTURE_REDIRECT |
                    XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY |
                    XCB_EVENT_MASK_STRUCTURE_NOTIFY |
                    XCB_EVENT_MASK_PROPERTY_CHANGE;
    xcb_generic_error_t *err = xcb_request_check(wm.conn,
        xcb_change_window_attributes_checked(wm.conn, wm.root,
                                             XCB_CW_EVENT_MASK, &mask));
    if (err) {
        free(err);
        log_error("another window manager is already running on this display");
        return -1;
    }
    return 0;
}

static void setup_ewmh_check(void)
{
    static const char name[] = "deckwm";
    wm.check_win = xcb_generate_id(wm.conn);
    xcb_create_window(wm.conn, XCB_COPY_FROM_PARENT, wm.check_win, wm.root,
                      -1, -1, 1, 1, 0, XCB_WINDOW_CLASS_INPUT_ONLY,
                      XCB_COPY_FROM_PARENT, 0, NULL);
    xcb_map_window(wm.conn, wm.check_win);
    xcb_window_t targets[2] = { wm.root, wm.check_win };
    for (int i = 0; i < 2; i++)
        xcb_change_property(wm.conn, XCB_PROP_MODE_REPLACE, targets[i],
                            atoms._NET_SUPPORTING_WM_CHECK, XCB_ATOM_WINDOW,
                            32, 1, &wm.check_win);
    xcb_change_property(wm.conn, XCB_PROP_MODE_REPLACE, wm.check_win,
                        atoms._NET_WM_NAME, atoms.UTF8_STRING, 8,
                        sizeof name - 1, name);

    xcb_atom_t supported[] = {
        atoms._NET_SUPPORTED, atoms._NET_SUPPORTING_WM_CHECK,
        atoms._NET_WM_NAME, atoms._NET_CLIENT_LIST, atoms._NET_ACTIVE_WINDOW,
    };
    xcb_change_property(wm.conn, XCB_PROP_MODE_REPLACE, wm.root,
                        atoms._NET_SUPPORTED, XCB_ATOM_ATOM, 32,
                        sizeof supported / sizeof *supported, supported);
}

/* Adopt windows that were mapped before we started. */
static void adopt_existing(void)
{
    xcb_query_tree_reply_t *tree = xcb_query_tree_reply(
        wm.conn, xcb_query_tree(wm.conn, wm.root), NULL);
    if (!tree)
        return;
    xcb_window_t *kids = xcb_query_tree_children(tree);
    int n = xcb_query_tree_children_length(tree);
    for (int i = 0; i < n; i++) {
        if (kids[i] == wm.check_win)
            continue;
        xcb_get_window_attributes_reply_t *a = xcb_get_window_attributes_reply(
            wm.conn, xcb_get_window_attributes(wm.conn, kids[i]), NULL);
        if (!a)
            continue;
        bool viewable = a->map_state == XCB_MAP_STATE_VIEWABLE;
        bool redirect = a->override_redirect;
        free(a);
        if (redirect)
            continue;
        /* Hidden windows a previous WM left in Iconic state still belong
         * to the session. */
        bool iconic = false;
        if (!viewable) {
            xcb_get_property_reply_t *r = xcb_get_property_reply(wm.conn,
                xcb_get_property(wm.conn, 0, kids[i], atoms.WM_STATE, atoms.WM_STATE, 0, 2),
                NULL);
            if (r && xcb_get_property_value_length(r) >= 4)
                iconic = *(uint32_t *)xcb_get_property_value(r) == WM_STATE_ICONIC;
            free(r);
        }
        if (viewable || iconic)
            manage(kids[i]);
    }
    free(tree);
}

int wm_init(const char *display, const char *config_path)
{
    list_init(&wm.clients);
    wm.config_path = config_path;
    int screen_num;
    wm.conn = xcb_connect(display, &screen_num);
    if (xcb_connection_has_error(wm.conn)) {
        log_error("cannot connect to X display %s",
                  display ? display : getenv("DISPLAY") ? getenv("DISPLAY")
                                                        : "(unset)");
        xcb_disconnect(wm.conn);
        wm.conn = NULL;
        return -1;
    }
    xcb_screen_iterator_t it = xcb_setup_roots_iterator(xcb_get_setup(wm.conn));
    for (int i = 0; i < screen_num; i++)
        xcb_screen_next(&it);
    wm.screen = it.data;
    wm.root = wm.screen->root;

    if (become_wm() < 0)
        return -1;
    if (atoms_init(wm.conn) < 0) {
        log_error("failed to intern atoms");
        return -1;
    }
    if (keys_init(wm.conn, wm.root) < 0)
        return -1;

    wm.loop = loop_create();
    if (!wm.loop) {
        log_error("out of memory");
        return -1;
    }
    wm.ws = con_new_workspace();
    /* Placeholder until themes supply these. */
    wm.lp = (struct layout_params){ .gap = 8, .tab_height = 22 };
    wm.config = wm_load_config(config_path);
    if (!wm.config)
        return -1;

    xcb_grab_server(wm.conn);
    setup_ewmh_check();
    adopt_existing();
    xcb_ungrab_server(wm.conn);
    keys_grab(wm.config);
    xcb_flush(wm.conn);

    if (loop_add_fd(wm.loop, xcb_get_file_descriptor(wm.conn), POLLIN,
                    x_readable, NULL) < 0 ||
        loop_add_prepare(wm.loop, x_prepare, NULL) < 0) {
        log_error("failed to set up event loop");
        return -1;
    }
    return 0;
}

void wm_run_autostart(void)
{
    run_execs(wm.config->exec, wm.config->nexec);
    run_execs(wm.config->exec_always, wm.config->nexec_always);
}

void wm_fini(void)
{
    if (wm.conn && !xcb_connection_has_error(wm.conn)) {
        struct client *c, *tmp;
        list_for_each_safe(c, tmp, &wm.clients, link) {
            /* Leave every window mapped for whoever manages them next. */
            xcb_map_window(wm.conn, c->win);
            list_remove(&c->link);
            tree_remove_window(c->con);
            client_free(c);
        }
        xcb_ungrab_key(wm.conn, XCB_GRAB_ANY, wm.root, XCB_MOD_MASK_ANY);
        if (wm.check_win) {
            xcb_destroy_window(wm.conn, wm.check_win);
            xcb_delete_property(wm.conn, wm.root, atoms._NET_SUPPORTING_WM_CHECK);
        }
        xcb_set_input_focus(wm.conn, XCB_INPUT_FOCUS_POINTER_ROOT,
                            XCB_INPUT_FOCUS_POINTER_ROOT, XCB_CURRENT_TIME);
        xcb_flush(wm.conn);
    }
    keys_fini();
    con_free_tree(wm.ws);
    config_free(wm.config);
    if (wm.conn)
        xcb_disconnect(wm.conn);
    loop_destroy(wm.loop);
    memset(&wm, 0, sizeof wm);
}
