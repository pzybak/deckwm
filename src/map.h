/* The grid map's model and drawing, with no X calls: every node as a
 * small drawing of its real layout, the cursor, and markers for the
 * current, urgent and elsewhere-shown nodes. gridmap.c fills the model
 * from the WM and handles input.
 */
#ifndef DECKWM_MAP_H
#define DECKWM_MAP_H

#include "deco.h"
#include "theme.h"
#include "tree.h"

#include <stdbool.h>
#include <stddef.h>

/* A window, or a tabbed/stacked group, in 0-1 coordinates of its node. */
struct map_win {
    double x, y, w, h;
    char label[96];             /* "XTERM ~/src/deckwm" */
    bool focused;
    bool floating;
    int group;                  /* windows in a tabbed/stacked group, 0 = single */
    bool stacked;               /* the group is stacked, not tabbed */
};

struct map_node {
    int gx, gy;                 /* 0-based */
    char name[40];
    int slot;                   /* number key, 0 = none */
    bool pinned;
    bool current;               /* the node you are on */
    bool urgent;
    char elsewhere[32];         /* shown on another output: its name */
    struct map_win *w;
    int nw, capw;
};

struct map_input {
    int cols, rows;
    int cur_gx, cur_gy;         /* cursor; -1 = none (the passive window) */
    double aspect;              /* width/height of a node's area */
    bool interactive;           /* overlay: cursor, footer with keys */
    bool uppercase_class;
    struct map_node *nodes;
    int nnodes, capnodes;
    int live, windows;
};

/* Labels for the windows of a tree: class and title of a client, and
 * whether it has focus. */
typedef void (*map_label_fn)(void *ctx, const void *client, char *label, size_t len,
                             bool *focused);

struct map_node *map_add_node(struct map_input *in, int gx, int gy);
struct map_win *map_add_win(struct map_node *n);
/* The tiled windows of a node from its tree, laid out by the tree's own
 * splits and percentages. Tabbed and stacked containers become one group. */
void map_add_tree(struct map_node *n, const struct con *ws, map_label_fn label, void *ctx);
void map_input_free(struct map_input *in);

struct map_metrics {
    int pad, ascent, line, border;
};

void map_build(struct deco *d, const struct theme *t, const struct map_metrics *m,
               struct rect r, const struct map_input *in, deco_measure_fn measure,
               void *mctx);
/* Where the cell for gx, gy is drawn. */
struct rect map_cell_rect(const struct map_metrics *m, struct rect r,
                          const struct map_input *in, deco_measure_fn measure, void *mctx,
                          int gx, int gy);
/* The grid spot under x, y. False outside every cell. */
bool map_cell_at(const struct map_metrics *m, struct rect r, const struct map_input *in,
                 deco_measure_fn measure, void *mctx, int x, int y, int *gx, int *gy);

#endif
