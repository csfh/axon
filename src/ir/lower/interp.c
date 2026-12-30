/*
 * ir/lower/interp.c - Text that is made of parts: interpolated strings, and sums of texts.
 *
 * Both become one IR_STR_BUILD with all of the parts, also where they are nested, as in
 * `s + "{i}, " + name`. So no text is made just to be copied into the next one, and a string
 * that is added to (IR_F_MOVED) is the first part of the only one.
 */

#include "ir/lower/internal.h"

static bool add_parts(lower_t *l, node_id_t id, type_id_t type, ir_str_part_array_t *parts);

static bool add_part(lower_t *l, ir_str_part_array_t *parts, ir_str_part_t part) {
    if (!array_push(l->arena, parts, part)) {
        l->oom = true;
    }
    return !l->oom && l->error == nullptr;
}

/* Adds the pieces of an interpolated string of type `type`. */
static bool add_pieces(lower_t *l, node_id_t id, type_id_t type, ir_str_part_array_t *parts) {
    const interp_info_t *info = check_interp_of(l->check, id);
    const interp_instance_t *inst_info = check_interp_instance(l->check, l->inst->id, id);
    if (info == nullptr || inst_info == nullptr) {
        lw_fail(l, "missing interpolation info for string #%" PRIu32, id);
        return false;
    }
    for (uint32_t i = 0; i < info->npieces; i++) {
        const interp_piece_t *p = &info->pieces[i];
        if (!p->is_hole) {
            uint32_t sid = lw_intern_string(l, p->text);
            if (!add_part(l, parts, (ir_str_part_t){.str_id = sid, .json = TYPE_NONE})) {
                return false;
            }
            continue;
        }
        const interp_hole_types_t *ht = &inst_info->holes[i];
        const ast_t *saved_ast = l->hole_ast;
        const symbol_id_t *saved_sym = l->hole_symbols;
        const shape_id_t *saved_shape = l->hole_shapes;
        const uint32_t *saved_flags = l->hole_flags;
        const uint32_t *saved_members = l->hole_members;
        const type_id_t *saved_types = l->hole_types;
        const instance_id_t *saved_targets = l->hole_targets;
        const fn_conv_array_t *saved_convs = l->hole_convs;
        uint32_t saved_count = l->hole_count;

        l->hole_ast = &p->hole_ast;
        l->hole_symbols = p->symbol_of;
        l->hole_shapes = p->shape_of;
        l->hole_flags = p->flags;
        l->hole_members = p->member_of;
        l->hole_types = ht->types;
        l->hole_targets = ht->targets;
        l->hole_convs = &ht->convs;
        l->hole_count = ht->count;

        bool ok = false;
        if (ht->expr_type == type) {
            ok = add_parts(l, p->hole_expr, type, parts);
        } else {
            ir_val_t hv = lw_lower_expr(l, p->hole_expr);
            ok = add_part(l, parts, (ir_str_part_t){.is_hole = true, .val = hv,
                                                    .type = ht->expr_type, .json = TYPE_NONE});
        }

        l->hole_ast = saved_ast;
        l->hole_symbols = saved_sym;
        l->hole_shapes = saved_shape;
        l->hole_flags = saved_flags;
        l->hole_members = saved_members;
        l->hole_types = saved_types;
        l->hole_targets = saved_targets;
        l->hole_convs = saved_convs;
        l->hole_count = saved_count;

        if (!ok) {
            return false;
        }
    }
    return true;
}

/* Adds the parts that the text `id` of type `type` is made of. */
static bool add_parts(lower_t *l, node_id_t id, type_id_t type, ir_str_part_array_t *parts) {
    const ast_t *ast = lw_cur_ast(l);
    const ast_node_t *node = ast_get(ast, id);
    while (node != nullptr && node->kind == AST_GROUP) {
        id = node->a;
        node = ast_get(ast, id);
    }
    if (node != nullptr && node->kind == AST_BINARY && node->op == TOK_PLUS &&
        lw_cur_type_of(l, node->a) == type) {
        return add_parts(l, node->a, type, parts) && add_parts(l, node->b, type, parts);
    }
    if (node != nullptr && (node->kind == AST_STRING || node->kind == AST_BYTES) &&
        lw_cur_type_of(l, id) == type && l->hole_ast == nullptr &&
        check_interp_of(l->check, id) != nullptr) {
        return add_pieces(l, id, type, parts);
    }
    ir_val_t v = lw_lower_expr(l, id);
    return add_part(l, parts,
                    (ir_str_part_t){.is_hole = true, .val = v, .type = type, .json = TYPE_NONE});
}

static ir_val_t build(lower_t *l, type_id_t type, const ir_str_part_array_t *parts) {
    if (parts->len == 1 && parts->items[0].is_hole && parts->items[0].type == type) {
        return parts->items[0].val; /* "{s}" */
    }
    uint32_t start = (uint32_t)l->fn->str_parts.len;
    for (size_t i = 0; i < parts->len; i++) {
        if (!array_push(l->arena, &l->fn->str_parts, parts->items[i])) {
            l->oom = true;
            return IR_VAL_NONE;
        }
    }
    ir_inst_t in = {
        .op = IR_STR_BUILD,
        .tok_op = TOK_EOF,
        .type = type,
        .aux_type = TYPE_NONE,
        .str_build = {
            .part_start = start,
            .part_count = (uint32_t)parts->len,
            .kind = IR_ALLOC_NONE,
            .scope_id = UINT32_MAX,
        },
    };
    return lw_emit_inst(l, in, true);
}

ir_val_t lw_lower_interp_string(lower_t *l, node_id_t id) {
    const ast_node_t *node = ast_get(l->check->ast, id);
    type_id_t type = node != nullptr && node->kind == AST_BYTES     ? TYPE_BYTES
                     : node != nullptr && node->kind == AST_LOCATOR ? TYPE_LOCATOR
                                                                    : TYPE_STR;
    ir_str_part_array_t parts = {0};
    return add_pieces(l, id, type, &parts) ? build(l, type, &parts) : IR_VAL_NONE;
}

ir_val_t lw_lower_text_sum(lower_t *l, node_id_t id, type_id_t type) {
    ir_str_part_array_t parts = {0};
    return add_parts(l, id, type, &parts) ? build(l, type, &parts) : IR_VAL_NONE;
}

/* Computes the type of a `#` constant expression directly from the AST. */
