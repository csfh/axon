/*
 * ir/bounds/expr.c - Which values the rounds of a loop leave as they are, and which list
 * indexes go up or down by one per round.
 *
 * Both are found by following a value back through the block that computes it. Such a
 * value can be computed before the loop too, which is how the guards of a fast copy
 * check a row (`a[i]` while `j` runs) or an index with an offset (`xs[i - 1]`).
 */

#include "ir/bounds/internal.h"
#include "ir/effects.h"

/* Longer computations than this are not followed. */
static constexpr uint32_t MAX_DEPTH = 8;

bool bounds_find_writes(arena_t *arena, const ir_module_t *mod, const ir_fn_t *fn,
                        const block_id_array_t *loop_bbs, loop_writes_t *out, bool *oom) {
    *out = (loop_writes_t){
        .mod = mod,
        .slots = arena_alloc_zeroed(arena, (fn->slots.len + 1) * sizeof(bool)),
    };
    if (out->slots == nullptr) {
        *oom = true;
        return false;
    }
    for (size_t b = 0; b < loop_bbs->len; b++) {
        const ir_block_t *blk = &fn->blocks.items[loop_bbs->items[b]];
        for (uint32_t k = 0; k < blk->inst_count; k++) {
            const ir_inst_t *in = &fn->insts.items[blk->first_inst + k];
            if (in->op == IR_STORE_SLOT || in->op == IR_RELEASE_SLOT || in->op == IR_FIELD_SET) {
                out->slots[in->slot_op.slot] = true;
            } else if (in->op == IR_ROWS_FIND) {
                out->slots[in->rows_find.slot] = true;
            } else if ((in->op == IR_LIST_SET || in->op == IR_LIST_PUSH || in->op == IR_CALL ||
                        ir_inst_may_set(mod, in, TYPE_NONE)) &&
                       !array_push(arena, &out->lists, blk->first_inst + k)) {
                *oom = true;
                return false;
            }
        }
    }
    return true;
}

static bool elems_are_replaced(const ir_fn_t *fn, const loop_writes_t *w, type_id_t type) {
    for (size_t i = 0; i < w->lists.len; i++) {
        if (ir_inst_may_set(w->mod, &fn->insts.items[w->lists.items[i]], type)) {
            return true;
        }
    }
    return false;
}

static bool lists_get_longer(const ir_fn_t *fn, const loop_writes_t *w, type_id_t elem) {
    for (size_t i = 0; i < w->lists.len; i++) {
        if (ir_inst_may_push(w->mod, &fn->insts.items[w->lists.items[i]], elem)) {
            return true;
        }
    }
    return false;
}

uint32_t bounds_expr_def(const ir_fn_t *fn, bounds_expr_t e) {
    for (uint32_t i = e.before; i-- > e.first; ) {
        const ir_inst_t *in = &fn->insts.items[i];
        if (in->result != e.val) {
            continue;
        }
        if (in->op != IR_LOAD_SLOT) {
            return i;
        }
        /* What the block itself stored in the variable before, if it did. */
        uint32_t w = i;
        while (w > e.first && !bounds_slot_is_written(&fn->insts.items[w - 1], in->slot_op.slot)) {
            w--;
        }
        if (w == e.first || fn->insts.items[w - 1].op != IR_STORE_SLOT) {
            return i;
        }
        i = w - 1;
        e.val = fn->insts.items[i].slot_op.val;
    }
    return UINT32_MAX;
}

/* An operand of the instruction at `def`, which is in the block of `e`. */
static bounds_expr_t operand(bounds_expr_t e, uint32_t def, ir_val_t val) {
    return (bounds_expr_t){.first = e.first, .before = def, .val = val};
}

static bool is_sum(const ir_inst_t *in) {
    return in->op == IR_BINOP && (in->tok_op == TOK_PLUS || in->tok_op == TOK_MINUS) &&
           type_is_int(in->type);
}

static bool is_division(const ir_inst_t *in) {
    return in->op == IR_BINOP && (in->tok_op == TOK_SLASH || in->tok_op == TOK_PERCENT) &&
           type_is_int(in->type);
}

static bool is_arith(const ir_inst_t *in) {
    return is_sum(in) || is_division(in) ||
           (in->op == IR_BINOP && in->tok_op == TOK_STAR && type_is_int(in->type));
}

static bool is_fixed(const ir_fn_t *fn, const loop_writes_t *w, bounds_expr_t e, uint32_t depth) {
    uint32_t def = bounds_expr_def(fn, e);
    if (def == UINT32_MAX || depth == MAX_DEPTH) {
        return false;
    }
    const ir_inst_t *in = &fn->insts.items[def];
    switch (in->op) {
    case IR_CONST_INT:
        return true;
    case IR_LOAD_SLOT:
        return !w->slots[in->slot_op.slot];
    case IR_FIELD_GET:
    case IR_TUPLE_GET:
        return is_fixed(fn, w, operand(e, def, in->field_get.base), depth + 1);
    case IR_LIST_LEN: {
        bounds_expr_t list = operand(e, def, in->unop.operand);
        uint32_t at = bounds_expr_def(fn, list);
        return at != UINT32_MAX && type_is_list(w->mod->types, fn->insts.items[at].type) &&
               !lists_get_longer(fn, w, type_list_elem(w->mod->types, fn->insts.items[at].type)) &&
               is_fixed(fn, w, list, depth + 1);
    }
    case IR_LIST_GET:
        return !elems_are_replaced(fn, w, in->type) &&
               is_fixed(fn, w, operand(e, def, in->binop.lhs), depth + 1) &&
               is_fixed(fn, w, operand(e, def, in->binop.rhs), depth + 1);
    case IR_BINOP:
        return is_arith(in) &&
               is_fixed(fn, w, operand(e, def, in->binop.lhs), depth + 1) &&
               is_fixed(fn, w, operand(e, def, in->binop.rhs), depth + 1);
    default:
        return false;
    }
}

bool bounds_expr_is_fixed(const ir_fn_t *fn, const loop_writes_t *w, bounds_expr_t e) {
    return is_fixed(fn, w, e, 0);
}

static bool loads_var(const ir_inst_t *in, loop_var_t var) {
    return in->op == IR_LOAD_SLOT && (in->slot_op.slot == var.cur || in->slot_op.slot == var.idx);
}

static int step_of(const ir_fn_t *fn, const loop_writes_t *w, loop_var_t var, bounds_expr_t e,
                   uint32_t depth) {
    uint32_t def = bounds_expr_def(fn, e);
    if (def == UINT32_MAX || depth == MAX_DEPTH) {
        return 0;
    }
    const ir_inst_t *in = &fn->insts.items[def];
    if (loads_var(in, var)) {
        return 1;
    }
    /* With 64 bits, what wraps around is found by comparing the ends: see range.c. */
    if (!is_sum(in) || in->type != TYPE_I64) {
        return 0;
    }
    bounds_expr_t lhs = operand(e, def, in->binop.lhs);
    bounds_expr_t rhs = operand(e, def, in->binop.rhs);
    if (is_fixed(fn, w, rhs, depth + 1)) {
        return step_of(fn, w, var, lhs, depth + 1);
    }
    if (is_fixed(fn, w, lhs, depth + 1)) {
        int step = step_of(fn, w, var, rhs, depth + 1);
        return in->tok_op == TOK_MINUS ? -step : step;
    }
    return 0;
}

int bounds_expr_step(const ir_fn_t *fn, const loop_writes_t *w, loop_var_t var, bounds_expr_t e) {
    return step_of(fn, w, var, e, 0);
}

static bool match_wrapped(const ir_fn_t *fn, const loop_writes_t *w, loop_var_t var,
                          bounds_expr_t e, wrapped_expr_t *out) {
    uint32_t def = bounds_expr_def(fn, e);
    if (def == UINT32_MAX) {
        return false;
    }
    const ir_inst_t *in = &fn->insts.items[def];
    if (!is_division(in) || in->tok_op != TOK_PERCENT || in->type != TYPE_I64) {
        return false;
    }
    out->moving = operand(e, def, in->binop.lhs);
    out->mod = operand(e, def, in->binop.rhs);
    out->step = bounds_expr_step(fn, w, var, out->moving);
    return out->step != 0 && bounds_expr_is_fixed(fn, w, out->mod);
}

bool bounds_expr_wrapped(const ir_fn_t *fn, const loop_writes_t *w, loop_var_t var,
                         bounds_expr_t e, wrapped_expr_t *out) {
    *out = (wrapped_expr_t){0};
    if (match_wrapped(fn, w, var, e, out)) {
        return true;
    }
    uint32_t def = bounds_expr_def(fn, e);
    if (def == UINT32_MAX) {
        return false;
    }
    const ir_inst_t *in = &fn->insts.items[def];
    if (!is_sum(in) || in->tok_op != TOK_PLUS || in->type != TYPE_I64) {
        return false;
    }
    bounds_expr_t lhs = operand(e, def, in->binop.lhs);
    bounds_expr_t rhs = operand(e, def, in->binop.rhs);
    out->has_base = true;
    out->base = lhs;
    if (bounds_expr_is_fixed(fn, w, lhs)) {
        return match_wrapped(fn, w, var, rhs, out);
    }
    out->base = rhs;
    return bounds_expr_is_fixed(fn, w, rhs) && match_wrapped(fn, w, var, lhs, out);
}

bool bounds_expr_same(const ir_fn_t *fn, loop_var_t var, bounds_expr_t a, bounds_expr_t b) {
    uint32_t da = bounds_expr_def(fn, a);
    uint32_t db = bounds_expr_def(fn, b);
    if (da == UINT32_MAX || db == UINT32_MAX) {
        return false;
    }
    const ir_inst_t *x = &fn->insts.items[da];
    const ir_inst_t *y = &fn->insts.items[db];
    if (x->op != y->op || x->type != y->type) {
        return false;
    }
    switch (x->op) {
    case IR_CONST_INT:
        return x->ival == y->ival;
    case IR_LOAD_SLOT:
        return x->slot_op.slot == y->slot_op.slot || (loads_var(x, var) && loads_var(y, var));
    case IR_FIELD_GET:
    case IR_TUPLE_GET:
        return x->field_get.field_index == y->field_get.field_index &&
               bounds_expr_same(fn, var, operand(a, da, x->field_get.base),
                                operand(b, db, y->field_get.base));
    case IR_LIST_LEN:
        return bounds_expr_same(fn, var, operand(a, da, x->unop.operand),
                                operand(b, db, y->unop.operand));
    case IR_LIST_GET:
    case IR_BINOP:
        return x->tok_op == y->tok_op &&
               bounds_expr_same(fn, var, operand(a, da, x->binop.lhs),
                                operand(b, db, y->binop.lhs)) &&
               bounds_expr_same(fn, var, operand(a, da, x->binop.rhs),
                                operand(b, db, y->binop.rhs));
    default:
        return false;
    }
}

bool bounds_expr_traps(arena_t *arena, const ir_fn_t *fn, bounds_expr_t e, inst_id_array_t *out,
                      bool *oom) {
    uint32_t def = bounds_expr_def(fn, e);
    const ir_inst_t *in = &fn->insts.items[def];
    switch (in->op) {
    case IR_FIELD_GET:
    case IR_TUPLE_GET:
        return bounds_expr_traps(arena, fn, operand(e, def, in->field_get.base), out, oom);
    case IR_LIST_LEN:
        return bounds_expr_traps(arena, fn, operand(e, def, in->unop.operand), out, oom);
    case IR_LIST_GET:
    case IR_BINOP:
        if (!bounds_expr_traps(arena, fn, operand(e, def, in->binop.lhs), out, oom) ||
            !bounds_expr_traps(arena, fn, operand(e, def, in->binop.rhs), out, oom)) {
            return false;
        }
        if ((in->op == IR_LIST_GET || is_division(in)) && !array_push(arena, out, def)) {
            *oom = true;
            return false;
        }
        return true;
    default:
        return true;
    }
}

ir_val_t bounds_expr_emit(arena_t *arena, ir_fn_t *fn, bounds_expr_t e, loop_var_t var,
                          ir_slot_id_t at, bool *oom) {
    uint32_t def = bounds_expr_def(fn, e);
    /* A copy, since adding instructions can move them. */
    ir_inst_t in = fn->insts.items[def];
    switch (in.op) {
    case IR_LOAD_SLOT:
        if (loads_var(&in, var)) {
            in.slot_op.slot = at;
        }
        break;
    case IR_FIELD_GET:
    case IR_TUPLE_GET:
        in.field_get.base =
            bounds_expr_emit(arena, fn, operand(e, def, in.field_get.base), var, at, oom);
        break;
    case IR_LIST_LEN:
        in.unop.operand =
            bounds_expr_emit(arena, fn, operand(e, def, in.unop.operand), var, at, oom);
        break;
    case IR_LIST_GET:
        in.flags |= IR_F_UNCHECKED;
        [[fallthrough]];
    case IR_BINOP: {
        ir_val_t rhs = in.binop.rhs;
        in.binop.lhs = bounds_expr_emit(arena, fn, operand(e, def, in.binop.lhs), var, at, oom);
        in.binop.rhs = bounds_expr_emit(arena, fn, operand(e, def, rhs), var, at, oom);
        break;
    }
    default:
        break;
    }
    return *oom ? IR_VAL_NONE : bounds_emit_inst(arena, fn, in, true, oom);
}
