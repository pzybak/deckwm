/* The matrix grid: nodes at coordinates, which of them exist, and the
 * Super+1-9 numbering with pins. No X calls.
 *
 * A node "exists" (is live) when it holds windows or is shown on a
 * screen. Numbers go to nodes in the order they come into existence, each
 * taking the lowest free number; a node that stops existing frees its
 * number for the next one. A pinned number stays with its node whether or
 * not the node exists, until it is released or the node is pinned to a
 * different number.
 */
#ifndef DECKWM_GRID_H
#define DECKWM_GRID_H

#include "list.h"
#include "tree.h"

#include <stdbool.h>
#include <stdint.h>

#define GRID_SLOTS 9

struct node {
    struct list link;           /* grid.nodes */
    int gx, gy;                 /* 0-based coordinates */
    char *name;                 /* NULL = show coordinates */
    struct con *ws;             /* tiling tree */
    struct list floating;       /* WM clients, bottom to top */
    int slot;                   /* number key 1-9, 0 = none */
    bool pinned;
    bool live;
    uint64_t born;              /* when it last came into existence */
    bool focus_floating;        /* last focus here was a floating window */
    struct output *output;      /* output showing it, or NULL */
    struct rect last_area;      /* output rect it was last shown on */
};



struct grid {
    struct list nodes;
    int cols, rows;
    uint64_t clock;
};

void grid_init(struct grid *g, int cols, int rows);
/* Free every node (their trees must already be empty of windows). */
void grid_fini(struct grid *g);

bool grid_in_bounds(const struct grid *g, int gx, int gy);
struct node *grid_find(const struct grid *g, int gx, int gy);
/* Find or create the node at gx, gy. NULL if out of bounds. */
struct node *grid_ensure(struct grid *g, int gx, int gy);

/* Record whether a node exists now and renumber accordingly. */
void grid_set_live(struct grid *g, struct node *n, bool live);

/* The node a number key leads to, or NULL. */
struct node *grid_slot(const struct grid *g, int slot);

/* Pin number `slot` (1-9) to node n. */
void grid_pin(struct grid *g, struct node *n, int slot);
/* Release the pin on `slot`. Returns false if nothing was pinned there. */
bool grid_unpin(struct grid *g, int slot);

/* Free n if nothing keeps it: not live, not pinned, unnamed. The caller
 * guarantees it holds no windows. Returns true if freed. */
bool grid_collect(struct grid *g, struct node *n);

/* Live nodes in the order they came into existence (for EWMH desktops).
 * Fills up to max pointers; returns the count. */
size_t grid_live_nodes(const struct grid *g, struct node **out, size_t max);

/* Neighbor coordinates in a direction; false if past the cap. */
bool grid_step(const struct grid *g, int gx, int gy, enum direction d, int *ox, int *oy);

/* Coordinates of the nearest node (by grid distance from gx, gy) for
 * which `is_free` says yes. Coordinates with no node pass n == NULL. */
typedef bool (*grid_free_fn)(const struct node *n);
bool grid_nearest(const struct grid *g, int gx, int gy, grid_free_fn is_free,
                  int *ox, int *oy);

/* Change the cap. Nodes outside it are kept (the caller moves their
 * windows) and reported through out-of-bounds checks. */
void grid_resize(struct grid *g, int cols, int rows);

/* "x,y" with 1-based coordinates; buf needs 16 bytes. */
const char *grid_coords(const struct node *n, char *buf, size_t len);
/* Parse "x,y" (1-based) into 0-based coordinates. */
bool grid_parse_coords(const char *s, int *gx, int *gy);

#endif
