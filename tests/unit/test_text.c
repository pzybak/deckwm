#include "test.h"
#include "text.h"

#include <stdio.h>
#include <stdlib.h>

static struct font *f;

TEST(opens_monospace)
{
    CHECK(f != NULL);
    CHECK(font_height(f) > 10);
    CHECK(font_ascent(f) > 0);
}

TEST(monospace_widths_add_up)
{
    int one = text_width(f, "M");
    CHECK(one > 0);
    CHECK_EQ_INT(text_width(f, "MMMMMMMMMM"), one * 10);
    CHECK_EQ_INT(text_width(f, ""), 0);
}

TEST(fit_truncates_on_glyph_boundaries)
{
    int one = text_width(f, "a");
    const char *s = "abcdefghij";
    CHECK_EQ_INT(text_fit(f, s, one * 4), 4);
    CHECK_EQ_INT(text_fit(f, s, one * 4 + one / 2), 4);
    CHECK_EQ_INT(text_fit(f, s, 100000), 10);
    /* Multi-byte characters are never split. */
    size_t n = text_fit(f, "\xc3\xa9\xc3\xa9\xc3\xa9", one * 2);
    CHECK(n == 4);
}

TEST(visual_size_matches_bundled_fonts)
{
    const char *dir = getenv("DECKWM_FONT_DIR");
    CHECK(dir != NULL);
    if (!dir)
        return;
    char a[512], b[512];
    snprintf(a, sizeof a, "%s/VT323-Regular.ttf", dir);
    snprintf(b, sizeof b, "%s/ShareTechMono-Regular.ttf", dir);
    struct font *vt = font_open_visual(a, 20), *st = font_open_visual(b, 20);
    CHECK(vt && st);
    if (vt && st) {
        CHECK_EQ_STR(font_family(vt), "VT323");
        CHECK_EQ_STR(font_family(st), "Share Tech Mono");
        /* Same visible letter height (14 px for 20 px text), within 1 px. */
        CHECK(abs(font_cap_height(vt) - 14) <= 1);
        CHECK(abs(font_cap_height(st) - 14) <= 1);
    }
    font_close(vt);
    font_close(st);
    /* By name, once the bundled directory is registered. */
    text_add_font_dir(dir);
    struct font *byname = font_open_visual("VT323", 20);
    CHECK(byname && !strcmp(font_family(byname), "VT323"));
    font_close(byname);
}

TEST(points_to_pixels)
{
    /* 9 pt on the 157 dpi T490 panel is about 20 px. */
    CHECK(text_pt_to_px(9, 157) > 19.5 && text_pt_to_px(9, 157) < 20.0);
    CHECK(text_pt_to_px(9, 96) == 12.0);
}

TEST(draws_pixels)
{
    int w = 200, h = 40;
    uint8_t *buf = calloc((size_t)w * h, 4);
    int end = text_draw_rgba(buf, w * 4, w, h, f, "deck", 2, 28, 0x33ff66);
    CHECK(end > 2);
    int lit = 0;
    for (int i = 0; i < w * h; i++)
        if (buf[i * 4 + 1] > 128)
            lit++;
    CHECK(lit > 20);
    free(buf);
}

/* Mappings of a file in this process. */
static int maps_of(const char *path)
{
    FILE *m = fopen("/proc/self/maps", "r");
    char line[1024];
    int n = 0;
    while (m && fgets(line, sizeof line, m))
        if (strstr(line, path))
            n++;
    if (m)
        fclose(m);
    return n;
}

TEST(closing_frees_the_face)
{
    /* Every reload reopens the fonts; a closed font must give its face
     * (and the file mapping) back even while other fonts stay open. */
    const char *dir = getenv("DECKWM_FONT_DIR");
    if (!dir)
        return;
    char path[1024];
    snprintf(path, sizeof path, "%s/VT323-Regular.ttf", dir);
    for (int i = 0; i < 50; i++) {
        struct font *g = font_open(path, 20 + i % 5);
        CHECK(g != NULL);
        font_close(g);
    }
    CHECK(maps_of("VT323-Regular.ttf") == 0);
}

int main(void)
{
    f = font_open("monospace", 20);
    RUN(opens_monospace);
    if (f) {
        RUN(monospace_widths_add_up);
        RUN(fit_truncates_on_glyph_boundaries);
        RUN(draws_pixels);
    }
    RUN(visual_size_matches_bundled_fonts);
    RUN(points_to_pixels);
    if (f)
        RUN(closing_frees_the_face);
    font_close(f);
    return test_summary();
}
