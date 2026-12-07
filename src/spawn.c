#include "spawn.h"
#include "log.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static pid_t do_spawn(const char *path, char *const argv[], const char *what)
{
    pid_t pid = fork();
    if (pid < 0) {
        log_error("fork for %s: %s", what, strerror(errno));
        return -1;
    }
    if (pid > 0)
        return pid;

    /* Child: undo everything deckwm changed about its process state. */
    sigset_t none;
    sigemptyset(&none);
    sigprocmask(SIG_SETMASK, &none, NULL);
    for (int s = 1; s < NSIG; s++)
        signal(s, SIG_DFL);
    setsid();
    int devnull = open("/dev/null", O_RDONLY);
    if (devnull >= 0) {
        dup2(devnull, STDIN_FILENO);
        if (devnull != STDIN_FILENO)
            close(devnull);
    }
    execvp(path, argv);
    _exit(127);
}

pid_t spawn_shell(const char *cmd)
{
    char *argv[] = { "/bin/sh", "-c", (char *)cmd, NULL };
    pid_t pid = do_spawn("/bin/sh", argv, cmd);
    if (pid > 0)
        log_debug("exec [%d] %s", (int)pid, cmd);
    return pid;
}

pid_t spawn_argv(char *const argv[])
{
    pid_t pid = do_spawn(argv[0], argv, argv[0]);
    if (pid > 0)
        log_debug("exec [%d] %s", (int)pid, argv[0]);
    return pid;
}
