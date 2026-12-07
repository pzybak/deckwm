/* auth_deckwm: xsecurelock's authentication module, drawn in deckwm's
 * theme. xsecurelock grabs the keyboard and sends us what is typed on
 * stdin; we show the prompt and pass the password to the authproto
 * module (PAM), whose exit status decides. Any failure here, including a
 * crash, leaves the screen locked.
 *
 * Keys: Enter sends, Backspace deletes, Ctrl+U / Ctrl+A clear, Ctrl+S
 * switches keyboard layout, Esc goes back to the idle screen. After 30 s
 * without a key we go back to the idle screen too.
 */
#include "lockhelper.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <locale.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/random.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define IDLE_MS 30000
#define PW_MAX 256

static char pw[PW_MAX];
static size_t pwlen;

static uint64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

static void wipe(void)
{
    explicit_bzero(pw, sizeof pw);
    pwlen = 0;
}

/* ---------- authproto packets ---------- */

static bool write_all(int fd, const char *s, size_t n)
{
    while (n) {
        ssize_t w = write(fd, s, n);
        if (w < 0 && errno == EINTR)
            continue;
        if (w <= 0)
            return false;
        s += w;
        n -= (size_t)w;
    }
    return true;
}

static bool send_packet(int fd, char type, const char *msg, size_t len)
{
    char head[24];
    int n = snprintf(head, sizeof head, "%c %zu\n", type, len);
    return write_all(fd, head, (size_t)n) && write_all(fd, msg, len) && write_all(fd, "\n", 1);
}

static bool read_byte(int fd, char *c)
{
    for (;;) {
        ssize_t r = read(fd, c, 1);
        if (r == 1)
            return true;
        if (r < 0 && errno == EINTR)
            continue;
        return false;
    }
}

/* One packet: type, then the message (malloc'd) in *msg. 0 on EOF. */
static char read_packet(int fd, char **msg)
{
    char type, c;
    *msg = NULL;
    if (!read_byte(fd, &type) || !read_byte(fd, &c) || c != ' ')
        return 0;
    size_t len = 0;
    for (;;) {
        if (!read_byte(fd, &c))
            return 0;
        if (c == '\n')
            break;
        if (c < '0' || c > '9' || len > 0xffff)
            return 0;
        len = len * 10 + (size_t)(c - '0');
    }
    *msg = malloc(len + 1);
    if (!*msg)
        return 0;
    for (size_t i = 0; i < len; i++)
        if (!read_byte(fd, &(*msg)[i])) {
            free(*msg);
            *msg = NULL;
            return 0;
        }
    (*msg)[len] = '\0';
    if (!read_byte(fd, &c) || c != '\n') {
        free(*msg);
        *msg = NULL;
        return 0;
    }
    return type;
}

static const char *authproto_path(void)
{
    const char *p = getenv("XSECURELOCK_AUTHPROTO");
    static char buf[512];
    static const char *const dirs[] = { "/usr/lib/xsecurelock", "/usr/libexec/xsecurelock",
                                        "/usr/local/libexec/xsecurelock",
                                        "/usr/local/lib/xsecurelock" };
    if (p && *p && p[0] == '/')
        return p;
    const char *name = p && *p ? p : "authproto_pam";
    for (size_t i = 0; i < sizeof dirs / sizeof *dirs; i++) {
        snprintf(buf, sizeof buf, "%s/%s", dirs[i], name);
        if (access(buf, X_OK) == 0)
            return buf;
    }
    return NULL;
}

static pid_t start_authproto(int *to, int *from)
{
    const char *path = authproto_path();
    int in[2], out[2];
    if (!path || pipe(in) < 0 || pipe(out) < 0)
        return -1;
    pid_t pid = fork();
    if (pid == 0) {
        dup2(in[0], 0);
        dup2(out[1], 1);
        close(in[0]);
        close(in[1]);
        close(out[0]);
        close(out[1]);
        execl(path, path, (char *)NULL);
        _exit(127);
    }
    close(in[0]);
    close(out[1]);
    *to = in[1];
    *from = out[0];
    return pid;
}

/* ---------- the screen ---------- */

struct ui {
    struct lh h;
    struct lock_state st;
    struct lock_view v;
    char user[64], host[64], layout[16], status[128], label[64], message[160];
};

static void debug_dump(const struct ui *u)
{
    const char *path = getenv("DECKWM_LOCK_DEBUG");
    if (!path || !*path)
        return;
    FILE *f = fopen(path, "w");
    if (!f)
        return;
    fprintf(f, "prompt %d\nempty %d\nbusy %d\ncaps %d\nfailures %d\nlayout %s\nmessage %s\n"
               "error %d\ncells %u\n",
            u->v.prompt, u->v.empty, u->v.busy, u->v.caps, u->v.failures, u->layout,
            u->message, u->v.error, u->v.cells);
    fclose(f);
}

static void redraw(struct ui *u)
{
    u->v.now = (long)time(NULL);
    u->v.caps = lh_caps(&u->h);
    lh_layout(&u->h, u->layout, sizeof u->layout);
    u->v.empty = pwlen == 0;
    u->v.failures = u->st.failures;
    u->v.last_failure = u->st.last_failure;
    u->v.message = u->message[0] ? u->message : NULL;
    lh_draw(&u->h, &u->v);
    debug_dump(u);
}

static void bump_cells(struct ui *u)
{
    uint32_t r = 0;
    if (getrandom(&r, sizeof r, 0) != sizeof r)
        r = (uint32_t)now_ms() * 2654435761u;
    u->v.cells = lock_cells_next(u->v.cells, r | 1);
}

/* A wrong password: say so, push the box sideways a few times. */
static void fail_feedback(struct ui *u)
{
    snprintf(u->message, sizeof u->message, "wrong password");
    u->v.error = true;
    u->v.busy = false;
    static const int shake[] = { 10, -10, 7, -7, 4, -4, 0 };
    bool motion = u->h.cfg->effects && u->h.cfg->animation_ms > 0;
    for (size_t i = 0; motion && i < sizeof shake / sizeof *shake; i++) {
        u->v.shake = shake[i] * (int)(u->h.dpi / 96.0 + 0.5);
        redraw(u);
        usleep(35000);
    }
    u->v.shake = 0;
    redraw(u);
    usleep(1200000);
}

int main(int argc, char **argv)
{
    setlocale(LC_CTYPE, "");
    signal(SIGPIPE, SIG_IGN);
    mlock(pw, sizeof pw);
    struct ui u = { 0 };
    if (!lh_init(&u.h, true))
        return 1;
    lock_state_read(&u.st);
    const char *user = getenv("USER");
    snprintf(u.user, sizeof u.user, "%s", user && *user ? user : "user");
    gethostname(u.host, sizeof u.host - 1);
    lh_status(u.status, sizeof u.status, u.h.theme, u.st.missed);
    snprintf(u.label, sizeof u.label, "password");
    u.v = (struct lock_view){ .prompt = true, .user = u.user, .host = u.host,
                              .since = u.st.since ? u.st.since : (long)time(NULL),
                              .status = u.status, .layout = u.layout, .label = u.label };
    int to = -1, from = -1;
    pid_t proto = start_authproto(&to, &from);
    if (proto < 0) {
        snprintf(u.message, sizeof u.message, "no authproto module (xsecurelock?)");
        u.v.error = true;
        redraw(&u);
        sleep(3);
        lh_fini(&u.h);
        return 1;
    }
    bool prompting = false, sent = false, done = false;
    int rc = 1;
    uint64_t last_key = now_ms();
    redraw(&u);
    int xfd = xcb_get_file_descriptor(u.h.conn);
    while (!done) {
        struct pollfd p[3] = { { 0, POLLIN, 0 }, { from, POLLIN, 0 }, { xfd, POLLIN, 0 } };
        uint64_t now = now_ms();
        if (now - last_key >= IDLE_MS)
            break;
        /* Wake for the idle limit, Caps Lock changes and the clock. */
        int timeout = 300;
        if (poll(p, 3, timeout) < 0 && errno != EINTR)
            break;
        xcb_generic_event_t *ev;
        bool expose = false;
        while ((ev = xcb_poll_for_event(u.h.conn))) {
            expose = expose || (ev->response_type & 0x7f) == XCB_EXPOSE;
            free(ev);
        }
        if (xcb_connection_has_error(u.h.conn))
            break;
        if (p[1].revents & (POLLIN | POLLHUP)) {
            char *msg = NULL;
            char type = read_packet(from, &msg);
            if (!type) {
                /* The module finished: its status decides. */
                int status = 1;
                waitpid(proto, &status, 0);
                proto = -1;
                if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
                    rc = 0;
                } else if (sent) {
                    lock_state_read(&u.st);
                    u.st.failures++;
                    u.st.last_failure = (long)time(NULL);
                    lock_state_write(&u.st);
                    fail_feedback(&u);
                }
                done = true;
                free(msg);
                break;
            }
            switch (type) {
            case 'P':
            case 'U':
                /* "Password: " -> "password" */
                snprintf(u.label, sizeof u.label, "%s", msg);
                for (char *q = u.label; *q; q++)
                    if (*q >= 'A' && *q <= 'Z')
                        *q = (char)(*q + 32);
                u.label[strcspn(u.label, ":")] = '\0';
                prompting = true;
                u.v.busy = false;
                break;
            case 'i':
                snprintf(u.message, sizeof u.message, "%s", msg);
                u.v.error = false;
                break;
            case 'e':
                snprintf(u.message, sizeof u.message, "%s", msg);
                u.v.error = true;
                break;
            default:
                break;
            }
            if (msg)
                explicit_bzero(msg, strlen(msg));
            free(msg);
            redraw(&u);
        }
        if (p[0].revents & (POLLIN | POLLHUP)) {
            char buf[64];
            ssize_t n = read(0, buf, sizeof buf);
            if (n <= 0)
                break;
            last_key = now_ms();
            for (ssize_t i = 0; i < n && !done; i++) {
                unsigned char c = (unsigned char)buf[i];
                if (c == '\033') {
                    done = true;
                } else if (c == '\r' || c == '\n') {
                    if (prompting && !u.v.busy) {
                        send_packet(to, 'p', pw, pwlen);
                        wipe();
                        sent = true;
                        u.v.busy = true;
                        u.message[0] = '\0';
                        u.v.error = false;
                    }
                } else if (c == '\b' || c == 0x7f) {
                    while (pwlen > 0 && ((unsigned char)pw[pwlen - 1] & 0xc0) == 0x80)
                        pw[--pwlen] = 0;
                    if (pwlen > 0)
                        pw[--pwlen] = 0;
                    bump_cells(&u);
                } else if (c == 0x15 || c == 0x01) {
                    wipe();
                } else if (c == 0x13) {
                    lh_next_layout(&u.h);
                } else if (c >= 0x20 && !u.v.busy) {
                    if (pwlen < PW_MAX - 1) {
                        pw[pwlen++] = (char)c;
                        /* Change the pattern once per character, not per byte. */
                        if ((c & 0xc0) != 0x80)
                            bump_cells(&u);
                    }
                }
            }
            explicit_bzero(buf, sizeof buf);
            /* Typing clears a passing message; an error stays until the
             * next try. */
            if (!done && !u.v.error)
                u.message[0] = '\0';
            redraw(&u);
        } else {
            /* Otherwise only when something on screen changed: exposure,
             * Caps Lock (it types nothing, so we look), the minute. */
            long minute = (long)time(NULL) / 60;
            if (expose || lh_caps(&u.h) != u.v.caps || minute != u.v.now / 60)
                redraw(&u);
        }
    }
    wipe();
    if (proto > 0) {
        if (to >= 0)
            send_packet(to, 'x', "", 0);
        kill(proto, SIGTERM);
        waitpid(proto, NULL, 0);
    }
    lh_fini(&u.h);
    (void)argc;
    (void)argv;
    return rc;
}
