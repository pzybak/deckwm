#include "client.h"
#include "atoms.h"
#include "comp.h"
#include "floating.h"
#include "gridmap.h"
#include "log.h"
#include "notifyd.h"
#include "restart.h"
#include "startup.h"
#include "wm.h"

#include <stdlib.h>
#include <string.h>
#include <xcb/res.h>
#include <xcb/xcb_icccm.h>

/* ICCCM WM_STATE values. */
enum { WM_STATE_WITHDRAWN = 0, WM_STATE_NORMAL = 1, WM_STATE_ICONIC = 3 };

/* _MOTIF_WM_HINTS flag and field for decorations. */
#define MWM_HINTS_DECORATIONS (1u << 1)

struct client *client_find(xcb_window_t win)
{
    struct client *c;
    list_for_each(c, &wm.clients, link)
        if (c->win == win)
            return c;
    return NULL;
}

struct client *client_find_frame(xcb_window_t frame)
{
    struct client *c;
    list_for_each(c, &wm.clients, link)
        if (c->frame && c->frame == frame)
            return c;
    return NULL;
}

static void set_wm_state(xcb_window_t win, uint32_t state)
{
    uint32_t data[2] = { state, XCB_NONE };
    xcb_change_property(wm.conn, XCB_PROP_MODE_REPLACE, win, atoms.WM_STATE,
                        atoms.WM_STATE, 32, 2, data);
}

/* ---------- properties ---------- */

static xcb_get_property_reply_t *get_prop(xcb_window_t win, xcb_atom_t prop,
                                          xcb_atom_t type, uint32_t len)
{
    xcb_get_property_reply_t *r = xcb_get_property_reply(
        wm.conn, xcb_get_property(wm.conn, 0, win, prop, type, 0, len), NULL);
    if (r && (r->type == XCB_NONE || xcb_get_property_value_length(r) <= 0)) {
        free(r);
        return NULL;
    }
    return r;
}

static char *get_string_prop(xcb_window_t win, xcb_atom_t prop, xcb_atom_t type)
{
    xcb_get_property_reply_t *r = get_prop(win, prop, type, 1024);
    if (!r)
        return NULL;
    char *s = strndup(xcb_get_property_value(r), (size_t)xcb_get_property_value_length(r));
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
    free(c->role);
    c->role = get_string_prop(c->win, atoms.WM_WINDOW_ROLE, XCB_GET_PROPERTY_TYPE_ANY);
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

static void update_normal_hints(struct client *c)
{
    xcb_size_hints_t h;
    memset(&c->hints, 0, sizeof c->hints);
    if (!xcb_icccm_get_wm_normal_hints_reply(
            wm.conn, xcb_icccm_get_wm_normal_hints(wm.conn, c->win), &h, NULL))
        return;
    struct size_hints *s = &c->hints;
    if (h.flags & XCB_ICCCM_SIZE_HINT_P_MIN_SIZE) {
        s->min_w = h.min_width;
        s->min_h = h.min_height;
    }
    if (h.flags & XCB_ICCCM_SIZE_HINT_P_MAX_SIZE) {
        s->max_w = h.max_width;
        s->max_h = h.max_height;
    }
    if (h.flags & XCB_ICCCM_SIZE_HINT_BASE_SIZE) {
        s->base_w = h.base_width;
        s->base_h = h.base_height;
    }
    if (h.flags & XCB_ICCCM_SIZE_HINT_P_RESIZE_INC) {
        s->inc_w = h.width_inc;
        s->inc_h = h.height_inc;
    }
    s->user_pos = h.flags & (XCB_ICCCM_SIZE_HINT_US_POSITION | XCB_ICCCM_SIZE_HINT_P_POSITION);
}

static void update_wm_hints(struct client *c)
{
    xcb_icccm_wm_hints_t h;
    c->input_hint = true;
    if (!xcb_icccm_get_wm_hints_reply(wm.conn, xcb_icccm_get_wm_hints(wm.conn, c->win),
                                      &h, NULL))
        return;
    if (h.flags & XCB_ICCCM_WM_HINT_INPUT)
        c->input_hint = h.input != 0;
    bool urgent = xcb_icccm_wm_hints_get_urgency(&h) != 0;
    /* A focused window can't be urgent; ICCCM leaves clearing it to us. */
    if (urgent && c == wm.focus)
        urgent = false;
    if (urgent != c->urgent)
        client_set_urgent(c, urgent);
}

static void update_transient(struct client *c)
{
    xcb_window_t t = XCB_NONE;
    if (!xcb_icccm_get_wm_transient_for_reply(
            wm.conn, xcb_icccm_get_wm_transient_for(wm.conn, c->win), &t, NULL))
        t = XCB_NONE;
    c->transient_for = t;
}

static void update_type(struct client *c)
{
    c->type = WTYPE_NORMAL;
    xcb_get_property_reply_t *r = get_prop(c->win, atoms._NET_WM_WINDOW_TYPE, XCB_ATOM_ATOM, 32);
    if (!r) {
        /* ICCCM: a transient without a type is a dialog. */
        if (c->transient_for)
            c->type = WTYPE_DIALOG;
        return;
    }
    xcb_atom_t *a = xcb_get_property_value(r);
    int n = xcb_get_property_value_length(r) / 4;
    /* The first type we understand wins. */
    for (int i = 0; i < n; i++) {
        xcb_atom_t t = a[i];
        enum window_type wt;
        if (t == atoms._NET_WM_WINDOW_TYPE_NORMAL) wt = WTYPE_NORMAL;
        else if (t == atoms._NET_WM_WINDOW_TYPE_DIALOG) wt = WTYPE_DIALOG;
        else if (t == atoms._NET_WM_WINDOW_TYPE_UTILITY) wt = WTYPE_UTILITY;
        else if (t == atoms._NET_WM_WINDOW_TYPE_TOOLBAR) wt = WTYPE_TOOLBAR;
        else if (t == atoms._NET_WM_WINDOW_TYPE_SPLASH) wt = WTYPE_SPLASH;
        else if (t == atoms._NET_WM_WINDOW_TYPE_MENU ||
                 t == atoms._NET_WM_WINDOW_TYPE_DROPDOWN_MENU ||
                 t == atoms._NET_WM_WINDOW_TYPE_POPUP_MENU ||
                 t == atoms._NET_WM_WINDOW_TYPE_TOOLTIP) wt = WTYPE_MENU;
        else if (t == atoms._NET_WM_WINDOW_TYPE_NOTIFICATION) wt = WTYPE_NOTIFICATION;
        else if (t == atoms._NET_WM_WINDOW_TYPE_DOCK) wt = WTYPE_DOCK;
        else if (t == atoms._NET_WM_WINDOW_TYPE_DESKTOP) wt = WTYPE_DESKTOP;
        else continue;
        c->type = wt;
        break;
    }
    free(r);
}

static void update_motif(struct client *c)
{
    c->no_decor = false;
    xcb_get_property_reply_t *r = get_prop(c->win, atoms._MOTIF_WM_HINTS,
                                           atoms._MOTIF_WM_HINTS, 5);
    if (!r)
        return;
    if (xcb_get_property_value_length(r) >= 12) {
        uint32_t *v = xcb_get_property_value(r);
        if ((v[0] & MWM_HINTS_DECORATIONS) && v[2] == 0)
            c->no_decor = true;
    }
    free(r);
}

static void update_pid(struct client *c)
{
    c->pid = 0;
    /* XRes gives the real pid of local clients, even sandboxed ones. */
    xcb_res_client_id_spec_t spec = {
        .client = c->win, .mask = XCB_RES_CLIENT_ID_MASK_LOCAL_CLIENT_PID,
    };
    xcb_res_query_client_ids_reply_t *r = xcb_res_query_client_ids_reply(
        wm.conn, xcb_res_query_client_ids(wm.conn, 1, &spec), NULL);
    if (r) {
        xcb_res_client_id_value_iterator_t it =
            xcb_res_query_client_ids_ids_iterator(r);
        for (; it.rem; xcb_res_client_id_value_next(&it)) {
            if ((it.data->spec.mask & XCB_RES_CLIENT_ID_MASK_LOCAL_CLIENT_PID) &&
                xcb_res_client_id_value_value_length(it.data) >= 1) {
                c->pid = (pid_t)*xcb_res_client_id_value_value(it.data);
                break;
            }
        }
        free(r);
    }
    if (c->pid > 0)
        return;
    xcb_get_property_reply_t *p = get_prop(c->win, atoms._NET_WM_PID, XCB_ATOM_CARDINAL, 1);
    if (p) {
        c->pid = (pid_t)*(uint32_t *)xcb_get_property_value(p);
        free(p);
    }
}

static void update_bypass(struct client *c)
{
    c->bypass = 0;
    xcb_get_property_reply_t *r = get_prop(c->win, atoms._NET_WM_BYPASS_COMPOSITOR,
                                           XCB_ATOM_CARDINAL, 1);
    if (r) {
        c->bypass = *(uint32_t *)xcb_get_property_value(r);
        free(r);
    }
}

static bool has_state(xcb_window_t win, xcb_atom_t state)
{
    xcb_get_property_reply_t *r = get_prop(win, atoms._NET_WM_STATE, XCB_ATOM_ATOM, 64);
    if (!r)
        return false;
    xcb_atom_t *a = xcb_get_property_value(r);
    int n = xcb_get_property_value_length(r) / 4;
    bool found = false;
    for (int i = 0; i < n; i++)
        if (a[i] == state)
            found = true;
    free(r);
    return found;
}

void client_property_changed(struct client *c, xcb_atom_t atom)
{
    if (atom == atoms._NET_WM_NAME || atom == XCB_ATOM_WM_NAME)
        update_title(c);
    else if (atom == XCB_ATOM_WM_CLASS || atom == atoms.WM_WINDOW_ROLE)
        update_class(c);
    else if (atom == atoms.WM_PROTOCOLS)
        update_protocols(c);
    else if (atom == XCB_ATOM_WM_NORMAL_HINTS)
        update_normal_hints(c);
    else if (atom == XCB_ATOM_WM_HINTS)
        update_wm_hints(c);
    else if (atom == atoms._NET_WM_BYPASS_COMPOSITOR) {
        update_bypass(c);
        comp_schedule();
    }
    else if (atom == atoms._MOTIF_WM_HINTS) {
        update_motif(c);
        wm_arrange();
    } else if (c->type == WTYPE_DOCK &&
               (atom == atoms._NET_WM_STRUT || atom == atoms._NET_WM_STRUT_PARTIAL)) {
        wm_update_struts();
    }
}

/* ---------- decorations ---------- */

static bool decorated(const struct client *c);

bool client_decorated(const struct client *c)
{
    return decorated(c);
}

static bool decorated(const struct client *c)
{
    return c->frame && !c->fullscreen && !(c->floating && c->no_decor);
}

static struct deco_metrics metrics(const struct client *c)
{
    if (!decorated(c))
        return (struct deco_metrics){ 0, 0, 0 };
    return *wm_deco_for(c);
}

struct rect client_inner_rect(const struct client *c, struct rect f)
{
    struct deco_metrics m = metrics(c);
    struct rect r = {
        f.x + m.border, f.y + m.header,
        f.w - 2 * m.border, f.h - m.header - m.footer - m.border,
    };
    if (r.w < 1) r.w = 1;
    if (r.h < 1) r.h = 1;
    return r;
}

struct rect client_outer_rect(const struct client *c, int x, int y, int w, int h)
{
    struct deco_metrics m = metrics(c);
    return (struct rect){
        x - m.border, y - m.header,
        w + 2 * m.border, h + m.header + m.footer + m.border,
    };
}

static void set_frame_extents(struct client *c)
{
    struct deco_metrics m = metrics(c);
    uint32_t ext[4] = { (uint32_t)m.border, (uint32_t)m.border, (uint32_t)m.header,
                        (uint32_t)(m.footer + m.border) };
    xcb_change_property(wm.conn, XCB_PROP_MODE_REPLACE, c->win, atoms._NET_FRAME_EXTENTS,
                        XCB_ATOM_CARDINAL, 32, 4, ext);
}

void wm_set_frame_extents_for(xcb_window_t win)
{
    /* _NET_REQUEST_FRAME_EXTENTS before mapping: assume a tiled frame. */
    struct deco_metrics m = wm.deco;
    uint32_t ext[4] = { (uint32_t)m.border, (uint32_t)m.border, (uint32_t)m.header,
                        (uint32_t)(m.footer + m.border) };
    xcb_change_property(wm.conn, XCB_PROP_MODE_REPLACE, win, atoms._NET_FRAME_EXTENTS,
                        XCB_ATOM_CARDINAL, 32, 4, ext);
}

/* ---------- geometry ---------- */

void client_apply_size_hints(const struct client *c, int *w, int *h)
{
    const struct size_hints *s = &c->hints;
    if (s->min_w > 0 && *w < s->min_w) *w = s->min_w;
    if (s->min_h > 0 && *h < s->min_h) *h = s->min_h;
    if (s->max_w > 0 && *w > s->max_w) *w = s->max_w;
    if (s->max_h > 0 && *h > s->max_h) *h = s->max_h;
    if (*w < 1) *w = 1;
    if (*h < 1) *h = 1;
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
    xcb_send_event(wm.conn, 0, c->win, XCB_EVENT_MASK_STRUCTURE_NOTIFY, (const char *)&ev);
}

void wm_send_configure_notify(struct client *c)
{
    send_configure_notify(c);
}

void client_place(struct client *c, struct rect f)
{
    if (f.w < 1) f.w = 1;
    if (f.h < 1) f.h = 1;
    struct rect in = client_inner_rect(c, f);
    bool frame_changed = memcmp(&f, &c->frame_rect, sizeof f) != 0;
    bool moved = in.x != c->x || in.y != c->y;
    bool resized = in.w != c->w || in.h != c->h;
    c->frame_rect = f;
    c->x = in.x;
    c->y = in.y;
    c->w = in.w;
    c->h = in.h;
    if (c->frame) {
        if (frame_changed) {
            uint32_t fv[] = { (uint32_t)f.x, (uint32_t)f.y, (uint32_t)f.w, (uint32_t)f.h };
            xcb_configure_window(wm.conn, c->frame,
                                 XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y |
                                 XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT, fv);
        }
        if (resized || frame_changed) {
            uint32_t cv[] = { (uint32_t)(in.x - f.x), (uint32_t)(in.y - f.y),
                              (uint32_t)in.w, (uint32_t)in.h };
            xcb_configure_window(wm.conn, c->win,
                                 XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y |
                                 XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT, cv);
        }
        /* A pure move of the frame produces no real ConfigureNotify on the
         * client, so tell it its new root position (ICCCM 4.2.3). */
        if (moved && !resized)
            send_configure_notify(c);
        set_frame_extents(c);
    } else {
        uint32_t v[] = { (uint32_t)in.x, (uint32_t)in.y, (uint32_t)in.w, (uint32_t)in.h };
        xcb_configure_window(wm.conn, c->win,
                             XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y |
                             XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT, v);
    }
    wm_frame_damaged(c);
}

void client_show(struct client *c, bool show)
{
    if (show == c->visible)
        return;
    c->visible = show;
    xcb_window_t w = c->frame ? c->frame : c->win;
    if (show) {
        xcb_map_window(wm.conn, w);
        set_wm_state(c->win, WM_STATE_NORMAL);
    } else {
        xcb_unmap_window(wm.conn, w);
        set_wm_state(c->win, WM_STATE_ICONIC);
    }
}

void client_raise(struct client *c)
{
    uint32_t above = XCB_STACK_MODE_ABOVE;
    xcb_configure_window(wm.conn, c->frame ? c->frame : c->win,
                         XCB_CONFIG_WINDOW_STACK_MODE, &above);
    /* Notification cards stay clickable above raised windows. */
    notifyd_raise();
}

/* ---------- state ---------- */

void client_update_net_wm_state(struct client *c)
{
    xcb_atom_t st[6];
    uint32_t n = 0;
    if (c->fullscreen)
        st[n++] = atoms._NET_WM_STATE_FULLSCREEN;
    if (c->urgent)
        st[n++] = atoms._NET_WM_STATE_DEMANDS_ATTENTION;
    if (c == wm.focus)
        st[n++] = atoms._NET_WM_STATE_FOCUSED;
    if (!c->visible)
        st[n++] = atoms._NET_WM_STATE_HIDDEN;
    if (c->sticky)
        st[n++] = atoms._NET_WM_STATE_STICKY;
    xcb_change_property(wm.conn, XCB_PROP_MODE_REPLACE, c->win, atoms._NET_WM_STATE,
                        XCB_ATOM_ATOM, 32, n, st);
}

void client_set_fullscreen(struct client *c, bool on)
{
    if (c->fullscreen == on)
        return;
    if (on) {
        /* One fullscreen window per node. */
        struct client *o;
        list_for_each(o, &wm.clients, link)
            if (o != c && o->fullscreen && wm_same_node(o, c)) {
                o->fullscreen = false;
                client_update_net_wm_state(o);
            }
    }
    c->fullscreen = on;
    if (c->con)
        c->con->fullscreen = on;
    client_update_net_wm_state(c);
    wm_arrange();
    comp_schedule();
}

void client_set_urgent(struct client *c, bool on)
{
    if (c->urgent == on)
        return;
    c->urgent = on;
    client_update_net_wm_state(c);
    wm_frame_damaged(c);
    wm_bars_changed(); /* the minimap shows urgent nodes */
    log_debug("0x%08x urgent=%d", c->win, on);
}

bool client_wants_float(const struct client *c)
{
    switch (c->type) {
    case WTYPE_DIALOG: case WTYPE_UTILITY: case WTYPE_TOOLBAR:
    case WTYPE_SPLASH: case WTYPE_MENU: case WTYPE_NOTIFICATION:
        return true;
    default:
        break;
    }
    if (c->transient_for)
        return true;
    /* Fixed-size windows can't tile sensibly. */
    const struct size_hints *s = &c->hints;
    if (s->min_w > 0 && s->min_w == s->max_w && s->min_h > 0 && s->min_h == s->max_h)
        return true;
    return false;
}

void client_set_floating(struct client *c, bool on)
{
    if (c->floating == on || c->type == WTYPE_DOCK || c->type == WTYPE_DESKTOP ||
        c->ice || !c->node)
        return;
    if (on) {
        struct rect fr = c->frame_rect;
        c->floating = true;
        if (c->con) {
            struct con *next = tree_remove_window(c->con);
            (void)next;
            free(c->con);
            c->con = NULL;
            wm.focus_con = NULL;
        }
        /* Keep the window where it was, a little smaller than the tile so
         * it reads as floating. */
        if (fr.w > 0) {
            int dw = fr.w / 10, dh = fr.h / 10;
            c->float_rect = (struct rect){ fr.x + dw / 2, fr.y + dh / 2, fr.w - dw, fr.h - dh };
        } else {
            wm_place_floating(c);
        }
        wm_float_attach(c);
    } else {
        c->floating = false;
        wm_float_detach(c);
        c->con = con_new_window(c);
        c->con->fullscreen = c->fullscreen;
        wm_tile_attach(c);
    }
    wm_arrange();
    wm_focus(c);
}

void client_send_protocol(struct client *c, xcb_atom_t proto)
{
    xcb_client_message_event_t ev = {
        .response_type = XCB_CLIENT_MESSAGE,
        .format = 32,
        .window = c->win,
        .type = atoms.WM_PROTOCOLS,
        .data.data32 = { proto, wm.last_time },
    };
    xcb_send_event(wm.conn, 0, c->win, XCB_EVENT_MASK_NO_EVENT, (const char *)&ev);
}

void client_close(struct client *c, bool force)
{
    /* deckwm's own windows (the map): KillClient would kill deckwm. */
    if (gridmap_close_window(c->win))
        return;
    if (c->can_delete && !force) {
        log_debug("asking 0x%08x to close", c->win);
        client_send_protocol(c, atoms.WM_DELETE_WINDOW);
    } else {
        log_debug("killing client of 0x%08x", c->win);
        xcb_kill_client(wm.conn, c->win);
    }
}

/* ---------- manage / unmanage ---------- */

static xcb_window_t create_frame(struct client *c, const xcb_get_geometry_reply_t *g)
{
    xcb_window_t f = xcb_generate_id(wm.conn);
    uint32_t mask = XCB_CW_BACK_PIXEL | XCB_CW_BORDER_PIXEL | XCB_CW_OVERRIDE_REDIRECT |
                    XCB_CW_EVENT_MASK;
    uint32_t vals[] = {
        wm.theme->background, 0, 1,
        XCB_EVENT_MASK_SUBSTRUCTURE_REDIRECT | XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY |
        XCB_EVENT_MASK_ENTER_WINDOW | XCB_EVENT_MASK_BUTTON_PRESS | XCB_EVENT_MASK_EXPOSURE,
    };
    xcb_create_window(wm.conn, XCB_COPY_FROM_PARENT, f, wm.root, g->x, g->y,
                      (uint16_t)(g->width ? g->width : 1), (uint16_t)(g->height ? g->height : 1),
                      0, XCB_WINDOW_CLASS_INPUT_OUTPUT, wm.screen->root_visual, mask, vals);
    return f;
}

void client_manage(xcb_window_t win, bool at_startup)
{
    if (client_find(win) || client_find_frame(win) || wm_is_own_window(win))
        return;
    xcb_get_window_attributes_cookie_t ac = xcb_get_window_attributes(wm.conn, win);
    xcb_get_geometry_cookie_t gc = xcb_get_geometry(wm.conn, win);
    xcb_get_window_attributes_reply_t *attr = xcb_get_window_attributes_reply(wm.conn, ac, NULL);
    xcb_get_geometry_reply_t *geo = xcb_get_geometry_reply(wm.conn, gc, NULL);
    if (!attr || !geo || attr->override_redirect) {
        free(attr);
        free(geo);
        return;
    }
    bool was_mapped = attr->map_state == XCB_MAP_STATE_VIEWABLE;
    free(attr);

    struct client *c = calloc(1, sizeof *c);
    if (!c) {
        free(geo);
        log_error("out of memory managing window 0x%x", win);
        return;
    }
    c->win = win;
    list_init(&c->float_link);
    list_append(&wm.clients, &c->link);

    uint32_t mask = XCB_EVENT_MASK_PROPERTY_CHANGE | XCB_EVENT_MASK_ENTER_WINDOW |
                    XCB_EVENT_MASK_FOCUS_CHANGE;
    xcb_change_window_attributes(wm.conn, win, XCB_CW_EVENT_MASK, &mask);
    /* If deckwm dies, the server reparents saved windows back to the root
     * and maps them, so nothing is lost. */
    xcb_change_save_set(wm.conn, XCB_SET_MODE_INSERT, win);

    update_class(c);
    update_title(c);
    update_protocols(c);
    update_normal_hints(c);
    update_transient(c);
    update_type(c);
    update_motif(c);
    update_wm_hints(c);
    update_pid(c);
    /* deckwm's own map window: its "process tree" would be every app. */
    if (gridmap_is_window(win))
        c->pid = 0;
    update_bypass(c);
    c->fullscreen = has_state(win, atoms._NET_WM_STATE_FULLSCREEN);

    c->x = geo->x;
    c->y = geo->y;
    c->w = geo->width;
    c->h = geo->height;

    if (c->type == WTYPE_DOCK || c->type == WTYPE_DESKTOP) {
        /* Docks and desktops stay unframed at their own position. */
        c->frame_rect = (struct rect){ geo->x, geo->y, geo->width, geo->height };
        free(geo);
        uint32_t bw = 0;
        xcb_configure_window(wm.conn, win, XCB_CONFIG_WINDOW_BORDER_WIDTH, &bw);
        c->visible = was_mapped;
        client_show(c, true);
        if (c->type == WTYPE_DESKTOP) {
            uint32_t below = XCB_STACK_MODE_BELOW;
            xcb_configure_window(wm.conn, win, XCB_CONFIG_WINDOW_STACK_MODE, &below);
        }
        wm_update_struts();
        wm_client_list_changed();
        log_debug("managed 0x%08x class=%s type=%s", win, c->class,
                  c->type == WTYPE_DOCK ? "dock" : "desktop");
        return;
    }

    c->frame = create_frame(c, geo);
    uint32_t bw = 0;
    xcb_configure_window(wm.conn, win, XCB_CONFIG_WINDOW_BORDER_WIDTH, &bw);
    xcb_reparent_window(wm.conn, win, c->frame, 0, (int16_t)wm.deco.header);
    xcb_map_window(wm.conn, win);
    /* Clicks focus the window and are then replayed to it. */
    xcb_grab_button(wm.conn, 1, win, XCB_EVENT_MASK_BUTTON_PRESS, XCB_GRAB_MODE_SYNC,
                    XCB_GRAB_MODE_ASYNC, XCB_NONE, XCB_NONE, XCB_BUTTON_INDEX_ANY,
                    XCB_MOD_MASK_ANY);

    bool floating = client_wants_float(c);
    if (at_startup && restart_claim(c)) {
        /* Back where it was before the restart; restart_finish() lays
         * everything out once all windows are adopted. */
        free(geo);
        client_update_net_wm_state(c);
        wm_client_list_changed();
        log_debug("managed 0x%08x class=%s (restored)", win, c->class);
        return;
    }
    if (ice_capture(c)) {
        free(geo);
        client_update_net_wm_state(c);
        wm_client_list_changed();
        wm_arrange();
        wm_focus(c);
        log_debug("managed 0x%08x class=%s (ice %s)", win, c->class, c->ice->name);
        return;
    }
    if (startup_claim(c)) {
        /* Into the slot the startup profile kept for it. */
        free(geo);
        client_update_net_wm_state(c);
        wm_client_list_changed();
        wm_refresh_node(c->node);
        wm_arrange();
        if (c->node && c->node == wm.cur && (!wm.focus || wm.focus->node != wm.cur))
            wm_focus(c);
        return;
    }
    if (floating) {
        c->floating = true;
        wm_place_floating_initial(c, geo->x, geo->y, geo->width, geo->height);
        wm_float_attach(c);
    } else {
        c->con = con_new_window(c);
        c->con->fullscreen = c->fullscreen;
        wm_tile_attach(c);
    }
    free(geo);

    client_update_net_wm_state(c);
    wm_client_list_changed();
    wm_refresh_node(c->node);
    wm_arrange();
    /* Windows adopted at startup don't steal focus from each other. */
    if (!at_startup || !wm.focus)
        wm_focus(c);
    log_debug("managed 0x%08x class=%s%s", win, c->class, floating ? " (floating)" : "");
}

static void client_free(struct client *c)
{
    free(c->con);
    free(c->instance);
    free(c->class);
    free(c->title);
    free(c->role);
    free(c);
}

void client_unmanage(struct client *c, bool destroyed)
{
    log_debug("unmanaged 0x%08x%s", c->win, destroyed ? " (destroyed)" : "");
    bool had_focus = wm.focus == c;
    struct client *next = NULL;
    if (c->con) {
        struct con *n = tree_remove_window(c->con);
        next = n ? n->client : NULL;
    }
    if (c->floating)
        wm_float_detach(c);
    ice_client_gone(c);
    floating_forget(c);
    wm.focus_con = NULL;
    list_remove(&c->link);
    if (had_focus) {
        wm.focus = NULL;
        /* A closing dialog hands focus back to its parent. */
        struct client *parent = c->transient_for ? client_find(c->transient_for) : NULL;
        if (parent && wm_same_node(parent, c))
            next = parent;
        if (!next)
            next = wm_next_focus_candidate();
    }

    if (!destroyed) {
        set_wm_state(c->win, WM_STATE_WITHDRAWN);
        xcb_change_save_set(wm.conn, XCB_SET_MODE_DELETE, c->win);
        xcb_delete_property(wm.conn, c->win, atoms._NET_WM_STATE);
        xcb_delete_property(wm.conn, c->win, atoms._NET_FRAME_EXTENTS);
        if (c->frame) {
            xcb_ungrab_button(wm.conn, XCB_BUTTON_INDEX_ANY, c->win, XCB_MOD_MASK_ANY);
            xcb_reparent_window(wm.conn, c->win, wm.root, (int16_t)c->x, (int16_t)c->y);
        }
    }
    if (c->frame)
        xcb_destroy_window(wm.conn, c->frame);
    bool was_dock = c->type == WTYPE_DOCK;
    struct node *node = c->node;
    wm_client_forget(c);
    client_free(c);
    if (node)
        wm_refresh_node(node);
    if (was_dock)
        wm_update_struts();
    if (had_focus)
        wm_focus(next);
    wm_arrange();
    wm_client_list_changed();
}
