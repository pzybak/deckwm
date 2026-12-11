/* Global window manager state, X event dispatch, layout application. */
#ifndef DECKWM_WM_H
#define DECKWM_WM_H

#include "client.h"
#include "grid.h"
#include "list.h"
#include "loop.h"
#include "output.h"
#include "status.h"
#include "theme.h"
#include "tree.h"

#include <stdbool.h>
#include <stdint.h>
#include <xcb/xcb.h>

struct config;

struct wm {
    xcb_connection_t *conn;
    xcb_screen_t *screen;
    xcb_window_t root;
    xcb_window_t check_win;     /* _NET_SUPPORTING_WM_CHECK window */
    struct loop *loop;

    struct list clients;        /* every managed window */
    struct client *focus;
    /* A container selected with `focus parent`; NULL when a window is
     * the selection. Commands act on it instead of the focused window. */
    struct con *focus_con;

    struct grid grid;
    struct list outputs;
    struct output *focus_out;   /* output with keyboard focus */
    struct node *cur;           /* node shown on focus_out */
    struct list scratchpad;     /* hidden scratchpad windows */

    struct rect screen_rect;
    struct rect workarea;       /* screen minus dock struts */
    struct layout_params lp;    /* the focused output's */
    struct deco_metrics deco;   /* the focused output's */
    struct theme *theme;
    struct loop_timer *stats_timer;
    struct status status;           /* battery, Wi-Fi, volume, ... */
    struct status_sampler sampler;
    struct loop_timer *status_timer;
    struct loop_timer *clock_timer;
    bool focus_follows_mouse;
    /* EnterNotify events older than this request were caused by our own
     * layout changes, not by the pointer moving, and are ignored. */
    unsigned int enter_ignore_seq;
    int pointer_x, pointer_y;   /* pointer position at the last crossing */

    struct config *config;
    const char *config_path;    /* from -c, or NULL to search */
    const char *display_name;   /* from -d, or NULL for $DISPLAY */
    xcb_timestamp_t last_time;  /* latest server time seen in an event */
};

extern struct wm wm;

/* Connect, become the WM and adopt existing windows. Returns 0 or -1 with
 * an error already logged. */
int wm_init(const char *display, const char *config_path, int restore_fd);
void wm_fini(void);

/* Load the config (path from -c, the user's file, or the built-in
 * default). Never returns NULL except on out-of-memory. */
struct config *wm_load_config(const char *path);
void wm_reload(void);
/* Load another config file (deckwm-setup's preview); run_exec false
 * skips exec_always. NULL path: the usual one. */
void wm_reload_from(const char *path, bool run_exec);
void wm_run_autostart(bool restarted);

void wm_focus(struct client *c);
void wm_arrange(void);
struct con *wm_selected_con(void);
/* Make n the current node and focus its last focused window. If another
 * output already shows n, that output gets focus instead. */
void wm_show_node(struct node *n);
/* Switch keyboard focus to an output (updates wm.cur and wm.workarea). */
void wm_set_focus_output(struct output *o);
/* Make o the focused output, with its node's last window focused. */
void wm_focus_output(struct output *o);
/* Window that should get focus when node n gains it. */
struct client *wm_node_focus_candidate(struct node *n);
/* Move a window to another node (tiled windows go next to that node's
 * focused window). Does not change which node is shown. */
void wm_move_client_to_node(struct client *c, struct node *dst);
/* Re-evaluate whether n exists (windows or shown) and update numbering,
 * EWMH desktops, and garbage-collect it if nothing keeps it. n may be
 * freed: don't use it afterwards. */
void wm_refresh_node(struct node *n);
/* A node's display name: its name, or "x,y". */
const char *wm_node_label(const struct node *n, char *buf, size_t len);

/* Hooks used by client.c. */
bool wm_is_own_window(xcb_window_t win);
bool wm_same_node(const struct client *a, const struct client *b);
void wm_tile_attach(struct client *c);
void wm_float_attach(struct client *c);
void wm_float_detach(struct client *c);
void wm_place_floating(struct client *c);
void wm_place_floating_initial(struct client *c, int x, int y, int w, int h);
void wm_update_struts(void);
void wm_frame_damaged(struct client *c);
void wm_client_list_changed(void);
void wm_client_forget(struct client *c);
struct client *wm_next_focus_candidate(void);
void wm_set_frame_extents_for(xcb_window_t win);
void wm_send_configure_notify(struct client *c);

/* The node a client lives on. */
struct node *client_node(const struct client *c);

/* Something the bar shows changed: rebuild bars and redraw. */
void wm_bars_changed(void);

/* Load the configured theme and work out sizes and fonts per output. */
void wm_apply_theme(void);
void wm_apply_theme_to_outputs(void);
/* Decoration sizes for a client (from the output showing it). */
const struct deco_metrics *wm_deco_for(const struct client *c);
/* The output a client is drawn on (its node's, else the focused one). */
struct output *wm_output_for(const struct client *c);
/* A client's number within its node: tiled windows in screen order,
 * then floating ones. 0 if it has no node. */
int wm_client_tag(const struct client *c);
/* The client with number `tag` on the current node, or NULL. */
struct client *wm_client_by_tag(int tag);

/* The screen can't be seen (locked, or the display is off): stop the
 * clock, status and window-stats timers and drawing. Resuming takes a
 * status sample and redraws everything. Called by lock.c. */
void wm_set_paused(bool paused);

/* The 2 s status sample reads only what the bar shows (and the battery).
 * Readers that show everything (get_status, the boot and diag panels,
 * the Wi-Fi readout) call this first for a full sample. */
void wm_status_refresh(void);

#endif
