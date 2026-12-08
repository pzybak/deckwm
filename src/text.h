/* Text: font loading (fontconfig), shaping (HarfBuzz), rasterizing
 * (FreeType). Characters the main font lacks come from fallback fonts
 * that fontconfig picks per character, so CJK and emoji in window titles
 * still show.
 *
 * Glyphs are cached as 8-bit coverage (or BGRA for color emoji). The GL
 * renderer packs them into an atlas; text_draw_rgba() draws straight into
 * a CPU buffer for tests and specimen images.
 */
#ifndef DECKWM_TEXT_H
#define DECKWM_TEXT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct font;

struct glyph {
    int w, h;               /* bitmap size */
    int left, top;          /* bearing: bitmap offset from the pen, top up */
    bool color;             /* BGRA premultiplied instead of coverage */
    uint8_t *pixels;        /* w*h (coverage) or w*h*4 (color) */
    void *user;             /* renderer data (atlas slot) */
};

struct shaped_glyph {
    struct glyph *g;
    int x, y;               /* pen position of this glyph, pixels */
    uint32_t cluster;       /* byte offset in the input text */
};

struct shaped {
    struct shaped_glyph *glyphs;
    size_t n;
    int width;              /* advance width in pixels */
};

/* Make fonts in `dir` (deckwm's bundled fonts) available by name. */
void text_add_font_dir(const char *dir);

/* Open a font by fontconfig pattern ("Terminus:pixelsize=20") or by file
 * path (ending in .ttf/.otf), at `px` pixels. NULL on failure. */
struct font *font_open(const char *name, double px);

/* Open a font so that its capital letters are as tall as those of a
 * typical monospace font at `px` pixels (cap height = TEXT_CAP_RATIO*px).
 * Fonts with unusual proportions, like VT323, then look the same size as
 * any other at the same setting. */
#define TEXT_CAP_RATIO 0.70
struct font *font_open_visual(const char *name, double px);
int font_cap_height(struct font *f);

/* Points to pixels for a screen of `dpi` (from the output's size). */
double text_pt_to_px(double pt, double dpi);
void font_close(struct font *f);
int font_ascent(const struct font *f);
int font_descent(const struct font *f);
int font_height(const struct font *f);
/* Name of the face actually loaded (for :diag and specimens). */
const char *font_family(const struct font *f);

/* Shape UTF-8 text into positioned glyphs. Always succeeds (missing
 * glyphs become .notdef boxes); free with shaped_free(). */
struct shaped text_shape(struct font *f, const char *utf8, size_t len);
void shaped_free(struct shaped *s);
/* The same from the font's cache of recently shaped text: no copy, owned
 * by the font, valid until the next text call with this font. */
const struct shaped *text_shape_cached(struct font *f, const char *utf8, size_t len);
int text_width(struct font *f, const char *utf8);
/* How many leading bytes of utf8 fit in max_px. */
size_t text_fit(struct font *f, const char *utf8, int max_px);

/* Did the last shaping of this text need fallback fonts? (specimens) */
size_t text_fallback_count(struct font *f, const char *utf8);

/* Draw onto an RGBA (byte order R,G,B,A) buffer. `rgb` is 0xRRGGBB.
 * Returns the pen x after the text. */
int text_draw_rgba(uint8_t *buf, int stride, int bw, int bh, struct font *f,
                   const char *utf8, int x, int baseline, uint32_t rgb);

/* Called with every glyph the cache is about to free (atlas cleanup). */
void text_set_glyph_free_hook(void (*hook)(struct glyph *g));

#endif
