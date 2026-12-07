/* Editing a config file the way a person would: change the line that sets
 * a value and leave everything else (comments, order, other lines) alone.
 * Used by deckwm-setup. No X here.
 */
#ifndef DECKWM_CFGEDIT_H
#define DECKWM_CFGEDIT_H

#include <stdbool.h>

/* Set `key` to `value` in config text and return the new text (malloc'd).
 * key is the leading words that name the setting: "theme",
 * "bar position", "set $mod". The last line that sets it (the one that
 * counts) is rewritten in place, keeping its indentation. Without one, a
 * `set` line goes after the last `set` line (or at the top, after the
 * opening comments), anything else at the end under a deckwm-setup
 * comment. */
char *cfgedit_set(const char *text, const char *key, const char *value);

/* The value the last line setting `key` gives (malloc'd), or NULL. */
char *cfgedit_get(const char *text, const char *key);

#endif
