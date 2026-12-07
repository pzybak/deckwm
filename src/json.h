/* Small JSON reader (DOM) and streaming writer. */
#ifndef DECKWM_JSON_H
#define DECKWM_JSON_H

#include "buf.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum json_type {
    JSON_NULL, JSON_BOOL, JSON_NUMBER, JSON_STRING, JSON_ARRAY, JSON_OBJECT,
};

struct json {
    enum json_type type;
    bool boolean;
    double number;
    char *string;               /* JSON_STRING */
    size_t len;                 /* number of items or members */
    struct json **items;        /* JSON_ARRAY values, JSON_OBJECT values */
    char **keys;                /* JSON_OBJECT keys, parallel to items */
};

/* Parse a complete JSON document. On error returns NULL and, if err is
 * non-NULL, stores a static message and the byte offset. */
struct json *json_parse(const char *text, size_t len, const char **err, size_t *err_off);
void json_free(struct json *j);

/* Object member lookup; NULL if j is not an object or has no such key. */
const struct json *json_get(const struct json *j, const char *key);
/* Array element; NULL if out of range. */
const struct json *json_at(const struct json *j, size_t i);
/* Walk a dotted path such as "nodes.0.name". Numeric parts index arrays. */
const struct json *json_path(const struct json *j, const char *path);

/* Typed accessors with defaults. */
const char *json_str(const struct json *j, const char *def);
double json_num(const struct json *j, double def);
int64_t json_int(const struct json *j, int64_t def);
bool json_bool(const struct json *j, bool def);

/* Serialize a parsed value back to compact JSON. */
void json_dump(struct buf *out, const struct json *j);

/* Streaming writer. Commas are inserted automatically. */
#define JSON_WRITER_DEPTH 32
struct json_writer {
    struct buf *out;
    int depth;
    bool need_comma[JSON_WRITER_DEPTH];
    bool after_key;
};

void jw_init(struct json_writer *w, struct buf *out);
void jw_obj_begin(struct json_writer *w);
void jw_obj_end(struct json_writer *w);
void jw_arr_begin(struct json_writer *w);
void jw_arr_end(struct json_writer *w);
void jw_key(struct json_writer *w, const char *key);
void jw_str(struct json_writer *w, const char *s);
void jw_strn(struct json_writer *w, const char *s, size_t len);
void jw_int(struct json_writer *w, int64_t v);
void jw_num(struct json_writer *w, double v);
void jw_bool(struct json_writer *w, bool v);
void jw_null(struct json_writer *w);

/* Escape s as a JSON string literal (with quotes) into out. */
void json_escape(struct buf *out, const char *s, size_t len);

#endif
