/*
 * fmt/fmt.h - The one way Axon code is laid out, for `axon fmt`.
 *
 * Rules
 * -----
 * - Line breaks stay where they are: no line is split and none are joined.
 * - Two spaces for each open bracket that ends a line, and for the lines
 *   after the first of something that goes on.
 * - One space around operators and "=", after "," and ":", and inside
 *   "{ }"; none inside "( )" and "[ ]", or around ".." and ".".
 * - At most one blank line in a row, and none at the start or the end of
 *   the file or of anything in brackets.
 * - One space before a comment at the end of a line: such comments do not
 *   line up with each other. A line with only a comment has the indentation
 *   of the code after it.
 * - Expressions in "{ }" in a string follow the same rules. The rest of a
 *   string, and what a comment says, is left alone.
 */

#ifndef AXON_FMT_FMT_H
#define AXON_FMT_FMT_H

#include <stdint.h>

#include "base/arena.h"
#include "base/str.h"
#include "syntax/lexer.h"

typedef enum : uint8_t {
    FMT_OK,       /* the text is in `out` */
    FMT_REJECTED, /* the source has syntax errors, which are in `diags` */
    FMT_UNSAFE,   /* the text would be another program: a mistake in this module */
    FMT_OOM,
} fmt_status_t;

/*
 * Lays out the file `src`. `out` is set only with FMT_OK, and lives in
 * `arena`. Formatting `out` again gives the same text.
 */
[[nodiscard]] fmt_status_t fmt_source(arena_t *arena, str_t src, diag_array_t *diags, str_t *out);

/*
 * Whether two files without syntax errors are the same program with the same
 * comments: they may only differ in spaces, blank lines, and line ends. False
 * too when memory runs out.
 */
[[nodiscard]] bool fmt_same_program(arena_t *arena, str_t a, str_t b);

#endif
