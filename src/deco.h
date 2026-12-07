/* Window decorations as a list of drawing operations, built from a
 * window's state and the theme. No GL or X here: the compositor draws the
 * result, and tests inspect it. */
#ifndef DECKWM_DECO_H
#define DECKWM_DECO_H

#include "buf.h"
#include "procstat.h"
#include "theme.h"
#include "tree.h"

#include <stdbool.h>

enum deco_op_type { DOP_RECT, DOP_TRI, DOP_TEXT };

struct deco_op {
    enum deco_op_type type;
    uint32_t color;             /* 0xRRGGBB */
    struct rect r;              /* RECT; TEXT: x, baseline in r.y, clip width r.w */
    int pts[6];                 /* TRI */
    size_t text;                /* TEXT: offset into deco.strings */
};

struct deco {
    struct deco_op *ops;
    size_t n, cap;
    struct buf strings;         /* NUL-separated text for TEXT ops */
};

/* What the frame shows. */
struct deco_input {
    struct rect frame;
    bool focused, urgent;
    int tag;                    /* 1-based number within the node */
    const char *class, *title;
    pid_t pid;
    const struct proc_stats *stats;
    int cols, rows;             /* terminal grid, or 0 */
    int client_w, client_h;
};

/* Sizes in device pixels for one output. */
struct deco_metrics_px {
    int border, header, footer, pad, chamfer;
    int ascent;                 /* of the font, for baselines */
};

typedef int (*deco_measure_fn)(void *ctx, const char *utf8);

void deco_build(struct deco *d, const struct theme *t, const struct deco_metrics_px *m,
                const struct deco_input *in, deco_measure_fn measure, void *mctx);
void deco_free(struct deco *d);
const char *deco_text(const struct deco *d, const struct deco_op *op);

/* The text of one field (for tests and the bar later). Returns true if
 * the value crosses the theme's alert threshold. */
bool deco_field_text(const struct theme *t, enum field f, const struct deco_input *in,
                     char *out, size_t len);

#endif
