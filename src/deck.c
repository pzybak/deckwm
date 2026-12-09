#include "deck.h"
#include "atoms.h"
#include "commands.h"
#include "comp.h"
#include "config.h"
#include "console.h"
#include "desktop.h"
#include "floating.h"
#include "gridmap.h"
#include "ipc.h"
#include "ipc_proto.h"
#include "json.h"
#include "keys.h"
#include "log.h"
#include "spawn.h"
#include "text.h"
#include "wm.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <xkbcommon/xkbcommon.h>

/* What the input currently means. */
enum mode { M_APPS, M_COMMAND, M_SHELL, M_DMENU };

static struct {
    bool open;
    bool dmenu;
    uint64_t dmenu_client;
    char *prompt;               /* dmenu -p */
    char **lines;               /* dmenu items */
    size_t nlines;
    /* deck_pick(): a value and a note for each line, and who gets the pick. */
    char **values, **notes;
    void (*pick_cb)(const char *value);

    enum mode mode;             /* items were built for this mode */
    char built_for[CLINE_MAX];  /* `:` completions depend on the text */
    struct cline line;
    struct citem_list items;
    size_t *idx;
    size_t nmatch, sel, first;
    char *error;

    struct output *out;
    struct rect rect;
    int rows;
    struct console_metrics m;
    struct deco ops;
    struct font *ops_font;
    bool dirty;

    struct chist hist;
    struct app_list apps;
    char apps_sig[64];
    char **path_bins;
    size_t npath_bins;
    char path_sig[64];
    /* Frees the two lists above once the console has been closed a while. */
    struct loop_timer *idle;
} d;

/* The app and $PATH lists are a few thousand small allocations. Nobody
 * needs them while the console is closed, and rebuilding them on the next
 * open is one directory scan, so they go after a minute of disuse. */
#define LISTS_IDLE_MS 60000

/* ---------- files: history, apps, $PATH ---------- */

static void history_path(char *out, size_t len)
{
    const char *c = getenv("XDG_CACHE_HOME");
    if (c && *c)
        snprintf(out, len, "%s/deckwm/history", c);
    else
        snprintf(out, len, "%s/.cache/deckwm/history", getenv("HOME") ? getenv("HOME") : "");
}

static char *read_all(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f)
        return NULL;
    struct buf b = BUF_INIT;
    char tmp[4096];
    size_t n;
    while ((n = fread(tmp, 1, sizeof tmp, f)) > 0 && b.len < 4 * 1024 * 1024)
        buf_append(&b, tmp, n);
    fclose(f);
    return buf_steal(&b);
}

static void history_load(void)
{
    chist_free(&d.hist);
    char path[4096];
    history_path(path, sizeof path);
    char *text = read_all(path);
    if (text)
        chist_parse(&d.hist, text);
    free(text);
}

static void mkdirs(const char *path)
{
    char tmp[4096];
    snprintf(tmp, sizeof tmp, "%s", path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            mkdir(tmp, 0700);
            *p = '/';
        }
    }
}

static void history_pick(const char *key)
{
    if (!key)
        return;
    chist_bump(&d.hist, key);
    char path[4096], tmp[4200];
    history_path(path, sizeof path);
    mkdirs(path);
    snprintf(tmp, sizeof tmp, "%s.%d", path, (int)getpid());
    char *text = chist_format(&d.hist, 1000);
    FILE *f = text ? fopen(tmp, "w") : NULL;
    if (f) {
        bool ok = fputs(text, f) >= 0;
        ok = fclose(f) == 0 && ok;
        if (!ok || rename(tmp, path) < 0) {
            log_warn("console: cannot save history to %s: %s", path, strerror(errno));
            unlink(tmp);
        }
    }
    free(text);
}

/* A cheap fingerprint of directories: their paths and change times. New
 * or removed files change a directory's mtime, so a rescan only happens
 * when something was installed or removed. */
static void dirs_sig(const char *list, const char *suffix, char *out, size_t len)
{
    unsigned long long h = 1469598103934665603ull;
    for (const char *p = list; p && *p;) {
        size_t n = strcspn(p, ":");
        char dir[4096];
        snprintf(dir, sizeof dir, "%.*s%s", (int)n, p, suffix);
        struct stat st;
        long long t = stat(dir, &st) == 0 ? (long long)st.st_mtim.tv_sec * 1000000000LL +
                                              st.st_mtim.tv_nsec : -1;
        for (const char *c = dir; *c; c++)
            h = (h ^ (unsigned char)*c) * 1099511628211ull;
        h = (h ^ (unsigned long long)t) * 1099511628211ull;
        p += n;
        if (*p == ':')
            p++;
    }
    snprintf(out, len, "%llx", h);
}

static const char *locale_name(void)
{
    const char *v[] = { getenv("LC_ALL"), getenv("LC_MESSAGES"), getenv("LANG") };
    for (int i = 0; i < 3; i++)
        if (v[i] && *v[i] && strcmp(v[i], "C") && strcmp(v[i], "POSIX"))
            return v[i];
    return NULL;
}

static void apps_refresh(void)
{
    char dirs[8192], sig[64];
    desktop_default_dirs(dirs, sizeof dirs);
    dirs_sig(dirs, "/applications", sig, sizeof sig);
    if (d.apps.v && !strcmp(sig, d.apps_sig))
        return;
    app_list_free(&d.apps);
    desktop_scan(dirs, locale_name(), getenv("XDG_CURRENT_DESKTOP"), &d.apps);
    snprintf(d.apps_sig, sizeof d.apps_sig, "%s", sig);
    log_debug("console: %zu applications", d.apps.n);
}

static int cmp_str(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

static void path_refresh(void)
{
    const char *path = getenv("PATH");
    if (!path)
        path = "/usr/local/bin:/usr/bin:/bin";
    char sig[64];
    dirs_sig(path, "", sig, sizeof sig);
    if (d.path_bins && !strcmp(sig, d.path_sig))
        return;
    for (size_t i = 0; i < d.npath_bins; i++)
        free(d.path_bins[i]);
    free(d.path_bins);
    d.path_bins = NULL;
    d.npath_bins = 0;
    size_t cap = 0;
    for (const char *p = path; *p;) {
        size_t n = strcspn(p, ":");
        char dir[4096];
        snprintf(dir, sizeof dir, "%.*s", (int)n, p);
        DIR *dp = n ? opendir(dir) : NULL;
        struct dirent *e;
        while (dp && (e = readdir(dp))) {
            if (e->d_name[0] == '.' || e->d_type == DT_DIR)
                continue;
            /* Only links and unknown types need a stat to tell files. */
            if (e->d_type != DT_REG) {
                struct stat st;
                if (fstatat(dirfd(dp), e->d_name, &st, 0) < 0 || !S_ISREG(st.st_mode))
                    continue;
            }
            if (faccessat(dirfd(dp), e->d_name, X_OK, 0) < 0)
                continue;
            if (d.npath_bins == cap) {
                cap = cap ? cap * 2 : 1024;
                char **v = realloc(d.path_bins, cap * sizeof *v);
                if (!v)
                    break;
                d.path_bins = v;
            }
            d.path_bins[d.npath_bins++] = strdup(e->d_name);
        }
        if (dp)
            closedir(dp);
        p += n;
        if (*p == ':')
            p++;
    }
    qsort(d.path_bins, d.npath_bins, sizeof *d.path_bins, cmp_str);
    /* Same name in several dirs: once. */
    size_t w = 0;
    for (size_t i = 0; i < d.npath_bins; i++) {
        if (w && !strcmp(d.path_bins[w - 1], d.path_bins[i]))
            free(d.path_bins[i]);
        else
            d.path_bins[w++] = d.path_bins[i];
    }
    d.npath_bins = w;
    snprintf(d.path_sig, sizeof d.path_sig, "%s", sig);
}

static void lists_free(void)
{
    app_list_free(&d.apps);
    d.apps_sig[0] = '\0';
    for (size_t i = 0; i < d.npath_bins; i++)
        free(d.path_bins[i]);
    free(d.path_bins);
    d.path_bins = NULL;
    d.npath_bins = 0;
    d.path_sig[0] = '\0';
}

static void lists_idle_cb(void *data)
{
    if (d.open)
        return;
    log_debug("console: closed a while, freeing %zu applications and %zu $PATH programs",
              d.apps.n, d.npath_bins);
    lists_free();
}

/* Start (or restart) the countdown after a close. Tests set
 * DECKWM_TEST_CONSOLE_IDLE_MS so they need not wait a minute. */
static void lists_idle_arm(void)
{
    if (!d.apps.v && !d.path_bins)
        return;
    if (!d.idle)
        d.idle = loop_timer_create(wm.loop, lists_idle_cb, NULL);
    if (!d.idle)
        return;
    uint64_t ms = LISTS_IDLE_MS;
    const char *t = getenv("DECKWM_TEST_CONSOLE_IDLE_MS");
    if (t && atoi(t) > 0)
        ms = (uint64_t)atoi(t);
    loop_timer_arm(d.idle, ms, 0);
}

/* ---------- items ---------- */

static const char *sep(void)
{
    return wm.theme ? wm.theme->separator : " | ";
}

static enum mode mode_of_text(void)
{
    if (d.dmenu)
        return M_DMENU;
    if (d.line.s[0] == ':')
        return M_COMMAND;
    if (d.line.s[0] == '!')
        return M_SHELL;
    return M_APPS;
}

static void add_windows(void)
{
    struct client *c;
    list_for_each(c, &wm.clients, link) {
        if (!c->node || c->ice || c->scratch || c->type == WTYPE_DOCK ||
            c->type == WTYPE_DESKTOP || c->type == WTYPE_NOTIFICATION)
            continue;
        char tmp[16], label[64], right[96] = "", cpu[32] = "", mem[32] = "";
        snprintf(label, sizeof label, "%s\xc2\xb7%02d", wm_node_label(c->node, tmp, sizeof tmp),
                 wm_client_tag(c));
        if (wm.theme) {
            struct deco_input in = { .pid = c->pid, .stats = &c->stats };
            deco_field_text(wm.theme, F_CPU, &in, cpu, sizeof cpu);
            deco_field_text(wm.theme, F_MEM, &in, mem, sizeof mem);
            snprintf(right, sizeof right, "%s%s%s", cpu, *cpu && *mem ? sep() : "", mem);
        }
        char extra[256];
        snprintf(extra, sizeof extra, "%s %s", c->class ? c->class : "",
                 c->instance ? c->instance : "");
        const char *name = c->title && *c->title ? c->title : c->class ? c->class : "window";
        struct citem *it = citem_add(&d.items, CI_WIN, name, label, right, extra);
        if (!it)
            continue;
        it->group = 0;
        it->order = -(long)c->focus_stamp;
        it->ref = c->win;
    }
}

static bool name_shows_bin(const char *name, const char *bin)
{
    /* Does the name already say which program it is? */
    size_t n = strlen(bin);
    for (const char *p = name; *p; p++) {
        size_t i = 0;
        while (i < n && p[i] && (p[i] | 0x20) == (bin[i] | 0x20))
            i++;
        if (i == n)
            return true;
    }
    return false;
}

static void add_apps(void)
{
    apps_refresh();
    for (size_t i = 0; i < d.apps.n; i++) {
        const struct app *a = &d.apps.v[i];
        char key[1100], right[128] = "", extra[2048];
        snprintf(key, sizeof key, "app:%s", a->id);
        int hits = chist_get(&d.hist, key);
        if (hits)
            snprintf(right, sizeof right, "%d\xc3\x97", hits); /* × */
        if (a->terminal)
            snprintf(right + strlen(right), sizeof right - strlen(right), "%sTERM",
                     *right ? sep() : "");
        else if (!name_shows_bin(a->name, a->bin))
            snprintf(right + strlen(right), sizeof right - strlen(right), "%s%s",
                     *right ? sep() : "", a->bin);
        snprintf(extra, sizeof extra, "%s %s %s %s", a->generic ? a->generic : "",
                 a->keywords ? a->keywords : "", a->bin, a->id);
        struct citem *it = citem_add(&d.items, CI_APP, a->name, NULL, right, extra);
        if (!it)
            continue;
        it->key = strdup(key);
        it->hits = hits;
        it->group = 1;
        it->order = (long)i;
        it->ref = i;
    }
}

static void add_shell(void)
{
    path_refresh();
    /* History first; a program already there isn't listed again. */
    for (size_t i = 0; i < d.hist.n; i++) {
        const struct chist_entry *e = &d.hist.v[i];
        if (strncmp(e->key, "sh:", 3) || !e->key[3])
            continue;
        char right[32];
        snprintf(right, sizeof right, "%d\xc3\x97", e->count);
        struct citem *it = citem_add(&d.items, CI_SHELL, e->key + 3, NULL, right, NULL);
        if (it) {
            it->run = strdup(e->key + 3);
            it->key = strdup(e->key);
            it->hits = e->count;
        }
    }
    size_t nhist = d.items.n;
    for (size_t i = 0; i < d.npath_bins; i++) {
        bool dup = false;
        for (size_t j = 0; j < nhist && !dup; j++)
            dup = !strcmp(d.items.v[j].name, d.path_bins[i]);
        if (dup)
            continue;
        struct citem *it = citem_add(&d.items, CI_SHELL, d.path_bins[i], NULL, "$PATH", NULL);
        if (it) {
            char key[600];
            snprintf(key, sizeof key, "sh:%s", d.path_bins[i]);
            it->run = strdup(d.path_bins[i]);
            it->key = strdup(key);
            it->order = (long)i;
        }
    }
}

static struct citem *add_cmd(const char *run, const char *right, bool complete, long order)
{
    struct citem *it = citem_add(&d.items, CI_CMD, run, NULL, right, NULL);
    if (it) {
        it->run = strdup(run);
        it->complete = complete;
        it->order = order;
        char key[CLINE_MAX + 8];
        snprintf(key, sizeof key, "cmd:%s", run);
        it->hits = chist_get(&d.hist, key);
        it->key = strdup(key);
    }
    return it;
}

static const struct cmd_def *cmd_find(const char *name, size_t n)
{
    for (const struct cmd_def *c = cmd_table; c->name; c++)
        if (strlen(c->name) == n && !strncmp(c->name, name, n))
            return c;
    return NULL;
}

/* Arguments that need nothing but their name. */
static void add_words(const char *cmd, const char *const *w, long *order)
{
    char run[256];
    for (int i = 0; w[i]; i++) {
        snprintf(run, sizeof run, "%s %s", cmd, w[i]);
        add_cmd(run, NULL, true, (*order)++);
    }
}

static void node_summary(const struct node *n, char *out, size_t len)
{
    size_t wins = con_window_count(n->ws) + list_length(&n->floating);
    char what[32];
    if (wins)
        snprintf(what, sizeof what, "%zu window%s", wins, wins == 1 ? "" : "s");
    else
        snprintf(what, sizeof what, "empty");
    if (n->name)
        snprintf(out, len, "%s%s%s", n->name, sep(), what);
    else
        snprintf(out, len, "%s", what);
}

/* Completions for `cmd ...`, with real state in the right column. */
static void add_cmd_args(const struct cmd_def *c)
{
    long order = 0;
    char run[256], right[160];
    static const char *const dirs[] = { "left", "right", "up", "down", NULL };
    if (!strcmp(c->name, "jack") || !strcmp(c->name, "carry")) {
        add_words(c->name, dirs, &order);
        snprintf(run, sizeof run, "%s output next", c->name);
        add_cmd(run, "next monitor", true, order++);
        struct node *n;
        list_for_each(n, &wm.grid.nodes, link) {
            char tmp[16];
            node_summary(n, right, sizeof right);
            snprintf(run, sizeof run, "%s %s", c->name, grid_coords(n, tmp, sizeof tmp));
            add_cmd(run, right, true, order++);
        }
        for (int k = 1; k <= GRID_SLOTS; k++) {
            struct node *t = grid_slot(&wm.grid, k);
            char tmp[16];
            if (t)
                snprintf(right, sizeof right, "key %d%s%s%s", k, sep(),
                         wm_node_label(t, tmp, sizeof tmp), t->pinned ? " (pinned)" : "");
            else
                snprintf(right, sizeof right, "key %d%sunused", k, sep());
            snprintf(run, sizeof run, "%s %d", c->name, k);
            add_cmd(run, right, true, order++);
        }
    } else if (!strcmp(c->name, "focus")) {
        static const char *const w[] = { "left", "right", "up", "down", "parent", "child", NULL };
        add_words(c->name, w, &order);
        struct client *cl;
        list_for_each(cl, &wm.clients, link) {
            if (cl->node != wm.cur)
                continue;
            snprintf(run, sizeof run, "focus %d", wm_client_tag(cl));
            add_cmd(run, cl->title ? cl->title : cl->class, true, order++);
        }
    } else if (!strcmp(c->name, "move")) {
        static const char *const w[] = { "left", "right", "up", "down", "scratchpad", NULL };
        add_words(c->name, w, &order);
    } else if (!strcmp(c->name, "layout")) {
        static const char *const w[] = { "splith", "splitv", "tabbed", "stacking",
                                         "toggle split", "toggle all", NULL };
        add_words(c->name, w, &order);
    } else if (!strcmp(c->name, "split")) {
        static const char *const w[] = { "h", "v", "toggle", NULL };
        add_words(c->name, w, &order);
    } else if (!strcmp(c->name, "fullscreen") || !strcmp(c->name, "floating")) {
        static const char *const w[] = { "toggle", "enable", "disable", NULL };
        add_words(c->name, w, &order);
    } else if (!strcmp(c->name, "effects")) {
        static const char *const w[] = { "toggle", "on", "off", NULL };
        add_words(c->name, w, &order);
    } else if (!strcmp(c->name, "map")) {
        static const char *const w[] = { "window", NULL };
        add_words(c->name, w, &order);
    } else if (!strcmp(c->name, "console")) {
        static const char *const w[] = { "command", "shell", NULL };
        add_words(c->name, w, &order);
    } else if (!strcmp(c->name, "kill")) {
        static const char *const w[] = { "window", "client", NULL };
        add_words(c->name, w, &order);
    } else if (!strcmp(c->name, "scratchpad")) {
        static const char *const w[] = { "show", NULL };
        add_words(c->name, w, &order);
    } else if (!strcmp(c->name, "ice")) {
        for (size_t i = 0; wm.config && i < wm.config->nice; i++) {
            snprintf(run, sizeof run, "ice %s", wm.config->ice[i].name);
            add_cmd(run, wm.config->ice[i].exec, true, order++);
        }
    } else if (!strcmp(c->name, "pin") || !strcmp(c->name, "unpin")) {
        for (int k = 1; k <= GRID_SLOTS; k++) {
            struct node *t = grid_slot(&wm.grid, k);
            char tmp[16];
            if (!strcmp(c->name, "unpin") && !(t && t->pinned))
                continue;
            if (t)
                snprintf(right, sizeof right, "now %s%s", wm_node_label(t, tmp, sizeof tmp),
                         t->pinned ? " (pinned)" : "");
            else
                snprintf(right, sizeof right, "unused");
            snprintf(run, sizeof run, "%s %d", c->name, k);
            add_cmd(run, right, true, order++);
        }
    }
}

static void build_items(enum mode m)
{
    citem_list_clear(&d.items);
    d.mode = m;
    snprintf(d.built_for, sizeof d.built_for, "%s", d.line.s);
    switch (m) {
    case M_APPS:
        add_windows();
        add_apps();
        break;
    case M_SHELL:
        add_shell();
        break;
    case M_DMENU:
        for (size_t i = 0; i < d.nlines; i++) {
            struct citem *it = citem_add(&d.items, CI_LINE, d.lines[i], NULL,
                                         d.notes ? d.notes[i] : NULL, NULL);
            if (it) {
                it->order = (long)i;
                it->ref = i;
            }
        }
        break;
    case M_COMMAND: {
        const char *q = d.line.s + 1;
        while (*q == ' ')
            q++;
        size_t n = strcspn(q, " ");
        const struct cmd_def *c = q[n] == ' ' ? cmd_find(q, n) : NULL;
        if (c) {
            add_cmd_args(c);
        } else {
            long order = 0;
            for (const struct cmd_def *cd = cmd_table; cd->name; cd++) {
                const char *usage = cd->usage;
                size_t nl = strlen(cd->name);
                if (!strncmp(usage, cd->name, nl))
                    usage += nl;
                while (*usage == ' ')
                    usage++;
                add_cmd(cd->name, usage, cd->min_args == 0, order++);
            }
        }
        break;
    }
    }
    free(d.idx);
    d.idx = malloc((d.items.n ? d.items.n : 1) * sizeof *d.idx);
}

/* The part of the input that filters the list. */
static const char *query(char *buf, size_t len)
{
    switch (d.mode) {
    case M_COMMAND:
        snprintf(buf, len, "%s", d.line.s + 1);
        return buf;
    case M_SHELL: {
        /* Only the program name: arguments aren't in the list. */
        const char *q = d.line.s + 1;
        while (*q == ' ')
            q++;
        snprintf(buf, len, "%.*s", (int)strcspn(q, " "), q);
        return buf;
    }
    default:
        return d.line.s;
    }
}

static void refilter(void)
{
    enum mode m = mode_of_text();
    bool rebuild = m != d.mode || !d.idx;
    if (!rebuild && m == M_COMMAND) {
        /* Completions change when the command word does. */
        const char *a = d.built_for + 1, *b = d.line.s + 1;
        size_t na = strcspn(a, " "), nb = strcspn(b, " ");
        bool aa = a[na] == ' ', bb = b[nb] == ' ';
        rebuild = aa != bb || (aa && (na != nb || strncmp(a, b, na)));
    }
    if (rebuild)
        build_items(m);
    char q[CLINE_MAX];
    d.nmatch = d.idx ? console_filter(&d.items, query(q, sizeof q), d.idx) : 0;
    /* Typing a command exactly puts that row first. */
    if (m == M_COMMAND) {
        const char *t = d.line.s + 1;
        for (size_t i = 1; i < d.nmatch; i++) {
            if (!strcmp(d.items.v[d.idx[i]].name, t)) {
                size_t k = d.idx[i];
                memmove(d.idx + 1, d.idx, i * sizeof *d.idx);
                d.idx[0] = k;
                break;
            }
        }
    }
    d.sel = 0;
    d.first = 0;
    d.dirty = true;
    comp_schedule();
}

static void set_error(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void set_error(const char *fmt, ...)
{
    free(d.error);
    d.error = NULL;
    if (fmt) {
        char tmp[512];
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(tmp, sizeof tmp, fmt, ap);
        va_end(ap);
        d.error = strdup(tmp);
    }
    d.dirty = true;
    comp_schedule();
}

/* ---------- geometry ---------- */

static bool output_alive(const struct output *o)
{
    struct output *it;
    list_for_each(it, &wm.outputs, link)
        if (it == o)
            return true;
    return false;
}

static bool layout(void)
{
    struct output *o = d.out;
    if (!o || !output_alive(o) || !o->font)
        return false;
    struct rect a = o->workarea;
    d.m = (struct console_metrics){ .pad = o->pad > 2 ? o->pad : 2,
                                     .ascent = font_ascent(o->font),
                                     .line = font_height(o->font),
                                     .border = o->deco.border > 0 ? o->deco.border : 1 };
    int w = wm.config->console_w_pct ? a.w * wm.config->console_w / 100 : wm.config->console_w;
    if (w > a.w)
        w = a.w;
    d.rows = wm.config->console_rows;
    while (d.rows > 1 && console_height(&d.m, d.rows) > a.h)
        d.rows--;
    int h = console_height(&d.m, d.rows);
    d.rect = (struct rect){ a.x + (a.w - w) / 2, a.y, w, h };
    return true;
}

static int measure(void *ctx, const char *s)
{
    return text_width(ctx, s);
}

static void hint(char *out, size_t len)
{
    const char *s = sep();
    switch (d.mode) {
    case M_APPS:
        snprintf(out, len, "\xe2\x86\xb5 open%s\xe2\x87\xa7\xe2\x86\xb5 in terminal%s: command%s"
                 "! shell%sesc", s, s, s, s);
        break;
    case M_COMMAND: {
        const char *q = d.line.s + 1;
        size_t n = strcspn(q, " ");
        const struct cmd_def *c = q[n] == ' ' ? cmd_find(q, n) : NULL;
        if (c)
            snprintf(out, len, "%s", c->usage);
        else
            snprintf(out, len, "\xe2\x86\xb5 run%stab complete%sesc", s, s);
        break;
    }
    case M_SHELL: {
        const char *sh = spawn_user_shell(), *base = strrchr(sh, '/');
        snprintf(out, len, "\xe2\x86\xb5 run with %s%s\xe2\x87\xa7\xe2\x86\xb5 run in a terminal%s"
                 "tab complete%sesc", base ? base + 1 : sh, s, s, s);
        break;
    }
    case M_DMENU:
        if (d.pick_cb)
            snprintf(out, len, "\xe2\x86\xb5 pick%sesc cancel", s);
        else
            snprintf(out, len, "\xe2\x86\xb5 pick%s\xe2\x87\xa7\xe2\x86\xb5 use typed text%s"
                     "esc cancel", s, s);
        break;
    }
}

const struct deco *deck_ops(struct font **font, struct rect *r, struct rect *clip)
{
    if (!d.open || !wm.theme)
        return NULL;
    if (!layout()) {
        deck_close();
        return NULL;
    }
    struct font *f = d.out->font;
    if (d.dirty || f != d.ops_font) {
        static const char *const modes[] = { "APP+WIN", "COMMAND", "SHELL", "PICK" };
        char hints[256], prompt[256];
        hint(hints, sizeof hints);
        if (d.mode == M_DMENU && d.prompt && *d.prompt)
            snprintf(prompt, sizeof prompt, "%s ", d.prompt);
        else
            snprintf(prompt, sizeof prompt, "%s", d.mode == M_APPS || d.mode == M_DMENU ? "> " : "");
        /* Keep the selection in view. */
        if (d.sel < d.first)
            d.first = d.sel;
        if (d.sel >= d.first + (size_t)d.rows)
            d.first = d.sel - (size_t)d.rows + 1;
        struct console_view v = {
            .mode = modes[d.mode], .prompt = prompt, .line = &d.line, .items = &d.items,
            .idx = d.idx, .nmatch = d.nmatch, .total = d.items.n, .sel = d.sel,
            .first = d.first, .rows = d.rows, .show_kind = d.mode == M_APPS, .hint = hints,
            .error = d.error,
        };
        console_build(&d.ops, wm.theme, &d.m, d.rect, &v, measure, f);
        d.ops_font = f;
        d.dirty = false;
    }
    *font = f;
    *r = d.rect;
    *clip = d.out->workarea;
    return &d.ops;
}

/* ---------- open / close ---------- */

bool overlay_grab(void)
{
    /* Another client may hold the keyboard for a moment (a menu closing,
     * a key still down); try for up to half a second, like rofi. */
    bool ok = false;
    for (int i = 0; i < 25 && !ok; i++) {
        if (i)
            usleep(20000);
        xcb_grab_keyboard_reply_t *r = xcb_grab_keyboard_reply(wm.conn,
            xcb_grab_keyboard(wm.conn, 0, wm.root, XCB_CURRENT_TIME, XCB_GRAB_MODE_ASYNC,
                              XCB_GRAB_MODE_ASYNC), NULL);
        ok = r && r->status == XCB_GRAB_STATUS_SUCCESS;
        free(r);
    }
    if (!ok)
        return false;
    /* Without the pointer, clicks outside just don't close it. */
    xcb_grab_pointer_reply_t *p = xcb_grab_pointer_reply(wm.conn,
        xcb_grab_pointer(wm.conn, 0, wm.root, XCB_EVENT_MASK_BUTTON_PRESS,
                         XCB_GRAB_MODE_ASYNC, XCB_GRAB_MODE_ASYNC, XCB_NONE, XCB_NONE,
                         XCB_CURRENT_TIME), NULL);
    free(p);
    return true;
}

static bool open_common(const char *initial, const char **err)
{
    if (!comp_active()) {
        *err = "the deck console needs deckwm's compositor (it is off or another one runs)";
        return false;
    }
    if (!wm.focus_out || !wm.focus_out->font || !wm.theme) {
        *err = "no output to show the console on";
        return false;
    }
    gridmap_close(); /* one overlay at a time */
    if (!overlay_grab()) {
        *err = "another program holds the keyboard";
        return false;
    }
    d.out = wm.focus_out;
    d.open = true;
    if (d.idle)
        loop_timer_arm(d.idle, 0, 0);
    cline_set(&d.line, initial);
    set_error(NULL);
    history_load();
    free(d.idx);
    d.idx = NULL;
    layout();
    refilter();
    comp_overlay_opened();
    return true;
}

void overlay_ungrab(void)
{
    xcb_ungrab_keyboard(wm.conn, XCB_CURRENT_TIME);
    xcb_ungrab_pointer(wm.conn, XCB_CURRENT_TIME);
}

bool deck_open_text(const char *initial, const char **err)
{
    if (d.open)
        deck_close();
    d.dmenu = false;
    return open_common(initial, err);
}

bool deck_toggle(enum deck_start how, const char **err)
{
    if (d.open) {
        deck_close();
        return true;
    }
    d.dmenu = false;
    return open_common(how == DECK_COMMAND ? ":" : how == DECK_SHELL ? "!" : "", err);
}

static void dmenu_reply(const char *selection)
{
    if (!d.dmenu)
        return;
    struct buf b = BUF_INIT;
    struct json_writer w;
    jw_init(&w, &b);
    jw_obj_begin(&w);
    jw_key(&w, "success"); jw_bool(&w, selection != NULL);
    if (selection) {
        jw_key(&w, "selection"); jw_str(&w, selection);
    } else {
        jw_key(&w, "error"); jw_str(&w, "cancelled");
    }
    jw_obj_end(&w);
    uint64_t id = d.dmenu_client;
    d.dmenu = false;
    d.dmenu_client = 0;
    if (id)
        ipc_reply_later(id, IPC_DMENU, &b);
    buf_free(&b);
}

static void free_lines(void)
{
    for (size_t i = 0; i < d.nlines; i++)
        free(d.lines[i]);
    for (size_t i = 0; i < d.nlines; i++) {
        if (d.values)
            free(d.values[i]);
        if (d.notes)
            free(d.notes[i]);
    }
    free(d.values);
    free(d.notes);
    d.values = d.notes = NULL;
    d.pick_cb = NULL;
    free(d.lines);
    d.lines = NULL;
    d.nlines = 0;
    free(d.prompt);
    d.prompt = NULL;
}

bool deck_pick(const char *prompt, const char *const *labels, const char *const *notes,
               const char *const *values, size_t n, void (*cb)(const char *value),
               const char **err)
{
    if (d.open)
        deck_close();
    free_lines();
    d.lines = calloc(n ? n : 1, sizeof *d.lines);
    d.values = calloc(n ? n : 1, sizeof *d.values);
    d.notes = calloc(n ? n : 1, sizeof *d.notes);
    if (!d.lines || !d.values || !d.notes) {
        free_lines();
        *err = "out of memory";
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        d.lines[i] = strdup(labels[i]);
        d.values[i] = strdup(values[i]);
        d.notes[i] = notes && notes[i] ? strdup(notes[i]) : NULL;
    }
    d.nlines = n;
    d.prompt = prompt ? strdup(prompt) : NULL;
    d.pick_cb = cb;
    d.dmenu = true;
    d.dmenu_client = 0;
    if (!open_common("", err)) {
        d.dmenu = false;
        free_lines();
        return false;
    }
    return true;
}

void deck_close(void)
{
    if (!d.open)
        return;
    dmenu_reply(NULL);
    d.open = false;
    overlay_ungrab();
    citem_list_clear(&d.items);
    free(d.idx);
    d.idx = NULL;
    free_lines();
    set_error(NULL);
    d.out = NULL;
    lists_idle_arm();
    comp_schedule();
}

bool deck_is_open(void)
{
    return d.open;
}

void deck_fini(void)
{
    deck_close();
    citem_list_free(&d.items);
    deco_free(&d.ops);
    chist_free(&d.hist);
    lists_free();
    loop_timer_destroy(d.idle);
    memset(&d, 0, sizeof d);
}

bool deck_dmenu(uint64_t client, const char *payload, size_t len, char **err)
{
    const char *perr;
    size_t off;
    struct json *j = json_parse(payload, len, &perr, &off);
    const struct json *items = j ? json_get(j, "items") : NULL;
    if (!items || items->type != JSON_ARRAY) {
        json_free(j);
        *err = strdup("dmenu wants {\"prompt\": ..., \"items\": [...]}");
        return false;
    }
    /* A second request replaces the first, which is cancelled. */
    if (d.open)
        deck_close();
    free_lines();
    d.lines = calloc(items->len ? items->len : 1, sizeof *d.lines);
    for (size_t i = 0; d.lines && i < items->len; i++) {
        const char *s = json_str(items->items[i], NULL);
        if (s)
            d.lines[d.nlines++] = strdup(s);
    }
    const char *p = json_str(json_get(j, "prompt"), "");
    d.prompt = *p ? strdup(p) : NULL;
    json_free(j);
    d.dmenu = true;
    d.dmenu_client = client;
    const char *e = NULL;
    if (!open_common("", &e)) {
        d.dmenu = false;
        free_lines();
        *err = strdup(e);
        return false;
    }
    return true;
}

void deck_ipc_gone(uint64_t client)
{
    if (d.dmenu && d.dmenu_client == client) {
        d.dmenu = false; /* nobody to answer */
        deck_close();
    }
}

/* ---------- acting on a pick ---------- */

static const struct citem *selected(void)
{
    return d.sel < d.nmatch ? &d.items.v[d.idx[d.sel]] : NULL;
}

static void run_in_terminal(const char *cmd)
{
    /* The user's shell runs the command; a small sh wrapper keeps the
     * terminal open with the exit status, so output can be read. */
    char *argv[] = { "deckwm-terminal", "-e", "sh", "-c",
                     "\"$2\" -c \"$1\"; s=$?; printf '\\n[exit %d] press Enter to close' \"$s\"; "
                     "read _",
                     "sh", (char *)cmd, (char *)spawn_user_shell(), NULL };
    spawn_argv(argv);
}

static void launch_app(size_t i, bool terminal)
{
    if (i >= d.apps.n)
        return;
    const struct app *a = &d.apps.v[i];
    if (!terminal && !a->terminal) {
        spawn_argv(a->argv);
        return;
    }
    char **argv = calloc((size_t)a->argc + 3, sizeof *argv);
    if (!argv)
        return;
    argv[0] = "deckwm-terminal";
    argv[1] = "-e";
    for (int k = 0; k < a->argc; k++)
        argv[k + 2] = a->argv[k];
    spawn_argv(argv);
    free(argv);
}

static void jump_to(xcb_window_t win)
{
    struct client *c = client_find(win);
    if (!c || !c->node)
        return;
    if (c->node != wm.cur)
        wm_show_node(c->node);
    wm_focus(c);
}

static void complete(void)
{
    const struct citem *it = selected();
    if (!it || !it->run)
        return;
    char tmp[CLINE_MAX];
    if (d.mode == M_COMMAND) {
        const struct cmd_def *c = cmd_find(it->run, strlen(it->run));
        snprintf(tmp, sizeof tmp, ":%s%s", it->run, c && c->max_args != 0 ? " " : "");
    } else {
        snprintf(tmp, sizeof tmp, "!%s ", it->run);
    }
    cline_set(&d.line, tmp);
    set_error(NULL);
    refilter();
}

static void accept(bool shift)
{
    const struct citem *it = selected();
    char text[CLINE_MAX];
    switch (d.mode) {
    case M_DMENU: {
        if (d.pick_cb) {
            /* deckwm's own choices: only the listed ones make sense. */
            if (!it || it->ref >= d.nlines) {
                set_error("pick one of the choices");
                return;
            }
            void (*cb)(const char *) = d.pick_cb;
            snprintf(text, sizeof text, "%s", d.values[it->ref]);
            d.dmenu = false;
            deck_close();
            cb(text);
            return;
        }
        const char *pick = shift || !it ? d.line.s : it->name;
        snprintf(text, sizeof text, "%s", pick);
        dmenu_reply(text);
        deck_close();
        return;
    }
    case M_APPS:
        if (!it) {
            set_error("nothing matches");
            return;
        }
        if (it->kind == CI_WIN) {
            xcb_window_t win = (xcb_window_t)it->ref;
            deck_close();
            jump_to(win);
        } else {
            size_t i = it->ref;
            char key[1100];
            snprintf(key, sizeof key, "%s", it->key ? it->key : "");
            deck_close();
            history_pick(key);
            launch_app(i, shift);
        }
        return;
    case M_SHELL: {
        const char *t = d.line.s + 1;
        while (*t == ' ')
            t++;
        /* The typed line when it has arguments or nothing matches. */
        const char *cmd = it && !strchr(t, ' ') ? it->run : t;
        if (!cmd || !*cmd)
            return;
        snprintf(text, sizeof text, "%s", cmd);
        char key[CLINE_MAX + 4];
        snprintf(key, sizeof key, "sh:%s", text);
        deck_close();
        history_pick(key);
        if (shift)
            run_in_terminal(text);
        else
            spawn_user_shell_cmd(text);
        return;
    }
    case M_COMMAND: {
        const char *t = d.line.s + 1;
        while (*t == ' ')
            t++;
        char *err = NULL;
        const char *cmd = NULL;
        if (*t && cmd_check(t, &err)) {
            cmd = t;
        } else if (it && it->complete) {
            cmd = it->run;
        } else if (it) {
            free(err);
            complete();
            return;
        }
        if (!cmd) {
            set_error("%s", err ? err : "type a command");
            free(err);
            return;
        }
        free(err);
        snprintf(text, sizeof text, "%s", cmd);
        char key[CLINE_MAX + 8];
        snprintf(key, sizeof key, "cmd:%s", text);
        deck_close();
        history_pick(key);
        err = NULL;
        if (!cmd_run(text, &err)) {
            log_warn("console: \"%s\" failed: %s", text, err ? err : "?");
            free(err);
        }
        return;
    }
    }
}

/* ---------- input ---------- */

static void move_sel(long by)
{
    if (!d.nmatch)
        return;
    long s = (long)d.sel + by;
    if (s < 0)
        s = 0;
    if (s >= (long)d.nmatch)
        s = (long)d.nmatch - 1;
    d.sel = (size_t)s;
    d.dirty = true;
    comp_schedule();
}

static void edited(void)
{
    set_error(NULL);
    refilter();
}

static void paste(void)
{
    xcb_convert_selection(wm.conn, wm.check_win, atoms.CLIPBOARD, atoms.UTF8_STRING,
                          atoms._DECKWM_PASTE, XCB_CURRENT_TIME);
}

void deck_selection_notify(const xcb_selection_notify_event_t *ev)
{
    if (!d.open || ev->requestor != wm.check_win || ev->property != atoms._DECKWM_PASTE)
        return;
    xcb_get_property_reply_t *r = xcb_get_property_reply(wm.conn,
        xcb_get_property(wm.conn, 1, wm.check_win, atoms._DECKWM_PASTE, XCB_ATOM_ANY, 0,
                         CLINE_MAX / 4), NULL);
    if (r && r->format == 8) {
        int n = xcb_get_property_value_length(r);
        char tmp[CLINE_MAX];
        if (n >= (int)sizeof tmp)
            n = (int)sizeof tmp - 1;
        memcpy(tmp, xcb_get_property_value(r), (size_t)n);
        tmp[n] = '\0';
        /* One line: newlines and tabs become spaces. */
        for (char *p = tmp; *p; p++)
            if (*p == '\n' || *p == '\r' || *p == '\t')
                *p = ' ';
        cline_insert(&d.line, tmp);
        edited();
    }
    free(r);
}

bool deck_key(const xcb_key_press_event_t *ev)
{
    if (!d.open)
        return false;
    /* The console's own binding closes it again. */
    const char *bound = keys_match(wm.config, ev->detail, ev->state, false);
    if (bound && !strncmp(bound, "console", 7)) {
        deck_close();
        return true;
    }
    uint32_t sym = keys_keysym(ev->detail, ev->state);
    bool ctrl = ev->state & XCB_MOD_MASK_CONTROL, shift = ev->state & XCB_MOD_MASK_SHIFT;
    if (ctrl) {
        switch (sym) {
        case XKB_KEY_g: case XKB_KEY_G: case XKB_KEY_bracketleft: deck_close(); return true;
        case XKB_KEY_n: case XKB_KEY_N: move_sel(1); return true;
        case XKB_KEY_p: case XKB_KEY_P: move_sel(-1); return true;
        case XKB_KEY_a: case XKB_KEY_A: cline_home(&d.line); d.dirty = true; break;
        case XKB_KEY_e: case XKB_KEY_E: cline_end(&d.line); d.dirty = true; break;
        case XKB_KEY_h: case XKB_KEY_H: cline_backspace(&d.line); edited(); return true;
        case XKB_KEY_w: case XKB_KEY_W: cline_kill_word(&d.line); edited(); return true;
        case XKB_KEY_u: case XKB_KEY_U: cline_kill_start(&d.line); edited(); return true;
        case XKB_KEY_v: case XKB_KEY_V: paste(); return true;
        case XKB_KEY_Return: case XKB_KEY_KP_Enter: accept(shift); return true;
        default: return true;
        }
        comp_schedule();
        return true;
    }
    switch (sym) {
    case XKB_KEY_Escape: deck_close(); return true;
    case XKB_KEY_Return: case XKB_KEY_KP_Enter: accept(shift); return true;
    case XKB_KEY_Up: case XKB_KEY_KP_Up: case XKB_KEY_ISO_Left_Tab: move_sel(-1); return true;
    case XKB_KEY_Down: case XKB_KEY_KP_Down: move_sel(1); return true;
    case XKB_KEY_Tab:
        if (shift)
            move_sel(-1);
        else if (d.mode == M_COMMAND || d.mode == M_SHELL)
            complete();
        else
            move_sel(1);
        return true;
    case XKB_KEY_Page_Up: case XKB_KEY_KP_Page_Up: move_sel(-d.rows); return true;
    case XKB_KEY_Page_Down: case XKB_KEY_KP_Page_Down: move_sel(d.rows); return true;
    case XKB_KEY_Left: case XKB_KEY_KP_Left: cline_left(&d.line); break;
    case XKB_KEY_Right: case XKB_KEY_KP_Right: cline_right(&d.line); break;
    case XKB_KEY_Home: case XKB_KEY_KP_Home: cline_home(&d.line); break;
    case XKB_KEY_End: case XKB_KEY_KP_End: cline_end(&d.line); break;
    case XKB_KEY_BackSpace: cline_backspace(&d.line); edited(); return true;
    case XKB_KEY_Delete: case XKB_KEY_KP_Delete: cline_delete(&d.line); edited(); return true;
    case XKB_KEY_Insert:
        if (shift)
            paste();
        return true;
    default: {
        char utf8[16];
        if (ev->state & XCB_MOD_MASK_4)
            return true; /* Super combinations aren't text */
        if (keys_utf8(ev->detail, ev->state, utf8, sizeof utf8) > 0) {
            cline_insert(&d.line, utf8);
            edited();
        }
        return true;
    }
    }
    d.dirty = true;
    comp_schedule();
    return true;
}

bool deck_button(const xcb_button_press_event_t *ev)
{
    if (!d.open)
        return false;
    struct rect r = d.rect;
    bool inside = ev->root_x >= r.x && ev->root_x < r.x + r.w && ev->root_y >= r.y &&
                  ev->root_y < r.y + r.h;
    if (!inside) {
        deck_close();
        return true;
    }
    if (ev->detail == 4) {
        move_sel(-1);
    } else if (ev->detail == 5) {
        move_sel(1);
    } else if (ev->detail == 1) {
        int row = console_row_at(&d.m, r, d.rows, ev->root_y);
        if (row >= 0 && d.first + (size_t)row < d.nmatch) {
            d.sel = d.first + (size_t)row;
            accept(false);
        }
    }
    return true;
}

/* ---------- diagnostics ---------- */

void deck_dump(struct json_writer *w)
{
    static const char *const modes[] = { "apps", "command", "shell", "dmenu" };
    jw_obj_begin(w);
    jw_key(w, "open"); jw_bool(w, d.open);
    /* Apps and $PATH programs held in memory (0 once freed while closed). */
    jw_key(w, "cached"); jw_int(w, (int64_t)(d.apps.n + d.npath_bins));
    if (d.open) {
        jw_key(w, "mode"); jw_str(w, modes[d.mode]);
        jw_key(w, "input"); jw_str(w, d.line.s);
        jw_key(w, "matches"); jw_int(w, (int64_t)d.nmatch);
        jw_key(w, "total"); jw_int(w, (int64_t)d.items.n);
        const struct citem *it = selected();
        jw_key(w, "selected"); jw_str(w, it ? it->name : NULL);
        jw_key(w, "error"); jw_str(w, d.error);
        char hints[256];
        hint(hints, sizeof hints);
        jw_key(w, "hint"); jw_str(w, hints);
        jw_key(w, "rows"); jw_int(w, d.rows);
        jw_key(w, "rect");
        jw_obj_begin(w);
        jw_key(w, "x"); jw_int(w, d.rect.x);
        jw_key(w, "y"); jw_int(w, d.rect.y);
        jw_key(w, "w"); jw_int(w, d.rect.w);
        jw_key(w, "h"); jw_int(w, d.rect.h);
        jw_obj_end(w);
        jw_key(w, "shown");
        jw_arr_begin(w);
        for (size_t i = d.first; i < d.nmatch && i < d.first + (size_t)d.rows; i++) {
            const struct citem *s = &d.items.v[d.idx[i]];
            static const char *const kinds[] = { "APP", "WIN", "CMD", "SH", "LINE" };
            jw_obj_begin(w);
            jw_key(w, "kind"); jw_str(w, kinds[s->kind]);
            jw_key(w, "name"); jw_str(w, s->name);
            jw_key(w, "label"); jw_str(w, s->label);
            jw_key(w, "right"); jw_str(w, s->right);
            jw_obj_end(w);
        }
        jw_arr_end(w);
    }
    jw_obj_end(w);
}
