#include "notifyd.h"
#include "bootui.h"
#include "comp.h"
#include "config.h"
#include "deck.h"
#include "json.h"
#include "log.h"
#include "loop.h"
#include "notify.h"
#include "text.h"
#include "wm.h"

#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <systemd/sd-bus.h>
#include <time.h>

#define PATH "/org/freedesktop/Notifications"
#define IFACE "org.freedesktop.Notifications"
#define MAX_HITS 32

enum close_reason { CLOSE_EXPIRED = 1, CLOSE_DISMISSED = 2, CLOSE_CALL = 3 };

static struct {
    sd_bus *bus;
    sd_bus_slot *slot;
    bool owned;
    int fd;
    struct loop_timer *bus_timer, *tick;
    struct notify_list list;
    bool dnd;
    struct deco ops;
    struct notify_hit hits[MAX_HITS];
    size_t nhits;
    struct rect bounds;
    xcb_window_t input;
    struct rect input_rect;
    bool input_mapped;
    uint32_t hover;
    int bar_missed;             /* what the bar last showed */
    bool bar_dnd;
    const char *why_not;        /* why we aren't serving, for the boot panel */
} N = { .fd = -1 };

static void changed(void);

/* ---------- signals ---------- */

static void emit_closed(uint32_t id, uint32_t reason)
{
    if (N.bus)
        sd_bus_emit_signal(N.bus, PATH, IFACE, "NotificationClosed", "uu", id, reason);
}

static void emit_action(uint32_t id, const char *key)
{
    if (N.bus)
        sd_bus_emit_signal(N.bus, PATH, IFACE, "ActionInvoked", "us", id, key);
}

static void close_card(uint32_t id, uint32_t reason)
{
    if (notify_remove(&N.list, id)) {
        emit_closed(id, reason);
        changed();
    }
}

/* ---------- D-Bus methods ---------- */

static int m_capabilities(sd_bus_message *m, void *ud, sd_bus_error *e)
{
    sd_bus_message *r;
    int rc = sd_bus_message_new_method_return(m, &r);
    if (rc < 0)
        return rc;
    /* body-markup: we read the markup and show it as plain text. */
    const char *caps[] = { "body", "body-markup", "actions", NULL };
    rc = sd_bus_message_append_strv(r, (char **)caps);
    if (rc >= 0)
        rc = sd_bus_send(NULL, r, NULL);
    sd_bus_message_unref(r);
    return rc;
}

static int m_info(sd_bus_message *m, void *ud, sd_bus_error *e)
{
    return sd_bus_reply_method_return(m, "ssss", "deckwm", "deckwm", DECKWM_VERSION, "1.2");
}

static int read_hints(sd_bus_message *m, int *urgency, int *progress)
{
    int rc = sd_bus_message_enter_container(m, 'a', "{sv}");
    if (rc < 0)
        return rc;
    while ((rc = sd_bus_message_enter_container(m, 'e', "sv")) > 0) {
        const char *key;
        if ((rc = sd_bus_message_read(m, "s", &key)) < 0)
            return rc;
        const char *contents = NULL;
        char type;
        if ((rc = sd_bus_message_peek_type(m, &type, &contents)) < 0)
            return rc;
        bool want = (!strcmp(key, "urgency") && contents && !strcmp(contents, "y")) ||
                    (!strcmp(key, "value") && contents &&
                     (!strcmp(contents, "i") || !strcmp(contents, "u")));
        if (want) {
            if ((rc = sd_bus_message_enter_container(m, 'v', contents)) < 0)
                return rc;
            if (!strcmp(key, "urgency")) {
                uint8_t u;
                if ((rc = sd_bus_message_read(m, "y", &u)) < 0)
                    return rc;
                *urgency = u;
            } else {
                int32_t v;
                if ((rc = sd_bus_message_read_basic(m, contents[0], &v)) < 0)
                    return rc;
                *progress = v;
            }
            if ((rc = sd_bus_message_exit_container(m)) < 0)
                return rc;
        } else if ((rc = sd_bus_message_skip(m, "v")) < 0) {
            return rc;
        }
        if ((rc = sd_bus_message_exit_container(m)) < 0)
            return rc;
    }
    if (rc < 0)
        return rc;
    return sd_bus_message_exit_container(m);
}

static int m_notify(sd_bus_message *m, void *ud, sd_bus_error *e)
{
    const char *app, *icon, *summary, *body;
    uint32_t replaces;
    int rc = sd_bus_message_read(m, "susss", &app, &replaces, &icon, &summary, &body);
    if (rc < 0)
        return rc;
    char **actions = NULL;
    if ((rc = sd_bus_message_read_strv(m, &actions)) < 0)
        return rc;
    int urgency = NU_NORMAL, progress = -1;
    if ((rc = read_hints(m, &urgency, &progress)) < 0) {
        for (char **p = actions; p && *p; p++)
            free(*p);
        free(actions);
        return rc;
    }
    int32_t timeout;
    if ((rc = sd_bus_message_read(m, "i", &timeout)) < 0) {
        for (char **p = actions; p && *p; p++)
            free(*p);
        free(actions);
        return rc;
    }
    int na = 0;
    while (actions && actions[na])
        na++;
    if (urgency > NU_CRITICAL)
        urgency = NU_CRITICAL;
    /* Quiet hours and fullscreen games or video: only critical ones
     * pop up; the rest wait in the history and the bar counts them. */
    bool quiet = N.dnd || comp_fullscreen_bypassed();
    bool show = urgency == NU_CRITICAL || !quiet;
    int def = wm.config ? wm.config->notify_timeout_ms : 5000;
    int ms = notify_timeout(timeout, def, (enum notify_urgency)urgency);
    uint32_t id = notify_add(&N.list, replaces, app, summary, body, (enum notify_urgency)urgency,
                             progress, actions, na / 2, (long)time(NULL), loop_now_ms(), ms,
                             show);
    for (char **p = actions; p && *p; p++)
        free(*p);
    free(actions);
    if (!show)
        N.list.missed++;
    log_debug("notify %u from %s: %s%s", id, app, summary, show ? "" : " (held back)");
    changed();
    return sd_bus_reply_method_return(m, "u", id);
}

static int m_close(sd_bus_message *m, void *ud, sd_bus_error *e)
{
    uint32_t id;
    int rc = sd_bus_message_read(m, "u", &id);
    if (rc < 0)
        return rc;
    close_card(id, CLOSE_CALL);
    return sd_bus_reply_method_return(m, "");
}

static const sd_bus_vtable vtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("GetCapabilities", "", "as", m_capabilities, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("GetServerInformation", "", "ssss", m_info, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Notify", "susssasa{sv}i", "u", m_notify, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("CloseNotification", "u", "", m_close, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_SIGNAL("NotificationClosed", "uu", 0),
    SD_BUS_SIGNAL("ActionInvoked", "us", 0),
    SD_BUS_VTABLE_END,
};

/* ---------- the bus in deckwm's loop ---------- */

static void bus_dispatch(void);

static void bus_ready(void *data, int fd, short revents)
{
    bus_dispatch();
}

static void bus_timeout(void *data)
{
    bus_dispatch();
}

static void bus_dispatch(void)
{
    if (!N.bus)
        return;
    int rc;
    while ((rc = sd_bus_process(N.bus, NULL)) > 0)
        ;
    if (rc < 0 && rc != -EAGAIN) {
        log_warn("notifications: the session bus went away (%s)", strerror(-rc));
        notifyd_fini();
        return;
    }
    int ev = sd_bus_get_events(N.bus);
    if (ev >= 0)
        loop_set_fd_events(wm.loop, N.fd, (short)ev);
    uint64_t usec;
    if (sd_bus_get_timeout(N.bus, &usec) >= 0 && usec != UINT64_MAX && N.bus_timer) {
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        uint64_t now = (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
        uint64_t ms = usec > now ? (usec - now) / 1000 + 1 : 1;
        loop_timer_arm(N.bus_timer, ms, 0);
    }
}

/* ---------- the input window ---------- */

static void input_update(void)
{
    if (!N.input)
        return;
    bool want = N.list.nshown > 0 && N.bounds.w > 0;
    if (want && memcmp(&N.bounds, &N.input_rect, sizeof N.bounds)) {
        uint32_t v[] = { (uint32_t)N.bounds.x, (uint32_t)N.bounds.y, (uint32_t)N.bounds.w,
                         (uint32_t)N.bounds.h, XCB_STACK_MODE_ABOVE };
        xcb_configure_window(wm.conn, N.input,
                             XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y |
                             XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT |
                             XCB_CONFIG_WINDOW_STACK_MODE, v);
        N.input_rect = N.bounds;
    }
    if (want != N.input_mapped) {
        if (want)
            xcb_map_window(wm.conn, N.input);
        else
            xcb_unmap_window(wm.conn, N.input);
        N.input_mapped = want;
        if (!want)
            N.input_rect = (struct rect){ 0 };
    }
}

void notifyd_raise(void)
{
    if (N.input && N.input_mapped) {
        uint32_t v = XCB_STACK_MODE_ABOVE;
        xcb_configure_window(wm.conn, N.input, XCB_CONFIG_WINDOW_STACK_MODE, &v);
    }
}

bool notifyd_owns(xcb_window_t win)
{
    return win && win == N.input;
}

/* ---------- timing ---------- */

/* Signals sent from clicks and timers wait in sd-bus's queue; send them
 * before deckwm sleeps. */
static void bus_prepare(void *data)
{
    if (N.bus)
        bus_dispatch();
}

static void tick(void *data)
{
    uint32_t gone[32];
    size_t n;
    do {
        n = notify_expire(&N.list, loop_now_ms(), gone, 32);
        for (size_t i = 0; i < n; i++)
            emit_closed(gone[i], CLOSE_EXPIRED);
    } while (n == 32);
    changed();
}

/* Wake up when the stack next changes by itself: a countdown's whole
 * second or an expiry. Nothing counts down: no wake-ups at all. */
static void rearm(void)
{
    if (!N.tick)
        return;
    uint64_t now = loop_now_ms();
    uint64_t at = notify_next_change(&N.list, now);
    loop_timer_arm(N.tick, !at ? 0 : at > now ? at - now : 1, 0);
}

/* The bar shows the missed count and do-not-disturb; touch it only when
 * one of those changes. */
static void bar_update(void)
{
    if (N.list.missed == N.bar_missed && N.dnd == N.bar_dnd)
        return;
    N.bar_missed = N.list.missed;
    N.bar_dnd = N.dnd;
    wm_bars_changed();
}

static bool layout(struct font **font);

/* Repaint only where the stack was and where it is now. */
static void redraw(void)
{
    struct rect old = N.bounds;
    struct font *f;
    if (!N.list.nshown)
        N.bounds = (struct rect){ 0 };
    else
        layout(&f);
    input_update();
    if (old.w > 0 && old.h > 0)
        comp_damage(old.x, old.y, old.w, old.h);
    if (N.bounds.w > 0 && N.bounds.h > 0 && memcmp(&old, &N.bounds, sizeof old))
        comp_damage(N.bounds.x, N.bounds.y, N.bounds.w, N.bounds.h);
}

/* After any change: redraw, keep the countdown running, update the bar. */
static void changed(void)
{
    rearm();
    redraw();
    bar_update();
}

/* ---------- drawing ---------- */

static int measure(void *ctx, const char *s)
{
    return text_width(ctx, s);
}

/* Lay the stack out on the focused output: drawing ops, click regions
 * and bounds. False (bounds left alone) when there is nothing to draw. */
static bool layout(struct font **font)
{
    struct output *o = wm.focus_out;
    if (!N.list.nshown || !o || !o->font || !wm.theme)
        return false;
    struct notify_metrics m = { .pad = o->pad > 2 ? o->pad : 2, .ascent = font_ascent(o->font),
                                .line = font_height(o->font),
                                .border = o->deco.border > 0 ? o->deco.border : 1,
                                .gap = wm.lp.gap > 0 ? wm.lp.gap : 8 };
    int corner = wm.config ? wm.config->notify_corner : NC_TOP_RIGHT;
    notify_build(&N.ops, wm.theme, &m, o->workarea, (enum notify_corner)corner, &N.list,
                 loop_now_ms(), measure, o->font, N.hits, MAX_HITS, &N.nhits, &N.bounds);
    *font = o->font;
    return true;
}

const struct deco *notifyd_ops(struct font **font)
{
    if (!layout(font))
        return NULL;
    input_update();
    return &N.ops;
}

bool notifyd_wants_compositing(void)
{
    for (size_t i = 0; i < N.list.nshown && i < NOTIFY_VISIBLE; i++)
        if (N.list.shown[i].urgency == NU_CRITICAL)
            return true;
    return false;
}

/* ---------- input ---------- */

static const struct notify_hit *hit_at(int x, int y)
{
    const struct notify_hit *card = NULL;
    for (size_t i = 0; i < N.nhits; i++) {
        const struct notify_hit *h = &N.hits[i];
        if (x < h->r.x || y < h->r.y || x >= h->r.x + h->r.w || y >= h->r.y + h->r.h)
            continue;
        if (h->action >= 0)
            return h;   /* a button beats the card it sits on */
        card = h;
    }
    return card;
}

static void invoke(uint32_t id, const char *key)
{
    emit_action(id, key);
    close_card(id, CLOSE_DISMISSED);
}

bool notifyd_button(const xcb_button_press_event_t *ev)
{
    if (!notifyd_owns(ev->event))
        return false;
    const struct notify_hit *h = hit_at(ev->root_x, ev->root_y);
    struct notif *n = h ? notify_find(&N.list, h->id) : NULL;
    if (!n)
        return true;
    uint32_t id = n->id;
    if (ev->detail == 1 && h->action >= 0 && h->action < n->nactions) {
        char key[128];
        snprintf(key, sizeof key, "%s", n->actions[2 * h->action]);
        invoke(id, key);
    } else if (ev->detail == 1) {
        bool has_default = false;
        for (int a = 0; a < n->nactions; a++)
            has_default = has_default || !strcmp(n->actions[2 * a], "default");
        if (has_default)
            invoke(id, "default");
        else
            close_card(id, CLOSE_DISMISSED);
    } else if (ev->detail == 3) {
        close_card(id, CLOSE_DISMISSED);
    }
    return true;
}

static void hover(uint32_t id)
{
    if (id == N.hover)
        return;
    uint64_t now = loop_now_ms();
    notify_pause(notify_find(&N.list, N.hover), false, now);
    notify_pause(notify_find(&N.list, id), true, now);
    N.hover = id;
    /* "held", or a fresh countdown after the pointer leaves. */
    rearm();
    redraw();
}

bool notifyd_motion(const xcb_motion_notify_event_t *ev)
{
    if (!notifyd_owns(ev->event))
        return false;
    const struct notify_hit *h = hit_at(ev->root_x, ev->root_y);
    hover(h ? h->id : 0);
    return true;
}

bool notifyd_leave(const xcb_leave_notify_event_t *ev)
{
    if (!notifyd_owns(ev->event))
        return false;
    hover(0);
    return true;
}

/* ---------- commands ---------- */

void notifyd_dismiss(bool all)
{
    while (N.list.nshown) {
        close_card(N.list.shown[0].id, CLOSE_DISMISSED);
        if (!all)
            break;
    }
}

void notifyd_dnd(int mode)
{
    bool on = mode < 0 ? !N.dnd : mode > 0;
    if (on == N.dnd)
        return;
    N.dnd = on;
    log_info("notifications: do-not-disturb %s", on ? "on" : "off");
    changed();
}

int notifyd_missed(void)
{
    return N.list.missed;
}

bool notifyd_dnd_on(void)
{
    return N.dnd;
}

static void history_pick(const char *value)
{
    uint32_t id = (uint32_t)strtoul(value, NULL, 10);
    for (size_t i = 0; i < N.list.nhist; i++) {
        const struct notif *n = &N.list.hist[i];
        if (n->id != id)
            continue;
        for (int a = 0; a < n->nactions; a++)
            if (!strcmp(n->actions[2 * a], "default")) {
                emit_action(id, "default");
                break;
            }
    }
    close_card(id, CLOSE_DISMISSED);
}

bool notifyd_history(const char **err)
{
    if (!N.list.nhist) {
        *err = "no notifications yet";
        return false;
    }
    static char labels[NOTIFY_HISTORY][200], notes[NOTIFY_HISTORY][64],
        values[NOTIFY_HISTORY][16];
    const char *lp[NOTIFY_HISTORY], *np[NOTIFY_HISTORY], *vp[NOTIFY_HISTORY];
    const char *sep = wm.theme ? wm.theme->separator : " | ";
    for (size_t i = 0; i < N.list.nhist; i++) {
        const struct notif *n = &N.list.hist[i];
        snprintf(labels[i], sizeof labels[i], "%s: %s", n->app, n->summary);
        time_t wt = (time_t)n->wall;
        struct tm tm;
        localtime_r(&wt, &tm);
        char clock[16];
        strftime(clock, sizeof clock, "%H:%M", &tm);
        bool act = false;
        for (int a = 0; a < n->nactions; a++)
            act = act || !strcmp(n->actions[2 * a], "default");
        snprintf(notes[i], sizeof notes[i], "%s%s%s", clock,
                 n->urgency == NU_CRITICAL ? sep : "",
                 n->urgency == NU_CRITICAL ? "CRITICAL" : "");
        if (act)
            snprintf(notes[i] + strlen(notes[i]), sizeof notes[i] - strlen(notes[i]),
                     "%sopens", sep);
        snprintf(values[i], sizeof values[i], "%u", n->id);
        lp[i] = labels[i];
        np[i] = notes[i];
        vp[i] = values[i];
    }
    /* Looking at them counts as having seen them. */
    N.list.missed = 0;
    bar_update();
    return deck_pick("notifications:", lp, np, vp, N.list.nhist, history_pick, err);
}

/* ---------- setup ---------- */

void notifyd_init(void)
{
    int rc = sd_bus_open_user(&N.bus);
    if (rc < 0) {
        log_info("notifications: no session bus (%s); not serving notifications",
                 strerror(-rc));
        N.bus = NULL;
        N.why_not = "no session bus: apps can't send notifications";
        return;
    }
    rc = sd_bus_add_object_vtable(N.bus, &N.slot, PATH, IFACE, vtable, NULL);
    if (rc >= 0)
        rc = sd_bus_request_name(N.bus, IFACE, 0);
    if (rc < 0) {
        if (rc == -EEXIST) {
            log_info("notifications: another notification daemon is running; leaving it be");
            N.why_not = "another notification daemon is running";
        } else {
            log_warn("notifications: cannot serve on the session bus (%s)", strerror(-rc));
            N.why_not = "cannot serve on the session bus (see the log)";
        }
        sd_bus_slot_unref(N.slot);
        sd_bus_flush_close_unref(N.bus);
        N.bus = NULL;
        N.slot = NULL;
        return;
    }
    N.owned = true;
    N.fd = sd_bus_get_fd(N.bus);
    N.bus_timer = loop_timer_create(wm.loop, bus_timeout, NULL);
    N.tick = loop_timer_create(wm.loop, tick, NULL);
    if (N.fd < 0 || loop_add_fd(wm.loop, N.fd, POLLIN, bus_ready, NULL) < 0) {
        notifyd_fini();
        return;
    }
    /* Clicks and hovering reach us through a window over the stack. */
    N.input = xcb_generate_id(wm.conn);
    uint32_t vals[] = { 1, XCB_EVENT_MASK_BUTTON_PRESS | XCB_EVENT_MASK_POINTER_MOTION |
                           XCB_EVENT_MASK_LEAVE_WINDOW };
    xcb_create_window(wm.conn, 0, N.input, wm.root, 0, 0, 1, 1, 0,
                      XCB_WINDOW_CLASS_INPUT_ONLY, XCB_COPY_FROM_PARENT,
                      XCB_CW_OVERRIDE_REDIRECT | XCB_CW_EVENT_MASK, vals);
    static bool prepare_added;
    if (!prepare_added)
        loop_add_prepare(wm.loop, bus_prepare, NULL);
    prepare_added = true;
    log_info("notifications: serving %s", IFACE);
    bus_dispatch();
}

void notifyd_fini(void)
{
    if (N.fd >= 0 && N.bus)
        loop_remove_fd(wm.loop, N.fd);
    loop_timer_destroy(N.bus_timer);
    loop_timer_destroy(N.tick);
    if (N.slot)
        sd_bus_slot_unref(N.slot);
    if (N.bus)
        sd_bus_flush_close_unref(N.bus);
    if (N.input && wm.conn && !xcb_connection_has_error(wm.conn))
        xcb_destroy_window(wm.conn, N.input);
    notify_list_free(&N.list);
    deco_free(&N.ops);
    memset(&N, 0, sizeof N);
    N.fd = -1;
}

void notifyd_check(struct check *out)
{
    memset(out, 0, sizeof *out);
    snprintf(out->label, sizeof out->label, "notify");
    out->state = N.owned ? CHECK_OK : CHECK_WARN;
    snprintf(out->text, sizeof out->text, "%s",
             N.owned ? "serving org.freedesktop.Notifications"
                     : N.why_not ? N.why_not : "not serving notifications");
}

void notifyd_dump(struct json_writer *w)
{
    jw_obj_begin(w);
    jw_key(w, "serving"); jw_bool(w, N.owned);
    jw_key(w, "dnd"); jw_bool(w, N.dnd);
    jw_key(w, "missed"); jw_int(w, N.list.missed);
    jw_key(w, "history"); jw_int(w, (int64_t)N.list.nhist);
    jw_key(w, "shown");
    jw_arr_begin(w);
    uint64_t now = loop_now_ms();
    for (size_t i = 0; i < N.list.nshown; i++) {
        const struct notif *n = &N.list.shown[i];
        static const char *const urg[] = { "low", "normal", "critical" };
        jw_obj_begin(w);
        jw_key(w, "id"); jw_int(w, n->id);
        jw_key(w, "app"); jw_str(w, n->app);
        jw_key(w, "summary"); jw_str(w, n->summary);
        jw_key(w, "body"); jw_str(w, n->body);
        jw_key(w, "urgency"); jw_str(w, urg[n->urgency]);
        jw_key(w, "progress"); jw_int(w, n->progress);
        jw_key(w, "paused"); jw_bool(w, n->paused);
        jw_key(w, "left_ms");
        jw_int(w, !n->deadline ? -1 : n->paused ? (int64_t)n->left
                  : n->deadline > now ? (int64_t)(n->deadline - now) : 0);
        jw_obj_end(w);
    }
    jw_arr_end(w);
    jw_key(w, "hits");
    jw_arr_begin(w);
    for (size_t i = 0; i < N.nhits; i++) {
        jw_obj_begin(w);
        jw_key(w, "id"); jw_int(w, N.hits[i].id);
        jw_key(w, "action"); jw_int(w, N.hits[i].action);
        jw_key(w, "x"); jw_int(w, N.hits[i].r.x);
        jw_key(w, "y"); jw_int(w, N.hits[i].r.y);
        jw_key(w, "w"); jw_int(w, N.hits[i].r.w);
        jw_key(w, "h"); jw_int(w, N.hits[i].r.h);
        jw_obj_end(w);
    }
    jw_arr_end(w);
    jw_obj_end(w);
}
