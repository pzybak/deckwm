#include "test.h"
#include "text.h"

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

int main(void)
{
    f = font_open("monospace", 20);
    RUN(opens_monospace);
    if (f) {
        RUN(monospace_widths_add_up);
        RUN(fit_truncates_on_glyph_boundaries);
        RUN(draws_pixels);
    }
    font_close(f);
    return test_summary();
}
