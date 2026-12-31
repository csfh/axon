/*
 * ir/bounds/internal.h - Shared helpers for bounds-check elimination and loop
 * versioning passes.
 */

#ifndef AXON_IR_BOUNDS_INTERNAL_H
#define AXON_IR_BOUNDS_INTERNAL_H

#include "ir/bounds.h"

typedef array_t(ir_slot_id_t) slot_id_array_t;
typedef array_t(ir_block_id_t) block_id_array_t;

/*
 * Records a matched `(block, inst_offset)` pair whose `IR_LIST_GET` or
 * `IR_LIST_SET` instruction may be marked `IR_F_UNCHECKED` inside the cloned
 * fast loop.
 */
typedef struct inst_mark_t {
    ir_block_id_t orig_bb;
    uint32_t offset;
} inst_mark_t;

typedef array_t(inst_mark_t) inst_mark_array_t;

/* The value `val`, computed in the block that starts at instruction `first`, before `before`. */
typedef struct bounds_expr_t {
    uint32_t first;
    uint32_t before;
    ir_val_t val;
} bounds_expr_t;

/* The slots that hold the current value of a range loop: its own, and the loop variable. */
typedef struct loop_var_t {
    ir_slot_id_t cur;
    ir_slot_id_t idx; /* or UINT32_MAX */
} loop_var_t;

typedef array_t(uint32_t) inst_id_array_t;

/* What the rounds of a loop write. */
typedef struct loop_writes_t {
    const ir_module_t *mod;
    bool *slots;           /* per slot id */
    inst_id_array_t lists; /* the instructions that may do something to a list */
} loop_writes_t;

[[nodiscard]] bool bounds_find_writes(arena_t *arena, const ir_module_t *mod, const ir_fn_t *fn,
                                      const block_id_array_t *loop_bbs, loop_writes_t *out,
                                      bool *oom);
/*
 * The instruction that computes `e`, or UINT32_MAX. For a variable that the block stored
 * something in before, that is what computed this.
 */
uint32_t bounds_expr_def(const ir_fn_t *fn, bounds_expr_t e);
/* True if `e` is the same in every round, and can be computed before the loop. */
bool bounds_expr_is_fixed(const ir_fn_t *fn, const loop_writes_t *w, bounds_expr_t e);
/* 1 or -1 if `e` goes up or down by one per round (it may wrap around), 0 if not. */
int bounds_expr_step(const ir_fn_t *fn, const loop_writes_t *w, loop_var_t var, bounds_expr_t e);
/* The rest is for values that are fixed, or that have a step. */
bool bounds_expr_same(const ir_fn_t *fn, loop_var_t var, bounds_expr_t a, bounds_expr_t b);
/* Adds the list reads and divisions that `e` consists of, the innermost first. */
[[nodiscard]] bool bounds_expr_traps(arena_t *arena, const ir_fn_t *fn, bounds_expr_t e,
                                     inst_id_array_t *out, bool *oom);
/* `base + moving % mod`, or without the base: `mod` and `base` are fixed, `moving` has a step. */
typedef struct wrapped_expr_t {
    bounds_expr_t moving;
    bounds_expr_t mod;
    bounds_expr_t base;
    int step;
    bool has_base;
} wrapped_expr_t;

/* Matches a 64-bit `e` of that form. */
bool bounds_expr_wrapped(const ir_fn_t *fn, const loop_writes_t *w, loop_var_t var,
                         bounds_expr_t e, wrapped_expr_t *out);
/* Computes `e` once more, without checks, as in the round for which slot `at` has the value. */
ir_val_t bounds_expr_emit(arena_t *arena, ir_fn_t *fn, bounds_expr_t e, loop_var_t var,
                          ir_slot_id_t at, bool *oom);

/* The blocks that `blk` goes to. Returns how many. */
uint32_t bounds_successors(const ir_block_t *blk, ir_block_id_t out[2]);
bool bounds_is_label(const ir_block_t *blk, const char *name);
bool bounds_slot_is_written(const ir_inst_t *in, ir_slot_id_t slot);
ir_slot_id_t bounds_trace_load_slot(const ir_fn_t *fn, uint32_t first, uint32_t limit,
                                    ir_val_t val);
ir_val_t bounds_emit_inst(arena_t *arena, ir_fn_t *fn, ir_inst_t in, bool yields_val, bool *oom);
ir_val_t bounds_emit_to_ui64(arena_t *arena, ir_fn_t *fn, ir_val_t v, type_id_t src_ty, bool *oom);
bool bounds_add_unique_slot(arena_t *arena, slot_id_array_t *out, ir_slot_id_t slot, bool *oom);

/* Emits a `ver.guard` block checking `(ui64)idx < (ui64)xs.len`. */
[[nodiscard]] bool bounds_emit_guard_lt_len(arena_t *arena, ir_fn_t *fn,
                                            ir_slot_id_t idx_slot, type_id_t idx_ty,
                                            bool idx_is_const, uint64_t idx_const,
                                            ir_slot_id_t list_slot,
                                            ir_block_id_t ok_bb, ir_block_id_t fail_bb,
                                            bool *oom);

/* Emits a `ver.guard` block checking `slot_a == slot_b` on integer type `ty`. */
[[nodiscard]] bool bounds_emit_guard_eq_slot(arena_t *arena, ir_fn_t *fn,
                                             ir_slot_id_t slot_a, ir_slot_id_t slot_b,
                                             type_id_t ty,
                                             ir_block_id_t ok_bb, ir_block_id_t fail_bb,
                                             bool *oom);

/*
 * Clones `orig_bbs` into fresh `ver.*` blocks appended to `fn->blocks`,
 * remapping block-local values, operand pools, and intra-loop branch targets.
 * Instructions listed in `marks` get `IR_F_UNCHECKED` only in the fast clone.
 */
[[nodiscard]] bool bounds_clone_loop_unchecked(arena_t *arena, ir_fn_t *fn,
                                               const block_id_array_t *orig_bbs,
                                               const inst_mark_array_t *marks,
                                               ir_block_id_t *fast_entry_out, bool *oom);

/* Pass 2: Range `for-in` loop versioning (including monotonic secondary cursors). */
typedef struct cursor_info_t {
    ir_slot_id_t slot;
    ir_block_id_t inc_bb;
    uint32_t inc_off;
    bool used;
} cursor_info_t;

typedef array_t(cursor_info_t) cursor_array_t;

bool bounds_reachable_in_body(arena_t *arena, const ir_fn_t *fn, const bool *in_set,
                              size_t nblocks, ir_block_id_t start_bb, ir_block_id_t target_bb,
                              ir_block_id_t latch_bb, ir_block_id_t inc_bb, bool *oom);
bool bounds_list_slot_clobbered(const ir_fn_t *fn, const block_id_array_t *loop_bbs,
                                ir_slot_id_t lslot);
bool bounds_check_monotonic_cursor(arena_t *arena, const ir_fn_t *fn,
                                   const block_id_array_t *loop_bbs, const bool *in_set,
                                   size_t nblocks, ir_block_id_t latch_bb, ir_block_id_t inc_bb,
                                   ir_slot_id_t cand_slot, type_id_t elem_ty,
                                   cursor_info_t *out, bool *oom);

/* Appends without a capacity check in loops that reserved room for them. */
[[nodiscard]] bool bounds_version_push_loops(arena_t *arena, const ir_module_t *mod,
                                             ir_fn_t *fn, bool *oom);

[[nodiscard]] bool bounds_version_range_loops(arena_t *arena, const ir_module_t *mod,
                                              ir_fn_t *fn, bool *oom);

/* Pass 3: Single-block `i64` counter `while` loop versioning. */
[[nodiscard]] bool bounds_version_counter_loops(arena_t *arena, const ir_module_t *mod,
                                                ir_fn_t *fn, bool *oom);

#endif
