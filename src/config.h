/* Config file: i3-style plain lines.
 *
 * Parsing has no X dependency. Keysyms are resolved by name with
 * xkbcommon; mapping them to keycodes happens later in keys.c.
 */
#ifndef DECKWM_CONFIG_H
#define DECKWM_CONFIG_H

#include "profile.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* X core modifier masks. */
enum {
    MOD_SHIFT = 1 << 0, MOD_LOCK = 1 << 1, MOD_CONTROL = 1 << 2,
    MOD_1 = 1 << 3, MOD_2 = 1 << 4, MOD_3 = 1 << 5, MOD_4 = 1 << 6,
    MOD_5 = 1 << 7,
};

struct binding {
    bool release;           /* fire on key release */
    bool by_code;           /* bindcode: `keycode` is set, `keysym` is 0 */
    uint32_t keysym;
    uint8_t keycode;
    uint16_t mods;
    char *command;
    char *file;
    int line;
};

struct config_error {
    char *file;
    int line;
    char *msg;
};

struct config_var {
    char *name;     /* including the leading '$' */
    char *value;
};

enum ice_position { ICE_TOP, ICE_BOTTOM, ICE_CENTER };
enum osd_position { OSD_BOTTOM, OSD_TOP, OSD_CENTER };

/* An ICE panel: a summoned floating window that follows you around. */
struct ice_def {
    char *name;
    char *exec;
    char *class;            /* match by WM_CLASS; NULL = by launched pid */
    int w, h;               /* size: pixels, or percent of the work area */
    bool w_pct, h_pct;
    enum ice_position pos;
};

/* Per-output settings: `output NAME scale 1.5`, `output NAME bar left`. */
struct output_cfg {
    char *name;
    double scale;           /* 0 = from the monitor's physical size */
    int bar_side;           /* -1 = the global `bar position` */
};

/* The bar: `bar position`, `bar fields`, `bar seconds`, `bar date`. */
struct bar_cfg {
    int side;               /* enum bar_side; default top */
    int fields[16];         /* enum bar_field */
    int nfields;
    bool seconds, date;
    char **tray_original;   /* classes whose tray icons keep their colors */
    size_t ntray_original;
};

struct config {
    char *path;             /* main file, NULL for the built-in default */

    struct output_cfg *outputs;
    size_t noutputs;
    struct bar_cfg bar;

    struct ice_def *ice;
    size_t nice;
    uint16_t floating_modifier;     /* drag floating windows; default Mod4 */

    struct binding *bindings;
    size_t nbindings;
    char **exec;            /* run once at startup */
    size_t nexec;
    char **exec_always;     /* run at startup and on every reload */
    size_t nexec_always;

    int grid_cols, grid_rows;   /* node cap, default 8x6 */
    char *theme;
    bool focus_follows_mouse;   /* default yes, like i3 */
    char *font;                 /* NULL = the theme's font */
    double font_size;           /* points; default 9 */
    bool compositor;            /* default yes */
    char compositor_backend[8]; /* auto, pixmap or copy */
    bool effects;               /* scanlines/glow/vignette and motion; default yes */
    bool effects_windows;       /* also over window contents; default no */
    int effects_battery;        /* switch effects off below this %, 0 = never; default 20 */
    int animation_ms;           /* node switches and ICE panels; 0 = none; default 150 */
    /* The deck console: `console width 50%|900px`, `console rows 8`. */
    int console_w;              /* percent of the work area or px */
    bool console_w_pct;
    int console_rows;
    /* The laptop-key readout: `osd position bottom|top|center`, `osd timeout 1500`. */
    int osd_position;           /* enum osd_position */
    int osd_timeout_ms;
    /* Notifications: `notify position top-right|...`, `notify timeout 5000`. */
    int notify_corner;          /* enum notify_corner (notify.h) */
    int notify_timeout_ms;
    /* Locking: `lock idle MINUTES` (0 = never), `lock dpms SECONDS`. */
    int lock_idle_min;
    int lock_dpms_s;
    /* The startup profile (profile.h) and `boot yes|no`: the check panel
     * at the first login after a boot, or whenever something fails. */
    struct profile profile;
    bool boot;

    struct config_var *vars;
    size_t nvars;
    struct config_error *errors;
    size_t nerrors;
};

/* Optional hook used to check binding commands at load time so errors
 * carry a file and line. Returns false and sets *err (static or malloc'd
 * via *err_owned) when the command is invalid. */
typedef bool (*config_command_check)(const char *command, char **err);
void config_set_command_check(config_command_check fn);

/* Parse a file. Never returns NULL except on out-of-memory; problems are
 * collected in ->errors. If the file can't be read, an error is recorded. */
struct config *config_load_file(const char *path);
/* Parse text in memory (used for the built-in default and tests). `name`
 * is used in error messages. */
struct config *config_load_string(const char *text, const char *name);
void config_free(struct config *c);

/* Locate the user's config: $XDG_CONFIG_HOME/deckwm/config,
 * ~/.config/deckwm/config, then $XDG_CONFIG_DIRS/deckwm/config.
 * Returns a malloc'd path, or NULL if none exists. */
char *config_find(void);

/* Where :snapshot writes the profile: $XDG_CONFIG_HOME/deckwm/profile or
 * ~/.config/deckwm/profile (whether or not it exists). malloc'd. */
char *config_profile_path(void);
/* The user's own config file, $XDG_CONFIG_HOME/deckwm/config or
 * ~/.config/deckwm/config (whether or not it exists). malloc'd. */
char *config_user_path(void);
/* Read a profile file into c, replacing any profile lines the config
 * had. Errors are recorded like the config's. False if it can't be read. */
bool config_load_profile(struct config *c, const char *path);

/* Parse "Mod4+Shift+Return" into modifiers and the final key name.
 * Returns false on an unknown modifier. `key` points into `spec`. */
bool config_parse_keyspec(const char *spec, uint16_t *mods, const char **key,
                          size_t *keylen);

#endif
