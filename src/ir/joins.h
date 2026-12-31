/*
 * ir/joins.h - Where a function waits for a task that it started.
 */

#ifndef AXON_IR_JOINS_H
#define AXON_IR_JOINS_H

#include "ir/ir.h"

/*
 * How many join blocks (`- { ... }`) each block of `fn` starts in: IR_JOIN_FRAME_ENTER adds one,
 * and IR_JOIN_FRAME_EXIT takes one away. Returns NULL when out of memory.
 */
uint32_t *ir_frame_depths(arena_t *arena, const ir_fn_t *fn);

/*
 * The variable that the handle `val`, which the instruction `start_inst` makes, goes into, if
 * nothing else ever does. Else UINT32_MAX.
 */
uint32_t ir_handle_slot(const ir_fn_t *fn, uint32_t start_block, uint32_t start_inst,
                        ir_val_t val);

/*
 * True if `hv` is the handle `spawn_val`, itself or read from its variable `h_slot`. `defs` has
 * the instruction that makes each value, or UINT32_MAX.
 */
bool ir_is_handle(const ir_fn_t *fn, const uint32_t *defs, ir_val_t hv, ir_val_t spawn_val,
                  uint32_t h_slot);

#endif
