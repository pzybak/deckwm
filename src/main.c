#include "log.h"

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/signalfd.h>
#include <unistd.h>
#include <xcb/xcb.h>

static void usage(FILE *out)
{
    fputs("usage: deckwm [--version] [--debug]\n", out);
}

/* Block the signals we handle so they arrive through signalfd instead of
 * interrupting the event loop at arbitrary points. */
static int setup_signalfd(void)
{
    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGTERM);
    sigaddset(&mask, SIGINT);
    sigaddset(&mask, SIGHUP);
    sigaddset(&mask, SIGCHLD);
    if (sigprocmask(SIG_BLOCK, &mask, NULL) < 0)
        return -1;
    return signalfd(-1, &mask, SFD_CLOEXEC | SFD_NONBLOCK);
}

int main(int argc, char **argv)
{
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--version")) {
            printf("deckwm %s\n", DECKWM_VERSION);
            return EXIT_SUCCESS;
        } else if (!strcmp(argv[i], "--debug")) {
            log_set_level(LOG_DEBUG);
        } else if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
            usage(stdout);
            return EXIT_SUCCESS;
        } else {
            usage(stderr);
            return EXIT_FAILURE;
        }
    }

    xcb_connection_t *conn = xcb_connect(NULL, NULL);
    if (xcb_connection_has_error(conn)) {
        log_error("cannot connect to X display %s",
                  getenv("DISPLAY") ? getenv("DISPLAY") : "(unset)");
        xcb_disconnect(conn);
        return EXIT_FAILURE;
    }

    int sfd = setup_signalfd();
    if (sfd < 0) {
        log_error("signalfd: %s", strerror(errno));
        xcb_disconnect(conn);
        return EXIT_FAILURE;
    }

    log_info("started on display %s", getenv("DISPLAY"));

    struct pollfd fds[2] = {
        { .fd = xcb_get_file_descriptor(conn), .events = POLLIN },
        { .fd = sfd, .events = POLLIN },
    };
    bool running = true;
    int status = EXIT_SUCCESS;

    while (running) {
        if (poll(fds, 2, -1) < 0) {
            if (errno == EINTR)
                continue;
            log_error("poll: %s", strerror(errno));
            status = EXIT_FAILURE;
            break;
        }
        if (fds[1].revents & POLLIN) {
            struct signalfd_siginfo si;
            while (read(sfd, &si, sizeof si) == (ssize_t)sizeof si) {
                if (si.ssi_signo == SIGCHLD)
                    continue; /* child reaping arrives with exec support */
                log_info("received signal %u, exiting", si.ssi_signo);
                running = false;
            }
        }
        xcb_generic_event_t *ev;
        while ((ev = xcb_poll_for_event(conn)))
            free(ev);
        if (xcb_connection_has_error(conn)) {
            log_error("lost connection to X server");
            status = EXIT_FAILURE;
            running = false;
        }
    }

    close(sfd);
    xcb_disconnect(conn);
    return status;
}
