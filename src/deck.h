/* The deck console: a rofi-style drop-down for launching apps, jumping
 * to windows, running deckwm commands (`:`) and shell commands (`!`), and
 * picking from a list for scripts (dmenu mode). The compositor draws it;
 * the logic lives in console.c.
 */
#ifndef DECKWM_DECK_H
#define DECKWM_DECK_H

#include "deco.h"

#include <stdbool.h>
#include <stdint.h>
#include <xcb/xcb.h>

struct font;
struct json_writer;

enum deck_start { DECK_APPS, DECK_COMMAND, DECK_SHELL };

/* Open (or close, if open). False with *err set (static) if it can't. */
bool deck_toggle(enum deck_start how, const char **err);
/* Open with this text already typed (e.g. ":name --node 4,2 "). */
bool deck_open_text(const char *initial, const char **err);
void deck_close(void);

/* Let the user pick one of deckwm's own choices (like the display
 * layouts). cb gets the chosen value; nothing if cancelled. */
bool deck_pick(const char *prompt, const char *const *labels, const char *const *notes,
               const char *const *values, size_t n, void (*cb)(const char *value),
               const char **err);

/* Keyboard and pointer for an overlay (console or grid map). */
bool overlay_grab(void);
void overlay_ungrab(void);
bool deck_is_open(void);
void deck_fini(void);

/* Input while open. Return true if the event was the console's. */
bool deck_key(const xcb_key_press_event_t *ev);
bool deck_button(const xcb_button_press_event_t *ev);
void deck_selection_notify(const xcb_selection_notify_event_t *ev);

/* dmenu over IPC: payload {"prompt":..., "items":[...]}. True if the
 * console opened (the reply follows later); false with a malloc'd *err. */
bool deck_dmenu(uint64_t client, const char *payload, size_t len, char **err);
/* The client asking for a dmenu pick went away. */
void deck_ipc_gone(uint64_t client);

/* For the compositor: what to draw, its font, where it ends up and the
 * area it slides in under (the work area). NULL when closed. */
const struct deco *deck_ops(struct font **font, struct rect *r, struct rect *clip);

void deck_dump(struct json_writer *w);

#endif
