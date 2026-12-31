/*
 * cheader/internal.h - What the files of cheader/ share.
 */

#ifndef AXON_CHEADER_INTERNAL_H
#define AXON_CHEADER_INTERNAL_H

#include "cheader/cheader.h"

[[gnu::format(printf, 2, 3)]] char *c_fmt(c_table_t *table, const char *fmt, ...);

/* A list of options for clang or the linker. */
typedef array_t(const char *) c_options_t;

/* Where a header and its library are. */
typedef struct c_place_t {
    const char *include; /* what `#include <..>` takes */
    c_options_t cflags;
    c_options_t libs;
} c_place_t;

/*
 * Finds the library of the header `path`. If `with_package`, the first part of `path` is the name
 * of its package, as in `libjpeg/jpeglib`; false if there is no such package.
 */
bool c_find_place(c_table_t *table, const char *path, bool with_package, c_place_t *out);

#endif
