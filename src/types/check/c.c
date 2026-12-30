/*
 * types/check/c.c - Calls to C functions, and the constants of C headers.
 *
 * What a C function takes and returns is in the table made of its header (cheader/cheader.h).
 * An argument has to be of the type that stands for the C one: xo converts nothing. But a number
 * that the program writes out, or that comes from the header, takes the type that C wants.
 */

#include "types/check/internal.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>

#include "cheader/cheader.h"
#include "modules/loader.h"

static const c_table_t *c_table(const checker_t *k) {
    return k->c->types.c;
}

const c_const_t *ck_c_const(const checker_t *k, node_id_t id) {
    return (k->c->names.flags[id] & RESOLVE_F_C_CONST) != 0
               ? &c_table(k)->consts.items[k->c->names.member_of[id]]
               : nullptr;
}

type_id_t ck_c_const_type(checker_t *k, const c_const_t *value) {
    return value->kind == C_CONST_TEXT ? TYPE_STR : type_of_c(&k->c->types, value->type);
}

bool ck_c_const_is_int(const checker_t *k, node_id_t id) {
    const c_const_t *value = ck_c_const(k, id);
    if (value == nullptr || value->kind != C_CONST_INT) {
        return false;
    }
    const c_type_t *type = &c_table(k)->types.items[value->type];
    return type->kind == C_NUM && type_is_int(type->num);
}

bool ck_c_const_is_number(const checker_t *k, node_id_t id) {
    const c_const_t *value = ck_c_const(k, id);
    return value != nullptr && (value->kind == C_CONST_FLOAT || ck_c_const_is_int(k, id));
}

bool ck_c_const_fits(const checker_t *k, const c_const_t *value, type_id_t type) {
    if (value->kind == C_CONST_FLOAT) {
        return type == TYPE_F64 || !isfinite(value->number) || isfinite((float)value->number);
    }
    type_id_t own = c_table(k)->types.items[value->type].num;
    if (type_is_float(type)) {
        bool below = type_is_signed_int(own) && (int64_t)value->bits < 0;
        return type_float_holds(type, below ? 0 - value->bits : value->bits);
    }
    const type_t *want = type_get(&k->c->types, type);
    if (type_is_signed_int(own) && (int64_t)value->bits < 0) {
        return want->is_signed && (int64_t)value->bits >= -((int64_t)1 << (want->bits - 1));
    }
    unsigned bits = want->is_signed ? want->bits - 1u : want->bits;
    return bits == 64 || value->bits < (uint64_t)1 << bits;
}

/* The constant at the bottom of `id`, for which ck_c_const_is_int() holds, or NULL. */
static const c_const_t *const_below(const checker_t *k, node_id_t id) {
    node_id_t at = ck_int_literal(k, id);
    return at == NODE_NONE ? nullptr : ck_c_const(k, at);
}

literal_rank_t ck_literal_rank(const checker_t *k, node_id_t id) {
    node_id_t at = ck_number_literal(k, id);
    if (at == NODE_NONE) {
        return RANK_VALUE;
    }
    bool in_header = ck_c_const(k, at) != nullptr;
    if (ck_int_literal(k, id) == NODE_NONE) {
        return in_header ? RANK_C_FLOAT : RANK_DECIMAL;
    }
    return in_header ? RANK_C_CONST : RANK_LITERAL;
}

type_id_t ck_c_const_pair(checker_t *k, node_id_t a, node_id_t b) {
    return type_wider_int(&k->c->types, ck_c_const_type(k, const_below(k, a)),
                          ck_c_const_type(k, const_below(k, b)));
}

/* Checks the written integer `id` as the pointer type `type`: only 0 is one. */
type_id_t ck_check_null(checker_t *k, node_id_t id, type_id_t type) {
    node_id_t at = ck_int_literal(k, id);
    literal_val_t value = {0};
    if (at != id || ck_c_const(k, id) != nullptr ||
        type_eval_literal(k->c->ast, id, false, TYPE_NONE, &value) != LITERAL_OK || value.u != 0) {
        REPORT(k, id, "the only number that can stand for a pointer is 0, which is NULL");
        type = TYPE_ERROR;
    }
    ck_set_type(k, id, type);
    return type;
}

/*
 * Checks `id` as a number of the type `want` that C takes, if the program writes it out: a
 * literal, a constant of a header, or for integers also several of them with operators between.
 * TYPE_NONE for anything else, which is then not checked.
 */
static type_id_t check_written(checker_t *k, node_id_t id, type_id_t want) {
    const ast_t *ast = k->c->ast;
    const ast_node_t *node = ast_get(ast, id);
    if (node == nullptr || (k->c->names.flags[id] & (RESOLVE_F_TOO_DEEP | RESOLVE_F_REJECTED)) != 0) {
        return TYPE_NONE;
    }
    if (ck_adopts(k, id, want)) {
        return ck_check_literal_as(k, id, want);
    }
    if (!type_is_int(want)) {
        return TYPE_NONE;
    }
    type_id_t type = TYPE_NONE;
    if (node->kind == AST_GROUP) {
        type = check_written(k, node->a, want);
    } else if (node->kind == AST_BINARY) {
        op_class_t cls = ck_binary_class((token_kind_t)node->op);
        if ((cls == OPS_ARITH || cls == OPS_INT) && ck_is_written_int(k, id)) {
            type_id_t left = check_written(k, node->a, want);
            type_id_t right = check_written(k, node->b, want);
            type = left == TYPE_ERROR || right == TYPE_ERROR ? TYPE_ERROR : want;
        }
    }
    if (type != TYPE_NONE) {
        ck_set_type(k, id, type);
    }
    return type;
}

type_id_t ck_check_c_number(checker_t *k, node_id_t id, type_id_t want) {
    type_id_t type = check_written(k, id, want);
    return type != TYPE_NONE ? type : ck_check_expr(k, id);
}

bool ck_is_written_int(const checker_t *k, node_id_t id) {
    const ast_node_t *node = ast_get(k->c->ast, id);
    if (ck_int_literal(k, id) != NODE_NONE) {
        return true;
    }
    if (node == nullptr || (node->kind != AST_BINARY && node->kind != AST_GROUP)) {
        return false;
    }
    return ck_is_written_int(k, node->a) &&
           (node->kind == AST_GROUP || ck_is_written_int(k, node->b));
}

/* One argument of the call `call` that is being checked. */
typedef struct c_arg_t {
    const c_fn_t *fn;
    str_t name; /* of the function, as in the program */
    uint32_t number;
    c_use_t use;
    type_id_t want; /* what stands for its type in xo */
} c_arg_t;

/* Reports that argument `arg` at `at` has the type `type`, which C does not take. */
static type_id_t report_arg(checker_t *k, node_id_t at, const c_arg_t *arg, type_id_t type,
                            const char *hint) {
    char got[64];
    char want[64];
    REPORT(k, at, "'%.*s' takes %s as argument %" PRIu32 ", got %s%s", STR_ARG(arg->name),
           type_name(&k->c->types, arg->want, want, sizeof want), arg->number,
           type_name(&k->c->types, type, got, sizeof got), hint);
    return TYPE_ERROR;
}

/* Whether C can use a value of `type` as it is in memory. */
static bool is_c_value(const checker_t *k, type_id_t type) {
    const type_table_t *types = &k->c->types;
    return type_is_numeric(type) || type == TYPE_BOOL || type_is_c_ptr(types, type) ||
           (type_is_shape(types, type) &&
            k->c->names.shapes.items[type_shape_id(types, type)].is_c);
}

/* Checks `&name`, which has to be what the pointer type `arg->want` points to. */
static type_id_t check_ref(checker_t *k, node_id_t id, const c_arg_t *arg) {
    type_table_t *types = &k->c->types;
    node_id_t at = ast_get(k->c->ast, id)->a;
    symbol_id_t symbol = k->c->names.symbol_of[at];
    if (symbol == SYMBOL_NONE) {
        return TYPE_ERROR; /* reported */
    }
    const symbol_t *sym = &k->c->names.symbols.items[symbol];
    str_t name = sym->name;
    if (!type_is_c_ptr(types, arg->want)) {
        char want[64];
        REPORT(k, id, "'%.*s' takes %s as argument %" PRIu32 ", not a pointer: leave out '&'",
               STR_ARG(arg->name), type_name(types, arg->want, want, sizeof want), arg->number);
        return TYPE_ERROR;
    }
    const c_type_t *target =
        &types->c->types.items[types->c->types.items[type_get(types, arg->want)->c_type].of];
    type_id_t held = type_c_target(types, arg->want);
    type_id_t type = sym->fn == k->inst->key.fn.node && sym->fn_value == NODE_NONE &&
                             sym->kind != BIND_HASH
                         ? k->inst->slot_types[sym->slot.index]
                         : ck_symbol_type(k, symbol);
    if (sym->from_c && (type == TYPE_NONE || type == TYPE_ERROR)) {
        /* The first call that gets it decides its type. */
        const c_record_t *record =
            target->kind == C_RECORD ? &types->c->records.items[target->of] : nullptr;
        if (held == TYPE_NONE && record != nullptr && record->why_not != nullptr) {
            REPORT(k, id, "'%.*s' cannot be a value, because %s", STR_ARG(record->name),
                   record->why_not);
            return TYPE_ERROR;
        }
        if (held == TYPE_NONE || held == TYPE_UNIT) {
            REPORT(k, id,
                   held == TYPE_UNIT
                       ? "'%.*s' takes a pointer to anything here, so '%.*s' has no type: give it a "
                         "value where it is declared"
                       : "'%.*s' takes a pointer to something here that C does not describe, so "
                         "'%.*s' cannot hold it",
                   STR_ARG(arg->name), STR_ARG(name));
            return TYPE_ERROR;
        }
        type = held;
        k->inst->slot_types[sym->slot.index] = type;
        ck_set_type(k, sym->decl, type);
    }
    ck_set_type(k, at, type);
    if (type == TYPE_UNKNOWN) {
        ck_saw_unknown(k);
    }
    if (type == TYPE_NONE || type_is_sentinel(type)) {
        return type == TYPE_NONE ? TYPE_ERROR : type;
    }
    bool to_any = target->kind == C_PTR && types->c->types.items[target->of].kind == C_VOID;
    if (type == held || (held == TYPE_UNIT && is_c_value(k, type)) ||
        (to_any && type_is_c_ptr(types, type))) {
        return arg->want;
    }
    char got[64];
    char want[64];
    REPORT(k, id, "'%.*s' takes a pointer to %s as argument %" PRIu32 ", but '%.*s' is %s",
           STR_ARG(arg->name),
           target->kind == C_NUM ? type_name(types, held, want, sizeof want) : target->name,
           arg->number, STR_ARG(name),
           type_name(types, type, got, sizeof got));
    return TYPE_ERROR;
}

/* Whether the list or text `type` can be passed for a pointer to `target`. */
static bool elements_fit(checker_t *k, type_id_t type, const c_type_t *target, type_id_t held) {
    const type_table_t *types = &k->c->types;
    if (type_is_list(types, type)) {
        type_id_t elem = type_list_elem(types, type);
        return elem == held || (target->kind == C_VOID && is_c_value(k, elem));
    }
    return (type == TYPE_STR || type == TYPE_BYTES) &&
           (target->kind == C_VOID || held == TYPE_I8 || held == TYPE_UI8);
}

/* Checks a list that the program writes out, `[1, 2]`, where C wants elements of type `held`. */
static type_id_t check_list_arg(checker_t *k, node_id_t id, type_id_t held) {
    node_list_t elems = ast_kids(k->c->ast, id);
    type_id_t result = type_list(&k->c->types, held);
    if (result == TYPE_NONE) {
        ck_set_oom(k);
        return TYPE_ERROR;
    }
    for (uint32_t i = 0; i < elems.len; i++) {
        type_id_t type = type_is_c_ptr(&k->c->types, held) &&
                                 ck_int_literal(k, elems.items[i]) != NODE_NONE
                             ? ck_check_null(k, elems.items[i], held)
                             : ck_check_c_number(k, elems.items[i], held);
        if (type == TYPE_UNKNOWN) {
            ck_saw_unknown(k);
        } else if (type != TYPE_ERROR && type != held) {
            char got[64];
            char want[64];
            REPORT(k, elems.items[i], "list element has type %s, expected %s",
                   type_name(&k->c->types, type, got, sizeof got),
                   type_name(&k->c->types, held, want, sizeof want));
            type = TYPE_ERROR;
        }
        if (type_is_sentinel(type) && result != TYPE_ERROR) {
            result = type;
        }
    }
    ck_set_type(k, id, result);
    return result;
}

/* Checks the argument at `id`. Returns TYPE_ERROR if it does not fit. */
static type_id_t check_arg(checker_t *k, node_id_t id, const c_arg_t *arg) {
    type_table_t *types = &k->c->types;
    const ast_node_t *node = ast_get(k->c->ast, id);
    if (node != nullptr && node->kind == AST_UNARY && node->op == TOK_AMP) {
        type_id_t type = check_ref(k, id, arg);
        ck_set_type(k, id, type);
        return type;
    }
    if (!type_is_c_ptr(types, arg->want)) {
        type_id_t type = ck_check_c_number(k, id, arg->want);
        if (type_is_sentinel(type) || type == arg->want) {
            return type;
        }
        char hint[64] = "";
        if (type_is_numeric(type) && type_is_numeric(arg->want)) {
            char want[32];
            snprintf(hint, sizeof hint, ": cast it with <%s>", ck_tname(k, arg->want, want));
        }
        return report_arg(k, id, arg, type, hint);
    }
    if (ck_int_literal(k, id) != NODE_NONE) {
        return ck_check_null(k, id, arg->want);
    }
    type_id_t held = type_c_target(types, arg->want);
    const c_type_t *target =
        &types->c->types.items[types->c->types.items[type_get(types, arg->want)->c_type].of];
    bool is_written_list = node != nullptr && node->kind == AST_LIST && held != TYPE_NONE &&
                           held != TYPE_UNIT;
    type_id_t type = is_written_list ? check_list_arg(k, id, held) : ck_check_expr(k, id);
    if (type_is_sentinel(type) || type == arg->want) {
        return type;
    }
    if (type_is_c_ptr(types, type)) {
        return target->kind == C_VOID || type_c_target(types, type) == TYPE_UNIT
                   ? type
                   : report_arg(k, id, arg, type, "");
    }
    if (ck_is_callable_type(types, type) && target->kind == C_FN) {
        REPORT(k, id, "C cannot call functions of xo yet: '%.*s' takes one as argument %" PRIu32,
               STR_ARG(arg->name), arg->number);
        return TYPE_ERROR;
    }
    if (!elements_fit(k, type, target, held)) {
        return report_arg(k, id, arg, type,
                          is_c_value(k, type) && (type == held || target->kind == C_VOID)
                              ? ": put it in a variable 'x' and pass '&x'"
                              : "");
    }
    if (!arg->use.to_const && !type_is_list(types, type)) {
        REPORT(k, id,
               "'%.*s' may change what argument %" PRIu32 " points to, but %s never changes: pass "
               "a %s",
               STR_ARG(arg->name), arg->number, type == TYPE_STR ? "a str" : "bytes",
               target->kind == C_VOID ? "pointer or a list"
               : held == TYPE_I8      ? "list of i8"
                                      : "list of ui8");
        return TYPE_ERROR;
    }
    return type;
}

/*
 * The type of everything that the call `id` gives: what the function returns, as C returns it,
 * and the new values of the variables passed with `&` (IR_CCALL in ir/ir/types.h).
 */
static type_id_t all_results(checker_t *k, node_id_t id, const c_fn_t *fn) {
    type_table_t *types = &k->c->types;
    node_list_t args = ast_kids(k->c->ast, id);
    array_t(type_id_t) parts = {0};
    type_id_t ret = type_of_c(types, fn->ret.type);
    bool ok = ret == TYPE_UNIT || array_push(k->c->arena, &parts, ret);
    for (uint32_t i = 0; i < args.len; i++) {
        const ast_node_t *arg = ast_get(k->c->ast, args.items[i]);
        if (arg->kind == AST_UNARY && arg->op == TOK_AMP && !fn->params[i].to_const) {
            ok = ok && array_push(k->c->arena, &parts, k->inst->types[arg->a - k->inst->lo]);
        }
    }
    return !ok              ? TYPE_NONE
           : parts.len == 0 ? TYPE_UNIT
           : parts.len == 1 ? parts.items[0]
                            : type_tuple(types, parts.items, (uint32_t)parts.len);
}

type_id_t ck_check_c_call(checker_t *k, node_id_t id, const ast_node_t *node) {
    const c_fn_t *fn = &c_table(k)->fns.items[k->c->names.member_of[id]];
    const ast_node_t *callee = ast_get(k->c->ast, node->a);
    node_list_t args = ast_kids(k->c->ast, id);
    str_t base = ast_node_text(k->c->ast, callee->a);
    str_t name = ast_node_text(k->c->ast, callee->b);
    /* `sqlite3.open`: the texts are next to each other, but for a line break. */
    str_t both = base.ptr + base.len + 1 == name.ptr
                     ? (str_t){.ptr = base.ptr, .len = base.len + 1 + name.len}
                     : name;
    bool failed = args.len != fn->nparams;
    bool unknown = false;
    for (uint32_t i = 0; i < args.len; i++) {
        type_id_t type;
        if (i < fn->nparams) {
            c_arg_t arg = {.fn = fn, .name = both, .number = i + 1, .use = fn->params[i],
                           .want = type_of_c(&k->c->types, fn->params[i].type)};
            if (arg.want == TYPE_NONE) {
                ck_set_oom(k);
                return TYPE_ERROR;
            }
            type = check_arg(k, args.items[i], &arg);
        } else {
            type = ck_check_expr(k, args.items[i]);
        }
        unknown = unknown || type == TYPE_UNKNOWN;
        failed = failed || type == TYPE_ERROR;
    }
    if (unknown) {
        ck_saw_unknown(k);
    }
    type_id_t type = fn->ret.is_text ? type_option(&k->c->types, TYPE_STR)
                                     : type_of_c(&k->c->types, fn->ret.type);
    if (failed || unknown) {
        return failed ? TYPE_ERROR : type;
    }
    type_id_t all = all_results(k, id, fn);
    if (type == TYPE_NONE || all == TYPE_NONE) {
        ck_set_oom(k);
        return TYPE_ERROR;
    }
    ck_set_type(k, node->a, all);
    return type;
}

/* Whether a value of the type `id` has a pointer of C in it, or with `bytes` also other bytes. */
static bool has_c_part(const checker_t *k, type_id_t id, bool bytes, uint32_t depth) {
    const type_table_t *types = &k->c->types;
    const type_t *type = type_get(types, id);
    if (type == nullptr || depth > 16) {
        return false;
    }
    uint32_t nparts = type_sum_variant_count(types, id);
    for (uint32_t i = 0; i < nparts; i++) {
        if (has_c_part(k, type_sum_variant_type(types, id, i), bytes, depth + 1)) {
            return true;
        }
    }
    switch (type->kind) {
    case TYPE_KIND_C_PTR:
        return true;
    case TYPE_KIND_C_BYTES:
        return bytes || c_has_pointer(types->c, type->c_type);
    case TYPE_KIND_LIST:
        return has_c_part(k, type->elem_type, bytes, depth + 1);
    case TYPE_KIND_MAP: {
        const map_sig_t *map = type_map_sig(types, id);
        return has_c_part(k, map->key, bytes, depth + 1) ||
               has_c_part(k, map->val, bytes, depth + 1);
    }
    case TYPE_KIND_TUPLE: {
        const tuple_sig_t *tuple = type_tuple_sig(types, id);
        for (uint32_t i = 0; i < tuple->nelems; i++) {
            if (has_c_part(k, tuple->elems[i], bytes, depth + 1)) {
                return true;
            }
        }
        return false;
    }
    case TYPE_KIND_FN: {
        fn_sig_t fn = type_fn_sig(types, id);
        for (uint32_t i = 0; i < fn.ncaps; i++) {
            if (has_c_part(k, fn.caps[i], bytes, depth + 1)) {
                return true;
            }
        }
        return false;
    }
    case TYPE_KIND_SHAPE:
        for (uint32_t i = 0; i < k->c->names.shapes.items[type->shape_id].nfields; i++) {
            if (has_c_part(k, check_field_type(k->c, type->shape_id, i), bytes, depth + 1)) {
                return true;
            }
        }
        return false;
    default:
        return false;
    }
}

bool ck_has_c_ptr(const checker_t *k, type_id_t type) {
    return c_table(k) != nullptr && has_c_part(k, type, false, 0);
}

bool ck_has_c_bytes(const checker_t *k, type_id_t type) {
    return c_table(k) != nullptr && has_c_part(k, type, true, 0);
}

bool ck_set_c_field_types(checker_t *k, const shape_info_t *shape, type_id_t *out) {
    type_table_t *types = &k->c->types;
    const c_record_t *record = &types->c->records.items[shape->c_record];
    for (uint32_t i = 0; i < shape->nfields; i++) {
        c_type_id_t type = record->is_union ? record->type : record->fields[i].use.type;
        bool is_bytes = record->is_union || types->c->types.items[type].kind == C_OTHER;
        out[i] = is_bytes ? type_c_bytes(types, type) : type_of_c(types, type);
        if (out[i] == TYPE_NONE) {
            return false;
        }
    }
    /* The parts of a union that have no name are on the way to their fields. */
    for (uint32_t i = 0; record->is_union && i < record->nfields; i++) {
        (void)type_of_c(types, record->fields[i].use.type);
    }
    return !k->c->oom;
}

uint32_t ck_c_record(const checker_t *k, type_id_t type) {
    const type_table_t *types = &k->c->types;
    if (type_is_shape(types, type)) {
        const shape_info_t *shape = &k->c->names.shapes.items[type_shape_id(types, type)];
        return shape->is_c ? shape->c_record : UINT32_MAX;
    }
    if (type_is_c_ptr(types, type)) {
        const c_type_t *target =
            &types->c->types.items[types->c->types.items[type_get(types, type)->c_type].of];
        return target->kind == C_RECORD ? target->of : UINT32_MAX;
    }
    return UINT32_MAX;
}

type_id_t ck_check_c_field(checker_t *k, node_id_t at, uint32_t record, str_t name) {
    c_path_t path;
    const char *error = c_find_field(k->c->arena, c_table(k), record, name, false, &path);
    if (error != nullptr) {
        REPORT(k, at, "%s", error);
        return TYPE_ERROR;
    }
    type_id_t type = type_of_c(&k->c->types, path.field->use.type);
    if (type == TYPE_NONE) {
        ck_set_oom(k);
        return TYPE_ERROR;
    }
    return type;
}

bool ck_can_set_c_field(checker_t *k, node_id_t at, uint32_t record, str_t name) {
    c_path_t path;
    const char *error = c_find_field(k->c->arena, c_table(k), record, name, true, &path);
    if (error != nullptr) {
        REPORT(k, at, "%s", error);
    }
    return error == nullptr;
}

type_id_t ck_check_c_index(checker_t *k, node_id_t id, type_id_t base) {
    type_id_t type = type_c_target(&k->c->types, base);
    uint32_t record = ck_c_record(k, base);
    if (type == TYPE_NONE && record != UINT32_MAX &&
        c_table(k)->records.items[record].why_not != nullptr) {
        REPORT(k, id, "'%.*s' cannot be a value, because %s",
               STR_ARG(c_table(k)->records.items[record].name),
               c_table(k)->records.items[record].why_not);
        return TYPE_ERROR;
    }
    if (type == TYPE_NONE || type == TYPE_UNIT) {
        char name[64];
        REPORT(k, id, "cannot index a value of type %s: xo does not know what it points to",
               type_name(&k->c->types, base, name, sizeof name));
        return TYPE_ERROR;
    }
    return type;
}

type_id_t ck_check_c_field_value(checker_t *k, const shape_info_t *shape,
                                 const shape_member_t *mem, type_id_t want, node_id_t value,
                                 bool is_assign) {
    const type_table_t *types = &k->c->types;
    if (type_is_c_bytes(types, want)) {
        /* The resolver said that no program can set it. */
        (void)ck_check_expr(k, value);
        return TYPE_ERROR;
    }
    if (type_is_c_ptr(types, want) && ck_int_literal(k, value) != NODE_NONE) {
        return ck_check_null(k, value, want);
    }
    type_id_t type = check_written(k, value, want);
    if (type == TYPE_NONE) {
        type = is_assign ? ck_check_effect_rhs(k, value, want) : ck_check_expr_hint(k, value, want);
    }
    if (type == TYPE_UNKNOWN) {
        ck_saw_unknown(k);
    }
    /* A `void *` fits all, as in a call. */
    bool fits = type == want || (type_is_c_ptr(types, type) && type_is_c_ptr(types, want) &&
                                 (type_c_target(&k->c->types, want) == TYPE_UNIT ||
                                  type_c_target(&k->c->types, type) == TYPE_UNIT));
    if (type_is_sentinel(type) || fits) {
        return type_is_sentinel(type) ? type : want;
    }
    char got[64];
    char wanted[64];
    char name[32];
    char hint[96] = "";
    if (type == TYPE_STR && type_is_c_ptr(types, want)) {
        REPORT(k, value,
               "field '%.*s' of the C struct '%.*s' is a %s, which only points to a text: make a "
               "copy that stays there for C, such as with strdup, and free it later",
               STR_ARG(mem->name), STR_ARG(shape->name),
               type_name(types, want, wanted, sizeof wanted));
        return TYPE_ERROR;
    }
    if (type_is_numeric(type) && type_is_numeric(want)) {
        snprintf(hint, sizeof hint, ": cast it with <%s>", ck_tname(k, want, name));
    }
    REPORT(k, value, "field '%.*s' of the C struct '%.*s' has type %s, got %s%s",
           STR_ARG(mem->name), STR_ARG(shape->name), type_name(types, want, wanted, sizeof wanted),
           type_name(types, type, got, sizeof got), hint);
    return TYPE_ERROR;
}
