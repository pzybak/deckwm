/* pa_mainloop_api on deckwm's loop. libpulse asks for three kinds of
 * events: fds to watch, timers and "defer" events (run before the next
 * wait). Fds go straight to the loop; all timers share one timerfd armed
 * for the earliest; defers run from a prepare hook. Everything runs on
 * deckwm's thread, so nothing is locked. Calls into libpulse are left
 * out on purpose, so the unit test can drive this without a server. */
#include "pulseloop.h"
#include "log.h"

#include <poll.h>
#include <stdlib.h>
#include <sys/time.h>
#include <time.h>

/* libpulse marks a timeval that holds its monotonic clock (not the wall
 * clock) with this bit in tv_usec. It only does so for its own main
 * loops, but a stray one is cheap to honour. */
#define TIMEVAL_RTCLOCK (1L << 30)

/* Rounds of defers per loop iteration. A defer that keeps itself enabled
 * would otherwise spin here forever; after these rounds the timer wakes
 * the loop right away so the rest get their turn after a poll. */
#define DEFER_ROUNDS 16

struct pulseloop {
    pa_mainloop_api api;        /* first: api.userdata points back here */
    struct loop *loop;
    struct pa_io_event *ios;
    struct pa_time_event *times;
    struct pa_defer_event *defers;
    struct loop_timer *timer;   /* the earliest time event (or a defer kick) */
    unsigned time_pass, defer_pass;
    bool defer_busy;            /* defers still enabled after DEFER_ROUNDS */
};

struct pa_io_event {
    struct pulseloop *pl;
    struct pa_io_event *next;
    int fd;
    pa_io_event_cb_t cb;
    pa_io_event_destroy_cb_t destroy;
    void *userdata;
};

struct pa_time_event {
    struct pulseloop *pl;
    struct pa_time_event *next;
    bool enabled;
    unsigned pass;              /* fires at most once per timer wakeup */
    uint64_t due;               /* CLOCK_MONOTONIC, microseconds */
    struct timeval tv;          /* as libpulse gave it, passed back to cb */
    pa_time_event_cb_t cb;
    pa_time_event_destroy_cb_t destroy;
    void *userdata;
};

struct pa_defer_event {
    struct pulseloop *pl;
    struct pa_defer_event *next;
    bool enabled;
    unsigned pass;              /* runs at most once per round */
    pa_defer_event_cb_t cb;
    pa_defer_event_destroy_cb_t destroy;
    void *userdata;
};

static uint64_t now_us(clockid_t clock)
{
    struct timespec ts;
    clock_gettime(clock, &ts);
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
}

/* ---------- fds ---------- */

static short to_poll(pa_io_event_flags_t f)
{
    return (short)((f & PA_IO_EVENT_INPUT ? POLLIN : 0) | (f & PA_IO_EVENT_OUTPUT ? POLLOUT : 0));
}

static pa_io_event_flags_t from_poll(short r)
{
    /* POLLNVAL counts as an error so libpulse drops the fd instead of
     * poll() returning at once forever. */
    return (r & POLLIN ? PA_IO_EVENT_INPUT : 0) | (r & POLLOUT ? PA_IO_EVENT_OUTPUT : 0) |
           (r & POLLHUP ? PA_IO_EVENT_HANGUP : 0) |
           (r & (POLLERR | POLLNVAL) ? PA_IO_EVENT_ERROR : 0);
}

static void io_ready(void *data, int fd, short revents)
{
    pa_io_event *e = data;
    e->cb(&e->pl->api, e, fd, from_poll(revents), e->userdata);
}

/* The loop knows fds by number; libpulse uses one io event per fd. */
static pa_io_event *io_new(pa_mainloop_api *a, int fd, pa_io_event_flags_t events,
                           pa_io_event_cb_t cb, void *userdata)
{
    struct pulseloop *pl = a->userdata;
    pa_io_event *e = calloc(1, sizeof *e);
    if (!e)
        return NULL;
    *e = (pa_io_event){ .pl = pl, .next = pl->ios, .fd = fd, .cb = cb, .userdata = userdata };
    if (loop_add_fd(pl->loop, fd, to_poll(events), io_ready, e) < 0) {
        free(e);
        return NULL;
    }
    pl->ios = e;
    return e;
}

static void io_enable(pa_io_event *e, pa_io_event_flags_t events)
{
    loop_set_fd_events(e->pl->loop, e->fd, to_poll(events));
}

static void io_free(pa_io_event *e)
{
    struct pulseloop *pl = e->pl;
    for (pa_io_event **p = &pl->ios; *p; p = &(*p)->next)
        if (*p == e) {
            *p = e->next;
            break;
        }
    /* Off the loop first: the destroy callback may close the fd. During
     * dispatch the loop only marks it dead, so `e` isn't used again. */
    loop_remove_fd(pl->loop, e->fd);
    if (e->destroy)
        e->destroy(&pl->api, e, e->userdata);
    free(e);
}

static void io_set_destroy(pa_io_event *e, pa_io_event_destroy_cb_t cb)
{
    e->destroy = cb;
}

/* ---------- timers ---------- */

static void rearm(struct pulseloop *pl)
{
    if (pl->defer_busy) {
        loop_timer_arm(pl->timer, 1, 0);
        return;
    }
    bool any = false;
    uint64_t due = 0;
    for (pa_time_event *e = pl->times; e; e = e->next)
        if (e->enabled && (!any || e->due < due)) {
            due = e->due;
            any = true;
        }
    if (!any) {
        loop_timer_arm(pl->timer, 0, 0);
        return;
    }
    /* Rounded up, never early; at least 1 ms because 0 disarms. */
    uint64_t now = now_us(CLOCK_MONOTONIC);
    uint64_t ms = due > now ? (due - now + 999) / 1000 : 1;
    loop_timer_arm(pl->timer, ms ? ms : 1, 0);
}

/* libpulse's times are absolute. Wall-clock ones are turned into the
 * loop's monotonic clock once, when set (as libpulse's own loop does). */
static void set_time(pa_time_event *e, const struct timeval *tv)
{
    e->enabled = tv != NULL;
    if (tv) {
        e->tv = *tv;
        struct timeval t = *tv;
        bool rt = t.tv_usec & TIMEVAL_RTCLOCK;
        t.tv_usec &= ~TIMEVAL_RTCLOCK;
        uint64_t at = (uint64_t)t.tv_sec * 1000000u + (uint64_t)t.tv_usec;
        if (rt) {
            /* libpulse's rtclock is CLOCK_MONOTONIC on Linux. */
            e->due = at;
        } else {
            uint64_t wall = now_us(CLOCK_REALTIME), mono = now_us(CLOCK_MONOTONIC);
            e->due = at > wall ? mono + (at - wall) : mono;
        }
    }
    rearm(e->pl);
}

static void timer_fired(void *data)
{
    struct pulseloop *pl = data;
    pl->time_pass++;
    uint64_t now = now_us(CLOCK_MONOTONIC);
    /* Callbacks may free or add events, so look again from the start
     * after each one. */
    for (;;) {
        pa_time_event *e = pl->times;
        while (e && !(e->enabled && e->due <= now && e->pass != pl->time_pass))
            e = e->next;
        if (!e)
            break;
        e->enabled = false;
        e->pass = pl->time_pass;
        struct timeval tv = e->tv;
        e->cb(&pl->api, e, &tv, e->userdata);
    }
    rearm(pl);
}

static pa_time_event *time_new(pa_mainloop_api *a, const struct timeval *tv,
                               pa_time_event_cb_t cb, void *userdata)
{
    struct pulseloop *pl = a->userdata;
    pa_time_event *e = calloc(1, sizeof *e);
    if (!e)
        return NULL;
    *e = (pa_time_event){ .pl = pl, .next = pl->times, .pass = pl->time_pass - 1, .cb = cb,
                          .userdata = userdata };
    pl->times = e;
    set_time(e, tv);
    return e;
}

static void time_restart(pa_time_event *e, const struct timeval *tv)
{
    set_time(e, tv);
}

static void time_free(pa_time_event *e)
{
    struct pulseloop *pl = e->pl;
    for (pa_time_event **p = &pl->times; *p; p = &(*p)->next)
        if (*p == e) {
            *p = e->next;
            break;
        }
    if (e->destroy)
        e->destroy(&pl->api, e, e->userdata);
    free(e);
    rearm(pl);
}

static void time_set_destroy(pa_time_event *e, pa_time_event_destroy_cb_t cb)
{
    e->destroy = cb;
}

/* ---------- defers ---------- */

static bool any_defer(const struct pulseloop *pl)
{
    for (const pa_defer_event *e = pl->defers; e; e = e->next)
        if (e->enabled)
            return true;
    return false;
}

/* Before each poll: run enabled defers, again and again while running
 * them enables more (libpulse queues writes this way), each at most once
 * per round so one can't starve the others. */
static void run_defers(void *data)
{
    struct pulseloop *pl = data;
    bool was_busy = pl->defer_busy;
    for (int round = 0; round < DEFER_ROUNDS && any_defer(pl); round++) {
        pl->defer_pass++;
        for (;;) {
            pa_defer_event *e = pl->defers;
            while (e && !(e->enabled && e->pass != pl->defer_pass))
                e = e->next;
            if (!e)
                break;
            e->pass = pl->defer_pass;
            e->cb(&pl->api, e, e->userdata);
        }
    }
    pl->defer_busy = any_defer(pl);
    if (pl->defer_busy != was_busy)
        rearm(pl);
}

static pa_defer_event *defer_new(pa_mainloop_api *a, pa_defer_event_cb_t cb, void *userdata)
{
    struct pulseloop *pl = a->userdata;
    pa_defer_event *e = calloc(1, sizeof *e);
    if (!e)
        return NULL;
    /* New defers start enabled, as in libpulse's own loop. */
    *e = (pa_defer_event){ .pl = pl, .next = pl->defers, .enabled = true,
                           .pass = pl->defer_pass - 1, .cb = cb, .userdata = userdata };
    pl->defers = e;
    return e;
}

static void defer_enable(pa_defer_event *e, int b)
{
    e->enabled = b != 0;
}

static void defer_free(pa_defer_event *e)
{
    struct pulseloop *pl = e->pl;
    for (pa_defer_event **p = &pl->defers; *p; p = &(*p)->next)
        if (*p == e) {
            *p = e->next;
            break;
        }
    if (e->destroy)
        e->destroy(&pl->api, e, e->userdata);
    free(e);
}

static void defer_set_destroy(pa_defer_event *e, pa_defer_event_destroy_cb_t cb)
{
    e->destroy = cb;
}

/* libpulse never calls this for a context; deckwm's loop is not
 * libpulse's to stop. */
static void quit(pa_mainloop_api *a, int retval)
{
    log_debug("pulseloop: quit(%d) ignored", retval);
}

pa_mainloop_api *pulseloop_new(struct loop *loop)
{
    struct pulseloop *pl = calloc(1, sizeof *pl);
    if (!pl)
        return NULL;
    pl->loop = loop;
    pl->api = (pa_mainloop_api){
        .userdata = pl,
        .io_new = io_new, .io_enable = io_enable, .io_free = io_free,
        .io_set_destroy = io_set_destroy,
        .time_new = time_new, .time_restart = time_restart, .time_free = time_free,
        .time_set_destroy = time_set_destroy,
        .defer_new = defer_new, .defer_enable = defer_enable, .defer_free = defer_free,
        .defer_set_destroy = defer_set_destroy,
        .quit = quit,
    };
    pl->timer = loop_timer_create(loop, timer_fired, pl);
    if (!pl->timer || loop_add_prepare(loop, run_defers, pl) < 0) {
        loop_timer_destroy(pl->timer);
        free(pl);
        return NULL;
    }
    return &pl->api;
}

void pulseloop_free(pa_mainloop_api *api)
{
    if (!api)
        return;
    struct pulseloop *pl = api->userdata;
    while (pl->ios)
        io_free(pl->ios);
    while (pl->times)
        time_free(pl->times);
    while (pl->defers)
        defer_free(pl->defers);
    loop_remove_prepare(pl->loop, run_defers, pl);
    loop_timer_destroy(pl->timer);
    free(pl);
}
