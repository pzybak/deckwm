/* The grid map: a full overview of the node grid over the work area
 * (Super+g), and an optional map window that tiles in a node like any
 * other window and stays up to date. Drawing is in map.c.
 */
#ifndef DECKWM_GRIDMAP_H
#define DECKWM_GRIDMAP_H

#include "deco.h"

#include <stdbool.h>
#include <xcb/xcb.h>

struct font;
struct json_writer;

/* `map`: open or close the overview. False with *err (static). */
bool gridmap_toggle(const char **err);
void gridmap_close(void);
bool gridmap_is_open(void);
/* `map window`: open a map window in the current node (or focus the one
 * that exists). */
bool gridmap_window(const char **err);
void gridmap_fini(void);
/* Drop the map window now (it dies with this process on restart). */
void gridmap_before_restart(void);

bool gridmap_key(const xcb_key_press_event_t *ev);
bool gridmap_button(const xcb_button_press_event_t *ev);
/* A click inside the map window. True if it was ours. */
bool gridmap_window_click(xcb_window_t win, int root_x, int root_y, uint8_t button);

bool gridmap_is_window(xcb_window_t win);
/* Close our own window instead of killing a client. True if it was. */
bool gridmap_close_window(xcb_window_t win);

/* For the compositor: the overview, like deck_ops(). */
const struct deco *gridmap_ops(struct font **font, struct rect *r, struct rect *clip);
/* The map window's contents for its client rectangle r (root coords). */
const struct deco *gridmap_window_ops(xcb_window_t win, struct rect r, struct font **font);

void gridmap_dump(struct json_writer *w);

#endif
