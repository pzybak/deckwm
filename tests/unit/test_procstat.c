#include "procstat.h"
#include "test.h"

#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

static char root[] = "/tmp/deckwm-proc-XXXXXX";

static void write_proc(int pid, unsigned long utime, unsigned long stime,
                       unsigned long rss_pages, unsigned long rb, unsigned long wb)
{
    char path[256];
    snprintf(path, sizeof path, "%s/%d", root, pid);
    mkdir(path, 0700);
    snprintf(path, sizeof path, "%s/%d/stat", root, pid);
    FILE *f = fopen(path, "w");
    /* A command name with spaces and parentheses, as real ones can have. */
    fprintf(f, "%d (Web (Content) 1) S 1 1 1 0 -1 4194560 100 0 0 0 %lu %lu 0 0 20 0\n",
            pid, utime, stime);
    fclose(f);
    snprintf(path, sizeof path, "%s/%d/statm", root, pid);
    f = fopen(path, "w");
    fprintf(f, "1000 %lu 50 1 0 200 0\n", rss_pages);
    fclose(f);
    snprintf(path, sizeof path, "%s/%d/io", root, pid);
    f = fopen(path, "w");
    fprintf(f, "rchar: 1\nwchar: 2\nsyscr: 3\nsyscw: 4\nread_bytes: %lu\nwrite_bytes: %lu\n"
               "cancelled_write_bytes: 0\n", rb, wb);
    fclose(f);
}

TEST(rates_from_two_samples)
{
    long hz = sysconf(_SC_CLK_TCK);
    long page = sysconf(_SC_PAGESIZE);
    write_proc(42, 100, 50, 256, 0, 0);
    struct proc_stats s = { .pid = 42 };
    CHECK(procstat_sample(root, &s, 1000));
    CHECK(!s.valid); /* one sample: no rate yet */
    CHECK_EQ_INT(s.rss_kb, 256 * page / 1024);
    /* One second later: half a core used, 2 MB read, 1 MB written. */
    write_proc(42, 100 + (unsigned long)hz / 4, 50 + (unsigned long)hz / 4, 512,
               2 * 1024 * 1024, 1024 * 1024);
    CHECK(procstat_sample(root, &s, 2000));
    CHECK(s.valid);
    CHECK(s.cpu > 49.9 && s.cpu < 50.1);
    CHECK(s.io_kbs > 3071 && s.io_kbs < 3073);
    CHECK_EQ_INT(s.rss_kb, 512 * page / 1024);
}

static void set_ppid(int pid, int ppid, unsigned long utime)
{
    char path[256];
    snprintf(path, sizeof path, "%s/%d/stat", root, pid);
    FILE *f = fopen(path, "w");
    fprintf(f, "%d (sh) S %d 1 1 0 -1 4194560 100 0 0 0 %lu 0 0 0 20 0\n", pid, ppid, utime);
    fclose(f);
}

TEST(tree_includes_children)
{
    long hz = sysconf(_SC_CLK_TCK);
    /* A terminal (100) whose shell (101) runs a busy job (102); an
     * unrelated process (200) must not count. */
    write_proc(100, 0, 0, 100, 0, 0);
    write_proc(101, 0, 0, 10, 0, 0);
    write_proc(102, 0, 0, 10, 0, 0);
    write_proc(200, 0, 0, 999, 0, 0);
    set_ppid(100, 1, 0);
    set_ppid(101, 100, 0);
    set_ppid(102, 101, 0);
    set_ppid(200, 1, 0);
    struct proc_table t = { 0 };
    struct proc_stats s = { .pid = 100 };
    CHECK(procstat_scan(root, &t));
    CHECK(procstat_sample_tree(&t, &s, 1000));
    long page = sysconf(_SC_PAGESIZE);
    CHECK_EQ_INT(s.rss_kb, 120 * page / 1024);
    set_ppid(102, 101, (unsigned long)hz); /* the job burns one core-second */
    CHECK(procstat_scan(root, &t));
    CHECK(procstat_sample_tree(&t, &s, 2000));
    CHECK(s.valid && s.cpu > 99 && s.cpu < 101);
    procstat_table_free(&t);
}

TEST(gone_process)
{
    struct proc_stats s = { .pid = 999999 };
    CHECK(!procstat_sample(root, &s, 1000));
    struct proc_stats none = { .pid = 0 };
    CHECK(!procstat_sample(root, &none, 1000));
}

TEST(formatting)
{
    char b[16];
    procstat_fmt_kb(b, sizeof b, 980);
    CHECK_EQ_STR(b, "980k");
    procstat_fmt_kb(b, sizeof b, 2048);
    CHECK_EQ_STR(b, "2.0M");
    procstat_fmt_kb(b, sizeof b, 512 * 1024);
    CHECK_EQ_STR(b, "512M");
    procstat_fmt_kb(b, sizeof b, 1.5 * 1024 * 1024);
    CHECK_EQ_STR(b, "1.5G");
    procstat_fmt_kb(b, sizeof b, -1);
    CHECK_EQ_STR(b, "-");
}

int main(void)
{
    if (!mkdtemp(root))
        return 1;
    RUN(rates_from_two_samples);
    RUN(tree_includes_children);
    RUN(gone_process);
    RUN(formatting);
    char cmd[300];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", root);
    if (system(cmd) != 0)
        return 1;
    return test_summary();
}
