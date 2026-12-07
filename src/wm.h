/* Global window manager state and X event handling. */
#ifndef DECKWM_WM_H
#define DECKWM_WM_H

#include "list.h"
#include "loop.h"

#include <stdbool.h>
#include <xcb/xcb.h>

struct client {
    struct list link;           /* wm.clients */
    xcb_window_t win;
    int x, y, w, h;             /* last geometry we gave the window */
    int ignore_unmaps;          /* UnmapNotify events caused by us */
};

struct wm {
    xcb_connection_t *conn;
    xcb_screen_t *screen;
    xcb_window_t root;
    xcb_window_t check_win;     /* _NET_SUPPORTING_WM_CHECK window */
    struct loop *loop;
    struct list clients;
};

extern struct wm wm;

/* Connect, become the WM and adopt existing windows. Returns 0 or -1 with
 * an error already logged. */
int wm_init(const char *display);
void wm_fini(void);

struct client *wm_find_client(xcb_window_t win);

#endif
