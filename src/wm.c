#include "wm.h"
#include "atoms.h"
#include "boot.h"
#include "buf.h"
#include "commands.h"
#include "comp.h"
#include "config.h"
#include "deck.h"
#include "desktop.h"
#include "floating.h"
#include "gridmap.h"
#include "keys.h"
#include "laptop.h"
#include "lock.h"
#include "log.h"
#include "notifyd.h"
#include "restart.h"
#include "spawn.h"
#include "startup.h"
#include "bar.h"
#include "text.h"
#include "tray.h"
#include "volume.h"
#include "wifi.h"

#include <math.h>
#include <stdio.h>
#include <time.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <xcb/xcb_icccm.h>

struct wm wm;

extern const char deckwm_default_config[];

enum { WM_STATE_ICONIC = 3 };

/* _NET_WM_STATE actions. */
enum { NET_WM_STATE_REMOVE = 0, NET_WM_STATE_ADD = 1, NET_WM_STATE_TOGGLE = 2 };

static const char *const request_names[] = {
    [1] = "CreateWindow", [2] = "ChangeWindowAttributes",
    [3] = "GetWindowAttributes", [4] = "DestroyWindow", [7] = "ReparentWindow",
    [8] = "MapWindow", [10] = "UnmapWindow", [12] = "ConfigureWindow",
    [14] = "GetGeometry", [15] = "QueryTree", [18] = "ChangeProperty",
    [19] = "DeleteProperty", [20] = "GetProperty", [25] = "SendEvent",
    [28] = "GrabButton", [29] = "UngrabButton", [33] = "GrabKey",
    [42] = "SetInputFocus", [61] = "ClearArea", [113] = "KillClient",
};

static void log_x_error(const xcb_generic_error_t *e)
{
    const char *req = e->major_code < sizeof request_names / sizeof *request_names
                          ? request_names[e->major_code] : NULL;
    /* BadWindow (3), BadMatch (8) and BadDrawable (9) are normal races with
     * clients that just went away. */
    enum log_level lvl = (e->error_code == 3 || e->error_code == 8 ||
                          e->error_code == 9 || comp_error_is_benign(e)) ? LOG_DEBUG : LOG_WARN;
    log_msg(lvl, "X error %u on request %s (%u.%u), resource 0x%x",
            e->error_code, req ? req : "?", e->major_code, e->minor_code,
            e->resource_id);
}

/* ---------- nodes ---------- */

static bool node_has_windows(const struct node *n)
{
    return con_window_count(n->ws) > 0 || !list_empty(&n->floating);
}

const char *wm_node_label(const struct node *n, char *buf, size_t len)
{
    if (n->name)
        return n->name;
    return grid_coords(n, buf, len);
}

/* EWMH desktops: live nodes in the order they came into existence. */
static void update_desktops(void)
{
    struct node *live[256];
    size_t n = grid_live_nodes(&wm.grid, live, 256);
    uint32_t count = (uint32_t)n, current = 0;
    struct buf names = BUF_INIT;
    for (size_t i = 0; i < n; i++) {
        char tmp[16];
        const char *label = wm_node_label(live[i], tmp, sizeof tmp);
        buf_append(&names, label, strlen(label) + 1);
        if (live[i] == wm.cur)
            current = (uint32_t)i;
    }
    xcb_change_property(wm.conn, XCB_PROP_MODE_REPLACE, wm.root,
                        atoms._NET_NUMBER_OF_DESKTOPS, XCB_ATOM_CARDINAL, 32, 1, &count);
    xcb_change_property(wm.conn, XCB_PROP_MODE_REPLACE, wm.root,
                        atoms._NET_CURRENT_DESKTOP, XCB_ATOM_CARDINAL, 32, 1, &current);
    xcb_change_property(wm.conn, XCB_PROP_MODE_REPLACE, wm.root,
                        atoms._NET_DESKTOP_NAMES, atoms.UTF8_STRING, 8,
                        (uint32_t)names.len, names.data ? names.data : "");
    buf_free(&names);
    uint32_t geo[2] = { (uint32_t)wm.screen_rect.w, (uint32_t)wm.screen_rect.h };
    xcb_change_property(wm.conn, XCB_PROP_MODE_REPLACE, wm.root,
                        atoms._NET_DESKTOP_GEOMETRY, XCB_ATOM_CARDINAL, 32, 2, geo);
    struct client *c;
    list_for_each(c, &wm.clients, link) {
        uint32_t d = 0xFFFFFFFF; /* docks and sticky windows: all desktops */
        for (size_t i = 0; c->node && !c->sticky && i < n; i++)
            if (live[i] == c->node)
                d = (uint32_t)i;
        xcb_change_property(wm.conn, XCB_PROP_MODE_REPLACE, c->win,
                            atoms._NET_WM_DESKTOP, XCB_ATOM_CARDINAL, 32, 1, &d);
    }
}

static struct node *desktop_node(uint32_t index)
{
    struct node *live[256];
    size_t n = grid_live_nodes(&wm.grid, live, 256);
    return index < n ? live[index] : NULL;
}

void wm_refresh_node(struct node *n)
{
    if (!n)
        return;
    grid_set_live(&wm.grid, n, n->output || n == wm.cur || node_has_windows(n));
    if (!n->live)
        grid_collect(&wm.grid, n);
    update_desktops();
    wm_bars_changed();
}

void wm_move_client_to_node(struct client *c, struct node *dst)
{
    struct node *src = c->node;
    if (!src || src == dst)
        return;
    if (c->con) {
        tree_remove_window(c->con);
        wm.focus_con = NULL;
        c->node = dst;
        tree_insert_window(dst->ws, c->con);
    } else if (c->floating) {
        list_remove(&c->float_link);
        c->node = dst;
        list_append(&dst->floating, &c->float_link);
    }
    wm_refresh_node(dst);
    wm_refresh_node(src);
}

struct node *client_node(const struct client *c)
{
    return c->node;
}

bool wm_same_node(const struct client *a, const struct client *b)
{
    return a->node && a->node == b->node;
}

void wm_tile_attach(struct client *c)
{
    struct client *t = c->transient_for ? client_find(c->transient_for) : NULL;
    c->node = (t && t->node) ? t->node : wm.cur;
    tree_insert_window(c->node->ws, c->con);
}

void wm_float_attach(struct client *c)
{
    struct client *t = c->transient_for ? client_find(c->transient_for) : NULL;
    if (!c->node)
        c->node = (t && t->node) ? t->node : wm.cur;
    list_remove(&c->float_link);
    list_append(&c->node->floating, &c->float_link);
}

void wm_float_detach(struct client *c)
{
    list_remove(&c->float_link);
}

/* ---------- floating placement ---------- */

static struct rect clamp_to(struct rect r, struct rect area)
{
    if (r.w > area.w) r.w = area.w;
    if (r.h > area.h) r.h = area.h;
    if (r.x + r.w > area.x + area.w) r.x = area.x + area.w - r.w;
    if (r.y + r.h > area.y + area.h) r.y = area.y + area.h - r.h;
    if (r.x < area.x) r.x = area.x;
    if (r.y < area.y) r.y = area.y;
    return r;
}

static struct rect centered(int w, int h, struct rect over)
{
    return (struct rect){ over.x + (over.w - w) / 2, over.y + (over.h - h) / 2, w, h };
}

void wm_place_floating_initial(struct client *c, int x, int y, int w, int h)
{
    client_apply_size_hints(c, &w, &h);
    struct rect f = client_outer_rect(c, x, y, w, h);
    struct client *t = c->transient_for ? client_find(c->transient_for) : NULL;
    if (t && t->visible)
        f = centered(f.w, f.h, t->frame_rect);
    else if (!c->hints.user_pos || (x == 0 && y == 0))
        f = centered(f.w, f.h, wm.workarea);
    c->float_rect = clamp_to(f, wm.workarea);
}

void wm_place_floating(struct client *c)
{
    int w = c->w > 1 ? c->w : wm.workarea.w / 2;
    int h = c->h > 1 ? c->h : wm.workarea.h / 2;
    struct rect f = client_outer_rect(c, 0, 0, w, h);
    c->float_rect = clamp_to(centered(f.w, f.h, wm.workarea), wm.workarea);
}

/* ---------- layout ---------- */

static void apply_tiled(struct con *con)
{
    if (con->type == CON_WINDOW) {
        struct client *c = con->client;
        if (!c)
            return; /* placeholder waiting for its window */
        if (con->visible)
            client_place(c, con->rect);
        client_show(c, con->visible);
        return;
    }
    struct con *ch;
    list_for_each(ch, &con->children, link)
        apply_tiled(ch);
}

/* Stacking, bottom to top: desktops, tiled, floating, docks, fullscreen. */
static void restack(void)
{
    struct client *c;
    xcb_window_t *order = calloc(list_length(&wm.clients) + 1, sizeof *order);
    if (!order)
        return;
    size_t n = 0;
    for (int pass = 0; pass < 5; pass++) {
        list_for_each(c, &wm.clients, link) {
            int layer;
            if (c->type == WTYPE_DESKTOP) layer = 0;
            else if (c->fullscreen && c->visible) layer = 4;
            else if (c->type == WTYPE_DOCK) layer = 3;
            else if (c->floating) continue; /* added below in float order */
            else if (!c->node) continue;
            else layer = 1;
            if (layer == pass)
                order[n++] = c->frame ? c->frame : c->win;
        }
        if (pass == 2) {
            struct node *nd;
            list_for_each(nd, &wm.grid.nodes, link) {
                if (!nd->output)
                    continue;
                list_for_each(c, &nd->floating, float_link)
                    if (!c->fullscreen)
                        order[n++] = c->frame;
            }
            /* ICE panels drop over everything on the node. */
            list_for_each(c, &wm.clients, link)
                if (c->ice && c->visible)
                    order[n++] = c->frame;
        }
    }
    /* Stack each window directly above the previous one. */
    for (size_t i = 1; i < n; i++) {
        uint32_t v[] = { order[i - 1], XCB_STACK_MODE_ABOVE };
        xcb_configure_window(wm.conn, order[i],
                             XCB_CONFIG_WINDOW_SIBLING | XCB_CONFIG_WINDOW_STACK_MODE, v);
    }
    xcb_change_property(wm.conn, XCB_PROP_MODE_REPLACE, wm.root,
                        atoms._NET_CLIENT_LIST_STACKING, XCB_ATOM_WINDOW, 32,
                        (uint32_t)n, order);
    free(order);
}

void wm_arrange(void)
{
    struct node *n;
    list_for_each(n, &wm.grid.nodes, link) {
        struct output *o = n->output;
        bool shown = o != NULL;
        if (shown) {
            tree_layout(n->ws, o->workarea, o->rect, &o->lp);
            apply_tiled(n->ws);
        } else {
            /* Hidden node: nothing of it is visible. */
            struct client *c;
            list_for_each(c, &wm.clients, link)
                if (c->node == n && c->con)
                    client_show(c, false);
        }
        struct client *c;
        list_for_each(c, &n->floating, float_link) {
            if (shown) {
                client_place(c, c->fullscreen ? o->rect : c->float_rect);
                client_show(c, true);
            } else {
                client_show(c, false);
            }
        }
    }
    ice_arrange();
    restack();
    /* Mark the end of this layout pass in the request stream. */
    xcb_get_input_focus_cookie_t ck = xcb_get_input_focus(wm.conn);
    xcb_discard_reply(wm.conn, ck.sequence);
    wm.enter_ignore_seq = ck.sequence;
}

struct con *wm_selected_con(void)
{
    if (wm.focus_con)
        return wm.focus_con;
    return wm.focus ? wm.focus->con : NULL;
}

/* ---------- focus ---------- */

void wm_frame_damaged(struct client *c)
{
    if (!c->frame)
        return;
    /* With the compositor the frame is only a backdrop; it draws the
     * decorations itself. Without it, the frame color is all there is. */
    const struct theme *t = wm.theme;
    uint32_t px = comp_active() ? t->background
                : c->urgent ? t->urgent.border
                : c == wm.focus ? t->focused.border : t->unfocused.border;
    comp_schedule();
    xcb_change_window_attributes(wm.conn, c->frame, XCB_CW_BACK_PIXEL, &px);
    xcb_clear_area(wm.conn, 0, c->frame, 0, 0, 0, 0);
}

static void set_active_window(xcb_window_t w)
{
    xcb_change_property(wm.conn, XCB_PROP_MODE_REPLACE, wm.root,
                        atoms._NET_ACTIVE_WINDOW, XCB_ATOM_WINDOW, 32, 1, &w);
}

void wm_focus(struct client *c)
{
    struct client *old = wm.focus;
    static uint64_t focus_clock;
    wm.focus = c;
    wm.focus_con = NULL;
    if (c)
        c->focus_stamp = ++focus_clock;
    if (c && c->con)
        tree_focus(c->con);
    if (c && c->node)
        c->node->focus_floating = c->floating;
    /* Focusing a window on another output moves keyboard focus there. */
    if (c && c->node && c->node->output && c->node->output != wm.focus_out)
        wm_set_focus_output(c->node->output);
    if (c && c->floating && c->node && !c->scratch) {
        /* Raise within the floating layer. */
        list_remove(&c->float_link);
        list_append(&c->node->floating, &c->float_link);
    }
    /* Focus decides which tab of a tabbed/stacked container is shown, so
     * lay out first: the window must be mapped before it can take focus. */
    wm_arrange();
    if (old && old != c) {
        wm_frame_damaged(old);
        client_update_net_wm_state(old);
    }
    if (!c) {
        xcb_set_input_focus(wm.conn, XCB_INPUT_FOCUS_POINTER_ROOT, wm.check_win,
                            XCB_CURRENT_TIME);
        set_active_window(XCB_NONE);
        return;
    }
    if (c->urgent)
        client_set_urgent(c, false);
    /* ICCCM 4.1.7 input models: only set focus if the client takes input;
     * WM_TAKE_FOCUS clients are told so they can pick their own window. */
    if (c->input_hint || !c->can_take_focus)
        xcb_set_input_focus(wm.conn, XCB_INPUT_FOCUS_POINTER_ROOT, c->win, wm.last_time);
    if (c->can_take_focus)
        client_send_protocol(c, atoms.WM_TAKE_FOCUS);
    set_active_window(c->win);
    wm_frame_damaged(c);
    client_update_net_wm_state(c);
}

void wm_set_focus_output(struct output *o)
{
    if (!o)
        return;
    wm.focus_out = o;
    if (o->node)
        wm.cur = o->node;
    wm.workarea = o->workarea;
    if (o->deco.header)
        wm.deco = o->deco;
    if (o->lp.tab_height)
        wm.lp = o->lp;
}

void wm_focus_output(struct output *o)
{
    if (!o || !o->node)
        return;
    struct client *c = wm_node_focus_candidate(o->node);
    if (c) {
        wm_focus(c);
    } else {
        wm_set_focus_output(o);
        wm_focus(NULL);
    }
}

/* ---------- theme ---------- */

static int scaled(int px, double scale)
{
    int v = (int)lround(px * scale);
    return px > 0 && v < 1 ? 1 : v;
}

/* Set when the bars' fonts change: the next bar update repaints them
 * whole instead of only what differs. */
static bool bars_stale;

void wm_apply_theme_to_outputs(void)
{
    const struct theme *t = wm.theme;
    if (!t)
        return;
    const char *family = wm.config && wm.config->font ? wm.config->font : t->font;
    double pt = wm.config ? wm.config->font_size : 9;
    struct output *o;
    list_for_each(o, &wm.outputs, link) {
        double px = text_pt_to_px(pt, o->dpi > 0 ? o->dpi : 96);
        struct font *f = font_open_visual(family, px);
        if (!f) {
            log_warn("font \"%s\" not found; using monospace", family);
            f = font_open_visual("monospace", px);
        }
        font_close(o->font);
        o->font = f;
        int fh = f ? font_height(f) : (int)px;
        double s = o->scale > 0 ? o->scale : 1;
        o->pad = scaled(t->pad, s);
        o->chamfer = t->shape == FRAME_CHAMFER ? scaled(t->chamfer, s) : 0;
        o->deco.border = scaled(t->border, s);
        o->deco.header = fh + 2 * scaled(3, s) + o->deco.border;
        o->deco.footer = t->footer_right.n > 0 ? fh + scaled(2, s) : 0;
        o->lp.gap = scaled(t->gap, s);
        o->lp.tab_height = o->deco.header;
        log_info("output %s: %.0f dpi, scale %.2f, font %s at %.1f px, header %d px",
                 o->name, o->dpi, s, f ? font_family(f) : "?", px, o->deco.header);
    }
    /* New fonts: the bars' last drawing can't be compared with the next. */
    bars_stale = true;
    if (wm.focus_out)
        wm_set_focus_output(wm.focus_out);
}

/* ---------- bar ---------- */

static int bar_measure(void *ctx, const char *s)
{
    return text_width(ctx, s);
}

static struct bar_fields config_fields(void)
{
    struct bar_fields f = { .n = 0 };
    for (int i = 0; wm.config && i < wm.config->bar.nfields && i < BAR_MAX_FIELDS; i++)
        f.f[f.n++] = (enum bar_field)wm.config->bar.fields[i];
    return f;
}

static enum bar_side output_bar_side(const struct output *o)
{
    for (size_t i = 0; wm.config && i < wm.config->noutputs; i++)
        if (!strcmp(wm.config->outputs[i].name, o->name) && wm.config->outputs[i].bar_side >= 0)
            return (enum bar_side)wm.config->outputs[i].bar_side;
    return wm.config ? (enum bar_side)wm.config->bar.side : BAR_TOP;
}

static struct bar_metrics output_bar_metrics(const struct output *o)
{
    return (struct bar_metrics){
        .pad = o->pad, .ascent = font_ascent(o->font), .line = font_height(o->font),
        .border = o->deco.border,
    };
}

/* Sides and rectangles; must run before work areas are computed. */
static void layout_bars(void)
{
    struct bar_fields f = config_fields();
    struct output *o;
    list_for_each(o, &wm.outputs, link) {
        o->bar_side = output_bar_side(o);
        o->bar_rect = (struct rect){ 0, 0, 0, 0 };
        if (!o->font || o->bar_side == BAR_NONE || f.n == 0)
            continue;
        struct bar_metrics m = output_bar_metrics(o);
        int t = bar_thickness(wm.theme, &m, o->bar_side, &f, bar_measure, o->font);
        struct rect r = o->rect;
        switch (o->bar_side) {
        case BAR_TOP: o->bar_rect = (struct rect){ r.x, r.y, r.w, t }; break;
        case BAR_BOTTOM: o->bar_rect = (struct rect){ r.x, r.y + r.h - t, r.w, t }; break;
        case BAR_LEFT: o->bar_rect = (struct rect){ r.x, r.y, t, r.h }; break;
        case BAR_RIGHT: o->bar_rect = (struct rect){ r.x + r.w - t, r.y, t, r.h }; break;
        case BAR_NONE: break;
        }
    }
}

static bool node_urgent(const struct node *n)
{
    const struct client *c;
    list_for_each(c, &wm.clients, link)
        if (c->node == n && c->urgent)
            return true;
    return false;
}

/* The output that carries the tray: the primary one with a tray field,
 * else the first such output. */
static struct output *tray_output(const struct bar_fields *f)
{
    bool want = false;
    for (int i = 0; i < f->n; i++)
        want = want || f->f[i] == BF_TRAY;
    if (!want)
        return NULL;
    struct output *o, *first = NULL;
    list_for_each(o, &wm.outputs, link) {
        if (!o->bar_rect.w)
            continue;
        if (o->primary)
            return o;
        if (!first)
            first = o;
    }
    return first;
}

void wm_bars_changed(void)
{
    if (!wm.theme || !wm.outputs.next)
        return;
    struct bar_fields f = config_fields();
    struct output *to = tray_output(&f);
    bool tray_placed = false;
    struct output *o;
    list_for_each(o, &wm.outputs, link) {
        if (!o->bar_rect.w || !o->node) {
            o->bar.n = 0;
            continue;
        }
        struct bar_input in = {
            .st = &wm.status, .coords = NULL, .name = o->node->name,
            .notify_count = notifyd_missed(), .dnd = notifyd_dnd_on(),
            .seconds = wm.config->bar.seconds, .date = wm.config->bar.date,
            .now = (long)time(NULL),
        };
        char coords[16];
        in.coords = grid_coords(o->node, coords, sizeof coords);
        for (int i = 0; i < 9; i++) {
            int gx = o->node->gx + i % 3 - 1, gy = o->node->gy + i / 3 - 1;
            if (!grid_in_bounds(&wm.grid, gx, gy)) {
                in.cells[i] = CELL_OUT;
                continue;
            }
            const struct node *n = grid_find(&wm.grid, gx, gy);
            if (i == 4)
                in.cells[i] = CELL_CURRENT;
            else if (n && node_urgent(n))
                in.cells[i] = CELL_ALERT;
            else if (n && (con_window_count(n->ws) || !list_empty(&n->floating)))
                in.cells[i] = CELL_WINDOWS;
            else
                in.cells[i] = CELL_EMPTY;
        }
        struct bar_metrics m = output_bar_metrics(o);
        int icon = m.line;
        struct bar_fields of = f;
        if (o == to) {
            in.tray_count = (int)tray_count();
            in.tray_icon = icon;
        } else {
            /* Only one output carries the tray. */
            of.n = 0;
            for (int i = 0; i < f.n; i++)
                if (f.f[i] != BF_TRAY)
                    of.f[of.n++] = f.f[i];
        }
        int tx, ty;
        /* Build into a spare list and compare with what's on screen, so
         * only the fields that changed are repainted (most ticks change
         * just the clock, many change nothing). */
        static struct deco next;
        bar_build(&next, wm.theme, &m, (enum bar_side)o->bar_side, o->bar_rect, &of, &in,
                  bar_measure, o->font, &tx, &ty);
        struct rect area;
        bool same_place = next.n && !bars_stale && o->bar_rect.x == o->bar_shown.x &&
                          o->bar_rect.y == o->bar_shown.y && o->bar_rect.w == o->bar_shown.w &&
                          o->bar_rect.h == o->bar_shown.h;
        /* A bar that moved or appeared is repainted whole below. */
        if (same_place && bar_changed_area(&o->bar, &next, &m, (enum bar_side)o->bar_side,
                                           o->bar_rect, bar_measure, o->font, &area))
            comp_damage(area.x, area.y, area.w, area.h);
        struct deco shown = o->bar;
        o->bar = next;
        next = shown;
        if (o == to && tx >= 0) {
            tray_place(tx, ty, icon, m.pad,
                       o->bar_side == BAR_LEFT || o->bar_side == BAR_RIGHT);
            tray_placed = true;
        }
    }
    if (!tray_placed)
        tray_hide();
    /* The clock and the readings only change the bars (damaged above); a
     * bar that moved or changed size, or new fonts, need everything
     * redrawn. */
    bool moved = bars_stale;
    bars_stale = false;
    list_for_each(o, &wm.outputs, link) {
        struct rect r = o->bar.n ? o->bar_rect : (struct rect){ 0 };
        if (r.x != o->bar_shown.x || r.y != o->bar_shown.y || r.w != o->bar_shown.w ||
            r.h != o->bar_shown.h)
            moved = true;
        o->bar_shown = r;
    }
    if (moved)
        comp_schedule();
}

/* The clock wakes when what it shows changes: at the next second, or
 * with `bar seconds no` at the next minute. It runs on the wall clock, so
 * it stays on the boundary after suspend and fires at once when the time
 * is set. */
static void clock_arm(void)
{
    if (!wm.clock_timer)
        return;
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    int64_t step = wm.config && !wm.config->bar.seconds ? 60 : 1;
    loop_timer_arm_wall(wm.clock_timer, ((int64_t)now.tv_sec / step + 1) * step);
}

static void clock_tick(void *data)
{
    clock_arm();
    wm_bars_changed();
}

void wm_apply_theme(void)
{
    const char *name = wm.config ? wm.config->theme : "phosphor-green";
    struct theme *t = theme_load(name);
    if (!t) {
        log_warn("using the built-in phosphor-green theme");
        t = theme_fallback();
    }
    theme_free(wm.theme);
    wm.theme = t;
    wm_apply_theme_to_outputs();
    struct client *c;
    list_for_each(c, &wm.clients, link)
        wm_frame_damaged(c);
    /* Bar sizes follow the font. */
    if (wm.outputs.next && !list_empty(&wm.outputs))
        wm_update_struts();
}

struct output *wm_output_for(const struct client *c)
{
    if (c && c->node && c->node->output)
        return c->node->output;
    return wm.focus_out;
}

const struct deco_metrics *wm_deco_for(const struct client *c)
{
    struct output *o = wm_output_for(c);
    return o && o->deco.header ? &o->deco : &wm.deco;
}

static int tag_rec(const struct con *con, const struct client *want, int *n)
{
    if (con->type == CON_WINDOW) {
        if (con->client)
            ++*n;
        return con->client == want ? *n : 0;
    }
    const struct con *ch;
    list_for_each(ch, &con->children, link) {
        int r = tag_rec(ch, want, n);
        if (r)
            return r;
    }
    return 0;
}

int wm_client_tag(const struct client *c)
{
    if (!c->node)
        return 0;
    int n = 0, r = tag_rec(c->node->ws, c, &n);
    if (r)
        return r;
    const struct client *f;
    list_for_each(f, &c->node->floating, float_link) {
        n++;
        if (f == c)
            return n;
    }
    return 0;
}

struct client *wm_client_by_tag(int tag)
{
    struct client *c;
    list_for_each(c, &wm.clients, link)
        if (c->node == wm.cur && wm_client_tag(c) == tag)
            return c;
    return NULL;
}

/* The status parts something on screen shows: the bar's fields (if any
 * output has a bar), Wi-Fi while the boot panel or a laptop readout is
 * up. The sampler adds the battery. */
static unsigned wanted_status(void)
{
    unsigned parts = 0;
    bool bar = wm.config && wm.config->bar.side != BAR_NONE;
    for (size_t i = 0; wm.config && !bar && i < wm.config->noutputs; i++)
        bar = wm.config->outputs[i].bar_side >= 0 && wm.config->outputs[i].bar_side != BAR_NONE;
    if (bar) {
        struct bar_fields f = config_fields();
        parts |= bar_status_parts(&f);
    }
    if (boot_visible() || laptop_osd_visible())
        parts |= STATUS_WIFI;
    return parts;
}

/* Every 2 s: the battery and what is shown of backlight, CPU, memory,
 * disk, Wi-Fi, VPN and temperature. full reads all of them. */
static void update_status(bool full)
{
    status_sample_set_wanted(&wm.sampler, wanted_status());
    if (full)
        status_sample_all(&wm.sampler, &wm.status, loop_now_ms());
    else
        status_sample(&wm.sampler, &wm.status, loop_now_ms());
    struct wifi *wf = &wm.status.wifi;
    if (!full && !(wm.sampler.wanted & STATUS_WIFI)) {
        /* Not read this time: the SSID stays as it was. */
    } else if (wf->present && wf->connected) {
        char ssid[64];
        if (wifi_ssid(wf->iface, ssid, sizeof ssid))
            snprintf(wf->ssid, sizeof wf->ssid, "%s", ssid);
    } else {
        wf->ssid[0] = '\0';
    }
    comp_battery_changed(&wm.status.bat);
    /* Readings often round to what's already shown: then the bar has
     * nothing new to build. */
    static char shown[2048];
    char text[sizeof shown];
    bar_status_text(&wm.status, text, sizeof text);
    if (!strcmp(text, shown))
        return;
    snprintf(shown, sizeof shown, "%s", text);
    wm_bars_changed();
}

static void sample_status(void *data)
{
    update_status(false);
}

void wm_status_refresh(void)
{
    update_status(true);
}

static void volume_changed(void *data, const struct volume_state *s)
{
    wm.status.volume_known = s->known;
    wm.status.volume_percent = s->percent;
    wm.status.muted = s->muted;
    wm.status.mic_muted = s->mic_known && s->mic_muted;
    laptop_volume_changed(s);
    wm_bars_changed();
}

/* The sampled readings (CPU, memory, I/O) a window's header and footer
 * show with the theme's fields, and the CPU and memory the console
 * lists, each as one string. */
struct readings {
    char header[256], footer[128], listed[96];
};

static void add_reading(char *out, size_t len, enum field f, const struct deco_input *in)
{
    char v[64];
    bool alert = deco_field_text(wm.theme, f, in, v, sizeof v);
    size_t at = strlen(out);
    if (at < len)
        snprintf(out + at, len - at, "%s\x1f%d\x1e", v, alert);
}

static void frame_readings(const struct client *c, struct readings *r)
{
    struct deco_input in = { .pid = c->pid, .stats = &c->stats };
    const struct field_list *lists[] = { &wm.theme->header_left, &wm.theme->header_right,
                                         &wm.theme->footer_right };
    r->header[0] = r->footer[0] = r->listed[0] = '\0';
    for (int l = 0; l < 3; l++) {
        for (int i = 0; i < lists[l]->n; i++) {
            enum field f = lists[l]->f[i];
            if (f != F_CPU && f != F_MEM && f != F_IO)
                continue;
            if (l < 2)
                add_reading(r->header, sizeof r->header, f, &in);
            else
                add_reading(r->footer, sizeof r->footer, f, &in);
        }
    }
    add_reading(r->listed, sizeof r->listed, F_CPU, &in);
    add_reading(r->listed, sizeof r->listed, F_MEM, &in);
}

/* Every 2 s, sample CPU, memory and disk for windows on screen. */
static void sample_stats(void *data)
{
    uint64_t now = loop_now_ms();
    bool any = false;
    struct client *c;
    if (!wm.theme)
        return;
    list_for_each(c, &wm.clients, link)
        any = any || (c->visible && c->pid > 0);
    if (!any)
        return;
    /* One pass over /proc, then each window adds up its process tree. */
    static struct proc_table table;
    if (!procstat_scan("/proc", &table))
        return;
    bool listed_changed = false;
    list_for_each(c, &wm.clients, link) {
        if (!c->visible || c->pid <= 0)
            continue;
        /* What the frame shows now is what it showed before this sample;
         * compare the text after it and repaint only strips that differ. */
        struct readings before, after;
        frame_readings(c, &before);
        c->stats.pid = c->pid;
        procstat_sample_tree(&table, &c->stats, now);
        frame_readings(c, &after);
        const struct deco_metrics *dm = wm_deco_for(c);
        struct rect f = c->frame_rect;
        if (strcmp(before.header, after.header))
            comp_damage(f.x, f.y, f.w, dm->header + dm->border);
        if (dm->footer && strcmp(before.footer, after.footer))
            comp_damage(f.x, f.y + f.h - dm->footer - dm->border, f.w, dm->footer + dm->border);
        listed_changed = listed_changed || strcmp(before.listed, after.listed);
    }
    /* The console lists CPU and memory too, and the map is refreshed
     * along with it. */
    if (listed_changed && (deck_is_open() || gridmap_is_open()))
        comp_schedule();
}

void wm_set_paused(bool paused)
{
    if (paused) {
        /* Nobody sees the bar or the window readings: stop sampling. */
        if (wm.stats_timer)
            loop_timer_arm(wm.stats_timer, 0, 0);
        if (wm.status_timer)
            loop_timer_arm(wm.status_timer, 0, 0);
        if (wm.clock_timer)
            loop_timer_arm(wm.clock_timer, 0, 0);
        comp_set_paused(true);
        return;
    }
    /* Back on screen: the same timers as at start, one fresh status
     * sample now, then everything drawn again. */
    comp_set_paused(false);
    if (wm.stats_timer)
        loop_timer_arm(wm.stats_timer, 500, 2000);
    if (wm.status_timer)
        loop_timer_arm(wm.status_timer, 2000, 2000);
    /* The clock is a wall-clock timer on the next second or minute. */
    clock_arm();
    sample_status(NULL);
    /* The clock text is from before the pause. */
    wm_bars_changed();
}

/* Floating windows keep their place relative to the output when a node
 * moves to a different one. */
static void move_floating_with(struct node *n, struct output *o)
{
    struct rect from = n->last_area;
    n->last_area = o->rect;
    if (!from.w || (from.x == o->rect.x && from.y == o->rect.y))
        return;
    struct client *c;
    list_for_each(c, &n->floating, float_link) {
        c->float_rect.x += o->rect.x - from.x;
        c->float_rect.y += o->rect.y - from.y;
        if (c->float_rect.x + c->float_rect.w > o->rect.x + o->rect.w)
            c->float_rect.x = o->rect.x + o->rect.w - c->float_rect.w;
        if (c->float_rect.y + c->float_rect.h > o->rect.y + o->rect.h)
            c->float_rect.y = o->rect.y + o->rect.h - c->float_rect.h;
        if (c->float_rect.x < o->rect.x) c->float_rect.x = o->rect.x;
        if (c->float_rect.y < o->rect.y) c->float_rect.y = o->rect.y;
    }
}

void wm_show_node(struct node *n)
{
    if (!n || n == wm.cur || !wm.focus_out)
        return;
    char tmp[16];
    if (n->output) {
        /* Already on another output: go there. */
        log_debug("jack in to node %s on output %s", grid_coords(n, tmp, sizeof tmp),
                  n->output->name);
        wm_set_focus_output(n->output);
        wm_arrange();
        wm_focus(wm_node_focus_candidate(n));
        return;
    }
    struct output *o = wm.focus_out;
    struct node *old = o->node;
    /* The old picture slides away in the direction of travel. */
    if (old)
        comp_node_transition(o, n->gx - old->gx, n->gy - old->gy);
    if (old)
        old->output = NULL;
    n->output = o;
    o->node = n;
    move_floating_with(n, o);
    wm.cur = n;
    wm.focus_con = NULL;
    log_debug("jack in to node %s", grid_coords(n, tmp, sizeof tmp));
    wm_refresh_node(n);
    if (old)
        wm_refresh_node(old);   /* may free it */
    wm_arrange();
    /* An open, focused ICE panel travels with you and keeps focus. */
    if (wm.focus && wm.focus->ice && wm.focus->visible)
        wm_focus(wm.focus);
    else
        wm_focus(wm_next_focus_candidate());
}

struct client *wm_node_focus_candidate(struct node *n)
{
    if (!n)
        return NULL;
    /* Go back to whichever layer had focus here last. */
    struct con *leaf = con_focused_leaf(n->ws);
    struct client *top = list_empty(&n->floating) ? NULL
        : container_of(n->floating.prev, struct client, float_link);
    if (top && (n->focus_floating || !leaf || !leaf->client))
        return top;
    return leaf ? leaf->client : top;
}

struct client *wm_next_focus_candidate(void)
{
    return wm_node_focus_candidate(wm.cur);
}

void wm_client_forget(struct client *c)
{
    if (wm.focus == c)
        wm.focus = NULL;
}

bool wm_is_own_window(xcb_window_t win)
{
    return win == wm.check_win || win == wm.root || comp_is_own_window(win) ||
           notifyd_owns(win) ||
           tray_owns(win) || tray_is_wrapper(win, NULL);
}

/* ---------- EWMH root properties ---------- */

void wm_client_list_changed(void)
{
    size_t n = list_length(&wm.clients), i = 0;
    xcb_window_t *wins = calloc(n ? n : 1, sizeof *wins);
    if (!wins)
        return;
    struct client *c;
    list_for_each(c, &wm.clients, link)
        wins[i++] = c->win;
    xcb_change_property(wm.conn, XCB_PROP_MODE_REPLACE, wm.root,
                        atoms._NET_CLIENT_LIST, XCB_ATOM_WINDOW, 32, (uint32_t)n, wins);
    free(wins);
}

/* Read a dock's struts as 12 values (left, right, top, bottom, then the
 * start/end ranges). Plain _NET_WM_STRUT covers the whole edge. */
static bool read_strut(xcb_window_t win, uint32_t s[12])
{
    xcb_get_property_reply_t *r = xcb_get_property_reply(wm.conn,
        xcb_get_property(wm.conn, 0, win, atoms._NET_WM_STRUT_PARTIAL,
                         XCB_ATOM_CARDINAL, 0, 12), NULL);
    if (r && xcb_get_property_value_length(r) >= 48) {
        memcpy(s, xcb_get_property_value(r), 48);
        free(r);
        return true;
    }
    free(r);
    r = xcb_get_property_reply(wm.conn,
        xcb_get_property(wm.conn, 0, win, atoms._NET_WM_STRUT, XCB_ATOM_CARDINAL, 0, 4), NULL);
    bool ok = r && xcb_get_property_value_length(r) >= 16;
    if (ok) {
        uint32_t *v = xcb_get_property_value(r);
        uint32_t W = wm.screen->width_in_pixels, H = wm.screen->height_in_pixels;
        uint32_t full[12] = { v[0], v[1], v[2], v[3], 0, H - 1, 0, H - 1, 0, W - 1, 0, W - 1 };
        memcpy(s, full, sizeof full);
    }
    free(r);
    return ok;
}

static bool ranges_overlap(int a0, int a1, int b0, int b1)
{
    return a0 <= b1 && b0 <= a1;
}

/* Struts are measured from the root window's edges (EWMH). Each output
 * loses the part of a strut that reaches into it, limited to outputs the
 * strut's start/end range touches. */
void wm_update_struts(void)
{
    int W = wm.screen->width_in_pixels, H = wm.screen->height_in_pixels;
    layout_bars();
    struct output *o;
    list_for_each(o, &wm.outputs, link) {
        struct rect r = o->rect;
        int left = 0, right = 0, top = 0, bottom = 0;
        struct client *c;
        list_for_each(c, &wm.clients, link) {
            uint32_t s[12];
            if (c->type != WTYPE_DOCK || !c->visible || !read_strut(c->win, s))
                continue;
            int v;
            if (s[0] && ranges_overlap((int)s[4], (int)s[5], r.y, r.y + r.h - 1) &&
                (v = (int)s[0] - r.x) > left)
                left = v;
            if (s[1] && ranges_overlap((int)s[6], (int)s[7], r.y, r.y + r.h - 1) &&
                (v = (int)s[1] - (W - (r.x + r.w))) > right)
                right = v;
            if (s[2] && ranges_overlap((int)s[8], (int)s[9], r.x, r.x + r.w - 1) &&
                (v = (int)s[2] - r.y) > top)
                top = v;
            if (s[3] && ranges_overlap((int)s[10], (int)s[11], r.x, r.x + r.w - 1) &&
                (v = (int)s[3] - (H - (r.y + r.h))) > bottom)
                bottom = v;
        }
        /* deckwm's own bar sits just inside any dock on the same edge (so
         * an external panel and the bar never overlap) and reserves its
         * own strip. */
        if (o->bar_rect.w && o->bar_rect.h) {
            switch (o->bar_side) {
            case BAR_TOP:
                o->bar_rect.y = r.y + top;
                top += o->bar_rect.h;
                break;
            case BAR_BOTTOM:
                o->bar_rect.y = r.y + r.h - bottom - o->bar_rect.h;
                bottom += o->bar_rect.h;
                break;
            case BAR_LEFT:
                o->bar_rect.x = r.x + left;
                left += o->bar_rect.w;
                break;
            case BAR_RIGHT:
                o->bar_rect.x = r.x + r.w - right - o->bar_rect.w;
                right += o->bar_rect.w;
                break;
            default:
                break;
            }
            /* A side bar runs between the docks above and below it. */
            if (o->bar_side == BAR_LEFT || o->bar_side == BAR_RIGHT) {
                o->bar_rect.y = r.y + top;
                o->bar_rect.h = r.h - top - bottom;
            } else {
                o->bar_rect.x = r.x + left;
                o->bar_rect.w = r.w - left - right;
            }
        }
        o->workarea = (struct rect){ r.x + left, r.y + top, r.w - left - right,
                                     r.h - top - bottom };
        if (o->workarea.w < 100 || o->workarea.h < 100)
            o->workarea = r; /* ignore absurd docks */
    }
    if (wm.focus_out)
        wm.workarea = wm.focus_out->workarea;
    uint32_t wa[4] = { (uint32_t)wm.workarea.x, (uint32_t)wm.workarea.y,
                       (uint32_t)wm.workarea.w, (uint32_t)wm.workarea.h };
    xcb_change_property(wm.conn, XCB_PROP_MODE_REPLACE, wm.root, atoms._NET_WORKAREA,
                        XCB_ATOM_CARDINAL, 32, 4, wa);
    wm_arrange();
    wm_bars_changed();
}

/* ---------- event handlers ---------- */

static void on_map_request(const xcb_map_request_event_t *ev)
{
    struct client *c = client_find(ev->window);
    if (c) {
        /* A known window asked to be mapped again (e.g. un-minimize). */
        if (c->node && c->node != wm.cur)
            client_set_urgent(c, true);
        return;
    }
    client_manage(ev->window, false);
}

static void configure_unmanaged(const xcb_configure_request_event_t *ev)
{
    uint32_t v[7];
    uint16_t mask = 0;
    int i = 0;
#define TAKE(flag, field)                       \
    if (ev->value_mask & (flag)) {              \
        mask |= (flag);                         \
        v[i++] = (uint32_t)(int32_t)ev->field;  \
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

static void on_configure_request(const xcb_configure_request_event_t *ev)
{
    struct client *c = client_find(ev->window);
    if (!c) {
        configure_unmanaged(ev);
        return;
    }
    if (c->type == WTYPE_DOCK || c->type == WTYPE_DESKTOP) {
        configure_unmanaged(ev);
        c->frame_rect = (struct rect){ ev->x, ev->y, ev->width, ev->height };
        wm_update_struts();
        return;
    }
    if (c->floating && !c->fullscreen) {
        /* Floating windows may move and resize themselves. */
        int x = c->x, y = c->y, w = c->w, h = c->h;
        if (ev->value_mask & XCB_CONFIG_WINDOW_X) x = ev->x;
        if (ev->value_mask & XCB_CONFIG_WINDOW_Y) y = ev->y;
        if (ev->value_mask & XCB_CONFIG_WINDOW_WIDTH) w = ev->width;
        if (ev->value_mask & XCB_CONFIG_WINDOW_HEIGHT) h = ev->height;
        client_apply_size_hints(c, &w, &h);
        c->float_rect = client_outer_rect(c, x, y, w, h);
        if (c->node == wm.cur)
            client_place(c, c->float_rect);
        else
            wm_send_configure_notify(c);
        return;
    }
    /* Tiled: the layout decides. Tell the client where it really is, as
     * ICCCM 4.1.5 requires. */
    wm_send_configure_notify(c);
}

static void on_unmap_notify(const xcb_unmap_notify_event_t *ev)
{
    struct client *c = client_find(ev->window);
    if (!c)
        return;
    /* Count the event from the window's parent (its frame, or the root
     * for unframed docks), plus the synthetic one a client sends to the
     * root when it withdraws itself (ICCCM 4.1.4). Unmaps caused by
     * reparenting arrive from the root and are skipped. */
    bool synthetic = ev->response_type & 0x80;
    xcb_window_t parent = c->frame ? c->frame : wm.root;
    if (ev->event != parent && !(synthetic && ev->event == wm.root))
        return;
    client_unmanage(c, false);
}

static void on_destroy_notify(const xcb_destroy_notify_event_t *ev)
{
    struct client *c = client_find(ev->window);
    if (c)
        client_unmanage(c, true);
}

static void on_property_notify(const xcb_property_notify_event_t *ev)
{
    wm.last_time = ev->time;
    struct client *c = client_find(ev->window);
    if (c)
        client_property_changed(c, ev->atom);
}

static void handle_net_wm_state(struct client *c, uint32_t action, xcb_atom_t prop)
{
    if (prop == atoms._NET_WM_STATE_FULLSCREEN) {
        bool on = action == NET_WM_STATE_ADD ||
                  (action == NET_WM_STATE_TOGGLE && !c->fullscreen);
        client_set_fullscreen(c, on);
    } else if (prop == atoms._NET_WM_STATE_DEMANDS_ATTENTION) {
        bool on = action == NET_WM_STATE_ADD ||
                  (action == NET_WM_STATE_TOGGLE && !c->urgent);
        if (c != wm.focus || !on)
            client_set_urgent(c, on);
    } else if (prop == atoms._NET_WM_STATE_STICKY) {
        c->sticky = action == NET_WM_STATE_ADD ||
                    (action == NET_WM_STATE_TOGGLE && !c->sticky);
        client_update_net_wm_state(c);
    }
}

static void on_client_message(const xcb_client_message_event_t *ev)
{
    log_debug("client message type %u for 0x%08x", ev->type, ev->window);
    if (ev->type == atoms._NET_REQUEST_FRAME_EXTENTS) {
        wm_set_frame_extents_for(ev->window);
        return;
    }
    if (ev->type == atoms._NET_CURRENT_DESKTOP) {
        /* A pager switching desktops: jack in to that node. */
        wm_show_node(desktop_node(ev->data.data32[0]));
        return;
    }
    struct client *c = client_find(ev->window);
    if (!c)
        return;
    const uint32_t *d = ev->data.data32;
    if (ev->type == atoms._NET_WM_STATE) {
        handle_net_wm_state(c, d[0], d[1]);
        if (d[2])
            handle_net_wm_state(c, d[0], d[2]);
    } else if (ev->type == atoms._NET_ACTIVE_WINDOW) {
        /* Pagers (source 2) always get their way. Apps get focus only if
         * the window is already on screen; otherwise it turns urgent so
         * the grid map and bar can point to it. */
        if (d[0] == 2 || (c->node == wm.cur && c->visible)) {
            if (d[0] == 2 && c->node && c->node != wm.cur)
                wm_show_node(c->node);
            wm_focus(c);
        } else if (c != wm.focus) {
            client_set_urgent(c, true);
        }
    } else if (ev->type == atoms._NET_CLOSE_WINDOW) {
        client_close(c, false);
    } else if (ev->type == atoms._NET_WM_MOVERESIZE) {
        floating_moveresize_request(c, d);
    } else if (ev->type == atoms._NET_WM_DESKTOP) {
        struct node *dst = desktop_node(d[0]);
        if (dst && c->node) {
            bool was_focus = c == wm.focus;
            wm_move_client_to_node(c, dst);
            wm_arrange();
            if (was_focus)
                wm_focus(wm_next_focus_candidate());
        }
    }
}

/* The pointer is over the desktop at x,y (no window under it): its
 * output becomes the focused one, so the console, map and new windows
 * open where the user is looking. Not while the deck, map or boot panel
 * has the input, or during a floating drag. */
static void pointer_on_desktop(int x, int y)
{
    if (deck_is_open() || gridmap_is_open() || boot_has_input() || floating_dragging())
        return;
    struct output *o = output_at(x, y);
    if (o && o != wm.focus_out)
        wm_focus_output(o);
}

static void on_root_motion(const xcb_motion_notify_event_t *ev)
{
    wm.last_time = ev->time;
    wm.pointer_x = ev->root_x;
    wm.pointer_y = ev->root_y;
    if (wm.focus_follows_mouse && ev->child == XCB_NONE)
        pointer_on_desktop(ev->root_x, ev->root_y);
}

static void on_enter_notify(const xcb_enter_notify_event_t *ev)
{
    wm.last_time = ev->time;
    if (!wm.focus_follows_mouse || ev->mode != XCB_NOTIFY_MODE_NORMAL)
        return;
    /* Leaving a window for the bare desktop: the root sees an inferior
     * crossing. Windows get no event for that. */
    if (ev->event == wm.root) {
        if (ev->detail == XCB_NOTIFY_DETAIL_INFERIOR && ev->child == XCB_NONE) {
            wm.pointer_x = ev->root_x;
            wm.pointer_y = ev->root_y;
            pointer_on_desktop(ev->root_x, ev->root_y);
        }
        return;
    }
    if (ev->detail == XCB_NOTIFY_DETAIL_INFERIOR)
        return;
    /* Events carry the low 16 bits of the last request the server had
     * processed. Anything before the end of our last layout pass comes
     * from windows moving under a still pointer. */
    if ((int16_t)(ev->sequence - (uint16_t)wm.enter_ignore_seq) < 0)
        return;
    /* Windows appearing, restacking or being redirected under a pointer
     * that hasn't moved also produce crossings; only a real move counts. */
    bool moved = ev->root_x != wm.pointer_x || ev->root_y != wm.pointer_y;
    wm.pointer_x = ev->root_x;
    wm.pointer_y = ev->root_y;
    if (!moved)
        return;
    struct client *c = client_find(ev->event);
    if (!c)
        c = client_find_frame(ev->event);
    /* A window on another output's node counts too: focusing it moves
     * the focused output there. */
    if (c && c != wm.focus && c->visible &&
        (c->node == wm.cur || c->ice || (c->node && c->node->output)))
        wm_focus(c);
}

static void on_button_press(const xcb_button_press_event_t *ev)
{
    wm.last_time = ev->time;
    if (notifyd_button(ev))
        return;
    if (deck_is_open() || gridmap_is_open() || boot_has_input()) {
        if (!deck_button(ev) && !gridmap_button(ev))
            boot_button(ev);
        xcb_allow_events(wm.conn, XCB_ALLOW_ASYNC_POINTER, ev->time);
        return;
    }
    /* A click on the bare desktop focuses its output. */
    if (ev->event == wm.root) {
        if (ev->child == XCB_NONE)
            pointer_on_desktop(ev->root_x, ev->root_y);
        return;
    }
    struct client *c = client_find(ev->event);
    if (!c)
        c = client_find_frame(ev->event);
    if (c && c != wm.focus)
        wm_focus(c);
    /* A click inside the map window jacks in to that node. */
    if (c && ev->event == c->win && gridmap_is_window(c->win) &&
        !(ev->state & wm.config->floating_modifier)) {
        gridmap_window_click(c->win, ev->root_x, ev->root_y, ev->detail);
        xcb_allow_events(wm.conn, XCB_ALLOW_ASYNC_POINTER, ev->time);
        return;
    }
    if (floating_button_press(ev, c)) {
        /* Our drag owns the pointer now; the click isn't the app's. */
        xcb_allow_events(wm.conn, XCB_ALLOW_ASYNC_POINTER, ev->time);
        return;
    }
    /* Hand the click on to the application. */
    xcb_allow_events(wm.conn, XCB_ALLOW_REPLAY_POINTER, ev->time);
}

/* XF86 keys (volume, brightness, Wi-Fi, display, ...). */
static bool is_xf86_key(const xcb_key_press_event_t *ev)
{
    uint32_t sym = keys_keysym(ev->detail, ev->state);
    return (sym >= 0x1008FF00 && sym <= 0x1008FFFF) || (sym >= 0x10081000 && sym <= 0x10081FFF);
}

static void on_key(const xcb_key_press_event_t *ev, bool release)
{
    wm.last_time = ev->time;
    /* An open console, map or panel has the keyboard to itself, except for
     * the laptop's XF86 keys, which run their bindings as usual. */
    if ((deck_is_open() || gridmap_is_open() || boot_has_input()) && !is_xf86_key(ev)) {
        if (!release && !deck_key(ev) && !gridmap_key(ev))
            boot_key(ev);
        return;
    }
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
    comp_handle_event(ev);
    if (outputs_handle_event(ev) || tray_handle_event(ev))
        return;
    switch (type) {
    case 0: log_x_error((xcb_generic_error_t *)ev); break;
    case XCB_CONFIGURE_NOTIFY:
        /* The root changed size (e.g. xrandr --fb): outputs moved. */
        if (((xcb_configure_notify_event_t *)ev)->window == wm.root) {
            outputs_update();
            wm_arrange();
        }
        break;
    case XCB_KEY_PRESS: on_key((void *)ev, false); break;
    case XCB_KEY_RELEASE: on_key((void *)ev, true); break;
    case XCB_BUTTON_PRESS: on_button_press((void *)ev); break;
    case XCB_BUTTON_RELEASE: floating_button_release((void *)ev); break;
    case XCB_MOTION_NOTIFY:
        if (notifyd_motion((void *)ev))
            break;
        if (floating_dragging())
            floating_motion((void *)ev);
        else if (((xcb_motion_notify_event_t *)ev)->event == wm.root)
            on_root_motion((void *)ev);
        break;
    case XCB_LEAVE_NOTIFY: notifyd_leave((void *)ev); break;
    case XCB_ENTER_NOTIFY: on_enter_notify((void *)ev); break;
    case XCB_MAP_REQUEST: on_map_request((void *)ev); break;
    case XCB_CONFIGURE_REQUEST: on_configure_request((void *)ev); break;
    case XCB_UNMAP_NOTIFY: on_unmap_notify((void *)ev); break;
    case XCB_DESTROY_NOTIFY: on_destroy_notify((void *)ev); break;
    case XCB_PROPERTY_NOTIFY: on_property_notify((void *)ev); break;
    case XCB_CLIENT_MESSAGE: on_client_message((void *)ev); break;
    case XCB_SELECTION_NOTIFY: deck_selection_notify((void *)ev); break;
    default: break;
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
    /* The startup profile written by :snapshot, if there is one. */
    char *profile = config_profile_path();
    if (profile && access(profile, R_OK) == 0) {
        log_info("loading profile %s", profile);
        config_load_profile(cfg, profile);
    }
    free(profile);
    for (size_t i = 0; i < cfg->nerrors; i++)
        log_warn("%s:%d: %s", cfg->errors[i].file, cfg->errors[i].line,
                 cfg->errors[i].msg);
    return cfg;
}

static void apply_config(void)
{
    wm.focus_follows_mouse = wm.config->focus_follows_mouse;
    /* `bar seconds` may have changed. */
    clock_arm();
}

static void run_execs(char **cmds, size_t n)
{
    for (size_t i = 0; i < n; i++)
        spawn_shell(cmds[i]);
}

void wm_reload(void)
{
    wm_reload_from(wm.config_path, true);
}

void wm_reload_from(const char *path, bool run_exec)
{
    struct config *cfg = wm_load_config(path);
    if (!cfg) {
        log_error("reload: out of memory, keeping the old config");
        return;
    }
    keys_grab(cfg);
    config_free(wm.config);
    wm.config = cfg;
    apply_config();
    ice_sync_config(cfg);
    wm_apply_theme();
    comp_config_changed();
    wm_arrange();
    /* The bar's fields may have changed: read what they show now rather
     * than leaving them empty or stale until the next sample. */
    sample_status(NULL);
    if (run_exec)
        run_execs(cfg->exec_always, cfg->nexec_always);
    log_info("config %s (%zu bindings, %zu errors)", run_exec ? "reloaded" : "previewed",
             cfg->nbindings, cfg->nerrors);
}

/* "'text'" for sh, with single quotes inside escaped. */
static void sh_quote(struct buf *b, const char *s)
{
    buf_putc(b, '\'');
    for (; *s; s++) {
        if (*s == '\'')
            buf_puts(b, "'\\''");
        else
            buf_putc(b, *s);
    }
    buf_putc(b, '\'');
}

/* The first login without a config of your own goes into deckwm-setup,
 * in a terminal. */
static void first_run_setup(void)
{
    if (wm.config_path || getenv("DECKWM_NO_SETUP"))
        return;
    char *user = config_user_path();
    bool have = !user || access(user, F_OK) == 0;
    free(user);
    if (have)
        return;
    /* The build tree's copy next to this binary, else the installed one. */
    char setup[4096] = "deckwm-setup";
    char self[4096];
    ssize_t n = readlink("/proc/self/exe", self, sizeof self - 1);
    if (n > 0) {
        self[n] = '\0';
        char *slash = strrchr(self, '/');
        if (slash) {
            snprintf(slash + 1, sizeof self - (size_t)(slash + 1 - self), "deckwm-setup");
            if (access(self, X_OK) == 0)
                snprintf(setup, sizeof setup, "%s", self);
        }
    }
    if (!strchr(setup, '/') && !desktop_in_path(setup)) {
        log_warn("no config, and deckwm-setup is not installed; using the built-in default");
        return;
    }
    struct buf cmd = BUF_INIT;
    if (desktop_in_path("deckwm-terminal")) {
        buf_puts(&cmd, "deckwm-terminal");
    } else {
        buf_puts(&cmd, "sh ");
        sh_quote(&cmd, DECKWM_SOURCE_DATA_DIR "/deckwm-terminal");
    }
    buf_puts(&cmd, " -e ");
    sh_quote(&cmd, setup);
    buf_puts(&cmd, " --first-run");
    log_info("no config of your own: starting deckwm-setup");
    if (cmd.data)
        spawn_shell(cmd.data);
    buf_free(&cmd);
}

void wm_run_autostart(bool restarted)
{
    if (!restarted) {
        run_execs(wm.config->exec, wm.config->nexec);
        startup_apply();
        first_run_setup();
    }
    run_execs(wm.config->exec_always, wm.config->nexec_always);
    boot_start(restarted);
}

/* ---------- setup ---------- */

static int become_wm(void)
{
    uint32_t mask = XCB_EVENT_MASK_SUBSTRUCTURE_REDIRECT |
                    XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY |
                    XCB_EVENT_MASK_STRUCTURE_NOTIFY |
                    XCB_EVENT_MASK_PROPERTY_CHANGE |
                    /* Which output the pointer is on, over the bare desktop. */
                    XCB_EVENT_MASK_ENTER_WINDOW |
                    XCB_EVENT_MASK_POINTER_MOTION;
    xcb_generic_error_t *err = xcb_request_check(wm.conn,
        xcb_change_window_attributes_checked(wm.conn, wm.root,
                                             XCB_CW_EVENT_MASK, &mask));
    if (err) {
        free(err);
        log_error("another window manager is already running on this display");
        return -1;
    }
    /* Clicks on the desktop focus its output. Only one client may take a
     * window's button presses, so this is asked for separately: if a
     * desktop program has them, deckwm does without. */
    mask |= XCB_EVENT_MASK_BUTTON_PRESS;
    err = xcb_request_check(wm.conn,
        xcb_change_window_attributes_checked(wm.conn, wm.root, XCB_CW_EVENT_MASK, &mask));
    if (err) {
        free(err);
        log_info("another program takes clicks on the desktop");
    }
    return 0;
}

static void setup_ewmh(void)
{
    static const char name[] = "deckwm";
    wm.check_win = xcb_generate_id(wm.conn);
    uint32_t one = 1;
    xcb_create_window(wm.conn, XCB_COPY_FROM_PARENT, wm.check_win, wm.root,
                      -1, -1, 1, 1, 0, XCB_WINDOW_CLASS_INPUT_ONLY,
                      XCB_COPY_FROM_PARENT, XCB_CW_OVERRIDE_REDIRECT, &one);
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
        atoms._NET_SUPPORTED, atoms._NET_SUPPORTING_WM_CHECK, atoms._NET_WM_NAME,
        atoms._NET_CLIENT_LIST, atoms._NET_CLIENT_LIST_STACKING,
        atoms._NET_ACTIVE_WINDOW, atoms._NET_CLOSE_WINDOW, atoms._NET_WORKAREA,
        atoms._NET_FRAME_EXTENTS, atoms._NET_REQUEST_FRAME_EXTENTS,
        atoms._NET_WM_STATE, atoms._NET_WM_STATE_FULLSCREEN,
        atoms._NET_WM_STATE_DEMANDS_ATTENTION, atoms._NET_WM_STATE_FOCUSED,
        atoms._NET_WM_STATE_HIDDEN, atoms._NET_WM_STATE_STICKY,
        atoms._NET_WM_WINDOW_TYPE, atoms._NET_WM_WINDOW_TYPE_NORMAL,
        atoms._NET_WM_WINDOW_TYPE_DIALOG, atoms._NET_WM_WINDOW_TYPE_UTILITY,
        atoms._NET_WM_WINDOW_TYPE_TOOLBAR, atoms._NET_WM_WINDOW_TYPE_SPLASH,
        atoms._NET_WM_WINDOW_TYPE_MENU, atoms._NET_WM_WINDOW_TYPE_NOTIFICATION,
        atoms._NET_WM_WINDOW_TYPE_DOCK, atoms._NET_WM_WINDOW_TYPE_DESKTOP,
        atoms._NET_WM_STRUT, atoms._NET_WM_STRUT_PARTIAL, atoms._NET_WM_PID,
    };
    xcb_change_property(wm.conn, XCB_PROP_MODE_REPLACE, wm.root,
                        atoms._NET_SUPPORTED, XCB_ATOM_ATOM, 32,
                        sizeof supported / sizeof *supported, supported);
}

/* Adopt windows that were mapped (or left Iconic) before we started. */
static void adopt_existing(void)
{
    xcb_query_tree_reply_t *tree = xcb_query_tree_reply(
        wm.conn, xcb_query_tree(wm.conn, wm.root), NULL);
    if (!tree)
        return;
    xcb_window_t *kids = xcb_query_tree_children(tree);
    int n = xcb_query_tree_children_length(tree);
    for (int i = 0; i < n; i++) {
        if (wm_is_own_window(kids[i]))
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
            client_manage(kids[i], true);
    }
    free(tree);
}

int wm_init(const char *display, const char *config_path, int restore_fd)
{
    list_init(&wm.clients);
    list_init(&wm.scratchpad);
    list_init(&wm.outputs);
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
    wm.screen_rect = (struct rect){ 0, 0, wm.screen->width_in_pixels,
                                    wm.screen->height_in_pixels };
    wm.workarea = wm.screen_rect;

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
    /* Placeholders until themes supply these (phosphor-green). */
    /* Until the theme is applied to an output. */
    wm.lp = (struct layout_params){ .gap = 8, .tab_height = 22 };
    wm.deco = (struct deco_metrics){ .border = 1, .header = 22, .footer = 0 };

    wm.config = wm_load_config(config_path);
    if (!wm.config)
        return -1;
    /* Bundled fonts (VT323, Share Tech Mono): the installed copy, or the
     * source tree when running from a build directory. */
    const char *fontdir = access(DECKWM_FONT_DIR, R_OK) == 0 ? DECKWM_FONT_DIR
                                                              : DECKWM_SOURCE_FONT_DIR;
    text_add_font_dir(fontdir);
    wm_apply_theme();
    wm.stats_timer = loop_timer_create(wm.loop, sample_stats, NULL);
    if (wm.stats_timer)
        loop_timer_arm(wm.stats_timer, 500, 2000);
    /* DECKWM_SYSROOT points the providers at a fake /sys and /proc (tests). */
    status_sampler_init(&wm.sampler, getenv("DECKWM_SYSROOT"), "/");
    sample_status(NULL);
    wm.status_timer = loop_timer_create(wm.loop, sample_status, NULL);
    if (wm.status_timer)
        loop_timer_arm(wm.status_timer, 2000, 2000);
    if (!volume_init(wm.loop, getenv("DECKWM_PULSE_SERVER"), volume_changed, NULL))
        log_warn("volume: cannot start the sound server connection");
    /* Armed by apply_config(), which knows whether seconds are shown. */
    wm.clock_timer = loop_timer_create_wall(wm.loop, clock_tick, NULL);
    /* The first output starts in the middle of the grid so every
     * direction is open; others get the nearest free nodes. */
    grid_init(&wm.grid, wm.config->grid_cols, wm.config->grid_rows);
    outputs_init();
    apply_config();
    ice_sync_config(wm.config);

    bool restored = restore_fd >= 0 && restart_load(restore_fd);
    xcb_grab_server(wm.conn);
    setup_ewmh();
    adopt_existing();
    if (restored)
        restart_finish();
    xcb_ungrab_server(wm.conn);
    wm_refresh_node(wm.cur);
    wm_update_struts();
    keys_grab(wm.config);
    /* Without a compositor deckwm still works, just without effects. */
    comp_init();
    struct client *fc;
    list_for_each(fc, &wm.clients, link)
        wm_frame_damaged(fc);
    tray_init();
    laptop_init();
    notifyd_init();
    lock_init();
    wm_bars_changed();
    xcb_query_pointer_reply_t *qp = xcb_query_pointer_reply(wm.conn,
        xcb_query_pointer(wm.conn, wm.root), NULL);
    if (qp) {
        wm.pointer_x = qp->root_x;
        wm.pointer_y = qp->root_y;
        free(qp);
    }
    xcb_flush(wm.conn);

    if (loop_add_fd(wm.loop, xcb_get_file_descriptor(wm.conn), POLLIN,
                    x_readable, NULL) < 0 ||
        loop_add_prepare(wm.loop, x_prepare, NULL) < 0) {
        log_error("failed to set up event loop");
        return -1;
    }
    return 0;
}

void wm_fini(void)
{
    boot_fini();
    startup_fini();
    lock_fini();
    notifyd_fini();
    laptop_fini();
    gridmap_fini();
    deck_fini();
    comp_fini();
    if (wm.conn && !xcb_connection_has_error(wm.conn)) {
        /* Give every window back to the root, mapped, at its position. */
        struct client *c, *tmp;
        list_for_each_safe(c, tmp, &wm.clients, link) {
            if (c->frame) {
                xcb_reparent_window(wm.conn, c->win, wm.root, (int16_t)c->x, (int16_t)c->y);
                xcb_destroy_window(wm.conn, c->frame);
            }
            xcb_map_window(wm.conn, c->win);
            xcb_change_save_set(wm.conn, XCB_SET_MODE_DELETE, c->win);
            list_remove(&c->link);
            if (c->con)
                tree_remove_window(c->con);
            free(c->con);
            free(c->instance);
            free(c->class);
            free(c->title);
            free(c->role);
            free(c);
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
    ice_fini();
    outputs_fini();
    loop_timer_destroy(wm.stats_timer);
    loop_timer_destroy(wm.status_timer);
    status_sampler_free(&wm.sampler);
    loop_timer_destroy(wm.clock_timer);
    tray_fini();
    volume_fini();
    wifi_fini();
    theme_free(wm.theme);
    if (wm.grid.nodes.next)
        grid_fini(&wm.grid);
    config_free(wm.config);
    if (wm.conn)
        xcb_disconnect(wm.conn);
    loop_destroy(wm.loop);
    memset(&wm, 0, sizeof wm);
}
