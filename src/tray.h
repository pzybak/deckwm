/* The system tray (freedesktop XEMBED tray protocol). Every icon goes in a
 * small 32-bit wrapper window of its own, so the compositor can recolor
 * each icon to the theme, or leave chosen apps' icons alone. */
#ifndef DECKWM_TRAY_H
#define DECKWM_TRAY_H

#include <stdbool.h>
#include <stddef.h>
#include <xcb/xcb.h>

bool tray_init(void);
void tray_fini(void);
/* Returns true if the event belonged to the tray. */
bool tray_handle_event(const xcb_generic_event_t *ev);

size_t tray_count(void);
/* Lay icons out from (x, y), `size` px each, along x or (vertical) y. */
void tray_place(int x, int y, int size, int spacing, bool vertical);
void tray_hide(void);

/* For the compositor: is this a tray wrapper, and should it be recolored? */
bool tray_is_wrapper(xcb_window_t win, bool *recolor);
/* For the WM: is this window a docked icon (never manage it)? */
bool tray_owns(xcb_window_t win);

#endif
