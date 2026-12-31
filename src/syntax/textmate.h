/*
 * syntax/textmate.h - Compiler-driven TextMate grammar (.tmLanguage.json) generator.
 */

#ifndef AXON_SYNTAX_TEXTMATE_H
#define AXON_SYNTAX_TEXTMATE_H

#include <stdio.h>

#include "base/arena.h"

/*
 * Emits the Axon TextMate JSON grammar (`source.axon`, `.tmLanguage.json`) to `out`,
 * generated from the shared lexical/syntactic tables in `syntax/spec.h`.
 *
 * Returns true on success, or false on invalid arguments, out of memory, or a
 * write error on `out`.
 */
[[nodiscard]] bool textmate_emit(arena_t *arena, FILE *out);

#endif
