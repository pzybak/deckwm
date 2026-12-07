#ifndef DECKWM_ATOMS_H
#define DECKWM_ATOMS_H

#include <xcb/xcb.h>

#define DECKWM_ATOMS(X)                 \
    X(UTF8_STRING)                      \
    X(CLIPBOARD)                        \
    X(_DECKWM_PASTE)                    \
    X(WM_PROTOCOLS)                     \
    X(WM_DELETE_WINDOW)                 \
    X(WM_TAKE_FOCUS)                    \
    X(WM_STATE)                         \
    X(WM_CLIENT_LEADER)                 \
    X(WM_WINDOW_ROLE)                   \
    X(_NET_SUPPORTED)                   \
    X(_NET_SUPPORTING_WM_CHECK)         \
    X(_NET_WM_NAME)                     \
    X(_NET_WM_PID)                      \
    X(_NET_CLIENT_LIST)                 \
    X(_NET_CLIENT_LIST_STACKING)        \
    X(_NET_ACTIVE_WINDOW)               \
    X(_NET_CLOSE_WINDOW)                \
    X(_NET_WM_MOVERESIZE)               \
    X(_NET_NUMBER_OF_DESKTOPS)          \
    X(_NET_CURRENT_DESKTOP)             \
    X(_NET_DESKTOP_NAMES)               \
    X(_NET_DESKTOP_VIEWPORT)            \
    X(_NET_DESKTOP_GEOMETRY)            \
    X(_NET_WORKAREA)                    \
    X(_NET_WM_DESKTOP)                  \
    X(_NET_FRAME_EXTENTS)               \
    X(_NET_REQUEST_FRAME_EXTENTS)       \
    X(_NET_WM_STATE)                    \
    X(_NET_WM_STATE_FULLSCREEN)         \
    X(_NET_WM_STATE_DEMANDS_ATTENTION)  \
    X(_NET_WM_STATE_HIDDEN)             \
    X(_NET_WM_STATE_FOCUSED)            \
    X(_NET_WM_STATE_MODAL)              \
    X(_NET_WM_STATE_ABOVE)              \
    X(_NET_WM_STATE_STICKY)             \
    X(_NET_WM_STATE_SKIP_TASKBAR)       \
    X(_NET_WM_STATE_SKIP_PAGER)         \
    X(_NET_WM_STATE_MAXIMIZED_VERT)     \
    X(_NET_WM_STATE_MAXIMIZED_HORZ)     \
    X(_NET_WM_WINDOW_TYPE)              \
    X(_NET_WM_WINDOW_TYPE_NORMAL)       \
    X(_NET_WM_WINDOW_TYPE_DIALOG)       \
    X(_NET_WM_WINDOW_TYPE_UTILITY)      \
    X(_NET_WM_WINDOW_TYPE_TOOLBAR)      \
    X(_NET_WM_WINDOW_TYPE_SPLASH)       \
    X(_NET_WM_WINDOW_TYPE_MENU)         \
    X(_NET_WM_WINDOW_TYPE_DROPDOWN_MENU) \
    X(_NET_WM_WINDOW_TYPE_POPUP_MENU)   \
    X(_NET_WM_WINDOW_TYPE_TOOLTIP)      \
    X(_NET_WM_WINDOW_TYPE_NOTIFICATION) \
    X(_NET_WM_WINDOW_TYPE_DOCK)         \
    X(_NET_WM_WINDOW_TYPE_DESKTOP)      \
    X(_NET_WM_STRUT)                    \
    X(_NET_WM_STRUT_PARTIAL)            \
    X(_NET_WM_BYPASS_COMPOSITOR)        \
    X(_NET_WM_WINDOW_OPACITY)           \
    X(_NET_WM_CM_S0)                    \
    X(_NET_SYSTEM_TRAY_S0)              \
    X(_NET_SYSTEM_TRAY_OPCODE)          \
    X(_NET_SYSTEM_TRAY_ORIENTATION)     \
    X(_NET_SYSTEM_TRAY_VISUAL)          \
    X(_NET_SYSTEM_TRAY_COLORS)          \
    X(_XEMBED)                          \
    X(_XEMBED_INFO)                     \
    X(MANAGER)                          \
    X(_MOTIF_WM_HINTS)                  \
    X(DECKWM_STATE_FD)

struct atoms {
#define DECKWM_ATOM_FIELD(name) xcb_atom_t name;
    DECKWM_ATOMS(DECKWM_ATOM_FIELD)
#undef DECKWM_ATOM_FIELD
};

extern struct atoms atoms;

/* Intern all atoms with pipelined requests. Returns 0 on success. */
int atoms_init(xcb_connection_t *conn);

#endif
