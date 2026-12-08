#include "json.h"
#include "test.h"

#include <stdlib.h>

static struct json *parse(const char *s)
{
    return json_parse(s, strlen(s), NULL, NULL);
}

TEST(parses_scalars)
{
    struct json *j = parse(" { \"a\": 1, \"b\": -2.5e1, \"c\": true, \"d\": false, \"e\": null } ");
    CHECK(j != NULL);
    CHECK_EQ_INT(json_int(json_get(j, "a"), 0), 1);
    CHECK(json_num(json_get(j, "b"), 0) == -25.0);
    CHECK(json_bool(json_get(j, "c"), false) == true);
    CHECK(json_bool(json_get(j, "d"), true) == false);
    CHECK(json_get(j, "e") && json_get(j, "e")->type == JSON_NULL);
    CHECK(json_get(j, "missing") == NULL);
    json_free(j);
}

TEST(parses_nested_and_paths)
{
    struct json *j = parse("{\"nodes\":[{\"name\":\"dev\"},{\"name\":\"comms\",\"xy\":[3,2]}]}");
    CHECK(j != NULL);
    CHECK_EQ_STR(json_str(json_path(j, "nodes.1.name"), NULL), "comms");
    CHECK_EQ_INT(json_int(json_path(j, "nodes.1.xy.0"), -1), 3);
    CHECK(json_path(j, "nodes.5.name") == NULL);
    CHECK_EQ_INT(json_path(j, "nodes")->len, 2);
    json_free(j);
}

TEST(string_escapes)
{
    struct json *j = parse("[\"a\\\"b\\\\c\\n\\u00e9\\ud83d\\ude00\"]");
    CHECK(j != NULL);
    CHECK_EQ_STR(json_str(json_at(j, 0), NULL), "a\"b\\c\n\xc3\xa9\xf0\x9f\x98\x80");
    json_free(j);
}

TEST(rejects_bad_input)
{
    const char *bad[] = { "", "{", "[1,]", "{\"a\" 1}", "tru", "[1] x", "\"abc",
                          "{\"a\":01x}", "[\"\x01\"]" };
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
        const char *err = NULL;
        size_t off = 99;
        struct json *j = json_parse(bad[i], strlen(bad[i]), &err, &off);
        CHECK(j == NULL);
        CHECK(err != NULL);
        json_free(j);
    }
}

TEST(rejects_deep_nesting)
{
    char s[600];
    memset(s, '[', 300);
    memset(s + 300, ']', 300);
    CHECK(json_parse(s, 600, NULL, NULL) == NULL);
}

TEST(writer_roundtrip)
{
    struct buf b = BUF_INIT;
    struct json_writer w;
    jw_init(&w, &b);
    jw_obj_begin(&w);
    jw_key(&w, "s"); jw_str(&w, "q\"\n\x01");
    jw_key(&w, "n"); jw_int(&w, -7);
    jw_key(&w, "f"); jw_num(&w, 0.5);
    jw_key(&w, "a");
    jw_arr_begin(&w);
    jw_bool(&w, true);
    jw_null(&w);
    jw_obj_begin(&w);
    jw_obj_end(&w);
    jw_arr_end(&w);
    jw_obj_end(&w);
    CHECK_EQ_STR(b.data, "{\"s\":\"q\\\"\\n\\u0001\",\"n\":-7,\"f\":0.5,\"a\":[true,null,{}]}");

    struct json *j = json_parse(b.data, b.len, NULL, NULL);
    CHECK(j != NULL);
    struct buf b2 = BUF_INIT;
    json_dump(&b2, j);
    CHECK_EQ_STR(b2.data, b.data);
    json_free(j);
    buf_free(&b);
    buf_free(&b2);
}

/* Issue #18: numbers outside int64_t's range used to be cast before the
 * range check (undefined behaviour, caught by UBSan in the asan build). */
TEST(dumps_huge_numbers)
{
    const char *in = "[1e19,-1e19,42,9e15]";
    struct json *j = json_parse(in, strlen(in), NULL, NULL);
    CHECK(j != NULL);
    struct buf b = BUF_INIT;
    json_dump(&b, j);
    CHECK_EQ_STR(b.data, "[1e+19,-1e+19,42,9000000000000000]");
    json_free(j);
    buf_free(&b);
}

int main(void)
{
    RUN(parses_scalars);
    RUN(parses_nested_and_paths);
    RUN(string_escapes);
    RUN(rejects_bad_input);
    RUN(rejects_deep_nesting);
    RUN(writer_roundtrip);
    RUN(dumps_huge_numbers);
    return test_summary();
}
