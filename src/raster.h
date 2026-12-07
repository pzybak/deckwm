/* Drawing deco operations on the CPU, for the lock screen helpers: under
 * xsecurelock the compositor can't draw, so they render into memory and
 * put the image on their window. Scanlines and vignette are done here too
 * (glow is left out: it costs too much without a GPU).
 */
#ifndef DECKWM_RASTER_H
#define DECKWM_RASTER_H

#include "deco.h"
#include "fx.h"

#include <stdint.h>

struct font;

/* An image of w x h pixels, 0x00RRGGBB each. */
struct image {
    uint32_t *px;
    int w, h;
};

bool image_init(struct image *img, int w, int h);
void image_free(struct image *img);
void image_fill(struct image *img, uint32_t rgb);

/* Draw ops shifted by (dx, dy). */
void raster_ops(struct image *img, const struct deco *d, struct font *f, int dx, int dy);
/* Scanlines and vignette as the compositor does them (no glow). */
void raster_effects(struct image *img, const struct fx_params *p);

#endif
