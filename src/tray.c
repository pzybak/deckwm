#include "tray.h"
#include "atoms.h"
#include "config.h"
#include "log.h"
#include "wm.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <xcb/xcb_icccm.h>

#define SYSTEM_TRAY_REQUEST_DOCK 0
#define XEMBED_EMBEDDED_NOTIFY 0
#define XEMBED_MAPPED (1 << 0)

struct icon {
    xcb_window_t win, wrapper;
    bool mapped;
    bool recolor;
    char class[64];
};

static struct {
    bool active;
    xcb_window_t manager;
    xcb_visualid_t argb_visual;
    xcb_colormap_t argb_cmap;
    struct icon *icons;
    size_t n, cap;
    int x, y, size, spacing;
    bool vertical, placed;
} tray;

size_t tray_count(void)
{
    size_t n = 0;
    for (size_t i = 0; i < tray.n; i++)
        if (tray.icons[i].mapped)
            n++;
    return n;
}

static struct icon *find(xcb_window_t w)
{
    for (size_t i = 0; i < tray.n; i++)
        if (tray.icons[i].win == w || tray.icons[i].wrapper == w)
            return &tray.icons[i];
    return NULL;
}

bool tray_owns(xcb_window_t win)
{
    return tray.active && find(win) != NULL;
}

bool tray_is_wrapper(xcb_window_t win, bool *recolor)
{
    for (size_t i = 0; i < tray.n; i++)
        if (tray.icons[i].wrapper == win) {
            if (recolor)
                *recolor = tray.icons[i].recolor;
            return true;
        }
    return false;
}

static xcb_visualid_t find_argb_visual(void)
{
    xcb_depth_iterator_t d = xcb_screen_allowed_depths_iterator(wm.screen);
    for (; d.rem; xcb_depth_next(&d)) {
        if (d.data->depth != 32)
            continue;
        xcb_visualtype_iterator_t v = xcb_depth_visuals_iterator(d.data);
        for (; v.rem; xcb_visualtype_next(&v))
            if (v.data->_class == XCB_VISUAL_CLASS_TRUE_COLOR)
                return v.data->visual_id;
    }
    return 0;
}

bool tray_init(void)
{
    xcb_get_selection_owner_reply_t *r = xcb_get_selection_owner_reply(
        wm.conn, xcb_get_selection_owner(wm.conn, atoms._NET_SYSTEM_TRAY_S0), NULL);
    bool taken = r && r->owner != XCB_NONE;
    free(r);
    if (taken) {
        log_warn("tray: another system tray is running; deckwm's bar won't show icons");
        return false;
    }
    tray.argb_visual = find_argb_visual();
    if (tray.argb_visual) {
        tray.argb_cmap = xcb_generate_id(wm.conn);
        xcb_create_colormap(wm.conn, XCB_COLORMAP_ALLOC_NONE, tray.argb_cmap, wm.root,
                            tray.argb_visual);
    }
    tray.manager = xcb_generate_id(wm.conn);
    uint32_t one = 1;
    xcb_create_window(wm.conn, XCB_COPY_FROM_PARENT, tray.manager, wm.root, -1, -1, 1, 1, 0,
                      XCB_WINDOW_CLASS_INPUT_ONLY, XCB_COPY_FROM_PARENT,
                      XCB_CW_OVERRIDE_REDIRECT, &one);
    uint32_t orient = 0; /* horizontal */
    xcb_change_property(wm.conn, XCB_PROP_MODE_REPLACE, tray.manager,
                        atoms._NET_SYSTEM_TRAY_ORIENTATION, XCB_ATOM_CARDINAL, 32, 1, &orient);
    if (tray.argb_visual)
        xcb_change_property(wm.conn, XCB_PROP_MODE_REPLACE, tray.manager,
                            atoms._NET_SYSTEM_TRAY_VISUAL, XCB_ATOM_VISUALID, 32, 1,
                            &tray.argb_visual);
    xcb_set_selection_owner(wm.conn, tray.manager, atoms._NET_SYSTEM_TRAY_S0, XCB_CURRENT_TIME);
    /* Tell running tray apps there is a tray now (ICCCM MANAGER message). */
    xcb_client_message_event_t ev = {
        .response_type = XCB_CLIENT_MESSAGE, .format = 32, .window = wm.root,
        .type = atoms.MANAGER,
        .data.data32 = { XCB_CURRENT_TIME, atoms._NET_SYSTEM_TRAY_S0, tray.manager },
    };
    xcb_send_event(wm.conn, 0, wm.root, XCB_EVENT_MASK_STRUCTURE_NOTIFY, (const char *)&ev);
    tray.active = true;
    log_debug("tray: ready");
    return true;
}

static bool wants_recolor(const char *class)
{
    if (!wm.theme || !wm.theme->tray_recolor)
        return false;
    for (size_t i = 0; wm.config && i < wm.config->bar.ntray_original; i++)
        if (!strcasecmp(wm.config->bar.tray_original[i], class))
            return false;
    return true;
}

static void relayout(void)
{
    if (!tray.placed)
        return;
    int k = 0;
    for (size_t i = 0; i < tray.n; i++) {
        struct icon *ic = &tray.icons[i];
        if (!ic->mapped)
            continue;
        int off = k++ * (tray.size + tray.spacing);
        uint32_t v[] = { (uint32_t)(tray.x + (tray.vertical ? 0 : off)),
                         (uint32_t)(tray.y + (tray.vertical ? off : 0)),
                         (uint32_t)tray.size, (uint32_t)tray.size };
        xcb_configure_window(wm.conn, ic->wrapper,
                             XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y |
                             XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT, v);
        uint32_t s[] = { 0, 0, (uint32_t)tray.size, (uint32_t)tray.size };
        xcb_configure_window(wm.conn, ic->win,
                             XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y |
                             XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT, s);
        xcb_map_window(wm.conn, ic->wrapper);
    }
}

void tray_place(int x, int y, int size, int spacing, bool vertical)
{
    if (tray.placed && tray.x == x && tray.y == y && tray.size == size &&
        tray.spacing == spacing && tray.vertical == vertical)
        return;
    tray.x = x;
    tray.y = y;
    tray.size = size;
    tray.spacing = spacing;
    tray.vertical = vertical;
    tray.placed = true;
    relayout();
}

void tray_hide(void)
{
    tray.placed = false;
    for (size_t i = 0; i < tray.n; i++)
        xcb_unmap_window(wm.conn, tray.icons[i].wrapper);
}

static bool xembed_mapped(xcb_window_t w)
{
    xcb_get_property_reply_t *r = xcb_get_property_reply(wm.conn,
        xcb_get_property(wm.conn, 0, w, atoms._XEMBED_INFO, atoms._XEMBED_INFO, 0, 2), NULL);
    bool mapped = true; /* no _XEMBED_INFO: show it */
    if (r && xcb_get_property_value_length(r) >= 8)
        mapped = ((uint32_t *)xcb_get_property_value(r))[1] & XEMBED_MAPPED;
    free(r);
    return mapped;
}

static void dock(xcb_window_t icon_win)
{
    if (find(icon_win))
        return;
    if (tray.n == tray.cap) {
        size_t cap = tray.cap ? tray.cap * 2 : 8;
        struct icon *a = realloc(tray.icons, cap * sizeof *a);
        if (!a)
            return;
        tray.icons = a;
        tray.cap = cap;
    }
    struct icon *ic = &tray.icons[tray.n];
    memset(ic, 0, sizeof *ic);
    ic->win = icon_win;
    xcb_icccm_get_wm_class_reply_t cls;
    if (xcb_icccm_get_wm_class_reply(wm.conn, xcb_icccm_get_wm_class(wm.conn, icon_win),
                                     &cls, NULL)) {
        snprintf(ic->class, sizeof ic->class, "%s", cls.class_name ? cls.class_name : "");
        xcb_icccm_get_wm_class_reply_wipe(&cls);
    }
    ic->recolor = wants_recolor(ic->class);

    ic->wrapper = xcb_generate_id(wm.conn);
    int size = tray.size > 0 ? tray.size : 16;
    if (tray.argb_visual) {
        uint32_t vals[] = { 0, 0, 1, XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY, tray.argb_cmap };
        xcb_create_window(wm.conn, 32, ic->wrapper, wm.root, -size, -size, (uint16_t)size,
                          (uint16_t)size, 0, XCB_WINDOW_CLASS_INPUT_OUTPUT, tray.argb_visual,
                          XCB_CW_BACK_PIXEL | XCB_CW_BORDER_PIXEL | XCB_CW_OVERRIDE_REDIRECT |
                              XCB_CW_EVENT_MASK | XCB_CW_COLORMAP, vals);
    } else {
        uint32_t vals[] = { wm.theme ? wm.theme->bar_bg : 0, 1, XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY };
        xcb_create_window(wm.conn, XCB_COPY_FROM_PARENT, ic->wrapper, wm.root, -size, -size,
                          (uint16_t)size, (uint16_t)size, 0, XCB_WINDOW_CLASS_INPUT_OUTPUT,
                          wm.screen->root_visual,
                          XCB_CW_BACK_PIXEL | XCB_CW_OVERRIDE_REDIRECT | XCB_CW_EVENT_MASK, vals);
    }
    /* Under the windows: only fullscreen ones overlap the bar. */
    uint32_t below = XCB_STACK_MODE_BELOW;
    xcb_configure_window(wm.conn, ic->wrapper, XCB_CONFIG_WINDOW_STACK_MODE, &below);

    uint32_t mask = XCB_EVENT_MASK_STRUCTURE_NOTIFY | XCB_EVENT_MASK_PROPERTY_CHANGE;
    xcb_change_window_attributes(wm.conn, icon_win, XCB_CW_EVENT_MASK, &mask);
    xcb_change_save_set(wm.conn, XCB_SET_MODE_INSERT, icon_win);
    xcb_reparent_window(wm.conn, icon_win, ic->wrapper, 0, 0);
    ic->mapped = xembed_mapped(icon_win);
    if (ic->mapped)
        xcb_map_window(wm.conn, icon_win);
    xcb_client_message_event_t ev = {
        .response_type = XCB_CLIENT_MESSAGE, .format = 32, .window = icon_win,
        .type = atoms._XEMBED,
        .data.data32 = { XCB_CURRENT_TIME, XEMBED_EMBEDDED_NOTIFY, 0, ic->wrapper, 0 },
    };
    xcb_send_event(wm.conn, 0, icon_win, XCB_EVENT_MASK_NO_EVENT, (const char *)&ev);
    tray.n++;
    log_debug("tray: docked 0x%08x (%s)%s", icon_win, ic->class, ic->recolor ? "" : " original colors");
    relayout();
    wm_bars_changed();
}

static void undock(struct icon *ic, bool destroyed)
{
    log_debug("tray: undocked 0x%08x", ic->win);
    if (!destroyed) {
        xcb_change_save_set(wm.conn, XCB_SET_MODE_DELETE, ic->win);
        xcb_reparent_window(wm.conn, ic->win, wm.root, 0, 0);
    }
    xcb_destroy_window(wm.conn, ic->wrapper);
    size_t i = (size_t)(ic - tray.icons);
    memmove(ic, ic + 1, (tray.n - i - 1) * sizeof *ic);
    tray.n--;
    relayout();
    wm_bars_changed();
}

bool tray_handle_event(const xcb_generic_event_t *ev)
{
    if (!tray.active)
        return false;
    switch (ev->response_type & 0x7f) {
    case XCB_CLIENT_MESSAGE: {
        const xcb_client_message_event_t *m = (const void *)ev;
        if (m->type == atoms._NET_SYSTEM_TRAY_OPCODE && m->window == tray.manager) {
            if (m->data.data32[1] == SYSTEM_TRAY_REQUEST_DOCK)
                dock(m->data.data32[2]);
            return true;
        }
        return false;
    }
    case XCB_DESTROY_NOTIFY: {
        const xcb_destroy_notify_event_t *e = (const void *)ev;
        struct icon *ic = find(e->window);
        if (ic && ic->win == e->window) {
            undock(ic, true);
            return true;
        }
        return false;
    }
    case XCB_REPARENT_NOTIFY: {
        const xcb_reparent_notify_event_t *e = (const void *)ev;
        struct icon *ic = find(e->window);
        if (ic && ic->win == e->window && e->parent != ic->wrapper) {
            undock(ic, false);
            return true;
        }
        return false;
    }
    case XCB_PROPERTY_NOTIFY: {
        const xcb_property_notify_event_t *e = (const void *)ev;
        struct icon *ic = find(e->window);
        if (!ic || e->atom != atoms._XEMBED_INFO)
            return false;
        bool mapped = xembed_mapped(ic->win);
        if (mapped != ic->mapped) {
            ic->mapped = mapped;
            if (mapped) {
                xcb_map_window(wm.conn, ic->win);
            } else {
                xcb_unmap_window(wm.conn, ic->win);
                xcb_unmap_window(wm.conn, ic->wrapper);
            }
            relayout();
            wm_bars_changed();
        }
        return true;
    }
    case XCB_MAP_REQUEST: {
        const xcb_map_request_event_t *e = (const void *)ev;
        return find(e->window) != NULL;
    }
    default:
        return false;
    }
}

void tray_fini(void)
{
    if (tray.active && wm.conn && !xcb_connection_has_error(wm.conn)) {
        while (tray.n)
            undock(&tray.icons[tray.n - 1], false);
        xcb_destroy_window(wm.conn, tray.manager);
        if (tray.argb_cmap)
            xcb_free_colormap(wm.conn, tray.argb_cmap);
    }
    free(tray.icons);
    memset(&tray, 0, sizeof tray);
}
