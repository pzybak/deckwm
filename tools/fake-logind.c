/* fake-logind: just enough of org.freedesktop.login1 on a test bus to
 * check deckwm's sleep and lock-session handling.
 *
 * Commands on stdin, one per line:
 *   sleep   emit PrepareForSleep(true); prints "released" once every
 *           delay inhibitor taken so far is closed (the lock is up)
 *   wake    emit PrepareForSleep(false)
 *   lock    emit Session.Lock
 *   hold    don't answer Inhibit calls yet (a slow logind)
 *   answer  answer the held Inhibit calls
 *   deny    refuse SetBrightness from now on (as polkit would outside the
 *           active session)
 * Prints "inhibit WHAT MODE", "lockedhint 0|1", "brightness SUBSYSTEM NAME
 * VALUE" (or "brightness denied") as deckwm calls in. SetBrightness writes
 * the value into $DECKWM_SYSROOT/sys/class/SUBSYSTEM/NAME/brightness, as
 * the kernel would.
 */
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <systemd/sd-bus.h>
#include <unistd.h>

#define NAME "org.freedesktop.login1"
#define MGR "/org/freedesktop/login1"
#define SESSION "/org/freedesktop/login1/session/test"

static int inhib[16];
static int ninhib;
static int waiting;
static int hold;
static int deny;
static sd_bus_message *held[8];
static int nheld;

static int reply_inhibit(sd_bus_message *m)
{
    int p[2];
    if (pipe(p) < 0)
        return -errno;
    if (ninhib < 16)
        inhib[ninhib++] = p[0];
    int rc = sd_bus_reply_method_return(m, "h", p[1]);
    close(p[1]);
    return rc;
}

static int m_session(sd_bus_message *m, void *ud, sd_bus_error *e)
{
    return sd_bus_reply_method_return(m, "o", SESSION);
}

static int m_inhibit(sd_bus_message *m, void *ud, sd_bus_error *e)
{
    const char *what, *who, *why, *mode;
    int rc = sd_bus_message_read(m, "ssss", &what, &who, &why, &mode);
    if (rc < 0)
        return rc;
    printf("inhibit %s %s\n", what, mode);
    fflush(stdout);
    if (hold && nheld < 8) {
        /* Answered later, on "answer". */
        held[nheld++] = sd_bus_message_ref(m);
        return 1;
    }
    return reply_inhibit(m);
}

static int m_hint(sd_bus_message *m, void *ud, sd_bus_error *e)
{
    int on;
    int rc = sd_bus_message_read(m, "b", &on);
    if (rc < 0)
        return rc;
    printf("lockedhint %d\n", on);
    fflush(stdout);
    return sd_bus_reply_method_return(m, "");
}

static int m_brightness(sd_bus_message *m, void *ud, sd_bus_error *e)
{
    const char *subsys, *name;
    uint32_t value;
    int rc = sd_bus_message_read(m, "ssu", &subsys, &name, &value);
    if (rc < 0)
        return rc;
    if (deny) {
        printf("brightness denied\n");
        fflush(stdout);
        return sd_bus_error_set(e, SD_BUS_ERROR_ACCESS_DENIED, "Not allowed (test)");
    }
    printf("brightness %s %s %u\n", subsys, name, value);
    fflush(stdout);
    if (strcmp(subsys, "backlight") || strchr(name, '/'))
        return sd_bus_error_set(e, SD_BUS_ERROR_INVALID_ARGS, "bad device");
    const char *root = getenv("DECKWM_SYSROOT");
    char path[1024];
    snprintf(path, sizeof path, "%s/sys/class/%s/%s/brightness", root ? root : "", subsys, name);
    FILE *f = fopen(path, "w");
    if (!f)
        return sd_bus_error_set_errno(e, errno);
    fprintf(f, "%u\n", value);
    fclose(f);
    return sd_bus_reply_method_return(m, "");
}

static const sd_bus_vtable mgr[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("GetSessionByPID", "u", "o", m_session, 0),
    SD_BUS_METHOD("GetSession", "s", "o", m_session, 0),
    SD_BUS_METHOD("Inhibit", "ssss", "h", m_inhibit, 0),
    SD_BUS_SIGNAL("PrepareForSleep", "b", 0),
    SD_BUS_VTABLE_END,
};

static const sd_bus_vtable ses[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("SetLockedHint", "b", "", m_hint, 0),
    SD_BUS_METHOD("SetBrightness", "ssu", "", m_brightness, 0),
    SD_BUS_SIGNAL("Lock", "", 0),
    SD_BUS_VTABLE_END,
};

int main(void)
{
    sd_bus *bus;
    if (sd_bus_open_system(&bus) < 0)
        return 1;
    sd_bus_add_object_vtable(bus, NULL, MGR, NAME ".Manager", mgr, NULL);
    sd_bus_add_object_vtable(bus, NULL, SESSION, NAME ".Session", ses, NULL);
    if (sd_bus_request_name(bus, NAME, 0) < 0)
        return 1;
    printf("ready\n");
    fflush(stdout);
    char line[64];
    size_t used = 0;
    for (;;) {
        while (sd_bus_process(bus, NULL) > 0)
            ;
        struct pollfd p[18];
        int n = 0;
        p[n++] = (struct pollfd){ sd_bus_get_fd(bus), (short)sd_bus_get_events(bus), 0 };
        p[n++] = (struct pollfd){ 0, POLLIN, 0 };
        for (int i = 0; i < ninhib; i++)
            p[n++] = (struct pollfd){ inhib[i], POLLIN, 0 };
        if (poll(p, (nfds_t)n, 100) < 0 && errno != EINTR)
            return 1;
        /* A closed inhibitor: its write end went away. */
        for (int i = 0; i < ninhib; i++) {
            if (p[2 + i].revents & (POLLHUP | POLLIN)) {
                close(inhib[i]);
                inhib[i] = -1;
            }
        }
        int k = 0;
        for (int i = 0; i < ninhib; i++)
            if (inhib[i] >= 0)
                inhib[k++] = inhib[i];
        ninhib = k;
        if (waiting && !ninhib) {
            printf("released\n");
            fflush(stdout);
            waiting = 0;
        }
        if (p[1].revents & (POLLIN | POLLHUP)) {
            ssize_t r = read(0, line + used, sizeof line - 1 - used);
            if (r <= 0)
                break;
            used += (size_t)r;
            line[used] = '\0';
            char *nl;
            while ((nl = strchr(line, '\n'))) {
                *nl = '\0';
                if (!strcmp(line, "sleep")) {
                    sd_bus_emit_signal(bus, MGR, NAME ".Manager", "PrepareForSleep", "b", 1);
                    waiting = 1;
                } else if (!strcmp(line, "wake")) {
                    sd_bus_emit_signal(bus, MGR, NAME ".Manager", "PrepareForSleep", "b", 0);
                } else if (!strcmp(line, "lock")) {
                    sd_bus_emit_signal(bus, SESSION, NAME ".Session", "Lock", "");
                } else if (!strcmp(line, "deny")) {
                    deny = 1;
                } else if (!strcmp(line, "hold")) {
                    hold = 1;
                } else if (!strcmp(line, "answer")) {
                    hold = 0;
                    for (int i = 0; i < nheld; i++) {
                        reply_inhibit(held[i]);
                        sd_bus_message_unref(held[i]);
                    }
                    nheld = 0;
                }
                used -= (size_t)(nl + 1 - line);
                memmove(line, nl + 1, used + 1);
            }
        }
    }
    sd_bus_flush_close_unref(bus);
    return 0;
}
