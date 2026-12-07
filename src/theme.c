#include "theme.h"
#include "buf.h"
#include "log.h"
#include "words.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const char *const field_names[F_COUNT] = {
    "tag", "class", "title", "pid", "cpu", "mem", "io", "size",
};

const char *field_name(enum field f)
{
    return f < F_COUNT ? field_names[f] : "?";
}

static void defaults(struct theme *t)
{
    t->font = strdup("VT323");
    t->shape = FRAME_SQUARE;
    t->chamfer = 8;
    t->border = 1;
    t->gap = 8;
    t->pad = 6;
    snprintf(t->separator, sizeof t->separator, " \xe2\x96\x91 ");
    snprintf(t->title_separator, sizeof t->title_separator, " :: ");
    t->background = 0x010803;
    t->grid = THEME_NONE;
    t->footer = 0x1c8a3a;
    t->alert = 0x33ff66;
    t->focused = (struct state_colors){ 0x33ff66, THEME_NONE, 0x33ff66, 0x33ff66, 0x010803 };
    t->unfocused = (struct state_colors){ 0x1c8a3a, THEME_NONE, 0x1c8a3a, THEME_NONE, 0x1c8a3a };
    t->urgent = (struct state_colors){ 0x33ff66, 0x0f5522, 0x33ff66, 0x33ff66, 0x010803 };
    t->header_left = (struct field_list){ { F_TAG, F_CLASS, F_TITLE }, 3 };
    t->header_right = (struct field_list){ { F_PID, F_CPU, F_MEM }, 3 };
    t->footer_right = (struct field_list){ { F_SIZE }, 1 };
    t->tag = TAG_INVERTED;
    t->bar_bg = 0x010803;
    t->bar_text = 0x33ff66;
    t->bar_label = 0x1c8a3a;
    t->bar_border = 0x33ff66;
    t->tray_recolor = true;
    t->alert_cpu = 50;
    t->alert_mem_mb = 2048;
    t->alert_io_kbs = 20480;
}

struct pctx {
    char **errs;
    size_t max, *n;
    int line;
};

static void err(struct pctx *p, const char *fmt, const char *arg)
{
    if (*p->n >= p->max)
        return;
    char msg[256], *out = NULL;
    snprintf(msg, sizeof msg, fmt, arg);
    if (asprintf(&out, "line %d: %s", p->line, msg) >= 0)
        p->errs[(*p->n)++] = out;
}

static bool parse_color(const char *s, uint32_t *out)
{
    if (!strcmp(s, "none")) {
        *out = THEME_NONE;
        return true;
    }
    if (s[0] != '#' || strlen(s) != 7)
        return false;
    char *end;
    unsigned long v = strtoul(s + 1, &end, 16);
    if (*end)
        return false;
    *out = (uint32_t)v;
    return true;
}

static uint32_t *color_slot(struct theme *t, const char *role)
{
    static const struct {
        const char *name;
        size_t off;
    } plain[] = {
        { "background", offsetof(struct theme, background) },
        { "grid", offsetof(struct theme, grid) },
        { "footer", offsetof(struct theme, footer) },
        { "alert", offsetof(struct theme, alert) },
        { "bar.background", offsetof(struct theme, bar_bg) },
        { "bar.text", offsetof(struct theme, bar_text) },
        { "bar.label", offsetof(struct theme, bar_label) },
        { "bar.border", offsetof(struct theme, bar_border) },
    };
    for (size_t i = 0; i < sizeof plain / sizeof *plain; i++)
        if (!strcmp(role, plain[i].name))
            return (uint32_t *)(void *)((char *)t + plain[i].off);
    struct state_colors *st = NULL;
    const char *dot = strchr(role, '.');
    if (!dot)
        return NULL;
    size_t n = (size_t)(dot - role);
    if (n == 7 && !strncmp(role, "focused", 7)) st = &t->focused;
    else if (n == 9 && !strncmp(role, "unfocused", 9)) st = &t->unfocused;
    else if (n == 6 && !strncmp(role, "urgent", 6)) st = &t->urgent;
    if (!st)
        return NULL;
    const char *part = dot + 1;
    if (!strcmp(part, "border")) return &st->border;
    if (!strcmp(part, "header")) return &st->header;
    if (!strcmp(part, "text")) return &st->text;
    if (!strcmp(part, "tag")) return &st->tag;
    if (!strcmp(part, "tagtext")) return &st->tagtext;
    return NULL;
}

static bool parse_fields(struct words *w, struct field_list *out, struct pctx *p)
{
    out->n = 0;
    for (int i = 1; i < w->n; i++) {
        if (!strcmp(w->v[i], "none"))
            continue;
        int f = -1;
        for (int k = 0; k < F_COUNT; k++)
            if (!strcmp(w->v[i], field_names[k]))
                f = k;
        if (f < 0) {
            err(p, "unknown field \"%s\" (tag class title pid cpu mem io size)", w->v[i]);
            return false;
        }
        if (out->n < THEME_MAX_FIELDS)
            out->f[out->n++] = (enum field)f;
    }
    return true;
}

static bool parse_int(const char *s, int lo, int hi, int *out)
{
    char *end;
    long v = strtol(s, &end, 10);
    if (*end || v < lo || v > hi)
        return false;
    *out = (int)v;
    return true;
}

static bool parse_num(const char *s, double lo, double hi, double *out)
{
    char *end;
    double v = strtod(s, &end);
    if (*end || v < lo || v > hi)
        return false;
    *out = v;
    return true;
}

static void parse_line(struct theme *t, char *line, struct pctx *p)
{
    char *s = line;
    while (*s == ' ' || *s == '\t')
        s++;
    if (!*s || *s == '#')
        return;
    struct words w;
    const char *werr;
    if (!words_split(s, (size_t)-1, &w, &werr)) {
        err(p, "%s", werr);
        words_free(&w);
        return;
    }
    const char *k = w.v[0];
    const char *v = w.n > 1 ? w.v[1] : "";
    if (!strcmp(k, "name")) {
        /* informational; the file name is what `theme` refers to */
    } else if (!strcmp(k, "font")) {
        free(t->font);
        t->font = strdup(words_rest(&w, 1));
    } else if (!strcmp(k, "color") && w.n == 3) {
        uint32_t *slot = color_slot(t, w.v[1]);
        if (!slot)
            err(p, "unknown color role \"%s\"", w.v[1]);
        else if (!parse_color(w.v[2], slot))
            err(p, "colors look like #33ff66 (or none), got \"%s\"", w.v[2]);
    } else if (!strcmp(k, "frame")) {
        if (!strcmp(v, "square")) t->shape = FRAME_SQUARE;
        else if (!strcmp(v, "chamfer")) t->shape = FRAME_CHAMFER;
        else err(p, "frame is square or chamfer, got \"%s\"", v);
    } else if (!strcmp(k, "chamfer")) {
        if (!parse_int(v, 0, 64, &t->chamfer)) err(p, "chamfer takes 0-64 px, got \"%s\"", v);
    } else if (!strcmp(k, "border")) {
        if (!parse_int(v, 0, 16, &t->border)) err(p, "border takes 0-16 px, got \"%s\"", v);
    } else if (!strcmp(k, "gap")) {
        if (!parse_int(v, 0, 64, &t->gap)) err(p, "gap takes 0-64 px, got \"%s\"", v);
    } else if (!strcmp(k, "padding")) {
        if (!parse_int(v, 0, 32, &t->pad)) err(p, "padding takes 0-32 px, got \"%s\"", v);
    } else if (!strcmp(k, "grid")) {
        if (!parse_int(v, 0, 512, &t->grid_step)) err(p, "grid takes a spacing in px, got \"%s\"", v);
    } else if (!strcmp(k, "separator")) {
        snprintf(t->separator, sizeof t->separator, "%s", v);
    } else if (!strcmp(k, "title_separator")) {
        snprintf(t->title_separator, sizeof t->title_separator, "%s", v);
    } else if (!strcmp(k, "tray_recolor")) {
        if (strcmp(v, "yes") && strcmp(v, "no"))
            err(p, "tray_recolor takes yes or no, got \"%s\"", v);
        t->tray_recolor = !strcmp(v, "yes");
    } else if (!strcmp(k, "class_case")) {
        t->uppercase_class = !strcmp(v, "upper");
    } else if (!strcmp(k, "tag")) {
        if (!strcmp(v, "inverted")) t->tag = TAG_INVERTED;
        else if (!strcmp(v, "plain")) t->tag = TAG_PLAIN;
        else err(p, "tag is inverted or plain, got \"%s\"", v);
    } else if (!strcmp(k, "header.left")) {
        parse_fields(&w, &t->header_left, p);
    } else if (!strcmp(k, "header.right")) {
        parse_fields(&w, &t->header_right, p);
    } else if (!strcmp(k, "footer.right")) {
        parse_fields(&w, &t->footer_right, p);
    } else if (!strcmp(k, "alert") && w.n == 3) {
        double *slot = !strcmp(v, "cpu") ? &t->alert_cpu : !strcmp(v, "mem") ? &t->alert_mem_mb
                     : !strcmp(v, "io") ? &t->alert_io_kbs : NULL;
        if (!slot)
            err(p, "alert takes cpu, mem or io, got \"%s\"", v);
        else if (!parse_num(w.v[2], 0, 1e9, slot))
            err(p, "alert threshold must be a number, got \"%s\"", w.v[2]);
    } else if (!strcmp(k, "effect") && w.n == 3) {
        double *slot = !strcmp(v, "scanlines") ? &t->scanlines : !strcmp(v, "glow") ? &t->glow
                     : !strcmp(v, "vignette") ? &t->vignette : NULL;
        if (!slot)
            err(p, "effect takes scanlines, glow or vignette, got \"%s\"", v);
        else if (!parse_num(w.v[2], 0, 10, slot))
            err(p, "effect strength must be 0-10, got \"%s\"", w.v[2]);
    } else {
        err(p, "unknown setting \"%s\"", k);
    }
    words_free(&w);
}

struct theme *theme_parse(const char *text, const char *name, char **errs,
                          size_t maxerrs, size_t *nerrs)
{
    struct theme *t = calloc(1, sizeof *t);
    if (!t)
        return NULL;
    defaults(t);
    t->name = strdup(name);
    size_t dummy = 0;
    struct pctx p = { errs, errs ? maxerrs : 0, nerrs ? nerrs : &dummy, 0 };
    *p.n = 0;
    const char *s = text;
    while (*s) {
        const char *nl = strchr(s, '\n');
        size_t n = nl ? (size_t)(nl - s) : strlen(s);
        char *line = strndup(s, n);
        p.line++;
        if (line) {
            if (n && line[n - 1] == '\r')
                line[n - 1] = '\0';
            parse_line(t, line, &p);
            free(line);
        }
        s += n;
        if (*s)
            s++;
    }
    return t;
}

void theme_free(struct theme *t)
{
    if (!t)
        return;
    free(t->name);
    free(t->font);
    free(t);
}

struct theme *theme_fallback(void)
{
    return theme_parse("", "phosphor-green", NULL, 0, NULL);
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
    char *out = buf_steal(&b);
    return out ? out : strdup("");
}

struct theme *theme_load(const char *name)
{
    if (strchr(name, '/') || !*name) {
        log_warn("theme names can't contain '/': %s", name);
        return NULL;
    }
    char path[1024];
    const char *home = getenv("XDG_CONFIG_HOME"), *h = getenv("HOME");
    const char *dirs[4];
    char userdir[512] = "";
    if (home && *home)
        snprintf(userdir, sizeof userdir, "%s/deckwm/themes", home);
    else if (h)
        snprintf(userdir, sizeof userdir, "%s/.config/deckwm/themes", h);
    dirs[0] = userdir;
    dirs[1] = getenv("DECKWM_THEME_DIR");
    dirs[2] = DECKWM_THEME_DIR;
    dirs[3] = DECKWM_SOURCE_THEME_DIR;
    for (int i = 0; i < 4; i++) {
        if (!dirs[i] || !*dirs[i])
            continue;
        snprintf(path, sizeof path, "%s/%s.theme", dirs[i], name);
        char *text = read_all(path);
        if (!text)
            continue;
        char *errs[16];
        size_t n = 0;
        struct theme *t = theme_parse(text, name, errs, 16, &n);
        free(text);
        for (size_t k = 0; k < n; k++) {
            log_warn("%s: %s", path, errs[k]);
            free(errs[k]);
        }
        log_info("theme %s from %s", name, path);
        return t;
    }
    log_warn("theme %s not found", name);
    return NULL;
}
