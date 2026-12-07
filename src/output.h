/* Outputs (monitors) from RandR 1.5. Every output shows one node of the
 * shared grid. */
#ifndef DECKWM_OUTPUT_H
#define DECKWM_OUTPUT_H

#include "client.h"
#include "deco.h"
#include "list.h"
#include "tree.h"

#include <stdbool.h>
#include <xcb/xcb.h>

struct node;
struct font;

struct output {
    struct list link;       /* wm.outputs */
    char *name;
    struct rect rect;
    struct rect workarea;   /* rect minus dock struts */
    int mm_w, mm_h;
    double scale;           /* deckwm's own UI scale on this output */
    double dpi;
    bool primary;
    struct node *node;      /* node shown here */
    /* Theme sizes worked out for this output's density. */
    struct font *font;
    struct deco_metrics deco;
    struct layout_params lp;
    int pad, chamfer;
    /* The bar on this output. */
    int bar_side;               /* enum bar_side */
    struct rect bar_rect;       /* empty when there is no bar */
    struct rect bar_shown;      /* where the compositor last drew it */
    struct deco bar;            /* drawing operations, rebuilt on change */
};

/* Query RandR, create outputs and give each one a node. */
void outputs_init(void);
void outputs_fini(void);
/* Handle a RandR event; returns true if it was one. */
bool outputs_handle_event(const xcb_generic_event_t *ev);
/* Re-read monitors after a change (also used on root ConfigureNotify). */
void outputs_update(void);

struct output *output_find(const char *name);
struct output *output_at(int x, int y);
/* Nearest output in a direction from o, or NULL. `next` cycles. */
struct output *output_neighbor(const struct output *o, enum direction dir);
struct output *output_next(const struct output *o);

/* Give an output without a node the nearest free one. */
void output_assign_free_node(struct output *o);

/* UI scale from physical size: 96 dpi = 1.0, rounded to quarter steps. */
double output_scale_for(int px_w, int mm_w);

#endif
