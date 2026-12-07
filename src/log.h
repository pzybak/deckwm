#ifndef DECKWM_LOG_H
#define DECKWM_LOG_H

#include <stddef.h>
#include <time.h>

enum log_level { LOG_DEBUG, LOG_INFO, LOG_WARN, LOG_ERROR };

void log_set_level(enum log_level level);
void log_msg(enum log_level level, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));

#define log_debug(...) log_msg(LOG_DEBUG, __VA_ARGS__)
#define log_info(...)  log_msg(LOG_INFO, __VA_ARGS__)
#define log_warn(...)  log_msg(LOG_WARN, __VA_ARGS__)
#define log_error(...) log_msg(LOG_ERROR, __VA_ARGS__)

/* Warnings and errors are also kept in memory for :diag. */
#define LOG_KEEP 16
struct log_entry {
    enum log_level level;
    time_t when;
    char msg[200];
};
/* How many of this level were logged since start (WARN or ERROR). */
unsigned log_count(enum log_level level);
/* The i-th most recent kept warning or error (0 = newest), or NULL. */
const struct log_entry *log_recent(size_t i);

#endif
