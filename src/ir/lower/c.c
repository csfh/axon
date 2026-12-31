/*
 * ir/lower/c.c - Lowering of calls to C functions, and of constants of C headers.
 */

#include "ir/lower/internal.h"

#include <stdio.h>
#include <string.h>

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

static ir_val_t emit_text(lower_t *l, str_t text) {
    ir_inst_t in = {.op = IR_CONST_STR, .tok_op = TOK_EOF, .type = TYPE_STR,
                    .aux_type = TYPE_NONE, .str_id = lw_intern_string(l, text)};
    return lw_emit_inst(l, in, true);
}

ir_val_t lw_lower_c_const(lower_t *l, const c_const_t *value, type_id_t type) {
    switch (value->kind) {
    case C_CONST_TEXT:
        return emit_text(l, value->text);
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
    shape_id_t sid = type_shape_id(&l->check->types, type);
    if (sid == SHAPE_NONE) {
        return type == TYPE_BOOL     ? lw_emit_const_bool(l, false)
               : type_is_float(type) ? lw_emit_const_float(l, type, 0)
                                     : lw_emit_const_int(l, type, 0);
    }
    uint32_t nfields = l->check->names.shapes.items[sid].nfields;
    ir_val_t *vals = arena_alloc(l->arena, (nfields + 1) * sizeof *vals);
    if (vals == nullptr) {
        l->oom = true;
        return IR_VAL_NONE;
    }
    for (uint32_t i = 0; i < nfields; i++) {
        vals[i] = lw_emit_zero(l, check_field_type(l->check, sid, i));
    }
    ir_inst_t in = {.op = IR_STRUCT_INIT, .tok_op = TOK_EOF, .type = type, .aux_type = TYPE_NONE,
                    .struct_init = {.shape = sid, .arg_start = (uint32_t)l->fn->args.len,
                                    .arg_count = nfields}};
    for (uint32_t i = 0; i < nfields; i++) {
        if (!array_push(l->arena, &l->fn->args, vals[i])) {
            l->oom = true;
            return IR_VAL_NONE;
        }
    }
    return lw_emit_inst(l, in, true);
}

/* The struct or union of C that `type` points to, or UINT32_MAX. */
static uint32_t record_behind(const lower_t *l, type_id_t type) {
    const type_table_t *types = &l->check->types;
    if (!type_is_c_ptr(types, type)) {
        return UINT32_MAX;
    }
    const c_type_t *target =
        &types->c->types.items[types->c->types.items[type_get(types, type)->c_type].of];
    return target->kind == C_RECORD ? target->of : UINT32_MAX;
}

bool lw_has_c_fields(const lower_t *l, type_id_t type) {
    shape_id_t sid = type_shape_id(&l->check->types, type);
    return sid != SHAPE_NONE ? l->check->names.shapes.items[sid].is_c
                             : record_behind(l, type) != UINT32_MAX;
}

/* The struct or union of C that `type` is, or points to. */
static uint32_t record_of(const lower_t *l, type_id_t type) {
    shape_id_t sid = type_shape_id(&l->check->types, type);
    return sid != SHAPE_NONE ? l->check->names.shapes.items[sid].c_record : record_behind(l, type);
}

type_id_t lw_c_field_type(const lower_t *l, type_id_t base_type, str_t name) {
    c_path_t path;
    return c_find_field(l->arena, l->check->types.c, record_of(l, base_type), name, false,
                        &path) == nullptr
               ? type_find_c(&l->check->types, path.field->use.type)
               : TYPE_NONE;
}

ir_val_t lw_lower_c_field(lower_t *l, ir_val_t base, type_id_t base_type, str_t name,
                          type_id_t type) {
    const c_table_t *table = l->check->types.c;
    shape_id_t sid = type_shape_id(&l->check->types, base_type);
    uint32_t record = record_of(l, base_type);
    c_path_t path;
    const char *error = c_find_field(l->arena, table, record, name, false, &path);
    if (error != nullptr) {
        lw_fail(l, "%s", error);
        return IR_VAL_NONE;
    }
    if (sid == SHAPE_NONE) {
        ir_inst_t in = {.op = IR_C_LOAD, .tok_op = TOK_EOF, .type = type, .aux_type = base_type,
                        .c_mem = {.ptr = base, .index = IR_VAL_NONE, .index_type = TYPE_NONE,
                                  .offset = path.offset, .align = path.align,
                                  .val = IR_VAL_NONE}};
        return lw_emit_inst(l, in, true);
    }
    /* Through the parts without a name, one after the other. */
    for (uint32_t i = 0; i < path.len && !l->oom; i++) {
        const c_record_t *in = &table->records.items[record];
        const c_use_t *use = &in->fields[path.steps[i]].use;
        type_id_t part = type_find_c(&l->check->types, use->type);
        if (in->is_union) {
            ir_inst_t get = {.op = IR_C_MEMBER, .tok_op = TOK_EOF, .type = part,
                             .aux_type = base_type, .unop = {.operand = base}};
            base = lw_emit_inst(l, get, true);
        } else {
            base = lw_emit_field_get(l, base, type_shape_id(&l->check->types, base_type),
                                     path.steps[i], part);
        }
        base_type = part;
        record = table->types.items[use->type].of;
    }
    return base;
}

ir_val_t lw_lower_c_index(lower_t *l, ir_val_t base, type_id_t base_type, ir_val_t index,
                          type_id_t index_type, type_id_t type) {
    const c_table_t *table = l->check->types.c;
    uint32_t size = 0;
    uint32_t align = 0;
    c_layout_of(table, table->types.items[type_get(&l->check->types, base_type)->c_type].of, &size,
                &align);
    ir_inst_t in = {.op = IR_C_LOAD, .tok_op = TOK_EOF, .type = type, .aux_type = base_type,
                    .c_mem = {.ptr = base, .index = index, .index_type = index_type,
                              .stride = size, .align = align, .val = IR_VAL_NONE}};
    return lw_emit_inst(l, in, true);
}

/*
 * Finds the address in memory of C that the target `id` of an assignment names, for `in`: the last
 * pointer on the way to it, and how far from there it is. Returns false if there is no pointer.
 */
static bool find_address(lower_t *l, node_id_t id, ir_inst_t *in) {
    const type_table_t *types = &l->check->types;
    const ast_node_t *at = ast_get(l->check->ast, id);
    if (at->kind != AST_FIELD && at->kind != AST_INDEX) {
        return false;
    }
    type_id_t base = check_type_of(l->check, l->inst->id, at->a);
    if (type_is_c_ptr(types, base)) {
        in->aux_type = base;
        in->c_mem.ptr = lw_lower_expr(l, at->a);
    } else if (at->kind == AST_INDEX || !find_address(l, at->a, in)) {
        return false;
    }
    if (at->kind == AST_INDEX) {
        in->c_mem.index = lw_lower_expr(l, at->b);
        in->c_mem.index_type = check_type_of(l->check, l->inst->id, at->b);
        c_layout_of(types->c, types->c->types.items[type_get(types, base)->c_type].of,
                    &in->c_mem.stride, &in->c_mem.align);
        return true;
    }
    c_path_t path;
    const char *error = c_find_field(l->arena, types->c, record_of(l, base),
                                     ast_node_text(l->check->ast, at->b), false, &path);
    if (error != nullptr) {
        lw_fail(l, "%s", error);
        return true;
    }
    in->c_mem.offset += path.offset;
    if (in->c_mem.align == 0 || path.align < in->c_mem.align) {
        in->c_mem.align = path.align;
    }
    return true;
}

ir_val_t lw_fn_for_c(lower_t *l, ir_val_t val, type_id_t type, type_id_t want) {
    if (!type_is_closure(&l->check->types, type) || !type_is_c_ptr(&l->check->types, want)) {
        return val;
    }
    ir_inst_t in = {.op = IR_C_FN, .tok_op = TOK_EOF, .type = want, .aux_type = type,
                    .unop = {.operand = val}};
    return lw_emit_inst(l, in, true);
}

bool lw_lower_c_store(lower_t *l, const ast_node_t *node) {
    ir_inst_t in = {.op = IR_C_STORE, .tok_op = TOK_EOF, .type = TYPE_UNIT,
                    .c_mem = {.index = IR_VAL_NONE, .index_type = TYPE_NONE}};
    if (!find_address(l, node->a, &in)) {
        return false;
    }
    type_id_t type = TYPE_NONE;
    if (!l->oom && l->error == nullptr) {
        in.c_mem.val = lw_lower_effect_rhs(l, node->b, &type, true);
        in.c_mem.val = lw_fn_for_c(l, in.c_mem.val, type, lw_cur_type_of(l, node->a));
    }
    if (!l->oom && l->error == nullptr) {
        (void)lw_emit_inst(l, in, false);
    }
    return true;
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
               l->inst->slot_types[sym->slot.index] == type &&
               lw_box_type(l, sym->slot.index) == TYPE_NONE;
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

static ir_val_t emit_unit(lower_t *l) {
    ir_inst_t in = {.op = IR_CONST_UNIT, .tok_op = TOK_EOF, .type = TYPE_UNIT,
                    .aux_type = TYPE_NONE};
    return lw_emit_inst(l, in, true);
}

static ir_val_t emit_rtcall(lower_t *l, const char *name, type_id_t type, const ir_val_t *args,
                            uint32_t nargs) {
    ir_inst_t in = {.op = IR_RTCALL, .tok_op = TOK_EOF, .type = type, .aux_type = TYPE_NONE,
                    .rtcall = {.id = rtcall_find(str_from_cstr(name)), .nargs = nargs}};
    for (uint32_t i = 0; i < nargs; i++) {
        in.rtcall.args[i] = args[i];
    }
    return lw_emit_inst(l, in, true);
}

/* The option `type` for the pointer `ptr` that C returned: `none` if it is NULL. */
static ir_val_t option_of(lower_t *l, ir_val_t ptr, type_id_t type) {
    type_id_t held = type_option_elem(&l->check->types, type);
    ir_slot_id_t slot = lw_alloc_temp_slot(l, type);
    ir_block_id_t null_bb = lw_new_block(l, "c.null");
    ir_block_id_t some_bb = lw_new_block(l, "c.some");
    ir_block_id_t done_bb = lw_new_block(l, "c.found");
    lw_emit_cond_br(l, lw_emit_binop(l, TOK_EQ_EQ, held, TYPE_BOOL, ptr, lw_emit_zero(l, held)),
                    null_bb, some_bb);
    l->cur_bb = null_bb;
    lw_emit_store_slot(l, slot, lw_emit_union_wrap(l, emit_unit(l), TYPE_UNIT, type, 1));
    lw_emit_br(l, done_bb);
    l->cur_bb = some_bb;
    lw_emit_store_slot(l, slot, lw_emit_union_wrap(l, ptr, held, type, 0));
    lw_emit_br(l, done_bb);
    l->cur_bb = done_bb;
    return lw_emit_load_slot(l, slot, type);
}

/* Calls the C function `id` with `vals`. Returns what the call gives if it gets that far. */
static ir_val_t emit_call(lower_t *l, node_id_t id, const ir_val_t *vals, type_id_t type) {
    const ast_t *ast = lw_cur_ast(l);
    const ast_node_t *node = ast_get(ast, id);
    uint32_t index = lw_cur_member_of(l, id);
    const c_fn_t *fn = &l->mod->c->fns.items[index];
    node_list_t nodes = ast_kids(ast, id);
    ir_inst_t in = {.op = IR_CCALL, .tok_op = TOK_EOF, .type = lw_cur_type_of(l, node->a),
                    .aux_type = TYPE_NONE,
                    .ccall = {.fn = index, .arg_count = nodes.len,
                              .arg_start = (uint32_t)l->fn->args.len,
                              .ref_start = (uint32_t)l->fn->c_refs.len}};
    for (uint32_t i = 0; i < nodes.len; i++) {
        const ast_node_t *arg = ast_get(ast, nodes.items[i]);
        if (!array_push(l->arena, &l->fn->args, vals[i])) {
            l->oom = true;
            return IR_VAL_NONE;
        }
        if (arg->kind == AST_UNARY && arg->op == TOK_AMP) {
            in.ccall.ref_count++;
            if (!add_ref(l, arg->a, i, !c_is_const(l->mod->c, fn->params[i].type))) {
                return IR_VAL_NONE;
            }
        } else if (!c_is_const(l->mod->c, fn->params[i].type) &&
                   type_is_list(&l->check->types, lw_cur_type_of(l, nodes.items[i]))) {
            in.ccall.sets_lists = true;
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
            lw_change_symbol(l, lw_cur_symbol_of(l, name), part_of(l, result, in.type, next++));
        }
    }
    return fn->ret.is_text                              ? emit_rtcall(l, "c_text", type, &value, 1)
           : type_is_option(&l->check->types, type) ? option_of(l, value, type)
                                                    : value;
}

/* Whether the text `id` is spelled out in the program, without a NUL in it. */
static bool is_plain_text(const lower_t *l, node_id_t id) {
    const ast_t *ast = lw_cur_ast(l);
    str_t text = {0};
    return ast_get(ast, id)->kind == AST_STRING &&
           (l->hole_ast != nullptr || check_interp_of(l->check, id) == nullptr) &&
           type_decode_string(l->arena, ast, id, &text) == STRING_OK &&
           (text.len == 0 || memchr(text.ptr, '\0', text.len) == nullptr);
}

ir_val_t lw_lower_c_call(lower_t *l, node_id_t id) {
    const ast_t *ast = lw_cur_ast(l);
    const c_fn_t *fn = &l->mod->c->fns.items[lw_cur_member_of(l, id)];
    node_list_t nodes = ast_kids(ast, id);
    ir_val_t *vals = arena_alloc(l->arena, (nodes.len + 1) * sizeof *vals);
    if (vals == nullptr) {
        l->oom = true;
        return IR_VAL_NONE;
    }
    for (uint32_t i = 0; i < nodes.len; i++) {
        const ast_node_t *arg = ast_get(ast, nodes.items[i]);
        bool is_ref = arg->kind == AST_UNARY && arg->op == TOK_AMP;
        vals[i] = lw_lower_expr(l, is_ref ? arg->a : nodes.items[i]);
        if (l->check->calls_back && l->error == nullptr && !l->oom) {
            vals[i] = lw_fn_for_c(l, vals[i], lw_cur_type_of(l, nodes.items[i]),
                                  type_find_c(&l->check->types, fn->params[i].type));
        }
        if (l->oom || l->error != nullptr) {
            return IR_VAL_NONE;
        }
    }
    type_id_t type = lw_cur_type_of(l, id);
    if (!type_is_result(&l->check->types, type)) {
        return emit_call(l, id, vals, type);
    }

    /* A text that may have a NUL in it: C would see only what is before that. */
    type_id_t ok = type_result_sig(&l->check->types, type)->ok;
    ir_slot_id_t slot = lw_alloc_temp_slot(l, type);
    ir_block_id_t bad_bb = lw_new_block(l, "c.nul");
    ir_block_id_t done_bb = lw_new_block(l, "c.done");
    for (uint32_t i = 0; i < nodes.len && !l->oom; i++) {
        if (!fn->params[i].is_text || lw_cur_type_of(l, nodes.items[i]) != TYPE_STR ||
            is_plain_text(l, nodes.items[i])) {
            continue;
        }
        ir_block_id_t next_bb = lw_new_block(l, "c.text");
        ir_val_t args[3] = {vals[i], lw_emit_const_int(l, TYPE_UI8, 0),
                            lw_emit_const_int(l, TYPE_I64, 0)};
        ir_val_t found = emit_rtcall(l, "str_find_byte", TYPE_I64, args, 3);
        lw_emit_cond_br(l, lw_emit_binop(l, TOK_GT_EQ, TYPE_I64, TYPE_BOOL, found,
                                         lw_emit_const_int(l, TYPE_I64, 0)),
                        bad_bb, next_bb);
        l->cur_bb = next_bb;
    }
    ir_val_t value = emit_call(l, id, vals, ok);
    if (l->oom || l->error != nullptr) {
        return IR_VAL_NONE;
    }
    lw_emit_store_slot(l, slot,
                       lw_emit_union_wrap(l, ok == TYPE_UNIT ? emit_unit(l) : value, ok, type, 0));
    lw_emit_br(l, done_bb);
    l->cur_bb = bad_bb;
    const ast_node_t *callee = ast_get(ast, ast_get(ast, id)->a);
    str_t base = ast_node_text(ast, callee->a);
    str_t name = ast_node_text(ast, callee->b);
    size_t room = base.len + name.len + 64;
    char *problem = arena_alloc(l->arena, room);
    if (problem == nullptr) {
        l->oom = true;
        return IR_VAL_NONE;
    }
    (void)snprintf(problem, room, "the text for %.*s.%.*s has a zero byte in it", STR_ARG(base),
                   STR_ARG(name));
    ir_val_t text = emit_text(l, str_from_cstr(problem));
    lw_emit_store_slot(l, slot, lw_emit_union_wrap(l, text, TYPE_STR, type, 1));
    lw_emit_br(l, done_bb);
    l->cur_bb = done_bb;
    return lw_emit_load_slot(l, slot, type);
}

/* Whether the constant `id` is one that ck_is_written_int() of the checker holds for. */
static bool is_written_int(const lower_t *l, node_id_t id) {
    const ast_node_t *node = ast_get(l->check->ast, id);
    node_id_t lit = NODE_NONE;
    if (lw_c_const(l, id) != nullptr) {
        return type_is_int(lw_c_const_type(l, lw_c_const(l, id)));
    }
    if (node->kind == AST_GROUP) {
        return is_written_int(l, node->a);
    }
    if (node->kind == AST_BINARY) {
        return is_written_int(l, node->a) && is_written_int(l, node->b);
    }
    return type_is_int_literal(l->check->ast, id) ||
           (lw_is_negated_number(l->check->ast, id, &lit) &&
            type_is_int_literal(l->check->ast, lit));
}

ir_val_t lw_lower_c_field_const(lower_t *l, node_id_t id, type_id_t want, type_id_t *type) {
    const ast_node_t *node = ast_get(l->check->ast, id);
    if (node->kind == AST_GROUP) {
        return lw_lower_c_field_const(l, node->a, want, type);
    }
    *type = want;
    if (type_is_c_ptr(&l->check->types, want) && node->kind == AST_NUMBER) {
        return lw_emit_zero(l, want);
    }
    if (type_is_int(want) && node->kind == AST_BINARY && is_written_int(l, id)) {
        type_id_t part = TYPE_NONE;
        ir_val_t left = lw_lower_c_field_const(l, node->a, want, &part);
        ir_val_t right = lw_lower_c_field_const(l, node->b, want, &part);
        return l->oom || l->error != nullptr
                   ? IR_VAL_NONE
                   : lw_emit_binop(l, (token_kind_t)node->op, want, want, left, right);
    }
    return lw_lower_const_expr(l, id, want, type);
}
