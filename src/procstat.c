#include "procstat.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static bool read_file(const char *path, char *buf, size_t len)
{
    FILE *f = fopen(path, "r");
    if (!f)
        return false;
    size_t n = fread(buf, 1, len - 1, f);
    fclose(f);
    buf[n] = '\0';
    return n > 0;
}

bool procstat_sample(const char *root, struct proc_stats *s, uint64_t now_ms)
{
    if (s->pid <= 0)
        return false;
    char path[256], buf[2048];
    snprintf(path, sizeof path, "%s/%d/stat", root, (int)s->pid);
    if (!read_file(path, buf, sizeof buf))
        return false;
    /* The command name sits in parentheses and may contain anything. */
    char *p = strrchr(buf, ')');
    if (!p)
        return false;
    unsigned long long utime = 0, stime = 0;
    /* Fields after ")": state ppid pgrp session tty tpgid flags minflt
     * cminflt majflt cmajflt utime stime ... */
    if (sscanf(p + 2, "%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %llu %llu",
               &utime, &stime) != 2)
        return false;
    uint64_t ticks = utime + stime;

    snprintf(path, sizeof path, "%s/%d/statm", root, (int)s->pid);
    unsigned long long size_pages = 0, rss_pages = 0;
    if (read_file(path, buf, sizeof buf))
        sscanf(buf, "%llu %llu", &size_pages, &rss_pages);
    long page = sysconf(_SC_PAGESIZE);
    s->rss_kb = rss_pages * (uint64_t)(page > 0 ? page : 4096) / 1024;

    /* /proc/PID/io is only readable for our own processes. */
    uint64_t io = 0;
    bool have_io = false;
    snprintf(path, sizeof path, "%s/%d/io", root, (int)s->pid);
    if (read_file(path, buf, sizeof buf)) {
        unsigned long long rb = 0, wb = 0;
        char *r = strstr(buf, "read_bytes:"), *w = strstr(buf, "\nwrite_bytes:");
        if (r && w && sscanf(r, "read_bytes: %llu", &rb) == 1 &&
            sscanf(w + 1, "write_bytes: %llu", &wb) == 1) {
            io = rb + wb;
            have_io = true;
        }
    }

    if (s->have_last && now_ms > s->last_ms) {
        double secs = (double)(now_ms - s->last_ms) / 1000.0;
        long hz = sysconf(_SC_CLK_TCK);
        double dt = (double)(ticks >= s->last_ticks ? ticks - s->last_ticks : 0);
        s->cpu = dt / (double)(hz > 0 ? hz : 100) / secs * 100.0;
        s->io_kbs = have_io ? (double)(io >= s->last_io ? io - s->last_io : 0) / 1024.0 / secs
                            : -1;
        s->valid = true;
    }
    s->last_ticks = ticks;
    s->last_io = io;
    s->last_ms = now_ms;
    s->have_last = true;
    return true;
}

static bool read_entry(const char *root, pid_t pid, struct proc_entry *e)
{
    char path[256], buf[2048];
    snprintf(path, sizeof path, "%s/%d/stat", root, (int)pid);
    if (!read_file(path, buf, sizeof buf))
        return false;
    char *p = strrchr(buf, ')');
    int ppid = 0;
    unsigned long long utime = 0, stime = 0;
    if (!p || sscanf(p + 2, "%*c %d %*d %*d %*d %*d %*u %*u %*u %*u %*u %llu %llu",
                     &ppid, &utime, &stime) != 3)
        return false;
    e->pid = pid;
    e->ppid = ppid;
    e->ticks = utime + stime;
    snprintf(path, sizeof path, "%s/%d/statm", root, (int)pid);
    unsigned long long sz = 0, rss = 0;
    if (read_file(path, buf, sizeof buf))
        sscanf(buf, "%llu %llu", &sz, &rss);
    long page = sysconf(_SC_PAGESIZE);
    e->rss_kb = rss * (uint64_t)(page > 0 ? page : 4096) / 1024;
    e->have_io = false;
    e->io = 0;
    snprintf(path, sizeof path, "%s/%d/io", root, (int)pid);
    if (read_file(path, buf, sizeof buf)) {
        unsigned long long rb = 0, wb = 0;
        char *r = strstr(buf, "read_bytes:"), *w = strstr(buf, "\nwrite_bytes:");
        if (r && w && sscanf(r, "read_bytes: %llu", &rb) == 1 &&
            sscanf(w + 1, "write_bytes: %llu", &wb) == 1) {
            e->io = rb + wb;
            e->have_io = true;
        }
    }
    return true;
}

bool procstat_scan(const char *root, struct proc_table *t)
{
    t->n = 0;
    DIR *d = opendir(root);
    if (!d)
        return false;
    struct dirent *de;
    while ((de = readdir(d))) {
        char *end;
        long pid = strtol(de->d_name, &end, 10);
        if (*end || pid <= 0)
            continue;
        if (t->n == t->cap) {
            size_t cap = t->cap ? t->cap * 2 : 512;
            struct proc_entry *a = realloc(t->e, cap * sizeof *a);
            if (!a)
                break;
            t->e = a;
            t->cap = cap;
        }
        if (read_entry(root, (pid_t)pid, &t->e[t->n]))
            t->n++;
    }
    closedir(d);
    return true;
}

void procstat_table_free(struct proc_table *t)
{
    free(t->e);
    memset(t, 0, sizeof *t);
}

/* Is p a descendant of (or equal to) root, within a few generations? */
static bool under(const struct proc_table *t, pid_t p, pid_t root)
{
    for (int depth = 0; p > 1 && depth < 16; depth++) {
        if (p == root)
            return true;
        pid_t parent = 0;
        for (size_t i = 0; i < t->n; i++)
            if (t->e[i].pid == p) {
                parent = t->e[i].ppid;
                break;
            }
        p = parent;
    }
    return false;
}

bool procstat_sample_tree(const struct proc_table *t, struct proc_stats *s, uint64_t now_ms)
{
    if (s->pid <= 0)
        return false;
    uint64_t ticks = 0, rss = 0, io = 0;
    bool found = false, have_io = true;
    for (size_t i = 0; i < t->n; i++) {
        const struct proc_entry *e = &t->e[i];
        if (!under(t, e->pid, s->pid))
            continue;
        found = true;
        ticks += e->ticks;
        rss += e->rss_kb;
        io += e->io;
        have_io = have_io && e->have_io;
    }
    if (!found)
        return false;
    s->rss_kb = rss;
    if (s->have_last && now_ms > s->last_ms) {
        double secs = (double)(now_ms - s->last_ms) / 1000.0;
        long hz = sysconf(_SC_CLK_TCK);
        /* Children exiting make the sum drop; count that as zero. */
        double dt = (double)(ticks >= s->last_ticks ? ticks - s->last_ticks : 0);
        s->cpu = dt / (double)(hz > 0 ? hz : 100) / secs * 100.0;
        s->io_kbs = have_io ? (double)(io >= s->last_io ? io - s->last_io : 0) / 1024.0 / secs
                            : -1;
        s->valid = true;
    }
    s->last_ticks = ticks;
    s->last_io = io;
    s->last_ms = now_ms;
    s->have_last = true;
    return true;
}

void procstat_fmt_kb(char *out, size_t len, double kb)
{
    if (kb < 0)
        snprintf(out, len, "-");
    else if (kb < 1000)
        snprintf(out, len, "%.0fk", kb);
    else if (kb < 1000 * 1024)
        snprintf(out, len, kb < 10 * 1024 ? "%.1fM" : "%.0fM", kb / 1024);
    else
        snprintf(out, len, "%.1fG", kb / (1024 * 1024));
}
