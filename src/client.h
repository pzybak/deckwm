/* Managed windows: frames, ICCCM properties, focus, floating placement. */
#ifndef DECKWM_CLIENT_H
#define DECKWM_CLIENT_H

#include "list.h"
#include "procstat.h"
#include "tree.h"

#include <stdbool.h>
#include <sys/types.h>
#include <xcb/xcb.h>

enum window_type {
    WTYPE_NORMAL, WTYPE_DIALOG, WTYPE_UTILITY, WTYPE_TOOLBAR, WTYPE_SPLASH,
    WTYPE_MENU, WTYPE_NOTIFICATION, WTYPE_DOCK, WTYPE_DESKTOP,
};

struct size_hints {
    int min_w, min_h, max_w, max_h;     /* 0 = unset */
    int base_w, base_h, inc_w, inc_h;
    bool user_pos;                      /* USPosition/PPosition given */
};

struct node;

struct client {
    struct list link;           /* wm.clients, in manage order */
    xcb_window_t win;
    xcb_window_t frame;
    struct node *node;          /* NULL for docks and desktops */
    struct con *con;            /* tiling leaf; NULL while floating */

    bool floating;
    struct rect float_rect;     /* frame rectangle while floating */
    struct list float_link;     /* node floating list or wm.scratchpad */
    bool scratch;               /* belongs to the scratchpad */
    struct ice_state *ice;      /* this window is an ICE panel */

    bool visible;               /* frame mapped */
    bool fullscreen;
    bool urgent;
    bool sticky;                /* floating and shown on every node */
    int x, y, w, h;             /* client geometry in root coordinates */
    struct rect frame_rect;     /* last frame geometry we set */

    char *instance, *class, *title, *role;
    xcb_window_t transient_for;
    enum window_type type;
    struct size_hints hints;
    bool input_hint;            /* WM_HINTS input (default true) */
    bool can_delete;            /* supports WM_DELETE_WINDOW */
    bool can_take_focus;        /* supports WM_TAKE_FOCUS */
    bool no_decor;              /* _MOTIF_WM_HINTS asked for none */
    uint32_t bypass;            /* _NET_WM_BYPASS_COMPOSITOR: 0 any, 1 yes, 2 never */
    pid_t pid;                  /* 0 if unknown */
    uint64_t focus_stamp;       /* when it last got focus (larger = later) */
    struct proc_stats stats;    /* CPU, memory, disk for the frame */
};

/* Decoration sizes (theme-dependent). */
struct deco_metrics {
    int border, header, footer;
};

/* Manage a window that asked to be mapped or existed at startup. */
void client_manage(xcb_window_t win, bool at_startup);
void client_unmanage(struct client *c, bool destroyed);
struct client *client_find(xcb_window_t win);
struct client *client_find_frame(xcb_window_t frame);

/* Apply a frame rectangle (root coordinates) and show/hide the frame. */
void client_place(struct client *c, struct rect frame);
void client_show(struct client *c, bool show);
void client_raise(struct client *c);

/* Inner client rectangle for a frame rectangle, honoring decorations. */
struct rect client_inner_rect(const struct client *c, struct rect frame);
/* Frame rectangle that fits a client of size w x h at x, y. */
struct rect client_outer_rect(const struct client *c, int x, int y, int w, int h);

void client_set_fullscreen(struct client *c, bool on);
/* Does this window get a frame header and border? */
bool client_decorated(const struct client *c);
void client_set_urgent(struct client *c, bool on);
/* Move a client between tiling and floating. */
void client_set_floating(struct client *c, bool on);
/* Should this newly managed window float? */
bool client_wants_float(const struct client *c);

void client_send_protocol(struct client *c, xcb_atom_t proto);
void client_close(struct client *c, bool force);
void client_update_net_wm_state(struct client *c);

/* Property updates from PropertyNotify. */
void client_property_changed(struct client *c, xcb_atom_t atom);

/* Clamp a size to the client's min/max hints. */
void client_apply_size_hints(const struct client *c, int *w, int *h);

#endif
