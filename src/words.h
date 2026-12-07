/* Shell-like word splitting shared by the config parser and the command
 * engine.
 *
 *   - Words are separated by spaces or tabs.
 *   - "double quotes" group words; inside them \" \\ \$ are escapes.
 *   - 'single quotes' group words literally.
 *   - Outside quotes, a backslash escapes the next character.
 */
#ifndef DECKWM_WORDS_H
#define DECKWM_WORDS_H

#include <stdbool.h>
#include <stddef.h>

#define WORDS_MAX 64

struct words {
    int n;
    char *v[WORDS_MAX];
    const char *start[WORDS_MAX];   /* where each word began in the input */
    char *storage;
};

/* Split `s` (up to `len` bytes, or the whole NUL-terminated string when
 * len is (size_t)-1). Returns false and sets *err on unterminated quotes or
 * too many words. Always call words_free(). */
bool words_split(const char *s, size_t len, struct words *w, const char **err);
void words_free(struct words *w);

/* Raw text from word i to the end of the input, with leading blanks
 * removed. Useful for `exec` which takes the rest of the line verbatim. */
const char *words_rest(const struct words *w, int i);

/* Find the end of one command in a chain: the first ';' outside quotes.
 * Returns a pointer to the ';' or to the terminating NUL. */
const char *words_find_separator(const char *s);

#endif
