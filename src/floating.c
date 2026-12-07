#include "floating.h"
#include "client.h"
#include "config.h"
#include "log.h"
#include "loop.h"
#include "spawn.h"
#include "wm.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------- mouse move / resize ---------- */

enum { EDGE_LEFT = 1, EDGE_RIGHT = 2, EDGE_TOP = 4, EDGE_BOTTOM = 8 };

static struct {
    struct client *c;
    bool resize;
    int edges;
    int px, py;             /* pointer at start */
    struct rect start;      /* frame rect at start */
} drag;

static bool start_drag(struct client *c, int px, int py, bool resize, int edges)
{
    xcb_grab_pointer_reply_t *r = xcb_grab_pointer_reply(wm.conn,
        xcb_grab_pointer(wm.conn, 0, wm.root,
                         XCB_EVENT_MASK_POINTER_MOTION | XCB_EVENT_MASK_BUTTON_RELEASE,
                         XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC, XCB_NONE, XCB_NONE,
                         XCB_CURRENT_TIME), NULL);
    bool ok = r && r->status == XCB_GRAB_STATUS_SUCCESS;
    free(r);
    if (!ok)
        return false;
    log_debug("%s 0x%08x from %d,%d edges %d", resize ? "resize" : "move", c->win,
              px, py, edges);
    drag.c = c;
    drag.resize = resize;
    drag.edges = edges;
    drag.px = px;
    drag.py = py;
    drag.start = c->float_rect;
    return true;
}

static void end_drag(void)
{
    if (!drag.c)
        return;
    drag.c = NULL;
    xcb_ungrab_pointer(wm.conn, XCB_CURRENT_TIME);
}

void floating_forget(struct client *c)
{
    if (drag.c == c)
        end_drag();
}

/* Edges nearest to the pointer, for resizing with the modifier held. */
static int nearest_edges(const struct rect *r, int px, int py)
{
    int e = 0;
    e |= px < r->x + r->w / 2 ? EDGE_LEFT : EDGE_RIGHT;
    e |= py < r->y + r->h / 2 ? EDGE_TOP : EDGE_BOTTOM;
    return e;
}

bool floating_button_press(const xcb_button_press_event_t *ev, struct client *c)
{
    uint16_t mod = wm.config->floating_modifier;
    if (!c || !c->floating || c->fullscreen || !(ev->state & mod))
        return false;
    if (ev->detail != 1 && ev->detail != 3)
        return false;
    bool resize = ev->detail == 3;
    int edges = resize ? nearest_edges(&c->float_rect, ev->root_x, ev->root_y) : 0;
    return start_drag(c, ev->root_x, ev->root_y, resize, edges);
}

void floating_motion(const xcb_motion_notify_event_t *ev)
{
    struct client *c = drag.c;
    if (!c)
        return;
    int dx = ev->root_x - drag.px, dy = ev->root_y - drag.py;
    struct rect r = drag.start;
    if (!drag.resize) {
        r.x += dx;
        r.y += dy;
    } else {
        if (drag.edges & EDGE_LEFT) { r.x += dx; r.w -= dx; }
        if (drag.edges & EDGE_RIGHT) r.w += dx;
        if (drag.edges & EDGE_TOP) { r.y += dy; r.h -= dy; }
        if (drag.edges & EDGE_BOTTOM) r.h += dy;
        /* Respect the client's size hints on the inner size. */
        struct rect in = client_inner_rect(c, r);
        int w = in.w, h = in.h;
        client_apply_size_hints(c, &w, &h);
        if (w < 40) w = 40;
        if (h < 20) h = 20;
        int fw = r.w + (w - in.w), fh = r.h + (h - in.h);
        if (drag.edges & EDGE_LEFT) r.x += r.w - fw;
        if (drag.edges & EDGE_TOP) r.y += r.h - fh;
        r.w = fw;
        r.h = fh;
    }
    c->float_rect = r;
    client_place(c, r);
}

void floating_button_release(const xcb_button_release_event_t *ev)
{
    end_drag();
}

void floating_moveresize_request(struct client *c, const uint32_t *d)
{
    /* EWMH _NET_WM_MOVERESIZE directions. */
    static const int edges[8] = {
        EDGE_TOP | EDGE_LEFT, EDGE_TOP, EDGE_TOP | EDGE_RIGHT, EDGE_RIGHT,
        EDGE_BOTTOM | EDGE_RIGHT, EDGE_BOTTOM, EDGE_BOTTOM | EDGE_LEFT, EDGE_LEFT,
    };
    uint32_t dir = d[2];
    if (dir == 11 || !c->floating || c->fullscreen) { /* cancel, or tiled */
        end_drag();
        return;
    }
    if (dir == 8 || dir == 10)
        start_drag(c, (int)d[0], (int)d[1], false, 0);
    else if (dir < 8)
        start_drag(c, (int)d[0], (int)d[1], true, edges[dir]);
}

/* ---------- scratchpad ---------- */

bool client_in_scratchpad(const struct client *c)
{
    return c->scratch;
}

void scratchpad_move(struct client *c)
{
    if (c->ice || c->type == WTYPE_DOCK || c->type == WTYPE_DESKTOP)
        return;
    struct node *n = c->node;
    if (!c->floating)
        client_set_floating(c, true);
    list_remove(&c->float_link);
    list_append(&wm.scratchpad, &c->float_link);
    c->scratch = true;
    c->node = NULL;
    client_show(c, false);
    if (wm.focus == c)
        wm_focus(wm_next_focus_candidate());
    if (n)
        wm_refresh_node(n);
    wm_arrange();
}

void scratchpad_show(void)
{
    /* The focused window is a shown scratchpad window: put it away. */
    if (wm.focus && wm.focus->scratch && wm.focus->node) {
        scratchpad_move(wm.focus);
        return;
    }
    if (list_empty(&wm.scratchpad))
        return;
    struct client *c = container_of(wm.scratchpad.next, struct client, float_link);
    list_remove(&c->float_link);
    c->node = wm.cur;
    list_append(&wm.cur->floating, &c->float_link);
    wm_place_floating(c);
    wm_refresh_node(wm.cur);
    wm_arrange();
    wm_focus(c);
}

/* ---------- ICE panels ---------- */

#define ICE_LAUNCH_TIMEOUT_MS 10000
#define ICE_ANIM_STEPS 6
#define ICE_ANIM_TICK_MS 16

static struct ice_state *ices;
static size_t nices;
static struct loop_timer *anim_timer;

size_t ice_count(void)
{
    return nices;
}

const struct ice_state *ice_at(size_t i)
{
    return i < nices ? &ices[i] : NULL;
}

static const struct ice_def *ice_def(const char *name)
{
    for (size_t i = 0; i < wm.config->nice; i++)
        if (!strcmp(wm.config->ice[i].name, name))
            return &wm.config->ice[i];
    return NULL;
}

static struct ice_state *ice_find(const char *name)
{
    for (size_t i = 0; i < nices; i++)
        if (!strcmp(ices[i].name, name))
            return &ices[i];
    return NULL;
}

void ice_sync_config(const struct config *cfg)
{
    /* Keep captured windows for panels that still exist; panels dropped
     * from the config release their window as an ordinary floating one. */
    struct ice_state *next = calloc(cfg->nice ? cfg->nice : 1, sizeof *next);
    if (!next)
        return;
    for (size_t i = 0; i < cfg->nice; i++) {
        next[i].name = strdup(cfg->ice[i].name);
        struct ice_state *old = ice_find(cfg->ice[i].name);
        if (old) {
            next[i].c = old->c;
            next[i].pid = old->pid;
            next[i].launched_ms = old->launched_ms;
            next[i].shown = old->shown;
            old->c = NULL;
        }
        if (next[i].c)
            next[i].c->ice = &next[i];
    }
    for (size_t i = 0; i < nices; i++) {
        struct client *c = ices[i].c;
        if (c) {
            c->ice = NULL;
            c->node = wm.cur;
            list_append(&wm.cur->floating, &c->float_link);
            wm_refresh_node(wm.cur);
        }
        free(ices[i].name);
    }
    free(ices);
    ices = next;
    nices = cfg->nice;
}

void ice_fini(void)
{
    for (size_t i = 0; i < nices; i++)
        free(ices[i].name);
    free(ices);
    ices = NULL;
    nices = 0;
    loop_timer_destroy(anim_timer);
    anim_timer = NULL;
}

static struct rect ice_rect(const struct ice_def *d)
{
    struct rect a = wm.workarea;
    int gap = wm.lp.gap;
    int w = d->w_pct ? (a.w - 2 * gap) * d->w / 100 : d->w;
    int h = d->h_pct ? (a.h - 2 * gap) * d->h / 100 : d->h;
    if (w > a.w) w = a.w;
    if (h > a.h) h = a.h;
    struct rect r = { a.x + (a.w - w) / 2, a.y + gap, w, h };
    if (d->pos == ICE_BOTTOM)
        r.y = a.y + a.h - gap - h;
    else if (d->pos == ICE_CENTER)
        r.y = a.y + (a.h - h) / 2;
    return r;
}

static void anim_tick(void *data)
{
    bool running = false;
    for (size_t i = 0; i < nices; i++) {
        if (ices[i].anim_step > 0) {
            ices[i].anim_step--;
            running = running || ices[i].anim_step > 0;
        }
    }
    ice_arrange();
    if (!running)
        loop_timer_arm(anim_timer, 0, 0);
}

void ice_arrange(void)
{
    for (size_t i = 0; i < nices; i++) {
        struct ice_state *s = &ices[i];
        const struct ice_def *d = ice_def(s->name);
        if (!s->c || !d)
            continue;
        if (!s->shown) {
            client_show(s->c, false);
            continue;
        }
        struct rect r = ice_rect(d);
        /* Slide in from the edge it is attached to. */
        int travel = d->pos == ICE_CENTER ? r.h / 4 : r.h + wm.lp.gap;
        int off = travel * s->anim_step / ICE_ANIM_STEPS;
        r.y += d->pos == ICE_BOTTOM ? off : -off;
        s->c->float_rect = r;
        client_place(s->c, r);
        client_show(s->c, true);
        client_raise(s->c);
    }
}

static void start_anim(struct ice_state *s)
{
    if (!anim_timer)
        anim_timer = loop_timer_create(wm.loop, anim_tick, NULL);
    if (!anim_timer)
        return;
    s->anim_step = ICE_ANIM_STEPS;
    loop_timer_arm(anim_timer, ICE_ANIM_TICK_MS, ICE_ANIM_TICK_MS);
}

bool ice_toggle(const char *name)
{
    const struct ice_def *d = ice_def(name);
    struct ice_state *s = ice_find(name);
    if (!d || !s)
        return false;
    if (!s->c) {
        uint64_t now = loop_now_ms();
        if (s->pid > 0 && now - s->launched_ms < ICE_LAUNCH_TIMEOUT_MS)
            return true; /* still starting */
        s->pid = spawn_shell(d->exec);
        s->launched_ms = now;
        s->shown = true;
        log_debug("ice %s: launched [%d]", name, (int)s->pid);
        return true;
    }
    if (s->shown && wm.focus == s->c) {
        s->shown = false;
        ice_arrange();
        wm_focus(wm_next_focus_candidate());
        return true;
    }
    if (!s->shown) {
        s->shown = true;
        start_anim(s);
    }
    ice_arrange();
    wm_focus(s->c);
    return true;
}

static pid_t parent_pid(pid_t pid)
{
    char path[64], buf[512];
    snprintf(path, sizeof path, "/proc/%d/stat", (int)pid);
    FILE *f = fopen(path, "r");
    if (!f)
        return 0;
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = '\0';
    /* The command name is in parentheses and may contain spaces. */
    char *p = strrchr(buf, ')');
    int ppid = 0;
    if (!p || sscanf(p + 1, " %*c %d", &ppid) != 1)
        return 0;
    return (pid_t)ppid;
}

/* Is `pid` the launched process or started by it (shell wrappers fork)? */
static bool descends_from(pid_t pid, pid_t ancestor)
{
    for (int depth = 0; pid > 1 && depth < 6; depth++) {
        if (pid == ancestor)
            return true;
        pid = parent_pid(pid);
    }
    return false;
}

static bool matches(const struct ice_def *d, const struct ice_state *s, const struct client *c)
{
    if (d->class)
        return (c->class && !strcmp(c->class, d->class)) ||
               (c->instance && !strcmp(c->instance, d->class));
    /* No class given: the window must come from the launched process. */
    return s->pid > 0 && c->pid > 0 && descends_from(c->pid, s->pid);
}

bool ice_capture(struct client *c)
{
    uint64_t now = loop_now_ms();
    for (size_t i = 0; i < nices; i++) {
        struct ice_state *s = &ices[i];
        const struct ice_def *d = ice_def(s->name);
        if (s->c || !d)
            continue;
        /* Only windows from a recent summon, so an unrelated window of the
         * same class isn't grabbed. */
        if (!s->pid || now - s->launched_ms > ICE_LAUNCH_TIMEOUT_MS || !matches(d, s, c))
            continue;
        s->c = c;
        s->pid = 0;
        c->ice = s;
        c->floating = true;
        c->node = NULL;
        log_debug("ice %s: captured 0x%08x", s->name, c->win);
        start_anim(s);
        return true;
    }
    return false;
}

bool ice_restore(const char *name, struct client *c, bool shown)
{
    struct ice_state *s = ice_find(name);
    if (!s || s->c)
        return false;
    s->c = c;
    s->shown = shown;
    s->pid = 0;
    c->ice = s;
    c->floating = true;
    c->node = NULL;
    return true;
}

void ice_client_gone(struct client *c)
{
    if (!c->ice)
        return;
    c->ice->c = NULL;
    c->ice->shown = false;
    c->ice = NULL;
}
