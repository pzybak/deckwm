/* ppm2png IN.ppm OUT.png: convert deckwm screenshots for sharing. */
#include <png.h>
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv)
{
    if (argc != 3) {
        fputs("usage: ppm2png IN.ppm OUT.png\n", stderr);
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
    FILE *out = fopen(argv[2], "wb");
    if (!out)
        return 1;
    png_structp p = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    png_infop info = png_create_info_struct(p);
    png_init_io(p, out);
    png_set_IHDR(p, info, (png_uint_32)w, (png_uint_32)h, 8, PNG_COLOR_TYPE_RGB,
                 PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
    png_write_info(p, info);
    for (int y = 0; y < h; y++)
        png_write_row(p, px + (size_t)y * (size_t)w * 3);
    png_write_end(p, NULL);
    png_destroy_write_struct(&p, &info);
    fclose(out);
    free(px);
    return 0;
}
