/* saver_deckwm: xsecurelock's screen saver module, drawn in deckwm's
 * theme. One runs per monitor. It shows a dim clock that moves a little
 * every minute so nothing burns into the panel, and no names or message
 * text. xsecurelock turns the panel off later and sends SIGTERM when it
 * is time to go.
 */
#include "lockhelper.h"

#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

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
        struct pollfd p = { xfd, POLLIN, 0 };
        poll(&p, 1, 1000);
    }
    lh_fini(&h);
    return 0;
}
