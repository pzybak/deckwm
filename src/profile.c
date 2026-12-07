#include "profile.h"
#include "grid.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_DEPTH 16

void profile_init(struct profile *p)
{
    memset(p, 0, sizeof *p);
    p->timeout_s = PROFILE_TIMEOUT_DEFAULT;
}

/* Free the children of an item (children are stored by value). */
static void playout_clear(struct playout *p)
{
    for (size_t i = 0; i < p->nkids; i++)
        playout_clear(&p->kids[i]);
    free(p->kids);
    p->kids = NULL;
    p->nkids = 0;
}

void playout_free(struct playout *p)
{
    if (!p)
        return;
    playout_clear(p);
    free(p);
}

void profile_free(struct profile *p)
{
    for (size_t i = 0; i < p->napps; i++) {
        free(p->apps[i].name);
        free(p->apps[i].class);
        free(p->apps[i].exec);
    }
    free(p->apps);
    for (size_t i = 0; i < p->nnodes; i++) {
        free(p->nodes[i].name);
        playout_free(p->nodes[i].tree);
    }
    free(p->nodes);
    free(p->floats);
    profile_init(p);
}

static size_t count_apps(const struct playout *l)
{
    if (!l)
        return 0;
    if (l->kind == PL_APP)
        return 1;
    size_t n = 0;
    for (size_t i = 0; i < l->nkids; i++)
        n += count_apps(&l->kids[i]);
    return n;
}

size_t profile_slot_count(const struct profile *p)
{
    size_t n = p->nfloats;
    for (size_t i = 0; i < p->nnodes; i++)
        n += count_apps(p->nodes[i].tree);
    return n;
}

int profile_find_app(const struct profile *p, const char *name)
{
    for (size_t i = 0; i < p->napps; i++)
        if (!strcmp(p->apps[i].name, name))
            return (int)i;
    return -1;
}

bool profile_is_directive(const char *w)
{
    return !strcmp(w, "app") || !strcmp(w, "node") || !strcmp(w, "float") ||
           !strcmp(w, "scratch") || !strcmp(w, "focus") || !strcmp(w, "profile");
}

/* ---------- reading ---------- */

/* A small lexer: words (optionally "quoted"), and when `brackets` is on,
 * "h[" style openers and "]" closers as their own tokens. */
struct lex {
    const char *s;
    bool brackets;
    char tok[1024];
    bool open, close, quoted;
    const char *start;      /* where the token began */
};

static bool lex_next(struct lex *x)
{
    while (*x->s == ' ' || *x->s == '\t')
        x->s++;
    x->open = x->close = x->quoted = false;
    x->tok[0] = '\0';
    x->start = x->s;
    if (!*x->s)
        return false;
    size_t n = 0;
    if (x->brackets && *x->s == ']') {
        x->close = true;
        x->s++;
        return true;
    }
    if (*x->s == '"') {
        x->quoted = true;
        x->s++;
        while (*x->s && *x->s != '"') {
            if (*x->s == '\\' && x->s[1])
                x->s++;
            if (n + 1 < sizeof x->tok)
                x->tok[n++] = *x->s;
            x->s++;
        }
        if (*x->s == '"')
            x->s++;
        x->tok[n] = '\0';
        return true;
    }
    while (*x->s && *x->s != ' ' && *x->s != '\t' &&
           !(x->brackets && (*x->s == '[' || *x->s == ']'))) {
        if (n + 1 < sizeof x->tok)
            x->tok[n++] = *x->s;
        x->s++;
    }
    x->tok[n] = '\0';
    if (x->brackets && *x->s == '[') {
        x->open = true;
        x->s++;
    }
    return true;
}

static bool fail(char *err, size_t len, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));
static bool fail(char *err, size_t len, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, len, fmt, ap);
    va_end(ap);
    return false;
}

static bool valid_name(const char *s)
{
    if (!*s)
        return false;
    bool digits = true;
    for (const char *c = s; *c; c++) {
        if (!isalnum((unsigned char)*c) && *c != '_' && *c != '-' && *c != '.')
            return false;
        if (!isdigit((unsigned char)*c))
            digits = false;
    }
    return !digits;
}

static bool parse_percent(const char *s, double *out)
{
    char *end;
    long v = strtol(s, &end, 10);
    if (end == s || strcmp(end, "%") || v < 1 || v > 100)
        return false;
    *out = (double)v / 100.0;
    return true;
}

static bool is_percent(const char *s)
{
    size_t n = strlen(s);
    return n > 1 && s[n - 1] == '%';
}

static bool layout_letter(const char *s, enum layout *l)
{
    if (!strcmp(s, "h")) *l = LAYOUT_SPLITH;
    else if (!strcmp(s, "v")) *l = LAYOUT_SPLITV;
    else if (!strcmp(s, "t")) *l = LAYOUT_TABBED;
    else if (!strcmp(s, "s")) *l = LAYOUT_STACKED;
    else return false;
    return true;
}

struct playout *playout_new_split(enum layout l)
{
    struct playout *p = calloc(1, sizeof *p);
    if (p) {
        p->kind = PL_SPLIT;
        p->layout = l;
    }
    return p;
}

struct playout *playout_add(struct playout *parent, struct playout child)
{
    struct playout *k = realloc(parent->kids, (parent->nkids + 1) * sizeof *k);
    if (!k)
        return NULL;
    parent->kids = k;
    k[parent->nkids] = child;
    return &k[parent->nkids++];
}

/* The lexer stands on the item's first token. On success it stands on
 * the token after the item (and its percentage); *more is false at the
 * end of the line. */
static bool parse_item(const struct profile *p, struct lex *x, struct playout *out, int depth,
                       bool *more, char *err, size_t len)
{
    memset(out, 0, sizeof *out);
    if (depth > MAX_DEPTH)
        return fail(err, len, "layout nested too deeply");
    if (x->close)
        return fail(err, len, "unexpected ]");
    if (x->open) {
        enum layout l;
        if (!layout_letter(x->tok, &l))
            return fail(err, len, "unknown layout \"%s[\" (use h[ v[ t[ or s[)", x->tok);
        char letter = x->tok[0];
        out->kind = PL_SPLIT;
        out->layout = l;
        bool have = lex_next(x);
        while (have && !x->close) {
            struct playout child;
            if (!parse_item(p, x, &child, depth + 1, &have, err, len)) {
                playout_clear(out);
                return false;
            }
            if (!playout_add(out, child)) {
                playout_clear(&child);
                playout_clear(out);
                return fail(err, len, "out of memory");
            }
        }
        if (!have) {
            playout_clear(out);
            return fail(err, len, "missing ]");
        }
        if (!out->nkids) {
            playout_clear(out);
            return fail(err, len, "empty %c[ ]", letter);
        }
    } else {
        if (is_percent(x->tok))
            return fail(err, len, "%s comes after an app or a layout", x->tok);
        int a = profile_find_app(p, x->tok);
        if (a < 0)
            return fail(err, len, "unknown app \"%s\" (define it with an app line first)",
                        x->tok);
        out->kind = PL_APP;
        out->app = a;
    }
    *more = lex_next(x);
    if (*more && !x->open && !x->close && !x->quoted && is_percent(x->tok)) {
        if (!parse_percent(x->tok, &out->percent)) {
            playout_clear(out);
            return fail(err, len, "bad share \"%s\" (1%%-100%%)", x->tok);
        }
        *more = lex_next(x);
    }
    return true;
}

static bool parse_xy(const char *s, int *x, int *y)
{
    char extra;
    return sscanf(s, "%d,%d%c", x, y, &extra) == 2;
}

static bool parse_wh(const char *s, int *w, int *h)
{
    char extra;
    return sscanf(s, "%dx%d%c", w, h, &extra) == 2 && *w > 0 && *h > 0 && *w <= 20000 &&
           *h <= 20000;
}

int profile_add_app(struct profile *p, const char *name, const char *class, const char *exec)
{
    struct profile_app *a = realloc(p->apps, (p->napps + 1) * sizeof *a);
    if (!a)
        return -1;
    p->apps = a;
    a[p->napps] = (struct profile_app){
        .name = strdup(name), .class = class ? strdup(class) : NULL, .exec = strdup(exec),
    };
    return (int)p->napps++;
}

struct profile_node *profile_add_node(struct profile *p, int gx, int gy, const char *name)
{
    struct profile_node *n = realloc(p->nodes, (p->nnodes + 1) * sizeof *n);
    if (!n)
        return NULL;
    p->nodes = n;
    n[p->nnodes] = (struct profile_node){ .gx = gx, .gy = gy,
                                          .name = name ? strdup(name) : NULL };
    return &n[p->nnodes++];
}

static bool parse_app(struct profile *p, struct lex *x, char *err, size_t len)
{
    if (!lex_next(x) || x->quoted || !valid_name(x->tok))
        return fail(err, len, "usage: app NAME [class CLASS] exec COMMAND "
                              "(NAME: letters, digits, _ - .)");
    char name[128];
    snprintf(name, sizeof name, "%s", x->tok);
    if (profile_find_app(p, name) >= 0)
        return fail(err, len, "app %s is defined twice", name);
    char class[256] = "";
    while (lex_next(x)) {
        if (!strcmp(x->tok, "exec")) {
            const char *rest = x->s;
            while (*rest == ' ' || *rest == '\t')
                rest++;
            if (!*rest)
                return fail(err, len, "app %s: exec needs a command", name);
            if (profile_add_app(p, name, class[0] ? class : NULL, rest) < 0)
                return fail(err, len, "out of memory");
            return true;
        }
        if (!strcmp(x->tok, "class") && lex_next(x) && x->tok[0]) {
            snprintf(class, sizeof class, "%s", x->tok);
            continue;
        }
        return fail(err, len, "app %s: expected class CLASS or exec COMMAND", name);
    }
    return fail(err, len, "app %s needs exec COMMAND at the end", name);
}

static bool parse_node(struct profile *p, struct lex *x, char *err, size_t len)
{
    int gx, gy;
    if (!lex_next(x) || !grid_parse_coords(x->tok, &gx, &gy))
        return fail(err, len, "usage: node X,Y [name NAME] [LAYOUT]");
    for (size_t i = 0; i < p->nnodes; i++)
        if (p->nodes[i].gx == gx && p->nodes[i].gy == gy)
            return fail(err, len, "node %d,%d is described twice", gx + 1, gy + 1);
    char name[256] = "";
    bool more = lex_next(x);
    if (more && !x->open && !x->quoted && !strcmp(x->tok, "name")) {
        if (!lex_next(x) || x->open || x->close || !x->tok[0])
            return fail(err, len, "node %d,%d: name needs a value", gx + 1, gy + 1);
        snprintf(name, sizeof name, "%s", x->tok);
        more = lex_next(x);
    }
    struct playout *tree = NULL;
    if (more) {
        struct playout item;
        bool after;
        if (!parse_item(p, x, &item, 0, &after, err, len))
            return false;
        if (after) {
            playout_clear(&item);
            return fail(err, len, "node %d,%d: one layout per node; wrap items in h[ ]",
                        gx + 1, gy + 1);
        }
        item.percent = 0;
        tree = playout_new_split(LAYOUT_SPLITH);
        if (!tree) {
            playout_clear(&item);
            return fail(err, len, "out of memory");
        }
        if (item.kind == PL_SPLIT) {
            *tree = item;
        } else if (!playout_add(tree, item)) {
            free(tree);
            return fail(err, len, "out of memory");
        }
    }
    struct profile_node *n = profile_add_node(p, gx, gy, name[0] ? name : NULL);
    if (!n) {
        playout_free(tree);
        return fail(err, len, "out of memory");
    }
    n->tree = tree;
    return true;
}

static bool parse_float(struct profile *p, struct lex *x, bool scratch, char *err, size_t len)
{
    struct profile_float f = { .scratch = scratch };
    const char *usage = scratch ? "usage: scratch APP X,Y WxH" : "usage: float X,Y APP X,Y WxH";
    if (!scratch && (!lex_next(x) || !grid_parse_coords(x->tok, &f.gx, &f.gy)))
        return fail(err, len, "%s", usage);
    if (!lex_next(x))
        return fail(err, len, "%s", usage);
    f.app = profile_find_app(p, x->tok);
    if (f.app < 0)
        return fail(err, len, "unknown app \"%s\" (define it with an app line first)", x->tok);
    if (!lex_next(x) || !parse_xy(x->tok, &f.r.x, &f.r.y) || !lex_next(x) ||
        !parse_wh(x->tok, &f.r.w, &f.r.h) || lex_next(x))
        return fail(err, len, "%s", usage);
    struct profile_float *a = realloc(p->floats, (p->nfloats + 1) * sizeof *a);
    if (!a)
        return fail(err, len, "out of memory");
    p->floats = a;
    a[p->nfloats++] = f;
    return true;
}

bool profile_parse_line(struct profile *p, const char *line, char *err, size_t len)
{
    struct lex x = { .s = line };
    if (!lex_next(&x))
        return fail(err, len, "empty line");
    char d[16];
    snprintf(d, sizeof d, "%s", x.tok);
    if (!strcmp(d, "app"))
        return parse_app(p, &x, err, len);
    if (!strcmp(d, "node")) {
        x.brackets = true;
        return parse_node(p, &x, err, len);
    }
    if (!strcmp(d, "float") || !strcmp(d, "scratch"))
        return parse_float(p, &x, !strcmp(d, "scratch"), err, len);
    if (!strcmp(d, "focus")) {
        int gx, gy;
        if (!lex_next(&x) || !grid_parse_coords(x.tok, &gx, &gy) || lex_next(&x))
            return fail(err, len, "usage: focus X,Y");
        p->has_focus = true;
        p->focus_x = gx;
        p->focus_y = gy;
        return true;
    }
    if (!strcmp(d, "profile")) {
        char *end = NULL;
        long v = -1;
        if (lex_next(&x) && !strcmp(x.tok, "timeout") && lex_next(&x))
            v = strtol(x.tok, &end, 10);
        if (!end || *end || v < 5 || v > 600 || lex_next(&x))
            return fail(err, len, "usage: profile timeout 5-600 (seconds)");
        p->timeout_s = (int)v;
        return true;
    }
    return fail(err, len, "unknown directive \"%s\"", d);
}

void playout_shares(const struct playout *p, double *out)
{
    size_t n = p->nkids, unknown = 0;
    double given = 0;
    for (size_t i = 0; i < n; i++) {
        if (p->kids[i].percent > 0)
            given += p->kids[i].percent;
        else
            unknown++;
    }
    double rest = unknown ? 1.0 - given : 0;
    double scale = 1.0;
    if (unknown && rest < 0.05 * (double)unknown) {
        /* The given shares leave nothing: squeeze them. */
        rest = 0.05 * (double)unknown;
        scale = (1.0 - rest) / given;
    } else if (!unknown && given > 0) {
        scale = 1.0 / given;
    }
    for (size_t i = 0; i < n; i++)
        out[i] = p->kids[i].percent > 0 ? p->kids[i].percent * scale
                                        : rest / (double)unknown;
}

/* ---------- writing ---------- */

static bool needs_quotes(const char *s)
{
    if (!*s)
        return true;
    for (const char *c = s; *c; c++)
        if (*c == ' ' || *c == '\t' || *c == '"' || *c == '\\' || *c == '[' || *c == ']' ||
            *c == '#' || *c == '$' || *c == '\'')
            return true;
    return false;
}

static void put_word(struct buf *b, const char *s)
{
    if (!needs_quotes(s)) {
        buf_puts(b, s);
        return;
    }
    buf_putc(b, '"');
    for (const char *c = s; *c; c++) {
        if (*c == '"' || *c == '\\')
            buf_putc(b, '\\');
        buf_putc(b, *c);
    }
    buf_putc(b, '"');
}

static void write_item(const struct profile *p, const struct playout *l, struct buf *b)
{
    if (l->kind == PL_APP) {
        buf_puts(b, p->apps[l->app].name);
    } else {
        static const char letters[] = { [LAYOUT_SPLITH] = 'h', [LAYOUT_SPLITV] = 'v',
                                        [LAYOUT_TABBED] = 't', [LAYOUT_STACKED] = 's' };
        buf_putc(b, letters[l->layout]);
        buf_putc(b, '[');
        for (size_t i = 0; i < l->nkids; i++) {
            buf_putc(b, ' ');
            write_item(p, &l->kids[i], b);
        }
        buf_puts(b, " ]");
    }
    if (l->percent > 0)
        buf_printf(b, " %d%%", (int)(l->percent * 100 + 0.5));
}

void profile_write(const struct profile *p, struct buf *b)
{
    for (size_t i = 0; i < p->napps; i++) {
        const struct profile_app *a = &p->apps[i];
        buf_printf(b, "app %s", a->name);
        if (a->class) {
            buf_puts(b, " class ");
            put_word(b, a->class);
        }
        buf_printf(b, " exec %s\n", a->exec);
    }
    for (size_t i = 0; i < p->nnodes; i++) {
        const struct profile_node *n = &p->nodes[i];
        buf_printf(b, "node %d,%d", n->gx + 1, n->gy + 1);
        if (n->name) {
            buf_puts(b, " name ");
            put_word(b, n->name);
        }
        if (n->tree) {
            buf_putc(b, ' ');
            write_item(p, n->tree, b);
        }
        buf_putc(b, '\n');
    }
    for (size_t i = 0; i < p->nfloats; i++) {
        const struct profile_float *f = &p->floats[i];
        if (f->scratch)
            buf_printf(b, "scratch %s", p->apps[f->app].name);
        else
            buf_printf(b, "float %d,%d %s", f->gx + 1, f->gy + 1, p->apps[f->app].name);
        buf_printf(b, " %d,%d %dx%d\n", f->r.x, f->r.y, f->r.w, f->r.h);
    }
    if (p->timeout_s != PROFILE_TIMEOUT_DEFAULT)
        buf_printf(b, "profile timeout %d\n", p->timeout_s);
    if (p->has_focus)
        buf_printf(b, "focus %d,%d\n", p->focus_x + 1, p->focus_y + 1);
}
