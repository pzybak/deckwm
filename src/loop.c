#include "loop.h"
#include "log.h"

#include <errno.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>

struct source {
    int fd;
    short events;
    loop_fd_cb cb;
    void *data;
    bool dead;
};

struct prepare {
    loop_prepare_cb cb;
    void *data;
};

struct loop {
    struct source *src;
    size_t nsrc, capsrc;
    struct pollfd *pfds;
    size_t cappfds;
    struct prepare *prep;
    size_t nprep;
    bool running;
    bool dispatching;
    int status;
};

struct loop_timer {
    struct loop *loop;
    int fd;
    bool armed;
    loop_timer_cb cb;
    void *data;
};

uint64_t loop_now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

struct loop *loop_create(void)
{
    return calloc(1, sizeof(struct loop));
}

void loop_destroy(struct loop *loop)
{
    if (!loop)
        return;
    free(loop->src);
    free(loop->pfds);
    free(loop->prep);
    free(loop);
}

int loop_add_fd(struct loop *loop, int fd, short events, loop_fd_cb cb, void *data)
{
    if (loop->nsrc == loop->capsrc) {
        size_t cap = loop->capsrc ? loop->capsrc * 2 : 16;
        struct source *s = realloc(loop->src, cap * sizeof *s);
        if (!s)
            return -1;
        loop->src = s;
        loop->capsrc = cap;
    }
    loop->src[loop->nsrc++] = (struct source){
        .fd = fd, .events = events, .cb = cb, .data = data,
    };
    return 0;
}

static void compact(struct loop *loop)
{
    size_t j = 0;
    for (size_t i = 0; i < loop->nsrc; i++)
        if (!loop->src[i].dead)
            loop->src[j++] = loop->src[i];
    loop->nsrc = j;
}

void loop_remove_fd(struct loop *loop, int fd)
{
    for (size_t i = 0; i < loop->nsrc; i++)
        if (loop->src[i].fd == fd)
            loop->src[i].dead = true;
    if (!loop->dispatching)
        compact(loop);
}

void loop_set_fd_events(struct loop *loop, int fd, short events)
{
    for (size_t i = 0; i < loop->nsrc; i++)
        if (loop->src[i].fd == fd && !loop->src[i].dead)
            loop->src[i].events = events;
}

int loop_add_prepare(struct loop *loop, loop_prepare_cb cb, void *data)
{
    struct prepare *p = realloc(loop->prep, (loop->nprep + 1) * sizeof *p);
    if (!p)
        return -1;
    loop->prep = p;
    loop->prep[loop->nprep++] = (struct prepare){ cb, data };
    return 0;
}

void loop_remove_prepare(struct loop *loop, loop_prepare_cb cb, void *data)
{
    for (size_t i = 0; i < loop->nprep; i++)
        if (loop->prep[i].cb == cb && loop->prep[i].data == data) {
            memmove(&loop->prep[i], &loop->prep[i + 1],
                    (loop->nprep - i - 1) * sizeof *loop->prep);
            loop->nprep--;
            return;
        }
}

static void timer_ready(void *data, int fd, short revents)
{
    struct loop_timer *t = data;
    uint64_t expirations;
    if (read(fd, &expirations, sizeof expirations) != (ssize_t)sizeof expirations) {
        /* A wall timer whose clock was set: tell the owner, who re-arms. */
        if (errno == ECANCELED) {
            t->armed = false;
            t->cb(t->data);
        }
        return;
    }
    struct itimerspec cur;
    if (timerfd_gettime(fd, &cur) == 0 &&
        cur.it_value.tv_sec == 0 && cur.it_value.tv_nsec == 0)
        t->armed = false;
    t->cb(t->data);
}

static struct loop_timer *timer_create_on(struct loop *loop, clockid_t clock, loop_timer_cb cb,
                                          void *data)
{
    struct loop_timer *t = calloc(1, sizeof *t);
    if (!t)
        return NULL;
    t->fd = timerfd_create(clock, TFD_CLOEXEC | TFD_NONBLOCK);
    if (t->fd < 0) {
        free(t);
        return NULL;
    }
    t->loop = loop;
    t->cb = cb;
    t->data = data;
    if (loop_add_fd(loop, t->fd, POLLIN, timer_ready, t) < 0) {
        close(t->fd);
        free(t);
        return NULL;
    }
    return t;
}

struct loop_timer *loop_timer_create(struct loop *loop, loop_timer_cb cb, void *data)
{
    return timer_create_on(loop, CLOCK_MONOTONIC, cb, data);
}

struct loop_timer *loop_timer_create_wall(struct loop *loop, loop_timer_cb cb, void *data)
{
    return timer_create_on(loop, CLOCK_REALTIME, cb, data);
}

void loop_timer_arm_wall(struct loop_timer *t, int64_t sec)
{
    struct itimerspec its = { .it_value = { .tv_sec = (time_t)sec } };
    t->armed = timerfd_settime(t->fd, TFD_TIMER_ABSTIME | TFD_TIMER_CANCEL_ON_SET, &its,
                               NULL) == 0;
    if (!t->armed)
        log_warn("wall-clock timer: %s", strerror(errno));
}

static struct timespec ms_to_ts(uint64_t ms)
{
    return (struct timespec){
        .tv_sec = (time_t)(ms / 1000),
        .tv_nsec = (long)(ms % 1000) * 1000000L,
    };
}

void loop_timer_arm(struct loop_timer *t, uint64_t ms, uint64_t interval_ms)
{
    struct itimerspec its = {
        .it_value = ms_to_ts(ms),
        .it_interval = ms ? ms_to_ts(interval_ms) : ms_to_ts(0),
    };
    timerfd_settime(t->fd, 0, &its, NULL);
    t->armed = ms != 0;
}

bool loop_timer_armed(const struct loop_timer *t)
{
    return t->armed;
}

void loop_timer_destroy(struct loop_timer *t)
{
    if (!t)
        return;
    loop_remove_fd(t->loop, t->fd);
    close(t->fd);
    free(t);
}

void loop_quit(struct loop *loop, int status)
{
    loop->running = false;
    loop->status = status;
}

int loop_run(struct loop *loop)
{
    loop->running = true;
    loop->status = 0;
    while (loop->running) {
        for (size_t i = 0; i < loop->nprep && loop->running; i++)
            loop->prep[i].cb(loop->prep[i].data);
        if (!loop->running)
            break;

        if (loop->cappfds < loop->nsrc) {
            struct pollfd *p = realloc(loop->pfds, loop->nsrc * sizeof *p);
            if (!p) {
                log_error("out of memory in event loop");
                return 1;
            }
            loop->pfds = p;
            loop->cappfds = loop->nsrc;
        }
        size_t n = loop->nsrc;
        for (size_t i = 0; i < n; i++)
            loop->pfds[i] = (struct pollfd){
                .fd = loop->src[i].fd, .events = loop->src[i].events,
            };

        if (poll(loop->pfds, n, -1) < 0) {
            if (errno == EINTR)
                continue;
            log_error("poll: %s", strerror(errno));
            return 1;
        }

        /* Sources added during dispatch are appended past n and are not
         * looked at until the next iteration; removed ones are only marked
         * dead, so indexes stay valid. */
        loop->dispatching = true;
        for (size_t i = 0; i < n && loop->running; i++) {
            if (!loop->pfds[i].revents || loop->src[i].dead)
                continue;
            struct source s = loop->src[i];
            s.cb(s.data, s.fd, loop->pfds[i].revents);
        }
        loop->dispatching = false;
        compact(loop);
    }
    return loop->status;
}
