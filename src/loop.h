/* poll(2)-based event loop with fd sources, timerfd timers and
 * prepare hooks that run before every poll. */
#ifndef DECKWM_LOOP_H
#define DECKWM_LOOP_H

#include <stdbool.h>
#include <stdint.h>

struct loop;
struct loop_timer;

typedef void (*loop_fd_cb)(void *data, int fd, short revents);
typedef void (*loop_timer_cb)(void *data);
typedef void (*loop_prepare_cb)(void *data);

struct loop *loop_create(void);
void loop_destroy(struct loop *loop);

int loop_add_fd(struct loop *loop, int fd, short events, loop_fd_cb cb, void *data);
void loop_remove_fd(struct loop *loop, int fd);
/* Change the poll events of a registered fd (e.g. add POLLOUT). */
void loop_set_fd_events(struct loop *loop, int fd, short events);

/* Prepare hooks run right before each poll() call, in registration order. */
int loop_add_prepare(struct loop *loop, loop_prepare_cb cb, void *data);
/* Not from inside a prepare hook. */
void loop_remove_prepare(struct loop *loop, loop_prepare_cb cb, void *data);

struct loop_timer *loop_timer_create(struct loop *loop, loop_timer_cb cb, void *data);
/* Fire after `ms`, then every `interval_ms` (0 = one-shot). ms == 0 disarms. */
void loop_timer_arm(struct loop_timer *t, uint64_t ms, uint64_t interval_ms);
bool loop_timer_armed(const struct loop_timer *t);
/* A timer on the wall clock (CLOCK_REALTIME), for things shown as the
 * time of day. */
struct loop_timer *loop_timer_create_wall(struct loop *loop, loop_timer_cb cb, void *data);
/* Fire once when the wall clock reaches `sec` (seconds since the epoch),
 * or right away if the clock is set (NTP step, date -s), so whatever shows
 * the time can catch up. Wall timers only. */
void loop_timer_arm_wall(struct loop_timer *t, int64_t sec);
void loop_timer_destroy(struct loop_timer *t);

/* Run until loop_quit(). Returns the status passed to loop_quit(). */
int loop_run(struct loop *loop);
void loop_quit(struct loop *loop, int status);

/* Monotonic clock in milliseconds. */
uint64_t loop_now_ms(void);

#endif
