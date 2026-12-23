/* Growable byte buffer. */
#ifndef IPF_BUF_H
#define IPF_BUF_H

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint8_t *data;
    size_t   len;
    size_t   cap;
} buf_t;

void buf_free(buf_t *b);
void buf_reserve(buf_t *b, size_t extra);  /* aborts on out of memory */
void buf_append(buf_t *b, const void *p, size_t n);
void buf_byte(buf_t *b, uint8_t v);
void buf_printf(buf_t *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void buf_consume(buf_t *b, size_t n);       /* drop n bytes from the front */

#endif
