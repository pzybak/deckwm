#include "output.h"
#include "config.h"
#include "grid.h"
#include "log.h"
#include "text.h"
#include "wm.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xcb/randr.h>

static bool have_randr;
static uint8_t randr_base;

static void assign_node(struct output *o);

double output_scale_for(int px_w, int mm_w)
{
    if (px_w <= 0 || mm_w <= 0)
        return 1.0;
    double dpi = px_w / (mm_w / 25.4);
    /* Bogus EDIDs report sizes like 16x9 mm or 1600 mm; ignore those. */
    if (dpi < 60 || dpi > 400)
        return 1.0;
    double s = round(dpi / 96.0 * 4.0) / 4.0;
    return s < 1.0 ? 1.0 : s;
}

struct output *output_find(const char *name)
{
    struct output *o;
    list_for_each(o, &wm.outputs, link)
        if (!strcmp(o->name, name))
            return o;
    return NULL;
}

struct output *output_at(int x, int y)
{
    struct output *o;
    list_for_each(o, &wm.outputs, link)
        if (x >= o->rect.x && y >= o->rect.y &&
            x < o->rect.x + o->rect.w && y < o->rect.y + o->rect.h)
            return o;
    return NULL;
}

struct output *output_next(const struct output *o)
{
    if (!o || list_length(&wm.outputs) < 2)
        return NULL;
    struct list *n = o->link.next;
    if (n == &wm.outputs)
        n = n->next;
    return container_of(n, struct output, link);
}

struct output *output_neighbor(const struct output *o, enum direction dir)
{
    /* The closest output whose center lies in that direction and that
     * overlaps o on the other axis (or the closest one at all). */
    struct output *best = NULL, *c;
    long best_d = 0;
    int cx = o->rect.x + o->rect.w / 2, cy = o->rect.y + o->rect.h / 2;
    list_for_each(c, &wm.outputs, link) {
        if (c == o)
            continue;
        int ox = c->rect.x + c->rect.w / 2, oy = c->rect.y + c->rect.h / 2;
        bool ok = (dir == DIR_LEFT && ox < cx) || (dir == DIR_RIGHT && ox > cx) ||
                  (dir == DIR_UP && oy < cy) || (dir == DIR_DOWN && oy > cy);
        if (!ok)
            continue;
        long d = labs((long)ox - cx) + labs((long)oy - cy);
        bool overlap = (dir == DIR_LEFT || dir == DIR_RIGHT)
            ? c->rect.y < o->rect.y + o->rect.h && o->rect.y < c->rect.y + c->rect.h
            : c->rect.x < o->rect.x + o->rect.w && o->rect.x < c->rect.x + c->rect.w;
        if (!overlap)
            d += 1000000; /* diagonal neighbors only as a last resort */
        if (!best || d < best_d) {
            best = c;
            best_d = d;
        }
    }
    return best;
}

static bool node_is_free(const struct node *n)
{
    return !n || (!n->output && con_window_count(n->ws) == 0 && list_empty(&n->floating));
}

/* Give an output the nearest free node to where the user is. */
void output_assign_free_node(struct output *o)
{
    if (!o->node)
        assign_node(o);
}

static void assign_node(struct output *o)
{
    const struct node *from = wm.focus_out && wm.focus_out->node ? wm.focus_out->node : NULL;
    int gx = from ? from->gx : (wm.grid.cols - 1) / 2;
    int gy = from ? from->gy : (wm.grid.rows - 1) / 2;
    int x, y;
    /* A monitor to the right of the focused one starts on the node to the
     * right, and so on, so the grid matches the desk. */
    if (from && wm.focus_out != o) {
        struct rect a = wm.focus_out->rect, b = o->rect;
        int dx = (b.x + b.w / 2) - (a.x + a.w / 2), dy = (b.y + b.h / 2) - (a.y + a.h / 2);
        enum direction d = abs(dx) >= abs(dy) ? (dx > 0 ? DIR_RIGHT : DIR_LEFT)
                                              : (dy > 0 ? DIR_DOWN : DIR_UP);
        if (grid_step(&wm.grid, gx, gy, d, &x, &y) && node_is_free(grid_find(&wm.grid, x, y))) {
            struct node *n = grid_ensure(&wm.grid, x, y);
            n->output = o;
            o->node = n;
            return;
        }
    }
    if (!grid_nearest(&wm.grid, gx, gy, node_is_free, &x, &y)) {
        log_warn("output %s: every node is in use; it will show nothing new", o->name);
        return;
    }
    struct node *n = grid_ensure(&wm.grid, x, y);
    n->output = o;
    o->node = n;
}

static double configured_scale(const char *name)
{
    for (size_t i = 0; wm.config && i < wm.config->noutputs; i++)
        if (!strcmp(wm.config->outputs[i].name, name) && wm.config->outputs[i].scale > 0)
            return wm.config->outputs[i].scale;
    return 0;
}

static struct output *add_output(const char *name)
{
    struct output *o = calloc(1, sizeof *o);
    if (!o)
        abort();
    o->name = strdup(name);
    list_append(&wm.outputs, &o->link);
    return o;
}

static void remove_output(struct output *o)
{
    log_info("output %s removed", o->name);
    if (o->node) {
        o->node->output = NULL;
        struct node *n = o->node;
        o->node = NULL;
        if (wm.focus_out == o)
            wm.focus_out = NULL;
        list_remove(&o->link);
        free(o->name);
        font_close(o->font);
        deco_free(&o->bar);
        free(o);
        wm_refresh_node(n); /* stays if it holds windows */
        return;
    }
    if (wm.focus_out == o)
        wm.focus_out = NULL;
    list_remove(&o->link);
    free(o->name);
    font_close(o->font);
        deco_free(&o->bar);
    free(o);
}

struct mon {
    char name[64];
    struct rect r;
    int mm_w, mm_h;
    bool primary;
    bool automatic;
};

static size_t query_monitors(struct mon *out, size_t max)
{
    size_t n = 0;
    if (have_randr) {
        xcb_randr_get_monitors_reply_t *r = xcb_randr_get_monitors_reply(
            wm.conn, xcb_randr_get_monitors(wm.conn, wm.root, 1), NULL);
        if (r) {
            xcb_randr_monitor_info_iterator_t it = xcb_randr_get_monitors_monitors_iterator(r);
            for (; it.rem && n < max; xcb_randr_monitor_info_next(&it)) {
                xcb_randr_monitor_info_t *m = it.data;
                if (m->width == 0 || m->height == 0)
                    continue;
                struct mon *mo = &out[n++];
                xcb_get_atom_name_reply_t *an = xcb_get_atom_name_reply(
                    wm.conn, xcb_get_atom_name(wm.conn, m->name), NULL);
                if (an) {
                    int len = xcb_get_atom_name_name_length(an);
                    if (len > 63)
                        len = 63;
                    memcpy(mo->name, xcb_get_atom_name_name(an), (size_t)len);
                    mo->name[len] = '\0';
                    free(an);
                } else {
                    snprintf(mo->name, sizeof mo->name, "monitor-%zu", n);
                }
                mo->r = (struct rect){ m->x, m->y, m->width, m->height };
                mo->mm_w = (int)m->width_in_millimeters;
                mo->mm_h = (int)m->height_in_millimeters;
                /* Some drivers (and Xvfb) report no physical size; take
                 * the screen's, in proportion to this monitor's share. */
                if (mo->mm_w == 0 && wm.screen->width_in_pixels)
                    mo->mm_w = wm.screen->width_in_millimeters * m->width /
                               wm.screen->width_in_pixels;
                if (mo->mm_h == 0 && wm.screen->height_in_pixels)
                    mo->mm_h = wm.screen->height_in_millimeters * m->height /
                               wm.screen->height_in_pixels;
                mo->primary = m->primary;
                mo->automatic = m->automatic;
            }
            free(r);
        }
    }
    /* Monitors defined by hand (xrandr --setmonitor) replace the
     * automatic ones they overlap. */
    bool any_user = false;
    for (size_t i = 0; i < n; i++)
        any_user = any_user || !out[i].automatic;
    for (size_t i = 0; any_user && i < n; i++) {
        if (!out[i].automatic)
            continue;
        for (size_t j = 0; j < n; j++) {
            struct rect a = out[i].r, b = out[j].r;
            if (!out[j].automatic && b.w &&
                a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h) {
                out[i].r.w = 0;
                break;
            }
        }
    }
    /* Monitors that sit entirely inside another (mirroring) collapse. */
    for (size_t i = 0; i < n; i++) {
        for (size_t j = 0; j < n; j++) {
            if (i == j || out[j].r.w == 0 || out[i].r.w == 0)
                continue;
            struct rect a = out[i].r, b = out[j].r;
            if (a.x >= b.x && a.y >= b.y && a.x + a.w <= b.x + b.w &&
                a.y + a.h <= b.y + b.h && (a.w < b.w || a.h < b.h || i > j)) {
                out[i].r.w = 0;
                break;
            }
        }
    }
    size_t k = 0;
    for (size_t i = 0; i < n; i++)
        if (out[i].r.w)
            out[k++] = out[i];
    n = k;
    if (n == 0) {
        /* No RandR (or nothing reported): the whole screen is one output. */
        snprintf(out[0].name, sizeof out[0].name, "screen");
        out[0].r = (struct rect){ 0, 0, wm.screen->width_in_pixels, wm.screen->height_in_pixels };
        out[0].mm_w = wm.screen->width_in_millimeters;
        out[0].mm_h = wm.screen->height_in_millimeters;
        out[0].primary = true;
        n = 1;
    }
    return n;
}

void outputs_update(void)
{
    struct mon mons[16];
    size_t n = query_monitors(mons, 16);

    /* Drop outputs that went away. */
    struct output *o, *tmp;
    list_for_each_safe(o, tmp, &wm.outputs, link) {
        bool present = false;
        for (size_t i = 0; i < n; i++)
            if (!strcmp(mons[i].name, o->name))
                present = true;
        if (!present)
            remove_output(o);
    }
    /* Add or update the rest. */
    struct output *added[16];
    size_t nadded = 0;
    for (size_t i = 0; i < n; i++) {
        o = output_find(mons[i].name);
        if (!o) {
            o = add_output(mons[i].name);
            added[nadded++] = o;
            log_info("output %s added: %dx%d+%d+%d", o->name, mons[i].r.w, mons[i].r.h,
                     mons[i].r.x, mons[i].r.y);
        }
        o->rect = mons[i].r;
        o->workarea = o->rect;
        o->mm_w = mons[i].mm_w;
        o->mm_h = mons[i].mm_h;
        o->primary = mons[i].primary;
        double cs = configured_scale(o->name);
        o->scale = cs > 0 ? cs : output_scale_for(o->rect.w, o->mm_w);
        /* Text uses the real density (157 dpi on a T490), so 9 pt is 9 pt;
         * a configured scale overrides it. */
        o->dpi = cs > 0 ? 96.0 * cs
               : (o->mm_w > 0 && o->scale > 1.0) ? o->rect.w / (o->mm_w / 25.4)
               : 96.0 * o->scale;
    }
    wm.screen_rect = (struct rect){ 0, 0, wm.screen->width_in_pixels,
                                    wm.screen->height_in_pixels };
    if (!wm.focus_out) {
        /* Prefer the primary output, then the first. */
        list_for_each(o, &wm.outputs, link)
            if (o->primary && !wm.focus_out)
                wm.focus_out = o;
        if (!wm.focus_out)
            wm.focus_out = container_of(wm.outputs.next, struct output, link);
        /* The node that lost its output stays the user's place if the
         * new focus output has nothing yet. */
        if (!wm.focus_out->node && wm.cur && !wm.cur->output) {
            wm.cur->output = wm.focus_out;
            wm.focus_out->node = wm.cur;
        }
    }
    if (!wm.focus_out->node)
        assign_node(wm.focus_out);
    for (size_t i = 0; i < nadded; i++)
        if (!added[i]->node)
            assign_node(added[i]);
    list_for_each(o, &wm.outputs, link)
        if (o->node)
            wm_refresh_node(o->node);
    /* Sizes depend on each output's density. */
    wm_apply_theme_to_outputs();
    wm_set_focus_output(wm.focus_out);
    wm_update_struts();
}

void outputs_init(void)
{
    const xcb_query_extension_reply_t *ext = xcb_get_extension_data(wm.conn, &xcb_randr_id);
    if (ext && ext->present) {
        xcb_randr_query_version_reply_t *v = xcb_randr_query_version_reply(
            wm.conn, xcb_randr_query_version(wm.conn, 1, 5), NULL);
        have_randr = v && (v->major_version > 1 ||
                           (v->major_version == 1 && v->minor_version >= 5));
        free(v);
        randr_base = ext->first_event;
    }
    if (have_randr)
        xcb_randr_select_input(wm.conn, wm.root,
                               XCB_RANDR_NOTIFY_MASK_SCREEN_CHANGE |
                               XCB_RANDR_NOTIFY_MASK_OUTPUT_CHANGE |
                               XCB_RANDR_NOTIFY_MASK_CRTC_CHANGE);
    else
        log_warn("RandR 1.5 not available; treating the screen as one output");
    outputs_update();
}

void outputs_fini(void)
{
    struct output *o, *tmp;
    if (!wm.outputs.next)
        return;
    list_for_each_safe(o, tmp, &wm.outputs, link) {
        list_remove(&o->link);
        free(o->name);
        font_close(o->font);
        deco_free(&o->bar);
        free(o);
    }
}

bool outputs_handle_event(const xcb_generic_event_t *ev)
{
    if (!have_randr)
        return false;
    uint8_t type = ev->response_type & 0x7f;
    if (type == randr_base + XCB_RANDR_SCREEN_CHANGE_NOTIFY ||
        type == randr_base + XCB_RANDR_NOTIFY) {
        outputs_update();
        wm_arrange();
        return true;
    }
    return false;
}
