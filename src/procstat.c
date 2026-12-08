#include "procstat.h"

#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Read a small /proc file (relative to dirfd, or absolute with AT_FDCWD).
 * Plain open/read: stdio adds an allocation and an fstat per file, which
 * adds up over every process on the system. */
static bool read_file_at(int dirfd, const char *path, char *buf, size_t len)
{
    int fd = openat(dirfd, path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    size_t n = 0;
    while (n < len - 1) {
        ssize_t r = read(fd, buf + n, len - 1 - n);
        if (r <= 0)
            break;
        n += (size_t)r;
    }
    close(fd);
    buf[n] = '\0';
    return n > 0;
}

static uint64_t page_kb(void)
{
    static uint64_t kb;
    if (!kb) {
        long page = sysconf(_SC_PAGESIZE);
        kb = (uint64_t)(page > 0 ? page : 4096) / 1024;
    }
    return kb;
}

/* Parent, CPU ticks and resident memory from one /proc/PID/stat. RSS is
 * field 24 (in pages), so statm isn't needed. */
static bool parse_stat(const char *buf, int *ppid, uint64_t *ticks, uint64_t *rss_kb)
{
    /* The command name sits in parentheses and may contain anything. */
    const char *p = strrchr(buf, ')');
    if (!p)
        return false;
    unsigned long long utime = 0, stime = 0;
    long long rss = 0;
    /* Fields after ")": state ppid pgrp session tty tpgid flags minflt
     * cminflt majflt cmajflt utime stime cutime cstime priority nice
     * num_threads itrealvalue starttime vsize rss. Skipped ones are read
     * as strings so no value can overflow a conversion. */
    int n = sscanf(p + 1, " %*s %d %*s %*s %*s %*s %*s %*s %*s %*s %*s %llu %llu"
                          " %*s %*s %*s %*s %*s %*s %*s %*s %lld",
                   ppid, &utime, &stime, &rss);
    if (n < 3)
        return false;
    *ticks = utime + stime;
    *rss_kb = n == 4 && rss > 0 ? (uint64_t)rss * page_kb() : 0;
    return true;
}

/* Disk read + write bytes from /proc/PID/io (only readable for our own
 * processes). */
static bool read_io(const char *root, pid_t pid, uint64_t *io)
{
    char path[300], buf[1024];
    snprintf(path, sizeof path, "%s/%d/io", root, (int)pid);
    if (!read_file_at(AT_FDCWD, path, buf, sizeof buf))
        return false;
    unsigned long long rb = 0, wb = 0;
    char *r = strstr(buf, "read_bytes:"), *w = strstr(buf, "\nwrite_bytes:");
    if (!r || !w || sscanf(r, "read_bytes: %llu", &rb) != 1 ||
        sscanf(w + 1, "write_bytes: %llu", &wb) != 1)
        return false;
    *io = rb + wb;
    return true;
}

static void set_rates(struct proc_stats *s, uint64_t ticks, uint64_t io, bool have_io,
                      uint64_t now_ms)
{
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
}

bool procstat_sample(const char *root, struct proc_stats *s, uint64_t now_ms)
{
    if (s->pid <= 0)
        return false;
    char path[300], buf[2048];
    snprintf(path, sizeof path, "%s/%d/stat", root, (int)s->pid);
    int ppid;
    uint64_t ticks, rss_kb;
    if (!read_file_at(AT_FDCWD, path, buf, sizeof buf) ||
        !parse_stat(buf, &ppid, &ticks, &rss_kb))
        return false;
    s->rss_kb = rss_kb;
    uint64_t io = 0;
    bool have_io = read_io(root, s->pid, &io);
    set_rates(s, ticks, io, have_io, now_ms);
    return true;
}

static size_t pid_hash(pid_t pid, size_t mask)
{
    return ((uint32_t)pid * 2654435761u) & mask;
}

static int find_pid(const struct proc_table *t, pid_t pid)
{
    if (!t->nslot)
        return -1;
    size_t mask = t->nslot - 1;
    for (size_t h = pid_hash(pid, mask);; h = (h + 1) & mask) {
        int i = t->slot[h];
        if (i < 0 || t->e[i].pid == pid)
            return i;
    }
}

/* Index the table by pid and link each process to its parent, so a
 * window's tree is one walk down from its pid instead of a search up
 * from every process. */
static void link_table(struct proc_table *t)
{
    size_t want = 16;
    while (want < t->n * 2)
        want *= 2;
    if (want > t->nslot) {
        int *slot = realloc(t->slot, want * sizeof *slot);
        if (!slot) {
            t->nslot = 0;
            return;
        }
        t->slot = slot;
        t->nslot = want;
    }
    memset(t->slot, 0xff, t->nslot * sizeof *t->slot);
    size_t mask = t->nslot - 1;
    for (size_t i = 0; i < t->n; i++) {
        size_t h = pid_hash(t->e[i].pid, mask);
        while (t->slot[h] >= 0)
            h = (h + 1) & mask;
        t->slot[h] = (int)i;
    }
    /* Children in reverse so each list keeps the scan order. */
    for (size_t i = t->n; i-- > 0;) {
        struct proc_entry *e = &t->e[i];
        int p = e->ppid > 0 ? find_pid(t, e->ppid) : -1;
        if (p >= 0 && (size_t)p != i) {
            e->sibling = t->e[p].child;
            t->e[p].child = (int)i;
        }
    }
}

bool procstat_scan(const char *root, struct proc_table *t)
{
    t->n = 0;
    snprintf(t->root, sizeof t->root, "%s", root);
    DIR *d = opendir(root);
    if (!d)
        return false;
    int dfd = dirfd(d);
    struct dirent *de;
    while ((de = readdir(d))) {
        char *end;
        long pid = strtol(de->d_name, &end, 10);
        if (*end || pid <= 0 || pid > 0x7fffffff)
            continue;
        if (t->n == t->cap) {
            size_t cap = t->cap ? t->cap * 2 : 512;
            struct proc_entry *a = realloc(t->e, cap * sizeof *a);
            if (!a)
                break;
            t->e = a;
            t->cap = cap;
        }
        char path[300], buf[2048];
        snprintf(path, sizeof path, "%s/stat", de->d_name);
        struct proc_entry *e = &t->e[t->n];
        int ppid;
        if (!read_file_at(dfd, path, buf, sizeof buf) ||
            !parse_stat(buf, &ppid, &e->ticks, &e->rss_kb))
            continue;
        e->pid = (pid_t)pid;
        e->ppid = ppid;
        e->io = 0;
        e->have_io = e->io_read = false;
        e->child = e->sibling = -1;
        e->visit = 0;
        t->n++;
    }
    closedir(d);
    t->visit = 0;
    link_table(t);
    return true;
}

void procstat_table_free(struct proc_table *t)
{
    free(t->e);
    free(t->slot);
    memset(t, 0, sizeof *t);
}

struct tree_sum {
    uint64_t ticks, rss, io;
    bool have_io;
};

/* Add entry i and its descendants, up to 15 generations down. */
static void add_tree(struct proc_table *t, int i, int depth, struct tree_sum *sum)
{
    struct proc_entry *e = &t->e[i];
    /* Counted already (pid reuse during the scan can make a loop). */
    if (e->visit == t->visit)
        return;
    e->visit = t->visit;
    /* Disk I/O only for processes in a window's tree: reading it for every
     * process was most of the scan's cost, and other users' processes
     * (unreadable anyway) are almost never here. */
    if (!e->io_read) {
        e->have_io = read_io(t->root, e->pid, &e->io);
        e->io_read = true;
    }
    sum->ticks += e->ticks;
    sum->rss += e->rss_kb;
    sum->io += e->io;
    sum->have_io = sum->have_io && e->have_io;
    if (depth >= 15)
        return;
    for (int c = e->child; c >= 0; c = t->e[c].sibling)
        add_tree(t, c, depth + 1, sum);
}

bool procstat_sample_tree(struct proc_table *t, struct proc_stats *s, uint64_t now_ms)
{
    if (s->pid <= 0)
        return false;
    int i = find_pid(t, s->pid);
    if (i < 0)
        return false;
    if (++t->visit == 0) {
        for (size_t k = 0; k < t->n; k++)
            t->e[k].visit = 0;
        t->visit = 1;
    }
    struct tree_sum sum = { .have_io = true };
    add_tree(t, i, 0, &sum);
    s->rss_kb = sum.rss;
    set_rates(s, sum.ticks, sum.io, sum.have_io, now_ms);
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
