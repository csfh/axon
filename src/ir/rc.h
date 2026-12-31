/*
 * ir/rc.h - `may_be_rc` analysis, intra-block borrow elision, and explicit
 * `IR_RETAIN` / `IR_RELEASE` / `IR_RELEASE_SLOT` insertion on Axon IR.
 */

#ifndef AXON_IR_RC_H
#define AXON_IR_RC_H

#include "base/arena.h"
#include "ir/ir.h"

/*
 * Computes which values and slots may hold RC-owned memory (taking borrowed
 * parameters into account) and inserts the minimal sound set of retain/release
 * instructions. Literal strings and pure region programs emit zero RC ops.
 *
 * Returns false on OOM.
 */
[[nodiscard]] bool ir_insert_rc(arena_t *arena, ir_module_t *mod,
                                const bool *const *param_borrowed);

/*
 * Marks each `str.cut` with IR_F_VIEW whose result is no longer used when the text it cuts could
 * go away. Runs after inlining, which puts the cuts next to their uses. Returns false on OOM.
 */
[[nodiscard]] bool ir_view_cuts(ir_module_t *mod);

#endif
