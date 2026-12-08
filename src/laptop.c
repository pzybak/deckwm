#include "laptop.h"
#include "config.h"
#include "comp.h"
#include "deck.h"
#include "desktop.h"
#include "json.h"
#include "log.h"
#include "lock.h"
#include "loop.h"
#include "osd.h"
#include "spawn.h"
#include "text.h"
#include "volume.h"
#include "wm.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <systemd/sd-bus.h>
#include <unistd.h>
#include <xcb/randr.h>

enum kind { K_NONE, K_VOL, K_MIC, K_BRT, K_WIFI, K_DISP, K_MSG };

/* struct rfkill_event (linux/rfkill.h), the original 8-byte form. */
struct rfkill_ev {
    uint32_t idx;
    uint8_t type, op, soft, hard;
};
enum { RFKILL_TYPE_WLAN = 1 };
enum { RFKILL_OP_ADD = 0, RFKILL_OP_DEL = 1, RFKILL_OP_CHANGE = 2, RFKILL_OP_CHANGE_ALL = 3 };

#define MAX_RADIOS 8

static struct {
    enum kind kind;
    bool visible;
    char line1[160], line2[160], value[32], badge[32];
    struct loop_timer *hide, *poll;
    struct deco ops;
    char root[256];
    /* Backlight. */
    char bl_dev[64];
    int bl_pct;
    long bl_target;             /* last value asked of logind */
    int bl_pending;             /* SetBrightness calls not answered yet */
    bool bl_logind_failed;      /* logind refused: brightnessctl from now on */
    /* Wi-Fi radios from /dev/rfkill. */
    int rfkill_fd;
    struct { uint32_t idx; bool soft, hard; } radio[MAX_RADIOS];
    int nradio;
    /* Sound output switches already seen. */
    unsigned port_changes;
    bool port_seen;
    /* The display readout's message. */
    char disp1[96], disp2[96], disp_badge[16];
    /* A message from elsewhere in deckwm (laptop_osd_message). */
    char msg_tag[16], msg1[160], msg2[160], msg_badge[32];
    struct rect rect;           /* where it was last drawn */
} L = { .rfkill_fd = -1 };

/* ---------- backlight ---------- */

static bool read_int(const char *path, long *out)
{
    FILE *f = fopen(path, "r");
    if (!f)
        return false;
    bool ok = fscanf(f, "%ld", out) == 1;
    fclose(f);
    return ok;
}

/* The kernel's advice: firmware interfaces first, then platform, then raw. */
static void find_backlight(void)
{
    char dir[512];
    snprintf(dir, sizeof dir, "%s/sys/class/backlight", L.root);
    DIR *d = opendir(dir);
    L.bl_dev[0] = '\0';
    int best = 99;
    struct dirent *e;
    while (d && (e = readdir(d))) {
        if (e->d_name[0] == '.')
            continue;
        char p[1024], type[32] = "";
        snprintf(p, sizeof p, "%s/%s/type", dir, e->d_name);
        FILE *f = fopen(p, "r");
        if (f) {
            if (!fgets(type, sizeof type, f))
                type[0] = '\0';
            fclose(f);
        }
        int rank = !strncmp(type, "firmware", 8) ? 0 : !strncmp(type, "platform", 8) ? 1 : 2;
        if (rank < best || (rank == best && strcmp(e->d_name, L.bl_dev) < 0)) {
            best = rank;
            snprintf(L.bl_dev, sizeof L.bl_dev, "%s", e->d_name);
        }
    }
    if (d)
        closedir(d);
}

static bool read_backlight(void)
{
    if (!L.bl_dev[0])
        find_backlight();
    if (!L.bl_dev[0])
        return false;
    char p[1024];
    long cur, max;
    snprintf(p, sizeof p, "%s/sys/class/backlight/%s/brightness", L.root, L.bl_dev);
    bool ok = read_int(p, &cur);
    snprintf(p, sizeof p, "%s/sys/class/backlight/%s/max_brightness", L.root, L.bl_dev);
    ok = read_int(p, &max) && ok && max > 0;
    if (ok)
        L.bl_pct = (int)((cur * 100 + max / 2) / max);
    return ok;
}

/* ---------- Wi-Fi radio ---------- */

static int radio_find(uint32_t idx)
{
    for (int i = 0; i < L.nradio; i++)
        if (L.radio[i].idx == idx)
            return i;
    return -1;
}

static void show(enum kind k);

static void rfkill_ready(void *data, int fd, short revents)
{
    struct rfkill_ev ev;
    bool changed = false;
    for (;;) {
        ssize_t n = read(fd, &ev, sizeof ev);
        if (n < (ssize_t)sizeof ev)
            break;
        if (ev.type != RFKILL_TYPE_WLAN && ev.op != RFKILL_OP_CHANGE_ALL)
            continue;
        int i = radio_find(ev.idx);
        if (ev.op == RFKILL_OP_DEL) {
            if (i >= 0)
                L.radio[i] = L.radio[--L.nradio];
            continue;
        }
        if (i < 0) {
            if (L.nradio == MAX_RADIOS)
                continue;
            i = L.nradio++;
            L.radio[i].idx = ev.idx;
        }
        bool was = L.radio[i].soft || L.radio[i].hard;
        L.radio[i].soft = ev.soft;
        L.radio[i].hard = ev.hard;
        /* Devices listed at startup (ADD) are only noted. */
        if (ev.op != RFKILL_OP_ADD && was != (ev.soft || ev.hard))
            changed = true;
    }
    if (changed)
        show(K_WIFI);
}

static bool wifi_blocked(bool *hard)
{
    bool all = L.nradio > 0;
    *hard = false;
    for (int i = 0; i < L.nradio; i++) {
        all = all && (L.radio[i].soft || L.radio[i].hard);
        *hard = *hard || L.radio[i].hard;
    }
    return all;
}

/* ---------- the readout ---------- */

static void upper(char *s)
{
    for (; *s; s++)
        if (*s >= 'a' && *s <= 'z')
            *s = (char)(*s - 32);
}

/* Fill the text for the current readout from the live state. */
static void describe(struct osd_view *v)
{
    const char *sep = wm.theme ? wm.theme->separator : " | ";
    L.line1[0] = L.line2[0] = L.value[0] = L.badge[0] = '\0';
    *v = (struct osd_view){ .line1 = L.line1, .line2 = L.line2, .value = L.value,
                            .badge = L.badge };
    struct volume_state s;
    switch (L.kind) {
    case K_VOL:
        v->tag = "VOL";
        volume_get(&s);
        if (!s.connected || !s.known) {
            snprintf(L.line1, sizeof L.line1, "no sound server");
            snprintf(L.line2, sizeof L.line2, "is PipeWire or PulseAudio running?");
            break;
        }
        {
            char port[64];
            snprintf(port, sizeof port, "%s", *s.port ? s.port : "output");
            upper(port);
            snprintf(L.line1, sizeof L.line1, "%s%s%s", port, sep, s.sink);
        }
        v->max = VOLUME_MAX_PERCENT;
        v->level = s.percent;
        v->dark = s.muted;
        if (s.muted)
            snprintf(L.badge, sizeof L.badge, "MUTED");
        else
            snprintf(L.value, sizeof L.value, "%d%%%s", s.percent,
                     s.percent >= VOLUME_MAX_PERCENT ? " max" : "");
        break;
    case K_MIC:
        v->tag = "MIC";
        volume_get(&s);
        if (!s.connected || !s.mic_known) {
            snprintf(L.line1, sizeof L.line1, "no microphone");
            break;
        }
        snprintf(L.line1, sizeof L.line1, "%s", s.mic);
        if (s.mic_muted) {
            snprintf(L.badge, sizeof L.badge, "MIC OFF");
            snprintf(L.line2, sizeof L.line2, "apps can't hear you");
        } else {
            snprintf(L.value, sizeof L.value, "ON");
            snprintf(L.line2, sizeof L.line2, "apps can hear you");
        }
        break;
    case K_BRT:
        v->tag = "BRT";
        if (!read_backlight()) {
            snprintf(L.line1, sizeof L.line1, "no backlight");
            snprintf(L.line2, sizeof L.line2, "nothing in /sys/class/backlight");
            break;
        }
        snprintf(L.line1, sizeof L.line1, "PANEL%s%s", sep, L.bl_dev);
        v->max = 100;
        v->level = L.bl_pct;
        snprintf(L.value, sizeof L.value, "%d%%", L.bl_pct);
        break;
    case K_WIFI: {
        v->tag = "WI-FI";
        bool hard;
        snprintf(L.line1, sizeof L.line1, "radio");
        if (!L.nradio) {
            snprintf(L.line2, sizeof L.line2, "no Wi-Fi radio found");
        } else if (wifi_blocked(&hard)) {
            snprintf(L.badge, sizeof L.badge, "OFF");
            snprintf(L.line2, sizeof L.line2, "%s",
                     hard ? "blocked by the hardware switch" : "off: no networks");
        } else {
            snprintf(L.value, sizeof L.value, "ON");
            const struct wifi *wf = &wm.status.wifi;
            if (wf->connected && *wf->ssid)
                snprintf(L.line2, sizeof L.line2, "connected to %s", wf->ssid);
            else
                snprintf(L.line2, sizeof L.line2, "looking for networks");
        }
        break;
    }
    case K_MSG:
        v->tag = L.msg_tag;
        snprintf(L.line1, sizeof L.line1, "%s", L.msg1);
        snprintf(L.line2, sizeof L.line2, "%s", L.msg2);
        snprintf(L.badge, sizeof L.badge, "%s", L.msg_badge);
        break;
    case K_DISP:
    case K_NONE:
        v->tag = "DISP";
        snprintf(L.line1, sizeof L.line1, "%s", L.disp1);
        snprintf(L.line2, sizeof L.line2, "%s", L.disp2);
        if (L.disp_badge[0])
            snprintf(L.badge, sizeof L.badge, "%s", L.disp_badge);
        break;
    }
}

static void hide_cb(void *data)
{
    L.visible = false;
    loop_timer_arm(L.poll, 0, 0);
    comp_schedule();
}

static int measure(void *ctx, const char *s)
{
    return text_width(ctx, s);
}

/* The readout's text and where it goes on the focused output. False if
 * it can't be drawn now. */
static bool lay_out(struct osd_view *v, struct osd_metrics *m, struct rect *r, struct font **font)
{
    struct output *o = wm.focus_out;
    if (!L.visible || !o || !o->font || !wm.theme)
        return false;
    *m = (struct osd_metrics){ .pad = o->pad > 2 ? o->pad : 2, .ascent = font_ascent(o->font),
                               .line = font_height(o->font),
                               .border = o->deco.border > 0 ? o->deco.border : 1 };
    describe(v);
    int w, h;
    osd_size(m, v, measure, o->font, &w, &h);
    struct rect a = o->workarea;
    if (w > a.w)
        w = a.w;
    int gap = 3 * (wm.lp.gap > 0 ? wm.lp.gap : 8);
    int pos = wm.config ? wm.config->osd_position : OSD_BOTTOM;
    int y = pos == OSD_TOP ? a.y + gap : pos == OSD_CENTER ? a.y + (a.h - h) / 2
                                                            : a.y + a.h - h - gap;
    *r = (struct rect){ a.x + (a.w - w) / 2, y, w, h };
    *font = o->font;
    return true;
}

/* Everything that decides how the readout looks, as one string. */
static void view_text(const struct osd_view *v, struct rect r, char *out, size_t len)
{
    snprintf(out, len, "%s\x1f%s\x1f%s\x1f%s\x1f%s\x1f%d %d %d\x1f%d %d %d %d", v->tag,
             v->line1 ? v->line1 : "", v->line2 ? v->line2 : "", v->value ? v->value : "",
             v->badge ? v->badge : "", v->max, v->level, v->dark, r.x, r.y, r.w, r.h);
}

static char shown_text[1024];   /* view_text() of the last drawing */

/* While shown, re-read what isn't pushed to us (backlight, Wi-Fi), and
 * repaint only the readout, only when it changed. */
static void poll_cb(void *data)
{
    struct osd_view v;
    struct osd_metrics m;
    struct rect r;
    struct font *f;
    if (!lay_out(&v, &m, &r, &f))
        return;
    char text[sizeof shown_text];
    view_text(&v, r, text, sizeof text);
    if (!strcmp(text, shown_text))
        return;
    /* It may have changed size: where it was and where it goes. */
    comp_damage(L.rect.x, L.rect.y, L.rect.w, L.rect.h);
    comp_damage(r.x, r.y, r.w, r.h);
}

static void show(enum kind k)
{
    if (!comp_active())
        return;
    /* The Wi-Fi readout names the network; the bar's sample may have left
     * Wi-Fi out. While a readout is up the sample includes it. */
    if (k == K_WIFI)
        wm_status_refresh();
    if (!L.hide)
        L.hide = loop_timer_create(wm.loop, hide_cb, NULL);
    if (!L.poll)
        L.poll = loop_timer_create(wm.loop, poll_cb, NULL);
    L.kind = k;
    L.visible = true;
    int ms = wm.config ? wm.config->osd_timeout_ms : 1500;
    if (L.hide)
        loop_timer_arm(L.hide, (uint64_t)ms, 0);
    /* Only the backlight and the radio need watching; another readout
     * taking over stops the poll. */
    if (L.poll)
        loop_timer_arm(L.poll, k == K_BRT || k == K_WIFI ? 50 : 0, 50);
    comp_schedule();
}

bool laptop_osd_visible(void)
{
    return L.visible;
}

void laptop_osd_message(const char *tag, const char *line1, const char *line2,
                        const char *badge)
{
    snprintf(L.msg_tag, sizeof L.msg_tag, "%s", tag);
    snprintf(L.msg1, sizeof L.msg1, "%s", line1 ? line1 : "");
    snprintf(L.msg2, sizeof L.msg2, "%s", line2 ? line2 : "");
    snprintf(L.msg_badge, sizeof L.msg_badge, "%s", badge ? badge : "");
    show(K_MSG);
}

const struct deco *laptop_osd_ops(struct font **font)
{
    struct osd_view v;
    struct osd_metrics m;
    struct rect r;
    if (!lay_out(&v, &m, &r, font))
        return NULL;
    L.rect = r;
    view_text(&v, r, shown_text, sizeof shown_text);
    osd_build(&L.ops, wm.theme, &m, r, &v, measure, *font);
    return &L.ops;
}

/* ---------- commands ---------- */

bool laptop_volume(const char *what, int step, const char **err)
{
    bool ok;
    enum kind k = K_VOL;
    if (!strcmp(what, "up"))
        ok = volume_step(step);
    else if (!strcmp(what, "down"))
        ok = volume_step(-step);
    else if (!strcmp(what, "mute"))
        ok = volume_toggle_mute();
    else if (!strcmp(what, "mic-mute")) {
        ok = volume_toggle_mic();
        k = K_MIC;
    } else {
        *err = "volume takes up, down, mute or mic-mute";
        return false;
    }
    if (!ok)
        log_debug("volume: no sound server to change");
    /* The readout follows the server's answer as it arrives. */
    show(k);
    return true;
}

/* Without logind (or when it refuses): brightnessctl, the same step.
 * -n1: never all the way to black. */
static bool brightnessctl(int delta)
{
    if (!desktop_in_path("brightnessctl"))
        return false;
    char amount[16];
    snprintf(amount, sizeof amount, "%d%%%c", delta < 0 ? -delta : delta, delta < 0 ? '-' : '+');
    char *argv[] = { "brightnessctl", "-q", "-d", L.bl_dev, "-n1", "set", amount, NULL };
    spawn_argv(argv);
    return true;
}

/* The raw value brightnessctl would set for `-n1 set N%+|N%-`: a step of
 * N% of the maximum, rounded, at least one unit, kept within 1..max so
 * the panel never goes fully dark. */
static long brightness_target(long cur, long max, int delta)
{
    long step = ((long)(delta < 0 ? -delta : delta) * max + 50) / 100;
    if (delta && !step)
        step = 1;
    long v = delta < 0 ? cur - step : cur + step;
    return v < 1 ? 1 : v > max ? max : v;
}

static int brightness_answer(sd_bus_message *m, void *ud, sd_bus_error *e)
{
    if (L.bl_pending)
        L.bl_pending--;
    const sd_bus_error *err = sd_bus_message_get_error(m);
    if (!err)
        return 0;
    /* Usually polkit: not the active local session. Say it once and use
     * brightnessctl from now on, starting with this step. */
    if (!L.bl_logind_failed)
        log_warn("laptop: logind won't set the brightness (%s); using brightnessctl",
                 err->message ? err->message : err->name);
    L.bl_logind_failed = true;
    L.bl_pending = 0;
    if (!brightnessctl((int)(intptr_t)ud))
        log_warn("laptop: brightnessctl is not installed either; brightness unchanged");
    return 0;
}

/* Through logind's Session.SetBrightness, which needs no privileges for
 * the active session. Asynchronous: the readout follows sysfs. */
static bool brightness_logind(int delta)
{
    const char *session;
    sd_bus *bus = L.bl_logind_failed ? NULL : lock_session_bus(&session);
    char p[1024];
    long cur, max;
    if (!bus)
        return false;
    snprintf(p, sizeof p, "%s/sys/class/backlight/%s/brightness", L.root, L.bl_dev);
    bool ok = read_int(p, &cur);
    snprintf(p, sizeof p, "%s/sys/class/backlight/%s/max_brightness", L.root, L.bl_dev);
    if (!read_int(p, &max) || !ok || max <= 0)
        return false;
    /* Presses faster than logind answers step from the last value asked
     * for, not from what sysfs still shows. */
    if (L.bl_pending)
        cur = L.bl_target;
    long v = brightness_target(cur, max, delta);
    int rc = sd_bus_call_method_async(bus, NULL, "org.freedesktop.login1", session,
                                      "org.freedesktop.login1.Session", "SetBrightness",
                                      brightness_answer, (void *)(intptr_t)delta, "ssu",
                                      "backlight", L.bl_dev, (uint32_t)v);
    if (rc < 0) {
        if (!L.bl_logind_failed)
            log_warn("laptop: can't ask logind for the brightness (%s); using brightnessctl",
                     strerror(-rc));
        L.bl_logind_failed = true;
        return false;
    }
    L.bl_target = v;
    L.bl_pending++;
    return true;
}

const char *laptop_brightness_via(void)
{
    const char *session;
    if (!L.bl_logind_failed && lock_session_bus(&session))
        return "logind";
    return desktop_in_path("brightnessctl") ? "brightnessctl" : NULL;
}

bool laptop_brightness(int delta, const char **err)
{
    if (!read_backlight()) {
        *err = "no backlight in /sys/class/backlight";
        show(K_BRT);
        return false;
    }
    if (!brightness_logind(delta) && !brightnessctl(delta)) {
        *err = "no logind session to set the brightness, and brightnessctl is not installed";
        return false;
    }
    show(K_BRT);
    return true;
}

bool laptop_wifi_toggle(const char **err)
{
    if (!desktop_in_path("rfkill")) {
        *err = "rfkill is not installed (util-linux)";
        return false;
    }
    char *argv[] = { "rfkill", "toggle", "wlan", NULL };
    spawn_argv(argv);
    /* The readout appears when the kernel reports the change. */
    if (!L.nradio)
        show(K_WIFI);
    return true;
}

bool laptop_show(const char *what, const char **err)
{
    enum kind k = !strcmp(what, "volume") ? K_VOL : !strcmp(what, "mic") ? K_MIC
                : !strcmp(what, "brightness") ? K_BRT : !strcmp(what, "wifi") ? K_WIFI : K_NONE;
    if (k == K_NONE) {
        *err = "osd shows volume, mic, brightness or wifi";
        return false;
    }
    show(k);
    return true;
}

void laptop_volume_changed(const struct volume_state *s)
{
    if (L.port_seen && s->port_changes != L.port_changes)
        show(K_VOL);
    L.port_changes = s->port_changes;
    L.port_seen = true;
}

/* ---------- display layouts ---------- */

#define MAX_OUTS 8

struct outs {
    char name[MAX_OUTS][32];
    int n;
    int panel;              /* index of the laptop panel, or -1 */
};

static bool is_panel(const char *n)
{
    return !strncmp(n, "eDP", 3) || !strncmp(n, "LVDS", 4) || !strncmp(n, "DSI", 3);
}

static void connected_outputs(struct outs *o)
{
    o->n = 0;
    o->panel = -1;
    /* Tests list connectors here; Xvfb has none. */
    const char *fake = getenv("DECKWM_TEST_OUTPUTS");
    char from_file[256];
    if (fake && fake[0] == '/') {
        /* A file holding the list, so a test can change it. */
        FILE *f = fopen(fake, "r");
        from_file[0] = '\0';
        if (f) {
            if (!fgets(from_file, sizeof from_file, f))
                from_file[0] = '\0';
            fclose(f);
        }
        from_file[strcspn(from_file, "\n")] = '\0';
        fake = from_file;
    }
    if (fake) {
        for (const char *p = fake; *p && o->n < MAX_OUTS;) {
            size_t n = strcspn(p, ",");
            snprintf(o->name[o->n++], sizeof o->name[0], "%.*s", (int)n, p);
            p += n;
            if (*p == ',')
                p++;
        }
    } else {
        xcb_randr_get_screen_resources_current_reply_t *res =
            xcb_randr_get_screen_resources_current_reply(
                wm.conn, xcb_randr_get_screen_resources_current(wm.conn, wm.root), NULL);
        if (res) {
            xcb_randr_output_t *outs = xcb_randr_get_screen_resources_current_outputs(res);
            int n = xcb_randr_get_screen_resources_current_outputs_length(res);
            for (int i = 0; i < n && o->n < MAX_OUTS; i++) {
                xcb_randr_get_output_info_reply_t *oi = xcb_randr_get_output_info_reply(
                    wm.conn, xcb_randr_get_output_info(wm.conn, outs[i], res->config_timestamp),
                    NULL);
                if (oi && oi->connection == XCB_RANDR_CONNECTION_CONNECTED)
                    snprintf(o->name[o->n++], sizeof o->name[0], "%.*s",
                             xcb_randr_get_output_info_name_length(oi),
                             (const char *)xcb_randr_get_output_info_name(oi));
                free(oi);
            }
            free(res);
        }
    }
    for (int i = 0; i < o->n; i++)
        if (is_panel(o->name[i]) && o->panel < 0)
            o->panel = i;
}

static void run_xrandr(const char *args)
{
    char *argv[32];
    int n = 0;
    char buf[512];
    snprintf(buf, sizeof buf, "%s", args);
    argv[n++] = "xrandr";
    for (char *save = NULL, *t = strtok_r(buf, " ", &save); t && n < 31;
         t = strtok_r(NULL, " ", &save))
        argv[n++] = t;
    argv[n] = NULL;
    log_info("display: xrandr %s", args);
    spawn_argv(argv);
}

static void disp_message(const char *l1, const char *l2, const char *badge)
{
    snprintf(L.disp1, sizeof L.disp1, "%s", l1);
    snprintf(L.disp2, sizeof L.disp2, "%s", l2);
    snprintf(L.disp_badge, sizeof L.disp_badge, "%s", badge ? badge : "");
    show(K_DISP);
}

bool laptop_display(const char **err)
{
    if (!desktop_in_path("xrandr")) {
        disp_message("xrandr is not installed", "it switches displays: xorg-xrandr", "MISSING");
        *err = "xrandr is not installed";
        return false;
    }
    struct outs o;
    connected_outputs(&o);
    int main = o.panel >= 0 ? o.panel : 0;
    if (o.n < 2) {
        char l1[96];
        snprintf(l1, sizeof l1, "%s only", o.n ? o.name[main] : "no output");
        disp_message(l1, "no external display connected", NULL);
        return true;
    }
    /* Layouts for each external display, then the panel alone. */
    static char labels[6 * MAX_OUTS + 1][96], values[6 * MAX_OUTS + 1][400];
    const char *lp[6 * MAX_OUTS + 1], *vp[6 * MAX_OUTS + 1];
    int n = 0;
    const char *P = o.name[main];
    char offs[300] = "";
    for (int i = 0; i < o.n; i++)
        if (i != main)
            snprintf(offs + strlen(offs), sizeof offs - strlen(offs), " --output %s --off",
                     o.name[i]);
    for (int i = 0; i < o.n; i++) {
        if (i == main)
            continue;
        const char *E = o.name[i];
        static const char *const where[] = { "right", "left", "above" };
        static const char *const flag[] = { "--right-of", "--left-of", "--above" };
        for (int k = 0; k < 3; k++) {
            snprintf(labels[n], sizeof labels[n], "extend %s: %s", where[k], E);
            snprintf(values[n], sizeof values[n], "--output %s --auto --output %s --auto %s %s",
                     P, E, flag[k], P);
            n++;
        }
        snprintf(labels[n], sizeof labels[n], "mirror: %s", E);
        snprintf(values[n], sizeof values[n], "--output %s --auto --output %s --auto --same-as %s",
                 P, E, P);
        n++;
        snprintf(labels[n], sizeof labels[n], "%s only", E);
        snprintf(values[n], sizeof values[n], "--output %s --off --output %s --auto", P, E);
        n++;
    }
    snprintf(labels[n], sizeof labels[n], "%s only", P);
    snprintf(values[n], sizeof values[n], "--output %s --auto%s", P, offs);
    n++;
    for (int i = 0; i < n; i++) {
        lp[i] = labels[i];
        vp[i] = values[i];
    }
    return deck_pick("display:", lp, NULL, vp, (size_t)n, run_xrandr, err);
}

/* ---------- setup ---------- */

void laptop_init(void)
{
    const char *root = getenv("DECKWM_SYSROOT");
    snprintf(L.root, sizeof L.root, "%s", root ? root : "");
    find_backlight();
    char path[512];
    snprintf(path, sizeof path, "%s/dev/rfkill", L.root);
    /* Tests use a FIFO; read-write keeps it from reporting hang-ups. */
    L.rfkill_fd = open(path, (root && *root ? O_RDWR : O_RDONLY) | O_NONBLOCK | O_CLOEXEC);
    if (L.rfkill_fd >= 0 &&
        loop_add_fd(wm.loop, L.rfkill_fd, POLLIN, rfkill_ready, NULL) < 0) {
        close(L.rfkill_fd);
        L.rfkill_fd = -1;
    }
    if (L.rfkill_fd < 0)
        log_debug("laptop: no %s (%s); no Wi-Fi radio readout", path, strerror(errno));
}

void laptop_fini(void)
{
    if (L.rfkill_fd >= 0) {
        loop_remove_fd(wm.loop, L.rfkill_fd);
        close(L.rfkill_fd);
    }
    loop_timer_destroy(L.hide);
    loop_timer_destroy(L.poll);
    deco_free(&L.ops);
    memset(&L, 0, sizeof L);
    L.rfkill_fd = -1;
}

void laptop_dump(struct json_writer *w)
{
    static const char *const kinds[] = { NULL, "volume", "mic", "brightness", "wifi", "display",
                                         "message" };
    jw_obj_begin(w);
    jw_key(w, "visible"); jw_bool(w, L.visible);
    jw_key(w, "kind"); jw_str(w, L.visible ? kinds[L.kind] : NULL);
    if (L.visible) {
        struct osd_view v;
        describe(&v);
        jw_key(w, "line1"); jw_str(w, v.line1);
        jw_key(w, "line2"); jw_str(w, v.max ? NULL : v.line2);
        jw_key(w, "value"); jw_str(w, v.value);
        jw_key(w, "badge"); jw_str(w, v.badge);
        jw_key(w, "level"); jw_int(w, v.max ? v.level : -1);
        jw_key(w, "rect");
        jw_obj_begin(w);
        jw_key(w, "x"); jw_int(w, L.rect.x);
        jw_key(w, "y"); jw_int(w, L.rect.y);
        jw_key(w, "w"); jw_int(w, L.rect.w);
        jw_key(w, "h"); jw_int(w, L.rect.h);
        jw_obj_end(w);
    }
    jw_key(w, "backlight"); jw_str(w, L.bl_dev[0] ? L.bl_dev : NULL);
    jw_key(w, "brightness_via"); jw_str(w, laptop_brightness_via());
    jw_key(w, "radios"); jw_int(w, L.nradio);
    jw_obj_end(w);
}
