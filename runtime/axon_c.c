/*
 * runtime/axon_c.c - Text and bytes on their way to C functions and back.
 *
 * A text of C ends in a NUL, and one of Axon has a length, may be a part of a longer one, and has
 * no NUL. So a C function gets a copy, which lives until it returns.
 */

#include "axon_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *axon_c_give(const char *ptr, int64_t len, char *room) {
    size_t n = (size_t)len;
    char *copy = n < AXON_C_TEXT_ROOM ? room : malloc(n + 1);
    if (copy == nullptr) {
        axon_rt_fatal("out of memory");
    }
    if (n > 0) {
        memcpy(copy, ptr, n);
    }
    copy[n] = '\0';
    return copy;
}

void axon_c_take(const char *copy) {
    free((char *)copy);
}

void axon_c_null(const char *type) {
    char text[256];
    (void)snprintf(text, sizeof text, "cannot read at a C pointer that is NULL (%s)", type);
    axon_rt_fatal(text);
}

uint8_t axon_c_text(const void *text, axon_str_t *out) {
    if (text == nullptr) {
        *out = (axon_str_t){0};
        return 0;
    }
    *out = axon_rc_str(text, strlen(text));
    return 1;
}

void axon_c_bytes(const void *at, int64_t len, axon_str_t *out) {
    if (len < 0) {
        axon_rt_fatal("c.bytes cannot take a negative number of bytes");
    }
    if (at == nullptr && len > 0) {
        axon_rt_fatal("c.bytes got a pointer to nothing");
    }
    *out = axon_rc_str(at, (size_t)len);
}
