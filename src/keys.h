/* Keyboard: keymap tracking via xkbcommon-x11, passive key grabs for
 * bindings, and matching key events to bindings. */
#ifndef DECKWM_KEYS_H
#define DECKWM_KEYS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <xcb/xcb.h>

struct config;

/* Load the keymap and enable XKB events. Returns 0 or -1. */
int keys_init(xcb_connection_t *conn, xcb_window_t root);
void keys_fini(void);

/* Ungrab everything and grab all bindings of `cfg`. */
void keys_grab(const struct config *cfg);

/* The first event code of the XKB extension, for event dispatch. */
uint8_t keys_xkb_event_base(void);
/* Handle an XKB event. Returns true if the keymap changed (and keys were
 * regrabbed). */
bool keys_handle_xkb_event(xcb_generic_event_t *ev, const struct config *cfg);

/* Find the command bound to a key event, or NULL. */
const char *keys_match(const struct config *cfg, uint8_t keycode, uint16_t state,
                       bool release);

/* Keysym for a keycode at the current group and level 0 (for overlays). */
uint32_t keys_keysym(uint8_t keycode, uint16_t state);
/* UTF-8 text a key press produces, for text entry in overlays. Returns the
 * number of bytes written (0 if none). */
int keys_utf8(uint8_t keycode, uint16_t state, char *out, size_t outlen);

#endif
