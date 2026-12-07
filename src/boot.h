/* The boot check panel: what came up and what didn't, at the first login
 * after the machine boots (hiding 3 s after the last check), or at any
 * login where something fails (staying until a key or click), and the
 * same panel live as `:diag`. Drawing is in bootui.c.
 */
#ifndef DECKWM_BOOT_H
#define DECKWM_BOOT_H

#include "deco.h"

#include <stdbool.h>
#include <xcb/xcb.h>

struct font;
struct json_writer;

/* After startup (and the profile's launches). Nothing after a restart. */
void boot_start(bool restarted);
void boot_fini(void);

/* `diag`: open or close the live panel. False with *err (static). */
bool boot_diag(const char **err);
/* The panel has the keyboard and pointer: :diag, or a boot panel with a
 * failure, which stays until a key or click. */
bool boot_has_input(void);
/* Shown at all (boot or diag). */
bool boot_visible(void);

/* Input while :diag is open. True if the event was ours. */
bool boot_key(const xcb_key_press_event_t *ev);
bool boot_button(const xcb_button_press_event_t *ev);

/* For the compositor: the panel, or NULL. */
const struct deco *boot_ops(struct font **font);

void boot_dump(struct json_writer *w);

#endif
