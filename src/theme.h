/* Themes: palette, font, frame shape, field placement, alert thresholds
 * and effect strengths, read from i3-style theme files.
 *
 * Search order for `theme NAME`: ~/.config/deckwm/themes/NAME.theme, the
 * installed themes, then the source tree (for uninstalled builds).
 */
#ifndef DECKWM_THEME_H
#define DECKWM_THEME_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Data a frame can show. */
enum field {
    F_TAG,      /* window number in its node (focus N jumps to it) */
    F_CLASS,
    F_TITLE,
    F_PID,
    F_CPU,      /* % of one core */
    F_MEM,      /* resident memory */
    F_IO,       /* disk read+write per second */
    F_SIZE,     /* columns x rows for terminals, pixels otherwise */
    F_COUNT
};

#define THEME_MAX_FIELDS 8

struct field_list {
    enum field f[THEME_MAX_FIELDS];
    int n;
};

/* Colors for one window state. 0xRRGGBB; header == THEME_NONE means
 * no fill (background shows). */
#define THEME_NONE 0xFF000000u
struct state_colors {
    uint32_t border, header, text, tag, tagtext;
};

enum frame_shape { FRAME_SQUARE, FRAME_CHAMFER };
enum tag_style { TAG_INVERTED, TAG_PLAIN };

struct theme {
    char *name;
    char *font;
    enum frame_shape shape;
    int chamfer;            /* corner cut, px at scale 1 */
    int border;             /* px at scale 1 */
    int gap;                /* px at scale 1 */
    int pad;                /* text padding in the header, px at scale 1 */
    bool uppercase_class;
    char separator[16];         /* between header fields */
    char title_separator[16];   /* between class and title */

    uint32_t background, grid, footer, alert;
    /* Bar: panel fill, values, labels and the rule along its inner edge. */
    uint32_t bar_bg, bar_text, bar_label, bar_border;
    /* Tray icons are recolored from bar_bg (dark) to bar_text (bright). */
    bool tray_recolor;
    int grid_step;          /* background grid spacing, 0 = none */
    struct state_colors focused, unfocused, urgent;

    struct field_list header_left, header_right, footer_right;
    enum tag_style tag;

    /* A field turns to the alert color past these. */
    double alert_cpu;       /* percent */
    double alert_mem_mb;
    double alert_io_kbs;

    /* Effect strengths, 0-10 (1 = reference); see fx_params_for(). */
    double scanlines, glow, vignette;
};

/* Parse theme text. Errors go to errs[] as "line N: message" (up to
 * maxerrs, malloc'd); returns the theme (defaults fill gaps) or NULL on
 * out-of-memory. */
struct theme *theme_parse(const char *text, const char *name, char **errs,
                          size_t maxerrs, size_t *nerrs);
/* Load by name using the search path. NULL if not found or unreadable;
 * parse errors are logged. */
struct theme *theme_load(const char *name);
void theme_free(struct theme *t);

/* The built-in phosphor-green, used when nothing else loads. */
struct theme *theme_fallback(void);

const char *field_name(enum field f);

#endif
