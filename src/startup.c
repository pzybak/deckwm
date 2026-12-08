#include "startup.h"
#include "comp.h"
#include "config.h"
#include "desktop.h"
#include "gridmap.h"
#include "json.h"
#include "log.h"
#include "loop.h"
#include "profile.h"
#include "spawn.h"
#include "text.h"
#include "wm.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <libgen.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

enum slot_kind { S_TILE, S_FLOAT, S_SCRATCH };

struct slot {
    enum slot_kind kind;
    char *app, *class, *exec;   /* copied: a reload may replace the config */
    struct con *con;            /* S_TILE while waiting */
    int gx, gy;                 /* node (not for S_SCRATCH) */
    struct rect r;              /* floats: relative to the output */
    pid_t pid;
    bool filled, gone;
    xcb_window_t win;           /* the window that filled it */
};

static struct {
    struct slot *v;
    size_t n;
    uint64_t started;
    int timeout_s;
    struct loop_timer *tick;
    struct deco ops;
} S;

static bool waiting(const struct slot *s)
{
    return !s->filled && !s->gone;
}

void startup_counts(size_t *total, size_t *filled, size_t *nwait)
{
    *total = S.n;
    *filled = *nwait = 0;
    for (size_t i = 0; i < S.n; i++) {
        if (S.v[i].filled)
            ++*filled;
        else if (waiting(&S.v[i]))
            ++*nwait;
    }
}

static struct slot *add_slot(enum slot_kind kind, const struct profile_app *a)
{
    struct slot *v = realloc(S.v, (S.n + 1) * sizeof *v);
    if (!v)
        return NULL;
    S.v = v;
    struct slot *s = &v[S.n++];
    *s = (struct slot){ .kind = kind, .app = strdup(a->name),
                        .class = a->class ? strdup(a->class) : NULL, .exec = strdup(a->exec) };
    return s;
}

/* Slots are referenced by index while building: realloc moves them. */
static void build(struct con *into, const struct playout *pl, const struct profile *p,
                  int gx, int gy)
{
    into->layout = pl->layout;
    into->last_split = (pl->layout == LAYOUT_SPLITV) ? LAYOUT_SPLITV : LAYOUT_SPLITH;
    double *shares = calloc(pl->nkids ? pl->nkids : 1, sizeof *shares);
    if (!shares)
        return;
    playout_shares(pl, shares);
    for (size_t i = 0; i < pl->nkids; i++) {
        const struct playout *k = &pl->kids[i];
        struct con *c;
        if (k->kind == PL_APP) {
            const struct profile_app *a = &p->apps[k->app];
            struct slot *s = add_slot(S_TILE, a);
            struct con_match *m = calloc(1, sizeof *m);
            if (!s || !m) {
                free(m);
                continue;
            }
            m->app = s->app;
            c = con_new_window(NULL);
            c->match = m;
            s->con = c;
            s->gx = gx;
            s->gy = gy;
        } else {
            c = con_new_workspace();
            c->type = CON_SPLIT;
            build(c, k, p, gx, gy);
        }
        c->parent = into;
        c->percent = shares[i];
        list_append(&into->children, &c->link);
        list_append(&into->focus, &c->focus_link);
    }
    free(shares);
}

/* Put the profile's tree on a node. A node that already holds windows
 * keeps them on one side. */
static void place_tree(struct node *nd, const struct playout *tree, const struct profile *p)
{
    struct con *ws = nd->ws;
    if (list_empty(&ws->children)) {
        build(ws, tree, p, nd->gx, nd->gy);
        return;
    }
    struct con *sub = con_new_workspace();
    sub->type = CON_SPLIT;
    build(sub, tree, p, nd->gx, nd->gy);
    struct con *ch;
    list_for_each(ch, &ws->children, link)
        ch->percent *= 0.5;
    sub->parent = ws;
    sub->percent = 0.5;
    list_append(&ws->children, &sub->link);
    list_append(&ws->focus, &sub->focus_link);
}

static void drop_placeholder(struct slot *s)
{
    if (s->kind != S_TILE || !s->con)
        return;
    struct con *c = s->con;
    s->con = NULL;
    tree_remove_window(c);
    if (c->match)
        free(c->match);
    free(c);
    struct node *nd = grid_find(&wm.grid, s->gx, s->gy);
    if (nd)
        wm_refresh_node(nd);
}

static void finish_if_done(void)
{
    size_t total, filled, nwait;
    startup_counts(&total, &filled, &nwait);
    if (nwait == 0 && S.tick)
        loop_timer_arm(S.tick, 0, 0);
}

static void tick_cb(void *data)
{
    uint64_t now = loop_now_ms();
    if (now - S.started >= (uint64_t)S.timeout_s * 1000) {
        bool any = false;
        for (size_t i = 0; i < S.n; i++) {
            struct slot *s = &S.v[i];
            if (!waiting(s))
                continue;
            log_warn("profile: %s did not open a window within %d s", s->app, S.timeout_s);
            s->gone = true;
            drop_placeholder(s);
            any = true;
        }
        if (any)
            wm_arrange();
    }
    finish_if_done();
    /* Only the waiting slots' countdowns change. (The boot panel redraws
     * itself on its own timer while it is up.) */
    for (size_t i = 0; i < S.n; i++) {
        const struct slot *s = &S.v[i];
        if (waiting(s) && s->con && s->con->visible)
            comp_damage(s->con->rect.x, s->con->rect.y, s->con->rect.w, s->con->rect.h);
    }
}

void startup_apply(void)
{
    const struct profile *p = &wm.config->profile;
    if (!p->nnodes && !p->nfloats && !p->has_focus)
        return;
    S.started = loop_now_ms();
    S.timeout_s = p->timeout_s;
    for (size_t i = 0; i < p->nnodes; i++) {
        const struct profile_node *pn = &p->nodes[i];
        struct node *nd = grid_ensure(&wm.grid, pn->gx, pn->gy);
        if (!nd) {
            log_warn("profile: node %d,%d is outside grid.max; skipped", pn->gx + 1,
                     pn->gy + 1);
            continue;
        }
        if (pn->name && !nd->name)
            nd->name = strdup(pn->name);
        if (pn->tree)
            place_tree(nd, pn->tree, p);
        wm_refresh_node(nd);
    }
    for (size_t i = 0; i < p->nfloats; i++) {
        const struct profile_float *f = &p->floats[i];
        if (!f->scratch && !grid_in_bounds(&wm.grid, f->gx, f->gy)) {
            log_warn("profile: node %d,%d is outside grid.max; skipped", f->gx + 1, f->gy + 1);
            continue;
        }
        struct slot *s = add_slot(f->scratch ? S_SCRATCH : S_FLOAT, &p->apps[f->app]);
        if (s) {
            s->gx = f->gx;
            s->gy = f->gy;
            s->r = f->r;
        }
    }
    for (size_t i = 0; i < S.n; i++) {
        S.v[i].pid = spawn_shell(S.v[i].exec);
        if (S.v[i].pid <= 0) {
            log_warn("profile: cannot start %s", S.v[i].app);
            S.v[i].gone = true;
            drop_placeholder(&S.v[i]);
        }
    }
    if (p->has_focus) {
        struct node *nd = grid_ensure(&wm.grid, p->focus_x, p->focus_y);
        if (nd)
            wm_show_node(nd);
    }
    wm_arrange();
    if (S.n) {
        S.tick = loop_timer_create(wm.loop, tick_cb, NULL);
        if (S.tick)
            loop_timer_arm(S.tick, 1000, 1000);
        log_info("profile: starting %zu windows", S.n);
    }
    finish_if_done();
}

static bool class_matches(const char *want, const struct client *c)
{
    return want && ((c->class && !strcasecmp(c->class, want)) ||
                    (c->instance && !strcasecmp(c->instance, want)));
}

bool startup_claim(struct client *c)
{
    if (c->transient_for || c->type != WTYPE_NORMAL)
        return false;
    struct slot *s = NULL;
    /* The process we started for a slot first, then any slot of the
     * window's class (single-instance apps open windows from their
     * first process). */
    for (size_t i = 0; i < S.n && !s; i++)
        if (waiting(&S.v[i]) && S.v[i].pid > 0 && c->pid > 0 &&
            spawn_descends_from(c->pid, S.v[i].pid))
            s = &S.v[i];
    for (size_t i = 0; i < S.n && !s; i++)
        if (waiting(&S.v[i]) && class_matches(S.v[i].class, c))
            s = &S.v[i];
    if (!s)
        return false;
    s->filled = true;
    s->win = c->win;
    if (s->kind == S_TILE) {
        struct con *ph = s->con;
        s->con = NULL;
        free(ph->match);
        ph->match = NULL;
        ph->client = c;
        ph->fullscreen = c->fullscreen;
        c->con = ph;
        c->node = grid_find(&wm.grid, s->gx, s->gy);
        if (!c->node)
            c->node = wm.cur;
        /* Focus follows real windows, not empty slots. */
        struct con *leaf = con_focused_leaf(c->node->ws);
        if (!leaf || !leaf->client || leaf == ph)
            tree_focus(ph);
    } else {
        c->floating = true;
        struct node *nd = s->kind == S_FLOAT ? grid_ensure(&wm.grid, s->gx, s->gy) : NULL;
        struct output *o = nd && nd->output ? nd->output : wm.focus_out;
        struct rect base = o ? o->rect : wm.screen_rect;
        if (nd && !nd->output && nd->last_area.w)
            base = nd->last_area;
        c->float_rect = (struct rect){ base.x + s->r.x, base.y + s->r.y, s->r.w, s->r.h };
        if (s->kind == S_SCRATCH) {
            c->scratch = true;
            c->node = NULL;
            list_append(&wm.scratchpad, &c->float_link);
        } else {
            c->node = nd ? nd : wm.cur;
            list_append(&c->node->floating, &c->float_link);
        }
    }
    log_debug("profile: 0x%08x filled a %s slot", c->win, s->app);
    finish_if_done();
    comp_schedule();
    return true;
}

void startup_fini(void)
{
    for (size_t i = 0; i < S.n; i++) {
        if (waiting(&S.v[i]) && S.v[i].con) {
            struct con *c = S.v[i].con;
            tree_remove_window(c);
            free(c->match);
            free(c);
        }
        free(S.v[i].app);
        free(S.v[i].class);
        free(S.v[i].exec);
    }
    free(S.v);
    loop_timer_destroy(S.tick);
    deco_free(&S.ops);
    memset(&S, 0, sizeof S);
}

bool startup_check(struct check *out, const char *sep)
{
    if (!S.n)
        return false;
    size_t total, filled, nwait;
    startup_counts(&total, &filled, &nwait);
    memset(out, 0, sizeof *out);
    snprintf(out->label, sizeof out->label, "profile");
    out->state = nwait ? CHECK_WAIT : filled == total ? CHECK_OK : CHECK_WARN;
    struct buf b = BUF_INIT;
    buf_printf(&b, "%zu/%zu ", filled, total);
    for (size_t i = 0; i < S.n; i++)
        buf_printf(&b, " %s %s", S.v[i].app,
                   S.v[i].filled ? "\xe2\x9c\x93" : S.v[i].gone ? "\xe2\x9c\x97" : "\xe2\x80\xa6");
    if (nwait) {
        uint64_t el = (loop_now_ms() - S.started) / 1000;
        long left = (long)S.timeout_s - (long)el;
        buf_printf(&b, "%s%lds left", sep, left > 0 ? left : 0);
    }
    snprintf(out->text, sizeof out->text, "%s", b.data ? b.data : "");
    buf_free(&b);
    return true;
}

/* ---------- drawing ---------- */

static int measure(void *ctx, const char *s)
{
    return text_width(ctx, s);
}

const struct deco *startup_ops(struct font **font)
{
    size_t total, filled, nwait;
    startup_counts(&total, &filled, &nwait);
    if (!nwait || !wm.theme)
        return NULL;
    S.ops.n = 0;
    buf_clear(&S.ops.strings);
    struct font *f = NULL;
    const char *sep = wm.theme->separator;
    long left = (long)S.timeout_s - (long)((loop_now_ms() - S.started) / 1000);
    for (size_t i = 0; i < S.n; i++) {
        struct slot *s = &S.v[i];
        if (!waiting(s) || !s->con || !s->con->visible)
            continue;
        struct node *nd = grid_find(&wm.grid, s->gx, s->gy);
        struct output *o = nd ? nd->output : NULL;
        if (!o || !o->font)
            continue;
        if (!f)
            f = o->font;
        struct boot_metrics m = { .pad = o->pad > 2 ? o->pad : 2, .ascent = font_ascent(f),
                                  .line = font_height(f),
                                  .border = o->deco.border > 0 ? o->deco.border : 1 };
        char l1[160], l2[256];
        snprintf(l1, sizeof l1, "WAITING%s%s%s%lds", sep, s->app, sep, left > 0 ? left : 0);
        if (s->class)
            snprintf(l2, sizeof l2, "exec %.80s%sclass %s", s->exec, sep, s->class);
        else
            snprintf(l2, sizeof l2, "exec %.80s%sby process", s->exec, sep);
        bootui_slot(&S.ops, wm.theme, &m, s->con->rect, l1, l2, measure, f);
    }
    if (!f || !S.ops.n)
        return NULL;
    *font = f;
    return &S.ops;
}

void startup_dump(struct json_writer *w)
{
    static const char *const kinds[] = { "tile", "float", "scratch" };
    jw_obj_begin(w);
    jw_key(w, "timeout_s"); jw_int(w, S.timeout_s);
    jw_key(w, "slots");
    jw_arr_begin(w);
    for (size_t i = 0; i < S.n; i++) {
        const struct slot *s = &S.v[i];
        jw_obj_begin(w);
        jw_key(w, "app"); jw_str(w, s->app);
        jw_key(w, "kind"); jw_str(w, kinds[s->kind]);
        jw_key(w, "state"); jw_str(w, s->filled ? "filled" : s->gone ? "gone" : "waiting");
        jw_key(w, "window"); jw_int(w, s->win);
        jw_obj_end(w);
    }
    jw_arr_end(w);
    jw_obj_end(w);
}

/* ---------- :snapshot ---------- */

struct snap {
    struct profile p;
    struct app_list desktop;
    bool desktop_loaded;
    struct buf skipped;
    size_t nskipped, nwindows;
};

static bool plain_arg(const char *s)
{
    if (!*s)
        return false;
    for (const char *c = s; *c; c++)
        if (!isalnum((unsigned char)*c) && !strchr("_./:=@%+,-", *c))
            return false;
    return true;
}

static void put_arg(struct buf *b, const char *s)
{
    if (b->len)
        buf_putc(b, ' ');
    if (plain_arg(s)) {
        buf_puts(b, s);
        return;
    }
    buf_putc(b, '\'');
    for (const char *c = s; *c; c++) {
        if (*c == '\'')
            buf_puts(b, "'\\''");
        else
            buf_putc(b, *c);
    }
    buf_putc(b, '\'');
}

/* The process's command line, quoted for sh; NULL if unreadable. */
static char *cmdline_of(pid_t pid, char *bin, size_t binlen)
{
    char path[64], data[8192];
    snprintf(path, sizeof path, "/proc/%d/cmdline", (int)pid);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return NULL;
    ssize_t n = read(fd, data, sizeof data - 1);
    close(fd);
    if (n <= 0)
        return NULL;
    data[n] = '\0';
    struct buf b = BUF_INIT;
    for (ssize_t i = 0; i < n; i += (ssize_t)strlen(data + i) + 1) {
        if (i == 0) {
            char tmp[512];
            snprintf(tmp, sizeof tmp, "%s", data);
            snprintf(bin, binlen, "%s", basename(tmp));
        }
        put_arg(&b, data + i);
    }
    return buf_steal(&b);
}

static char *desktop_exec(const struct app *a)
{
    struct buf b = BUF_INIT;
    for (int i = 0; i < a->argc; i++)
        put_arg(&b, a->argv[i]);
    return buf_steal(&b);
}

/* How to start this window's app again: its .desktop entry (by
 * StartupWMClass or program name), else its process's command line. */
static char *command_for(struct snap *sn, const struct client *c)
{
    if (c->pid <= 0)
        return NULL;
    char bin[256] = "";
    char *cmd = cmdline_of(c->pid, bin, sizeof bin);
    if (!cmd)
        return NULL;
    if (!sn->desktop_loaded) {
        char dirs[4096];
        desktop_default_dirs(dirs, sizeof dirs);
        desktop_scan(dirs, NULL, getenv("XDG_CURRENT_DESKTOP"), &sn->desktop);
        sn->desktop_loaded = true;
    }
    const struct app *by_bin = NULL;
    for (size_t i = 0; i < sn->desktop.n; i++) {
        const struct app *a = &sn->desktop.v[i];
        if (a->terminal || !a->argc)
            continue;
        if (a->wmclass && class_matches(a->wmclass, c)) {
            free(cmd);
            return desktop_exec(a);
        }
        if (!by_bin && a->bin && !strcmp(a->bin, bin))
            by_bin = a;
    }
    if (by_bin) {
        free(cmd);
        return desktop_exec(by_bin);
    }
    return cmd;
}

static void skip(struct snap *sn, const struct client *c, const char *why)
{
    buf_printf(&sn->skipped, "%s%s (%s)", sn->nskipped ? ", " : "",
               c->class ? c->class : c->title ? c->title : "a window", why);
    sn->nskipped++;
}

static int app_index(struct snap *sn, const char *class, const char *exec)
{
    struct profile *p = &sn->p;
    for (size_t i = 0; i < p->napps; i++)
        if (!strcmp(p->apps[i].exec, exec) &&
            ((!class && !p->apps[i].class) ||
             (class && p->apps[i].class && !strcmp(class, p->apps[i].class))))
            return (int)i;
    char base[48];
    size_t n = 0;
    for (const char *s = class ? class : "app"; *s && n + 1 < sizeof base; s++)
        if (isalnum((unsigned char)*s) || *s == '_' || *s == '-' || *s == '.')
            base[n++] = (char)tolower((unsigned char)*s);
    base[n] = '\0';
    if (!n || isdigit((unsigned char)base[0]))
        snprintf(base, sizeof base, "app");
    char name[64];
    snprintf(name, sizeof name, "%s", base);
    for (int k = 2; profile_find_app(p, name) >= 0; k++)
        snprintf(name, sizeof name, "%s-%d", base, k);
    return profile_add_app(p, name, class, exec);
}

static int app_for_client(struct snap *sn, const struct client *c)
{
    if (gridmap_is_window(c->win) || c->ice)
        return -1;
    const char *class = c->class ? c->class : c->instance;
    if (!class) {
        skip(sn, c, "no class");
        return -1;
    }
    char *exec = command_for(sn, c);
    if (!exec) {
        skip(sn, c, "no process");
        return -1;
    }
    int a = app_index(sn, class, exec);
    free(exec);
    if (a >= 0)
        sn->nwindows++;
    return a;
}

static int app_for_con(struct snap *sn, const struct con *c)
{
    if (c->client)
        return app_for_client(sn, c->client);
    /* A slot still waiting: keep it as its app. */
    for (size_t i = 0; i < S.n; i++) {
        if (S.v[i].con == c) {
            int a = app_index(sn, S.v[i].class, S.v[i].exec);
            if (a >= 0)
                sn->nwindows++;
            return a;
        }
    }
    return -1;
}

/* The con as a profile item; false if nothing in it can be saved. */
static bool convert(struct snap *sn, const struct con *c, struct playout *out)
{
    memset(out, 0, sizeof *out);
    if (c->type == CON_WINDOW) {
        int a = app_for_con(sn, c);
        if (a < 0)
            return false;
        out->kind = PL_APP;
        out->app = a;
        return true;
    }
    out->kind = PL_SPLIT;
    out->layout = c->layout;
    double sum = 0;
    const struct con *ch;
    list_for_each(ch, &c->children, link) {
        struct playout k;
        if (!convert(sn, ch, &k))
            continue;
        k.percent = ch->percent;
        sum += ch->percent;
        playout_add(out, k);
    }
    if (!out->nkids)
        return false;
    bool shares = out->nkids > 1 && (c->layout == LAYOUT_SPLITH || c->layout == LAYOUT_SPLITV);
    for (size_t i = 0; i < out->nkids; i++)
        out->kids[i].percent = shares && sum > 0 ? out->kids[i].percent / sum : 0;
    if (out->nkids == 1 && c->type == CON_SPLIT) {
        /* A container holding one item is just that item. */
        struct playout only = out->kids[0];
        free(out->kids);
        *out = only;
        out->percent = 0;
    }
    return true;
}

static int node_cmp(const void *a, const void *b)
{
    const struct node *x = *(struct node *const *)a, *y = *(struct node *const *)b;
    return x->gy != y->gy ? x->gy - y->gy : x->gx - y->gx;
}

static struct rect relative(struct rect r, struct rect base)
{
    return (struct rect){ r.x - base.x, r.y - base.y, r.w, r.h };
}

static void add_float(struct snap *sn, const struct client *c, bool scratch, int gx, int gy,
                      struct rect base)
{
    int a = app_for_client(sn, c);
    if (a < 0)
        return;
    struct profile_float *v = realloc(sn->p.floats, (sn->p.nfloats + 1) * sizeof *v);
    if (!v)
        return;
    sn->p.floats = v;
    v[sn->p.nfloats++] = (struct profile_float){ .scratch = scratch, .gx = gx, .gy = gy,
                                                 .app = a, .r = relative(c->float_rect, base) };
}

static void collect(struct snap *sn)
{
    size_t nn = list_length(&wm.grid.nodes), k = 0;
    struct node **nodes = calloc(nn ? nn : 1, sizeof *nodes);
    if (!nodes)
        return;
    struct node *n;
    list_for_each(n, &wm.grid.nodes, link)
        nodes[k++] = n;
    qsort(nodes, nn, sizeof *nodes, node_cmp);
    for (size_t i = 0; i < nn; i++) {
        n = nodes[i];
        struct playout item;
        struct playout *tree = NULL;
        if (convert(sn, n->ws, &item)) {
            tree = playout_new_split(LAYOUT_SPLITH);
            if (tree && item.kind == PL_SPLIT)
                *tree = item;
            else if (tree)
                playout_add(tree, item);
            if (tree)
                tree->percent = 0;
        }
        size_t before = sn->p.nfloats;
        struct rect base = n->output ? n->output->rect
                         : n->last_area.w ? n->last_area
                         : wm.focus_out ? wm.focus_out->rect : wm.screen_rect;
        const struct client *c;
        list_for_each(c, &n->floating, float_link)
            if (!c->scratch)
                add_float(sn, c, false, n->gx, n->gy, base);
        bool floats = sn->p.nfloats > before;
        if (!tree && !n->name && !floats)
            continue;
        struct profile_node *pn = profile_add_node(&sn->p, n->gx, n->gy, n->name);
        if (pn)
            pn->tree = tree;
        else
            playout_free(tree);
    }
    free(nodes);
    struct rect base = wm.focus_out ? wm.focus_out->rect : wm.screen_rect;
    const struct client *c;
    list_for_each(c, &wm.scratchpad, float_link)
        add_float(sn, c, true, 0, 0, base);
    sn->p.has_focus = wm.cur != NULL;
    if (wm.cur) {
        sn->p.focus_x = wm.cur->gx;
        sn->p.focus_y = wm.cur->gy;
    }
    sn->p.timeout_s = wm.config ? wm.config->profile.timeout_s : PROFILE_TIMEOUT_DEFAULT;
}

static bool mkdirs(const char *path)
{
    char tmp[4096];
    snprintf(tmp, sizeof tmp, "%s", path);
    for (char *s = tmp + 1; *s; s++) {
        if (*s != '/')
            continue;
        *s = '\0';
        if (mkdir(tmp, 0755) < 0 && errno != EEXIST)
            return false;
        *s = '/';
    }
    return mkdir(tmp, 0755) == 0 || errno == EEXIST;
}

static bool write_file(const char *path, const struct buf *b, char **err)
{
    char dir[4096], tmp[4200], bak[4200];
    snprintf(dir, sizeof dir, "%s", path);
    char *slash = strrchr(dir, '/');
    if (slash)
        *slash = '\0';
    if (slash && !mkdirs(dir)) {
        if (asprintf(err, "cannot create %s: %s", dir, strerror(errno)) < 0)
            *err = NULL;
        return false;
    }
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    snprintf(bak, sizeof bak, "%s.bak", path);
    FILE *f = fopen(tmp, "w");
    bool ok = f && fwrite(b->data, 1, b->len, f) == b->len;
    if (f && fclose(f) != 0)
        ok = false;
    if (!ok) {
        if (asprintf(err, "cannot write %s: %s", tmp, strerror(errno)) < 0)
            *err = NULL;
        unlink(tmp);
        return false;
    }
    if (access(path, F_OK) == 0 && rename(path, bak) < 0)
        log_warn("snapshot: cannot keep the old profile as %s: %s", bak, strerror(errno));
    if (rename(tmp, path) < 0) {
        if (asprintf(err, "cannot write %s: %s", path, strerror(errno)) < 0)
            *err = NULL;
        unlink(tmp);
        return false;
    }
    return true;
}

/* "~/..." for paths in the home directory. */
static void tilde(const char *path, char *out, size_t len)
{
    const char *home = getenv("HOME");
    size_t hl = home ? strlen(home) : 0;
    if (hl > 1 && !strncmp(path, home, hl) && path[hl] == '/')
        snprintf(out, len, "~%s", path + hl);
    else
        snprintf(out, len, "%s", path);
}

bool startup_snapshot(char **msg, char **err)
{
    *msg = *err = NULL;
    char *path = config_profile_path();
    if (!path) {
        *err = strdup("no $HOME or $XDG_CONFIG_HOME to save the profile in");
        return false;
    }
    struct snap sn = { .skipped = BUF_INIT };
    profile_init(&sn.p);
    collect(&sn);

    struct buf out = BUF_INIT;
    char when[32];
    time_t now = time(NULL);
    strftime(when, sizeof when, "%Y-%m-%d %H:%M", localtime(&now));
    buf_printf(&out, "# deckwm startup profile, written by :snapshot on %s.\n"
                     "# Read after the config at login. Edit it, or run :snapshot again.\n",
               when);
    profile_write(&sn.p, &out);
    bool ok = !out.oom && write_file(path, &out, err);
    buf_free(&out);
    if (ok) {
        char shown[512];
        tilde(path, shown, sizeof shown);
        const char *sep = wm.theme ? wm.theme->separator : " | ";
        /* Line 1: what was saved and where; line 2: what was left out. */
        if (asprintf(msg, "%zu node%s%s%zu window%s saved\n%s%s", sn.p.nnodes,
                     sn.p.nnodes == 1 ? "" : "s", sep, sn.nwindows,
                     sn.nwindows == 1 ? "" : "s", sn.nskipped ? "skipped: " : shown,
                     sn.nskipped ? sn.skipped.data : "") < 0)
            *msg = NULL;
        log_info("snapshot: %zu nodes, %zu windows saved to %s", sn.p.nnodes, sn.nwindows,
                 path);
    } else if (!*err) {
        *err = strdup("out of memory");
    }
    buf_free(&sn.skipped);
    if (sn.desktop_loaded)
        app_list_free(&sn.desktop);
    profile_free(&sn.p);
    free(path);
    return ok;
}
