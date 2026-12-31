/*
 * ir/lower/internal.h - Private state and helpers shared by IR lowering modules.
 */

#ifndef AXON_IR_LOWER_INTERNAL_H
#define AXON_IR_LOWER_INTERNAL_H

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "ir/lower.h"

/* Active enclosing loop targets and scope/effect stack depths outside its body. */
typedef struct loop_ctx_t {
    ir_block_id_t continue_bb;
    ir_block_id_t break_bb;
    uint32_t scope_depth;
    uint32_t effect_depth;
    bool has_break;
} loop_ctx_t;

typedef array_t(loop_ctx_t) loop_stack_t;

/* Active enclosing `&` effect block or `- { ... }` join block lowering target. */
typedef struct effect_lower_ctx_t {
    bool bound;
    bool is_join;
    bool wraps_result;
    bool wraps_option;
    uint32_t frame_id;      /* function-local join frame id when `is_join` */
    type_id_t owned_err_ty; /* joined err type of unjoined owned tasks, or TYPE_NEVER */
    type_id_t bound_ty;
    ir_slot_id_t bound_slot;
    type_id_t ok_ty;        /* captured ok value type for bound join blocks */
    ir_slot_id_t ok_slot;   /* temp slot holding captured ok value across frame exit */
    ir_block_id_t end_bb;
    ir_block_id_t ok_exit_bb; /* pre-frame normal exit block for join blocks */
    uint32_t scope_depth;
    bool end_reachable;
    bool ok_exit_reachable;
} effect_lower_ctx_t;

typedef array_t(effect_lower_ctx_t) effect_lower_stack_t;

/* Temporary per-block builder state during one function's lowering. */
typedef struct blk_build_t {
    const char *label;
    ir_inst_array_t insts;
    ir_term_t term;
    bool has_term;
} blk_build_t;

typedef array_t(blk_build_t) blk_build_array_t;

/* Where a value of the current function is defined, and its type. */
typedef struct val_def_t {
    ir_block_id_t bb;
    type_id_t type;
} val_def_t;

typedef array_t(val_def_t) val_def_array_t;

/* Active narrowed subject inside a `% ShapeName { ... }` match arm. */
typedef struct lw_narrow_t {
    symbol_id_t sym;
    ir_slot_id_t slot;
    type_id_t type;
} lw_narrow_t;

typedef array_t(lw_narrow_t) lw_narrow_array_t;

/* Active receiver `.` slot inside a `% ShapeName { ... }` match arm. */
typedef struct lw_recv_t {
    shape_id_t sid;
    ir_slot_id_t slot;
} lw_recv_t;

typedef array_t(lw_recv_t) lw_recv_array_t;

/* Module-wide lowering state. */
typedef struct lower_t {
    arena_t *arena;
    const check_t *check;
    ir_module_t *mod;

    /* Current function being lowered. */
    const fn_instance_t *inst;
    const fn_info_t *info;
    ir_fn_t *fn;
    bool is_main;

    /* Optional hole AST redirection when lowering an interpolated string hole. */
    const ast_t *hole_ast;
    const symbol_id_t *hole_symbols;
    const shape_id_t *hole_shapes;
    const uint32_t *hole_flags;
    const uint32_t *hole_members;
    const type_id_t *hole_types;
    const instance_id_t *hole_targets;
    const fn_conv_array_t *hole_convs;

    /* How the value of the expression that is lowered right now is converted, or NULL. */
    const fn_conv_t *conv;
    uint32_t hole_count;

    blk_build_array_t blocks;
    val_def_array_t defs; /* by value id */
    ir_block_id_t cur_bb;
    array_t(uint32_t) scope_stack;
    loop_stack_t loops;
    effect_lower_stack_t effects;
    lw_narrow_array_t narrow_stack;
    lw_recv_array_t recv_stack;

    /* The node instructions are lowered from, in the main tree, or NODE_NONE. */
    node_id_t node;

    /*
     * While lowering a `^` or `!` clause: `.` is the returned value, held
     * in `result_slot` (UINT32_MAX when the function returns none).
     */
    bool in_post;
    ir_slot_id_t result_slot;
    type_id_t result_type;

    /*
     * Per slot of the instance, the copy of a reassigned parameter's value
     * on entry, or UINT32_MAX; NULL when there are none. An inline
     * postcondition reads the copies (`use_entry`).
     */
    ir_slot_id_t *entry_slots;
    bool use_entry;

    /*
     * Per slot of the instance, the type of the box for a variable that functions share
     * (`symbol_t.boxed`), a list with the value in it, or TYPE_NONE. The slot holds the box.
     */
    type_id_t *boxes;

    /* Per-function counter for `IR_JOIN_FRAME_{ENTER,EXIT}` frame ids. */
    uint32_t next_join_frame;

    bool oom;
    const char *error;
} lower_t;


[[gnu::format(printf, 2, 3)]]
void lw_fail(lower_t *l, const char *fmt, ...);
uint32_t lw_intern_string(lower_t *l, str_t s);
ir_block_id_t lw_new_block(lower_t *l, const char *label);
bool lw_cur_terminated(const lower_t *l);
ir_val_t lw_alloc_val(lower_t *l);
ir_val_t lw_emit_inst(lower_t *l, ir_inst_t in, bool yields_value);
void lw_emit_scope_enter(lower_t *l, uint32_t scope_id);
void lw_emit_scope_exit(lower_t *l, uint32_t scope_id);
void lw_emit_unwind_scope_range(lower_t *l, uint32_t from_depth, uint32_t to_depth);
void lw_emit_unwind_scopes(lower_t *l, uint32_t target_depth);
void lw_set_term(lower_t *l, ir_term_t term);
void lw_emit_br(lower_t *l, ir_block_id_t target);
void lw_emit_cond_br(lower_t *l, ir_val_t cond, ir_block_id_t then_bb, ir_block_id_t else_bb);
void lw_emit_ret(lower_t *l, ir_val_t val);
void lw_emit_unreachable(lower_t *l);
ir_slot_id_t lw_alloc_temp_slot(lower_t *l, type_id_t ty);
/* Makes `*v` usable in the current block, by way of a slot if it is from another one. */
void lw_carry_operand(lower_t *l, ir_val_t *v);
ir_val_t lw_emit_load_slot(lower_t *l, ir_slot_id_t slot, type_id_t ty);
void lw_emit_store_slot(lower_t *l, ir_slot_id_t slot, ir_val_t val);
/*
 * These two look into the box of a variable that functions share: a store makes a new variable,
 * and lw_change_symbol() gives it another value. lw_emit_load_box() loads what the slot holds.
 */
type_id_t lw_box_type(const lower_t *l, ir_slot_id_t slot);
ir_val_t lw_emit_load_box(lower_t *l, ir_slot_id_t slot);
ir_val_t lw_emit_zero_index(lower_t *l);
ir_val_t lw_emit_const_bool(lower_t *l, bool b);
ir_val_t lw_emit_const_int(lower_t *l, type_id_t type, uint64_t bits);
ir_val_t lw_emit_const_float(lower_t *l, type_id_t type, double value);

/* The constant of a C header that the node `id` names, or NULL, and its own type. */
const struct c_const_t *lw_c_const(const lower_t *l, node_id_t id);
type_id_t lw_c_const_type(const lower_t *l, const struct c_const_t *value);
/* That constant as the type `type`, which the checker gave it. */
ir_val_t lw_lower_c_const(lower_t *l, const struct c_const_t *value, type_id_t type);
ir_val_t lw_lower_c_call(lower_t *l, node_id_t id);
/* The value of a variable that a C function still has to set. */
ir_val_t lw_emit_zero(lower_t *l, type_id_t type);
/* True if `type` is a struct or union of C, or a pointer to one. */
bool lw_has_c_fields(const lower_t *l, type_id_t type);
/* The type of the field `name` of such a `base_type`. */
type_id_t lw_c_field_type(const lower_t *l, type_id_t base_type, str_t name);
/* Reads the field `name`, which has the type `type`, of `base`. */
ir_val_t lw_lower_c_field(lower_t *l, ir_val_t base, type_id_t base_type, str_t name,
                          type_id_t type);
/* Lowers the assignment `node` if its target is behind a pointer of C. Returns whether it is. */
bool lw_lower_c_store(lower_t *l, const ast_node_t *node);
/* Reads the element `index` at the C pointer `base`. */
ir_val_t lw_lower_c_index(lower_t *l, ir_val_t base, type_id_t base_type, ir_val_t index,
                          type_id_t index_type, type_id_t type);
/*
 * Lowers the constant `id` for a field of a C struct that has the type `want`, which a written
 * number takes. Puts its type in `type`.
 */
/* The pointer for C to the kept function `val` if C wants one, as `want` says; else `val`. */
ir_val_t lw_fn_for_c(lower_t *l, ir_val_t val, type_id_t type, type_id_t want);
ir_val_t lw_lower_c_field_const(lower_t *l, node_id_t id, type_id_t want, type_id_t *type);
ir_val_t lw_emit_const_fn(lower_t *l, type_id_t fn_ty, instance_id_t target);
ir_val_t lw_emit_binop(lower_t *l, token_kind_t op, type_id_t op_ty, type_id_t res_ty,
                       ir_val_t lhs, ir_val_t rhs);
ir_val_t lw_emit_unop(lower_t *l, token_kind_t op, type_id_t ty, ir_val_t operand);
ir_val_t lw_emit_field_get(lower_t *l, ir_val_t base, shape_id_t sid, uint32_t field_index,
                           type_id_t ty);
ir_val_t lw_emit_union_wrap(lower_t *l, ir_val_t val, type_id_t src_ty, type_id_t sum_ty,
                            uint32_t variant_idx);
ir_val_t lw_maybe_wrap_sum(lower_t *l, ir_val_t val, type_id_t src_ty, type_id_t target_ty);
bool lw_is_negated_number(const ast_t *ast, node_id_t id, node_id_t *lit_out);
ir_val_t lw_lower_literal(lower_t *l, node_id_t lit_id, bool negated, type_id_t ty);
const ast_t *lw_cur_ast(const lower_t *l);
type_id_t lw_cur_type_of(const lower_t *l, node_id_t id);
symbol_id_t lw_cur_symbol_of(const lower_t *l, node_id_t id);
shape_id_t lw_cur_shape_of(const lower_t *l, node_id_t id);
uint32_t lw_cur_flags_of(const lower_t *l, node_id_t id);
uint32_t lw_cur_member_of(const lower_t *l, node_id_t id);
instance_id_t lw_cur_call_target(const lower_t *l, node_id_t id);
ir_val_t lw_lower_str_literal(lower_t *l, node_id_t id);
ir_val_t lw_load_capture_arg(lower_t *l, symbol_id_t outer_sym, symbol_id_t root_sym);
/* What the binding `sym` of the current function holds. */
ir_val_t lw_load_binding(lower_t *l, const symbol_t *sym);
/*
 * The closure that a call of `callee` hands to `target`, which captures. It is
 * made here only for a function called by its own name: any other value may be
 * the same function with other captures, even where its parent calls it.
 */
ir_val_t lw_lower_callee_env(lower_t *l, node_id_t callee, instance_id_t target);
ir_val_t lw_emit_closure_new_for(lower_t *l, instance_id_t target, type_id_t ty);
/* The closure in `slot` as a value of the erased type `ty`, which calls `target`. */
ir_val_t lw_emit_closure_as(lower_t *l, ir_slot_id_t slot, instance_id_t target, type_id_t ty);
/* How the value of `id` is converted, or NULL. */
const fn_conv_t *lw_conv_of(const lower_t *l, node_id_t id);
/* The value `val` of the type `conv->from` as one of the type `to`. */
ir_val_t lw_convert(lower_t *l, ir_val_t val, const fn_conv_t *conv, type_id_t to);
ir_val_t lw_lower_expr(lower_t *l, node_id_t id);
ir_val_t lw_lower_effect_rhs(lower_t *l, node_id_t expr_id, type_id_t *out_ty, bool need_val);
void lw_lower_block(lower_t *l, node_id_t block_id);
void lw_lower_stmts(lower_t *l, node_id_t container_id);
void lw_store_symbol(lower_t *l, symbol_id_t sym_id, ir_val_t val);
void lw_change_symbol(lower_t *l, symbol_id_t sym_id, ir_val_t val);
void lw_lower_index_assign(lower_t *l, const ast_node_t *node);

/* lower.c */
void lw_finalize_fn(lower_t *l);

/* lower_contracts.c */
void lw_register_shape_invariants(lower_t *l);
void lw_lower_entry_contracts(lower_t *l);
ir_val_t lw_lower_postconditions(lower_t *l, ir_val_t val, type_id_t ty, bool err);
ir_clause_list_t lw_loop_invariants(lower_t *l, node_id_t loop);
void lw_check_clauses(lower_t *l, const ir_clause_list_t *clauses);
ir_val_t lw_check_shape(lower_t *l, shape_id_t sid, type_id_t ty, ir_val_t val);
void lw_check_shape_path(lower_t *l, ir_slot_id_t slot, const uint32_t *path, uint32_t len);
void lw_add_loop(lower_t *l, ir_loop_t loop);
ir_val_t lw_load_result(lower_t *l);

/* lower_const.c */
ir_val_t lw_lower_const_expr(lower_t *l, node_id_t id, type_id_t hint, type_id_t *ty_out);

/* lower_interp.c */
ir_val_t lw_lower_interp_string(lower_t *l, node_id_t id);
/* Lowers a `+` of two texts of type `type`. */
ir_val_t lw_lower_text_sum(lower_t *l, node_id_t id, type_id_t type);

/* lower_shapes.c */
ir_val_t lw_lower_named_struct(lower_t *l, node_id_t id, const ast_node_t *node, type_id_t ty);
ir_val_t lw_lower_object(lower_t *l, node_id_t id, type_id_t ty);
ir_val_t lw_load_receiver(lower_t *l, shape_id_t sid);
type_id_t lw_lookup_shape_type(const lower_t *l, shape_id_t sid);
/* The version of open shape `sid` that `.` is here; any other shape is returned as it is. */
shape_id_t lw_receiver_shape(const lower_t *l, shape_id_t sid);
void lw_lower_field_assign(lower_t *l, const ast_node_t *node);

/* lower_ctrl.c */
uint32_t lw_lower_if_chain(lower_t *l, node_list_t stmts, uint32_t start);
void lw_lower_for_in(lower_t *l, const ast_node_t *node);
void lw_lower_loop(lower_t *l, const ast_node_t *node);
void lw_lower_match(lower_t *l, node_id_t id, const ast_node_t *node);

#endif
