#include "commands.h"
#include "boot.h"
#include "buf.h"
#include "comp.h"
#include "deck.h"
#include "floating.h"
#include "gridmap.h"
#include "laptop.h"
#include "lock.h"
#include "log.h"
#include "notifyd.h"
#include "restart.h"
#include "spawn.h"
#include "startup.h"
#include "wm.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

bool cmd_fail(struct cmd_ctx *ctx, const char *fmt, ...)
{
    if (ctx->err) {
        char tmp[512];
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(tmp, sizeof tmp, fmt, ap);
        va_end(ap);
        buf_clear(ctx->err);
        buf_puts(ctx->err, tmp);
    }
    return false;
}

/* ---------- commands ---------- */

static bool c_nop(struct cmd_ctx *ctx, const struct words *w)
{
    return true;
}

static bool c_exec(struct cmd_ctx *ctx, const struct words *w)
{
    int i = 1;
    if (i < w->n && !strcmp(w->v[i], "--no-startup-id"))
        i++;
    if (i >= w->n)
        return cmd_fail(ctx, "exec needs a command");
    if (ctx->dry_run)
        return true;
    if (spawn_shell(words_rest(w, i)) < 0)
        return cmd_fail(ctx, "could not start process");
    return true;
}

static bool c_exit(struct cmd_ctx *ctx, const struct words *w)
{
    if (!ctx->dry_run) {
        log_info("exit requested");
        loop_quit(wm.loop, 0);
    }
    return true;
}

static bool c_restart(struct cmd_ctx *ctx, const struct words *w)
{
    if (ctx->dry_run)
        return true;
    restart_exec();
    return cmd_fail(ctx, "restart failed; see the log");
}

static bool c_screenshot(struct cmd_ctx *ctx, const struct words *w)
{
    if (w->v[1][0] != '/')
        return cmd_fail(ctx, "screenshot needs an absolute path");
    if (ctx->dry_run)
        return true;
    if (!comp_screenshot(w->v[1]))
        return cmd_fail(ctx, "not compositing; nothing to capture");
    return true;
}

static bool c_reload(struct cmd_ctx *ctx, const struct words *w)
{
    if (!ctx->dry_run)
        wm_reload();
    return true;
}

/* `preview FILE`: show another config without making it the config
 * (deckwm-setup while you choose); `preview off` goes back. */
static bool c_preview(struct cmd_ctx *ctx, const struct words *w)
{
    bool off = !strcmp(w->v[1], "off");
    if (!off && access(w->v[1], R_OK) != 0)
        return cmd_fail(ctx, "preview: cannot read %s", w->v[1]);
    if (!ctx->dry_run)
        wm_reload_from(off ? wm.config_path : w->v[1], false);
    return true;
}

static bool c_kill(struct cmd_ctx *ctx, const struct words *w)
{
    if (w->n > 1 && strcmp(w->v[1], "window") && strcmp(w->v[1], "client"))
        return cmd_fail(ctx, "kill takes 'window' (polite close) or 'client' (force)");
    if (ctx->dry_run)
        return true;
    struct client *c = wm.focus;
    if (!c)
        return cmd_fail(ctx, "no focused window");
    client_close(c, w->n > 1 && !strcmp(w->v[1], "client"));
    return true;
}

static struct con *need_selection(struct cmd_ctx *ctx)
{
    struct con *c = wm_selected_con();
    if (!c)
        cmd_fail(ctx, "nothing is focused");
    return c;
}

static bool c_focus(struct cmd_ctx *ctx, const struct words *w)
{
    const char *arg = w->v[1];
    enum direction dir;
    bool is_dir = direction_from_name(arg, &dir);
    char *end;
    long tag = strtol(arg, &end, 10);
    bool is_tag = *arg && !*end;
    if (!is_dir && !is_tag && strcmp(arg, "parent") && strcmp(arg, "child"))
        return cmd_fail(ctx, "focus takes left, right, up, down, parent, child or a window number");
    if (ctx->dry_run)
        return true;
    if (is_tag) {
        /* The number in a window's header. */
        struct client *c = wm_client_by_tag((int)tag);
        if (!c)
            return cmd_fail(ctx, "no window %ld on this node", tag);
        wm_focus(c);
        return true;
    }
    if (is_dir && wm.focus && !wm.focus->con && !wm.focus_con) {
        /* From a floating window or ICE panel, a direction drops back to
         * the tiled windows underneath. */
        struct con *leaf = con_focused_leaf(wm.cur->ws);
        if (leaf && leaf->client)
            wm_focus(leaf->client);
        return true;
    }
    struct con *sel = need_selection(ctx);
    if (!sel)
        return false;
    if (is_dir) {
        struct con *n = tree_neighbor(sel, dir);
        if (n && n->client) {
            wm_focus(n->client);
            return true;
        }
        /* At the edge of the node, continue onto the next output. */
        struct output *o = n ? NULL : output_neighbor(wm.focus_out, dir);
        if (o && o->node) {
            struct client *c = wm_node_focus_candidate(o->node);
            if (c) {
                wm_focus(c);
            } else {
                wm_set_focus_output(o);
                wm_focus(NULL);
            }
        }
        return true;
    }
    if (!strcmp(arg, "parent")) {
        if (sel->parent && sel->parent->type != CON_WORKSPACE)
            wm.focus_con = sel->parent;
        return true;
    }
    /* child: step back down toward the focused window. */
    if (wm.focus_con) {
        struct con *leaf = wm.focus ? wm.focus->con : NULL;
        struct con *x = leaf;
        while (x && x->parent != wm.focus_con)
            x = x->parent;
        wm.focus_con = (x && x->type != CON_WINDOW) ? x : NULL;
    }
    return true;
}

static bool c_move(struct cmd_ctx *ctx, const struct words *w)
{
    enum direction dir;
    if (!strcmp(w->v[1], "scratchpad")) {
        if (ctx->dry_run)
            return true;
        if (!wm.focus)
            return cmd_fail(ctx, "no focused window");
        scratchpad_move(wm.focus);
        return true;
    }
    if (!direction_from_name(w->v[1], &dir))
        return cmd_fail(ctx, "move takes left, right, up, down or scratchpad");
    if (ctx->dry_run)
        return true;
    if (wm.focus && wm.focus->floating && !wm.focus_con) {
        /* Nudge floating windows by a gap's worth of steps. */
        struct client *c = wm.focus;
        int step = 40;
        struct rect *r = &c->float_rect;
        switch (dir) {
        case DIR_LEFT: r->x -= step; break;
        case DIR_RIGHT: r->x += step; break;
        case DIR_UP: r->y -= step; break;
        case DIR_DOWN: r->y += step; break;
        }
        wm_arrange();
        return true;
    }
    struct con *sel = need_selection(ctx);
    if (!sel)
        return false;
    tree_move(sel, dir);
    /* Cleanup may have collapsed the selected container. Keep it only if
     * it is still above the focused window (checked without touching it). */
    bool alive = false;
    for (struct con *x = wm.focus ? wm.focus->con : NULL; x; x = x->parent)
        if (x == wm.focus_con)
            alive = true;
    if (!alive)
        wm.focus_con = NULL;
    wm_arrange();
    return true;
}

static bool parse_orientation(const char *s, enum layout *out)
{
    if (!strcmp(s, "h") || !strcmp(s, "horizontal"))
        *out = LAYOUT_SPLITH;
    else if (!strcmp(s, "v") || !strcmp(s, "vertical"))
        *out = LAYOUT_SPLITV;
    else
        return false;
    return true;
}

static bool c_split(struct cmd_ctx *ctx, const struct words *w)
{
    enum layout o = LAYOUT_SPLITH;
    bool toggle = !strcmp(w->v[1], "toggle") || !strcmp(w->v[1], "t");
    if (!toggle && !parse_orientation(w->v[1], &o))
        return cmd_fail(ctx, "split takes h, v or toggle");
    if (ctx->dry_run)
        return true;
    struct con *sel = need_selection(ctx);
    if (!sel)
        return false;
    if (toggle) {
        struct con *p = sel->type == CON_WORKSPACE ? sel : sel->parent;
        o = p->layout == LAYOUT_SPLITH ? LAYOUT_SPLITV : LAYOUT_SPLITH;
    }
    tree_split(sel, o);
    wm_arrange();
    return true;
}

static bool c_layout(struct cmd_ctx *ctx, const struct words *w)
{
    enum layout l;
    bool toggle_split = false, toggle_all = false;
    if (!strcmp(w->v[1], "toggle")) {
        const char *what = w->n > 2 ? w->v[2] : "split";
        if (!strcmp(what, "split"))
            toggle_split = true;
        else if (!strcmp(what, "all"))
            toggle_all = true;
        else
            return cmd_fail(ctx, "layout toggle takes split or all");
    } else if (!layout_from_name(w->v[1], &l) || w->n > 2) {
        return cmd_fail(ctx, "layout takes splith, splitv, tabbed, stacking or toggle");
    }
    if (ctx->dry_run)
        return true;
    struct con *sel = need_selection(ctx);
    if (!sel)
        return false;
    if (toggle_split)
        tree_toggle_split(sel);
    else if (toggle_all)
        tree_toggle_all(sel);
    else
        tree_set_layout(sel, l);
    wm_arrange();
    return true;
}

static bool c_resize(struct cmd_ctx *ctx, const struct words *w)
{
    bool grow;
    if (!strcmp(w->v[1], "grow"))
        grow = true;
    else if (!strcmp(w->v[1], "shrink"))
        grow = false;
    else
        return cmd_fail(ctx, "resize takes grow or shrink");
    bool horiz;
    if (!strcmp(w->v[2], "width") || !strcmp(w->v[2], "left") || !strcmp(w->v[2], "right"))
        horiz = true;
    else if (!strcmp(w->v[2], "height") || !strcmp(w->v[2], "up") || !strcmp(w->v[2], "down"))
        horiz = false;
    else
        return cmd_fail(ctx, "resize needs width or height");
    long amount = 10;
    bool px = false;
    if (w->n > 3) {
        char *end;
        amount = strtol(w->v[3], &end, 10);
        if (*end || amount <= 0 || amount > 10000)
            return cmd_fail(ctx, "resize amount must be a positive number");
        if (w->n > 4) {
            if (!strcmp(w->v[4], "px"))
                px = true;
            else if (strcmp(w->v[4], "ppt"))
                return cmd_fail(ctx, "resize unit must be px or ppt");
        }
        /* i3 syntax: "10 px or 10 ppt" uses the ppt part when tiling. */
        if (w->n > 6 && !strcmp(w->v[5], "or")) {
            amount = strtol(w->v[6], &end, 10);
            px = w->n > 7 && !strcmp(w->v[7], "px");
        }
    }
    if (ctx->dry_run)
        return true;
    struct con *sel = need_selection(ctx);
    if (!sel)
        return false;
    int ppt = (int)amount;
    if (px) {
        struct con *p = sel->parent ? sel->parent : sel;
        int extent = horiz ? p->rect.w : p->rect.h;
        ppt = extent > 0 ? (int)(amount * 100 / extent) : 0;
        if (ppt < 1)
            ppt = 1;
    }
    tree_resize(sel, horiz, grow ? ppt : -ppt);
    wm_arrange();
    return true;
}

static bool c_fullscreen(struct cmd_ctx *ctx, const struct words *w)
{
    const char *arg = w->n > 1 ? w->v[1] : "toggle";
    if (strcmp(arg, "toggle") && strcmp(arg, "enable") && strcmp(arg, "disable"))
        return cmd_fail(ctx, "fullscreen takes toggle, enable or disable");
    if (ctx->dry_run)
        return true;
    if (!wm.focus)
        return cmd_fail(ctx, "no focused window");
    bool on = !strcmp(arg, "toggle") ? !wm.focus->fullscreen : !strcmp(arg, "enable");
    client_set_fullscreen(wm.focus, on);
    return true;
}

/* Resolve a node target: left|right|up|down (from the current node), x,y
 * (1-based), or a number key 1-9. Sets *n to NULL when the target is
 * valid but leads nowhere (grid edge, unused number). */
static bool node_target(struct cmd_ctx *ctx, const char *arg, struct node **n)
{
    enum direction dir;
    int gx, gy;
    char *end;
    long slot = strtol(arg, &end, 10);
    *n = NULL;
    if (direction_from_name(arg, &dir)) {
        if (!ctx->dry_run && grid_step(&wm.grid, wm.cur->gx, wm.cur->gy, dir, &gx, &gy))
            *n = grid_ensure(&wm.grid, gx, gy);
        return true;
    }
    if (*arg && !*end) {
        if (slot < 1 || slot > GRID_SLOTS)
            return cmd_fail(ctx, "number keys go from 1 to %d", GRID_SLOTS);
        if (!ctx->dry_run)
            *n = grid_slot(&wm.grid, (int)slot);
        return true;
    }
    if (grid_parse_coords(arg, &gx, &gy)) {
        if (!ctx->dry_run) {
            if (!grid_in_bounds(&wm.grid, gx, gy))
                return cmd_fail(ctx, "%s is outside the %dx%d grid", arg,
                                wm.grid.cols, wm.grid.rows);
            *n = grid_ensure(&wm.grid, gx, gy);
        }
        return true;
    }
    return cmd_fail(ctx, "expected left, right, up, down, x,y or a number 1-%d", GRID_SLOTS);
}

/* `output DIR|next|NAME`: the node shown on that output. */
static bool output_target(struct cmd_ctx *ctx, const struct words *w, struct node **n)
{
    *n = NULL;
    if (w->n != 3)
        return cmd_fail(ctx, "usage: %s output left|right|up|down|next|NAME", w->v[0]);
    if (ctx->dry_run)
        return true;
    enum direction dir;
    struct output *o;
    if (!strcmp(w->v[2], "next"))
        o = output_next(wm.focus_out);
    else if (direction_from_name(w->v[2], &dir))
        o = output_neighbor(wm.focus_out, dir);
    else
        o = output_find(w->v[2]);
    if (o)
        *n = o->node;
    return true;
}

static bool c_jack(struct cmd_ctx *ctx, const struct words *w)
{
    struct node *n;
    if (!strcmp(w->v[1], "output")) {
        if (!output_target(ctx, w, &n))
            return false;
    } else if (w->n > 2) {
        return cmd_fail(ctx, "usage: jack left|right|up|down|x,y|N|output ...");
    } else if (!node_target(ctx, w->v[1], &n)) {
        return false;
    }
    if (ctx->dry_run || !n)
        return true;
    wm_show_node(n);
    return true;
}

static bool c_carry(struct cmd_ctx *ctx, const struct words *w)
{
    struct node *n;
    if (!strcmp(w->v[1], "output")) {
        if (!output_target(ctx, w, &n))
            return false;
    } else if (w->n > 2) {
        return cmd_fail(ctx, "usage: carry left|right|up|down|x,y|N|output ...");
    } else if (!node_target(ctx, w->v[1], &n)) {
        return false;
    }
    if (ctx->dry_run || !n)
        return true;
    struct client *c = wm.focus;
    if (!c || !c->node) {
        wm_show_node(n);
        return true;
    }
    wm_move_client_to_node(c, n);
    wm_show_node(n);
    wm_focus(c);
    return true;
}

static bool c_name(struct cmd_ctx *ctx, const struct words *w)
{
    /* name [--node X,Y] [NAME]: the current node, or another one. */
    int first = 1, gx = 0, gy = 0;
    bool other = w->n > 2 && !strcmp(w->v[1], "--node");
    if (other) {
        if (!grid_parse_coords(w->v[2], &gx, &gy))
            return cmd_fail(ctx, "name --node takes x,y");
        first = 3;
    }
    const char *name = first < w->n ? words_rest(w, first) : "";
    if (strlen(name) > 32)
        return cmd_fail(ctx, "node names are limited to 32 characters");
    if (ctx->dry_run)
        return true;
    struct node *n = wm.cur;
    if (other) {
        n = grid_ensure(&wm.grid, gx, gy);
        if (!n)
            return cmd_fail(ctx, "%s is outside the %dx%d grid", w->v[2], wm.grid.cols,
                            wm.grid.rows);
    }
    free(n->name);
    /* Join the words so quotes are removed but spacing is kept simple. */
    struct buf b = BUF_INIT;
    for (int i = first; i < w->n; i++) {
        if (i > first)
            buf_putc(&b, ' ');
        buf_puts(&b, w->v[i]);
    }
    n->name = b.len ? buf_steal(&b) : NULL;
    buf_free(&b);
    wm_refresh_node(n);
    return true;
}

static bool c_pin(struct cmd_ctx *ctx, const struct words *w)
{
    char *end;
    long slot = strtol(w->v[1], &end, 10);
    if (*end || slot < 1 || slot > GRID_SLOTS)
        return cmd_fail(ctx, "pin takes a number 1-%d", GRID_SLOTS);
    int gx = 0, gy = 0;
    if (w->n > 2 && !grid_parse_coords(w->v[2], &gx, &gy))
        return cmd_fail(ctx, "pin target must look like x,y");
    if (ctx->dry_run)
        return true;
    struct node *n = wm.cur;
    if (w->n > 2) {
        n = grid_ensure(&wm.grid, gx, gy);
        if (!n)
            return cmd_fail(ctx, "%s is outside the %dx%d grid", w->v[2],
                            wm.grid.cols, wm.grid.rows);
    }
    grid_pin(&wm.grid, n, (int)slot);
    wm_refresh_node(n);
    return true;
}

static bool c_unpin(struct cmd_ctx *ctx, const struct words *w)
{
    long slot = 0;
    if (w->n > 1) {
        char *end;
        slot = strtol(w->v[1], &end, 10);
        if (*end || slot < 0 || slot > GRID_SLOTS)
            return cmd_fail(ctx, "unpin takes a number 1-%d", GRID_SLOTS);
    }
    if (ctx->dry_run)
        return true;
    /* No number (or 0): release the current node's pin. */
    if (slot == 0) {
        if (!wm.cur->pinned)
            return true;
        slot = wm.cur->slot;
    }
    struct node *n = grid_slot(&wm.grid, (int)slot);
    grid_unpin(&wm.grid, (int)slot);
    if (n)
        wm_refresh_node(n);
    return true;
}

static bool c_floating(struct cmd_ctx *ctx, const struct words *w)
{
    const char *arg = w->n > 1 ? w->v[1] : "toggle";
    if (strcmp(arg, "toggle") && strcmp(arg, "enable") && strcmp(arg, "disable"))
        return cmd_fail(ctx, "floating takes toggle, enable or disable");
    if (ctx->dry_run)
        return true;
    struct client *c = wm.focus;
    if (!c)
        return cmd_fail(ctx, "no focused window");
    bool on = !strcmp(arg, "toggle") ? !c->floating : !strcmp(arg, "enable");
    client_set_floating(c, on);
    return true;
}

static bool c_scratchpad(struct cmd_ctx *ctx, const struct words *w)
{
    if (strcmp(w->v[1], "show"))
        return cmd_fail(ctx, "usage: scratchpad show");
    if (!ctx->dry_run)
        scratchpad_show();
    return true;
}

static bool c_ice(struct cmd_ctx *ctx, const struct words *w)
{
    if (ctx->dry_run)
        return true; /* panels are checked against the config at run time */
    if (!ice_toggle(w->v[1]))
        return cmd_fail(ctx, "no ICE panel named \"%s\"", w->v[1]);
    return true;
}

static bool c_console(struct cmd_ctx *ctx, const struct words *w)
{
    const char *arg = w->n > 1 ? w->v[1] : "apps";
    enum deck_start how = !strcmp(arg, "apps") ? DECK_APPS
                        : !strcmp(arg, "command") ? DECK_COMMAND
                        : !strcmp(arg, "shell") ? DECK_SHELL : (enum deck_start)-1;
    if ((int)how < 0)
        return cmd_fail(ctx, "console takes apps, command or shell");
    if (ctx->dry_run)
        return true;
    const char *err = NULL;
    if (!deck_toggle(how, &err))
        return cmd_fail(ctx, "%s", err);
    return true;
}

/* An optional step in percent after up/down (default 5). */
static bool step_arg(struct cmd_ctx *ctx, const struct words *w, int *step)
{
    *step = 5;
    if (w->n < 3)
        return true;
    char *end;
    long v = strtol(w->v[2], &end, 10);
    if ((*end && strcmp(end, "%")) || v < 1 || v > 100)
        return cmd_fail(ctx, "the step is a percentage 1-100");
    *step = (int)v;
    return true;
}

static bool c_volume(struct cmd_ctx *ctx, const struct words *w)
{
    const char *what = w->v[1];
    bool updown = !strcmp(what, "up") || !strcmp(what, "down");
    if (!updown && strcmp(what, "mute") && strcmp(what, "mic-mute"))
        return cmd_fail(ctx, "volume takes up, down, mute or mic-mute");
    if (!updown && w->n > 2)
        return cmd_fail(ctx, "volume %s takes no step", what);
    int step;
    if (!step_arg(ctx, w, &step))
        return false;
    if (ctx->dry_run)
        return true;
    const char *err = NULL;
    return laptop_volume(what, step, &err) || cmd_fail(ctx, "%s", err);
}

static bool c_brightness(struct cmd_ctx *ctx, const struct words *w)
{
    const char *what = w->v[1];
    if (strcmp(what, "up") && strcmp(what, "down"))
        return cmd_fail(ctx, "brightness takes up or down");
    int step;
    if (!step_arg(ctx, w, &step))
        return false;
    if (ctx->dry_run)
        return true;
    const char *err = NULL;
    return laptop_brightness(!strcmp(what, "up") ? step : -step, &err) ||
           cmd_fail(ctx, "%s", err);
}

static bool c_wifi(struct cmd_ctx *ctx, const struct words *w)
{
    if (strcmp(w->v[1], "toggle"))
        return cmd_fail(ctx, "usage: wifi toggle");
    if (ctx->dry_run)
        return true;
    const char *err = NULL;
    return laptop_wifi_toggle(&err) || cmd_fail(ctx, "%s", err);
}

static bool c_display(struct cmd_ctx *ctx, const struct words *w)
{
    if (ctx->dry_run)
        return true;
    const char *err = NULL;
    return laptop_display(&err) || cmd_fail(ctx, "%s", err);
}

static bool c_osd(struct cmd_ctx *ctx, const struct words *w)
{
    const char *what = w->v[1];
    if (strcmp(what, "volume") && strcmp(what, "mic") && strcmp(what, "brightness") &&
        strcmp(what, "wifi"))
        return cmd_fail(ctx, "osd shows volume, mic, brightness or wifi");
    if (ctx->dry_run)
        return true;
    const char *err = NULL;
    return laptop_show(what, &err) || cmd_fail(ctx, "%s", err);
}

static bool c_notify(struct cmd_ctx *ctx, const struct words *w)
{
    const char *what = w->v[1];
    const char *arg = w->n > 2 ? w->v[2] : "toggle";
    if (!strcmp(what, "dismiss") || !strcmp(what, "dismiss-all")) {
        if (w->n > 2)
            return cmd_fail(ctx, "notify %s takes nothing more", what);
        if (!ctx->dry_run)
            notifyd_dismiss(!strcmp(what, "dismiss-all"));
        return true;
    }
    if (!strcmp(what, "dnd")) {
        int mode = !strcmp(arg, "toggle") ? -1 : !strcmp(arg, "on") ? 1 : !strcmp(arg, "off") ? 0
                 : -2;
        if (mode == -2)
            return cmd_fail(ctx, "notify dnd takes on, off or toggle");
        if (!ctx->dry_run)
            notifyd_dnd(mode);
        return true;
    }
    return cmd_fail(ctx, "usage: notify dismiss|dismiss-all|dnd [on|off|toggle]");
}

static bool c_lock(struct cmd_ctx *ctx, const struct words *w)
{
    if (ctx->dry_run)
        return true;
    const char *err = NULL;
    return lock_now(&err) || cmd_fail(ctx, "%s", err);
}

static bool c_diag(struct cmd_ctx *ctx, const struct words *w)
{
    if (ctx->dry_run)
        return true;
    const char *err = NULL;
    return boot_diag(&err) || cmd_fail(ctx, "%s", err);
}

static bool c_snapshot(struct cmd_ctx *ctx, const struct words *w)
{
    if (ctx->dry_run)
        return true;
    char *msg = NULL, *err = NULL;
    if (!startup_snapshot(&msg, &err)) {
        cmd_fail(ctx, "snapshot: %s", err ? err : "failed");
        free(err);
        return false;
    }
    /* "summary\ndetail": the readout shows both lines. */
    char *nl = msg ? strchr(msg, '\n') : NULL;
    if (nl)
        *nl = '\0';
    laptop_osd_message("SNAP", msg ? msg : "saved", nl ? nl + 1 : NULL, NULL);
    free(msg);
    return true;
}

static bool c_notifications(struct cmd_ctx *ctx, const struct words *w)
{
    if (ctx->dry_run)
        return true;
    const char *err = NULL;
    return notifyd_history(&err) || cmd_fail(ctx, "%s", err);
}

static bool c_map(struct cmd_ctx *ctx, const struct words *w)
{
    bool window = w->n > 1 && !strcmp(w->v[1], "window");
    if (w->n > 1 && !window)
        return cmd_fail(ctx, "usage: map [window]");
    if (ctx->dry_run)
        return true;
    const char *err = NULL;
    if (!(window ? gridmap_window(&err) : gridmap_toggle(&err)))
        return cmd_fail(ctx, "%s", err);
    return true;
}

static bool c_effects(struct cmd_ctx *ctx, const struct words *w)
{
    const char *arg = w->n > 1 ? w->v[1] : "toggle";
    int mode = !strcmp(arg, "toggle") ? -1 : !strcmp(arg, "on") ? 1 : !strcmp(arg, "off") ? 0
             : -2;
    if (mode == -2)
        return cmd_fail(ctx, "effects takes toggle, on or off");
    if (ctx->dry_run)
        return true;
    if (!comp_effects_set(mode))
        return cmd_fail(ctx, "effects need deckwm's compositor, which is not running");
    return true;
}

const struct cmd_def cmd_table[] = {
    { "console", 0, 1, c_console, "console [apps|command|shell]" },
    { "effects", 0, 1, c_effects, "effects [toggle|on|off]" },
    { "map", 0, 1, c_map, "map [window]" },
    { "volume", 1, 2, c_volume, "volume up|down [N] | mute | mic-mute" },
    { "brightness", 1, 2, c_brightness, "brightness up|down [N]" },
    { "wifi", 1, 1, c_wifi, "wifi toggle" },
    { "display", 0, 0, c_display, "display" },
    { "osd", 1, 1, c_osd, "osd volume|mic|brightness|wifi" },
    { "notify", 1, 2, c_notify, "notify dismiss|dismiss-all|dnd [on|off|toggle]" },
    { "notifications", 0, 0, c_notifications, "notifications" },
    { "lock", 0, 0, c_lock, "lock" },
    { "snapshot", 0, 0, c_snapshot, "snapshot" },
    { "diag", 0, 0, c_diag, "diag" },
    { "floating", 0, 1, c_floating, "floating [toggle|enable|disable]" },
    { "scratchpad", 1, 1, c_scratchpad, "scratchpad show" },
    { "ice", 1, 1, c_ice, "ice NAME" },
    { "jack", 1, 2, c_jack, "jack left|right|up|down|x,y|N|output DIR|next|NAME" },
    { "carry", 1, 2, c_carry, "carry left|right|up|down|x,y|N|output DIR|next|NAME" },
    { "name", 0, -1, c_name, "name [--node x,y] [NAME]" },
    { "pin", 1, 2, c_pin, "pin N [x,y]" },
    { "unpin", 0, 1, c_unpin, "unpin [N]" },
    { "nop", 0, -1, c_nop, "nop [comment]" },
    { "exec", 1, -1, c_exec, "exec [--no-startup-id] COMMAND" },
    { "exit", 0, 0, c_exit, "exit" },
    { "reload", 0, 0, c_reload, "reload" },
    { "preview", 1, 1, c_preview, "preview FILE|off" },
    { "restart", 0, 0, c_restart, "restart" },
    { "screenshot", 1, 1, c_screenshot, "screenshot /path/to/file.ppm" },
    { "kill", 0, 1, c_kill, "kill [window|client]" },
    { "focus", 1, 1, c_focus, "focus left|right|up|down|parent|child|N" },
    { "move", 1, 1, c_move, "move left|right|up|down|scratchpad" },
    { "split", 1, 1, c_split, "split h|v|toggle" },
    { "layout", 1, 2, c_layout, "layout splith|splitv|tabbed|stacking|toggle [split|all]" },
    { "resize", 2, 7, c_resize, "resize grow|shrink width|height [N [px|ppt]]" },
    { "fullscreen", 0, 1, c_fullscreen, "fullscreen [toggle|enable|disable]" },
    { NULL, 0, 0, NULL, NULL },
};

/* ---------- engine ---------- */

static const struct cmd_def *find(const char *name)
{
    for (const struct cmd_def *d = cmd_table; d->name; d++)
        if (!strcmp(d->name, name))
            return d;
    return NULL;
}

static bool run_one(const char *text, size_t len, bool dry_run, struct buf *err)
{
    char *seg = strndup(text, len);
    if (!seg)
        return false;
    struct words w;
    const char *werr = NULL;
    bool ok;
    struct cmd_ctx ctx = { .dry_run = dry_run, .err = err };
    if (!words_split(seg, (size_t)-1, &w, &werr)) {
        ok = cmd_fail(&ctx, "%s", werr);
    } else if (w.n == 0) {
        ok = true; /* empty segment, e.g. trailing ';' */
    } else {
        const struct cmd_def *d = find(w.v[0]);
        int nargs = w.n - 1;
        if (!d)
            ok = cmd_fail(&ctx, "unknown command \"%s\"", w.v[0]);
        else if (nargs < d->min_args || (d->max_args >= 0 && nargs > d->max_args))
            ok = cmd_fail(&ctx, "usage: %s", d->usage);
        else
            ok = d->fn(&ctx, &w);
    }
    words_free(&w);
    free(seg);
    return ok;
}

static bool run_chain(const char *text, bool dry_run, char **err)
{
    struct buf e = BUF_INIT;
    bool ok = true;
    const char *s = text;
    for (;;) {
        const char *sep = words_find_separator(s);
        if (!run_one(s, (size_t)(sep - s), dry_run, &e)) {
            ok = false;
            break;
        }
        if (!*sep)
            break;
        s = sep + 1;
    }
    if (err)
        *err = ok ? NULL : (e.len ? buf_steal(&e) : strdup("command failed"));
    buf_free(&e);
    return ok;
}

bool cmd_run(const char *text, char **err)
{
    return run_chain(text, false, err);
}

bool cmd_check(const char *text, char **err)
{
    return run_chain(text, true, err);
}
