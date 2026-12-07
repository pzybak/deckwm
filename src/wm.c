#include "wm.h"
#include "atoms.h"
#include "log.h"

#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct wm wm;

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
    /* BadWindow (3) and BadDrawable (9) are normal races with clients that
     * just went away. */
    enum log_level lvl = (e->error_code == 3 || e->error_code == 9) ? LOG_DEBUG
                                                                    : LOG_WARN;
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

static void set_wm_state(xcb_window_t win, uint32_t state)
{
    uint32_t data[2] = { state, XCB_NONE };
    xcb_change_property(wm.conn, XCB_PROP_MODE_REPLACE, win, atoms.WM_STATE,
                        atoms.WM_STATE, 32, 2, data);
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
    c->x = x;
    c->y = y;
    c->w = w > 0 ? w : 1;
    c->h = h > 0 ? h : 1;
    uint32_t v[] = { (uint32_t)c->x, (uint32_t)c->y, (uint32_t)c->w,
                     (uint32_t)c->h, 0 };
    xcb_configure_window(wm.conn, c->win,
                         XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y |
                         XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT |
                         XCB_CONFIG_WINDOW_BORDER_WIDTH, v);
}

static void manage(xcb_window_t win)
{
    if (wm_find_client(win))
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

    client_place(c, 0, 0, wm.screen->width_in_pixels, wm.screen->height_in_pixels);
    xcb_map_window(wm.conn, win);
    set_wm_state(win, WM_STATE_NORMAL);
    xcb_set_input_focus(wm.conn, XCB_INPUT_FOCUS_POINTER_ROOT, win,
                        XCB_CURRENT_TIME);
    update_client_list();
    log_debug("managed 0x%08x", win);
}

static void unmanage(struct client *c, bool destroyed)
{
    log_debug("unmanaged 0x%08x%s", c->win, destroyed ? " (destroyed)" : "");
    if (!destroyed)
        set_wm_state(c->win, WM_STATE_WITHDRAWN);
    list_remove(&c->link);
    free(c);
    update_client_list();
}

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

static void handle_event(xcb_generic_event_t *ev)
{
    switch (ev->response_type & ~0x80) {
    case 0:
        log_x_error((xcb_generic_error_t *)ev);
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
        atoms._NET_WM_NAME, atoms._NET_CLIENT_LIST,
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
        bool viewable = a->map_state == XCB_MAP_STATE_VIEWABLE &&
                        !a->override_redirect;
        free(a);
        if (viewable)
            manage(kids[i]);
    }
    free(tree);
}

int wm_init(const char *display)
{
    list_init(&wm.clients);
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

    xcb_grab_server(wm.conn);
    setup_ewmh_check();
    adopt_existing();
    xcb_ungrab_server(wm.conn);
    xcb_flush(wm.conn);

    wm.loop = loop_create();
    if (!wm.loop ||
        loop_add_fd(wm.loop, xcb_get_file_descriptor(wm.conn), POLLIN,
                    x_readable, NULL) < 0 ||
        loop_add_prepare(wm.loop, x_prepare, NULL) < 0) {
        log_error("failed to set up event loop");
        return -1;
    }
    return 0;
}

void wm_fini(void)
{
    if (wm.conn && !xcb_connection_has_error(wm.conn)) {
        /* Leave windows in a sane state for the next WM: mapped, and
         * without our properties on the root. */
        struct client *c, *tmp;
        list_for_each_safe(c, tmp, &wm.clients, link) {
            list_remove(&c->link);
            free(c);
        }
        if (wm.check_win) {
            xcb_destroy_window(wm.conn, wm.check_win);
            xcb_delete_property(wm.conn, wm.root, atoms._NET_SUPPORTING_WM_CHECK);
        }
        xcb_set_input_focus(wm.conn, XCB_INPUT_FOCUS_POINTER_ROOT,
                            XCB_INPUT_FOCUS_POINTER_ROOT, XCB_CURRENT_TIME);
        xcb_flush(wm.conn);
    }
    if (wm.conn)
        xcb_disconnect(wm.conn);
    loop_destroy(wm.loop);
    memset(&wm, 0, sizeof wm);
}
