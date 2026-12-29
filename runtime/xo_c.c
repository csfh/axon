/*
 * runtime/xo_c.c - Text and bytes on their way to C functions and back.
 *
 * A text of C ends in a NUL, and one of xo has a length, may be a part of a longer one, and has
 * no NUL. So a C function gets a copy, which lives until it returns.
 */

#include "xo_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *xo_c_give(const char *ptr, int64_t len, uint8_t whole, char *room) {
    size_t n = (size_t)len;
    if (whole && n > 0 && memchr(ptr, '\0', n) != nullptr) {
        xo_rt_fatal("a text for a C function has a NUL in it, where C would end it");
    }
    char *copy = n < XO_C_TEXT_ROOM ? room : malloc(n + 1);
    if (copy == nullptr) {
        xo_rt_fatal("out of memory");
    }
    if (n > 0) {
        memcpy(copy, ptr, n);
    }
    copy[n] = '\0';
    return copy;
}

void xo_c_take(const char *copy) {
    free((char *)copy);
}

void xo_c_null(const char *type) {
    char text[256];
    (void)snprintf(text, sizeof text, "cannot read at a C pointer that is NULL (%s)", type);
    xo_rt_fatal(text);
}

uint8_t xo_c_text(const void *text, xo_str_t *out) {
    if (text == nullptr) {
        *out = (xo_str_t){0};
        return 0;
    }
    *out = xo_rc_str(text, strlen(text));
    return 1;
}

void xo_c_bytes(const void *at, int64_t len, xo_str_t *out) {
    if (len < 0) {
        xo_rt_fatal("c.bytes cannot take a negative number of bytes");
    }
    if (at == nullptr && len > 0) {
        xo_rt_fatal("c.bytes got a pointer to nothing");
    }
    *out = xo_rc_str(at, (size_t)len);
}
