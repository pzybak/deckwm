#include "config.h"
#include "bar.h"
#include "buf.h"
#include "words.h"

#include <ctype.h>
#include <errno.h>
#include <glob.h>
#include <libgen.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <xkbcommon/xkbcommon.h>

#define MAX_INCLUDE_DEPTH 10

static config_command_check command_check;

void config_set_command_check(config_command_check fn)
{
    command_check = fn;
}

struct parse_ctx {
    struct config *cfg;
    const char *file;
    int line;
    int depth;
    char **seen;            /* files already included, to stop loops */
    size_t nseen;
};

static void add_error(struct parse_ctx *p, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));

static void add_error(struct parse_ctx *p, const char *fmt, ...)
{
    struct config *c = p->cfg;
    struct config_error *e = realloc(c->errors, (c->nerrors + 1) * sizeof *e);
    if (!e)
        return;
    c->errors = e;
    struct buf b = BUF_INIT;
    va_list ap;
    va_start(ap, fmt);
    char tmp[512];
    vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    buf_puts(&b, tmp);
    c->errors[c->nerrors++] = (struct config_error){
        .file = strdup(p->file), .line = p->line, .msg = buf_steal(&b),
    };
}

static bool push_str(char ***arr, size_t *n, const char *s)
{
    char **a = realloc(*arr, (*n + 1) * sizeof *a);
    if (!a)
        return false;
    *arr = a;
    a[*n] = strdup(s);
    if (!a[*n])
        return false;
    (*n)++;
    return true;
}

/* ---------- variables ---------- */

static void var_set(struct config *c, const char *name, const char *value)
{
    for (size_t i = 0; i < c->nvars; i++) {
        if (!strcmp(c->vars[i].name, name)) {
            free(c->vars[i].value);
            c->vars[i].value = strdup(value);
            return;
        }
    }
    struct config_var *v = realloc(c->vars, (c->nvars + 1) * sizeof *v);
    if (!v)
        return;
    c->vars = v;
    c->vars[c->nvars++] = (struct config_var){ strdup(name), strdup(value) };
}

/* Replace $name with its value wherever a defined variable matches,
 * preferring the longest name. Unknown $words are left alone so they reach
 * the shell in exec lines. */
static char *substitute(const struct config *c, const char *s)
{
    struct buf b = BUF_INIT;
    while (*s) {
        if (*s == '$') {
            size_t best = 0;
            const char *val = NULL;
            for (size_t i = 0; i < c->nvars; i++) {
                size_t n = strlen(c->vars[i].name);
                if (n > best && !strncmp(s, c->vars[i].name, n)) {
                    best = n;
                    val = c->vars[i].value;
                }
            }
            if (val) {
                buf_puts(&b, val);
                s += best;
                continue;
            }
        }
        buf_putc(&b, *s++);
    }
    char *out = buf_steal(&b);
    return out ? out : strdup("");
}

/* ---------- keys ---------- */

static const struct {
    const char *name;
    uint16_t mask;
} modifier_names[] = {
    { "Shift", MOD_SHIFT }, { "Lock", MOD_LOCK },
    { "Control", MOD_CONTROL }, { "Ctrl", MOD_CONTROL },
    { "Mod1", MOD_1 }, { "Alt", MOD_1 },
    { "Mod2", MOD_2 }, { "Mod3", MOD_3 },
    { "Mod4", MOD_4 }, { "Super", MOD_4 },
    { "Mod5", MOD_5 },
};

bool config_parse_keyspec(const char *spec, uint16_t *mods, const char **key,
                          size_t *keylen)
{
    *mods = 0;
    const char *p = spec;
    for (;;) {
        const char *plus = strchr(p, '+');
        /* A trailing "+" alone is the key "plus" written literally. */
        if (!plus || plus[1] == '\0') {
            *key = p;
            *keylen = strlen(p);
            return *keylen > 0;
        }
        size_t n = (size_t)(plus - p);
        bool found = false;
        for (size_t i = 0; i < sizeof modifier_names / sizeof *modifier_names; i++) {
            if (strlen(modifier_names[i].name) == n &&
                !strncasecmp(p, modifier_names[i].name, n)) {
                *mods |= modifier_names[i].mask;
                found = true;
                break;
            }
        }
        if (!found) {
            *key = p;
            *keylen = n;
            return false;
        }
        p = plus + 1;
    }
}

static void add_binding(struct parse_ctx *p, struct words *w, bool by_code)
{
    int i = 1;
    bool release = false;
    while (i < w->n && w->v[i][0] == '-' && w->v[i][1] == '-') {
        if (!strcmp(w->v[i], "--release"))
            release = true;
        else if (strcmp(w->v[i], "--no-startup-id") &&
                 strcmp(w->v[i], "--whole-window"))
            add_error(p, "unknown option %s", w->v[i]);
        i++;
    }
    if (i + 1 >= w->n) {
        add_error(p, "%s needs a key and a command", w->v[0]);
        return;
    }
    const char *spec = w->v[i];
    uint16_t mods;
    const char *key;
    size_t keylen;
    if (!config_parse_keyspec(spec, &mods, &key, &keylen)) {
        add_error(p, "unknown modifier \"%.*s\" in %s", (int)keylen, key, spec);
        return;
    }

    struct binding b = { .release = release, .mods = mods, .by_code = by_code };
    char keyname[64];
    if (keylen >= sizeof keyname) {
        add_error(p, "key name too long in %s", spec);
        return;
    }
    memcpy(keyname, key, keylen);
    keyname[keylen] = '\0';
    if (by_code) {
        char *end;
        long code = strtol(keyname, &end, 10);
        if (*end || code < 8 || code > 255) {
            add_error(p, "bad keycode %s (must be 8-255)", keyname);
            return;
        }
        b.keycode = (uint8_t)code;
    } else {
        xkb_keysym_t sym = xkb_keysym_from_name(keyname, XKB_KEYSYM_NO_FLAGS);
        if (sym == XKB_KEY_NoSymbol)
            sym = xkb_keysym_from_name(keyname, XKB_KEYSYM_CASE_INSENSITIVE);
        if (sym == XKB_KEY_NoSymbol) {
            add_error(p, "unknown key \"%s\"", keyname);
            return;
        }
        b.keysym = sym;
    }

    const char *cmd = words_rest(w, i + 1);
    if (command_check) {
        char *err = NULL;
        if (!command_check(cmd, &err)) {
            add_error(p, "%s: %s", spec, err ? err : "invalid command");
            free(err);
            return;
        }
        free(err);
    }

    struct config *c = p->cfg;
    struct binding *nb = realloc(c->bindings, (c->nbindings + 1) * sizeof *nb);
    if (!nb)
        return;
    c->bindings = nb;
    b.command = strdup(cmd);
    b.file = strdup(p->file);
    b.line = p->line;

    /* A later binding for the same key replaces the earlier one. */
    for (size_t k = 0; k < c->nbindings; k++) {
        struct binding *o = &c->bindings[k];
        if (o->by_code == b.by_code && o->keysym == b.keysym &&
            o->keycode == b.keycode && o->mods == b.mods && o->release == b.release) {
            free(o->command);
            free(o->file);
            *o = b;
            return;
        }
    }
    c->bindings[c->nbindings++] = b;
}

/* ---------- directives ---------- */

static bool parse_file(struct parse_ctx *p, const char *path);
static void parse_text(struct parse_ctx *p, const char *text);

static void do_include(struct parse_ctx *p, const char *pattern)
{
    if (p->depth >= MAX_INCLUDE_DEPTH) {
        add_error(p, "include nested too deeply");
        return;
    }
    char full[4096];
    if (pattern[0] != '/' && pattern[0] != '~') {
        char *dup = strdup(p->file);
        snprintf(full, sizeof full, "%s/%s", dirname(dup), pattern);
        free(dup);
    } else {
        snprintf(full, sizeof full, "%s", pattern);
    }
    glob_t g;
    int rc = glob(full, GLOB_TILDE | GLOB_NOCHECK, NULL, &g);
    if (rc != 0) {
        add_error(p, "include %s: no match", pattern);
        return;
    }
    const char *saved_file = p->file;
    int saved_line = p->line;
    for (size_t i = 0; i < g.gl_pathc; i++) {
        p->depth++;
        bool ok = parse_file(p, g.gl_pathv[i]);
        p->depth--;
        p->file = saved_file;
        p->line = saved_line;
        if (!ok && strchr(pattern, '*') == NULL)
            add_error(p, "include %s: %s", g.gl_pathv[i], strerror(errno));
    }
    globfree(&g);
}

static void parse_grid_max(struct parse_ctx *p, const char *v)
{
    int cols, rows;
    char extra;
    if (sscanf(v, "%dx%d%c", &cols, &rows, &extra) != 2 || cols < 1 || rows < 1 ||
        cols > 64 || rows > 64) {
        add_error(p, "grid.max must look like 8x6 (1-64 each), got \"%s\"", v);
        return;
    }
    p->cfg->grid_cols = cols;
    p->cfg->grid_rows = rows;
}

static void parse_line(struct parse_ctx *p, const char *raw);

static bool parse_dim(const char *s, int *v, bool *pct)
{
    char *end;
    long n = strtol(s, &end, 10);
    *pct = *end == '%';
    if (*pct)
        end++;
    if (*end || n < 1 || (*pct && n > 100) || n > 10000)
        return false;
    *v = (int)n;
    return true;
}

/* ice NAME key KEY [class CLASS] [size WxH] [position top|bottom|center]
 *     exec COMMAND... */
static void parse_ice(struct parse_ctx *p, struct words *w)
{
    struct ice_def d = { .w = 100, .h = 45, .w_pct = true, .h_pct = true, .pos = ICE_TOP };
    const char *key = NULL;
    if (w->n < 2) {
        add_error(p, "ice needs a name");
        return;
    }
    int i = 2;
    for (; i < w->n; i++) {
        const char *k = w->v[i];
        const char *v = i + 1 < w->n ? w->v[i + 1] : NULL;
        if (!strcmp(k, "exec")) {
            if (!v) {
                add_error(p, "ice %s: exec needs a command", w->v[1]);
                return;
            }
            d.exec = (char *)words_rest(w, i + 1);
            break;
        }
        if (!v) {
            add_error(p, "ice %s: %s needs a value", w->v[1], k);
            return;
        }
        i++;
        if (!strcmp(k, "key")) {
            key = v;
        } else if (!strcmp(k, "class")) {
            d.class = (char *)v;
        } else if (!strcmp(k, "size")) {
            char ws[16], hs[16];
            if (sscanf(v, "%15[0-9%%]x%15[0-9%%]", ws, hs) != 2 ||
                !parse_dim(ws, &d.w, &d.w_pct) || !parse_dim(hs, &d.h, &d.h_pct)) {
                add_error(p, "ice %s: size must look like 100%%x45%% or 800x600", w->v[1]);
                return;
            }
        } else if (!strcmp(k, "position")) {
            if (!strcmp(v, "top")) d.pos = ICE_TOP;
            else if (!strcmp(v, "bottom")) d.pos = ICE_BOTTOM;
            else if (!strcmp(v, "center")) d.pos = ICE_CENTER;
            else {
                add_error(p, "ice %s: position is top, bottom or center", w->v[1]);
                return;
            }
        } else {
            add_error(p, "ice %s: unknown option %s", w->v[1], k);
            return;
        }
    }
    if (!d.exec) {
        add_error(p, "ice %s needs exec COMMAND at the end", w->v[1]);
        return;
    }
    struct config *c = p->cfg;
    for (size_t k = 0; k < c->nice; k++) {
        if (!strcmp(c->ice[k].name, w->v[1])) {
            add_error(p, "ice %s is defined twice", w->v[1]);
            return;
        }
    }
    struct ice_def *arr = realloc(c->ice, (c->nice + 1) * sizeof *arr);
    if (!arr)
        return;
    c->ice = arr;
    d.name = strdup(w->v[1]);
    d.exec = strdup(d.exec);
    d.class = d.class ? strdup(d.class) : NULL;
    c->ice[c->nice++] = d;
    if (key) {
        /* The key is an ordinary binding to "ice NAME". */
        char line[256];
        snprintf(line, sizeof line, "bindsym %s ice %s", key, d.name);
        parse_line(p, line);
    }
}

static struct output_cfg *output_cfg(struct config *c, const char *name)
{
    for (size_t i = 0; i < c->noutputs; i++)
        if (!strcmp(c->outputs[i].name, name))
            return &c->outputs[i];
    struct output_cfg *a = realloc(c->outputs, (c->noutputs + 1) * sizeof *a);
    if (!a)
        return NULL;
    c->outputs = a;
    a[c->noutputs] = (struct output_cfg){ .name = strdup(name), .bar_side = -1 };
    return &a[c->noutputs++];
}

/* bar position SIDE | bar fields F... | bar seconds yes|no | bar date yes|no */
static void parse_bar(struct parse_ctx *p, struct words *w)
{
    struct bar_cfg *b = &p->cfg->bar;
    const char *what = w->n > 1 ? w->v[1] : "";
    if (!strcmp(what, "position") && w->n == 3) {
        enum bar_side s;
        if (!bar_side_from_name(w->v[2], &s))
            add_error(p, "bar position is top, bottom, left, right or none");
        else
            b->side = s;
    } else if (!strcmp(what, "fields") && w->n >= 2) {
        b->nfields = 0;
        for (int i = 2; i < w->n && b->nfields < 16; i++) {
            enum bar_field f;
            if (!bar_field_from_name(w->v[i], &f))
                add_error(p, "unknown bar field \"%s\" (grid cpu mem disk temp wifi vpn "
                             "battery volume brightness notifications clock tray)", w->v[i]);
            else
                b->fields[b->nfields++] = f;
        }
    } else if ((!strcmp(what, "seconds") || !strcmp(what, "date")) && w->n == 3 &&
               (!strcmp(w->v[2], "yes") || !strcmp(w->v[2], "no"))) {
        bool on = !strcmp(w->v[2], "yes");
        if (!strcmp(what, "seconds"))
            b->seconds = on;
        else
            b->date = on;
    } else {
        add_error(p, "usage: bar position SIDE | bar fields ... | bar seconds yes|no | "
                     "bar date yes|no");
    }
}

/* output NAME scale X */
static void parse_output(struct parse_ctx *p, struct words *w)
{
    if (w->n < 4) {
        add_error(p, "usage: output NAME scale X | output NAME bar SIDE");
        return;
    }
    struct output_cfg *o = output_cfg(p->cfg, w->v[1]);
    if (!o)
        return;
    for (int i = 2; i + 1 < w->n; i += 2) {
        if (!strcmp(w->v[i], "bar")) {
            enum bar_side s;
            if (!bar_side_from_name(w->v[i + 1], &s))
                add_error(p, "output bar is top, bottom, left, right or none");
            else
                o->bar_side = s;
        } else if (!strcmp(w->v[i], "scale")) {
            char *end;
            double s = strtod(w->v[i + 1], &end);
            if (*end || s < 0.5 || s > 4)
                add_error(p, "output scale must be between 0.5 and 4");
            else
                o->scale = s;
        } else {
            add_error(p, "output %s: unknown setting %s", w->v[1], w->v[i]);
        }
    }
}

static uint16_t parse_modifier(const char *s)
{
    uint16_t mods;
    const char *key;
    size_t len;
    /* "Mod4" parses as a key name with no modifiers; append a key. */
    char tmp[64];
    snprintf(tmp, sizeof tmp, "%s+x", s);
    if (!config_parse_keyspec(tmp, &mods, &key, &len) || !mods)
        return 0;
    return mods;
}

static void parse_line(struct parse_ctx *p, const char *raw)
{
    struct config *c = p->cfg;
    const char *s = raw;
    while (*s == ' ' || *s == '\t')
        s++;
    if (!*s || *s == '#')
        return;

    /* `set` defines a variable; its value may use earlier variables. */
    if (!strncmp(s, "set ", 4) || !strncmp(s, "set\t", 4)) {
        const char *q = s + 4;
        while (*q == ' ' || *q == '\t')
            q++;
        size_t n = strcspn(q, " \t");
        if (q[0] != '$' || n < 2) {
            add_error(p, "set needs a $name and a value");
            return;
        }
        char name[128];
        if (n >= sizeof name) {
            add_error(p, "variable name too long");
            return;
        }
        memcpy(name, q, n);
        name[n] = '\0';
        q += n;
        while (*q == ' ' || *q == '\t')
            q++;
        char *val = substitute(c, q);
        size_t vl = strlen(val);
        while (vl && (val[vl - 1] == ' ' || val[vl - 1] == '\t'))
            val[--vl] = '\0';
        var_set(c, name, val);
        free(val);
        return;
    }

    char *line = substitute(c, s);
    /* Profile lines have their own syntax (layouts can be long). */
    char first[16];
    size_t fl = strcspn(line, " \t");
    snprintf(first, sizeof first, "%.*s", (int)(fl < sizeof first ? fl : sizeof first - 1),
             line);
    if (fl < sizeof first && profile_is_directive(first)) {
        char perr[256];
        if (!profile_parse_line(&c->profile, line, perr, sizeof perr))
            add_error(p, "%s", perr);
        free(line);
        return;
    }
    struct words w;
    const char *err = NULL;
    if (!words_split(line, (size_t)-1, &w, &err)) {
        add_error(p, "%s", err);
        words_free(&w);
        free(line);
        return;
    }
    /* A line made only of variables that expand to nothing has no words;
     * treat it like a blank line. */
    if (!w.n) {
        words_free(&w);
        free(line);
        return;
    }
    const char *d = w.v[0];

    if (!strcmp(d, "bindsym")) {
        add_binding(p, &w, false);
    } else if (!strcmp(d, "bindcode")) {
        add_binding(p, &w, true);
    } else if (!strcmp(d, "exec") || !strcmp(d, "exec_always")) {
        int i = 1;
        if (i < w.n && !strcmp(w.v[i], "--no-startup-id"))
            i++;
        if (i >= w.n) {
            add_error(p, "%s needs a command", d);
        } else if (!strcmp(d, "exec")) {
            push_str(&c->exec, &c->nexec, words_rest(&w, i));
        } else {
            push_str(&c->exec_always, &c->nexec_always, words_rest(&w, i));
        }
    } else if (!strcmp(d, "include")) {
        if (w.n != 2)
            add_error(p, "include needs one path");
        else
            do_include(p, w.v[1]);
    } else if (!strcmp(d, "grid.max")) {
        if (w.n != 2)
            add_error(p, "grid.max needs one value like 8x6");
        else
            parse_grid_max(p, w.v[1]);
    } else if (!strcmp(d, "output")) {
        parse_output(p, &w);
    } else if (!strcmp(d, "bar")) {
        parse_bar(p, &w);
    } else if (!strcmp(d, "tray")) {
        /* tray CLASS original: this app's icon keeps its own colors. */
        if (w.n != 3 || strcmp(w.v[2], "original"))
            add_error(p, "usage: tray CLASS original");
        else
            push_str(&c->bar.tray_original, &c->bar.ntray_original, w.v[1]);
    } else if (!strcmp(d, "ice")) {
        parse_ice(p, &w);
    } else if (!strcmp(d, "floating_modifier")) {
        uint16_t m = w.n == 2 ? parse_modifier(w.v[1]) : 0;
        if (!m)
            add_error(p, "floating_modifier takes a modifier such as Mod4");
        else
            c->floating_modifier = m;
    } else if (!strcmp(d, "font")) {
        /* font NAME... : any installed font, overriding the theme's. */
        if (w.n < 2) {
            add_error(p, "font needs a name, e.g. font VT323");
        } else {
            free(c->font);
            c->font = strdup(words_rest(&w, 1));
        }
    } else if (!strcmp(d, "font_size")) {
        char *end = NULL;
        double pt = w.n == 2 ? strtod(w.v[1], &end) : 0;
        if (!end || *end || pt < 5 || pt > 30)
            add_error(p, "font_size takes points between 5 and 30, e.g. font_size 9");
        else
            c->font_size = pt;
    } else if (!strcmp(d, "compositor")) {
        if (w.n != 2 || (strcmp(w.v[1], "yes") && strcmp(w.v[1], "no")))
            add_error(p, "compositor takes yes or no");
        else
            c->compositor = !strcmp(w.v[1], "yes");
    } else if (!strcmp(d, "compositor_backend")) {
        if (w.n != 2 || (strcmp(w.v[1], "auto") && strcmp(w.v[1], "pixmap") &&
                         strcmp(w.v[1], "copy")))
            add_error(p, "compositor_backend takes auto, pixmap or copy");
        else
            snprintf(c->compositor_backend, sizeof c->compositor_backend, "%s", w.v[1]);
    } else if (!strcmp(d, "effects") || !strcmp(d, "effects_windows")) {
        if (w.n != 2 || (strcmp(w.v[1], "yes") && strcmp(w.v[1], "no")))
            add_error(p, "%s takes yes or no", d);
        else if (!strcmp(d, "effects"))
            c->effects = !strcmp(w.v[1], "yes");
        else
            c->effects_windows = !strcmp(w.v[1], "yes");
    } else if (!strcmp(d, "effects_battery") || !strcmp(d, "animation_ms")) {
        bool batt = !strcmp(d, "effects_battery");
        int max = batt ? 100 : 1000;
        char *end = NULL;
        long v = w.n == 2 ? strtol(w.v[1], &end, 10) : -1;
        if (!end || *end || v < 0 || v > max)
            add_error(p, batt ? "effects_battery takes a percentage 0-100 (0 = never)"
                              : "animation_ms takes 0-1000 (0 = no animation)");
        else if (batt)
            c->effects_battery = (int)v;
        else
            c->animation_ms = (int)v;
    } else if (!strcmp(d, "osd")) {
        /* osd position bottom|top|center | osd timeout MS */
        char *end = NULL;
        long ms = w.n == 3 ? strtol(w.v[2], &end, 10) : -1;
        if (w.n == 3 && !strcmp(w.v[1], "position") &&
            (!strcmp(w.v[2], "bottom") || !strcmp(w.v[2], "top") || !strcmp(w.v[2], "center")))
            c->osd_position = !strcmp(w.v[2], "bottom") ? OSD_BOTTOM
                            : !strcmp(w.v[2], "top") ? OSD_TOP : OSD_CENTER;
        else if (w.n == 3 && !strcmp(w.v[1], "timeout") && end && !*end && ms >= 300 &&
                 ms <= 10000)
            c->osd_timeout_ms = (int)ms;
        else
            add_error(p, "usage: osd position bottom|top|center | osd timeout 300-10000");
    } else if (!strcmp(d, "lock")) {
        /* lock idle MINUTES (0 = never) | lock dpms SECONDS */
        char *end = NULL;
        long v = w.n == 3 ? strtol(w.v[2], &end, 10) : -1;
        bool num = end && end != w.v[2] && !*end;
        if (w.n == 3 && !strcmp(w.v[1], "idle") && num && v >= 0 && v <= 1440)
            c->lock_idle_min = (int)v;
        else if (w.n == 3 && !strcmp(w.v[1], "dpms") && num && v >= 5 && v <= 86400)
            c->lock_dpms_s = (int)v;
        else
            add_error(p, "usage: lock idle 0-1440 (minutes, 0 = never) | lock dpms 5-86400 "
                         "(seconds)");
    } else if (!strcmp(d, "notify")) {
        /* notify position top-right|top-left|bottom-right|bottom-left | notify timeout MS */
        static const char *const corners[] = { "top-right", "top-left", "bottom-right",
                                               "bottom-left" };
        int corner = -1;
        for (int i = 0; w.n == 3 && i < 4; i++)
            if (!strcmp(w.v[2], corners[i]))
                corner = i;
        char *end = NULL;
        long ms = w.n == 3 ? strtol(w.v[2], &end, 10) : -1;
        if (w.n == 3 && !strcmp(w.v[1], "position") && corner >= 0)
            c->notify_corner = corner;
        else if (w.n == 3 && !strcmp(w.v[1], "timeout") && end && !*end && ms >= 1000 &&
                 ms <= 120000)
            c->notify_timeout_ms = (int)ms;
        else
            add_error(p, "usage: notify position top-right|top-left|bottom-right|bottom-left"
                         " | notify timeout 1000-120000");
    } else if (!strcmp(d, "console")) {
        /* console width 50% | console width 900px | console rows 8 */
        char *end = NULL;
        long v = w.n == 3 ? strtol(w.v[2], &end, 10) : -1;
        if (w.n == 3 && !strcmp(w.v[1], "width") && end && end != w.v[2] &&
            ((!strcmp(end, "%") && v >= 10 && v <= 100) ||
             ((!strcmp(end, "px") || !*end) && v >= 200 && v <= 10000))) {
            c->console_w = (int)v;
            c->console_w_pct = *end == '%';
        } else if (w.n == 3 && !strcmp(w.v[1], "rows") && end && !*end && v >= 1 && v <= 50) {
            c->console_rows = (int)v;
        } else {
            add_error(p, "usage: console width 10-100%% | console width 200-10000px | "
                         "console rows 1-50");
        }
    } else if (!strcmp(d, "boot")) {
        if (w.n != 2 || (strcmp(w.v[1], "yes") && strcmp(w.v[1], "no")))
            add_error(p, "boot takes yes or no");
        else
            c->boot = !strcmp(w.v[1], "yes");
    } else if (!strcmp(d, "focus_follows_mouse")) {
        if (w.n != 2 || (strcmp(w.v[1], "yes") && strcmp(w.v[1], "no")))
            add_error(p, "focus_follows_mouse takes yes or no");
        else
            c->focus_follows_mouse = !strcmp(w.v[1], "yes");
    } else if (!strcmp(d, "theme")) {
        if (w.n != 2) {
            add_error(p, "theme needs one name");
        } else {
            free(c->theme);
            c->theme = strdup(w.v[1]);
        }
    } else {
        add_error(p, "unknown directive \"%s\"", d);
    }
    words_free(&w);
    free(line);
}

static void parse_text(struct parse_ctx *p, const char *text)
{
    struct buf logical = BUF_INIT;
    int line_no = 0, start_line = 0;
    const char *s = text;
    while (*s) {
        const char *nl = strchr(s, '\n');
        size_t n = nl ? (size_t)(nl - s) : strlen(s);
        line_no++;
        if (!logical.len)
            start_line = line_no;
        size_t m = n;
        if (m && s[m - 1] == '\r')
            m--;
        /* A trailing backslash continues the line. */
        bool cont = m && s[m - 1] == '\\';
        buf_append(&logical, s, cont ? m - 1 : m);
        if (!cont) {
            p->line = start_line;
            parse_line(p, logical.data ? logical.data : "");
            buf_clear(&logical);
        }
        s += n;
        if (*s == '\n')
            s++;
    }
    if (logical.len) {
        p->line = start_line;
        parse_line(p, logical.data);
    }
    buf_free(&logical);
}

static char *read_file(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f)
        return NULL;
    struct buf b = BUF_INIT;
    char tmp[4096];
    size_t n;
    while ((n = fread(tmp, 1, sizeof tmp, f)) > 0)
        buf_append(&b, tmp, n);
    int err = ferror(f);
    fclose(f);
    if (err) {
        buf_free(&b);
        errno = EIO;
        return NULL;
    }
    char *out = buf_steal(&b);
    return out ? out : strdup("");
}

static bool parse_file(struct parse_ctx *p, const char *path)
{
    char *real = realpath(path, NULL);
    const char *key = real ? real : path;
    for (size_t i = 0; i < p->nseen; i++) {
        if (!strcmp(p->seen[i], key)) {
            add_error(p, "include loop: %s already included", path);
            free(real);
            return true;
        }
    }
    char *text = read_file(path);
    if (!text) {
        int e = errno;
        free(real);
        errno = e;
        return false;
    }
    push_str(&p->seen, &p->nseen, key);
    free(real);
    p->file = path;
    parse_text(p, text);
    free(text);
    return true;
}

static struct config *config_new(void)
{
    struct config *c = calloc(1, sizeof *c);
    if (!c)
        return NULL;
    c->grid_cols = 8;
    c->grid_rows = 6;
    c->theme = strdup("phosphor-green");
    c->focus_follows_mouse = true;
    c->floating_modifier = MOD_4;
    c->compositor = true;
    c->effects = true;
    c->effects_battery = 20;
    c->animation_ms = 150;
    c->console_w = 50;
    c->console_w_pct = true;
    c->console_rows = 8;
    c->osd_position = OSD_BOTTOM;
    c->osd_timeout_ms = 1500;
    c->notify_corner = 0;       /* top-right */
    c->notify_timeout_ms = 5000;
    c->lock_idle_min = 10;
    c->lock_dpms_s = 60;
    profile_init(&c->profile);
    c->boot = true;
    c->font_size = 9;
    /* The agreed default bar: grid, Wi-Fi, battery, volume, clock. */
    c->bar.side = BAR_TOP;
    /* MSG only shows when there are missed notifications or DND is on. */
    static const int def[] = { BF_GRID, BF_NOTIFY, BF_WIFI, BF_BATTERY, BF_VOLUME, BF_CLOCK,
                               BF_TRAY };
    memcpy(c->bar.fields, def, sizeof def);
    c->bar.nfields = (int)(sizeof def / sizeof *def);
    /* HH:MM: the clock then wakes once a minute instead of every second. */
    c->bar.seconds = false;
    c->bar.date = true;
    snprintf(c->compositor_backend, sizeof c->compositor_backend, "auto");
    return c;
}

static void free_seen(struct parse_ctx *p)
{
    for (size_t i = 0; i < p->nseen; i++)
        free(p->seen[i]);
    free(p->seen);
}

struct config *config_load_file(const char *path)
{
    struct config *c = config_new();
    if (!c)
        return NULL;
    c->path = strdup(path);
    struct parse_ctx p = { .cfg = c, .file = path };
    if (!parse_file(&p, path)) {
        p.file = path;
        p.line = 0;
        add_error(&p, "cannot read config: %s", strerror(errno));
    }
    free_seen(&p);
    return c;
}

struct config *config_load_string(const char *text, const char *name)
{
    struct config *c = config_new();
    if (!c)
        return NULL;
    struct parse_ctx p = { .cfg = c, .file = name };
    parse_text(&p, text);
    free_seen(&p);
    return c;
}

void config_free(struct config *c)
{
    if (!c)
        return;
    for (size_t i = 0; i < c->nbindings; i++) {
        free(c->bindings[i].command);
        free(c->bindings[i].file);
    }
    free(c->bindings);
    for (size_t i = 0; i < c->nexec; i++)
        free(c->exec[i]);
    free(c->exec);
    for (size_t i = 0; i < c->nexec_always; i++)
        free(c->exec_always[i]);
    free(c->exec_always);
    for (size_t i = 0; i < c->nvars; i++) {
        free(c->vars[i].name);
        free(c->vars[i].value);
    }
    free(c->vars);
    for (size_t i = 0; i < c->nerrors; i++) {
        free(c->errors[i].file);
        free(c->errors[i].msg);
    }
    free(c->errors);
    for (size_t i = 0; i < c->nice; i++) {
        free(c->ice[i].name);
        free(c->ice[i].exec);
        free(c->ice[i].class);
    }
    free(c->ice);
    for (size_t i = 0; i < c->noutputs; i++)
        free(c->outputs[i].name);
    free(c->outputs);
    for (size_t i = 0; i < c->bar.ntray_original; i++)
        free(c->bar.tray_original[i]);
    free(c->bar.tray_original);
    profile_free(&c->profile);
    free(c->font);
    free(c->theme);
    free(c->path);
    free(c);
}

bool config_load_profile(struct config *c, const char *path)
{
    /* The config's `profile timeout` stays unless the file sets one. */
    int timeout = c->profile.timeout_s;
    profile_free(&c->profile);
    c->profile.timeout_s = timeout;
    struct parse_ctx p = { .cfg = c, .file = path };
    bool ok = parse_file(&p, path);
    free_seen(&p);
    return ok;
}

static char *user_file(const char *name)
{
    const char *xdg = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    char *p = NULL;
    if (xdg && *xdg) {
        if (asprintf(&p, "%s/deckwm/%s", xdg, name) < 0)
            p = NULL;
    } else if (home && *home) {
        if (asprintf(&p, "%s/.config/deckwm/%s", home, name) < 0)
            p = NULL;
    }
    return p;
}

char *config_profile_path(void)
{
    return user_file("profile");
}

char *config_user_path(void)
{
    return user_file("config");
}

static char *try_path(const char *base, const char *suffix)
{
    if (!base || !*base)
        return NULL;
    char *p = NULL;
    if (asprintf(&p, "%s%s", base, suffix) < 0)
        return NULL;
    if (access(p, R_OK) == 0)
        return p;
    free(p);
    return NULL;
}

char *config_find(void)
{
    char *p;
    if ((p = try_path(getenv("XDG_CONFIG_HOME"), "/deckwm/config")))
        return p;
    if ((p = try_path(getenv("HOME"), "/.config/deckwm/config")))
        return p;
    const char *dirs = getenv("XDG_CONFIG_DIRS");
    if (!dirs || !*dirs)
        dirs = "/etc/xdg";
    char *dup = strdup(dirs);
    char *save = NULL;
    for (char *d = strtok_r(dup, ":", &save); d; d = strtok_r(NULL, ":", &save)) {
        if ((p = try_path(d, "/deckwm/config"))) {
            free(dup);
            return p;
        }
    }
    free(dup);
    return NULL;
}
