/* Floating extras: mouse move/resize, the scratchpad, and ICE panels. */
#ifndef DECKWM_FLOATING_H
#define DECKWM_FLOATING_H

#include <stdbool.h>
#include <sys/types.h>
#include <xcb/xcb.h>

struct client;
struct config;

/* Runtime state of one configured ICE panel. */
struct ice_state {
    char *name;
    struct client *c;       /* captured window, or NULL */
    pid_t pid;              /* launched process awaiting a window */
    uint64_t launched_ms;
    bool shown;
    bool slide_in;          /* slide in the next time it is placed */
};

/* Mouse. Return true if the event started or belongs to a drag. */
bool floating_button_press(const xcb_button_press_event_t *ev, struct client *c);
void floating_motion(const xcb_motion_notify_event_t *ev);
/* A move or resize holds the pointer. */
bool floating_dragging(void);
void floating_button_release(const xcb_button_release_event_t *ev);
/* _NET_WM_MOVERESIZE from client-side decorated windows. */
void floating_moveresize_request(struct client *c, const uint32_t *data);
/* Stop any drag involving c (it is going away). */
void floating_forget(struct client *c);

/* Scratchpad (i3 style). */
void scratchpad_move(struct client *c);
/* Show the next hidden scratchpad window, or hide the focused one. */
void scratchpad_show(void);
bool client_in_scratchpad(const struct client *c);

/* ICE panels. */
void ice_sync_config(const struct config *cfg);
void ice_fini(void);
/* Summon, focus or dismiss panel `name`. Returns false if unknown. */
bool ice_toggle(const char *name);
/* Called while managing a window: claim it if a panel is waiting for it. */
bool ice_capture(struct client *c);
/* Lay out and show/hide panels on the current output. */
void ice_arrange(void);
void ice_client_gone(struct client *c);
/* After a restart: reattach a window to panel `name`. False if no such
 * panel is configured. */
bool ice_restore(const char *name, struct client *c, bool shown);
/* Panels for IPC dumps. */
size_t ice_count(void);
const struct ice_state *ice_at(size_t i);

#endif
