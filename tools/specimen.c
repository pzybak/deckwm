/* Render font specimens with deckwm's own text engine.
 *   specimen OUT.png PX FONT1.ttf "Label 1" [FONT2.ttf "Label 2" ...]
 * PX is the UI text size in pixels (20 px is about 9 pt on a 157 dpi
 * ThinkPad T490 panel). Each font gets a phosphor and a noir sample. */
#include "text.h"

#include <png.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void fill(uint8_t *buf, int stride, int x0, int y0, int w, int h, uint32_t rgb)
{
    for (int y = y0; y < y0 + h; y++)
        for (int x = x0; x < x0 + w; x++) {
            uint8_t *d = buf + (size_t)y * (size_t)stride + (size_t)x * 4;
            d[0] = (uint8_t)(rgb >> 16);
            d[1] = (uint8_t)(rgb >> 8);
            d[2] = (uint8_t)rgb;
            d[3] = 255;
        }
}

static int save_png(const char *path, uint8_t *buf, int w, int h)
{
    FILE *f = fopen(path, "wb");
    if (!f)
        return 1;
    png_structp p = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    png_infop info = png_create_info_struct(p);
    png_init_io(p, f);
    png_set_IHDR(p, info, (png_uint_32)w, (png_uint_32)h, 8, PNG_COLOR_TYPE_RGBA,
                 PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
    /* 157 dpi, so viewers that honor it show true size. */
    png_set_pHYs(p, info, 6181, 6181, PNG_RESOLUTION_METER);
    png_write_info(p, info);
    for (int y = 0; y < h; y++)
        png_write_row(p, buf + (size_t)y * (size_t)w * 4);
    png_write_end(p, NULL);
    png_destroy_write_struct(&p, &info);
    fclose(f);
    return 0;
}

#define SEP "\xe2\x96\x91"      /* ░ */
#define UP "\xe2\x96\xb2"       /* ▲ */
#define DOWN "\xe2\x96\xbc"     /* ▼ */

int main(int argc, char **argv)
{
    if (argc < 5 || (argc - 3) % 2) {
        fputs("usage: specimen OUT.png PX FONT LABEL [FONT LABEL...]\n", stderr);
        return 2;
    }
    double px = atof(argv[2]);
    int nfonts = (argc - 3) / 2;
    if (nfonts > 16)
        nfonts = 16;
    /* Each block holds a title and four sample lines in its own font. */
    int heights[16] = { 0 }, H = 64;
    for (int i = 0; i < nfonts; i++) {
        struct font *f = font_open_visual(argv[3 + i * 2], px);
        heights[i] = f ? (font_height(f) + 6) * 5 + 20 : 40;
        H += heights[i];
        font_close(f);
    }
    int W = 1500, half = W / 2;
    uint8_t *buf = calloc((size_t)W * (size_t)H, 4);
    fill(buf, W * 4, 0, 0, W, H, 0x000000);

    struct font *label = font_open(argv[3], px * 0.8);
    char head[200];
    snprintf(head, sizeof head, "deckwm font specimens :: %.0f px UI text "
             "(= 9 pt on a 157 dpi T490 panel; view at 100%% on the laptop)", px);
    if (label)
        text_draw_rgba(buf, W * 4, W, H, label, head, 16, 36, 0x888888);

    int y0 = 64;
    for (int i = 0; i < nfonts; i++) {
        const char *path = argv[3 + i * 2], *name = argv[4 + i * 2];
        int block = heights[i];
        fill(buf, W * 4, 0, y0, half - 4, block - 8, 0x010803);
        fill(buf, W * 4, half + 4, y0, W - half - 4, block - 8, 0x06080d);
        struct font *f = font_open_visual(path, px);
        if (!f) {
            y0 += block;
            continue;
        }
        int lh = font_height(f) + 6, asc = font_ascent(f);
        int base = y0 + 8 + asc;
        char title[160];
        snprintf(title, sizeof title, "%c  %s", 'A' + i, name);
        if (label)
            text_draw_rgba(buf, W * 4, half - 12, H, label, title, 16, base, 0xdddddd);
        base += lh;

        /* Left: phosphor. The clip width (half - 12) keeps long lines
         * inside their half, like a real bar would truncate them. */
        int cw = half - 12;
        int tagw = text_width(f, " 02 ");
        fill(buf, W * 4, 16, base - asc - 2, tagw, lh - 2, 0x33ff66);
        text_draw_rgba(buf, W * 4, cw, H, f, " 02 ", 16, base, 0x010803);
        text_draw_rgba(buf, W * 4, cw, H, f, "kitty :: ~/src/deckwm   PID 4471 " SEP " CPU 3.2%",
                       16 + tagw + 8, base, 0x33ff66);
        base += lh;
        text_draw_rgba(buf, W * 4, cw, H, f,
                       "NODE 4,3 :: comms " SEP " wlan0 -61dBm " UP "12k " DOWN "340k " SEP
                       " BAT 74% " DOWN "3h12 " SEP " 14:32:07", 16, base, 0x33ff66);
        base += lh;
        text_draw_rgba(buf, W * 4, cw, H, f, "0O 1lI| {}[]() ~/.config $ make -j8  120\xc3\x97" "34",
                       16, base, 0x1c8a3a);
        base += lh;
        text_draw_rgba(buf, W * 4, cw, H, f,
                       "firefox :: na\xc3\xafve caf\xc3\xa9 \xe2\x80\x94 \xe6\x9d\xb1\xe4\xba\xac",
                       16, base, 0x1c8a3a);

        /* Right: sprawl noir. */
        int nx = half + 20, nb = y0 + 8 + asc + lh;
        fill(buf, W * 4, nx - 6, nb - asc - 2, W - nx - 10, lh - 2, 0x8fe3ff);
        text_draw_rgba(buf, W * 4, W - 16, H, f,
                       "01 // KITTY // ~/src/deckwm   " UP " 0.0k " DOWN " 0.2k // 4471",
                       nx, nb, 0x06080d);
        nb += lh;
        text_draw_rgba(buf, W * 4, W - 16, H, f,
                       "CPU 08 // MEM 41 // WLAN -61dBm // BAT 74% 3h12", nx, nb, 0x5f8aa0);
        nb += lh;
        text_draw_rgba(buf, W * 4, W - 16, H, f, "$ ./deckwm --check-config", nx, nb, 0xb9eaff);
        nb += lh;
        text_draw_rgba(buf, W * 4, W - 16, H, f, "config ok // 8x6 grid // 61 binds",
                       nx, nb, 0xb9eaff);
        font_close(f);
        y0 += block;
    }
    font_close(label);
    int rc = save_png(argv[1], buf, W, H);
    free(buf);
    return rc;
}
