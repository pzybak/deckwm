/* Installed applications from XDG .desktop files, for the deck console.
 * No X calls.
 *
 * Follows the Desktop Entry spec where it matters for launching: desktop
 * file IDs (earlier data dirs win), Hidden and NoDisplay, OnlyShowIn and
 * NotShowIn against $XDG_CURRENT_DESKTOP, TryExec, localized Name, and
 * Exec quoting with field codes removed.
 */
#ifndef DECKWM_DESKTOP_H
#define DECKWM_DESKTOP_H

#include <stdbool.h>
#include <stddef.h>

struct app {
    char *id;               /* desktop file ID, e.g. "org.gnome.Nautilus.desktop" */
    char *name;             /* localized Name */
    char *generic;          /* GenericName, or NULL */
    char *keywords;         /* Keywords, ';' turned into spaces, or NULL */
    char *exec;             /* the Exec line as written */
    char **argv;            /* Exec split, field codes removed */
    int argc;
    char *bin;              /* basename of argv[0] */
    char *tryexec;          /* TryExec, or NULL */
    char *wmclass;          /* StartupWMClass, or NULL */
    bool terminal;
};

struct app_list {
    struct app *v;
    size_t n;
};

/* Parse one .desktop file's text. Returns false if it isn't an
 * application to show (wrong type, hidden, not for this desktop, no
 * Exec). `locale` is like "de_DE" (from LC_MESSAGES/LANG), may be NULL;
 * `desktops` is $XDG_CURRENT_DESKTOP (colon-separated), may be NULL.
 * TryExec is not checked here (see desktop_scan). */
bool desktop_parse(const char *text, const char *id, const char *locale,
                   const char *desktops, struct app *out);
void app_free(struct app *a);

/* Split an Exec value into argv with field codes removed. %c becomes
 * `name`. Returns false on bad quoting. */
bool desktop_exec_argv(const char *exec, const char *name, char ***argv, int *argc);

/* Scan applications dirs under the given data dirs (in priority order,
 * colon-separated, e.g. "$XDG_DATA_HOME:$XDG_DATA_DIRS"). Apps whose
 * TryExec isn't installed are left out. Sorted by name. */
void desktop_scan(const char *data_dirs, const char *locale, const char *desktops,
                  struct app_list *out);
void app_list_free(struct app_list *l);

/* "$XDG_DATA_HOME:$XDG_DATA_DIRS" with the spec's defaults. */
void desktop_default_dirs(char *out, size_t len);

/* Is `name` an executable in $PATH (or a path that is)? */
bool desktop_in_path(const char *name);

#endif
