/* saver_deckwm: xsecurelock's screen saver module, drawn in deckwm's
 * theme. One runs per monitor. It shows a dim clock that moves a little
 * every minute so nothing burns into the panel, and no names or message
 * text. xsecurelock turns the panel off later and sends SIGTERM when it
 * is time to go.
 */
#include "lockhelper.h"

#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>

static volatile sig_atomic_t stop;

static void on_term(int sig)
{
    (void)sig;
    stop = 1;
}

int main(void)
{
    struct sigaction sa = { .sa_handler = on_term };
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    signal(SIGUSR1, SIG_IGN);
    struct lh h;
    if (!lh_init(&h, false))
        return 1;
    struct lock_state st;
    lock_state_read(&st);
    char status[128];
    lh_status(status, sizeof status, h.theme, st.missed);
    struct lock_view v = { .prompt = false, .status = status };
    long last_minute = -1;
    int xfd = xcb_get_file_descriptor(h.conn);
    /* Wake at each minute boundary of the wall clock, not every second.
     * An absolute CLOCK_REALTIME timer also fires right after a resume
     * from sleep, and is cancelled when the clock is set. */
    int tfd = timerfd_create(CLOCK_REALTIME, TFD_CLOEXEC | TFD_NONBLOCK);
    /* SIGTERM only gets through inside ppoll, so it can't slip in between
     * checking `stop` and going to sleep. */
    sigset_t block, wait_mask;
    sigemptyset(&block);
    sigaddset(&block, SIGTERM);
    sigaddset(&block, SIGINT);
    sigprocmask(SIG_BLOCK, &block, &wait_mask);
    sigdelset(&wait_mask, SIGTERM);
    sigdelset(&wait_mask, SIGINT);
    while (!stop) {
        long now = (long)time(NULL);
        bool expose = false;
        xcb_generic_event_t *ev;
        while ((ev = xcb_poll_for_event(h.conn))) {
            expose = expose || (ev->response_type & 0x7f) == XCB_EXPOSE;
            free(ev);
        }
        if (xcb_connection_has_error(h.conn))
            break;
        if (now / 60 != last_minute || expose) {
            if (now / 60 != last_minute) {
                /* A step of up to 3% of the monitor each minute. */
                int span_x = h.w * 3 / 100 + 1, span_y = h.h * 3 / 100 + 1;
                unsigned r = (unsigned)(now / 60) * 2654435761u;
                v.drift_x = (int)(r % (unsigned)(2 * span_x)) - span_x;
                v.drift_y = (int)((r >> 16) % (unsigned)(2 * span_y)) - span_y;
                lock_state_read(&st);
                lh_status(status, sizeof status, h.theme, st.missed);
                last_minute = now / 60;
            }
            v.now = now;
            lh_draw(&h, &v);
        }
        struct pollfd p[2] = { { xfd, POLLIN, 0 }, { tfd, POLLIN, 0 } };
        struct timespec second = { 1, 0 }, *timeout = &second;
        if (tfd >= 0) {
            struct itimerspec next = { 0 };
            next.it_value.tv_sec = (now / 60 + 1) * 60;
            if (timerfd_settime(tfd, TFD_TIMER_ABSTIME | TFD_TIMER_CANCEL_ON_SET, &next,
                                NULL) == 0)
                timeout = NULL;
        }
        /* Without the timer, look at the clock every second as before. */
        ppoll(p, tfd >= 0 ? 2 : 1, timeout, &wait_mask);
        if (tfd >= 0 && (p[1].revents & POLLIN)) {
            /* Expired, or ECANCELED because the clock was set. */
            uint64_t n;
            if (read(tfd, &n, sizeof n) < 0)
                last_minute = -1;
        }
    }
    if (tfd >= 0)
        close(tfd);
    lh_fini(&h);
    return 0;
}
