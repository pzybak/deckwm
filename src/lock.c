#include "lock.h"
#include "bootui.h"
#include "config.h"
#include "deck.h"
#include "desktop.h"
#include "gridmap.h"
#include "comp.h"
#include "json.h"
#include "lockui.h"
#include "log.h"
#include "loop.h"
#include "notifyd.h"
#include "wm.h"

#include <errno.h>
#include <fcntl.h>
#include <libgen.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <systemd/sd-bus.h>
#include <time.h>
#include <unistd.h>
#ifdef HAVE_XCB_SCREENSAVER
#include <xcb/screensaver.h>
#endif
#ifdef HAVE_XCB_DPMS
#include <xcb/dpms.h>
#endif

#define LOGIN1 "org.freedesktop.login1"
#define SS_NAME "org.freedesktop.ScreenSaver"
#define MAX_INHIBIT 32
/* Without pidfd_open (kernels before 5.3): how often to look whether
 * xsecurelock is still there. */
#define WATCH_POLL_MS 500
/* How often to look again whether the user is idle while a focused
 * fullscreen window keeps the screen awake, or the X server can't say. */
#define IDLE_RECHECK_MS 10000
/* How often to ask whether the display is on (DPMS); faster while it is
 * off, so drawing resumes soon after it comes back. */
#define DISPLAY_ON_POLL_MS 2000
#define DISPLAY_OFF_POLL_MS 500

/* An sd-bus connection driven by deckwm's loop. */
struct busl {
    sd_bus *bus;
    int fd;
    struct loop_timer *timer;
};

static struct {
    pid_t pid;                  /* xsecurelock, 0 = not locked */
    int pidfd;                  /* readable once xsecurelock exits, -1 = none */
    long since;
    struct loop_timer *watch, *idle, *display;
    int idle_min;               /* `lock idle` the idle timer was armed for */
    struct busl sys, ses;
    char session[256];          /* logind session object path */
    int sleep_fd;               /* delay inhibitor, -1 = none */
    bool inhibit_pending;       /* asked logind for one, no answer yet */
    bool sleeping;              /* between PrepareForSleep(true) and (false) */
    bool ss_owned;
    struct { uint32_t cookie; char owner[96]; char app[64]; } inhibit[MAX_INHIBIT];
    int ninhibit;
    uint32_t next_cookie;
    uint64_t activity_ms;       /* SimulateUserActivity */
    const char *reason;
    bool display_off;           /* DPMS says the display is not on */
    bool paused;                /* told wm to stop sampling and drawing */
} L = { .sleep_fd = -1, .pidfd = -1 };

/* ---------- buses in the loop ---------- */

static void busl_dispatch(struct busl *b);

static void busl_ready(void *data, int fd, short revents)
{
    busl_dispatch(data);
}

static void busl_timeout(void *data)
{
    busl_dispatch(data);
}

static void busl_dispatch(struct busl *b)
{
    if (!b->bus)
        return;
    int rc;
    while ((rc = sd_bus_process(b->bus, NULL)) > 0)
        ;
    if (rc < 0 && rc != -EAGAIN) {
        log_warn("lock: lost a D-Bus connection (%s)", strerror(-rc));
        loop_remove_fd(wm.loop, b->fd);
        loop_timer_destroy(b->timer);
        sd_bus_flush_close_unref(b->bus);
        *b = (struct busl){ .fd = -1 };
        return;
    }
    int ev = sd_bus_get_events(b->bus);
    if (ev >= 0)
        loop_set_fd_events(wm.loop, b->fd, (short)ev);
    uint64_t usec;
    if (sd_bus_get_timeout(b->bus, &usec) >= 0 && usec != UINT64_MAX && b->timer) {
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        uint64_t now = (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
        loop_timer_arm(b->timer, usec > now ? (usec - now) / 1000 + 1 : 1, 0);
    }
}

static bool busl_attach(struct busl *b)
{
    b->fd = sd_bus_get_fd(b->bus);
    b->timer = loop_timer_create(wm.loop, busl_timeout, b);
    if (b->fd < 0 || !b->timer || loop_add_fd(wm.loop, b->fd, POLLIN, busl_ready, b) < 0)
        return false;
    busl_dispatch(b);
    return true;
}

static void busl_close(struct busl *b)
{
    if (!b->bus)
        return;
    loop_remove_fd(wm.loop, b->fd);
    loop_timer_destroy(b->timer);
    sd_bus_flush_close_unref(b->bus);
    *b = (struct busl){ .fd = -1 };
}

/* ---------- logind ---------- */

static void set_locked_hint(bool on)
{
    if (L.sys.bus && L.session[0])
        sd_bus_call_method_async(L.sys.bus, NULL, LOGIN1, L.session, LOGIN1 ".Session",
                                 "SetLockedHint", NULL, NULL, "b", on);
}

#define INHIBIT_ARGS "ssss", "sleep", "deckwm", "Lock the screen before sleeping", "delay"

/* Keep the inhibitor's file descriptor from logind's answer r. */
static void keep_inhibitor(sd_bus_message *r, const char *error)
{
    int fd = -1;
    if (!error && r && sd_bus_message_read(r, "h", &fd) >= 0 && fd >= 0) {
        /* The machine went to sleep again before the answer came; holding
         * this now would hold up that sleep. Waking takes a new one. */
        if (!L.sleeping)
            L.sleep_fd = fcntl(fd, F_DUPFD_CLOEXEC, 3);
        return;
    }
    log_warn("lock: logind won't wait for the lock before sleep (%s)",
             error ? error : "no file descriptor");
}

/* At start: wait for the answer, so the boot panel can tell whether
 * locking before sleep works. */
static void take_sleep_inhibitor(void)
{
    if (!L.sys.bus || L.sleep_fd >= 0)
        return;
    sd_bus_error e = SD_BUS_ERROR_NULL;
    sd_bus_message *r = NULL;
    int rc = sd_bus_call_method(L.sys.bus, LOGIN1, "/org/freedesktop/login1",
                                LOGIN1 ".Manager", "Inhibit", &e, &r, INHIBIT_ARGS);
    keep_inhibitor(rc >= 0 ? r : NULL,
                   rc >= 0 ? NULL : e.message ? e.message : strerror(-rc));
    sd_bus_error_free(&e);
    sd_bus_message_unref(r);
}

static int inhibit_answer(sd_bus_message *m, void *ud, sd_bus_error *e)
{
    L.inhibit_pending = false;
    const sd_bus_error *err = sd_bus_message_get_error(m);
    if (err)
        keep_inhibitor(NULL, err->message ? err->message : err->name);
    else if (L.sleep_fd < 0)
        keep_inhibitor(m, NULL);
    return 0;
}

/* After waking: logind can be slow right then, and waiting for it would
 * freeze the WM, so the answer comes through the loop. */
static void take_sleep_inhibitor_async(void)
{
    if (!L.sys.bus || L.sleep_fd >= 0 || L.inhibit_pending)
        return;
    int rc = sd_bus_call_method_async(L.sys.bus, NULL, LOGIN1, "/org/freedesktop/login1",
                                      LOGIN1 ".Manager", "Inhibit", inhibit_answer, NULL,
                                      INHIBIT_ARGS);
    if (rc < 0)
        keep_inhibitor(NULL, strerror(-rc));
    else
        L.inhibit_pending = true;
}

static bool start_lock(const char *why, int sleep_fd);

static int on_prepare_for_sleep(sd_bus_message *m, void *ud, sd_bus_error *e)
{
    int going;
    if (sd_bus_message_read(m, "b", &going) < 0)
        return 0;
    L.sleeping = going;
    if (going) {
        /* Lock first; xsecurelock releases the inhibitor once it is up. */
        if (!L.pid) {
            start_lock("sleep", L.sleep_fd);
        }
        if (L.sleep_fd >= 0)
            close(L.sleep_fd);
        L.sleep_fd = -1;
        log_info("lock: going to sleep");
    } else {
        take_sleep_inhibitor_async();
        /* Awake: show the password prompt straight away. */
        if (L.pid)
            kill(L.pid, SIGUSR2);
        log_info("lock: woke up");
    }
    return 0;
}

static int on_session_lock(sd_bus_message *m, void *ud, sd_bus_error *e)
{
    if (!L.pid)
        start_lock("loginctl", -1);
    return 0;
}

static void logind_init(void)
{
    int rc = sd_bus_open_system(&L.sys.bus);
    if (rc < 0) {
        log_info("lock: no system bus (%s); no locking on sleep", strerror(-rc));
        L.sys.bus = NULL;
        return;
    }
    sd_bus_error e = SD_BUS_ERROR_NULL;
    sd_bus_message *r = NULL;
    const char *path = NULL;
    rc = sd_bus_call_method(L.sys.bus, LOGIN1, "/org/freedesktop/login1", LOGIN1 ".Manager",
                            "GetSessionByPID", &e, &r, "u", (uint32_t)getpid());
    if (rc < 0) {
        /* Started outside a session's process tree: try XDG_SESSION_ID. */
        sd_bus_error_free(&e);
        sd_bus_message_unref(r);
        r = NULL;
        const char *id = getenv("XDG_SESSION_ID");
        if (id && *id)
            rc = sd_bus_call_method(L.sys.bus, LOGIN1, "/org/freedesktop/login1",
                                    LOGIN1 ".Manager", "GetSession", &e, &r, "s", id);
    }
    if (rc >= 0 && sd_bus_message_read(r, "o", &path) >= 0 && path)
        snprintf(L.session, sizeof L.session, "%s", path);
    else
        log_info("lock: not in a logind session (%s); lock-session won't reach deckwm",
                 e.message ? e.message : strerror(-rc));
    sd_bus_error_free(&e);
    sd_bus_message_unref(r);
    sd_bus_match_signal(L.sys.bus, NULL, LOGIN1, "/org/freedesktop/login1", LOGIN1 ".Manager",
                        "PrepareForSleep", on_prepare_for_sleep, NULL);
    if (L.session[0])
        sd_bus_match_signal(L.sys.bus, NULL, LOGIN1, L.session, LOGIN1 ".Session", "Lock",
                            on_session_lock, NULL);
    take_sleep_inhibitor();
    if (!busl_attach(&L.sys))
        busl_close(&L.sys);
}

/* ---------- org.freedesktop.ScreenSaver (inhibit for video, etc.) ---------- */

static int ss_inhibit(sd_bus_message *m, void *ud, sd_bus_error *e)
{
    const char *app, *why;
    int rc = sd_bus_message_read(m, "ss", &app, &why);
    if (rc < 0)
        return rc;
    if (L.ninhibit == MAX_INHIBIT)
        return sd_bus_error_set(e, SD_BUS_ERROR_LIMITS_EXCEEDED, "too many inhibitors");
    uint32_t cookie = ++L.next_cookie ? L.next_cookie : ++L.next_cookie;
    L.inhibit[L.ninhibit].cookie = cookie;
    snprintf(L.inhibit[L.ninhibit].owner, sizeof L.inhibit[0].owner, "%s",
             sd_bus_message_get_sender(m) ? sd_bus_message_get_sender(m) : "");
    snprintf(L.inhibit[L.ninhibit].app, sizeof L.inhibit[0].app, "%s", app);
    L.ninhibit++;
    log_info("lock: %s keeps the screen awake (%s)", app, why);
    return sd_bus_reply_method_return(m, "u", cookie);
}

static void idle_arm(void);

static void drop_inhibit(int i)
{
    log_info("lock: %s no longer keeps the screen awake", L.inhibit[i].app);
    L.inhibit[i] = L.inhibit[--L.ninhibit];
    /* The idle timer stops while something inhibits. */
    if (!L.ninhibit)
        idle_arm();
}

static int ss_uninhibit(sd_bus_message *m, void *ud, sd_bus_error *e)
{
    uint32_t cookie;
    int rc = sd_bus_message_read(m, "u", &cookie);
    if (rc < 0)
        return rc;
    for (int i = 0; i < L.ninhibit; i++)
        if (L.inhibit[i].cookie == cookie) {
            drop_inhibit(i);
            break;
        }
    return sd_bus_reply_method_return(m, "");
}

static int ss_lock(sd_bus_message *m, void *ud, sd_bus_error *e)
{
    const char *err = NULL;
    lock_now(&err);
    return sd_bus_reply_method_return(m, "");
}

static int ss_active(sd_bus_message *m, void *ud, sd_bus_error *e)
{
    return sd_bus_reply_method_return(m, "b", L.pid != 0);
}

static int ss_activity(sd_bus_message *m, void *ud, sd_bus_error *e)
{
    L.activity_ms = loop_now_ms();
    return sd_bus_reply_method_return(m, "");
}

/* An app that inhibited went away without saying so. */
static int on_name_owner(sd_bus_message *m, void *ud, sd_bus_error *e)
{
    const char *name, *old, *new;
    if (sd_bus_message_read(m, "sss", &name, &old, &new) < 0 || *new)
        return 0;
    for (int i = L.ninhibit - 1; i >= 0; i--)
        if (!strcmp(L.inhibit[i].owner, name))
            drop_inhibit(i);
    return 0;
}

static const sd_bus_vtable ss_vtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("Inhibit", "ss", "u", ss_inhibit, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("UnInhibit", "u", "", ss_uninhibit, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("Lock", "", "", ss_lock, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("GetActive", "", "b", ss_active, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("SimulateUserActivity", "", "", ss_activity, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_VTABLE_END,
};

static void screensaver_init(void)
{
    if (sd_bus_open_user(&L.ses.bus) < 0) {
        L.ses.bus = NULL;
        return;
    }
    /* Apps use either path. */
    int rc = sd_bus_add_object_vtable(L.ses.bus, NULL, "/org/freedesktop/ScreenSaver", SS_NAME,
                                      ss_vtable, NULL);
    if (rc >= 0)
        rc = sd_bus_add_object_vtable(L.ses.bus, NULL, "/ScreenSaver", SS_NAME, ss_vtable, NULL);
    if (rc >= 0)
        rc = sd_bus_request_name(L.ses.bus, SS_NAME, 0);
    if (rc < 0) {
        log_info("lock: not serving %s (%s)", SS_NAME, strerror(-rc));
        sd_bus_flush_close_unref(L.ses.bus);
        L.ses.bus = NULL;
        return;
    }
    L.ss_owned = true;
    sd_bus_match_signal(L.ses.bus, NULL, "org.freedesktop.DBus", "/org/freedesktop/DBus",
                        "org.freedesktop.DBus", "NameOwnerChanged", on_name_owner, NULL);
    if (!busl_attach(&L.ses))
        busl_close(&L.ses);
}

/* ---------- running xsecurelock ---------- */

/* The helpers: installed next to each other, or in the build tree next
 * to the deckwm binary. */
static bool helper_path(const char *name, char *out, size_t len)
{
    snprintf(out, len, "%s/%s", DECKWM_LIBEXEC_DIR, name);
    if (access(out, X_OK) == 0)
        return true;
    char self[4096];
    ssize_t n = readlink("/proc/self/exe", self, sizeof self - 1);
    if (n > 0) {
        self[n] = '\0';
        snprintf(out, len, "%s/%s", dirname(self), name);
        if (access(out, X_OK) == 0)
            return true;
    }
    return false;
}

/* ---------- pausing while nothing can be seen ---------- */

static bool display_is_off(void)
{
#ifdef HAVE_XCB_DPMS
    if (!L.display)
        return false;
    xcb_dpms_info_reply_t *r = xcb_dpms_info_reply(wm.conn, xcb_dpms_info(wm.conn), NULL);
    if (!r)
        return false;
    /* With DPMS disabled the display stays on whatever the level says. */
    bool off = r->state && r->power_level != XCB_DPMS_DPMS_MODE_ON;
    free(r);
    return off;
#else
    return false;
#endif
}

static void display_arm(void)
{
    if (!L.display)
        return;
    /* While locked nothing needs watching: unlocking resumes, and asks
     * about the display then. */
    if (L.pid)
        loop_timer_arm(L.display, 0, 0);
    else if (L.display_off)
        loop_timer_arm(L.display, DISPLAY_OFF_POLL_MS, DISPLAY_OFF_POLL_MS);
    else
        loop_timer_arm(L.display, DISPLAY_ON_POLL_MS, DISPLAY_ON_POLL_MS);
}

/* Locked, or the display is off: the bar, the clock and the window
 * readings would be drawn for nobody. */
static void update_pause(void)
{
    bool p = L.pid != 0 || L.display_off;
    if (p != L.paused) {
        L.paused = p;
        log_debug("lock: %s", !p ? "on screen again: sampling and drawing"
                             : L.pid ? "locked: sampling and drawing paused"
                                     : "display off: sampling and drawing paused");
        wm_set_paused(p);
    }
    display_arm();
}

#ifdef HAVE_XCB_DPMS
static void display_cb(void *data)
{
    bool off = display_is_off();
    if (off == L.display_off)
        return;
    L.display_off = off;
    update_pause();
}
#endif

/* ---------- watching xsecurelock ---------- */

static void stop_watch(void)
{
    if (L.pidfd >= 0) {
        loop_remove_fd(wm.loop, L.pidfd);
        close(L.pidfd);
        L.pidfd = -1;
    }
    if (L.watch)
        loop_timer_arm(L.watch, 0, 0);
}

static void unlocked(void)
{
    log_info("lock: unlocked (locked for %ld s)", (long)time(NULL) - L.since);
    L.pid = 0;
    stop_watch();
    set_locked_hint(false);
    L.display_off = display_is_off();
    update_pause();
    idle_arm();
}

/* The pidfd turns readable when xsecurelock exits, whoever reaps it. */
static void pidfd_cb(void *data, int fd, short revents)
{
    if (L.pid)
        unlocked();
}

/* Old kernels: look now and then. A recycled pid would keep this
 * "locked"; the pidfd can't be fooled that way. */
static void watch_cb(void *data)
{
    if (L.pid && kill(L.pid, 0) < 0 && errno == ESRCH)
        unlocked();
}

static void start_watch(pid_t pid)
{
#ifdef SYS_pidfd_open
    /* Not reaped yet: SIGCHLD is only handled once we're back in the loop. */
    L.pidfd = (int)syscall(SYS_pidfd_open, pid, 0);
    if (L.pidfd >= 0 && loop_add_fd(wm.loop, L.pidfd, POLLIN, pidfd_cb, NULL) == 0)
        return;
    if (L.pidfd >= 0)
        close(L.pidfd);
    L.pidfd = -1;
#endif
    if (!L.watch)
        L.watch = loop_timer_create(wm.loop, watch_cb, NULL);
    if (L.watch)
        loop_timer_arm(L.watch, WATCH_POLL_MS, WATCH_POLL_MS);
}

static bool start_lock(const char *why, int sleep_fd)
{
    char auth[4096], saver[4096];
    if (!desktop_in_path("xsecurelock")) {
        log_warn("lock: xsecurelock is not installed; cannot lock");
        return false;
    }
    if (!helper_path("auth_deckwm", auth, sizeof auth) ||
        !helper_path("saver_deckwm", saver, sizeof saver)) {
        log_warn("lock: auth_deckwm or saver_deckwm not found; cannot lock");
        return false;
    }
    /* Nothing of ours stays up under the lock. */
    deck_close();
    gridmap_close();
    L.since = (long)time(NULL);
    struct lock_state st = { .since = L.since, .missed = notifyd_missed() };
    lock_state_write(&st);
    char dpms[16];
    snprintf(dpms, sizeof dpms, "%d", wm.config ? wm.config->lock_dpms_s : 60);
    pid_t pid = fork();
    if (pid < 0) {
        log_error("lock: fork: %s", strerror(errno));
        return false;
    }
    if (pid == 0) {
        sigset_t none;
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, NULL);
        for (int s = 1; s < NSIG; s++)
            signal(s, SIG_DFL);
        setsid();
        setenv("XSECURELOCK_AUTH", auth, 1);
        setenv("XSECURELOCK_SAVER", saver, 1);
        setenv("XSECURELOCK_BLANK_TIMEOUT", dpms, 1);
        setenv("XSECURELOCK_BLANK_DPMS_STATE", "off", 1);
        if (wm.config && wm.config->path)
            setenv("DECKWM_CONFIG", wm.config->path, 1);
        if (sleep_fd >= 0) {
            /* xsecurelock closes this once the screen is covered. */
            int flags = fcntl(sleep_fd, F_GETFD);
            fcntl(sleep_fd, F_SETFD, flags & ~FD_CLOEXEC);
            char fd[16];
            snprintf(fd, sizeof fd, "%d", sleep_fd);
            setenv("XSS_SLEEP_LOCK_FD", fd, 1);
        }
        execlp("xsecurelock", "xsecurelock", (char *)NULL);
        _exit(127);
    }
    L.pid = pid;
    L.reason = why;
    set_locked_hint(true);
    start_watch(pid);
    log_info("lock: locked (%s) [%d]%s", why, (int)pid, L.pidfd < 0 ? " (polling)" : "");
    update_pause();
    if (L.idle)
        loop_timer_arm(L.idle, 0, 0);
    return true;
}

bool lock_now(const char **err)
{
    if (L.pid)
        return true;
    if (!start_lock("command", -1)) {
        *err = "cannot lock: is xsecurelock installed? (see the log)";
        return false;
    }
    return true;
}

bool lock_active(void)
{
    return L.pid != 0;
}

sd_bus *lock_session_bus(const char **path)
{
    if (!L.sys.bus || !L.session[0])
        return NULL;
    *path = L.session;
    return L.sys.bus;
}

/* ---------- idle ---------- */

static int64_t idle_ms(void)
{
#ifdef HAVE_XCB_SCREENSAVER
    xcb_screensaver_query_info_reply_t *r = xcb_screensaver_query_info_reply(wm.conn,
        xcb_screensaver_query_info(wm.conn, wm.root), NULL);
    if (!r)
        return -1;
    int64_t ms = r->ms_since_user_input;
    free(r);
    if (L.activity_ms) {
        int64_t since = (int64_t)(loop_now_ms() - L.activity_ms);
        if (since < ms)
            ms = since;
    }
    return ms;
#else
    return -1;
#endif
}

/* One shot, when `lock idle` minutes without input would be up. Not
 * armed with idle locking off, while locked or while an app inhibits. */
static void idle_arm(void)
{
    L.idle_min = wm.config ? wm.config->lock_idle_min : 0;
    if (!L.idle)
        return;
    if (!L.idle_min || L.pid || L.ninhibit) {
        loop_timer_arm(L.idle, 0, 0);
        return;
    }
    int64_t ms = idle_ms();
    int64_t left = ms < 0 ? IDLE_RECHECK_MS : (int64_t)L.idle_min * 60000 - ms;
    loop_timer_arm(L.idle, left > 0 ? (uint64_t)left : 1, 0);
}

#ifdef HAVE_XCB_SCREENSAVER
static bool fullscreen_focused(void)
{
    return wm.focus && wm.focus->fullscreen && wm.focus->visible;
}

static void idle_cb(void *data)
{
    if (!L.idle_min || L.pid || L.ninhibit)
        return;
    if (fullscreen_focused()) {
        /* No event says when it stops being focused or fullscreen. */
        loop_timer_arm(L.idle, IDLE_RECHECK_MS, 0);
        return;
    }
    int64_t ms = idle_ms();
    if (ms >= (int64_t)L.idle_min * 60000)
        start_lock("idle", -1);
    else
        idle_arm();
}
#endif

static void lock_prepare(void *data)
{
    busl_dispatch(&L.sys);
    busl_dispatch(&L.ses);
    /* A reload changed `lock idle`. */
    if (L.idle && wm.config && wm.config->lock_idle_min != L.idle_min)
        idle_arm();
}

/* ---------- setup ---------- */

void lock_init(void)
{
    logind_init();
    screensaver_init();
    static bool prepare_added;
    if (!prepare_added)
        loop_add_prepare(wm.loop, lock_prepare, NULL);
    prepare_added = true;
#ifdef HAVE_XCB_SCREENSAVER
    L.idle = loop_timer_create(wm.loop, idle_cb, NULL);
    idle_arm();
#else
    log_info("lock: built without the X screensaver extension; no idle locking");
#endif
#ifdef HAVE_XCB_DPMS
    const xcb_query_extension_reply_t *dpms = xcb_get_extension_data(wm.conn, &xcb_dpms_id);
    if (dpms && dpms->present) {
        L.display = loop_timer_create(wm.loop, display_cb, NULL);
        L.display_off = display_is_off();
        update_pause();
    }
#endif
}

void lock_fini(void)
{
    /* A running lock stays: it must outlive deckwm. */
    if (L.pidfd >= 0) {
        loop_remove_fd(wm.loop, L.pidfd);
        close(L.pidfd);
    }
    loop_timer_destroy(L.watch);
    loop_timer_destroy(L.idle);
    loop_timer_destroy(L.display);
    busl_close(&L.sys);
    busl_close(&L.ses);
    if (L.sleep_fd >= 0)
        close(L.sleep_fd);
    memset(&L, 0, sizeof L);
    L.sleep_fd = -1;
    L.pidfd = -1;
}

void lock_checks(struct check *ses, struct check *lk, const char *sep)
{
    memset(ses, 0, sizeof *ses);
    memset(lk, 0, sizeof *lk);
    snprintf(ses->label, sizeof ses->label, "session");
    snprintf(lk->label, sizeof lk->label, "lock");
    if (L.sys.bus) {
        /* The session's id from its object path (".../session/_32" is "2"). */
        char id[64] = "?";
        const char *b = strrchr(L.session, '/');
        if (b && b[1]) {
            size_t n = 0;
            for (const char *s = b + 1; *s && n + 1 < sizeof id; s++) {
                unsigned v;
                if (*s == '_' && sscanf(s + 1, "%2x", &v) == 1 && s[1] && s[2]) {
                    id[n++] = (char)v;
                    s += 2;
                } else {
                    id[n++] = *s;
                }
            }
            id[n] = '\0';
        }
        ses->state = L.sleep_fd >= 0 ? CHECK_OK : CHECK_WARN;
        snprintf(ses->text, sizeof ses->text, "logind session %s%s%s", id, sep,
                 L.sleep_fd >= 0 ? "locks before sleep" : "no sleep lock: may not lock on sleep");
    } else {
        ses->state = CHECK_WARN;
        snprintf(ses->text, sizeof ses->text, "no logind: won't lock before sleep");
    }
    char path[4096];
    int idle = wm.config ? wm.config->lock_idle_min : 0;
    if (!desktop_in_path("xsecurelock")) {
        lk->state = CHECK_FAIL;
        snprintf(lk->text, sizeof lk->text, "xsecurelock not installed: can't lock the screen");
    } else if (!helper_path("auth_deckwm", path, sizeof path) ||
               !helper_path("saver_deckwm", path, sizeof path)) {
        lk->state = CHECK_FAIL;
        snprintf(lk->text, sizeof lk->text, "auth_deckwm/saver_deckwm missing in %s",
                 DECKWM_LIBEXEC_DIR);
    } else {
#ifdef HAVE_XCB_SCREENSAVER
        lk->state = CHECK_OK;
        if (idle)
            snprintf(lk->text, sizeof lk->text, "xsecurelock%sidle lock %d min", sep, idle);
        else
            snprintf(lk->text, sizeof lk->text, "xsecurelock%sidle lock off", sep);
#else
        lk->state = idle ? CHECK_WARN : CHECK_OK;
        snprintf(lk->text, sizeof lk->text, "xsecurelock%s%s", sep,
                 idle ? "no idle lock (built without xcb-screensaver)" : "idle lock off");
#endif
    }
}

void lock_dump(struct json_writer *w)
{
    jw_obj_begin(w);
    jw_key(w, "locked"); jw_bool(w, L.pid != 0);
    jw_key(w, "pid"); jw_int(w, L.pid);
    jw_key(w, "reason"); jw_str(w, L.pid ? L.reason : NULL);
    /* How the end of the lock is noticed: "pidfd", "poll" (old kernels). */
    jw_key(w, "watch"); jw_str(w, !L.pid ? NULL : L.pidfd >= 0 ? "pidfd" : "poll");
    jw_key(w, "idle_ms"); jw_int(w, idle_ms());
    jw_key(w, "idle_timer"); jw_bool(w, L.idle && loop_timer_armed(L.idle));
    /* Sampling and drawing stop while locked or with the display off. */
    jw_key(w, "paused"); jw_bool(w, L.paused);
    jw_key(w, "display_off"); jw_bool(w, L.display_off);
    jw_key(w, "dpms"); jw_bool(w, L.display != NULL);
    jw_key(w, "sampling"); jw_bool(w, wm.status_timer && loop_timer_armed(wm.status_timer));
    jw_key(w, "logind"); jw_bool(w, L.sys.bus != NULL);
    jw_key(w, "session"); jw_str(w, L.session[0] ? L.session : NULL);
    jw_key(w, "sleep_inhibitor"); jw_bool(w, L.sleep_fd >= 0);
    jw_key(w, "inhibitor_pending"); jw_bool(w, L.inhibit_pending);
    jw_key(w, "screensaver_service"); jw_bool(w, L.ss_owned);
    jw_key(w, "inhibitors");
    jw_arr_begin(w);
    for (int i = 0; i < L.ninhibit; i++)
        jw_str(w, L.inhibit[i].app);
    jw_arr_end(w);
    jw_obj_end(w);
}
