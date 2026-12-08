/* deckwm-setup: a terminal wizard for the config.
 *
 *   deckwm-setup               change your config (or make one)
 *   deckwm-setup --first-run   what deckwm starts at a login without a
 *                              config: default or step by step, and the
 *                              default if you quit
 *
 * Only the lines for settings you change are rewritten; comments and your
 * own lines stay, and the old file is kept as config.bak. While deckwm
 * runs, changes show on screen as you make them (`preview FILE`), and
 * quitting puts the old ones back.
 */
#include "buf.h"
#include "cfgedit.h"
#include "config.h"
#include "desktop.h"
#include "distro.h"
#include "ipc_proto.h"
#include "json.h"
#include "theme.h"

#include <curses.h>
#include <dirent.h>
#include <errno.h>
#include <locale.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

extern const char deckwm_default_config[];

/* ---------- talking to deckwm ---------- */

static bool ipc_send(uint32_t type, const char *payload, char **reply_out)
{
    char path[108];
    const char *sock = getenv("DECKWM_SOCK");
    if (!sock) {
        if (ipc_socket_path(getenv("DISPLAY"), path, sizeof path, NULL, 0) < 0)
            return false;
        sock = path;
    }
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return false;
    struct sockaddr_un addr = { .sun_family = AF_UNIX };
    if (strlen(sock) >= sizeof addr.sun_path ||
        (strcpy(addr.sun_path, sock), connect(fd, (struct sockaddr *)&addr, sizeof addr) < 0)) {
        close(fd);
        return false;
    }
    size_t len = strlen(payload);
    uint8_t hdr[IPC_HEADER_SIZE];
    ipc_write_header(hdr, (uint32_t)len, type);
    bool ok = write(fd, hdr, sizeof hdr) == (ssize_t)sizeof hdr &&
              write(fd, payload, len) == (ssize_t)len;
    uint32_t rlen = 0, rtype;
    size_t got = 0;
    while (ok && got < sizeof hdr) {
        ssize_t n = read(fd, hdr + got, sizeof hdr - got);
        if (n <= 0)
            ok = false;
        else
            got += (size_t)n;
    }
    ok = ok && ipc_read_header(hdr, sizeof hdr, &rlen, &rtype) == IPC_PARSE_OK;
    char *reply = ok ? malloc((size_t)rlen + 1) : NULL;
    got = 0;
    while (reply && got < rlen) {
        ssize_t n = read(fd, reply + got, rlen - got);
        if (n <= 0) {
            free(reply);
            reply = NULL;
            break;
        }
        got += (size_t)n;
    }
    close(fd);
    if (!reply)
        return false;
    reply[rlen] = '\0';
    bool success = true;
    const char *err;
    size_t off;
    struct json *j = json_parse(reply, rlen, &err, &off);
    if (j) {
        const struct json *s = json_get(j, "success");
        if (s && s->type == JSON_BOOL)
            success = s->boolean;
        json_free(j);
    }
    if (reply_out)
        *reply_out = reply;
    else
        free(reply);
    return success;
}

static bool wm_command(const char *cmd)
{
    return ipc_send(IPC_COMMAND, cmd, NULL);
}

/* ---------- the settings ---------- */

enum kind { K_CHOICE, K_NUMBER, K_BOOL, K_FIELD };

struct item {
    int step;
    const char *label;
    const char *key;            /* cfgedit key; NULL for bar field toggles */
    enum kind kind;
    const char **values;        /* K_CHOICE: what goes in the config */
    const char **names;         /* K_CHOICE: what you see (NULL = values) */
    int n;
    int min, max, inc;          /* K_NUMBER */
    const char *unit, *zero;    /* K_NUMBER: unit, and the word for 0 */
    const char *note;
    bool list;                  /* K_CHOICE drawn as a list (themes) */
    int cur, orig;
};

enum { S_START, S_CHECKS, S_KEYS, S_LOOK, S_BAR, S_LAPTOP, S_REVIEW, S_COUNT };
static const char *const step_names[S_COUNT] = { "start", "checks", "keys", "look",
                                                "bar", "laptop", "review" };

#define MAX_ITEMS 48
#define MAX_THEMES 16
#define MAX_TERMS 12

static const char *field_names[] = { "grid", "cpu", "mem", "disk", "temp", "wifi", "vpn",
                                     "battery", "volume", "brightness", "notifications",
                                     "clock", "tray" };
#define NFIELDS ((int)(sizeof field_names / sizeof *field_names))

struct theme_info {
    char *name, *font;
    uint32_t colors[4];         /* background, text, labels, alert */
};

static struct {
    bool first_run;
    char *path;                 /* the config we write */
    char shown_path[512];
    char *base;                 /* its text now (or the default's) */
    bool existed;
    bool running;               /* deckwm answers on this display */
    bool previewing;
    char preview_path[4200];
    struct item items[MAX_ITEMS];
    int nitems;
    struct theme_info themes[MAX_THEMES];
    int nthemes;
    const char *theme_values[MAX_THEMES];
    const char *term_values[MAX_TERMS], *term_names[MAX_TERMS];
    struct distro distro;
    char checks[16][160];
    int nchecks;
    int step, sel;              /* step, and the selected item in it */
    bool dirty;                 /* changed since the last preview */
    char status[256];
    bool confirm_quit;
    int pairs;
} S;

static volatile sig_atomic_t hangup;

static struct item *add_item(int step, const char *label, const char *key, enum kind k)
{
    if (S.nitems >= MAX_ITEMS)
        return &S.items[MAX_ITEMS - 1];
    struct item *it = &S.items[S.nitems++];
    memset(it, 0, sizeof *it);
    it->step = step;
    it->label = label;
    it->key = key;
    it->kind = k;
    return it;
}

static int index_of(const char **values, int n, const char *v)
{
    for (int i = 0; v && i < n; i++)
        if (!strcmp(values[i], v))
            return i;
    return -1;
}

static void choice(struct item *it, const char **values, const char **names, int n,
                   const char *now)
{
    it->values = values;
    it->names = names;
    it->n = n;
    int i = index_of(values, n, now);
    it->cur = it->orig = i < 0 ? 0 : i;
}

static void number(struct item *it, int min, int max, int inc, const char *unit, int now)
{
    it->min = min;
    it->max = max;
    it->inc = inc;
    it->unit = unit;
    it->cur = it->orig = now < min ? min : now > max ? max : now;
}

static const char *var(const struct config *c, const char *name, const char *def)
{
    for (size_t i = 0; i < c->nvars; i++)
        if (!strcmp(c->vars[i].name, name))
            return c->vars[i].value;
    return def;
}

static char *read_all(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f)
        return NULL;
    struct buf b = BUF_INIT;
    char tmp[4096];
    size_t n;
    while ((n = fread(tmp, 1, sizeof tmp, f)) > 0)
        buf_append(&b, tmp, n);
    fclose(f);
    char *s = buf_steal(&b);
    return s ? s : strdup("");
}

static void scan_themes(void)
{
    const char *xdg = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
    char user[512] = "";
    if (xdg && *xdg)
        snprintf(user, sizeof user, "%s/deckwm/themes", xdg);
    else if (home)
        snprintf(user, sizeof user, "%s/.config/deckwm/themes", home);
    const char *dirs[] = { user, getenv("DECKWM_THEME_DIR"), DECKWM_THEME_DIR,
                           DECKWM_SOURCE_THEME_DIR };
    for (size_t d = 0; d < sizeof dirs / sizeof *dirs; d++) {
        if (!dirs[d] || !*dirs[d])
            continue;
        DIR *dir = opendir(dirs[d]);
        struct dirent *e;
        while (dir && (e = readdir(dir)) && S.nthemes < MAX_THEMES) {
            size_t l = strlen(e->d_name);
            if (l < 7 || strcmp(e->d_name + l - 6, ".theme"))
                continue;
            char name[128];
            snprintf(name, sizeof name, "%.*s", (int)(l - 6), e->d_name);
            bool seen = false;
            for (int i = 0; i < S.nthemes; i++)
                seen = seen || !strcmp(S.themes[i].name, name);
            if (seen)
                continue;
            char path[1024];
            snprintf(path, sizeof path, "%s/%s", dirs[d], e->d_name);
            char *text = read_all(path);
            char *errs[8];
            size_t nerr = 0;
            struct theme *t = text ? theme_parse(text, name, errs, 8, &nerr) : NULL;
            for (size_t i = 0; i < nerr; i++)
                free(errs[i]);
            free(text);
            if (!t)
                continue;
            struct theme_info *ti = &S.themes[S.nthemes++];
            ti->name = strdup(name);
            ti->font = strdup(t->font ? t->font : "");
            ti->colors[0] = t->background;
            ti->colors[1] = t->bar_text;
            ti->colors[2] = t->bar_label;
            ti->colors[3] = t->alert;
            theme_free(t);
        }
        if (dir)
            closedir(dir);
    }
    for (int i = 0; i < S.nthemes; i++)
        S.theme_values[i] = S.themes[i].name;
}

static void build_items(const struct config *c)
{
    static const char *mods[] = { "Mod4", "Mod1" };
    static const char *mod_names[] = { "Super (the Windows key)", "Alt" };
    struct item *it = add_item(S_KEYS, "mod key", "set $mod", K_CHOICE);
    choice(it, mods, mod_names, 2, var(c, "$mod", "Mod4"));
    it->note = "held for every deckwm key";

    int nt = 0;
    S.term_values[nt] = "deckwm-terminal";
    S.term_names[nt++] = "the first one installed (deckwm-terminal)";
    static const char *terms[] = { "kitty", "alacritty", "wezterm", "foot", "st", "urxvt",
                                   "xterm" };
    for (size_t i = 0; i < sizeof terms / sizeof *terms; i++)
        if (desktop_in_path(terms[i])) {
            S.term_values[nt] = terms[i];
            S.term_names[nt++] = terms[i];
        }
    const char *term = var(c, "$term", "deckwm-terminal");
    if (index_of(S.term_values, nt, term) < 0 && nt < MAX_TERMS) {
        S.term_values[nt] = strdup(term);
        S.term_names[nt] = S.term_values[nt];
        nt++;
    }
    it = add_item(S_KEYS, "terminal", "set $term", K_CHOICE);
    choice(it, S.term_values, S.term_names, nt, term);
    it->note = "$mod+Return opens it";

    it = add_item(S_LOOK, "theme", "theme", K_CHOICE);
    choice(it, S.theme_values, NULL, S.nthemes, c->theme);
    it->list = true;
    it = add_item(S_LOOK, "text size", "font_size", K_NUMBER);
    number(it, 5, 30, 1, "pt", (int)(c->font_size + 0.5));
    it = add_item(S_LOOK, "effects", "effects", K_BOOL);
    it->cur = it->orig = c->effects;
    it->note = "scanlines, glow, vignette and slides";
    it = add_item(S_LOOK, "battery saver", "effects_battery", K_NUMBER);
    number(it, 0, 100, 5, "%", c->effects_battery);
    it->zero = "never";
    it->note = "effects go off below this battery level";
    it = add_item(S_LOOK, "slides", "animation_ms", K_NUMBER);
    number(it, 0, 1000, 25, "ms", c->animation_ms);
    it->zero = "off";
    it->note = "node and panel slides";

    static const char *sides[] = { "top", "bottom", "left", "right", "none" };
    it = add_item(S_BAR, "position", "bar position", K_CHOICE);
    choice(it, sides, NULL, 5, sides[c->bar.side]);
    for (int f = 0; f < NFIELDS; f++) {
        it = add_item(S_BAR, field_names[f], NULL, K_FIELD);
        for (int i = 0; i < c->bar.nfields; i++)
            if (c->bar.fields[i] == f)
                it->cur = it->orig = 1;
        it->min = f;
    }
    it = add_item(S_BAR, "seconds", "bar seconds", K_BOOL);
    it->cur = it->orig = c->bar.seconds;
    it = add_item(S_BAR, "date", "bar date", K_BOOL);
    it->cur = it->orig = c->bar.date;

    it = add_item(S_LAPTOP, "idle lock", "lock idle", K_NUMBER);
    number(it, 0, 240, 5, "min", c->lock_idle_min);
    it->zero = "never";
    it->note = "lock after this long without input";
    it = add_item(S_LAPTOP, "screen off", "lock dpms", K_NUMBER);
    number(it, 10, 3600, 10, "s", c->lock_dpms_s);
    it->note = "after locking";
    static const char *osd[] = { "bottom", "top", "center" };
    it = add_item(S_LAPTOP, "readout", "osd position", K_CHOICE);
    choice(it, osd, NULL, 3, osd[c->osd_position]);
    it->note = "volume, brightness and other keys";
    static const char *corners[] = { "top-right", "top-left", "bottom-right", "bottom-left" };
    it = add_item(S_LAPTOP, "notifications", "notify position", K_CHOICE);
    choice(it, corners, NULL, 4, corners[c->notify_corner]);
}

static const char *value_text(const struct item *it, int v, char *buf, size_t len)
{
    switch (it->kind) {
    case K_CHOICE: return it->values[v];
    case K_NUMBER: snprintf(buf, len, "%d", v); return buf;
    default: return v ? "yes" : "no";
    }
}

static bool fields_changed(void)
{
    for (int i = 0; i < S.nitems; i++)
        if (S.items[i].kind == K_FIELD && S.items[i].cur != S.items[i].orig)
            return true;
    return false;
}

static int count_changes(void)
{
    int n = fields_changed();
    for (int i = 0; i < S.nitems; i++)
        if (S.items[i].kind != K_FIELD && S.items[i].cur != S.items[i].orig)
            n++;
    return n;
}

/* The config text with every change applied. */
static char *edited_text(void)
{
    char *text = strdup(S.base);
    char tmp[32];
    for (int i = 0; text && i < S.nitems; i++) {
        const struct item *it = &S.items[i];
        if (it->kind == K_FIELD || it->cur == it->orig)
            continue;
        char *next = cfgedit_set(text, it->key, value_text(it, it->cur, tmp, sizeof tmp));
        free(text);
        text = next;
    }
    if (text && fields_changed()) {
        struct buf v = BUF_INIT;
        for (int i = 0; i < S.nitems; i++)
            if (S.items[i].kind == K_FIELD && S.items[i].cur)
                buf_printf(&v, "%s%s", v.len ? " " : "", field_names[S.items[i].min]);
        char *next = cfgedit_set(text, "bar fields", v.data ? v.data : "");
        buf_free(&v);
        free(text);
        text = next;
    }
    return text;
}

/* ---------- files ---------- */

static bool mkdirs_for(const char *file)
{
    char tmp[4096];
    snprintf(tmp, sizeof tmp, "%s", file);
    for (char *s = tmp + 1; *s; s++) {
        if (*s != '/')
            continue;
        *s = '\0';
        if (mkdir(tmp, 0755) < 0 && errno != EEXIST)
            return false;
        *s = '/';
    }
    return true;
}

static bool write_text(const char *path, const char *text, bool backup)
{
    if (!mkdirs_for(path))
        return false;
    char tmp[4200], bak[4200];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    snprintf(bak, sizeof bak, "%s.bak", path);
    FILE *f = fopen(tmp, "w");
    if (!f)
        return false;
    size_t len = strlen(text);
    bool ok = fwrite(text, 1, len, f) == len;
    ok = fclose(f) == 0 && ok;
    if (ok && backup && access(path, F_OK) == 0)
        ok = rename(path, bak) == 0;
    ok = ok && rename(tmp, path) == 0;
    if (!ok)
        unlink(tmp);
    return ok;
}

static void preview_now(void)
{
    S.dirty = false;
    if (!S.running)
        return;
    if (!count_changes()) {
        if (S.previewing)
            wm_command("preview off");
        S.previewing = false;
        return;
    }
    char *text = edited_text();
    if (text && write_text(S.preview_path, text, false)) {
        char cmd[4300];
        snprintf(cmd, sizeof cmd, "preview \"%s\"", S.preview_path);
        S.previewing = wm_command(cmd);
    }
    free(text);
}

static void end_preview(void)
{
    if (S.previewing)
        wm_command("preview off");
    S.previewing = false;
    unlink(S.preview_path);
}

/* ---------- checks ---------- */

static void add_check(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void add_check(const char *fmt, ...)
{
    if (S.nchecks >= 16)
        return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(S.checks[S.nchecks++], sizeof S.checks[0], fmt, ap);
    va_end(ap);
}

/* Whether logind will set the brightness: a running deckwm knows (it is
 * in a session and logind hasn't refused); otherwise, whether logind
 * runs at all. */
static bool brightness_by_logind(void)
{
    char *reply = NULL;
    if (ipc_send(IPC_GET_DIAG, "", &reply) && reply) {
        const char *err;
        size_t off;
        struct json *j = json_parse(reply, strlen(reply), &err, &off);
        bool yes = !strcmp(json_str(json_path(j, "osd.brightness_via"), ""), "logind");
        json_free(j);
        free(reply);
        return yes;
    }
    free(reply);
    const char *root = getenv("DECKWM_SYSROOT");
    char path[512];
    snprintf(path, sizeof path, "%s/run/systemd/seats", root ? root : "");
    return access(path, F_OK) == 0;
}

static void run_checks(void)
{
    distro_detect(getenv("DECKWM_SYSROOT"), &S.distro);
    add_check("system      %s", S.distro.name);
    static const struct { const char *prog, *what, *without; } tools[] = {
        { "xsecurelock", "locks the screen", "the screen can't lock" },
        { "brightnessctl", "brightness keys", "brightness keys do nothing" },
        { "rfkill", "the Wi-Fi radio key", "the Wi-Fi key does nothing" },
        { "xrandr", "the display key's layouts", "the display key does nothing" },
    };
    const char *missing[8];
    size_t nm = 0;
    for (size_t i = 0; i < sizeof tools / sizeof *tools; i++) {
        /* logind sets the brightness itself; brightnessctl is only the
         * fallback without it. */
        if (!strcmp(tools[i].prog, "brightnessctl") && brightness_by_logind()) {
            add_check("%-4s %-14s %s", "OK", "logind", tools[i].what);
            continue;
        }
        bool ok = desktop_in_path(tools[i].prog);
        add_check("%-4s %-14s %s%s", ok ? "OK" : "--", tools[i].prog,
                  ok ? "" : "missing: ", ok ? tools[i].what : tools[i].without);
        if (!ok)
            missing[nm++] = distro_package(S.distro.family, tools[i].prog);
    }
    static const char *terms[] = { "kitty", "alacritty", "wezterm", "foot", "st", "urxvt",
                                   "xterm" };
    const char *have = NULL;
    for (size_t i = 0; i < sizeof terms / sizeof *terms && !have; i++)
        if (desktop_in_path(terms[i]))
            have = terms[i];
    add_check("%-4s %-14s %s", have ? "OK" : "--", "terminal",
              have ? have : "missing: $mod+Return opens nothing");
    if (!have)
        missing[nm++] = distro_package(S.distro.family, "xterm");
    if (nm) {
        char cmd[256];
        distro_install_command(S.distro.family, missing, nm, cmd, sizeof cmd);
        add_check("%s", "");
        add_check("install them:  %s", cmd);
    }
    add_check("%s", "");
    char *reply = NULL;
    S.running = ipc_send(IPC_GET_VERSION, "", &reply);
    if (S.running)
        add_check("deckwm is running on %s: changes show on screen as you make them",
                  getenv("DISPLAY") ? getenv("DISPLAY") : "this display");
    else
        add_check("deckwm isn't running here: changes apply when it starts");
    free(reply);
}

/* ---------- drawing ---------- */

static int color256(uint32_t rgb)
{
    int r = (int)(rgb >> 16 & 255), g = (int)(rgb >> 8 & 255), b = (int)(rgb & 255);
    static const int lv[] = { 0, 95, 135, 175, 215, 255 };
    int ci[3], cv[3] = { r, g, b };
    for (int k = 0; k < 3; k++) {
        int best = 0;
        for (int i = 1; i < 6; i++)
            if (abs(lv[i] - cv[k]) < abs(lv[best] - cv[k]))
                best = i;
        ci[k] = best;
    }
    int cube = 16 + 36 * ci[0] + 6 * ci[1] + ci[2];
    int dc = abs(lv[ci[0]] - r) + abs(lv[ci[1]] - g) + abs(lv[ci[2]] - b);
    int gray = (r + g + b) / 3, gi = gray < 8 ? 0 : gray > 238 ? 23 : (gray - 8) / 10;
    int gv = 8 + 10 * gi;
    int dg = abs(gv - r) + abs(gv - g) + abs(gv - b);
    return dg < dc ? 232 + gi : cube;
}

/* Terminals with fewer than 256 colors get the hex codes instead. */
static bool can_swatch(void)
{
    return COLORS >= 256 && S.pairs + 2 < COLOR_PAIRS;
}

static void swatch(int y, int x, uint32_t rgb)
{
    if (!can_swatch()) {
        mvprintw(y, x, "#%06x", rgb & 0xffffff);
        return;
    }
    short pair = (short)(++S.pairs + 1);
    init_pair(pair, -1, (short)color256(rgb));
    attron(COLOR_PAIR(pair));
    mvaddstr(y, x, "    ");
    attroff(COLOR_PAIR(pair));
}

static int first_step(void)
{
    return S.first_run ? S_START : S_CHECKS;
}

static int step_items(int step, int *idx, int max)
{
    int n = 0;
    for (int i = 0; i < S.nitems && n < max; i++)
        if (S.items[i].step == step)
            idx[n++] = i;
    return n;
}

static void draw_item(int y, int x, int w, const struct item *it, bool sel)
{
    char val[160], tmp[32];
    if (it->kind == K_CHOICE)
        snprintf(val, sizeof val, "< %s >", it->names ? it->names[it->cur] : it->values[it->cur]);
    else if (it->kind == K_NUMBER)
        snprintf(val, sizeof val, "< %s%s%s >",
                 it->cur == 0 && it->zero ? it->zero : value_text(it, it->cur, tmp, sizeof tmp),
                 it->cur == 0 && it->zero ? "" : " ", it->cur == 0 && it->zero ? "" : it->unit);
    else
        snprintf(val, sizeof val, "[%s]", it->cur ? "x" : " ");
    if (sel)
        attron(A_REVERSE);
    mvprintw(y, x, " %-14s %-*s", it->label, w - 17 > 0 ? w - 17 : 1, val);
    if (sel)
        attroff(A_REVERSE);
    if (it->cur != it->orig)
        mvaddstr(y, x - 2, "*");
}

static void draw_theme_list(int *y, int x, const struct item *it, bool sel)
{
    mvprintw((*y)++, x, " %-14s", it->label);
    for (int i = 0; i < S.nthemes; i++) {
        const struct theme_info *t = &S.themes[i];
        bool on = i == it->cur;
        if (sel && on)
            attron(A_REVERSE);
        mvprintw(*y, x, "   (%c) %-20s %-16s", on ? '*' : ' ', t->name, t->font);
        if (sel && on)
            attroff(A_REVERSE);
        int pitch = can_swatch() ? 5 : 8;
        for (int k = 0; k < 4; k++)
            swatch(*y, x + 46 + k * pitch, t->colors[k]);
        (*y)++;
    }
    attron(A_DIM);
    mvprintw((*y)++, x + 46, can_swatch() ? "back text lbl  alrt"
                                          : "back    text    labels  alert");
    attroff(A_DIM);
}

static void draw(void)
{
    erase();
    S.pairs = 0;
    if (COLS < 80 || LINES < 24) {
        mvprintw(0, 0, "deckwm-setup needs a terminal of at least 80x24 (this one is %dx%d).",
                 COLS, LINES);
        refresh();
        return;
    }
    int nsteps = S_COUNT - first_step();
    int changes = count_changes();
    attron(A_REVERSE | A_BOLD);
    mvhline(0, 0, ' ', COLS);
    mvprintw(0, 1, "DECKWM-SETUP // %s // step %d of %d", S.shown_path,
             S.step - first_step() + 1, nsteps);
    char right[32];
    snprintf(right, sizeof right, "%d change%s", changes, changes == 1 ? "" : "s");
    mvaddstr(0, COLS - 1 - (int)strlen(right), right);
    attroff(A_REVERSE | A_BOLD);

    for (int s = first_step(), y = 2; s < S_COUNT; s++, y++) {
        if (s == S.step)
            attron(A_REVERSE);
        else
            attron(A_DIM);
        mvprintw(y, 1, "%c %d  %-8s", s == S.step ? '>' : ' ', s - first_step() + 1,
                 step_names[s]);
        attroff(A_REVERSE | A_DIM);
    }
    mvvline(1, 16, ACS_VLINE, LINES - 3);

    int x = 19, w = COLS - x - 1, y = 2;
    int idx[MAX_ITEMS];
    int n = step_items(S.step, idx, MAX_ITEMS);
    switch (S.step) {
    case S_START: {
        mvaddstr(y++, x, "No deckwm config of your own yet.");
        y++;
        const char *opts[2] = { "Use the default config", "Set it up step by step" };
        const char *notes[2] = { "the shipped settings (rerun deckwm-setup later)",
                                 "keys, look, bar and laptop, with a live preview" };
        for (int i = 0; i < 2; i++) {
            if (S.sel == i)
                attron(A_REVERSE);
            mvprintw(y, x, " %-26s", opts[i]);
            attroff(A_REVERSE);
            attron(A_DIM);
            mvaddnstr(y, x + 29, notes[i], w - 29);
            attroff(A_DIM);
            y += 2;
        }
        y++;
        attron(A_DIM);
        mvaddnstr(y, x, "Quitting now also writes the default config.", w);
        attroff(A_DIM);
        break;
    }
    case S_CHECKS:
        for (int i = 0; i < S.nchecks; i++)
            mvaddnstr(y++, x, S.checks[i], w);
        break;
    case S_REVIEW: {
        if (!changes) {
            mvaddstr(y++, x, "Nothing changed.");
        } else {
            char a[32], b[32];
            for (int i = 0; i < S.nitems; i++) {
                const struct item *it = &S.items[i];
                if (it->kind == K_FIELD || it->cur == it->orig)
                    continue;
                mvprintw(y++, x, "%-18s %s  ->  %s", it->key,
                         value_text(it, it->orig, a, sizeof a),
                         value_text(it, it->cur, b, sizeof b));
            }
            if (fields_changed()) {
                struct buf v = BUF_INIT;
                for (int i = 0; i < S.nitems; i++)
                    if (S.items[i].kind == K_FIELD && S.items[i].cur)
                        buf_printf(&v, " %s", field_names[S.items[i].min]);
                mvprintw(y++, x, "%-18s", "bar fields");
                mvaddnstr(y - 1, x + 19, v.data ? v.data + 1 : "(none)", w - 19);
                buf_free(&v);
            }
        }
        y++;
        attron(A_DIM);
        mvprintw(y++, x, "Enter or s saves to %s", S.shown_path);
        if (S.existed)
            mvprintw(y++, x, "(the old file is kept as config.bak)");
        attroff(A_DIM);
        break;
    }
    default:
        for (int i = 0; i < n && y < LINES - 3; i++) {
            const struct item *it = &S.items[idx[i]];
            if (it->kind == K_FIELD && (i == 0 || S.items[idx[i - 1]].kind != K_FIELD))
                mvaddstr(y++, x, " fields");
            if (it->list) {
                draw_theme_list(&y, x, it, i == S.sel);
            } else {
                draw_item(y, x + (it->kind == K_FIELD ? 2 : 0), 40, it, i == S.sel);
                char note[96] = "";
                if (it->key && !strcmp(it->key, "font_size"))
                    snprintf(note, sizeof note, "letters about %.1f mm tall",
                             it->cur * 25.4 / 72.0);
                else if (it->note)
                    snprintf(note, sizeof note, "%s", it->note);
                attron(A_DIM);
                mvaddnstr(y, x + 42, note, w - 42);
                attroff(A_DIM);
                y++;
            }
            /* A blank line between settings, where there is room. */
            if (S.step != S_BAR && it->kind != K_FIELD)
                y++;
        }
    }

    mvhline(LINES - 2, 0, ACS_HLINE, COLS);
    if (S.confirm_quit) {
        attron(A_BOLD);
        mvaddnstr(LINES - 1, 1, "Quit without saving? Your changes are dropped. (y/n)", COLS - 2);
        attroff(A_BOLD);
    } else if (S.status[0]) {
        mvaddnstr(LINES - 1, 1, S.status, COLS - 2);
    } else {
        attron(A_DIM);
        mvaddnstr(LINES - 1, 1, S.step == S_START
                  ? "Up/Down choose   Enter go   q quit (writes the default)"
                  : "Up/Down move  Left/Right change  Tab next  Shift+Tab back  "
                    "s save  q quit", COLS - 2);
        attroff(A_DIM);
    }
    refresh();
}

/* ---------- actions ---------- */

static void change(struct item *it, int dir)
{
    if (it->kind == K_CHOICE)
        it->cur = (it->cur + dir + it->n) % it->n;
    else if (it->kind == K_NUMBER) {
        int v = it->cur + dir * it->inc;
        it->cur = v < it->min ? it->min : v > it->max ? it->max : v;
    } else {
        it->cur = !it->cur;
    }
    S.dirty = true;
    S.status[0] = '\0';
}

static bool save(void)
{
    char *text = edited_text();
    bool ok = text && write_text(S.path, text, S.existed);
    free(text);
    if (!ok) {
        snprintf(S.status, sizeof S.status, "cannot write %s: %s", S.shown_path,
                 strerror(errno));
        return false;
    }
    end_preview();
    if (S.running)
        wm_command("reload");
    return true;
}

/* Leaving without saving. With no config at all, the default is written
 * so the next login doesn't ask again. */
static void quit_without_saving(void)
{
    end_preview();
    if (!S.existed && access(S.path, F_OK) != 0) {
        write_text(S.path, deckwm_default_config, false);
        if (S.running)
            wm_command("reload");
    }
}

static void on_signal(int sig)
{
    hangup = 1;
}

static void shown(const char *path, char *out, size_t len)
{
    const char *home = getenv("HOME");
    size_t hl = home ? strlen(home) : 0;
    if (hl > 1 && !strncmp(path, home, hl) && path[hl] == '/')
        snprintf(out, len, "~%s", path + hl);
    else
        snprintf(out, len, "%s", path);
}

static void usage(FILE *out)
{
    fputs("usage: deckwm-setup [--first-run]\n"
          "  Change deckwm's settings in a terminal wizard. Only the lines for the\n"
          "  settings you change are rewritten; the old file is kept as config.bak.\n"
          "  --first-run  ask whether to use the default config first, and write the\n"
          "               default if the wizard is closed (deckwm starts this at a\n"
          "               login without a config)\n", out);
}

int main(int argc, char **argv)
{
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--first-run")) {
            S.first_run = true;
        } else if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) {
            usage(stdout);
            return 0;
        } else {
            usage(stderr);
            return 2;
        }
    }
    setlocale(LC_ALL, "");
    S.path = config_user_path();
    if (!S.path) {
        fputs("deckwm-setup: no $HOME or $XDG_CONFIG_HOME to keep the config in\n", stderr);
        return 1;
    }
    shown(S.path, S.shown_path, sizeof S.shown_path);
    snprintf(S.preview_path, sizeof S.preview_path, "%s.setup-preview", S.path);
    S.base = read_all(S.path);
    S.existed = S.base != NULL;
    if (!S.base)
        S.base = strdup(deckwm_default_config);
    /* A first run with a config already there is just a normal run. */
    if (S.existed)
        S.first_run = false;
    struct config *c = S.existed ? config_load_file(S.path)
                                 : config_load_string(S.base, "<default>");
    if (!c || !S.base)
        return 1;
    scan_themes();
    build_items(c);
    config_free(c);
    run_checks();

    struct sigaction sa = { .sa_handler = on_signal };
    sigaction(SIGHUP, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    initscr();
    raw();
    noecho();
    keypad(stdscr, TRUE);
    curs_set(0);
    if (has_colors()) {
        start_color();
        use_default_colors();
    }
    timeout(150);
    S.step = first_step();
    int result = 0; /* 0 quit, 1 saved, 2 default chosen */
    bool done = false;
    while (!done) {
        if (hangup) {
            quit_without_saving();
            break;
        }
        draw();
        int ch = getch();
        if (ch == ERR) {
            if (S.dirty)
                preview_now();
            continue;
        }
        if (S.confirm_quit) {
            S.confirm_quit = false;
            if (ch == 'y' || ch == 'Y') {
                quit_without_saving();
                done = true;
            }
            continue;
        }
        int idx[MAX_ITEMS];
        int n = S.step == S_START ? 2 : step_items(S.step, idx, MAX_ITEMS);
        struct item *it = S.step != S_START && n ? &S.items[idx[S.sel < n ? S.sel : 0]] : NULL;
        switch (ch) {
        case 'q': case 'Q': case 27: case 3: /* Esc, Ctrl-C */
            if (S.step == S_START || !count_changes()) {
                quit_without_saving();
                done = true;
            } else {
                S.confirm_quit = true;
            }
            break;
        case KEY_UP: case 'k':
            if (S.sel > 0)
                S.sel--;
            break;
        case KEY_DOWN: case 'j':
            if (S.sel + 1 < n)
                S.sel++;
            break;
        case KEY_LEFT: case 'h':
            if (it)
                change(it, -1);
            break;
        case KEY_RIGHT: case 'l':
            if (it)
                change(it, 1);
            break;
        case ' ':
            if (it)
                change(it, 1);
            break;
        case '\t':
            if (S.step > S_START && S.step + 1 < S_COUNT) {
                S.step++;
                S.sel = 0;
            }
            break;
        case KEY_BTAB: case KEY_BACKSPACE: case 127: case 8:
            /* Back a step, as far as the first-run question. */
            if (S.step > first_step()) {
                S.step--;
                S.sel = 0;
            }
            break;
        case 's': case 'S':
            if (S.step != S_START && save()) {
                result = 1;
                done = true;
            }
            break;
        case '\n': case '\r': case KEY_ENTER:
            if (S.step == S_START) {
                if (S.sel == 0) {
                    quit_without_saving(); /* writes the default */
                    result = 2;
                    done = true;
                } else {
                    S.step = S_CHECKS;
                    S.sel = 0;
                }
            } else if (S.step == S_REVIEW) {
                if (save()) {
                    result = 1;
                    done = true;
                }
            } else if (S.step + 1 < S_COUNT) {
                S.step++;
                S.sel = 0;
            }
            break;
        case KEY_RESIZE:
            break;
        default:
            break;
        }
    }
    endwin();
    if (result == 1)
        printf("deckwm-setup: saved %s\n", S.shown_path);
    else if (result == 2 || (!S.existed && access(S.path, F_OK) == 0))
        printf("deckwm-setup: wrote the default config to %s\n", S.shown_path);
    return 0;
}
