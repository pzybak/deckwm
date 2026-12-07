#include "deco.h"
#include "test.h"
#include "theme.h"

#include <stdio.h>
#include <stdlib.h>

static char *read_theme(const char *name)
{
    char path[512];
    snprintf(path, sizeof path, "%s/%s.theme", getenv("DECKWM_SOURCE_THEMES"), name);
    FILE *f = fopen(path, "r");
    if (!f)
        return NULL;
    static char buf[16384];
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = '\0';
    return buf;
}

TEST(shipped_themes_parse_cleanly)
{
    const char *names[] = { "phosphor-green", "phosphor-amber", "sprawl-noir" };
    for (int i = 0; i < 3; i++) {
        char *text = read_theme(names[i]);
        CHECK(text != NULL);
        if (!text)
            continue;
        char *errs[8];
        size_t n = 0;
        struct theme *t = theme_parse(text, names[i], errs, 8, &n);
        for (size_t k = 0; k < n; k++) {
            fprintf(stderr, "  %s: %s\n", names[i], errs[k]);
            free(errs[k]);
        }
        CHECK_EQ_INT(n, 0);
        CHECK(t != NULL);
        theme_free(t);
    }
}

TEST(noir_values)
{
    struct theme *t = theme_parse(read_theme("sprawl-noir"), "sprawl-noir", NULL, 0, NULL);
    CHECK_EQ_STR(t->font, "Share Tech Mono");
    CHECK(t->shape == FRAME_CHAMFER);
    CHECK_EQ_INT(t->chamfer, 14);
    CHECK_EQ_INT(t->focused.header, 0x8fe3ff);
    CHECK_EQ_INT(t->alert, 0xff2e88);
    CHECK_EQ_INT(t->grid_step, 32);
    CHECK(t->uppercase_class);
    CHECK_EQ_INT(t->header_right.n, 4);
    CHECK(t->header_right.f[0] == F_IO);
    theme_free(t);
}

TEST(errors_have_lines)
{
    char *errs[8];
    size_t n = 0;
    struct theme *t = theme_parse("color focused.border #33ff66\ncolor bogus #000000\n"
                                  "color background red\nheader.left tag sparkle\n"
                                  "frame round\nwobble 3\n", "t", errs, 8, &n);
    CHECK_EQ_INT(n, 5);
    CHECK(n > 0 && strstr(errs[0], "line 2") != NULL);
    CHECK(n > 4 && strstr(errs[4], "line 6") != NULL);
    for (size_t k = 0; k < n; k++)
        free(errs[k]);
    CHECK_EQ_INT(t->focused.border, 0x33ff66);
    theme_free(t);
}

/* Monospace measure: 10 px per character (UTF-8 aware). */
static int measure(void *ctx, const char *s)
{
    int n = 0;
    for (; *s; s++)
        if ((*s & 0xC0) != 0x80)
            n++;
    return n * 10;
}

static const struct deco_metrics_px M = { .border = 1, .header = 24, .footer = 18,
                                          .pad = 6, .chamfer = 14, .ascent = 14 };

static int count_text(const struct deco *d, const char *needle)
{
    int n = 0;
    for (size_t i = 0; i < d->n; i++)
        if (d->ops[i].type == DOP_TEXT && strstr(deco_text(d, &d->ops[i]), needle))
            n++;
    return n;
}

static const struct deco_op *find_text(const struct deco *d, const char *needle)
{
    for (size_t i = 0; i < d->n; i++)
        if (d->ops[i].type == DOP_TEXT && strstr(deco_text(d, &d->ops[i]), needle))
            return &d->ops[i];
    return NULL;
}

TEST(phosphor_header_fields)
{
    struct theme *t = theme_parse(read_theme("phosphor-green"), "pg", NULL, 0, NULL);
    struct proc_stats s = { .pid = 4471, .valid = true, .have_last = true, .cpu = 3.2,
                            .rss_kb = 300 * 1024, .io_kbs = 12 };
    struct deco_input in = { .frame = { 8, 8, 800, 600 }, .focused = true, .tag = 1,
                             .class = "kitty", .title = "~/src/deckwm", .pid = 4471,
                             .stats = &s, .cols = 120, .rows = 34 };
    struct deco d = { 0 };
    deco_build(&d, t, &M, &in, measure, NULL);
    CHECK(count_text(&d, "01") == 1);
    CHECK(count_text(&d, "kitty") == 1);
    CHECK(count_text(&d, " :: ") == 1);
    CHECK(count_text(&d, "PID 4471") == 1);
    CHECK(count_text(&d, "CPU 3.2%") == 1);
    CHECK(count_text(&d, "MEM 300M") == 1);
    CHECK(count_text(&d, "IO 12k/s") == 1);
    CHECK(count_text(&d, "120\xc3\x97" "34") == 1);
    /* Right-side fields end at the right edge. */
    const struct deco_op *io = find_text(&d, "IO 12k/s");
    CHECK(io && io->r.x + 80 == 8 + 800 - 1 - 6);
    /* The inverted tag block is filled bright, its text dark. */
    const struct deco_op *tag = find_text(&d, "01");
    CHECK(tag && tag->color == 0x010803);
    deco_free(&d);

    /* CPU over the threshold: the field gets an inverted block. */
    s.cpu = 87;
    deco_build(&d, t, &M, &in, measure, NULL);
    const struct deco_op *cpu = find_text(&d, "CPU 87.0%");
    CHECK(cpu && cpu->color == t->background);
    deco_free(&d);
    theme_free(t);
}

TEST(long_titles_never_cover_the_right_fields)
{
    struct theme *t = theme_parse(read_theme("phosphor-green"), "pg", NULL, 0, NULL);
    struct proc_stats s = { .valid = true, .have_last = true, .cpu = 1 };
    struct deco_input in = { .frame = { 0, 0, 400, 300 }, .tag = 2, .class = "firefox",
                             .title = "a very long page title that will not fit anywhere",
                             .pid = 7, .stats = &s };
    struct deco d = { 0 };
    deco_build(&d, t, &M, &in, measure, NULL);
    const struct deco_op *title = find_text(&d, "a very long");
    const struct deco_op *cpu = find_text(&d, "CPU 1.0%");
    CHECK(title && cpu);
    if (title && cpu)
        CHECK(title->r.x + title->r.w <= cpu->r.x);
    /* PID was dropped to make room for the name. */
    CHECK(find_text(&d, "PID 7") == NULL);
    deco_free(&d);
    theme_free(t);
}

TEST(noir_notch_on_alert)
{
    struct theme *t = theme_parse(read_theme("sprawl-noir"), "sn", NULL, 0, NULL);
    struct proc_stats s = { .valid = true, .have_last = true, .cpu = 1, .io_kbs = 40000 };
    struct deco_input in = { .frame = { 0, 0, 600, 400 }, .tag = 2, .class = "firefox",
                             .title = "matrix.org", .pid = 5120, .stats = &s };
    struct deco d = { 0 };
    deco_build(&d, t, &M, &in, measure, NULL);
    CHECK(count_text(&d, "FIREFOX") == 1);
    CHECK(count_text(&d, " // ") >= 2);
    const struct deco_op *io = find_text(&d, "IO ");
    CHECK(io && io->color == 0xff2e88);
    int magenta_tris = 0;
    for (size_t i = 0; i < d.n; i++)
        if (d.ops[i].type == DOP_TRI && d.ops[i].color == 0xff2e88)
            magenta_tris++;
    CHECK_EQ_INT(magenta_tris, 2);
    deco_free(&d);
    /* No alert: no notch. */
    s.io_kbs = 1;
    deco_build(&d, t, &M, &in, measure, NULL);
    magenta_tris = 0;
    for (size_t i = 0; i < d.n; i++)
        if (d.ops[i].type == DOP_TRI && d.ops[i].color == 0xff2e88)
            magenta_tris++;
    CHECK_EQ_INT(magenta_tris, 0);
    deco_free(&d);
    theme_free(t);
}

int main(void)
{
    RUN(shipped_themes_parse_cleanly);
    RUN(noir_values);
    RUN(errors_have_lines);
    RUN(phosphor_header_fields);
    RUN(long_titles_never_cover_the_right_fields);
    RUN(noir_notch_on_alert);
    return test_summary();
}
