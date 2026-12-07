/* The startup profile: which apps to start at login and where their
 * windows go. Config directives (usually in ~/.config/deckwm/profile,
 * written by `:snapshot`):
 *
 *   app NAME [class CLASS] exec COMMAND...
 *   node X,Y [name NAME] [LAYOUT]
 *   float X,Y APP X,Y WxH          position relative to the output
 *   scratch APP X,Y WxH
 *   focus X,Y
 *   profile timeout SECONDS        how long a slot waits for its window
 *
 * LAYOUT is one item: an app name, or h[ ... ] v[ ... ] t[ ... ] s[ ... ]
 * (side by side, stacked vertically, tabbed, stacked tabs) holding items.
 * Any item may be followed by a share of its parent like 60%. The same
 * app may appear many times; each slot starts it once.
 *
 * Parsing and writing only; no X here.
 */
#ifndef DECKWM_PROFILE_H
#define DECKWM_PROFILE_H

#include "buf.h"
#include "tree.h"

#include <stdbool.h>
#include <stddef.h>

struct profile_app {
    char *name;
    char *class;            /* WM_CLASS class or instance; NULL = by launched pid */
    char *exec;
};

enum playout_kind { PL_SPLIT, PL_APP };

struct playout {
    enum playout_kind kind;
    enum layout layout;     /* PL_SPLIT */
    int app;                /* PL_APP: index into apps */
    double percent;         /* share of the parent, 0 = not given */
    struct playout *kids;
    size_t nkids;
};

struct profile_node {
    int gx, gy;             /* 0-based */
    char *name;             /* NULL = keep coordinates */
    struct playout *tree;   /* root split, or NULL for no windows */
};

struct profile_float {
    bool scratch;           /* in the scratchpad instead of on a node */
    int gx, gy;             /* node (not for scratch) */
    int app;
    struct rect r;          /* relative to the output's top left */
};

#define PROFILE_TIMEOUT_DEFAULT 30

struct profile {
    struct profile_app *apps;
    size_t napps;
    struct profile_node *nodes;
    size_t nnodes;
    struct profile_float *floats;
    size_t nfloats;
    bool has_focus;
    int focus_x, focus_y;
    int timeout_s;
};

void profile_init(struct profile *p);
void profile_free(struct profile *p);
/* Number of windows the profile starts (tiled slots plus floats). */
size_t profile_slot_count(const struct profile *p);
int profile_find_app(const struct profile *p, const char *name);

/* One directive line (the whole line, after variable substitution).
 * Returns false with a message in err (up to errlen) on a mistake.
 * Only for lines whose first word profile_is_directive() accepts. */
bool profile_is_directive(const char *word);
bool profile_parse_line(struct profile *p, const char *line, char *err, size_t errlen);

/* Shares of a split's children summing to 1: given percentages are kept
 * (scaled down if they pass 100%), the rest split what is left equally.
 * out has p->nkids entries. */
void playout_shares(const struct playout *p, double *out);

/* Write the profile as directive lines. */
void profile_write(const struct profile *p, struct buf *out);

/* Building a profile (for :snapshot). Strings are copied. */
int profile_add_app(struct profile *p, const char *name, const char *class, const char *exec);
struct profile_node *profile_add_node(struct profile *p, int gx, int gy, const char *name);
struct playout *playout_new_split(enum layout l);
/* Append a child (moved in: *child is consumed) and return it. */
struct playout *playout_add(struct playout *parent, struct playout child);
void playout_free(struct playout *p);

#endif
