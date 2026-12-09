#include "spawn.h"
#include "log.h"

#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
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

const char *spawn_user_shell(void)
{
    const char *s = getenv("SHELL");
    if (s && s[0] == '/' && access(s, X_OK) == 0)
        return s;
    struct passwd *pw = getpwuid(getuid());
    if (pw && pw->pw_shell && pw->pw_shell[0] == '/' && access(pw->pw_shell, X_OK) == 0)
        return pw->pw_shell;
    return "/bin/sh";
}

pid_t spawn_user_shell_cmd(const char *cmd)
{
    const char *sh = spawn_user_shell();
    char *argv[] = { (char *)sh, "-c", (char *)cmd, NULL };
    pid_t pid = do_spawn(sh, argv, cmd);
    if (pid > 0)
        log_debug("exec [%d] %s -c %s", (int)pid, sh, cmd);
    return pid;
}

pid_t spawn_argv(char *const argv[])
{
    pid_t pid = do_spawn(argv[0], argv, argv[0]);
    if (pid > 0)
        log_debug("exec [%d] %s", (int)pid, argv[0]);
    return pid;
}

static pid_t parent_pid(pid_t pid)
{
    char path[64], buf[512];
    snprintf(path, sizeof path, "/proc/%d/stat", (int)pid);
    FILE *f = fopen(path, "r");
    if (!f)
        return 0;
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = '\0';
    /* The command name is in parentheses and may contain spaces. */
    char *p = strrchr(buf, ')');
    int ppid = 0;
    if (!p || sscanf(p + 1, " %*c %d", &ppid) != 1)
        return 0;
    return (pid_t)ppid;
}

bool spawn_descends_from(pid_t pid, pid_t ancestor)
{
    for (int depth = 0; pid > 1 && depth < 6; depth++) {
        if (pid == ancestor)
            return true;
        pid = parent_pid(pid);
    }
    return false;
}
