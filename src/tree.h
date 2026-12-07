/* Container tree for tiling inside one node, modeled on i3.
 *
 * A node's tree has a WORKSPACE root. Inner SPLIT containers arrange their
 * children horizontally, vertically, tabbed or stacked. WINDOW leaves hold
 * an opaque pointer to the WM's client. No X calls happen here: the WM asks
 * for a layout and applies the resulting rectangles itself.
 */
#ifndef DECKWM_TREE_H
#define DECKWM_TREE_H

#include "list.h"

#include <stdbool.h>
#include <stdint.h>

struct con_match;

struct rect {
    int x, y, w, h;
};

enum con_type { CON_WORKSPACE, CON_SPLIT, CON_WINDOW };

enum layout { LAYOUT_SPLITH, LAYOUT_SPLITV, LAYOUT_TABBED, LAYOUT_STACKED };

enum direction { DIR_LEFT, DIR_RIGHT, DIR_UP, DIR_DOWN };

struct con {
    enum con_type type;
    enum layout layout;         /* WORKSPACE and SPLIT */
    enum layout last_split;     /* splith/splitv before going tabbed/stacked */
    struct con *parent;
    struct list children;       /* in screen order */
    struct list link;           /* parent's children */
    struct list focus;          /* children, most recently focused first */
    struct list focus_link;     /* parent's focus */
    double percent;             /* share of the parent along its split axis */
    bool fullscreen;            /* WINDOW only */
    void *client;               /* WINDOW only; NULL for a placeholder */
    /* Placeholder windows wait for a client: by X window id after a
     * restart, or by match rules from the startup profile. */
    uint32_t restore_win;
    struct con_match *match;

    /* Results of tree_layout(). */
    struct rect rect;           /* for windows: the frame rectangle */
    bool visible;
    int tab_index, tab_count;   /* position among tabbed/stacked siblings */
};

/* Layout parameters supplied by the WM (theme-dependent). */
struct layout_params {
    int gap;            /* pixels between windows and around the edge */
    int tab_height;     /* height of one tab/stack title row */
};

struct con *con_new_workspace(void);
struct con *con_new_window(void *client);
/* Free a whole subtree. Window cons are freed; clients are untouched. */
void con_free_tree(struct con *c);

/* Leaf reached by following focus from c down. NULL if c has no windows. */
struct con *con_focused_leaf(struct con *c);
/* The workspace a con belongs to. */
struct con *con_workspace(struct con *c);
size_t con_child_count(const struct con *c);
bool con_is_leaf(const struct con *c);
/* Number of windows in the subtree. */
size_t con_window_count(const struct con *c);

/* Mark c focused: move it to the front of every ancestor's focus list. */
void tree_focus(struct con *c);

/* Insert a new window next to the focused window of ws (or as the first
 * child if ws is empty) and focus it. */
void tree_insert_window(struct con *ws, struct con *win);

/* Detach a window from its tree, clean up empty and single-child
 * containers, and return the con that should get focus next (or NULL). The
 * window con itself is not freed. */
struct con *tree_remove_window(struct con *win);

/* `split h|v`: arrange future siblings of c in the given orientation. */
void tree_split(struct con *c, enum layout orientation);
/* Change the layout of c's parent. */
void tree_set_layout(struct con *c, enum layout layout);
/* `layout toggle split`: splith <-> splitv on c's parent. */
void tree_toggle_split(struct con *c);
/* `layout toggle all`: splith -> splitv -> stacked -> tabbed -> splith. */
void tree_toggle_all(struct con *c);

/* The con that focus moves to from c in direction dir, or NULL. */
struct con *tree_neighbor(struct con *c, enum direction dir);
/* Move c one step in dir. Returns false if it could not move (edge of the
 * node). */
bool tree_move(struct con *c, enum direction dir);
/* Grow (positive) or shrink c along an axis by `ppt` percent points of its
 * parent. Returns false if there is nothing to resize against. */
bool tree_resize(struct con *c, bool horizontal, int ppt);

/* Compute rect and visible for every con under ws. `area` is the space
 * for tiling; `full` is the whole output (for fullscreen windows). */
void tree_layout(struct con *ws, struct rect area, struct rect full,
                 const struct layout_params *p);

/* Remove empty SPLIT containers and collapse ones with a single child.
 * Called after removals and moves. */
void tree_cleanup(struct con *ws);

const char *layout_name(enum layout l);
bool layout_from_name(const char *s, enum layout *out);
bool direction_from_name(const char *s, enum direction *out);

#endif
