/*
 * opengopro_http_internal.h — private helpers shared by the category builders.
 * Not installed in include/; do not include from outside this component.
 */
#ifndef OPENGOPRO_HTTP_INTERNAL_H
#define OPENGOPRO_HTTP_INTERNAL_H

#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>

/* Bounded printf into buf.  Returns the byte count written (excluding the NUL),
 * or -1 if buf is NULL, n is 0, or the result would be truncated. */
static inline int opengopro_http_emit(char *buf, size_t n, const char *fmt, ...)
{
    if (!buf || n == 0) {
        return -1;
    }
    va_list ap;
    va_start(ap, fmt);
    int written = vsnprintf(buf, n, fmt, ap);
    va_end(ap);
    if (written < 0 || (size_t)written >= n) {
        return -1; /* encoding error or truncation */
    }
    return written;
}

#endif /* OPENGOPRO_HTTP_INTERNAL_H */
