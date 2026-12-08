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
#include <stdint.h>
#include <xcb/xcb.h>

struct json_writer;

/* Start compositing. Returns false (after logging why) if it can't; the
 * WM keeps working without it. */
bool comp_init(void);
void comp_fini(void);
bool comp_active(void);

/* Feed every X event through here before the WM handles it. */
void comp_handle_event(const xcb_generic_event_t *ev);

/* Something changed (decorations, focus, layout): redraw soon. Who asked
 * is counted for :diag (redraws.by). */
void comp_schedule_from(const char *who);
#define comp_schedule() comp_schedule_from(__FILE__)
/* Only this area (root coordinates) changed, e.g. the bar's text. */
void comp_damage_from(const char *who, int x, int y, int w, int h);
#define comp_damage(x, y, w, h) comp_damage_from(__FILE__, x, y, w, h)

/* Nothing can be seen (the screen is locked or the display is off): stop
 * drawing. Changes still pile up; resuming redraws the whole screen. */
void comp_set_paused(bool paused);

/* Our own windows the compositor must never draw (e.g. the overlay). */
bool comp_is_own_window(xcb_window_t win);

/* BadDamage from a window that was destroyed a moment ago is expected. */
bool comp_error_is_benign(const xcb_generic_error_t *e);

/* Effects: the theme's scanlines, glow and vignette, plus motion (node
 * switches, ICE panels). mode: 1 on, 0 off, -1 toggle. False if not
 * compositing. */
bool comp_effects_set(int mode);
/* Re-read `effects`, `effects_battery` and `animation_ms` after a reload. */
void comp_config_changed(void);
/* A new battery reading: effects go off below `effects_battery`. */
struct battery;
void comp_battery_changed(const struct battery *b);

/* Call before output o switches nodes: the old picture slides out and
 * the new node slides in along (dx, dy) (grid steps; sign is what counts). */
struct output;
void comp_node_transition(struct output *o, int dx, int dy);
/* Slide a top-level window in (from offset dx,dy to its place) or out (to
 * the offset; call before unmapping it). Drawn only inside the clip
 * rectangle; fade also fades it. No-op without animation. */
void comp_slide_window(xcb_window_t win, int dx, int dy, int clip_x, int clip_y, int clip_w,
                       int clip_h, bool fade, bool out);

/* A fullscreen window has the screen to itself (we stepped aside). */
bool comp_fullscreen_bypassed(void);

/* The deck console just opened: slide it in. */
void comp_overlay_opened(void);

/* For :diag and IPC. */
void comp_dump(struct json_writer *w);
struct comp_info {
    const char *renderer;       /* GL_RENDERER */
    bool pixmap;                /* zero-copy textures, else shm copies */
    bool effects_unavailable;   /* no framebuffer objects */
    double last_ms, avg_ms, max_ms;
    uint64_t frames;
    bool gpu_timing;            /* DECKWM_FRAME_TIMING: times include GPU work */
};
/* False when not compositing. */
bool comp_info(struct comp_info *out);
/* Render a frame and save it as a binary PPM (for tests and bug
 * reports). False if not compositing. */
bool comp_screenshot(const char *path);

#endif
