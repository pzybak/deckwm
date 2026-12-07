/* Global window manager state and X event handling. */
#ifndef DECKWM_WM_H
#define DECKWM_WM_H

#include "list.h"
#include "loop.h"

#include <stdbool.h>
#include <xcb/xcb.h>

struct config;

struct client {
    struct list link;           /* wm.clients */
    xcb_window_t win;
    int x, y, w, h;             /* last geometry we gave the window */
    int ignore_unmaps;          /* UnmapNotify events caused by us */
    char *instance, *class;     /* WM_CLASS */
    char *title;                /* _NET_WM_NAME or WM_NAME */
    bool can_delete;            /* supports WM_DELETE_WINDOW */
    bool can_take_focus;        /* supports WM_TAKE_FOCUS */
};

struct wm {
    xcb_connection_t *conn;
    xcb_screen_t *screen;
    xcb_window_t root;
    xcb_window_t check_win;     /* _NET_SUPPORTING_WM_CHECK window */
    struct loop *loop;
    struct list clients;
    struct client *focus;
    struct config *config;
    const char *config_path;    /* from -c, or NULL to search */
    xcb_timestamp_t last_time;  /* latest server time seen in an event */
};

extern struct wm wm;

/* Connect, become the WM and adopt existing windows. Returns 0 or -1 with
 * an error already logged. */
int wm_init(const char *display, const char *config_path);
void wm_fini(void);

/* Load the config (path from -c, the user's file, or the built-in
 * default). Never returns NULL except on out-of-memory. Errors are logged
 * with file and line. */
struct config *wm_load_config(const char *path);

/* Re-read the config, regrab keys and run exec_always. */
void wm_reload(void);
/* Run the config's exec and exec_always lines. Called once, after IPC is
 * up so started programs can reach deckwm. */
void wm_run_autostart(void);

struct client *wm_find_client(xcb_window_t win);
void wm_focus(struct client *c);
/* Ask a client to close (WM_DELETE_WINDOW) or, if force or unsupported,
 * kill its connection. */
void wm_close_client(struct client *c, bool force);

#endif
