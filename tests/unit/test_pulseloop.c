/* pulseloop.c, the pa_mainloop_api on deckwm's loop, driven the way
 * libpulse drives it but without a sound server. */
#include "loop.h"
#include "pulseloop.h"
#include "test.h"

#include <sys/time.h>
#include <time.h>
#include <unistd.h>

static struct loop *loop;
static pa_mainloop_api *api;
static int destroyed;

static void setup(void)
{
    loop = loop_create();
    api = pulseloop_new(loop);
    destroyed = 0;
}

static void teardown(void)
{
    pulseloop_free(api);
    loop_destroy(loop);
}

/* Stops a test that would otherwise wait forever. */
static bool timed_out;
static void give_up(void *data)
{
    timed_out = true;
    loop_quit(loop, 1);
}

static struct loop_timer *guard(uint64_t ms)
{
    timed_out = false;
    struct loop_timer *t = loop_timer_create(loop, give_up, NULL);
    loop_timer_arm(t, ms, 0);
    return t;
}

static void stop(void *data)
{
    loop_quit(loop, 0);
}

static struct timeval wall_in(long ms)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    long usec = tv.tv_usec + ms * 1000;
    tv.tv_sec += usec / 1000000;
    tv.tv_usec = usec % 1000000;
    if (tv.tv_usec < 0) {
        tv.tv_sec--;
        tv.tv_usec += 1000000;
    }
    return tv;
}

/* ---------- fds ---------- */

static int io_calls;
static pa_io_event_flags_t io_flags;
static pa_io_event *other_io;

static void io_cb(pa_mainloop_api *a, pa_io_event *e, int fd, pa_io_event_flags_t f, void *u)
{
    io_calls++;
    io_flags = f;
    char c;
    if (f & PA_IO_EVENT_INPUT && read(fd, &c, 1) != 1)
        io_flags = 0;
    loop_quit(loop, 0);
}

static void io_destroy(pa_mainloop_api *a, pa_io_event *e, void *u)
{
    destroyed++;
}

TEST(io_events_follow_the_fd)
{
    setup();
    int p[2];
    CHECK(pipe(p) == 0);
    io_calls = 0;
    pa_io_event *e = api->io_new(api, p[0], PA_IO_EVENT_INPUT, io_cb, NULL);
    api->io_set_destroy(e, io_destroy);
    CHECK(write(p[1], "x", 1) == 1);
    struct loop_timer *g = guard(2000);
    loop_run(loop);
    CHECK(!timed_out);
    CHECK_EQ_INT(io_calls, 1);
    CHECK_EQ_INT(io_flags, PA_IO_EVENT_INPUT);
    /* With nothing asked for, a hangup still comes through. */
    api->io_enable(e, PA_IO_EVENT_NULL);
    close(p[1]);
    loop_run(loop);
    CHECK(!timed_out);
    CHECK_EQ_INT(io_calls, 2);
    CHECK(io_flags & PA_IO_EVENT_HANGUP);
    api->io_free(e);
    CHECK_EQ_INT(destroyed, 1);
    close(p[0]);
    loop_timer_destroy(g);
    teardown();
}

static void io_free_other(pa_mainloop_api *a, pa_io_event *e, int fd, pa_io_event_flags_t f,
                          void *u)
{
    io_calls++;
    if (other_io) {
        a->io_free(other_io);
        other_io = NULL;
    }
    loop_quit(loop, 0);
}

TEST(io_event_freed_during_dispatch_is_not_called)
{
    setup();
    int p[2], q[2];
    CHECK(pipe(p) == 0 && pipe(q) == 0);
    CHECK(write(p[1], "x", 1) == 1 && write(q[1], "x", 1) == 1);
    io_calls = 0;
    pa_io_event *a = api->io_new(api, p[0], PA_IO_EVENT_INPUT, io_free_other, NULL);
    pa_io_event *b = api->io_new(api, q[0], PA_IO_EVENT_INPUT, io_free_other, NULL);
    /* Whichever runs first frees the other. */
    other_io = b;
    api->io_set_destroy(b, io_destroy);
    struct loop_timer *g = guard(2000);
    loop_run(loop);
    CHECK_EQ_INT(io_calls, 1);
    CHECK_EQ_INT(destroyed, 1);
    api->io_free(a);
    close(p[0]);
    close(p[1]);
    close(q[0]);
    close(q[1]);
    loop_timer_destroy(g);
    teardown();
}

/* ---------- timers ---------- */

static int time_calls;
static struct timeval time_tv;
static uint64_t fired_at;

static void time_cb(pa_mainloop_api *a, pa_time_event *e, const struct timeval *tv, void *u)
{
    time_calls++;
    time_tv = *tv;
    fired_at = loop_now_ms();
    if (u)
        loop_quit(loop, 0);
}

static void time_destroy(pa_mainloop_api *a, pa_time_event *e, void *u)
{
    destroyed++;
}

TEST(wall_clock_timers_fire_on_time)
{
    setup();
    time_calls = 0;
    uint64_t start = loop_now_ms();
    struct timeval tv = wall_in(40);
    pa_time_event *e = api->time_new(api, &tv, time_cb, (void *)1);
    api->time_set_destroy(e, time_destroy);
    struct loop_timer *g = guard(2000);
    loop_run(loop);
    CHECK(!timed_out);
    CHECK_EQ_INT(time_calls, 1);
    CHECK(fired_at - start >= 39);
    CHECK(fired_at - start < 1000);
    /* The callback gets the time it was set for. */
    CHECK_EQ_INT(time_tv.tv_sec, tv.tv_sec);
    CHECK_EQ_INT(time_tv.tv_usec, tv.tv_usec);
    /* Restarted, it fires again; a time in the past fires right away. */
    tv = wall_in(-5000);
    api->time_restart(e, &tv);
    start = loop_now_ms();
    loop_run(loop);
    CHECK_EQ_INT(time_calls, 2);
    CHECK(fired_at - start < 100);
    api->time_free(e);
    CHECK_EQ_INT(destroyed, 1);
    loop_timer_destroy(g);
    teardown();
}

TEST(monotonic_marked_timers_fire_on_time)
{
    setup();
    time_calls = 0;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    uint64_t at = (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u + 30000u;
    struct timeval tv = { .tv_sec = (time_t)(at / 1000000u),
                          .tv_usec = (suseconds_t)(at % 1000000u) | (1L << 30) };
    uint64_t start = loop_now_ms();
    pa_time_event *e = api->time_new(api, &tv, time_cb, (void *)1);
    struct loop_timer *g = guard(2000);
    loop_run(loop);
    CHECK(!timed_out);
    CHECK_EQ_INT(time_calls, 1);
    CHECK(fired_at - start >= 29 && fired_at - start < 1000);
    api->time_free(e);
    loop_timer_destroy(g);
    teardown();
}

TEST(disabled_and_freed_timers_do_not_fire)
{
    setup();
    time_calls = 0;
    struct timeval soon = wall_in(10), later = wall_in(80);
    pa_time_event *off = api->time_new(api, &soon, time_cb, NULL);
    pa_time_event *gone = api->time_new(api, &soon, time_cb, NULL);
    api->time_set_destroy(gone, time_destroy);
    api->time_restart(off, NULL);
    api->time_free(gone);
    CHECK_EQ_INT(destroyed, 1);
    pa_time_event *last = api->time_new(api, &later, time_cb, (void *)1);
    struct loop_timer *g = guard(2000);
    loop_run(loop);
    CHECK(!timed_out);
    CHECK_EQ_INT(time_calls, 1);
    api->time_free(off);
    api->time_free(last);
    loop_timer_destroy(g);
    teardown();
}

static void time_free_self(pa_mainloop_api *a, pa_time_event *e, const struct timeval *tv,
                           void *u)
{
    time_calls++;
    a->time_free(e);
    loop_quit(loop, 0);
}

TEST(timer_frees_itself_in_its_callback)
{
    setup();
    time_calls = 0;
    struct timeval tv = wall_in(5);
    pa_time_event *e = api->time_new(api, &tv, time_free_self, NULL);
    api->time_set_destroy(e, time_destroy);
    struct loop_timer *g = guard(2000);
    loop_run(loop);
    CHECK(!timed_out);
    CHECK_EQ_INT(time_calls, 1);
    CHECK_EQ_INT(destroyed, 1);
    loop_timer_destroy(g);
    teardown();
}

/* ---------- defers ---------- */

static pa_defer_event *defer_a, *defer_b;
static int runs_a, runs_b, polls;

static void defer_chain_a(pa_mainloop_api *a, pa_defer_event *e, void *u)
{
    runs_a++;
    a->defer_enable(e, 0);
    a->defer_enable(defer_b, 1);
}

static void defer_chain_b(pa_mainloop_api *a, pa_defer_event *e, void *u)
{
    runs_b++;
    a->defer_enable(e, 0);
}

/* Registered after pulseloop's hook, so it sees what ran before the poll. */
static void count_poll(void *data)
{
    polls++;
    if (polls == 1)
        loop_quit(loop, 0);
}

TEST(defers_run_until_none_is_enabled)
{
    setup();
    runs_a = runs_b = polls = 0;
    defer_a = api->defer_new(api, defer_chain_a, NULL);
    defer_b = api->defer_new(api, defer_chain_b, NULL);
    api->defer_enable(defer_b, 0);
    loop_add_prepare(loop, count_poll, NULL);
    loop_run(loop);
    /* A enabled B; both ran before the first poll. */
    CHECK_EQ_INT(runs_a, 1);
    CHECK_EQ_INT(runs_b, 1);
    api->defer_free(defer_a);
    api->defer_free(defer_b);
    loop_remove_prepare(loop, count_poll, NULL);
    teardown();
}

static void defer_forever(pa_mainloop_api *a, pa_defer_event *e, void *u)
{
    (*(int *)u)++;
}

TEST(a_defer_left_enabled_neither_hangs_nor_starves)
{
    setup();
    runs_a = runs_b = 0;
    defer_a = api->defer_new(api, defer_forever, &runs_a);
    defer_b = api->defer_new(api, defer_forever, &runs_b);
    struct loop_timer *t = loop_timer_create(loop, stop, NULL);
    loop_timer_arm(t, 30, 0);
    struct loop_timer *g = guard(2000);
    loop_run(loop);
    CHECK(!timed_out);
    /* The loop kept going (more than one batch of rounds) and both ran. */
    CHECK(runs_a > 16);
    CHECK(runs_a - runs_b <= 1 && runs_b - runs_a <= 1);
    loop_timer_destroy(t);
    loop_timer_destroy(g);
    teardown();
}

static void defer_destroy(pa_mainloop_api *a, pa_defer_event *e, void *u)
{
    destroyed++;
}

static void defer_free_self(pa_mainloop_api *a, pa_defer_event *e, void *u)
{
    runs_a++;
    a->defer_free(e);
}

TEST(defer_frees_itself_and_leftovers_are_freed)
{
    setup();
    runs_a = 0;
    pa_defer_event *e = api->defer_new(api, defer_free_self, NULL);
    api->defer_set_destroy(e, defer_destroy);
    loop_add_prepare(loop, stop, NULL);
    loop_run(loop);
    loop_remove_prepare(loop, stop, NULL);
    CHECK_EQ_INT(runs_a, 1);
    CHECK_EQ_INT(destroyed, 1);
    /* What libpulse leaves behind is freed, destroy callbacks included. */
    int p[2];
    CHECK(pipe(p) == 0);
    struct timeval tv = wall_in(1000);
    api->io_set_destroy(api->io_new(api, p[0], PA_IO_EVENT_INPUT, io_cb, NULL), io_destroy);
    api->time_set_destroy(api->time_new(api, &tv, time_cb, NULL), time_destroy);
    api->defer_set_destroy(api->defer_new(api, defer_chain_b, NULL), defer_destroy);
    teardown();
    CHECK_EQ_INT(destroyed, 4);
    close(p[0]);
    close(p[1]);
}

int main(void)
{
    RUN(io_events_follow_the_fd);
    RUN(io_event_freed_during_dispatch_is_not_called);
    RUN(wall_clock_timers_fire_on_time);
    RUN(monotonic_marked_timers_fire_on_time);
    RUN(disabled_and_freed_timers_do_not_fire);
    RUN(timer_frees_itself_in_its_callback);
    RUN(defers_run_until_none_is_enabled);
    RUN(a_defer_left_enabled_neither_hangs_nor_starves);
    RUN(defer_frees_itself_and_leftovers_are_freed);
    return test_summary();
}
