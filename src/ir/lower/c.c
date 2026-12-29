/*
 * ir/lower/c.c - Lowering of calls to C functions, and of constants of C headers.
 */

#include "ir/lower/internal.h"

#include "cheader/cheader.h"

const c_const_t *lw_c_const(const lower_t *l, node_id_t id) {
    return (lw_cur_flags_of(l, id) & RESOLVE_F_C_CONST) != 0
               ? &l->mod->c->consts.items[lw_cur_member_of(l, id)]
               : nullptr;
}

type_id_t lw_c_const_type(const lower_t *l, const c_const_t *value) {
    return value->kind == C_CONST_TEXT ? TYPE_STR : type_find_c(&l->check->types, value->type);
}

ir_val_t lw_emit_const_int(lower_t *l, type_id_t type, uint64_t bits) {
    ir_inst_t in = {.op = IR_CONST_INT, .tok_op = TOK_EOF, .type = type, .aux_type = TYPE_NONE,
                    .ival = bits};
    return lw_emit_inst(l, in, true);
}

ir_val_t lw_emit_const_float(lower_t *l, type_id_t type, double value) {
    ir_inst_t in = {.op = IR_CONST_FLOAT, .tok_op = TOK_EOF, .type = type, .aux_type = TYPE_NONE,
                    .fval = value};
    return lw_emit_inst(l, in, true);
}

ir_val_t lw_lower_c_const(lower_t *l, const c_const_t *value, type_id_t type) {
    switch (value->kind) {
    case C_CONST_TEXT: {
        ir_inst_t in = {.op = IR_CONST_STR, .tok_op = TOK_EOF, .type = TYPE_STR,
                        .aux_type = TYPE_NONE, .str_id = lw_intern_string(l, value->text)};
        return lw_emit_inst(l, in, true);
    }
    case C_CONST_FLOAT:
        return lw_emit_const_float(l, type, value->number);
    case C_CONST_INT:
        break;
    }
    if (type == TYPE_BOOL) {
        return lw_emit_const_bool(l, value->bits != 0);
    }
    if (type_is_float(type)) {
        /* An integer for a parameter of a type with a decimal point. */
        bool is_signed = type_is_signed_int(l->mod->c->types.items[value->type].num);
        return lw_emit_const_float(l, type,
                                   is_signed ? (double)(int64_t)value->bits : (double)value->bits);
    }
    return lw_emit_const_int(l, type, value->bits);
}

ir_val_t lw_emit_zero(lower_t *l, type_id_t type) {
    return type == TYPE_BOOL     ? lw_emit_const_bool(l, false)
           : type_is_float(type) ? lw_emit_const_float(l, type, 0)
                                 : lw_emit_const_int(l, type, 0);
}

/*
 * Adds what `&name` in argument `arg` is about. The address that C gets belongs to the variable:
 * some libraries note it, and compare it in the next call.
 */
static bool add_ref(lower_t *l, node_id_t name, uint32_t arg, bool is_out) {
    symbol_id_t id = lw_cur_symbol_of(l, name);
    const symbol_t *sym = &l->check->names.symbols.items[id];
    type_id_t type = lw_cur_type_of(l, name);
    bool own = sym->fn == l->inst->key.fn.node && sym->slot.index < l->inst->nslots &&
               l->inst->slot_types[sym->slot.index] == type;
    ir_slot_id_t slot = own ? sym->slot.index : lw_alloc_temp_slot(l, type);
    if (!array_push(l->arena, &l->fn->c_refs,
                    ((ir_c_ref_t){.arg = arg, .slot = slot, .is_out = is_out}))) {
        l->oom = true;
    }
    return !l->oom;
}

/* Part `i` of what the call returned, which is all of it unless that is a tuple. */
static ir_val_t part_of(lower_t *l, ir_val_t result, type_id_t type, uint32_t i) {
    const tuple_sig_t *parts = type_tuple_sig(&l->check->types, type);
    if (parts == nullptr) {
        return result;
    }
    ir_inst_t in = {.op = IR_TUPLE_GET, .tok_op = TOK_EOF, .type = parts->elems[i],
                    .aux_type = type, .field_get = {.base = result, .field_index = i}};
    return lw_emit_inst(l, in, true);
}

ir_val_t lw_lower_c_call(lower_t *l, node_id_t id) {
    const ast_t *ast = lw_cur_ast(l);
    const ast_node_t *node = ast_get(ast, id);
    uint32_t index = lw_cur_member_of(l, id);
    const c_fn_t *fn = &l->mod->c->fns.items[index];
    node_list_t nodes = ast_kids(ast, id);
    ir_val_t *vals = arena_alloc(l->arena, (nodes.len + 1) * sizeof *vals);
    if (vals == nullptr) {
        l->oom = true;
        return IR_VAL_NONE;
    }
    ir_inst_t in = {.op = IR_CCALL, .tok_op = TOK_EOF, .type = lw_cur_type_of(l, node->a),
                    .aux_type = TYPE_NONE, .ccall = {.fn = index, .arg_count = nodes.len}};
    for (uint32_t i = 0; i < nodes.len; i++) {
        const ast_node_t *arg = ast_get(ast, nodes.items[i]);
        bool is_ref = arg->kind == AST_UNARY && arg->op == TOK_AMP;
        vals[i] = lw_lower_expr(l, is_ref ? arg->a : nodes.items[i]);
        if (l->oom || l->error != nullptr) {
            return IR_VAL_NONE;
        }
        in.ccall.sets_lists = in.ccall.sets_lists || (!is_ref && !fn->params[i].to_const &&
                                                      type_is_list(&l->check->types,
                                                                   lw_cur_type_of(l, nodes.items[i])));
    }
    /* The arguments may have calls in them, which use the same lists. */
    in.ccall.arg_start = (uint32_t)l->fn->args.len;
    in.ccall.ref_start = (uint32_t)l->fn->c_refs.len;
    for (uint32_t i = 0; i < nodes.len; i++) {
        const ast_node_t *arg = ast_get(ast, nodes.items[i]);
        if (!array_push(l->arena, &l->fn->args, vals[i])) {
            l->oom = true;
            return IR_VAL_NONE;
        }
        if (arg->kind == AST_UNARY && arg->op == TOK_AMP) {
            in.ccall.ref_count++;
            if (!add_ref(l, arg->a, i, !fn->params[i].to_const)) {
                return IR_VAL_NONE;
            }
        }
    }
    ir_val_t result = lw_emit_inst(l, in, in.type != TYPE_UNIT);

    bool returns = l->mod->c->types.items[fn->ret.type].kind != C_VOID;
    ir_val_t value = returns ? part_of(l, result, in.type, 0) : IR_VAL_NONE;
    uint32_t next = returns ? 1 : 0;
    for (uint32_t r = 0; r < in.ccall.ref_count && !l->oom; r++) {
        ir_c_ref_t ref = l->fn->c_refs.items[in.ccall.ref_start + r];
        if (ref.is_out) {
            node_id_t name = ast_get(ast, nodes.items[ref.arg])->a;
            lw_store_symbol(l, lw_cur_symbol_of(l, name), part_of(l, result, in.type, next++));
        }
    }
    if (!fn->ret.is_text) {
        return value;
    }
    ir_inst_t text = {.op = IR_RTCALL, .tok_op = TOK_EOF, .type = lw_cur_type_of(l, id),
                      .aux_type = TYPE_NONE,
                      .rtcall = {.id = rtcall_find(STR("c_text")), .nargs = 1, .args = {value}}};
    return lw_emit_inst(l, text, true);
}
