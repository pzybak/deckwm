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

TEST(shape_cache_gives_the_same_result)
{
    /* Same string twice: the cached copy. */
    const struct shaped *a = text_shape_cached(f, "cached title", 12);
    const struct shaped *b = text_shape_cached(f, "cached title", 12);
    CHECK(a == b);
    /* A prefix is its own key (len counts, not the NUL). */
    CHECK_EQ_INT(text_shape_cached(f, "cached title", 6)->width, text_width(f, "cached"));
    /* Many more strings than the cache holds: evicted ones come back the
     * same when shaped again. */
    struct shaped first = text_shape(f, "evicted 0", 9);
    char s[32];
    for (int i = 1; i < 2000; i++) {
        snprintf(s, sizeof s, "evicted %d", i);
        CHECK(text_width(f, s) > 0);
    }
    const struct shaped *again = text_shape_cached(f, "evicted 0", 9);
    CHECK_EQ_INT(again->width, first.width);
    CHECK_EQ_INT((int)again->n, (int)first.n);
    for (size_t i = 0; i < first.n && i < again->n; i++) {
        CHECK_EQ_INT(again->glyphs[i].x, first.glyphs[i].x);
        CHECK(again->glyphs[i].g == first.glyphs[i].g);
    }
    shaped_free(&first);
}

TEST(glyphs_stay_put_as_the_cache_grows)
{
    /* Shaped text points at cached glyphs; growing the glyph table must
     * not move them (ASan catches a stale pointer here). */
    struct shaped s = text_shape(f, "Mg", 2);
    CHECK_EQ_INT((int)s.n, 2);
    int w0 = s.n ? (s.glyphs[0].g ? s.glyphs[0].g->w : -1) : -1;
    char buf[8];
    for (uint32_t cp = 0x400; cp < 0x4ff; cp++) {    /* Cyrillic: new glyphs */
        buf[0] = (char)(0xC0 | (cp >> 6));
        buf[1] = (char)(0x80 | (cp & 0x3f));
        buf[2] = 0;
        text_width(f, buf);
    }
    for (uint32_t cp = 0x100; cp < 0x17f; cp++) {    /* Latin Extended-A */
        buf[0] = (char)(0xC0 | (cp >> 6));
        buf[1] = (char)(0x80 | (cp & 0x3f));
        buf[2] = 0;
        text_width(f, buf);
    }
    if (s.n && s.glyphs[0].g)
        CHECK_EQ_INT(s.glyphs[0].g->w, w0);
    shaped_free(&s);
}

int main(void)
{
    f = font_open("monospace", 20);
    RUN(opens_monospace);
    if (f) {
        RUN(monospace_widths_add_up);
        RUN(fit_truncates_on_glyph_boundaries);
        RUN(draws_pixels);
        RUN(shape_cache_gives_the_same_result);
        RUN(glyphs_stay_put_as_the_cache_grows);
    }
    RUN(visual_size_matches_bundled_fonts);
    RUN(points_to_pixels);
    if (f)
        RUN(closing_frees_the_face);
    font_close(f);
    return test_summary();
}
