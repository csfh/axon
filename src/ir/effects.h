/*
 * ir/effects.h - What a call may do to lists that the caller has.
 *
 * Runs inside `ir_infer_regions()` before RC insertion. The passes after it keep what
 * they know about lists across calls of functions that leave those alone.
 *
 * In hot-swap mode it does not run: another function can take the place of any while a
 * caller is running, so there a call may do anything.
 */

#ifndef AXON_IR_EFFECTS_H
#define AXON_IR_EFFECTS_H

#include "ir/ir.h"

/* Adds up what the functions of `mod` do. Returns false on OOM (setting `mod->oom`). */
[[nodiscard]] bool ir_find_call_effects(ir_module_t *mod);

/*
 * True if `in` may replace an element of type `elem` in a list, itself or through what it
 * calls or waits for.
 */
bool ir_inst_may_set(const ir_module_t *mod, const ir_inst_t *in, type_id_t elem);

/* The same for making a list with elements of type `elem` longer. */
bool ir_inst_may_push(const ir_module_t *mod, const ir_inst_t *in, type_id_t elem);

#endif
