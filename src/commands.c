#include "commands.h"
#include "buf.h"
#include "log.h"
#include "spawn.h"
#include "wm.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

static bool c_reload(struct cmd_ctx *ctx, const struct words *w)
{
    if (!ctx->dry_run)
        wm_reload();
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
    wm_close_client(c, w->n > 1 && !strcmp(w->v[1], "client"));
    return true;
}

const struct cmd_def cmd_table[] = {
    { "nop", 0, -1, c_nop, "nop [comment]" },
    { "exec", 1, -1, c_exec, "exec [--no-startup-id] COMMAND" },
    { "exit", 0, 0, c_exit, "exit" },
    { "reload", 0, 0, c_reload, "reload" },
    { "kill", 0, 1, c_kill, "kill [window|client]" },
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
