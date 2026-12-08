/* ppm2png IN.ppm OUT.png [X Y W H]: convert deckwm screenshots for
 * sharing, optionally cropped (1:1 crops keep scanlines visible). */
#include <png.h>
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv)
{
    if (argc != 3 && argc != 7) {
        fputs("usage: ppm2png IN.ppm OUT.png [X Y W H]\n", stderr);
        return 2;
    }
    FILE *in = fopen(argv[1], "rb");
    int w, h, max;
    if (!in || fscanf(in, "P6 %d %d %d", &w, &h, &max) != 3) {
        fputs("ppm2png: bad input\n", stderr);
        return 1;
    }
    fgetc(in);
    size_t n = (size_t)w * (size_t)h * 3;
    unsigned char *px = malloc(n);
    if (!px || fread(px, 1, n, in) != n)
        return 1;
    fclose(in);
    int cx = 0, cy = 0, cw = w, ch = h;
    if (argc == 7) {
        cx = atoi(argv[3]);
        cy = atoi(argv[4]);
        cw = atoi(argv[5]);
        ch = atoi(argv[6]);
        if (cx < 0 || cy < 0 || cw <= 0 || ch <= 0 || cx + cw > w || cy + ch > h) {
            fputs("ppm2png: crop outside the image\n", stderr);
            return 1;
        }
    }
    FILE *out = fopen(argv[2], "wb");
    if (!out)
        return 1;
    png_structp p = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    png_infop info = png_create_info_struct(p);
    png_init_io(p, out);
    /* Smallest files: screenshots are kept in the repository. */
    png_set_compression_level(p, 9);
    png_set_filter(p, PNG_FILTER_TYPE_BASE, PNG_ALL_FILTERS);
    png_set_IHDR(p, info, (png_uint_32)cw, (png_uint_32)ch, 8, PNG_COLOR_TYPE_RGB,
                 PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
    png_write_info(p, info);
    for (int y = cy; y < cy + ch; y++)
        png_write_row(p, px + ((size_t)y * (size_t)w + (size_t)cx) * 3);
    png_write_end(p, NULL);
    png_destroy_write_struct(&p, &info);
    fclose(out);
    free(px);
    return 0;
}
