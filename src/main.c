#include "config.h"
#include "deck.h"
#include "ipc.h"
#include "log.h"
#include "loop.h"
#include "query.h"
#include "restart.h"
#include "wm.h"

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/signalfd.h>
#include <sys/wait.h>
#include <unistd.h>

static int signal_fd = -1;

static void usage(FILE *out)
{
    fputs("usage: deckwm [-c CONFIG] [--check-config] [--debug] [--version]\n"
          "  -c, --config FILE  use FILE instead of ~/.config/deckwm/config\n"
          "  --check-config     parse the config, print problems, and exit\n"
          "  --debug            verbose logging\n", out);
}

static void on_signal(void *data, int fd, short revents)
{
    struct signalfd_siginfo si;
    while (read(fd, &si, sizeof si) == (ssize_t)sizeof si) {
        if (si.ssi_signo == SIGCHLD) {
            while (waitpid(-1, NULL, WNOHANG) > 0)
                ;
            continue;
        }
        log_info("received signal %u, exiting", si.ssi_signo);
        loop_quit(wm.loop, 0);
    }
}

/* Block the signals we handle so they arrive through signalfd instead of
 * interrupting the event loop at arbitrary points. */
static int setup_signals(void)
{
    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGTERM);
    sigaddset(&mask, SIGINT);
    sigaddset(&mask, SIGHUP);
    sigaddset(&mask, SIGCHLD);
    if (sigprocmask(SIG_BLOCK, &mask, NULL) < 0)
        return -1;
    signal_fd = signalfd(-1, &mask, SFD_CLOEXEC | SFD_NONBLOCK);
    if (signal_fd < 0)
        return -1;
    return loop_add_fd(wm.loop, signal_fd, POLLIN, on_signal, NULL);
}

static int check_config(const char *path)
{
    struct config *cfg = wm_load_config(path);
    if (!cfg)
        return EXIT_FAILURE;
    for (size_t i = 0; i < cfg->nerrors; i++)
        printf("%s:%d: %s\n", cfg->errors[i].file, cfg->errors[i].line,
               cfg->errors[i].msg);
    int rc = cfg->nerrors ? EXIT_FAILURE : EXIT_SUCCESS;
    if (!cfg->nerrors)
        printf("config ok :: %dx%d grid, %zu binds\n", cfg->grid_cols,
               cfg->grid_rows, cfg->nbindings);
    config_free(cfg);
    return rc;
}

int main(int argc, char **argv)
{
    const char *config_path = NULL;
    int restore_fd = -1;
    restart_set_argv(argc, argv);
    bool check = false;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--version")) {
            printf("deckwm %s\n", DECKWM_VERSION);
            return EXIT_SUCCESS;
        } else if (!strcmp(argv[i], "--debug")) {
            log_set_level(LOG_DEBUG);
        } else if ((!strcmp(argv[i], "-c") || !strcmp(argv[i], "--config")) &&
                   i + 1 < argc) {
            config_path = argv[++i];
        } else if (!strcmp(argv[i], "--check-config")) {
            check = true;
        } else if (!strcmp(argv[i], "--restore-fd") && i + 1 < argc) {
            restore_fd = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
            usage(stdout);
            return EXIT_SUCCESS;
        } else {
            usage(stderr);
            return EXIT_FAILURE;
        }
    }
    if (check) {
        log_set_level(LOG_ERROR);
        return check_config(config_path);
    }

    if (wm_init(NULL, config_path, restore_fd) < 0) {
        wm_fini();
        return EXIT_FAILURE;
    }
    if (setup_signals() < 0) {
        log_error("signal setup: %s", strerror(errno));
        wm_fini();
        return EXIT_FAILURE;
    }
    ipc_set_gone_hook(deck_ipc_gone);
    if (ipc_init(wm.loop, getenv("DISPLAY"), query_handle_ipc) < 0) {
        wm_fini();
        return EXIT_FAILURE;
    }

    log_info("started on display %s", getenv("DISPLAY"));
    /* After a restart only exec_always lines run again, as in i3. */
    wm_run_autostart(restore_fd >= 0);
    int status = loop_run(wm.loop);

    ipc_fini();
    close(signal_fd);
    wm_fini();
    return status;
}
