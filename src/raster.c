#include "raster.h"
#include "text.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

bool image_init(struct image *img, int w, int h)
{
    img->px = w > 0 && h > 0 ? calloc((size_t)w * (size_t)h, sizeof *img->px) : NULL;
    img->w = img->px ? w : 0;
    img->h = img->px ? h : 0;
    return img->px != NULL;
}

void image_free(struct image *img)
{
    free(img->px);
    *img = (struct image){ 0 };
}

void image_fill(struct image *img, uint32_t rgb)
{
    for (size_t i = 0; i < (size_t)img->w * (size_t)img->h; i++)
        img->px[i] = rgb & 0xffffff;
}

static void fill_rect(struct image *img, struct rect r, uint32_t rgb)
{
    int x0 = r.x < 0 ? 0 : r.x, y0 = r.y < 0 ? 0 : r.y;
    int x1 = r.x + r.w > img->w ? img->w : r.x + r.w;
    int y1 = r.y + r.h > img->h ? img->h : r.y + r.h;
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++)
            img->px[(size_t)y * (size_t)img->w + (size_t)x] = rgb & 0xffffff;
}

/* Filled triangle, by testing each pixel centre against the edges. */
static void fill_tri(struct image *img, const int *p, int dx, int dy, uint32_t rgb)
{
    double ax = p[0] + dx, ay = p[1] + dy, bx = p[2] + dx, by = p[3] + dy, cx = p[4] + dx,
           cy = p[5] + dy;
    int x0 = (int)floor(fmin(ax, fmin(bx, cx))), x1 = (int)ceil(fmax(ax, fmax(bx, cx)));
    int y0 = (int)floor(fmin(ay, fmin(by, cy))), y1 = (int)ceil(fmax(ay, fmax(by, cy)));
    double area = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);
    if (area == 0)
        return;
    for (int y = y0 < 0 ? 0 : y0; y < y1 && y < img->h; y++) {
        for (int x = x0 < 0 ? 0 : x0; x < x1 && x < img->w; x++) {
            double px = x + 0.5, py = y + 0.5;
            double w0 = (bx - ax) * (py - ay) - (by - ay) * (px - ax);
            double w1 = (cx - bx) * (py - by) - (cy - by) * (px - bx);
            double w2 = (ax - cx) * (py - cy) - (ay - cy) * (px - cx);
            if ((area > 0 && w0 >= 0 && w1 >= 0 && w2 >= 0) ||
                (area < 0 && w0 <= 0 && w1 <= 0 && w2 <= 0))
                img->px[(size_t)y * (size_t)img->w + (size_t)x] = rgb & 0xffffff;
        }
    }
}

/* Text through the RGBA text drawer, clipped like the GPU path: glyphs
 * that would cross x + clip are left out. */
static void draw_text(struct image *img, struct font *f, const char *s, int x, int baseline,
                      int clip, uint32_t rgb)
{
    if (!f || !*s || clip <= 0)
        return;
    size_t n = text_fit(f, s, clip);
    if (!n)
        return;
    char *cut = strndup(s, n);
    if (!cut)
        return;
    /* text_draw_rgba writes R,G,B,A bytes; draw into a scratch copy of
     * the covered rows, then fold back. */
    int asc = font_ascent(f), desc = font_descent(f);
    int y0 = baseline - asc - 2, y1 = baseline + desc + 2;
    if (y0 < 0)
        y0 = 0;
    if (y1 > img->h)
        y1 = img->h;
    int rows = y1 - y0;
    if (rows <= 0) {
        free(cut);
        return;
    }
    uint8_t *buf = malloc((size_t)rows * (size_t)img->w * 4);
    if (!buf) {
        free(cut);
        return;
    }
    size_t n_px = (size_t)rows * (size_t)img->w, off = (size_t)y0 * (size_t)img->w;
    for (size_t i = 0; i < n_px; i++) {
        uint32_t c = img->px[off + i];
        uint8_t *o = buf + i * 4;
        o[0] = (uint8_t)(c >> 16);
        o[1] = (uint8_t)(c >> 8);
        o[2] = (uint8_t)c;
        o[3] = 255;
    }
    text_draw_rgba(buf, img->w * 4, img->w, rows, f, cut, x, baseline - y0, rgb);
    for (size_t i = 0; i < n_px; i++) {
        const uint8_t *o = buf + i * 4;
        img->px[off + i] = (uint32_t)o[0] << 16 | (uint32_t)o[1] << 8 | o[2];
    }
    free(buf);
    free(cut);
}

void raster_ops(struct image *img, const struct deco *d, struct font *f, int dx, int dy)
{
    for (size_t i = 0; i < d->n; i++) {
        const struct deco_op *op = &d->ops[i];
        switch (op->type) {
        case DOP_RECT:
            fill_rect(img, (struct rect){ op->r.x + dx, op->r.y + dy, op->r.w, op->r.h },
                      op->color);
            break;
        case DOP_TRI:
            fill_tri(img, op->pts, dx, dy, op->color);
            break;
        case DOP_TEXT:
            draw_text(img, f, deco_text(d, op), op->r.x + dx, op->r.y + dy, op->r.w,
                      op->color);
            break;
        }
    }
}

void raster_effects(struct image *img, const struct fx_params *p)
{
    if (!img->px)
        return;
    double cxm = img->w / 2.0, cym = img->h / 2.0;
    for (int y = 0; y < img->h; y++) {
        double row = 1.0;
        if (p->scan_dark > 0 && p->scan_period > 0) {
            double ph = fmod((double)y, (double)p->scan_period) / p->scan_period;
            row = 1.0 - p->scan_dark * (0.5 - 0.5 * cos(6.283185307 * ph));
        }
        for (int x = 0; x < img->w; x++) {
            double k = row;
            if (p->vignette > 0) {
                double ux = (x - cxm) / cxm, uy = (y - cym) / cym;
                double r = sqrt(ux * ux + uy * uy) * 0.70710678;
                double t = (r - 0.35) / 0.65;
                t = t < 0 ? 0 : t > 1 ? 1 : t;
                t = t * t * (3 - 2 * t);
                k *= 1.0 - p->vignette * t;
            }
            if (k >= 0.999)
                continue;
            uint32_t c = img->px[(size_t)y * (size_t)img->w + (size_t)x];
            uint32_t r = (uint32_t)(((c >> 16) & 0xff) * k), g = (uint32_t)(((c >> 8) & 0xff) * k),
                     b = (uint32_t)((c & 0xff) * k);
            img->px[(size_t)y * (size_t)img->w + (size_t)x] = r << 16 | g << 8 | b;
        }
    }
}
