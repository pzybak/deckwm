/* A separate Xlib connection, for the one thing that needs it: EGL's X11
 * platform. Some drivers (NVIDIA's, through libglvnd) only take an X
 * display on the Xlib platform; given an XCB connection, libglvnd hands
 * it to Mesa, which can't drive their GPU and falls back to llvmpipe.
 * Kept in its own file so Xlib's names stay out of the rest of deckwm. */
#ifndef DECKWM_XLIBDPY_H
#define DECKWM_XLIBDPY_H

/* Open the display (NULL: $DISPLAY) with an error handler that logs
 * instead of exiting. Returns a Display *, or NULL. */
void *xlibdpy_open(const char *name);
/* Wait until the server has handled everything sent on it. */
void xlibdpy_sync(void *dpy);
void xlibdpy_close(void *dpy);

#endif
