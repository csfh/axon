/*
 * lsp/text.h - Places in a text as an editor counts them, and the edits between two texts.
 */

#ifndef AXON_LSP_TEXT_H
#define AXON_LSP_TEXT_H

#include <stdint.h>

#include "base/arena.h"
#include "base/array.h"
#include "base/str.h"

/* A line and a place in it, both from 0. */
typedef struct text_pos_t {
    uint32_t line;
    uint32_t column; /* in bytes with `utf8`, or else in UTF-16 units */
} text_pos_t;

/* Where the byte `offset` of `text` is. Past the end, it is the end. */
text_pos_t text_pos_of(str_t text, size_t offset, bool utf8);

/* The byte at `pos`. Past the end of the line, it is that end. */
size_t text_offset_of(str_t text, text_pos_t pos, bool utf8);

/* The first byte of the line that `offset` is in, and the first after it, without its line end. */
size_t text_line_start(str_t text, size_t offset);
size_t text_line_end(str_t text, size_t offset);

/* Puts `text` in place of the bytes from `start` up to `end`. */
typedef struct text_edit_t {
    size_t start;
    size_t end;
    str_t text;
} text_edit_t;

typedef array_t(text_edit_t) text_edit_array_t;

/*
 * What makes `to` out of `from`, line by line and as little as possible, so that an editor can
 * keep the cursor in its place. Meant for what `xo fmt` does, which only takes out empty lines.
 * Returns false when out of memory.
 */
[[nodiscard]] bool text_edits(arena_t *arena, str_t from, str_t to, text_edit_array_t *out);

#endif
