#include "json.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------- parser ---------- */

#define MAX_DEPTH 128

struct parser {
    const char *s, *end;
    const char *err;
    const char *err_at;
    int depth;
};

static void perr(struct parser *p, const char *msg)
{
    if (!p->err) {
        p->err = msg;
        p->err_at = p->s;
    }
}

static void skip_ws(struct parser *p)
{
    while (p->s < p->end &&
           (*p->s == ' ' || *p->s == '\t' || *p->s == '\n' || *p->s == '\r'))
        p->s++;
}

static bool lit(struct parser *p, const char *word)
{
    size_t n = strlen(word);
    if ((size_t)(p->end - p->s) >= n && !memcmp(p->s, word, n)) {
        p->s += n;
        return true;
    }
    return false;
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool read_hex4(struct parser *p, uint32_t *out)
{
    if (p->end - p->s < 4)
        return false;
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) {
        int h = hexval(p->s[i]);
        if (h < 0)
            return false;
        v = v << 4 | (uint32_t)h;
    }
    p->s += 4;
    *out = v;
    return true;
}

static void put_utf8(struct buf *b, uint32_t cp)
{
    char o[4];
    size_t n;
    if (cp < 0x80) { o[0] = (char)cp; n = 1; }
    else if (cp < 0x800) {
        o[0] = (char)(0xC0 | cp >> 6); o[1] = (char)(0x80 | (cp & 0x3F)); n = 2;
    } else if (cp < 0x10000) {
        o[0] = (char)(0xE0 | cp >> 12); o[1] = (char)(0x80 | (cp >> 6 & 0x3F));
        o[2] = (char)(0x80 | (cp & 0x3F)); n = 3;
    } else {
        o[0] = (char)(0xF0 | cp >> 18); o[1] = (char)(0x80 | (cp >> 12 & 0x3F));
        o[2] = (char)(0x80 | (cp >> 6 & 0x3F)); o[3] = (char)(0x80 | (cp & 0x3F)); n = 4;
    }
    buf_append(b, o, n);
}

static char *parse_string(struct parser *p)
{
    if (p->s >= p->end || *p->s != '"') {
        perr(p, "expected string");
        return NULL;
    }
    p->s++;
    struct buf b = BUF_INIT;
    while (p->s < p->end && *p->s != '"') {
        unsigned char c = (unsigned char)*p->s;
        if (c < 0x20) {
            perr(p, "control character in string");
            goto fail;
        }
        if (c != '\\') {
            buf_putc(&b, (char)c);
            p->s++;
            continue;
        }
        p->s++;
        if (p->s >= p->end)
            break;
        char e = *p->s++;
        switch (e) {
        case '"': buf_putc(&b, '"'); break;
        case '\\': buf_putc(&b, '\\'); break;
        case '/': buf_putc(&b, '/'); break;
        case 'b': buf_putc(&b, '\b'); break;
        case 'f': buf_putc(&b, '\f'); break;
        case 'n': buf_putc(&b, '\n'); break;
        case 'r': buf_putc(&b, '\r'); break;
        case 't': buf_putc(&b, '\t'); break;
        case 'u': {
            uint32_t cp;
            if (!read_hex4(p, &cp)) {
                perr(p, "bad \\u escape");
                goto fail;
            }
            if (cp >= 0xD800 && cp < 0xDC00) {
                uint32_t lo;
                if (lit(p, "\\u") && read_hex4(p, &lo) && lo >= 0xDC00 && lo < 0xE000)
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                else
                    cp = 0xFFFD;
            } else if (cp >= 0xDC00 && cp < 0xE000) {
                cp = 0xFFFD;
            }
            put_utf8(&b, cp);
            break;
        }
        default:
            perr(p, "bad escape");
            goto fail;
        }
    }
    if (p->s >= p->end) {
        perr(p, "unterminated string");
        goto fail;
    }
    p->s++;
    char *out = buf_steal(&b);
    if (!out)
        perr(p, "out of memory");
    return out;
fail:
    buf_free(&b);
    return NULL;
}

static struct json *parse_value(struct parser *p);

static bool push_item(struct json *j, struct json *item, char *key)
{
    struct json **items = realloc(j->items, (j->len + 1) * sizeof *items);
    if (!items)
        return false;
    j->items = items;
    if (j->type == JSON_OBJECT) {
        char **keys = realloc(j->keys, (j->len + 1) * sizeof *keys);
        if (!keys)
            return false;
        j->keys = keys;
        j->keys[j->len] = key;
    }
    j->items[j->len++] = item;
    return true;
}

static struct json *parse_container(struct parser *p, bool object)
{
    if (++p->depth > MAX_DEPTH) {
        perr(p, "nesting too deep");
        return NULL;
    }
    struct json *j = calloc(1, sizeof *j);
    if (!j) {
        perr(p, "out of memory");
        return NULL;
    }
    j->type = object ? JSON_OBJECT : JSON_ARRAY;
    char close = object ? '}' : ']';
    p->s++;
    skip_ws(p);
    if (p->s < p->end && *p->s == close) {
        p->s++;
        p->depth--;
        return j;
    }
    for (;;) {
        char *key = NULL;
        skip_ws(p);
        if (object) {
            key = parse_string(p);
            if (!key)
                goto fail;
            skip_ws(p);
            if (p->s >= p->end || *p->s != ':') {
                free(key);
                perr(p, "expected ':'");
                goto fail;
            }
            p->s++;
        }
        struct json *v = parse_value(p);
        if (!v) {
            free(key);
            goto fail;
        }
        if (!push_item(j, v, key)) {
            free(key);
            json_free(v);
            perr(p, "out of memory");
            goto fail;
        }
        skip_ws(p);
        if (p->s < p->end && *p->s == ',') {
            p->s++;
            continue;
        }
        if (p->s < p->end && *p->s == close) {
            p->s++;
            break;
        }
        perr(p, object ? "expected ',' or '}'" : "expected ',' or ']'");
        goto fail;
    }
    p->depth--;
    return j;
fail:
    json_free(j);
    return NULL;
}

static struct json *parse_number(struct parser *p)
{
    const char *start = p->s;
    if (p->s < p->end && *p->s == '-')
        p->s++;
    if (p->s >= p->end || !(*p->s >= '0' && *p->s <= '9')) {
        perr(p, "bad number");
        return NULL;
    }
    while (p->s < p->end && ((*p->s >= '0' && *p->s <= '9') || *p->s == '.' ||
                             *p->s == 'e' || *p->s == 'E' || *p->s == '+' || *p->s == '-'))
        p->s++;
    char tmp[64];
    size_t n = (size_t)(p->s - start);
    if (n >= sizeof tmp) {
        perr(p, "number too long");
        return NULL;
    }
    memcpy(tmp, start, n);
    tmp[n] = '\0';
    char *endp;
    double v = strtod(tmp, &endp);
    if (*endp) {
        perr(p, "bad number");
        return NULL;
    }
    struct json *j = calloc(1, sizeof *j);
    if (!j) {
        perr(p, "out of memory");
        return NULL;
    }
    j->type = JSON_NUMBER;
    j->number = v;
    return j;
}

static struct json *parse_value(struct parser *p)
{
    skip_ws(p);
    if (p->s >= p->end) {
        perr(p, "unexpected end of input");
        return NULL;
    }
    char c = *p->s;
    if (c == '{' || c == '[')
        return parse_container(p, c == '{');
    if (c == '"') {
        char *s = parse_string(p);
        if (!s)
            return NULL;
        struct json *j = calloc(1, sizeof *j);
        if (!j) {
            free(s);
            perr(p, "out of memory");
            return NULL;
        }
        j->type = JSON_STRING;
        j->string = s;
        return j;
    }
    if (c == '-' || (c >= '0' && c <= '9'))
        return parse_number(p);
    struct json *j = NULL;
    if (lit(p, "true") || lit(p, "false") || lit(p, "null")) {
        j = calloc(1, sizeof *j);
        if (!j) {
            perr(p, "out of memory");
            return NULL;
        }
        char last = p->s[-1];
        j->type = last == 'l' ? JSON_NULL : JSON_BOOL;
        j->boolean = last == 'e' && p->s[-2] == 'u';
        return j;
    }
    perr(p, "unexpected character");
    return NULL;
}

struct json *json_parse(const char *text, size_t len, const char **err, size_t *err_off)
{
    struct parser p = { .s = text, .end = text + len };
    struct json *j = parse_value(&p);
    if (j) {
        skip_ws(&p);
        if (p.s != p.end) {
            perr(&p, "trailing characters");
            json_free(j);
            j = NULL;
        }
    }
    if (!j) {
        if (err)
            *err = p.err ? p.err : "parse error";
        if (err_off)
            *err_off = (size_t)((p.err_at ? p.err_at : p.s) - text);
    }
    return j;
}

void json_free(struct json *j)
{
    if (!j)
        return;
    for (size_t i = 0; i < j->len; i++) {
        json_free(j->items[i]);
        if (j->keys)
            free(j->keys[i]);
    }
    free(j->items);
    free(j->keys);
    free(j->string);
    free(j);
}

const struct json *json_get(const struct json *j, const char *key)
{
    if (!j || j->type != JSON_OBJECT)
        return NULL;
    for (size_t i = 0; i < j->len; i++)
        if (!strcmp(j->keys[i], key))
            return j->items[i];
    return NULL;
}

const struct json *json_at(const struct json *j, size_t i)
{
    if (!j || (j->type != JSON_ARRAY && j->type != JSON_OBJECT) || i >= j->len)
        return NULL;
    return j->items[i];
}

const struct json *json_path(const struct json *j, const char *path)
{
    char part[128];
    while (j && *path) {
        size_t n = strcspn(path, ".");
        if (n >= sizeof part)
            return NULL;
        memcpy(part, path, n);
        part[n] = '\0';
        path += n;
        if (*path == '.')
            path++;
        char *endp;
        unsigned long idx = strtoul(part, &endp, 10);
        if (j->type == JSON_ARRAY && *part && !*endp)
            j = json_at(j, idx);
        else
            j = json_get(j, part);
    }
    return j;
}

const char *json_str(const struct json *j, const char *def)
{
    return j && j->type == JSON_STRING ? j->string : def;
}

double json_num(const struct json *j, double def)
{
    return j && j->type == JSON_NUMBER ? j->number : def;
}

int64_t json_int(const struct json *j, int64_t def)
{
    return j && j->type == JSON_NUMBER ? (int64_t)j->number : def;
}

bool json_bool(const struct json *j, bool def)
{
    return j && j->type == JSON_BOOL ? j->boolean : def;
}

/* ---------- writer ---------- */

void json_escape(struct buf *out, const char *s, size_t len)
{
    buf_putc(out, '"');
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        switch (c) {
        case '"': buf_puts(out, "\\\""); break;
        case '\\': buf_puts(out, "\\\\"); break;
        case '\n': buf_puts(out, "\\n"); break;
        case '\r': buf_puts(out, "\\r"); break;
        case '\t': buf_puts(out, "\\t"); break;
        case '\b': buf_puts(out, "\\b"); break;
        case '\f': buf_puts(out, "\\f"); break;
        default:
            if (c < 0x20)
                buf_printf(out, "\\u%04x", c);
            else
                buf_putc(out, (char)c);
        }
    }
    buf_putc(out, '"');
}

static void fmt_number(struct buf *out, double v)
{
    if (!isfinite(v)) {
        buf_puts(out, "null");
    } else if (fabs(v) < 9e15 && v == (double)(int64_t)v) {
        /* The range check comes first: casting a double outside int64_t's
         * range is undefined behaviour. */
        buf_printf(out, "%lld", (long long)v);
    } else {
        buf_printf(out, "%.17g", v);
    }
}

void json_dump(struct buf *out, const struct json *j)
{
    if (!j) {
        buf_puts(out, "null");
        return;
    }
    switch (j->type) {
    case JSON_NULL: buf_puts(out, "null"); break;
    case JSON_BOOL: buf_puts(out, j->boolean ? "true" : "false"); break;
    case JSON_NUMBER: fmt_number(out, j->number); break;
    case JSON_STRING: json_escape(out, j->string, strlen(j->string)); break;
    case JSON_ARRAY:
    case JSON_OBJECT:
        buf_putc(out, j->type == JSON_ARRAY ? '[' : '{');
        for (size_t i = 0; i < j->len; i++) {
            if (i)
                buf_putc(out, ',');
            if (j->type == JSON_OBJECT) {
                json_escape(out, j->keys[i], strlen(j->keys[i]));
                buf_putc(out, ':');
            }
            json_dump(out, j->items[i]);
        }
        buf_putc(out, j->type == JSON_ARRAY ? ']' : '}');
        break;
    }
}

void jw_init(struct json_writer *w, struct buf *out)
{
    memset(w, 0, sizeof *w);
    w->out = out;
}

static void pre_value(struct json_writer *w)
{
    if (w->after_key) {
        w->after_key = false;
        return;
    }
    if (w->need_comma[w->depth])
        buf_putc(w->out, ',');
    w->need_comma[w->depth] = true;
}

static void jw_open(struct json_writer *w, char c)
{
    pre_value(w);
    buf_putc(w->out, c);
    if (w->depth < JSON_WRITER_DEPTH - 1)
        w->depth++;
    w->need_comma[w->depth] = false;
}

static void jw_close(struct json_writer *w, char c)
{
    buf_putc(w->out, c);
    if (w->depth > 0)
        w->depth--;
}

void jw_obj_begin(struct json_writer *w) { jw_open(w, '{'); }
void jw_obj_end(struct json_writer *w) { jw_close(w, '}'); }
void jw_arr_begin(struct json_writer *w) { jw_open(w, '['); }
void jw_arr_end(struct json_writer *w) { jw_close(w, ']'); }

void jw_key(struct json_writer *w, const char *key)
{
    pre_value(w);
    json_escape(w->out, key, strlen(key));
    buf_putc(w->out, ':');
    w->after_key = true;
}

void jw_strn(struct json_writer *w, const char *s, size_t len)
{
    pre_value(w);
    if (s)
        json_escape(w->out, s, len);
    else
        buf_puts(w->out, "null");
}

void jw_str(struct json_writer *w, const char *s)
{
    jw_strn(w, s, s ? strlen(s) : 0);
}

void jw_int(struct json_writer *w, int64_t v)
{
    pre_value(w);
    buf_printf(w->out, "%lld", (long long)v);
}

void jw_num(struct json_writer *w, double v)
{
    pre_value(w);
    fmt_number(w->out, v);
}

void jw_bool(struct json_writer *w, bool v)
{
    pre_value(w);
    buf_puts(w->out, v ? "true" : "false");
}

void jw_null(struct json_writer *w)
{
    pre_value(w);
    buf_puts(w->out, "null");
}
