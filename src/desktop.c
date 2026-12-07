#include "desktop.h"
#include "buf.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

void app_free(struct app *a)
{
    free(a->id);
    free(a->name);
    free(a->generic);
    free(a->keywords);
    free(a->exec);
    free(a->bin);
    free(a->tryexec);
    free(a->wmclass);
    for (int i = 0; i < a->argc; i++)
        free(a->argv[i]);
    free(a->argv);
    memset(a, 0, sizeof *a);
}

void app_list_free(struct app_list *l)
{
    for (size_t i = 0; i < l->n; i++)
        app_free(&l->v[i]);
    free(l->v);
    l->v = NULL;
    l->n = 0;
}

/* Value escapes from the spec: \s \n \t \r \\ (and \; kept for lists). */
static char *unescape(const char *s, size_t n)
{
    char *out = malloc(n + 1), *o = out;
    if (!out)
        return NULL;
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '\\' && i + 1 < n) {
            char c = s[++i];
            switch (c) {
            case 's': *o++ = ' '; break;
            case 'n': *o++ = '\n'; break;
            case 't': *o++ = '\t'; break;
            case 'r': *o++ = '\r'; break;
            case '\\': *o++ = '\\'; break;
            case ';': *o++ = '\\'; *o++ = ';'; break;
            default: *o++ = '\\'; *o++ = c; break;
            }
        } else {
            *o++ = s[i];
        }
    }
    *o = '\0';
    return out;
}

/* How well a key's [locale] suffix matches ours: higher is better, -1 no. */
static int locale_score(const char *loc, size_t n, const char *want)
{
    if (!n)
        return 0;
    if (!want || !*want)
        return -1;
    /* want: lang[_COUNTRY][.ENCODING][@MODIFIER]; the encoding is ignored. */
    char lang[32] = "", country[32] = "", mod[32] = "";
    const char *p = want;
    size_t l = strcspn(p, "_.@");
    if (l >= sizeof lang)
        return -1;
    memcpy(lang, p, l);
    lang[l] = '\0';
    p += l;
    if (*p == '_') {
        p++;
        l = strcspn(p, ".@");
        if (l < sizeof country) {
            memcpy(country, p, l);
            country[l] = '\0';
        }
        p += l;
    }
    if (*p == '.')
        p += strcspn(p, "@");
    if (*p == '@')
        snprintf(mod, sizeof mod, "%s", p + 1);
    char cand[100];
    const char *forms[4];
    char f0[100], f1[100], f2[100];
    snprintf(f0, sizeof f0, "%s_%s@%s", lang, country, mod);
    snprintf(f1, sizeof f1, "%s_%s", lang, country);
    snprintf(f2, sizeof f2, "%s@%s", lang, mod);
    forms[0] = *country && *mod ? f0 : NULL;
    forms[1] = *country ? f1 : NULL;
    forms[2] = *mod ? f2 : NULL;
    forms[3] = lang;
    if (n >= sizeof cand)
        return -1;
    memcpy(cand, loc, n);
    cand[n] = '\0';
    for (int i = 0; i < 4; i++)
        if (forms[i] && !strcmp(cand, forms[i]))
            return 4 - i;
    return -1;
}

/* Is any of the ';'-separated desktop names in `list` one of `desktops`? */
static bool desktop_listed(const char *list, const char *desktops)
{
    if (!desktops)
        return false;
    for (const char *p = list; *p;) {
        size_t n = strcspn(p, ";");
        for (const char *d = desktops; *d;) {
            size_t m = strcspn(d, ":");
            if (n && n == m && !strncasecmp(p, d, n))
                return true;
            d += m;
            if (*d == ':')
                d++;
        }
        p += n;
        if (*p == ';')
            p++;
    }
    return false;
}

static void push_arg(char ***argv, int *argc, struct buf *b)
{
    char **v = realloc(*argv, (size_t)(*argc + 2) * sizeof *v);
    if (!v)
        return;
    *argv = v;
    v[(*argc)++] = buf_steal(b);
    v[*argc] = NULL;
}

bool desktop_exec_argv(const char *exec, const char *name, char ***argv, int *argc)
{
    *argv = NULL;
    *argc = 0;
    struct buf cur = BUF_INIT;
    bool in_word = false, quoted = false;
    for (const char *p = exec;; p++) {
        char c = *p;
        if (!c || (!quoted && (c == ' ' || c == '\t'))) {
            if (quoted) {
                buf_free(&cur);
                goto bad;
            }
            if (in_word)
                push_arg(argv, argc, &cur);
            buf_free(&cur);
            in_word = false;
            if (!c)
                break;
            continue;
        }
        in_word = true;
        if (c == '"') {
            quoted = !quoted;
            /* An empty quoted argument still counts. */
            if (!quoted && !cur.len)
                buf_puts(&cur, "");
            continue;
        }
        if (quoted && c == '\\' && p[1] && strchr("\"`$\\", p[1])) {
            buf_putc(&cur, *++p);
            continue;
        }
        if (c == '%' && p[1]) {
            char f = *++p;
            if (f == '%')
                buf_putc(&cur, '%');
            else if (f == 'c' && name)
                buf_puts(&cur, name);
            /* %f %F %u %U %i %k and the deprecated codes: nothing to pass
             * when launching without files. */
            if (!cur.len && (p[1] == ' ' || p[1] == '\t' || !p[1]) && f != '%' && f != 'c')
                in_word = false; /* the argument was only a field code */
            continue;
        }
        buf_putc(&cur, c);
    }
    if (*argc == 0)
        goto bad;
    return true;
bad:
    for (int i = 0; i < *argc; i++)
        free((*argv)[i]);
    free(*argv);
    *argv = NULL;
    *argc = 0;
    return false;
}

bool desktop_parse(const char *text, const char *id, const char *locale,
                   const char *desktops, struct app *out)
{
    memset(out, 0, sizeof *out);
    bool in_entry = false, hidden = false, app = false;
    char *only = NULL, *notshow = NULL;
    int name_score = -1, generic_score = -1, kw_score = -1;
    for (const char *line = text; *line;) {
        size_t n = strcspn(line, "\n");
        const char *next = line[n] ? line + n + 1 : line + n;
        while (n && (line[n - 1] == '\r' || line[n - 1] == ' '))
            n--;
        if (n && line[0] == '[') {
            in_entry = n == 15 && !strncmp(line, "[Desktop Entry]", 15);
        } else if (in_entry && n && line[0] != '#') {
            const char *eq = memchr(line, '=', n);
            if (eq) {
                const char *k = line, *ke = eq;
                while (ke > k && ke[-1] == ' ')
                    ke--;
                const char *v = eq + 1;
                while (v < line + n && *v == ' ')
                    v++;
                size_t vn = (size_t)(line + n - v);
                const char *lb = memchr(k, '[', (size_t)(ke - k));
                size_t kn = lb ? (size_t)(lb - k) : (size_t)(ke - k);
                int score = 0;
                if (lb) {
                    const char *rb = memchr(lb, ']', (size_t)(ke - lb));
                    score = rb ? locale_score(lb + 1, (size_t)(rb - lb - 1), locale) : -1;
                }
#define KEY(s) (kn == sizeof(s) - 1 && !strncmp(k, s, kn))
                char *val = score >= 0 ? unescape(v, vn) : NULL;
                char **slot = NULL;
                int *best = NULL;
                if (!val) {
                    /* another language */
                } else if (KEY("Name")) {
                    slot = &out->name, best = &name_score;
                } else if (KEY("GenericName")) {
                    slot = &out->generic, best = &generic_score;
                } else if (KEY("Keywords")) {
                    slot = &out->keywords, best = &kw_score;
                } else if (lb) {
                    /* localized forms of other keys don't matter */
                } else if (KEY("Type")) {
                    app = !strcmp(val, "Application");
                } else if (KEY("Exec")) {
                    free(out->exec), out->exec = val, val = NULL;
                } else if (KEY("TryExec")) {
                    free(out->tryexec), out->tryexec = val, val = NULL;
                } else if (KEY("StartupWMClass")) {
                    free(out->wmclass), out->wmclass = val, val = NULL;
                } else if (KEY("Terminal")) {
                    out->terminal = !strcmp(val, "true");
                } else if (KEY("NoDisplay") || KEY("Hidden")) {
                    hidden = hidden || !strcmp(val, "true");
                } else if (KEY("OnlyShowIn")) {
                    free(only), only = val, val = NULL;
                } else if (KEY("NotShowIn")) {
                    free(notshow), notshow = val, val = NULL;
                }
#undef KEY
                if (slot && score > *best) {
                    free(*slot);
                    *slot = val;
                    *best = score;
                    val = NULL;
                }
                free(val);
            }
        }
        line = next;
    }
    bool show = app && !hidden && out->name && out->exec &&
                (!only || desktop_listed(only, desktops)) &&
                !(notshow && desktop_listed(notshow, desktops));
    free(only);
    free(notshow);
    if (show && out->keywords) {
        /* "web;browser;" -> "web browser" for matching */
        for (char *p = out->keywords; *p; p++)
            if (*p == ';')
                *p = ' ';
    }
    if (show && !desktop_exec_argv(out->exec, out->name, &out->argv, &out->argc))
        show = false;
    if (!show) {
        app_free(out);
        return false;
    }
    const char *slash = strrchr(out->argv[0], '/');
    out->bin = strdup(slash ? slash + 1 : out->argv[0]);
    out->id = strdup(id);
    return true;
}

bool desktop_in_path(const char *name)
{
    if (!name || !*name)
        return false;
    if (strchr(name, '/'))
        return access(name, X_OK) == 0;
    const char *path = getenv("PATH");
    if (!path)
        path = "/usr/local/bin:/usr/bin:/bin";
    char buf[4096];
    for (const char *p = path; *p;) {
        size_t n = strcspn(p, ":");
        if (n && n + strlen(name) + 2 < sizeof buf) {
            memcpy(buf, p, n);
            buf[n] = '/';
            strcpy(buf + n + 1, name);
            struct stat st;
            if (stat(buf, &st) == 0 && S_ISREG(st.st_mode) && access(buf, X_OK) == 0)
                return true;
        }
        p += n;
        if (*p == ':')
            p++;
    }
    return false;
}

struct scan {
    const char *locale, *desktops;
    struct app_list *out;
    char **seen;
    size_t nseen, capseen;
};

static bool seen(struct scan *s, const char *id)
{
    for (size_t i = 0; i < s->nseen; i++)
        if (!strcmp(s->seen[i], id))
            return true;
    if (s->nseen == s->capseen) {
        size_t cap = s->capseen ? s->capseen * 2 : 128;
        char **v = realloc(s->seen, cap * sizeof *v);
        if (!v)
            return true;
        s->seen = v;
        s->capseen = cap;
    }
    s->seen[s->nseen++] = strdup(id);
    return false;
}

static char *slurp(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f)
        return NULL;
    struct buf b = BUF_INIT;
    char tmp[4096];
    size_t n;
    while ((n = fread(tmp, 1, sizeof tmp, f)) > 0 && b.len < 1024 * 1024)
        buf_append(&b, tmp, n);
    fclose(f);
    return buf_steal(&b);
}

static void scan_dir(struct scan *s, const char *dir, const char *prefix, int depth)
{
    DIR *d = opendir(dir);
    if (!d)
        return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.')
            continue;
        char path[4096], id[1024];
        snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        snprintf(id, sizeof id, "%s%s", prefix, e->d_name);
        struct stat st;
        if (stat(path, &st) < 0)
            continue;
        if (S_ISDIR(st.st_mode)) {
            if (depth < 4) {
                char sub[1024];
                snprintf(sub, sizeof sub, "%s-", id);
                scan_dir(s, path, sub, depth + 1);
            }
            continue;
        }
        size_t l = strlen(id);
        if (l < 9 || strcmp(id + l - 8, ".desktop") || seen(s, id))
            continue;
        char *text = slurp(path);
        struct app a;
        if (text && desktop_parse(text, id, s->locale, s->desktops, &a)) {
            bool ok = !a.tryexec || desktop_in_path(a.tryexec);
            if (ok) {
                struct app *v = realloc(s->out->v, (s->out->n + 1) * sizeof *v);
                if (v) {
                    s->out->v = v;
                    v[s->out->n++] = a;
                } else {
                    app_free(&a);
                }
            } else {
                app_free(&a);
            }
        }
        free(text);
    }
    closedir(d);
}

static int by_name(const void *a, const void *b)
{
    const struct app *x = a, *y = b;
    int c = strcasecmp(x->name, y->name);
    return c ? c : strcmp(x->id, y->id);
}

void desktop_scan(const char *data_dirs, const char *locale, const char *desktops,
                  struct app_list *out)
{
    out->v = NULL;
    out->n = 0;
    struct scan s = { .locale = locale, .desktops = desktops, .out = out };
    for (const char *p = data_dirs; p && *p;) {
        size_t n = strcspn(p, ":");
        if (n && n < 3000) {
            char dir[4096];
            snprintf(dir, sizeof dir, "%.*s/applications", (int)n, p);
            scan_dir(&s, dir, "", 0);
        }
        p += n;
        if (*p == ':')
            p++;
    }
    for (size_t i = 0; i < s.nseen; i++)
        free(s.seen[i]);
    free(s.seen);
    qsort(out->v, out->n, sizeof *out->v, by_name);
}

void desktop_default_dirs(char *out, size_t len)
{
    const char *home = getenv("XDG_DATA_HOME"), *dirs = getenv("XDG_DATA_DIRS");
    char h[2048];
    if (home && *home)
        snprintf(h, sizeof h, "%s", home);
    else
        snprintf(h, sizeof h, "%s/.local/share", getenv("HOME") ? getenv("HOME") : "");
    snprintf(out, len, "%s:%s", h, dirs && *dirs ? dirs : "/usr/local/share:/usr/share");
}
