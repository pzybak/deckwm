#include "gridmap.h"
#include "atoms.h"
#include "commands.h"
#include "comp.h"
#include "deck.h"
#include "json.h"
#include "keys.h"
#include "log.h"
#include "map.h"
#include "text.h"
#include "wm.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xkbcommon/xkbcommon.h>

static struct {
    bool open;
    int cx, cy;                 /* cursor */
    struct output *out;
    struct map_input in;
    struct deco ops;            /* the overview */
    struct deco win_ops;        /* the map window */
    xcb_window_t win;           /* the map window, or 0 */
} g;

/* ---------- the model, from the WM ---------- */

static void label_cb(void *ctx, const void *client, char *label, size_t len, bool *focused)
{
    const struct client *c = client;
    char cls[64];
    snprintf(cls, sizeof cls, "%s", c->class ? c->class : "?");
    if (wm.theme && wm.theme->uppercase_class)
        for (char *p = cls; *p; p++)
            if (*p >= 'a' && *p <= 'z')
                *p = (char)(*p - 32);
    snprintf(label, len, "%s %s", cls, c->title ? c->title : "");
    *focused = c == wm.focus;
}

static void build_model(bool interactive)
{
    map_input_free(&g.in);
    struct map_input *in = &g.in;
    *in = (struct map_input){ 0 };
    in->cols = wm.grid.cols;
    in->rows = wm.grid.rows;
    in->interactive = interactive;
    in->cur_gx = interactive ? g.cx : -1;
    in->cur_gy = interactive ? g.cy : -1;
    struct output *fo = wm.focus_out;
    in->aspect = fo && fo->workarea.h > 0 ? (double)fo->workarea.w / fo->workarea.h : 16.0 / 9;
    struct node *n;
    list_for_each(n, &wm.grid.nodes, link) {
        if (!grid_in_bounds(&wm.grid, n->gx, n->gy))
            continue;
        struct map_node *mn = map_add_node(in, n->gx, n->gy);
        if (!mn)
            break;
        snprintf(mn->name, sizeof mn->name, "%s", n->name ? n->name : "");
        mn->slot = n->slot;
        mn->pinned = n->pinned;
        mn->current = n == wm.cur;
        if (n->output && n->output != wm.focus_out)
            snprintf(mn->elsewhere, sizeof mn->elsewhere, "%s", n->output->name);
        if (n->live)
            in->live++;
        map_add_tree(mn, n->ws, label_cb, NULL);
        /* Floating windows where they sit on the node's output. */
        struct rect area = n->last_area.w > 0 ? n->last_area
                         : fo ? fo->rect : (struct rect){ 0, 0, 1, 1 };
        struct client *c;
        list_for_each(c, &n->floating, float_link) {
            struct map_win *mw = map_add_win(mn);
            if (!mw)
                break;
            mw->x = (double)(c->float_rect.x - area.x) / area.w;
            mw->y = (double)(c->float_rect.y - area.y) / area.h;
            mw->w = (double)c->float_rect.w / area.w;
            mw->h = (double)c->float_rect.h / area.h;
            mw->floating = true;
            label_cb(NULL, c, mw->label, sizeof mw->label, &mw->focused);
        }
        list_for_each(c, &wm.clients, link)
            if (c->node == n && c->urgent)
                mn->urgent = true;
        in->windows += (int)(con_window_count(n->ws) + list_length(&n->floating));
    }
}

static int measure(void *ctx, const char *s)
{
    return text_width(ctx, s);
}

static bool metrics_for(const struct output *o, struct map_metrics *m)
{
    if (!o || !o->font)
        return false;
    *m = (struct map_metrics){ .pad = o->pad > 2 ? o->pad : 2, .ascent = font_ascent(o->font),
                               .line = font_height(o->font),
                               .border = o->deco.border > 0 ? o->deco.border : 1 };
    return true;
}

static bool output_alive(const struct output *o)
{
    struct output *it;
    list_for_each(it, &wm.outputs, link)
        if (it == o)
            return true;
    return false;
}

/* ---------- the overview ---------- */

bool gridmap_is_open(void)
{
    return g.open;
}

void gridmap_close(void)
{
    if (!g.open)
        return;
    g.open = false;
    overlay_ungrab();
    comp_schedule();
}

bool gridmap_toggle(const char **err)
{
    if (g.open) {
        gridmap_close();
        return true;
    }
    if (!comp_active()) {
        *err = "the grid map needs deckwm's compositor (it is off or another one runs)";
        return false;
    }
    if (!wm.focus_out || !wm.focus_out->font || !wm.theme || !wm.cur) {
        *err = "no output to show the map on";
        return false;
    }
    if (deck_is_open())
        deck_close();
    if (!overlay_grab()) {
        *err = "another program holds the keyboard";
        return false;
    }
    g.open = true;
    g.out = wm.focus_out;
    g.cx = wm.cur->gx;
    g.cy = wm.cur->gy;
    comp_overlay_opened();
    comp_schedule();
    return true;
}

const struct deco *gridmap_ops(struct font **font, struct rect *r, struct rect *clip)
{
    struct map_metrics m;
    if (!g.open || !wm.theme || !output_alive(g.out) || !metrics_for(g.out, &m)) {
        if (g.open)
            gridmap_close();
        return NULL;
    }
    build_model(true);
    struct rect a = g.out->workarea;
    map_build(&g.ops, wm.theme, &m, a, &g.in, measure, g.out->font);
    *font = g.out->font;
    *r = a;
    *clip = a;
    return &g.ops;
}

static void run(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void run(const char *fmt, ...)
{
    char cmd[64], *err = NULL;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(cmd, sizeof cmd, fmt, ap);
    va_end(ap);
    if (!cmd_run(cmd, &err)) {
        log_warn("map: \"%s\" failed: %s", cmd, err ? err : "?");
        free(err);
    }
}

static void move_cursor(int dx, int dy)
{
    int x = g.cx + dx, y = g.cy + dy;
    if (x >= 0 && y >= 0 && x < wm.grid.cols && y < wm.grid.rows) {
        g.cx = x;
        g.cy = y;
    }
    comp_schedule();
}

bool gridmap_key(const xcb_key_press_event_t *ev)
{
    if (!g.open)
        return false;
    const char *bound = keys_match(wm.config, ev->detail, ev->state, false);
    if (bound && !strncmp(bound, "map", 3) && (bound[3] == '\0' || bound[3] == ' ')) {
        gridmap_close();
        return true;
    }
    uint32_t sym = keys_keysym(ev->detail, ev->state);
    bool ctrl = ev->state & XCB_MOD_MASK_CONTROL, shift = ev->state & XCB_MOD_MASK_SHIFT;
    int x = g.cx + 1, y = g.cy + 1;
    /* Number keys by keycode position, so Shift/Ctrl don't change them. */
    uint32_t base = keys_keysym(ev->detail, 0);
    if (base >= XKB_KEY_1 && base <= XKB_KEY_9) {
        int k = (int)(base - XKB_KEY_0);
        if (ctrl) {
            /* Pin the number to the node under the cursor; stay open. */
            run("pin %d %d,%d", k, x, y);
            comp_schedule();
            return true;
        }
        gridmap_close();
        run("jack %d", k);
        return true;
    }
    switch (sym) {
    case XKB_KEY_Escape:
        gridmap_close();
        break;
    case XKB_KEY_Left: case XKB_KEY_h: case XKB_KEY_KP_Left: move_cursor(-1, 0); break;
    case XKB_KEY_Right: case XKB_KEY_l: case XKB_KEY_KP_Right: move_cursor(1, 0); break;
    case XKB_KEY_Up: case XKB_KEY_k: case XKB_KEY_KP_Up: move_cursor(0, -1); break;
    case XKB_KEY_Down: case XKB_KEY_j: case XKB_KEY_KP_Down: move_cursor(0, 1); break;
    case XKB_KEY_Return: case XKB_KEY_KP_Enter:
        gridmap_close();
        run(shift ? "carry %d,%d" : "jack %d,%d", x, y);
        break;
    case XKB_KEY_n: case XKB_KEY_N: {
        char text[64];
        const char *err = NULL;
        snprintf(text, sizeof text, ":name --node %d,%d ", x, y);
        gridmap_close();
        if (!deck_open_text(text, &err))
            log_warn("map: %s", err);
        break;
    }
    default:
        break;
    }
    return true;
}

bool gridmap_button(const xcb_button_press_event_t *ev)
{
    if (!g.open)
        return false;
    struct map_metrics m;
    int gx, gy;
    build_model(true);
    if (ev->detail == 1 && metrics_for(g.out, &m) &&
        map_cell_at(&m, g.out->workarea, &g.in, measure, g.out->font, ev->root_x, ev->root_y,
                    &gx, &gy)) {
        gridmap_close();
        run("jack %d,%d", gx + 1, gy + 1);
        return true;
    }
    if (ev->detail == 1 || ev->detail == 3)
        gridmap_close();
    return true;
}

/* ---------- the map window ---------- */

bool gridmap_is_window(xcb_window_t win)
{
    return win && win == g.win;
}

bool gridmap_window(const char **err)
{
    if (!comp_active()) {
        *err = "the map window needs deckwm's compositor (it is off or another one runs)";
        return false;
    }
    struct client *c = g.win ? client_find(g.win) : NULL;
    if (c) {
        /* One is enough: go to it. */
        if (c->node && c->node != wm.cur)
            wm_show_node(c->node);
        wm_focus(c);
        return true;
    }
    g.win = xcb_generate_id(wm.conn);
    uint32_t bg = wm.theme ? wm.theme->bar_bg : 0;
    uint32_t vals[] = { bg };
    xcb_create_window(wm.conn, XCB_COPY_FROM_PARENT, g.win, wm.root, 0, 0, 480, 270, 0,
                      XCB_WINDOW_CLASS_INPUT_OUTPUT, XCB_COPY_FROM_PARENT, XCB_CW_BACK_PIXEL,
                      vals);
    static const char cls[] = "deckwm-map\0DeckMap";
    xcb_change_property(wm.conn, XCB_PROP_MODE_REPLACE, g.win, XCB_ATOM_WM_CLASS,
                        XCB_ATOM_STRING, 8, sizeof cls, cls);
    static const char title[] = "grid map";
    xcb_change_property(wm.conn, XCB_PROP_MODE_REPLACE, g.win, atoms._NET_WM_NAME,
                        atoms.UTF8_STRING, 8, sizeof title - 1, title);
    xcb_change_property(wm.conn, XCB_PROP_MODE_REPLACE, g.win, XCB_ATOM_WM_NAME,
                        XCB_ATOM_STRING, 8, sizeof title - 1, title);
    client_manage(g.win, false);
    if (!client_find(g.win)) {
        xcb_destroy_window(wm.conn, g.win);
        g.win = 0;
        *err = "could not open the map window";
        return false;
    }
    return true;
}

bool gridmap_close_window(xcb_window_t win)
{
    if (!gridmap_is_window(win))
        return false;
    /* DestroyNotify then unmanages it like any closing window. */
    xcb_destroy_window(wm.conn, win);
    g.win = 0;
    return true;
}

const struct deco *gridmap_window_ops(xcb_window_t win, struct rect r, struct font **font)
{
    struct client *c = gridmap_is_window(win) ? client_find(win) : NULL;
    struct output *o = c ? wm_output_for(c) : NULL;
    struct map_metrics m;
    if (!c || !wm.theme || !metrics_for(o, &m) || r.w < 8 || r.h < 8)
        return NULL;
    build_model(false);
    /* Cells keep the shape of the screen the nodes are shown on. */
    g.in.aspect = o->workarea.h > 0 ? (double)o->workarea.w / o->workarea.h : 16.0 / 9;
    map_build(&g.win_ops, wm.theme, &m, r, &g.in, measure, o->font);
    *font = o->font;
    return &g.win_ops;
}

bool gridmap_window_click(xcb_window_t win, int root_x, int root_y, uint8_t button)
{
    struct client *c = gridmap_is_window(win) ? client_find(win) : NULL;
    struct output *o = c ? wm_output_for(c) : NULL;
    struct map_metrics m;
    if (!c)
        return false;
    int gx, gy;
    struct rect r = { c->x, c->y, c->w, c->h };
    build_model(false);
    if (button == 1 && metrics_for(o, &m) &&
        map_cell_at(&m, r, &g.in, measure, o->font, root_x, root_y, &gx, &gy))
        run("jack %d,%d", gx + 1, gy + 1);
    return true;
}

void gridmap_before_restart(void)
{
    gridmap_close();
    struct client *c = g.win ? client_find(g.win) : NULL;
    if (c)
        client_unmanage(c, false);
    if (g.win)
        xcb_destroy_window(wm.conn, g.win);
    g.win = 0;
}

void gridmap_fini(void)
{
    gridmap_close();
    if (g.win)
        gridmap_close_window(g.win);
    map_input_free(&g.in);
    deco_free(&g.ops);
    deco_free(&g.win_ops);
    memset(&g, 0, sizeof g);
}

void gridmap_dump(struct json_writer *w)
{
    jw_obj_begin(w);
    jw_key(w, "open"); jw_bool(w, g.open);
    char tmp[16];
    snprintf(tmp, sizeof tmp, "%d,%d", g.cx + 1, g.cy + 1);
    jw_key(w, "cursor"); jw_str(w, g.open ? tmp : NULL);
    jw_key(w, "window"); jw_int(w, g.win);
    build_model(g.open);
    jw_key(w, "live"); jw_int(w, g.in.live);
    jw_key(w, "windows"); jw_int(w, g.in.windows);
    /* Where each node's cell is, in the overview and in the window (for
     * tests and scripts that click). */
    for (int pass = 0; pass < 2; pass++) {
        struct client *c = pass && g.win ? client_find(g.win) : NULL;
        struct output *o = pass ? (c ? wm_output_for(c) : NULL) : g.out;
        struct map_metrics m;
        jw_key(w, pass ? "window_cells" : "cells");
        jw_arr_begin(w);
        if ((pass ? c != NULL : g.open) && metrics_for(o, &m)) {
            build_model(!pass);
            struct rect r = pass ? (struct rect){ c->x, c->y, c->w, c->h } : o->workarea;
            if (pass)
                g.in.aspect = o->workarea.h > 0 ? (double)o->workarea.w / o->workarea.h : 1.7;
            for (int i = 0; i < g.in.nnodes; i++) {
                const struct map_node *n = &g.in.nodes[i];
                struct rect cr = map_cell_rect(&m, r, &g.in, measure, o->font, n->gx, n->gy);
                snprintf(tmp, sizeof tmp, "%d,%d", n->gx + 1, n->gy + 1);
                jw_obj_begin(w);
                jw_key(w, "coords"); jw_str(w, tmp);
                jw_key(w, "x"); jw_int(w, cr.x);
                jw_key(w, "y"); jw_int(w, cr.y);
                jw_key(w, "w"); jw_int(w, cr.w);
                jw_key(w, "h"); jw_int(w, cr.h);
                jw_obj_end(w);
            }
        }
        jw_arr_end(w);
    }
    jw_obj_end(w);
}
