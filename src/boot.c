#include "boot.h"
#include "bootui.h"
#include "comp.h"
#include "config.h"
#include "deck.h"
#include "desktop.h"
#include "gridmap.h"
#include "json.h"
#include "keys.h"
#include "laptop.h"
#include "lock.h"
#include "log.h"
#include "loop.h"
#include "notifyd.h"
#include "startup.h"
#include "text.h"
#include "volume.h"
#include "wm.h"

#include <errno.h>
#include <libgen.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <xkbcommon/xkbcommon.h>

#define MAX_CHECKS 32
#define SOUND_WAIT_MS 3000
#define HIDE_AFTER_MS 3000

enum mode { B_HIDDEN, B_BOOT, B_DIAG };

static struct {
    enum mode mode;
    uint64_t started;           /* boot_start, monotonic ms */
    uint64_t done;              /* nothing left waiting, 0 = not yet */
    double ready_s;             /* process start until done */
    bool first_login;
    bool sticky;                /* something failed: stays until a key or click */
    bool grabbed;               /* we hold the keyboard and pointer */
    bool have_brightnessctl, have_rfkill, have_xrandr;
    bool brightness_logind;     /* logind sets the brightness: no brightnessctl needed */
    struct loop_timer *timer;
    struct check checks[MAX_CHECKS];
    size_t n;
    char title[192], foot_l[128], foot_r[128];
    struct deco ops;
    struct rect rect;
} B;

/* ---------- facts ---------- */

static const char *sep(void)
{
    return wm.theme ? wm.theme->separator : " | ";
}

static void tilde(const char *path, char *out, size_t len)
{
    const char *home = getenv("HOME");
    size_t hl = home ? strlen(home) : 0;
    if (hl > 1 && !strncmp(path, home, hl) && path[hl] == '/')
        snprintf(out, len, "~%s", path + hl);
    else
        snprintf(out, len, "%s", path);
}

/* Seconds since this process started (from /proc, so it counts the time
 * before main too). */
static double process_age_s(void)
{
    FILE *f = fopen("/proc/self/stat", "r");
    if (!f)
        return 0;
    char buf[1024];
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = '\0';
    char *p = strrchr(buf, ')');
    unsigned long long start = 0;
    /* Field 22 (starttime); p is at the end of field 2. */
    if (!p || sscanf(p + 2, "%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %*u %*u %*d %*d %*d "
                            "%*d %*d %*d %llu", &start) != 1)
        return 0;
    struct timespec ts;
    clock_gettime(CLOCK_BOOTTIME, &ts);
    double now = (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
    double age = now - (double)start / (double)sysconf(_SC_CLK_TCK);
    return age > 0 ? age : 0;
}

static long rss_kb(void)
{
    FILE *f = fopen("/proc/self/statm", "r");
    long pages = 0, res = 0;
    if (f) {
        if (fscanf(f, "%ld %ld", &pages, &res) != 2)
            res = 0;
        fclose(f);
    }
    return res * (sysconf(_SC_PAGESIZE) / 1024);
}

/* Is this the first login since the machine booted? Compares the
 * kernel's boot id with the one we saw last, and records it. */
static bool first_login_since_boot(void)
{
    const char *root = getenv("DECKWM_SYSROOT");
    char path[512], id[64] = "", seen[64] = "";
    snprintf(path, sizeof path, "%s/proc/sys/kernel/random/boot_id", root ? root : "");
    FILE *f = fopen(path, "r");
    if (f) {
        if (!fgets(id, sizeof id, f))
            id[0] = '\0';
        fclose(f);
    }
    id[strcspn(id, "\n")] = '\0';
    if (!id[0])
        return false; /* can't tell */

    const char *state = getenv("XDG_STATE_HOME");
    const char *home = getenv("HOME");
    char dir[512];
    if (state && *state)
        snprintf(dir, sizeof dir, "%s/deckwm", state);
    else if (home && *home)
        snprintf(dir, sizeof dir, "%s/.local/state/deckwm", home);
    else
        return false;
    char stamp[600];
    snprintf(stamp, sizeof stamp, "%s/last-boot", dir);
    f = fopen(stamp, "r");
    bool had = f != NULL;
    if (f) {
        if (!fgets(seen, sizeof seen, f))
            seen[0] = '\0';
        fclose(f);
    }
    seen[strcspn(seen, "\n")] = '\0';
    if (had && !strcmp(id, seen))
        return false;
    /* Create the directory (and its parents) and remember this boot. */
    char tmp[512];
    snprintf(tmp, sizeof tmp, "%s", dir);
    for (char *s = tmp + 1; *s; s++) {
        if (*s == '/') {
            *s = '\0';
            mkdir(tmp, 0755);
            *s = '/';
        }
    }
    mkdir(tmp, 0755);
    f = fopen(stamp, "w");
    if (f) {
        fprintf(f, "%s\n", id);
        fclose(f);
    } else {
        log_warn("boot: cannot write %s: %s", stamp, strerror(errno));
    }
    return true;
}

static void cache_tools(void)
{
    const char *via = laptop_brightness_via();
    B.brightness_logind = via && !strcmp(via, "logind");
    B.have_brightnessctl = desktop_in_path("brightnessctl");
    B.have_rfkill = desktop_in_path("rfkill");
    B.have_xrandr = desktop_in_path("xrandr");
}

/* ---------- the checks ---------- */

static struct check *add(enum check_state st, const char *label)
{
    if (B.n >= MAX_CHECKS)
        return NULL;
    struct check *c = &B.checks[B.n++];
    memset(c, 0, sizeof *c);
    c->state = st;
    snprintf(c->label, sizeof c->label, "%s", label);
    return c;
}

#define ADD(st, label, ...) do { \
        struct check *c_ = add(st, label); \
        if (c_) snprintf(c_->text, sizeof c_->text, __VA_ARGS__); \
    } while (0)

static void check_config(void)
{
    const struct config *cfg = wm.config;
    if (!cfg)
        return;
    if (cfg->nerrors) {
        size_t show = cfg->nerrors > 3 ? 2 : cfg->nerrors;
        for (size_t i = 0; i < show; i++) {
            char f[256];
            snprintf(f, sizeof f, "%s", cfg->errors[i].file);
            ADD(CHECK_FAIL, "config", "%s:%d: %s", basename(f), cfg->errors[i].line,
                cfg->errors[i].msg);
        }
        if (show < cfg->nerrors)
            ADD(CHECK_NOTE, "", "%zu more: deckwm --check-config", cfg->nerrors - show);
        return;
    }
    char path[512];
    if (cfg->path)
        tilde(cfg->path, path, sizeof path);
    else
        snprintf(path, sizeof path, "built-in default");
    ADD(CHECK_OK, "config", "%s%s%zu bindings", path, sep(), cfg->nbindings);
}

static void check_display(void)
{
    const struct output *o;
    size_t n = 0;
    list_for_each(o, &wm.outputs, link) {
        ADD(CHECK_OK, n ? "" : "display", "%s  %dx%d  %.0f dpi  scale %g", o->name, o->rect.w,
            o->rect.h, o->dpi, o->scale);
        n++;
    }
    if (!n)
        ADD(CHECK_FAIL, "display", "no outputs");
}

static void check_compositor(void)
{
    struct comp_info ci;
    if (!comp_info(&ci)) {
        ADD(CHECK_FAIL, "compositor", "off: no bar, console, map or effects");
        return;
    }
    if (ci.effects_unavailable)
        ADD(CHECK_WARN, "compositor", "%s%sno framebuffer objects: effects off", ci.renderer,
            sep());
    else
        ADD(CHECK_OK, "compositor", "%s%s%s", ci.renderer, sep(),
            ci.pixmap ? "zero-copy textures" : "shm copies");
}

static void check_sound(uint64_t now)
{
    struct volume_state v;
    volume_get(&v);
    if (v.connected && v.known) {
        char port[64];
        snprintf(port, sizeof port, "%s", *v.port ? v.port : v.sink);
        if (v.muted)
            ADD(CHECK_OK, "sound", "%s  muted", port);
        else
            ADD(CHECK_OK, "sound", "%s  %d%%", port, v.percent);
    } else if (B.mode != B_DIAG && now - B.started < SOUND_WAIT_MS) {
        ADD(CHECK_WAIT, "sound", "connecting to the sound server");
    } else {
        ADD(CHECK_WARN, "sound", "no sound server: volume keys do nothing");
    }
}

static void check_power(void)
{
    const struct battery *b = &wm.status.bat;
    if (!b->present) {
        ADD(CHECK_OK, "power", "no battery%s%s", sep(), b->ac_online ? "on AC" : "mains");
        return;
    }
    char left[32] = "";
    if (b->minutes_left >= 0)
        snprintf(left, sizeof left, "  %dh%02d", b->minutes_left / 60, b->minutes_left % 60);
    const char *st = b->state == BAT_CHARGING ? "charging"
                   : b->state == BAT_DISCHARGING ? "discharging"
                   : b->state == BAT_FULL ? "full" : "on AC";
    ADD(CHECK_OK, "power", "BAT %d%%  %s%s", b->percent, st, left);
}

static void check_network(void)
{
    const struct wifi *w = &wm.status.wifi;
    if (!w->present) {
        ADD(CHECK_OK, "network", "no Wi-Fi adapter");
    } else if (w->connected) {
        char dbm[16] = "";
        if (w->signal_dbm)
            snprintf(dbm, sizeof dbm, "  %d dBm", w->signal_dbm);
        if (*w->ssid)
            ADD(CHECK_OK, "network", "%s  \"%s\"%s", w->iface, w->ssid, dbm);
        else
            ADD(CHECK_OK, "network", "%s  connected%s", w->iface, dbm);
    } else {
        ADD(CHECK_WARN, "network", "%s not connected", w->iface);
    }
}

static void check_tools(void)
{
    char missing[128] = "";
    const char *what[3] = { NULL };
    int n = 0;
    if (!B.have_brightnessctl && !B.brightness_logind) what[n++] = "brightnessctl";
    if (!B.have_rfkill) what[n++] = "rfkill";
    if (!B.have_xrandr) what[n++] = "xrandr";
    if (!n) {
        ADD(CHECK_OK, "tools", "%s  rfkill  xrandr",
            B.brightness_logind ? "brightness via logind" : "brightnessctl");
        return;
    }
    for (int i = 0; i < n; i++)
        snprintf(missing + strlen(missing), sizeof missing - strlen(missing), "%s%s",
                 i ? ", " : "", what[i]);
    ADD(CHECK_WARN, "tools", "no %s: %s", missing, n > 1 ? "their keys do nothing"
                                                         : "its key does nothing");
}

static void fmt_age(char *out, size_t len, double s)
{
    long t = (long)s;
    if (t < 60)
        snprintf(out, len, "%lds", t);
    else if (t < 3600)
        snprintf(out, len, "%ldm%02lds", t / 60, t % 60);
    else
        snprintf(out, len, "%ldh%02ldm", t / 3600, t % 3600 / 60);
}

static void check_diag_extras(void)
{
    struct comp_info ci;
    if (comp_info(&ci))
        ADD(CHECK_OK, "frames", "%.1f ms last  %.1f avg  %.1f max%s%llu frames, %s timing",
            ci.last_ms, ci.avg_ms, ci.max_ms, sep(), (unsigned long long)ci.frames,
            ci.gpu_timing ? "gpu" : "cpu");
    char age[32];
    fmt_age(age, sizeof age, process_age_s());
    ADD(CHECK_OK, "deckwm", "pid %d%s%ld MB%sup %s", (int)getpid(), sep(), rss_kb() / 1024,
        sep(), age);
    unsigned w = log_count(LOG_WARN), e = log_count(LOG_ERROR);
    if (!w && !e) {
        ADD(CHECK_OK, "log", "no warnings or errors since start");
        return;
    }
    ADD(e ? CHECK_FAIL : CHECK_WARN, "log", "%u warning%s, %u error%s since start", w,
        w == 1 ? "" : "s", e, e == 1 ? "" : "s");
    for (size_t i = 0; i < 3; i++) {
        const struct log_entry *le = log_recent(i);
        if (!le)
            break;
        char t[16];
        strftime(t, sizeof t, "%H:%M", localtime(&le->when));
        ADD(CHECK_NOTE, "", "%s  %s", t, le->msg);
    }
}

static void gather(void)
{
    uint64_t now = loop_now_ms();
    B.n = 0;
    check_config();
    check_display();
    check_compositor();
    check_sound(now);
    check_power();
    check_network();
    struct check *ses = add(CHECK_OK, "session"), *lk = add(CHECK_OK, "lock");
    if (ses && lk)
        lock_checks(ses, lk, sep());
    struct check *nt = add(CHECK_OK, "notify");
    if (nt)
        notifyd_check(nt);
    check_tools();
    struct check *pr = add(CHECK_OK, "profile");
    if (pr && !startup_check(pr, sep()))
        B.n--;
    if (B.mode == B_DIAG)
        check_diag_extras();
}

static bool any(enum check_state st)
{
    for (size_t i = 0; i < B.n; i++)
        if (B.checks[i].state == st)
            return true;
    return false;
}

/* ---------- showing ---------- */

static void hide(void)
{
    if (B.grabbed)
        overlay_ungrab();
    B.grabbed = B.sticky = false;
    B.mode = B_HIDDEN;
    if (B.timer)
        loop_timer_arm(B.timer, 0, 0);
    comp_schedule();
}

static void timer_cb(void *data)
{
    if (B.mode == B_BOOT) {
        gather();
        uint64_t now = loop_now_ms();
        if (!any(CHECK_WAIT) && !B.done) {
            B.done = now;
            B.ready_s = process_age_s();
        }
        if (B.done && !B.sticky && now - B.done >= HIDE_AFTER_MS) {
            hide();
            return;
        }
    }
    comp_schedule();
}

static void arm(uint64_t ms)
{
    if (!B.timer)
        B.timer = loop_timer_create(wm.loop, timer_cb, NULL);
    if (B.timer)
        loop_timer_arm(B.timer, ms, ms);
}

void boot_start(bool restarted)
{
    if (restarted)
        return;
    B.started = loop_now_ms();
    B.first_login = first_login_since_boot();
    cache_tools();
    /* Power and network come from the status sample, which otherwise
     * reads only what the bar shows. */
    wm_status_refresh();
    gather();
    bool failed = any(CHECK_FAIL);
    if (!wm.config || !wm.config->boot) {
        log_debug("boot: panel off in the config");
        return;
    }
    if (!B.first_login && !failed)
        return;
    if (!comp_active()) {
        log_info("boot: no compositor, so no boot panel");
        return;
    }
    log_info("boot: showing the panel (%s)", failed ? "something failed" : "first login");
    if (failed) {
        /* A failure stays up until it has been seen: a key or a click. */
        B.grabbed = overlay_grab();
        B.sticky = B.grabbed;
        if (!B.grabbed)
            log_warn("boot: another program holds the keyboard; the panel hides by itself");
    }
    B.mode = B_BOOT;
    arm(250);
    comp_schedule();
}

void boot_fini(void)
{
    if (B.grabbed && wm.conn)
        overlay_ungrab();
    loop_timer_destroy(B.timer);
    deco_free(&B.ops);
    memset(&B, 0, sizeof B);
}

bool boot_visible(void)
{
    return B.mode != B_HIDDEN;
}

bool boot_has_input(void)
{
    return B.grabbed;
}

bool boot_diag(const char **err)
{
    if (B.mode == B_DIAG) {
        hide();
        return true;
    }
    if (!comp_active()) {
        *err = "the diag panel needs deckwm's compositor (it is off or another one runs)";
        return false;
    }
    if (!wm.focus_out || !wm.focus_out->font || !wm.theme) {
        *err = "no output to show the panel on";
        return false;
    }
    deck_close();
    gridmap_close();
    if (!B.grabbed && !overlay_grab()) {
        *err = "another program holds the keyboard";
        return false;
    }
    B.grabbed = true;
    B.sticky = false;
    cache_tools();
    B.mode = B_DIAG;
    wm_status_refresh();
    gather();
    arm(500);
    comp_schedule();
    return true;
}

bool boot_key(const xcb_key_press_event_t *ev)
{
    if (!B.grabbed)
        return false;
    const char *bound = keys_match(wm.config, ev->detail, ev->state, false);
    uint32_t sym = keys_keysym(ev->detail, ev->state);
    if (B.mode == B_BOOT) {
        /* Any key but a lone modifier closes the failure panel. */
        bool modifier = (sym >= XKB_KEY_Shift_L && sym <= XKB_KEY_Hyper_R) ||
                        sym == XKB_KEY_ISO_Level3_Shift || sym == XKB_KEY_Mode_switch;
        if (!modifier)
            hide();
        return true;
    }
    if ((bound && !strcmp(bound, "diag")) || sym == XKB_KEY_Escape || sym == XKB_KEY_q ||
        sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter)
        hide();
    return true;
}

bool boot_button(const xcb_button_press_event_t *ev)
{
    if (!B.grabbed)
        return false;
    if (B.mode == B_BOOT) {
        hide();
        return true;
    }
    struct rect r = B.rect;
    bool inside = ev->root_x >= r.x && ev->root_y >= r.y && ev->root_x < r.x + r.w &&
                  ev->root_y < r.y + r.h;
    if (!inside)
        hide();
    return true;
}

static int measure(void *ctx, const char *s)
{
    return text_width(ctx, s);
}

const struct deco *boot_ops(struct font **font)
{
    struct output *o = wm.focus_out;
    if (B.mode == B_HIDDEN || !o || !o->font || !wm.theme)
        return NULL;
    gather();
    char user[64] = "?", host[64] = "?", clock[16];
    const char *env_user = getenv("USER");
    struct passwd *pw = env_user && *env_user ? NULL : getpwuid(getuid());
    snprintf(user, sizeof user, "%s", env_user && *env_user ? env_user : pw ? pw->pw_name : "?");
    if (gethostname(host, sizeof host) < 0)
        snprintf(host, sizeof host, "?");
    host[sizeof host - 1] = '\0';
    time_t now = time(NULL);
    strftime(clock, sizeof clock, "%H:%M:%S", localtime(&now));
    const char *disp = getenv("DISPLAY");
    snprintf(B.title, sizeof B.title, "DECKWM %s%s%s@%s%s%s%s%s", DECKWM_VERSION, sep(), user,
             host, sep(), disp ? disp : "?", sep(), clock);
    if (B.mode == B_DIAG) {
        snprintf(B.foot_l, sizeof B.foot_l, "deckwm-msg get_diag has the details");
        snprintf(B.foot_r, sizeof B.foot_r, "Esc closes");
    } else if (B.sticky) {
        if (B.done)
            snprintf(B.foot_l, sizeof B.foot_l, "up in %.1f s", B.ready_s);
        else
            snprintf(B.foot_l, sizeof B.foot_l, "starting %.1f s", process_age_s());
        snprintf(B.foot_r, sizeof B.foot_r, "any key or click closes");
    } else if (B.done) {
        long left = (long)(HIDE_AFTER_MS - (loop_now_ms() - B.done) + 999) / 1000;
        snprintf(B.foot_l, sizeof B.foot_l, "up in %.1f s", B.ready_s);
        snprintf(B.foot_r, sizeof B.foot_r, "hides in %ld s", left > 0 ? left : 0);
    } else {
        snprintf(B.foot_l, sizeof B.foot_l, "starting %.1f s", process_age_s());
        B.foot_r[0] = '\0';
    }
    struct boot_view v = { .title = B.title, .checks = B.checks, .n = B.n,
                           .foot_left = B.foot_l, .foot_right = B.foot_r[0] ? B.foot_r : NULL };
    struct boot_metrics m = { .pad = o->pad > 2 ? o->pad : 2, .ascent = font_ascent(o->font),
                              .line = font_height(o->font),
                              .border = o->deco.border > 0 ? o->deco.border : 1 };
    int w, h;
    bootui_size(&m, &v, measure, o->font, &w, &h);
    struct rect a = o->workarea;
    int gap = 2 * (wm.lp.gap > 0 ? wm.lp.gap : 8);
    if (w > a.w - 2 * gap)
        w = a.w - 2 * gap;
    int y = a.y + a.h / 9;
    if (y + h > a.y + a.h)
        y = a.y + (a.h - h) / 2;
    B.rect = (struct rect){ a.x + (a.w - w) / 2, y, w, h };
    bootui_build(&B.ops, wm.theme, &m, B.rect, &v, measure, o->font);
    *font = o->font;
    return &B.ops;
}

void boot_dump(struct json_writer *w)
{
    static const char *const modes[] = { "hidden", "boot", "diag" };
    static const char *const states[] = { "wait", "ok", "warn", "fail", "note" };
    /* No fresh sample here: asking for diagnostics must not cost a full
     * read of /sys or change what it measures. */
    gather();
    jw_obj_begin(w);
    jw_key(w, "mode"); jw_str(w, modes[B.mode]);
    jw_key(w, "first_login"); jw_bool(w, B.first_login);
    jw_key(w, "sticky"); jw_bool(w, B.sticky);
    jw_key(w, "ready_s"); jw_num(w, B.ready_s);
    jw_key(w, "checks");
    jw_arr_begin(w);
    for (size_t i = 0; i < B.n; i++) {
        jw_obj_begin(w);
        jw_key(w, "state"); jw_str(w, states[B.checks[i].state]);
        jw_key(w, "label"); jw_str(w, B.checks[i].label);
        jw_key(w, "text"); jw_str(w, B.checks[i].text);
        jw_obj_end(w);
    }
    jw_arr_end(w);
    jw_key(w, "rect");
    jw_arr_begin(w);
    jw_int(w, B.rect.x); jw_int(w, B.rect.y); jw_int(w, B.rect.w); jw_int(w, B.rect.h);
    jw_arr_end(w);
    jw_obj_end(w);
}
