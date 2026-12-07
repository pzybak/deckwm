#include "words.h"

#include <stdlib.h>
#include <string.h>

static bool blank(char c)
{
    return c == ' ' || c == '\t';
}

bool words_split(const char *s, size_t len, struct words *w, const char **err)
{
    if (len == (size_t)-1)
        len = strlen(s);
    memset(w, 0, sizeof *w);
    /* Unquoting never makes text longer, and each word needs one NUL. */
    w->storage = malloc(len * 2 + 1);
    if (!w->storage) {
        *err = "out of memory";
        return false;
    }
    char *out = w->storage;
    const char *p = s, *end = s + len;

    for (;;) {
        while (p < end && blank(*p))
            p++;
        if (p >= end)
            break;
        if (w->n == WORDS_MAX) {
            *err = "too many words";
            return false;
        }
        w->start[w->n] = p;
        w->v[w->n++] = out;
        while (p < end && !blank(*p)) {
            if (*p == '"') {
                p++;
                while (p < end && *p != '"') {
                    if (*p == '\\' && p + 1 < end &&
                        (p[1] == '"' || p[1] == '\\' || p[1] == '$'))
                        p++;
                    *out++ = *p++;
                }
                if (p >= end) {
                    *err = "unterminated \"";
                    return false;
                }
                p++;
            } else if (*p == '\'') {
                p++;
                while (p < end && *p != '\'')
                    *out++ = *p++;
                if (p >= end) {
                    *err = "unterminated '";
                    return false;
                }
                p++;
            } else if (*p == '\\' && p + 1 < end) {
                p++;
                *out++ = *p++;
            } else {
                *out++ = *p++;
            }
        }
        *out++ = '\0';
    }
    return true;
}

void words_free(struct words *w)
{
    free(w->storage);
    memset(w, 0, sizeof *w);
}

const char *words_rest(const struct words *w, int i)
{
    if (i >= w->n)
        return "";
    return w->start[i];
}

const char *words_find_separator(const char *s)
{
    char quote = 0;
    for (; *s; s++) {
        if (quote) {
            if (*s == '\\' && quote == '"' && s[1])
                s++;
            else if (*s == quote)
                quote = 0;
        } else if (*s == '"' || *s == '\'') {
            quote = *s;
        } else if (*s == '\\' && s[1]) {
            s++;
        } else if (*s == ';') {
            return s;
        }
    }
    return s;
}
