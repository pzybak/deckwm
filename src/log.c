#include "log.h"

#include <stdarg.h>
#include <stdio.h>

static enum log_level min_level = LOG_INFO;
static struct log_entry kept[LOG_KEEP];
static size_t nkept, next_slot;
static unsigned counts[2];

void log_set_level(enum log_level level)
{
    min_level = level;
}

void log_msg(enum log_level level, const char *fmt, ...)
{
    static const char *const names[] = { "debug", "info", "warn", "error" };
    if (level >= LOG_WARN) {
        struct log_entry *e = &kept[next_slot];
        e->level = level;
        e->when = time(NULL);
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(e->msg, sizeof e->msg, fmt, ap);
        va_end(ap);
        next_slot = (next_slot + 1) % LOG_KEEP;
        if (nkept < LOG_KEEP)
            nkept++;
        counts[level - LOG_WARN]++;
    }
    if (level < min_level)
        return;
    fprintf(stderr, "deckwm [%s] ", names[level]);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}

unsigned log_count(enum log_level level)
{
    return level >= LOG_WARN ? counts[level - LOG_WARN] : 0;
}

const struct log_entry *log_recent(size_t i)
{
    if (i >= nkept)
        return NULL;
    return &kept[(next_slot + LOG_KEEP - 1 - i) % LOG_KEEP];
}
