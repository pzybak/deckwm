/* Growable byte buffer, always NUL-terminated. */
#ifndef DECKWM_BUF_H
#define DECKWM_BUF_H

#include <stdbool.h>
#include <stddef.h>

struct buf {
    char *data;
    size_t len, cap;
    bool oom;           /* set once an allocation failed; writes are dropped */
};

#define BUF_INIT { 0 }

void buf_free(struct buf *b);
void buf_clear(struct buf *b);
bool buf_reserve(struct buf *b, size_t extra);
void buf_append(struct buf *b, const void *data, size_t len);
void buf_puts(struct buf *b, const char *s);
void buf_putc(struct buf *b, char c);
void buf_printf(struct buf *b, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));
/* Drop the first n bytes. */
void buf_consume(struct buf *b, size_t n);
/* Take ownership of the data; the buffer is reset. Never returns NULL
 * unless out of memory. */
char *buf_steal(struct buf *b);

#endif
