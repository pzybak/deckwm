#include "config.h"
#include "notify.h"
#include "test.h"
#include "theme.h"

#include <stdlib.h>
#include <string.h>

static int measure(void *ctx, const char *s)
{
    (void)ctx;
    int n = 0;
    for (const char *p = s; *p; p++)
        n += ((unsigned char)*p & 0xc0) != 0x80; /* characters, not bytes */
    return n * 8;
}

TEST(markup)
{
    char out[128];
    notify_plain("<b>Molly</b> says &lt;hi&gt; &amp; <a href=\"x\">link</a><br/>next", out,
                 sizeof out);
    CHECK_EQ_STR(out, "Molly says <hi> & link\nnext");
    notify_plain("broken <tag", out, sizeof out);
    CHECK_EQ_STR(out, "broken ");
    notify_plain(NULL, out, sizeof out);
    CHECK_EQ_STR(out, "");
}

TEST(timeouts)
{
    CHECK_EQ_INT(notify_timeout(-1, 5000, NU_NORMAL), 5000);
    CHECK_EQ_INT(notify_timeout(-1, 5000, NU_LOW), 3000);
    CHECK_EQ_INT(notify_timeout(2000, 5000, NU_NORMAL), 2000);
    CHECK_EQ_INT(notify_timeout(0, 5000, NU_NORMAL), 0);
    CHECK_EQ_INT(notify_timeout(2000, 5000, NU_CRITICAL), 0);
}

TEST(list)
{
    struct notify_list l = { 0 };
    char *acts[] = { "default", "Open", "reply", "Reply" };
    uint32_t a = notify_add(&l, 0, "signal", "Molly", "hi", NU_NORMAL, -1, acts, 2, 0, 1000,
                            5000, true);
    uint32_t b = notify_add(&l, 0, "firefox", "Download", "", NU_LOW, 10, NULL, 0, 0, 1000,
                            3000, true);
    CHECK(a && b && a != b);
    CHECK_EQ_INT(l.nshown, 2);
    CHECK_EQ_INT(l.shown[0].id, b); /* newest first */
    /* Replacing keeps the id and the place. */
    uint32_t b2 = notify_add(&l, b, "firefox", "Download", "", NU_LOW, 60, NULL, 0, 0, 2000,
                             3000, true);
    CHECK_EQ_INT(b2, b);
    CHECK_EQ_INT(l.nshown, 2);
    CHECK_EQ_INT(l.shown[0].progress, 60);
    CHECK_EQ_INT(l.nhist, 2);
    /* An unknown replaces_id gets a new one. */
    uint32_t c = notify_add(&l, 999, "x", "y", "", NU_NORMAL, -1, NULL, 0, 0, 2000, 0, true);
    CHECK(c != 999);
    /* Expiry: b at 5000, a at 6000; c never. */
    uint32_t gone[8];
    CHECK_EQ_INT(notify_expire(&l, 4999, gone, 8), 0);
    CHECK_EQ_INT(notify_expire(&l, 5000, gone, 8), 1);
    CHECK_EQ_INT(gone[0], b);
    /* Hover holds a; leaving gives it at least a second. */
    notify_pause(notify_find(&l, a), true, 5500);
    CHECK_EQ_INT(notify_expire(&l, 9000, gone, 8), 0);
    notify_pause(notify_find(&l, a), false, 9000);
    CHECK_EQ_INT(notify_next_deadline(&l), 10000);
    CHECK_EQ_INT(notify_expire(&l, 10000, gone, 8), 1);
    CHECK(notify_find(&l, c) != NULL);
    CHECK(notify_remove(&l, c));
    CHECK(!notify_remove(&l, c));
    /* History only (do-not-disturb), and it's capped. */
    notify_add(&l, 0, "quiet", "q", "", NU_NORMAL, -1, NULL, 0, 0, 0, 5000, false);
    CHECK_EQ_INT(l.nshown, 0);
    for (int i = 0; i < 60; i++)
        notify_add(&l, 0, "spam", "s", "", NU_NORMAL, -1, NULL, 0, 0, 0, 5000, false);
    CHECK_EQ_INT(l.nhist, NOTIFY_HISTORY);
    notify_list_free(&l);
}

/* Issue #16: more cards expiring at once than `out` holds. Every removed
 * card's id must come back (each gets NotificationClosed); the rest wait
 * for the next call. */
TEST(expire_many)
{
    struct notify_list l = { 0 };
    for (int i = 0; i < 5; i++)
        notify_add(&l, 0, "a", "s", "", NU_NORMAL, -1, NULL, 0, 0, 0, 1000, true);
    uint32_t gone[2], seen = 0;
    size_t n;
    int calls = 0;
    do {
        n = notify_expire(&l, 1000, gone, 2);
        CHECK(n <= 2);
        for (size_t i = 0; i < n; i++)
            seen |= 1u << gone[i];
        calls++;
    } while (n == 2 && calls < 10);
    CHECK_EQ_INT(calls, 3);
    CHECK_EQ_INT(l.nshown, 0);
    CHECK_EQ_INT(seen, 0x3e); /* ids 1-5, each reported */
    notify_list_free(&l);
}

/* Issue #7: the timer wakes for the countdown's whole seconds and for
 * expiry, and never when nothing counts down. */
TEST(next_change)
{
    struct notify_list l = { 0 };
    uint32_t stays = notify_add(&l, 0, "a", "stays", "", NU_NORMAL, -1, NULL, 0, 0, 0, 0, true);
    CHECK_EQ_INT(notify_next_change(&l, 100), 0);
    /* Deadline 2500: the header shows 3s, then 2s at 500, 1s at 1500. */
    uint32_t a = notify_add(&l, 0, "a", "a", "", NU_NORMAL, -1, NULL, 0, 0, 0, 2500, true);
    CHECK_EQ_INT(notify_next_change(&l, 0), 500);
    CHECK_EQ_INT(notify_next_change(&l, 499), 500);
    CHECK_EQ_INT(notify_next_change(&l, 500), 1500);
    CHECK_EQ_INT(notify_next_change(&l, 1700), 2500);
    CHECK_EQ_INT(notify_next_change(&l, 2600), 2600); /* due already */
    /* Held: no countdown. */
    notify_pause(notify_find(&l, a), true, 600);
    CHECK_EQ_INT(notify_next_change(&l, 700), 0);
    notify_pause(notify_find(&l, a), false, 700); /* deadline 2600 */
    CHECK_EQ_INT(notify_next_change(&l, 700), 1600);
    /* A card behind "+N more" isn't drawn: only its expiry counts. */
    notify_remove(&l, a);
    uint32_t hidden = notify_add(&l, 0, "a", "h", "", NU_NORMAL, -1, NULL, 0, 0, 0, 3200, true);
    for (int i = 0; i < 3; i++)
        notify_add(&l, 0, "a", "top", "", NU_NORMAL, -1, NULL, 0, 0, 0, 0, true);
    CHECK(l.shown[NOTIFY_VISIBLE].id == hidden);
    CHECK_EQ_INT(notify_next_change(&l, 0), 3200);
    CHECK(notify_find(&l, stays) != NULL);
    notify_list_free(&l);
}

static struct theme *theme(void)
{
    char *errs[4];
    size_t nerr;
    return theme_parse("color bar.background #000000\ncolor bar.text #00ff00\n"
                       "color bar.label #008800\ncolor bar.border #00ff00\n"
                       "color alert #ff00ff\n", "t", errs, 4, &nerr);
}

static const struct deco_op *find(const struct deco *d, const char *s)
{
    for (size_t i = 0; i < d->n; i++)
        if (d->ops[i].type == DOP_TEXT && strstr(deco_text(d, &d->ops[i]), s))
            return &d->ops[i];
    return NULL;
}

TEST(drawing)
{
    struct theme *t = theme();
    struct notify_list l = { 0 };
    char *acts[] = { "default", "Open", "reply", "Reply", "read", "Mark read" };
    /* The oldest; the three newer ones push it out of view. */
    notify_add(&l, 0, "a", "older 1", "", NU_NORMAL, -1, NULL, 0, 0, 0, 5000, true);
    notify_add(&l, 0, "signal", "Molly",
               "razor girl says the job's on. meet at the Chatsubo, 0300. bring the deck. "
               "and the ice breaker. and don't be late this time, Case.",
               NU_NORMAL, -1, acts, 3, 0, 0, 5000, true);
    notify_add(&l, 0, "firefox", "Downloading", "", NU_NORMAL, 66, NULL, 0, 0, 0, 5000, true);
    notify_add(&l, 0, "upower", "Battery low: 9%", "Plug in", NU_CRITICAL, -1, NULL, 0, 0, 0,
               0, true);
    struct notify_metrics m = { .pad = 4, .ascent = 10, .line = 14, .border = 1, .gap = 8 };
    struct rect area = { 0, 30, 1920, 1050 };
    struct deco d = { 0 };
    struct notify_hit hits[16];
    size_t nh;
    struct rect bounds;
    notify_build(&d, t, &m, area, NC_TOP_RIGHT, &l, 1000, measure, NULL, hits, 16, &nh, &bounds);
    /* Three cards, the oldest left out with a count. */
    CHECK(find(&d, "+1 more") != NULL);
    CHECK(find(&d, "older 1") == NULL);
    CHECK(find(&d, "CRITICAL") != NULL);
    CHECK(find(&d, "stays") != NULL);
    CHECK(find(&d, "66%") != NULL);
    CHECK(find(&d, "REPLY") != NULL && find(&d, "MARK READ") != NULL);
    CHECK(find(&d, "OPEN") == NULL); /* the default action is the card itself */
    /* The long body wraps to three lines, the last cut with "…". */
    int body_lines = 0;
    bool ell = false;
    for (size_t i = 0; i < d.n; i++) {
        if (d.ops[i].type != DOP_TEXT || d.ops[i].color != t->bar_label)
            continue;
        const char *s = deco_text(&d, &d.ops[i]);
        if (strstr(s, "razor") || strstr(s, "Chatsubo") || strstr(s, "breaker") ||
            strstr(s, "late") || strstr(s, "bring") || strstr(s, "deck")) {
            body_lines++;
            ell = ell || strstr(s, "\xe2\x80\xa6");
            CHECK(measure(NULL, s) <= 42 * 8);
        }
    }
    CHECK_EQ_INT(body_lines, 3);
    CHECK(ell);
    /* Top right, inside the area; hits cover cards and two buttons. */
    CHECK(bounds.x + bounds.w == area.x + area.w - 8 && bounds.y == area.y + 8);
    int cards = 0, buttons = 0;
    for (size_t i = 0; i < nh; i++) {
        if (hits[i].action < 0) cards++;
        else buttons++;
        CHECK(hits[i].r.x >= bounds.x && hits[i].r.x + hits[i].r.w <= bounds.x + bounds.w);
    }
    CHECK_EQ_INT(cards, 3);
    CHECK_EQ_INT(buttons, 2);
    for (size_t i = 0; i < d.n; i++)
        if (d.ops[i].type == DOP_RECT)
            CHECK(d.ops[i].r.x >= bounds.x && d.ops[i].r.x + d.ops[i].r.w <= bounds.x + bounds.w);
    /* Bottom left grows upwards from the corner. */
    notify_build(&d, t, &m, area, NC_BOTTOM_LEFT, &l, 1000, measure, NULL, hits, 16, &nh,
                 &bounds);
    CHECK_EQ_INT(bounds.x, area.x + 8);
    CHECK(bounds.y + bounds.h <= area.y + area.h - 8);
    CHECK(bounds.y + bounds.h >= area.y + area.h - 8 - m.line - 1);
    deco_free(&d);
    notify_list_free(&l);
    theme_free(t);
}

TEST(config_directives)
{
    struct config *c = config_load_string("", "t");
    CHECK_EQ_INT(c->notify_corner, NC_TOP_RIGHT);
    CHECK_EQ_INT(c->notify_timeout_ms, 5000);
    config_free(c);
    c = config_load_string("notify position bottom-left\nnotify timeout 8000\n", "t");
    CHECK_EQ_INT(c->notify_corner, NC_BOTTOM_LEFT);
    CHECK_EQ_INT(c->notify_timeout_ms, 8000);
    CHECK_EQ_INT(c->nerrors, 0);
    config_free(c);
    c = config_load_string("notify position middle\nnotify timeout 10\n", "t");
    CHECK_EQ_INT(c->nerrors, 2);
    config_free(c);
}

int main(void)
{
    RUN(markup);
    RUN(timeouts);
    RUN(list);
    RUN(expire_many);
    RUN(next_change);
    RUN(drawing);
    RUN(config_directives);
    return test_summary();
}
