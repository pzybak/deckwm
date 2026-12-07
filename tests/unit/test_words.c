#include "test.h"
#include "words.h"

static int split(const char *s, struct words *w)
{
    const char *err = NULL;
    return words_split(s, (size_t)-1, w, &err) ? w->n : -1;
}

TEST(splits_on_blanks)
{
    struct words w;
    CHECK_EQ_INT(split("  move   left\tnow ", &w), 3);
    CHECK_EQ_STR(w.v[0], "move");
    CHECK_EQ_STR(w.v[1], "left");
    CHECK_EQ_STR(w.v[2], "now");
    words_free(&w);
}

TEST(quotes_and_escapes)
{
    struct words w;
    CHECK_EQ_INT(split("name \"my node\" 'it''s' a\\ b \"q\\\"x\"", &w), 5);
    CHECK_EQ_STR(w.v[1], "my node");
    CHECK_EQ_STR(w.v[2], "its");
    CHECK_EQ_STR(w.v[3], "a b");
    CHECK_EQ_STR(w.v[4], "q\"x");
    words_free(&w);
}

TEST(rest_keeps_raw_text)
{
    struct words w;
    CHECK_EQ_INT(split("exec kitty -e \"nvim x\"", &w), 4);
    CHECK_EQ_STR(words_rest(&w, 1), "kitty -e \"nvim x\"");
    CHECK_EQ_STR(words_rest(&w, 9), "");
    words_free(&w);
}

TEST(unterminated_quote_fails)
{
    struct words w;
    CHECK_EQ_INT(split("name \"oops", &w), -1);
    words_free(&w);
    CHECK_EQ_INT(split("name 'oops", &w), -1);
    words_free(&w);
}

TEST(empty_input)
{
    struct words w;
    CHECK_EQ_INT(split("   ", &w), 0);
    words_free(&w);
}

TEST(separator_ignores_quotes)
{
    const char *s = "exec sh -c 'a; b'; reload";
    const char *sep = words_find_separator(s);
    CHECK_EQ_STR(sep, "; reload");
    s = "exec echo \"x\\\";y\"";
    CHECK(*words_find_separator(s) == '\0');
}

int main(void)
{
    RUN(splits_on_blanks);
    RUN(quotes_and_escapes);
    RUN(rest_keeps_raw_text);
    RUN(unterminated_quote_fails);
    RUN(empty_input);
    RUN(separator_ignores_quotes);
    return test_summary();
}
