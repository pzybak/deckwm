#include "console.h"
#include "config.h"
#include "test.h"
#include "theme.h"

#include <stdlib.h>
#include <string.h>

/* 10 px per byte, like a monospace font. */
static int measure(void *ctx, const char *s)
{
    (void)ctx;
    return (int)strlen(s) * 10;
}

static size_t filter(struct citem_list *l, const char *q, size_t *idx)
{
    return console_filter(l, q, idx);
}

TEST(matching)
{
    struct citem it = { .name = "Firefox Web Browser", .label = "5,3", .extra = "firefox web" };
    CHECK_EQ_INT(console_match(&it, ""), 0);
    CHECK_EQ_INT(console_match(&it, "fire"), 0);
    CHECK_EQ_INT(console_match(&it, "FIRE"), 0);       /* case ignored */
    CHECK_EQ_INT(console_match(&it, "web"), 1);        /* a word starts with it */
    CHECK_EQ_INT(console_match(&it, "refo"), 2);       /* inside the name */
    CHECK_EQ_INT(console_match(&it, "5,3"), 3);        /* only the label */
    CHECK_EQ_INT(console_match(&it, "browser fire"), 1); /* any order; first word ranks */
    CHECK_EQ_INT(console_match(&it, "fire chrome"), -1); /* every word must appear */
    CHECK_EQ_INT(console_match(&it, "  fire  "), 0);
}

TEST(ranking)
{
    struct citem_list l = { 0 };
    struct citem *a = citem_add(&l, CI_APP, "Thunderbird", NULL, NULL, "mail firefox-like");
    struct citem *b = citem_add(&l, CI_APP, "Firewall", NULL, NULL, NULL);
    struct citem *c = citem_add(&l, CI_APP, "Firefox", NULL, NULL, NULL);
    struct citem *w = citem_add(&l, CI_WIN, "notes - firefox", "4,3\xc2\xb7" "01", NULL, NULL);
    CHECK(a && b && c && w);
    a->group = b->group = c->group = 1;
    w->group = 0;
    c->hits = 5;
    size_t idx[8];
    /* Prefix matches first, the more used one ahead; then word starts;
     * then matches only in hidden text. */
    size_t n = filter(&l, "fir", idx);
    CHECK_EQ_INT(n, 4);
    CHECK_EQ_STR(l.v[idx[0]].name, "Firefox");
    CHECK_EQ_STR(l.v[idx[1]].name, "Firewall");
    CHECK_EQ_STR(l.v[idx[2]].name, "notes - firefox");
    CHECK_EQ_STR(l.v[idx[3]].name, "Thunderbird");
    /* Empty query: by group (windows first), then use. */
    n = filter(&l, "", idx);
    CHECK_EQ_INT(n, 4);
    CHECK_EQ_STR(l.v[idx[0]].name, "notes - firefox");
    CHECK_EQ_STR(l.v[idx[1]].name, "Firefox");
    CHECK_EQ_INT(filter(&l, "zzz", idx), 0);
    citem_list_free(&l);
}

TEST(line_editing)
{
    struct cline c;
    cline_set(&c, "");
    cline_insert(&c, "fire");
    cline_insert(&c, "fox");
    CHECK_EQ_STR(c.s, "firefox");
    cline_left(&c);
    cline_left(&c);
    cline_backspace(&c);
    CHECK_EQ_STR(c.s, "fireox");
    CHECK_EQ_INT(c.cur, 4);
    cline_delete(&c);
    CHECK_EQ_STR(c.s, "firex");
    cline_end(&c);
    cline_insert(&c, " web");
    cline_kill_word(&c);
    CHECK_EQ_STR(c.s, "firex ");
    cline_kill_word(&c);
    CHECK_EQ_STR(c.s, "");
    /* UTF-8: one step over a whole character. */
    cline_set(&c, "a\xc3\xa9");
    cline_backspace(&c);
    CHECK_EQ_STR(c.s, "a");
    cline_set(&c, "x\xe2\x96\xb2y");
    cline_home(&c);
    cline_right(&c);
    cline_right(&c);
    CHECK_EQ_INT(c.cur, 4);
    cline_left(&c);
    cline_delete(&c);
    CHECK_EQ_STR(c.s, "xy");
    cline_set(&c, "abc def");
    c.cur = 4;
    cline_kill_start(&c);
    CHECK_EQ_STR(c.s, "def");
    CHECK_EQ_INT(c.cur, 0);
    /* Overflow is refused, not truncated mid-character. */
    char big[CLINE_MAX + 10];
    memset(big, 'x', sizeof big - 1);
    big[sizeof big - 1] = '\0';
    cline_set(&c, big);
    CHECK_EQ_INT(c.len, CLINE_MAX - 1);
    cline_insert(&c, "y");
    CHECK_EQ_INT(c.len, CLINE_MAX - 1);
}

TEST(history)
{
    struct chist h = { 0 };
    chist_parse(&h, "3\tapp:firefox.desktop\nbad line\n0\tapp:zero\n1\tsh:ls -la\twith tab\n"
                    "2\tapp:firefox.desktop\n");
    CHECK_EQ_INT(chist_get(&h, "app:firefox.desktop"), 5);
    CHECK_EQ_INT(chist_get(&h, "sh:ls -la\twith tab"), 1);
    CHECK_EQ_INT(chist_get(&h, "app:zero"), 0);
    chist_bump(&h, "sh:htop");
    chist_bump(&h, "sh:htop");
    chist_bump(&h, "bad\nkey");
    CHECK_EQ_INT(chist_get(&h, "sh:htop"), 2);
    CHECK_EQ_INT(chist_get(&h, "bad\nkey"), 0);
    char *s = chist_format(&h, 2);
    CHECK_EQ_STR(s, "5\tapp:firefox.desktop\n2\tsh:htop\n");
    free(s);
    chist_free(&h);
}

TEST(layout)
{
    char *errs[4];
    size_t nerr;
    struct theme *t = theme_parse("color bar.background #000000\ncolor bar.text #00ff00\n"
                                  "color bar.label #008800\ncolor bar.border #00ff00\n"
                                  "color alert #ff00ff\n", "t", errs, 4, &nerr);
    CHECK(t);
    struct citem_list l = { 0 };
    for (int i = 0; i < 12; i++) {
        char name[32];
        snprintf(name, sizeof name, "app %02d", i);
        citem_add(&l, CI_APP, name, NULL, i == 1 ? "31\xc3\x97" : NULL, NULL);
    }
    citem_add(&l, CI_WIN, "a very long window title that cannot possibly fit in the row",
              "5,3\xc2\xb7" "01", "CPU 4.0% | MEM 612M", NULL);
    size_t idx[16];
    size_t n = console_filter(&l, "", idx);
    struct cline line;
    cline_set(&line, "app");
    struct console_metrics m = { .pad = 4, .ascent = 12, .line = 16, .border = 1 };
    int h = console_height(&m, 8);
    CHECK_EQ_INT(h, 11 * 20 + 5);
    struct rect r = { 100, 30, 600, h };
    struct console_view v = { .mode = "APP+WIN", .prompt = "> ", .line = &line, .items = &l,
                              .idx = idx, .nmatch = n, .total = l.n, .sel = 1, .first = 0,
                              .rows = 8, .show_kind = true, .hint = "esc" };
    struct deco d = { 0 };
    console_build(&d, t, &m, r, &v, measure, NULL);
    /* Eight rows of names, the selected one inverted, nothing outside. */
    int names = 0, sel_fill = 0;
    bool counts = false, ellipsis = false;
    for (size_t i = 0; i < d.n; i++) {
        const struct deco_op *op = &d.ops[i];
        if (op->type == DOP_RECT) {
            CHECK(op->r.x >= r.x && op->r.x + op->r.w <= r.x + r.w);
            CHECK(op->r.y >= r.y && op->r.y + op->r.h <= r.y + r.h);
            if (op->color == t->bar_text && op->r.w == 598 && op->r.h == 20)
                sel_fill++;
            continue;
        }
        const char *s = deco_text(&d, op);
        CHECK(op->r.x >= r.x && op->r.x + measure(NULL, s) <= r.x + r.w);
        if (!strncmp(s, "app ", 4) || strstr(s, "window"))
            names++;
        if (!strcmp(s, "13"))
            counts = true;  /* matches 13/13 */
        if (strstr(s, "\xe2\x80\xa6"))
            ellipsis = true;
    }
    CHECK_EQ_INT(names, 8);
    CHECK_EQ_INT(sel_fill, 1);
    CHECK(counts);
    CHECK(ellipsis);
    /* Rows are hit-tested from the top of the list. */
    CHECK_EQ_INT(console_row_at(&m, r, 8, r.y + 1 + 2 * 20 + 2 + 5), 0);
    CHECK_EQ_INT(console_row_at(&m, r, 8, r.y + 1 + 2 * 20 + 2 + 20 * 7 + 5), 7);
    CHECK_EQ_INT(console_row_at(&m, r, 8, r.y + 5), -1);
    /* An error replaces the hint in the alert color. */
    v.error = "unknown command";
    console_build(&d, t, &m, r, &v, measure, NULL);
    bool err = false;
    for (size_t i = 0; i < d.n; i++)
        if (d.ops[i].type == DOP_TEXT && !strcmp(deco_text(&d, &d.ops[i]), "unknown command"))
            err = d.ops[i].color == t->alert;
    CHECK(err);
    deco_free(&d);
    citem_list_free(&l);
    theme_free(t);
}

TEST(config_directives)
{
    struct config *c = config_load_string("", "t");
    CHECK(c->console_w_pct && c->console_w == 50 && c->console_rows == 8);
    config_free(c);
    c = config_load_string("console width 900px\nconsole rows 12\n", "t");
    CHECK(!c->console_w_pct && c->console_w == 900 && c->console_rows == 12);
    CHECK_EQ_INT(c->nerrors, 0);
    config_free(c);
    c = config_load_string("console width 70%\n", "t");
    CHECK(c->console_w_pct && c->console_w == 70);
    config_free(c);
    c = config_load_string("console width 5%\nconsole rows 0\nconsole width wide\n"
                           "console height 3\n", "t");
    CHECK_EQ_INT(c->nerrors, 4);
    CHECK(c->console_w == 50 && c->console_rows == 8);
    config_free(c);
}

int main(void)
{
    RUN(matching);
    RUN(ranking);
    RUN(line_editing);
    RUN(history);
    RUN(layout);
    RUN(config_directives);
    return test_summary();
}
