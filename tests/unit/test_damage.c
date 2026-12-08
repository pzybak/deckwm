#include "test.h"
#include "damage.h"

static struct rect R(int x, int y, int w, int h)
{
    return (struct rect){ x, y, w, h };
}

/* Every point of `r` is inside some rectangle of d. */
static bool covers(const struct dmg *d, struct rect r)
{
    for (int y = r.y; y < r.y + r.h; y++)
        for (int x = r.x; x < r.x + r.w; x++) {
            bool in = false;
            for (int i = 0; i < d->n && !in; i++)
                in = x >= d->r[i].x && x < d->r[i].x + d->r[i].w && y >= d->r[i].y &&
                     y < d->r[i].y + d->r[i].h;
            if (!in)
                return false;
        }
    return true;
}

TEST(far_apart_changes_stay_apart)
{
    struct dmg d = { 0 };
    dmg_add(&d, R(1800, 0, 100, 20), DMG_MAX);   /* the clock */
    dmg_add(&d, R(10, 1000, 8, 16), DMG_MAX);    /* a cursor */
    CHECK_EQ_INT(d.n, 2);
    CHECK_EQ_INT((int)dmg_area(&d), 100 * 20 + 8 * 16);
    struct rect b = dmg_bounds(&d);
    CHECK_EQ_INT(b.x, 10);
    CHECK_EQ_INT(b.y, 0);
    CHECK_EQ_INT(b.w, 1890);
    CHECK_EQ_INT(b.h, 1016);
}

TEST(empty_ignored)
{
    struct dmg d = { 0 };
    dmg_add(&d, R(5, 5, 0, 10), DMG_MAX);
    dmg_add(&d, R(5, 5, 10, -1), DMG_MAX);
    CHECK_EQ_INT(d.n, 0);
    struct rect b = dmg_bounds(&d);
    CHECK_EQ_INT(b.w, 0);
    CHECK(!dmg_hits(&d, R(0, 0, 100, 100)));
}

TEST(overlapping_and_touching_merge)
{
    struct dmg d = { 0 };
    dmg_add(&d, R(0, 0, 10, 10), DMG_MAX);
    dmg_add(&d, R(5, 5, 10, 10), DMG_MAX);
    CHECK_EQ_INT(d.n, 1);
    CHECK_EQ_INT(d.r[0].w, 15);
    dmg_add(&d, R(15, 0, 5, 5), DMG_MAX);       /* shares an edge */
    CHECK_EQ_INT(d.n, 1);
    CHECK_EQ_INT(d.r[0].w, 20);
    /* Contained: nothing changes. */
    dmg_add(&d, R(2, 2, 3, 3), DMG_MAX);
    CHECK_EQ_INT(d.n, 1);
    CHECK_EQ_INT((int)dmg_area(&d), 20 * 15);
}

TEST(a_bridge_folds_both)
{
    struct dmg d = { 0 };
    dmg_add(&d, R(0, 0, 10, 10), DMG_MAX);
    dmg_add(&d, R(100, 0, 10, 10), DMG_MAX);
    dmg_add(&d, R(200, 0, 10, 10), DMG_MAX);
    CHECK_EQ_INT(d.n, 3);
    /* Touches the first two; their union then reaches nothing else. */
    dmg_add(&d, R(5, 2, 100, 2), DMG_MAX);
    CHECK_EQ_INT(d.n, 2);
    CHECK(covers(&d, R(0, 0, 110, 10)));
    CHECK(covers(&d, R(200, 0, 10, 10)));
}

TEST(full_list_joins_the_nearest)
{
    struct dmg d = { 0 };
    for (int i = 0; i < 4; i++)
        dmg_add(&d, R(i * 100, 0, 10, 10), 4);
    CHECK_EQ_INT(d.n, 4);
    /* Next to the third one: that is the cheapest join. */
    dmg_add(&d, R(215, 0, 10, 10), 4);
    CHECK_EQ_INT(d.n, 4);
    bool found = false;
    for (int i = 0; i < d.n; i++)
        found = found || (d.r[i].x == 200 && d.r[i].w == 25);
    CHECK(found);
    CHECK(covers(&d, R(215, 0, 10, 10)));
    CHECK(covers(&d, R(0, 0, 10, 10)));
    CHECK(covers(&d, R(300, 0, 10, 10)));
}

TEST(many_adds_keep_covering)
{
    struct dmg d = { 0 }, all = { 0 };
    unsigned s = 12345;
    struct rect added[200];
    for (int i = 0; i < 200; i++) {
        s = s * 1103515245u + 12345u;
        int x = (int)(s >> 8) % 300, y = (int)(s >> 4) % 200;
        added[i] = R(x, y, 1 + (int)(s % 13), 1 + (int)((s >> 12) % 11));
        dmg_add(&d, added[i], DMG_MAX);
        CHECK(d.n >= 1 && d.n <= DMG_MAX);
    }
    for (int i = 0; i < 200; i++)
        CHECK(covers(&d, added[i]));
    /* Rectangles in the list never touch each other. */
    for (int i = 0; i < d.n; i++)
        for (int k = i + 1; k < d.n; k++) {
            struct rect a = d.r[i], b = d.r[k];
            CHECK(!(a.x <= b.x + b.w && b.x <= a.x + a.w && a.y <= b.y + b.h &&
                    b.y <= a.y + a.h));
        }
    dmg_add_all(&all, &d, 2);
    CHECK(all.n >= 1 && all.n <= 2);
    for (int i = 0; i < 200; i++)
        CHECK(covers(&all, added[i]));
}

TEST(hits)
{
    struct dmg d = { 0 };
    dmg_add(&d, R(10, 10, 10, 10), DMG_MAX);
    CHECK(dmg_hits(&d, R(19, 19, 5, 5)));
    CHECK(!dmg_hits(&d, R(20, 10, 5, 5)));      /* only touches */
    CHECK(!dmg_hits(&d, R(0, 0, 10, 100)));
}

int main(void)
{
    RUN(far_apart_changes_stay_apart);
    RUN(empty_ignored);
    RUN(overlapping_and_touching_merge);
    RUN(a_bridge_folds_both);
    RUN(full_list_joins_the_nearest);
    RUN(many_adds_keep_covering);
    RUN(hits);
    return test_summary();
}
