#include "xlibdpy.h"

#include <X11/Xlib.h>

#include "log.h"

static int on_error(Display *dpy, XErrorEvent *e)
{
    (void)dpy;
    /* Xlib's default handler exits the process. Errors here come from
     * the GL driver's own requests, e.g. about a window's pixmap that the
     * main connection freed just before. */
    log_debug("compositor: X error %d (request %d.%d) on the EGL connection", e->error_code,
              e->request_code, e->minor_code);
    return 0;
}

void *xlibdpy_open(const char *name)
{
    Display *dpy = XOpenDisplay(name);
    if (dpy)
        XSetErrorHandler(on_error);
    return dpy;
}

void xlibdpy_sync(void *dpy)
{
    XSync(dpy, False);
}

void xlibdpy_close(void *dpy)
{
    XCloseDisplay(dpy);
}
