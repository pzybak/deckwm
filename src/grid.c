#include "grid.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void grid_init(struct grid *g, int cols, int rows)
{
    list_init(&g->nodes);
    g->cols = cols;
    g->rows = rows;
    g->clock = 0;
}

void grid_fini(struct grid *g)
{
    struct node *n, *tmp;
    list_for_each_safe(n, tmp, &g->nodes, link) {
        list_remove(&n->link);
        con_free_tree(n->ws);
        free(n->name);
        free(n);
    }
}

bool grid_in_bounds(const struct grid *g, int gx, int gy)
{
    return gx >= 0 && gy >= 0 && gx < g->cols && gy < g->rows;
}

struct node *grid_find(const struct grid *g, int gx, int gy)
{
    struct node *n;
    list_for_each(n, &g->nodes, link)
        if (n->gx == gx && n->gy == gy)
            return n;
    return NULL;
}

struct node *grid_ensure(struct grid *g, int gx, int gy)
{
    struct node *n = grid_find(g, gx, gy);
    if (n || !grid_in_bounds(g, gx, gy))
        return n;
    n = calloc(1, sizeof *n);
    if (!n)
        abort();
    n->gx = gx;
    n->gy = gy;
    n->ws = con_new_workspace();
    list_init(&n->floating);
    list_append(&g->nodes, &n->link);
    return n;
}

struct node *grid_slot(const struct grid *g, int slot)
{
    struct node *n;
    list_for_each(n, &g->nodes, link)
        if (n->slot == slot)
            return n;
    return NULL;
}

static int lowest_free(const struct grid *g)
{
    for (int s = 1; s <= GRID_SLOTS; s++)
        if (!grid_slot(g, s))
            return s;
    return 0;
}

/* Give free numbers to live nodes without one, oldest first. */
static void fill_slots(struct grid *g)
{
    for (;;) {
        int s = lowest_free(g);
        if (!s)
            return;
        struct node *best = NULL, *n;
        list_for_each(n, &g->nodes, link)
            if (n->live && !n->slot && (!best || n->born < best->born))
                best = n;
        if (!best)
            return;
        best->slot = s;
    }
}

void grid_set_live(struct grid *g, struct node *n, bool live)
{
    if (n->live == live)
        return;
    n->live = live;
    if (live) {
        n->born = ++g->clock;
    } else if (!n->pinned) {
        n->slot = 0;
    }
    fill_slots(g);
}

void grid_pin(struct grid *g, struct node *n, int slot)
{
    if (slot < 1 || slot > GRID_SLOTS || (n->pinned && n->slot == slot))
        return;
    struct node *holder = grid_slot(g, slot);
    if (holder && holder != n) {
        holder->slot = 0;
        holder->pinned = false;
    }
    n->slot = slot;
    n->pinned = true;
    fill_slots(g);
}

bool grid_unpin(struct grid *g, int slot)
{
    struct node *n = grid_slot(g, slot);
    if (!n || !n->pinned)
        return false;
    n->pinned = false;
    /* A live node keeps the number as an ordinary one. */
    if (!n->live)
        n->slot = 0;
    fill_slots(g);
    return true;
}

bool grid_collect(struct grid *g, struct node *n)
{
    if (n->live || n->pinned || n->name)
        return false;
    list_remove(&n->link);
    con_free_tree(n->ws);
    free(n);
    return true;
}

size_t grid_live_nodes(const struct grid *g, struct node **out, size_t max)
{
    size_t k = 0;
    struct node *n;
    list_for_each(n, &g->nodes, link)
        if (n->live && k < max)
            out[k++] = n;
    /* Insertion sort by birth order; there are at most a few dozen. */
    for (size_t i = 1; i < k; i++) {
        struct node *x = out[i];
        size_t j = i;
        while (j > 0 && out[j - 1]->born > x->born) {
            out[j] = out[j - 1];
            j--;
        }
        out[j] = x;
    }
    return k;
}

bool grid_step(const struct grid *g, int gx, int gy, enum direction d, int *ox, int *oy)
{
    switch (d) {
    case DIR_LEFT: gx--; break;
    case DIR_RIGHT: gx++; break;
    case DIR_UP: gy--; break;
    case DIR_DOWN: gy++; break;
    }
    if (!grid_in_bounds(g, gx, gy))
        return false;
    *ox = gx;
    *oy = gy;
    return true;
}

bool grid_nearest(const struct grid *g, int gx, int gy, grid_free_fn is_free,
                  int *ox, int *oy)
{
    int maxd = g->cols + g->rows;
    for (int d = 0; d <= maxd; d++) {
        /* Walk the ring at distance d; prefer right, then down, then
         * left, then up, so results are stable. */
        for (int dy = -d; dy <= d; dy++) {
            int rem = d - (dy < 0 ? -dy : dy);
            int dxs[2] = { rem, -rem };
            for (int k = 0; k < (rem ? 2 : 1); k++) {
                int x = gx + dxs[k], y = gy + dy;
                if (!grid_in_bounds(g, x, y))
                    continue;
                if (is_free(grid_find(g, x, y))) {
                    *ox = x;
                    *oy = y;
                    return true;
                }
            }
        }
    }
    return false;
}

void grid_resize(struct grid *g, int cols, int rows)
{
    g->cols = cols;
    g->rows = rows;
}

const char *grid_coords(const struct node *n, char *buf, size_t len)
{
    snprintf(buf, len, "%d,%d", n->gx + 1, n->gy + 1);
    return buf;
}

bool grid_parse_coords(const char *s, int *gx, int *gy)
{
    int x, y;
    char extra;
    if (sscanf(s, "%d,%d%c", &x, &y, &extra) != 2 || x < 1 || y < 1)
        return false;
    *gx = x - 1;
    *gy = y - 1;
    return true;
}
