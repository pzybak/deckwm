/* The built-in compositor: redirects every top-level window, turns their
 * contents into GL textures and draws the screen with EGL/GLES 2.
 *
 * Two ways to get window contents into textures:
 *   pixmap  EGL_KHR_image_pixmap, zero copy (real GPU drivers)
 *   shm     MIT-SHM GetImage of the damaged area, then upload (works
 *           everywhere, including llvmpipe under Xvfb)
 *
 * Fullscreen windows that cover the whole screen are unredirected so
 * games and video draw directly. If GL can't start or another compositor
 * owns _NET_WM_CM_S0, deckwm runs without compositing.
 */
#ifndef DECKWM_COMP_H
#define DECKWM_COMP_H

#include <stdbool.h>
#include <xcb/xcb.h>

struct json_writer;

/* Start compositing. Returns false (after logging why) if it can't; the
 * WM keeps working without it. */
bool comp_init(void);
void comp_fini(void);
bool comp_active(void);

/* Feed every X event through here before the WM handles it. */
void comp_handle_event(const xcb_generic_event_t *ev);

/* Something changed (decorations, focus, layout): redraw soon. */
void comp_schedule(void);

/* Our own windows the compositor must never draw (e.g. the overlay). */
bool comp_is_own_window(xcb_window_t win);

/* BadDamage from a window that was destroyed a moment ago is expected. */
bool comp_error_is_benign(const xcb_generic_error_t *e);

/* For :diag and IPC. */
void comp_dump(struct json_writer *w);
/* Render a frame and save it as a binary PPM (for tests and bug
 * reports). False if not compositing. */
bool comp_screenshot(const char *path);

#endif
