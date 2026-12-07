/* Per-process CPU, memory and disk I/O from /proc, for window frames.
 * The root is configurable so tests can use a fake /proc tree. */
#ifndef DECKWM_PROCSTAT_H
#define DECKWM_PROCSTAT_H

#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>

struct proc_stats {
    pid_t pid;
    bool valid;             /* at least two samples taken */
    double cpu;             /* percent of one core since the last sample */
    uint64_t rss_kb;
    double io_kbs;          /* disk read + write KB/s; -1 if unreadable */
    /* Previous sample. */
    uint64_t last_ticks, last_io, last_ms;
    bool have_last;
};

/* Take a sample at time now_ms (monotonic). Returns false if the process
 * is gone. Root is usually "/proc". */
bool procstat_sample(const char *root, struct proc_stats *s, uint64_t now_ms);

/* A snapshot of every process, so a window's numbers can include its
 * children (a terminal's shell and jobs, a browser's content processes). */
struct proc_entry {
    pid_t pid, ppid;
    uint64_t ticks, rss_kb, io;
    bool have_io;
};
struct proc_table {
    struct proc_entry *e;
    size_t n, cap;
};
/* Read all of root/<pid>. Returns false only on a missing root. */
bool procstat_scan(const char *root, struct proc_table *t);
void procstat_table_free(struct proc_table *t);
/* Sample s->pid and all its descendants from a table taken at now_ms. */
bool procstat_sample_tree(const struct proc_table *t, struct proc_stats *s, uint64_t now_ms);

/* Human-readable sizes: "512M", "1.2G", "980k" (input in KB). */
void procstat_fmt_kb(char *out, size_t len, double kb);

#endif
