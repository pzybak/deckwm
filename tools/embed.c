/* Build helper: embed a file as a NUL-terminated C string.
 *   embed SYMBOL INPUT OUTPUT.c
 */
#include <stdio.h>

int main(int argc, char **argv)
{
    if (argc != 4) {
        fputs("usage: embed SYMBOL INPUT OUTPUT\n", stderr);
        return 2;
    }
    FILE *in = fopen(argv[2], "rb");
    FILE *out = fopen(argv[3], "w");
    if (!in || !out) {
        perror("embed");
        return 1;
    }
    fprintf(out, "/* Generated from %s. Do not edit. */\n", argv[2]);
    fprintf(out, "const char %s[] = {\n", argv[1]);
    int c, col = 0;
    while ((c = fgetc(in)) != EOF) {
        fprintf(out, "%d,", c);
        if (++col == 24) {
            fputc('\n', out);
            col = 0;
        }
    }
    fputs("0\n};\n", out);
    fclose(in);
    return fclose(out) ? 1 : 0;
}
