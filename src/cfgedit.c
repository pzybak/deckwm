#include "cfgedit.h"
#include "buf.h"

#include <stdlib.h>
#include <string.h>

#define ADDED "# Added by deckwm-setup"

static bool blank(char c)
{
    return c == ' ' || c == '\t';
}

/* If the line (len bytes) starts with key's words, return where the value
 * begins (after the blanks), else NULL. Comments never match. */
static const char *match(const char *line, size_t len, const char *key)
{
    const char *s = line, *end = line + len;
    while (s < end && blank(*s))
        s++;
    if (s == end || *s == '#')
        return NULL;
    const char *k = key;
    while (*k) {
        /* One word of the key against one word of the line. */
        while (*k && blank(*k))
            k++;
        size_t kl = strcspn(k, " \t");
        if (!kl)
            break;
        size_t wl = 0;
        while (s + wl < end && !blank(s[wl]))
            wl++;
        if (wl != kl || strncmp(s, k, kl))
            return NULL;
        s += wl;
        k += kl;
        if (s < end && !blank(*s) && *k)
            return NULL;
        while (s < end && blank(*s))
            s++;
    }
    /* The key must end at a word boundary of the line. */
    if (s > line && s < end && !blank(s[-1]))
        return NULL;
    return s;
}

struct line {
    const char *s;
    size_t len;
};

static size_t split(const char *text, struct line **out)
{
    size_t n = 0, cap = 0;
    struct line *v = NULL;
    const char *s = text;
    while (*s) {
        const char *nl = strchr(s, '\n');
        size_t len = nl ? (size_t)(nl - s) : strlen(s);
        if (n == cap) {
            cap = cap ? cap * 2 : 64;
            struct line *nv = realloc(v, cap * sizeof *nv);
            if (!nv)
                break;
            v = nv;
        }
        v[n++] = (struct line){ s, len };
        s += len;
        if (*s == '\n')
            s++;
    }
    *out = v;
    return n;
}

static long last_match(const struct line *v, size_t n, const char *key)
{
    long found = -1;
    for (size_t i = 0; i < n; i++)
        if (match(v[i].s, v[i].len, key))
            found = (long)i;
    return found;
}

char *cfgedit_get(const char *text, const char *key)
{
    struct line *v;
    size_t n = split(text, &v);
    long i = last_match(v, n, key);
    char *out = NULL;
    if (i >= 0) {
        const char *val = match(v[i].s, v[i].len, key);
        size_t vl = (size_t)(v[i].s + v[i].len - val);
        while (vl && (blank(val[vl - 1]) || val[vl - 1] == '\r'))
            vl--;
        out = strndup(val, vl);
    }
    free(v);
    return out;
}

static void put_line(struct buf *b, const struct line *l)
{
    buf_append(b, l->s, l->len);
    buf_putc(b, '\n');
}

char *cfgedit_set(const char *text, const char *key, const char *value)
{
    struct line *v;
    size_t n = split(text, &v);
    struct buf b = BUF_INIT;
    long at = last_match(v, n, key);
    bool is_set = !strncmp(key, "set ", 4);
    long insert_after = -2;     /* -2: none, -1: before the first line */
    if (at < 0 && is_set) {
        /* After the last `set` line; else after the opening comments. */
        for (size_t i = 0; i < n; i++)
            if (match(v[i].s, v[i].len, "set"))
                insert_after = (long)i;
        if (insert_after == -2) {
            insert_after = -1;
            for (size_t i = 0; i < n; i++) {
                const char *s = v[i].s;
                size_t k = 0;
                while (k < v[i].len && blank(s[k]))
                    k++;
                if (k < v[i].len && s[k] != '#')
                    break;
                insert_after = (long)i;
            }
        }
    }
    if (insert_after == -1 && is_set)
        buf_printf(&b, "%s %s\n", key, value);
    for (size_t i = 0; i < n; i++) {
        if ((long)i == at) {
            size_t indent = 0;
            while (indent < v[i].len && blank(v[i].s[indent]))
                indent++;
            buf_append(&b, v[i].s, indent);
            buf_printf(&b, "%s %s\n", key, value);
        } else {
            put_line(&b, &v[i]);
        }
        if ((long)i == insert_after)
            buf_printf(&b, "%s %s\n", key, value);
    }
    if (at < 0 && !is_set) {
        /* Under our comment at the end, made once. */
        bool have = false;
        for (size_t i = 0; i < n; i++)
            if (v[i].len == strlen(ADDED) && !strncmp(v[i].s, ADDED, v[i].len))
                have = true;
        if (!have) {
            if (b.len && b.data[b.len - 1] == '\n' && b.len > 1 && b.data[b.len - 2] != '\n')
                buf_putc(&b, '\n');
            buf_puts(&b, ADDED "\n");
        }
        buf_printf(&b, "%s %s\n", key, value);
    }
    free(v);
    char *out = buf_steal(&b);
    return out ? out : strdup("");
}
