/*
 * ir/bounds/range.h - Range loops, the guards in front of their copies, and what
 * range.c and rows.c share to make both.
 */

#ifndef AXON_IR_BOUNDS_RANGE_H
#define AXON_IR_BOUNDS_RANGE_H

#include "ir/bounds/internal.h"

/* A range loop as lower/ctrl.c makes them. */
typedef struct range_loop_t {
    ir_block_id_t body;
    ir_block_id_t latch;
    ir_block_id_t inc;
    ir_block_id_t exit;
    ir_block_id_t broken;    /* where `<` goes: `exit`, or behind that in a `while` loop */
    block_id_array_t blocks; /* `body` first */
    bool *in_set;            /* per block id: whether it is one of `blocks` */
    size_t nblocks;          /* the number of block ids in `in_set` */
    type_id_t type;
    loop_var_t var;
    ir_slot_id_t end;
    bool leaves_early; /* there is another way out than the last round */
} range_loop_t;

typedef enum : uint8_t {
    INDEX_FIXED,
    INDEX_VAR, /* the loop variable, or a cursor that is never ahead of it */
    INDEX_UP,
    INDEX_DOWN,
    INDEX_WRAPPED,  /* at most `base + index - 1` */
    VALUE_POSITIVE, /* the rest is not about a list: `index` is more than 0 */
    VALUE_NATURAL,  /* `index` is fixed, and not negative */
    VALUE_UP,       /* `index` goes up, and is never negative */
    VALUE_DOWN,
} guard_kind_t;

/* Asks whether `index` is in bounds of `list` in all rounds, or something about a value. */
typedef struct guard_t {
    bounds_expr_t list;
    bounds_expr_t index;
    bounds_expr_t base;
    type_id_t index_type;
    guard_kind_t kind;
    bool has_base;
    bool of_rows; /* `list` is a list of rows: compares with the slot `shortest` instead */
    ir_slot_id_t shortest;
} guard_t;

typedef array_t(guard_t) guard_array_t;

/* A copy to make: its guards, and the reads and writes that need no check behind them. */
typedef struct copy_plan_t {
    guard_array_t guards;
    cursor_array_t cursors;
    inst_mark_array_t marks;
    bool any_moving; /* a guard is about more than something fixed */
    bool left_out;   /* a read was left out since not every round gets to it */
} copy_plan_t;

struct rows_plan_t;

/* A loop that others may be inside of, for rows.c. */
typedef struct outer_loop_t {
    range_loop_t loop;
    loop_writes_t writes;
    array_t(struct rows_plan_t *) rows; /* the loops right inside that want tables */
} outer_loop_t;

typedef array_t(outer_loop_t) outer_loop_array_t;

/* True if no round ends without block `b`. */
bool bounds_runs_every_round(arena_t *arena, const ir_fn_t *fn, const range_loop_t *loop,
                             ir_block_id_t b, bool *oom);
/* Adds a guard, unless there is one like it. False if there are too many. */
bool bounds_add_guard(arena_t *arena, const ir_fn_t *fn, const range_loop_t *loop, guard_t g,
                      copy_plan_t *plan, bool *oom);
/* Adds blocks that go on to the next one if the guard holds for all rounds, else to `fail`. */
bool bounds_emit_guard(arena_t *arena, ir_fn_t *fn, const range_loop_t *loop, const guard_t *g,
                       ir_block_id_t fail, bool *oom);
/*
 * Ends the block that starts at instruction `first`: on to the next one if `lhs op rhs`,
 * two values of `type`, else to `fail`.
 */
bool bounds_end_guard(arena_t *arena, ir_fn_t *fn, uint32_t first, ir_val_t lhs,
                      token_kind_t op, ir_val_t rhs, type_id_t type, ir_block_id_t fail,
                      bool *oom);
ir_val_t bounds_emit_int(arena_t *arena, ir_fn_t *fn, uint64_t v, type_id_t type, bool *oom);

/*
 * Plans tables for the rows that the innermost loop `loop`, which block `pre` goes to, walks
 * down: see rows.c. `outers` are the loops around it, of which one remembers the plan, and
 * `copy` is the first block of its best copy.
 */
[[nodiscard]] bool bounds_plan_rows(arena_t *arena, const ir_module_t *mod, const ir_fn_t *fn,
                                    outer_loop_array_t *outers, ir_block_id_t pre,
                                    const range_loop_t *loop, ir_block_id_t copy, bool *oom);
/* Does what was planned, after all other copies of range loops are made. */
[[nodiscard]] bool bounds_make_rows(arena_t *arena, const ir_module_t *mod, ir_fn_t *fn,
                                    const outer_loop_array_t *outers, bool *oom);

#endif
