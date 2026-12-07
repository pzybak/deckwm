#include "grid.h"
#include "test.h"

#include <stdlib.h>

static struct grid g;

static struct node *live(int x, int y)
{
    struct node *n = grid_ensure(&g, x, y);
    grid_set_live(&g, n, true);
    return n;
}

static void die(struct node *n)
{
    grid_set_live(&g, n, false);
}

static void reset(void)
{
    grid_fini(&g);
    grid_init(&g, 8, 6);
}

TEST(numbers_follow_existence_order)
{
    reset();
    struct node *a = live(3, 2), *b = live(4, 2), *c = live(0, 0);
    CHECK_EQ_INT(a->slot, 1);
    CHECK_EQ_INT(b->slot, 2);
    CHECK_EQ_INT(c->slot, 3);
    CHECK(grid_slot(&g, 2) == b);
    CHECK(grid_slot(&g, 4) == NULL);
}

TEST(freed_number_goes_to_next_new_node)
{
    reset();
    struct node *a = live(0, 0), *b = live(1, 0), *c = live(2, 0);
    die(b);
    CHECK_EQ_INT(b->slot, 0);
    CHECK_EQ_INT(a->slot, 1);   /* others keep their numbers */
    CHECK_EQ_INT(c->slot, 3);
    struct node *d = live(3, 0);
    CHECK_EQ_INT(d->slot, 2);
    /* Coming back to life later is a new existence: next free number. */
    grid_set_live(&g, b, true);
    CHECK_EQ_INT(b->slot, 4);
}

TEST(nodes_beyond_nine_wait_for_a_number)
{
    reset();
    struct node *n[11];
    for (int i = 0; i < 11; i++)
        n[i] = live(i % 8, i / 8);
    for (int i = 0; i < 9; i++)
        CHECK_EQ_INT(n[i]->slot, i + 1);
    CHECK_EQ_INT(n[9]->slot, 0);
    CHECK_EQ_INT(n[10]->slot, 0);
    die(n[4]);
    /* The oldest node without a number gets the freed one. */
    CHECK_EQ_INT(n[9]->slot, 5);
    CHECK_EQ_INT(n[10]->slot, 0);
}

TEST(pin_empty_node)
{
    reset();
    struct node *a = live(0, 0);
    struct node *p = grid_ensure(&g, 4, 2);
    grid_pin(&g, p, 5);
    CHECK(!p->live);
    CHECK(grid_slot(&g, 5) == p);
    /* Pinned numbers are skipped by automatic numbering. */
    struct node *last = NULL;
    for (int i = 0; i < 4; i++)
        last = live(1 + i, 0);
    CHECK_EQ_INT(last->slot, 6);    /* 2, 3, 4, then 6: 5 is pinned */
    struct node *next = live(5, 0);
    CHECK_EQ_INT(next->slot, 7);
    /* An empty pinned node survives collection and keeps its number. */
    CHECK(!grid_collect(&g, p));
    grid_set_live(&g, p, true);
    grid_set_live(&g, p, false);
    CHECK_EQ_INT(p->slot, 5);
    CHECK_EQ_INT(a->slot, 1);
}

TEST(pin_takes_number_from_auto_holder)
{
    reset();
    struct node *a = live(0, 0), *b = live(1, 0), *c = live(2, 0);
    (void)c;
    struct node *p = grid_ensure(&g, 5, 3);
    grid_pin(&g, p, 1);
    CHECK(grid_slot(&g, 1) == p);
    /* The displaced node gets the lowest free number. */
    CHECK_EQ_INT(a->slot, 4);
    CHECK_EQ_INT(b->slot, 2);
}

TEST(pin_conflict_with_no_free_number)
{
    reset();
    struct node *n[9];
    for (int i = 0; i < 9; i++)
        n[i] = live(i % 8, i / 8);
    struct node *p = live(7, 5);
    CHECK_EQ_INT(p->slot, 0);
    grid_pin(&g, p, 3);
    CHECK_EQ_INT(p->slot, 3);
    CHECK_EQ_INT(n[2]->slot, 0);    /* none free: it waits */
    die(n[7]);
    CHECK_EQ_INT(n[2]->slot, 8);
}

TEST(repinning_moves_and_releases)
{
    reset();
    struct node *a = live(0, 0);
    struct node *x = grid_ensure(&g, 3, 3);
    struct node *y = grid_ensure(&g, 4, 4);
    grid_pin(&g, x, 2);
    grid_pin(&g, y, 2);             /* key 2 moves to y */
    CHECK(grid_slot(&g, 2) == y);
    CHECK_EQ_INT(x->slot, 0);
    CHECK(!x->pinned);
    grid_pin(&g, y, 7);             /* a node holds one pin; 2 is freed */
    CHECK(grid_slot(&g, 2) == NULL);
    CHECK(grid_slot(&g, 7) == y);
    CHECK(grid_unpin(&g, 7));
    CHECK_EQ_INT(y->slot, 0);       /* not live: number released */
    CHECK(!grid_unpin(&g, 7));
    CHECK_EQ_INT(a->slot, 1);
}

TEST(unpin_live_node_keeps_number)
{
    reset();
    struct node *a = live(0, 0);
    grid_pin(&g, a, 4);
    CHECK(grid_unpin(&g, 4));
    CHECK_EQ_INT(a->slot, 4);
    CHECK(!a->pinned);
    die(a);
    CHECK_EQ_INT(a->slot, 0);
}

TEST(collect_and_names)
{
    reset();
    struct node *a = grid_ensure(&g, 1, 1);
    CHECK(grid_collect(&g, a));
    CHECK(grid_find(&g, 1, 1) == NULL);
    struct node *b = grid_ensure(&g, 2, 2);
    b->name = strdup("dev");
    CHECK(!grid_collect(&g, b));    /* names keep a node around */
    struct node *c = live(3, 3);
    CHECK(!grid_collect(&g, c));
}

TEST(cap_edges)
{
    reset();
    int x, y;
    CHECK(grid_step(&g, 0, 0, DIR_RIGHT, &x, &y) && x == 1 && y == 0);
    CHECK(!grid_step(&g, 0, 0, DIR_LEFT, &x, &y));
    CHECK(!grid_step(&g, 0, 0, DIR_UP, &x, &y));
    CHECK(!grid_step(&g, 7, 5, DIR_RIGHT, &x, &y));
    CHECK(!grid_step(&g, 7, 5, DIR_DOWN, &x, &y));
    CHECK(grid_step(&g, 7, 5, DIR_UP, &x, &y) && x == 7 && y == 4);
    CHECK(grid_ensure(&g, 8, 0) == NULL);
    CHECK(grid_ensure(&g, -1, 0) == NULL);
    grid_resize(&g, 3, 3);
    CHECK(!grid_in_bounds(&g, 4, 0));
}

static bool free_if_not_live(const struct node *n)
{
    return !n || !n->live;
}

TEST(nearest_free_node)
{
    reset();
    live(3, 2);
    int x, y;
    CHECK(grid_nearest(&g, 3, 2, free_if_not_live, &x, &y));
    CHECK(abs(x - 3) + abs(y - 2) == 1);
    /* Fill the whole grid except one far corner. */
    reset();
    for (int yy = 0; yy < 6; yy++)
        for (int xx = 0; xx < 8; xx++)
            if (xx != 7 || yy != 5)
                live(xx, yy);
    CHECK(grid_nearest(&g, 0, 0, free_if_not_live, &x, &y));
    CHECK(x == 7 && y == 5);
    live(7, 5);
    CHECK(!grid_nearest(&g, 0, 0, free_if_not_live, &x, &y));
}

TEST(live_order_and_coords)
{
    reset();
    struct node *a = live(5, 5), *b = live(0, 0);
    struct node *out[8];
    CHECK_EQ_INT(grid_live_nodes(&g, out, 8), 2);
    CHECK(out[0] == a && out[1] == b);
    char buf[16];
    CHECK_EQ_STR(grid_coords(a, buf, sizeof buf), "6,6");
    int x, y;
    CHECK(grid_parse_coords("3,2", &x, &y) && x == 2 && y == 1);
    CHECK(!grid_parse_coords("0,2", &x, &y));
    CHECK(!grid_parse_coords("3,2x", &x, &y));
    CHECK(!grid_parse_coords("3", &x, &y));
}

int main(void)
{
    grid_init(&g, 8, 6);
    RUN(numbers_follow_existence_order);
    RUN(freed_number_goes_to_next_new_node);
    RUN(nodes_beyond_nine_wait_for_a_number);
    RUN(pin_empty_node);
    RUN(pin_takes_number_from_auto_holder);
    RUN(pin_conflict_with_no_free_number);
    RUN(repinning_moves_and_releases);
    RUN(unpin_live_node_keeps_number);
    RUN(collect_and_names);
    RUN(cap_edges);
    RUN(nearest_free_node);
    RUN(live_order_and_coords);
    grid_fini(&g);
    return test_summary();
}
