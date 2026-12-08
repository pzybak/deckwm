#include "procstat.h"
#include "test.h"
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>
static char root[] = "/tmp/deckwm-proc-XXXXXX";
static void wipe(void)
{
    char cmd[300];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'/*", root);
    if (system(cmd) != 0)
        abort();
}
/* A /proc/PID/stat as the kernel writes it. RSS (field 24) is the only
 * memory figure read; statm is not written, so nothing may depend on it. */
static void write_stat(int pid, int ppid, unsigned long utime, unsigned long stime,
                       unsigned long rss_pages)
{
    char path[256];
    snprintf(path, sizeof path, "%s/%d", root, pid);
    mkdir(path, 0700);
    snprintf(path, sizeof path, "%s/%d/stat", root, pid);
    FILE *f = fopen(path, "w");
    /* A command name with spaces and parentheses, as real ones can have,
     * and an rsslim after RSS that would overflow a narrow conversion. */
    fprintf(f, "%d (Web (Content) 1) S %d 1 1 0 -1 4194560 100 0 0 0 %lu %lu 0 0 20 0 1 0 "
               "123456 987654321 %lu 18446744073709551615 1 1 0 0 0 0 0 0 0 0 0 0 17 3 0 0\n",
            pid, ppid, utime, stime, rss_pages);
    fclose(f);
}
static void write_io(int pid, unsigned long rb, unsigned long wb)
{
    char path[256];
    snprintf(path, sizeof path, "%s/%d/io", root, pid);
    FILE *f = fopen(path, "w");
    fprintf(f, "rchar: 1\nwchar: 2\nsyscr: 3\nsyscw: 4\nread_bytes: %lu\nwrite_bytes: %lu\n"
               "cancelled_write_bytes: 0\n", rb, wb);
    fclose(f);
}
static void write_proc(int pid, unsigned long utime, unsigned long stime,
                       unsigned long rss_pages, unsigned long rb, unsigned long wb)
{
    write_stat(pid, 1, utime, stime, rss_pages);
    write_io(pid, rb, wb);
}
TEST(rates_from_two_samples)
{
    wipe();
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
TEST(tree_includes_children)
{
    wipe();
    long hz = sysconf(_SC_CLK_TCK);
    /* A terminal (100) whose shell (101) runs a busy job (102); an
     * unrelated process (200) must not count. */
    write_stat(100, 1, 0, 0, 100);
    write_stat(101, 100, 0, 0, 10);
    write_stat(102, 101, 0, 0, 10);
    write_stat(200, 1, 0, 0, 999);
    for (int pid = 100; pid <= 102; pid++)
        write_io(pid, 0, 0);
    struct proc_table t = { 0 };
    struct proc_stats s = { .pid = 100 };
    CHECK(procstat_scan(root, &t));
    CHECK(procstat_sample_tree(&t, &s, 1000));
    long page = sysconf(_SC_PAGESIZE);
    CHECK_EQ_INT(s.rss_kb, 120 * page / 1024);
    write_stat(102, 101, (unsigned long)hz, 0, 10); /* the job burns one core-second */
    write_io(102, 1024 * 1024, 0);
    CHECK(procstat_scan(root, &t));
    CHECK(procstat_sample_tree(&t, &s, 2000));
    CHECK(s.valid && s.cpu > 99 && s.cpu < 101);
    CHECK(s.io_kbs > 1023 && s.io_kbs < 1025);
    /* A pid not in the table. */
    struct proc_stats gone = { .pid = 300 };
    CHECK(!procstat_sample_tree(&t, &gone, 2000));
    procstat_table_free(&t);
}
TEST(tree_io_unknown_if_one_is_unreadable)
{
    wipe();
    /* A root-owned helper (no readable io) under the window's process
     * makes the total unknown, as before. Processes outside the tree
     * don't matter. */
    write_stat(100, 1, 0, 0, 1);
    write_io(100, 0, 0);
    write_stat(101, 100, 0, 0, 1);
    write_stat(200, 1, 0, 0, 1);
    struct proc_table t = { 0 };
    struct proc_stats s = { .pid = 100 }, other = { .pid = 200 };
    CHECK(procstat_scan(root, &t));
    CHECK(procstat_sample_tree(&t, &s, 1000));
    CHECK(procstat_scan(root, &t));
    CHECK(procstat_sample_tree(&t, &s, 2000));
    CHECK(s.valid && s.io_kbs < 0);
    write_stat(101, 1, 0, 0, 1); /* the helper is reparented away */
    CHECK(procstat_scan(root, &t));
    CHECK(procstat_sample_tree(&t, &s, 3000));
    CHECK(s.io_kbs == 0);
    CHECK(procstat_sample_tree(&t, &other, 3000));
    procstat_table_free(&t);
}
TEST(tree_depth_and_width)
{
    wipe();
    /* A chain 20 generations deep below 1000: 15 generations count, as
     * before the pid index. 1500 siblings under 5000 all count. */
    for (int g = 0; g < 20; g++)
        write_stat(1000 + g, g ? 1000 + g - 1 : 1, 0, 0, 1);
    write_stat(5000, 1, 0, 0, 1);
    for (int i = 0; i < 1500; i++)
        write_stat(10000 + i, 5000, 0, 0, 1);
    struct proc_table t = { 0 };
    CHECK(procstat_scan(root, &t));
    CHECK_EQ_INT(t.n, 20 + 1 + 1500);
    long page = sysconf(_SC_PAGESIZE);
    struct proc_stats chain = { .pid = 1000 }, mid = { .pid = 1010 }, wide = { .pid = 5000 };
    CHECK(procstat_sample_tree(&t, &chain, 1000));
    CHECK_EQ_INT(chain.rss_kb, 16 * page / 1024);
    CHECK(procstat_sample_tree(&t, &mid, 1000));
    CHECK_EQ_INT(mid.rss_kb, 10 * page / 1024);
    CHECK(procstat_sample_tree(&t, &wide, 1000));
    CHECK_EQ_INT(wide.rss_kb, 1501 * page / 1024);
    /* Scanning again into the same table gives the same answers. */
    CHECK(procstat_scan(root, &t));
    CHECK(procstat_sample_tree(&t, &wide, 2000));
    CHECK_EQ_INT(wide.rss_kb, 1501 * page / 1024);
    procstat_table_free(&t);
}
TEST(tree_survives_a_parent_loop)
{
    wipe();
    /* Pid reuse during a scan can make two entries each other's parent;
     * each must count once. */
    write_stat(100, 101, 0, 0, 1);
    write_stat(101, 100, 0, 0, 2);
    struct proc_table t = { 0 };
    struct proc_stats s = { .pid = 100 };
    CHECK(procstat_scan(root, &t));
    CHECK(procstat_sample_tree(&t, &s, 1000));
    long page = sysconf(_SC_PAGESIZE);
    CHECK_EQ_INT(s.rss_kb, 3 * page / 1024);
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
    RUN(tree_io_unknown_if_one_is_unreadable);
    RUN(tree_depth_and_width);
    RUN(tree_survives_a_parent_loop);
    RUN(gone_process);
    RUN(formatting);
    char cmd[300];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", root);
    if (system(cmd) != 0)
        return 1;
    return test_summary();
}
