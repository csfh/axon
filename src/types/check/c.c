/*
 * types/check/c.c - Calls to C functions, and the constants of C headers.
 *
 * What a C function takes and returns is in the table made of its header (cheader/cheader.h).
 * An argument has to be of the type that stands for the C one: Axon converts nothing. But a number
 * that the program writes out, or that comes from the header, takes the type that C wants.
 */

#include "types/check/internal.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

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

bool ck_may_be_null(const checker_t *k, type_id_t type) {
    const type_table_t *types = &k->c->types;
    return type_is_c_ptr(types, type) ||
           (type_is_option(types, type) && type_is_c_ptr(types, type_option_elem(types, type)));
}

type_id_t ck_check_null(checker_t *k, node_id_t id, type_id_t type) {
    node_id_t at = ck_int_literal(k, id);
    literal_val_t value = {0};
    if (type_is_option(&k->c->types, type)) {
        REPORT(k, id, "a pointer that C returned is an option, and 'none' if it is NULL: match it "
                      "with '|'");
        type = TYPE_ERROR;
    } else if (at != id || ck_c_const(k, id) != nullptr ||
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
    type_id_t want; /* what stands for its type in Axon */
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
        (to_any && type_is_c_ptr(types, type)) ||
        (type_is_c_const(types, arg->want) && type_c_ptr_fits(types, type, held))) {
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

/* Where an expression is: in the file or in a hole of a text. */
typedef struct text_at_t {
    const ast_t *ast;
    const symbol_id_t *symbol_of;
    const uint32_t *flags;
    const uint32_t *member_of;
    /* The function whose types are those of the holes in the expression, or NULL. */
    const fn_instance_t *inst;
    bool in_hole;
} text_at_t;

static bool has_no_nul(const checker_t *k, text_at_t at, node_id_t id, uint32_t depth);

/* has_no_nul() for the name `symbol`, which `inst` has in its frame. */
static bool name_has_no_nul(const checker_t *k, const fn_instance_t *inst, symbol_id_t symbol,
                            uint32_t depth) {
    const resolve_t *names = &k->c->names;
    const symbol_t *sym = &names->symbols.items[symbol];
    if (sym->is_capture) {
        const fn_info_t *fn = &names->fns.items[names->fn_index[sym->fn]];
        for (uint32_t i = 0; i < fn->captures.len; i++) {
            if (fn->captures.items[i].local_sym == symbol) {
                symbol = fn->captures.items[i].root_sym;
            }
        }
        sym = &names->symbols.items[symbol];
        inst = nullptr;
    }
    const ast_t *ast = k->in_hole ? k->main_ast : k->c->ast;
    const ast_node_t *item = ast_get(ast, sym->decl);
    if (sym->assigned || sym->is_capture || item == nullptr || item->kind != AST_BIND_ITEM ||
        ast_get(ast, item->a)->kind != AST_IDENT) {
        return false;
    }
    /* `<main>` runs once, so its types are known. Another outer function can have several. */
    if (inst == nullptr && sym->fn == k->c->instances.items[0]->key.fn.node) {
        inst = k->c->instances.items[0];
    }
    text_at_t at = {.ast = ast,
                    .symbol_of = k->in_hole ? k->main_symbol_of : names->symbol_of,
                    .flags = k->in_hole ? k->main_flags : names->flags,
                    .member_of = k->in_hole ? k->main_member_of : names->member_of,
                    .inst = inst};
    return has_no_nul(k, at, item->b, depth + 1);
}

/*
 * Whether the text `id` can be seen to have no NUL in it: it is written in the program, or is made
 * of such texts and of numbers.
 */
static bool has_no_nul(const checker_t *k, text_at_t at, node_id_t id, uint32_t depth) {
    const ast_node_t *node = ast_get(at.ast, id);
    if (node == nullptr || depth > 32) {
        return false;
    }
    switch (node->kind) {
    case AST_GROUP:
        return has_no_nul(k, at, node->a, depth + 1);
    case AST_NUMBER:
        return true;
    case AST_FIELD: {
        if ((at.flags[id] & RESOLVE_F_C_CONST) == 0) {
            return false;
        }
        const c_const_t *value = &c_table(k)->consts.items[at.member_of[id]];
        return value->kind != C_CONST_TEXT || value->text.len == 0 ||
               memchr(value->text.ptr, '\0', value->text.len) == nullptr;
    }
    case AST_IDENT:
        return at.symbol_of[id] != SYMBOL_NONE &&
               name_has_no_nul(k, at.inst, at.symbol_of[id], depth);
    case AST_STRING:
        break;
    default:
        return false;
    }
    interp_info_t **interps = k->in_hole ? k->main_interp_of : k->c->names.interp_of;
    const interp_info_t *info = at.in_hole ? nullptr : interps[id];
    if (info == nullptr) {
        str_t text = {0};
        return type_decode_string(k->c->arena, at.ast, id, &text) == STRING_OK &&
               (text.len == 0 || memchr(text.ptr, '\0', text.len) == nullptr);
    }
    const interp_instance_t *types = nullptr;
    if (at.inst != nullptr && at.inst->interp_types != nullptr) {
        types = at.inst->interp_types[id - k->c->names.fns.items[at.inst->fn_info].lo];
    }
    for (uint32_t i = 0; i < info->npieces; i++) {
        const interp_piece_t *piece = &info->pieces[i];
        if (!piece->is_hole) {
            if (piece->text.len > 0 &&
                memchr(piece->text.ptr, '\0', piece->text.len) != nullptr) {
                return false;
            }
            continue;
        }
        type_id_t type = types != nullptr ? types->holes[i].expr_type : TYPE_NONE;
        text_at_t hole = {.ast = &piece->hole_ast, .symbol_of = piece->symbol_of,
                          .flags = piece->flags, .member_of = piece->member_of,
                          .inst = at.inst, .in_hole = true};
        if (!type_is_numeric(type) && type != TYPE_BOOL && type != TYPE_DURATION &&
            !has_no_nul(k, hole, piece->hole_expr, depth + 1)) {
            return false;
        }
    }
    return true;
}

/* Whether `id`, an argument that was checked, is a text that may have a NUL in it. */
static bool may_have_nul(const checker_t *k, node_id_t id) {
    const resolve_t *names = &k->c->names;
    text_at_t at = {.ast = k->c->ast, .symbol_of = names->symbol_of, .flags = names->flags,
                    .member_of = names->member_of, .inst = k->inst, .in_hole = k->in_hole};
    return !has_no_nul(k, at, id, 0);
}

/*
 * Checks the value `id` of the type `type`, a function, where C wants the pointer `want` to one:
 * `what` it goes to, for messages. C calls it with the types that the header says, so it becomes a
 * kept function of these. Returns its type, or TYPE_ERROR if it cannot be one.
 */
static type_id_t check_fn_for_c(checker_t *k, node_id_t id, type_id_t type, type_id_t want,
                                const char *what) {
    type_table_t *types = &k->c->types;
    const c_fn_type_t *fn = c_fn_behind(types->c, type_get(types, want)->c_type);
    if (fn->why_not != nullptr) {
        char name[128];
        REPORT(k, id, "%s has the type '%s', which no function of Axon can have yet, because %s", what,
               type_name(types, want, name, sizeof name), fn->why_not);
        return TYPE_ERROR;
    }
    type_id_t *params = ck_alloc_u32(k->c->arena, fn->nparams);
    if (params == nullptr) {
        ck_set_oom(k);
        return TYPE_ERROR;
    }
    bool ok = true;
    for (uint32_t i = 0; i < fn->nparams; i++) {
        params[i] = type_of_c(types, fn->params[i].type);
        ok = ok && params[i] != TYPE_NONE;
    }
    type_id_t ret = type_of_c(types, fn->ret.type);
    type_id_t kept = ok && ret != TYPE_NONE ? type_closure(types, params, fn->nparams, ret)
                                            : TYPE_NONE;
    if (kept == TYPE_NONE) {
        ck_set_oom(k);
        return TYPE_ERROR;
    }
    k->c->calls_back = true;
    bool is_new = true;
    for (size_t i = 0; i < k->for_c.len; i++) {
        is_new = is_new && k->for_c.items[i] != kept;
    }
    if (is_new && !array_push(k->c->arena, &k->for_c, kept)) {
        ck_set_oom(k);
        return TYPE_ERROR;
    }
    type = type_is_closure(types, type) ? ck_unify_callable(k, id, kept, type)
                                        : ck_keep_fns(k, id, type, kept);
    if (type == TYPE_UNKNOWN || type_is_fn_pending(types, type)) {
        ck_saw_unknown(k);
        return TYPE_UNKNOWN;
    }
    return type;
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
        return type_c_ptr_fits(types, type, arg->want) ? type
               : type_c_ptrs_meet(types, type, arg->want)
                   ? report_arg(k, id, arg, type,
                                ": the function may change what is there, and 'const' forbids that")
                   : report_arg(k, id, arg, type, "");
    }
    if (ck_may_be_null(k, type)) {
        return report_arg(k, id, arg, type,
                          ": it is 'none' if C returned NULL, so match it with '|' first");
    }
    if (ck_is_callable_type(types, type) && target->kind == C_FN) {
        char what[96];
        (void)snprintf(what, sizeof what, "argument %" PRIu32 " of '%.*s'", arg->number,
                       STR_ARG(arg->name));
        return check_fn_for_c(k, id, type, arg->want, what);
    }
    if (!elements_fit(k, type, target, held)) {
        return report_arg(k, id, arg, type,
                          is_c_value(k, type) && (type == held || target->kind == C_VOID)
                              ? ": put it in a variable 'x' and pass '&x'"
                              : "");
    }
    if (!c_is_const(types->c, arg->use.type) && !type_is_list(types, type)) {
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
        if (arg->kind == AST_UNARY && arg->op == TOK_AMP &&
            !c_is_const(types->c, fn->params[i].type)) {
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
    bool can_fail = false;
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
            can_fail = can_fail || (type == TYPE_STR && arg.use.is_text &&
                                    may_have_nul(k, args.items[i]));
        } else {
            type = ck_check_expr(k, args.items[i]);
        }
        unknown = unknown || type == TYPE_UNKNOWN;
        failed = failed || type == TYPE_ERROR;
    }
    if (unknown) {
        ck_saw_unknown(k);
    }
    if (failed || unknown) {
        return failed ? TYPE_ERROR : TYPE_UNKNOWN;
    }
    type_id_t type = fn->ret.is_text ? TYPE_STR : type_of_c(&k->c->types, fn->ret.type);
    if (type != TYPE_NONE && (fn->ret.is_text || type_is_c_ptr(&k->c->types, type))) {
        type = type_option(&k->c->types, type);
    }
    if (type != TYPE_NONE && can_fail) {
        type = type_result(&k->c->types, type, TYPE_STR);
    }
    type_id_t all = all_results(k, id, fn);
    if (type == TYPE_NONE || all == TYPE_NONE) {
        ck_set_oom(k);
        return TYPE_ERROR;
    }
    ck_set_type(k, node->a, all);
    return type;
}

/* Whether a value of the type `id` has a pointer of C in it. */
static bool has_c_ptr(const checker_t *k, type_id_t id, uint32_t depth) {
    const type_table_t *types = &k->c->types;
    const type_t *type = type_get(types, id);
    if (type == nullptr || depth > 16) {
        return false;
    }
    uint32_t nparts = type_sum_variant_count(types, id);
    for (uint32_t i = 0; i < nparts; i++) {
        if (has_c_ptr(k, type_sum_variant_type(types, id, i), depth + 1)) {
            return true;
        }
    }
    switch (type->kind) {
    case TYPE_KIND_C_PTR:
        return true;
    case TYPE_KIND_C_BYTES:
        return c_has_pointer(types->c, type->c_type);
    case TYPE_KIND_LIST:
        return has_c_ptr(k, type->elem_type, depth + 1);
    case TYPE_KIND_MAP: {
        const map_sig_t *map = type_map_sig(types, id);
        return has_c_ptr(k, map->key, depth + 1) ||
               has_c_ptr(k, map->val, depth + 1);
    }
    case TYPE_KIND_TUPLE: {
        const tuple_sig_t *tuple = type_tuple_sig(types, id);
        for (uint32_t i = 0; i < tuple->nelems; i++) {
            if (has_c_ptr(k, tuple->elems[i], depth + 1)) {
                return true;
            }
        }
        return false;
    }
    case TYPE_KIND_FN: {
        fn_sig_t fn = type_fn_sig(types, id);
        for (uint32_t i = 0; i < fn.ncaps; i++) {
            if (has_c_ptr(k, fn.caps[i], depth + 1)) {
                return true;
            }
        }
        return false;
    }
    case TYPE_KIND_SHAPE:
        for (uint32_t i = 0; i < k->c->names.shapes.items[type->shape_id].nfields; i++) {
            if (has_c_ptr(k, check_field_type(k->c, type->shape_id, i), depth + 1)) {
                return true;
            }
        }
        return false;
    default:
        return false;
    }
}

bool ck_has_c_ptr(const checker_t *k, type_id_t type) {
    return c_table(k) != nullptr && has_c_ptr(k, type, 0);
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

const char *ck_c_field_not_set(checker_t *k, uint32_t record, str_t name) {
    c_path_t path;
    return c_find_field(k->c->arena, c_table(k), record, name, true, &path);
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
        REPORT(k, id, "cannot index a value of type %s: Axon does not know what it points to",
               type_name(&k->c->types, base, name, sizeof name));
        return TYPE_ERROR;
    }
    return type;
}

/* What messages call the field `name` of the C struct `record`. */
static const char *field_name(checker_t *k, str_t record, str_t name) {
    size_t room = record.len + name.len + 40;
    char *text = arena_alloc(k->c->arena, room);
    if (text == nullptr) {
        ck_set_oom(k);
        return "a field";
    }
    (void)snprintf(text, room, "field '%.*s' of the C struct '%.*s'", STR_ARG(name),
                   STR_ARG(record));
    return text;
}

/* Checks `value`, which goes to `what` of the C type `want`: a field or an element. */
static type_id_t check_stored(checker_t *k, const char *what, type_id_t want, node_id_t value,
                              bool is_assign) {
    const type_table_t *types = &k->c->types;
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
    if (type_is_sentinel(type)) {
        return type;
    }
    if (type == want || type_c_ptr_fits(types, type, want)) {
        return want;
    }
    if (ck_is_callable_type(types, type) && type_is_c_ptr(types, want) &&
        c_fn_behind(types->c, type_get(types, want)->c_type) != nullptr) {
        return check_fn_for_c(k, value, type, want, what);
    }
    char got[64];
    char wanted[64];
    char name[32];
    char hint[96] = "";
    if (type == TYPE_STR && type_is_c_ptr(types, want)) {
        REPORT(k, value,
               "%s is a %s, which only points to a text: make a copy that stays there for C, such "
               "as with strdup, and free it later",
               what, type_name(types, want, wanted, sizeof wanted));
        return TYPE_ERROR;
    }
    if (type_is_numeric(type) && type_is_numeric(want)) {
        snprintf(hint, sizeof hint, ": cast it with <%s>", ck_tname(k, want, name));
    } else if (type_c_ptrs_meet(types, type, want)) {
        snprintf(hint, sizeof hint, ": what is there could then change, and 'const' forbids that");
    }
    REPORT(k, value, "%s has type %s, got %s%s", what,
           type_name(types, want, wanted, sizeof wanted), type_name(types, type, got, sizeof got),
           hint);
    return TYPE_ERROR;
}

type_id_t ck_check_c_return(checker_t *k, type_id_t want, node_id_t value) {
    return check_stored(k, "what this function returns to C", want, value, false);
}

type_id_t ck_check_c_field_value(checker_t *k, const shape_info_t *shape,
                                 const shape_member_t *mem, type_id_t want, node_id_t value,
                                 bool is_assign) {
    if (type_is_c_bytes(&k->c->types, want)) {
        /* The resolver said that no program can set it. */
        (void)ck_check_expr(k, value);
        return TYPE_ERROR;
    }
    return check_stored(k, field_name(k, shape->name, mem->name), want, value, is_assign);
}

bool ck_reports_c_failure(checker_t *k, node_id_t id, type_id_t type) {
    const ast_node_t *node = ast_get(k->c->ast, id);
    while (node->kind == AST_GROUP) {
        id = node->a;
        node = ast_get(k->c->ast, id);
    }
    if (!type_is_result(&k->c->types, type) || node->kind != AST_CALL ||
        (k->c->names.flags[id] & RESOLVE_F_C_CALL) == 0) {
        return false;
    }
    str_t name = ast_node_text(k->c->ast, node->a);
    REPORT(k, id, "'%.*s' can fail here, because its text may have a zero byte in it: give what it "
                  "returns a name in '& { ... }' first, or match it with '|'", STR_ARG(name));
    return true;
}

void ck_check_c_store(checker_t *k, const node_id_t *path, size_t nsteps, type_id_t ptr,
                      node_id_t value) {
    const type_table_t *types = &k->c->types;
    const char *what = "";
    type_id_t type = ptr;
    for (size_t i = nsteps; i-- > 0 && !type_is_sentinel(type);) {
        const ast_node_t *step = ast_get(k->c->ast, path[i]);
        uint32_t record = ck_c_record(k, type);
        if (type_is_c_ptr(types, type)) {
            ptr = type;
        }
        char name[64];
        if (step->kind == AST_INDEX && step->b == NODE_NONE) {
            REPORT(k, path[i], "cannot append at a C pointer: only C knows how much room is there");
            type = TYPE_ERROR;
        } else if (step->kind == AST_INDEX && type != ptr) {
            REPORT(k, path[i], "cannot index a value of type %s",
                   type_name(types, type, name, sizeof name));
            type = TYPE_ERROR;
        } else if (step->kind == AST_INDEX) {
            type_id_t index = ck_check_expr(k, step->b);
            if (!type_is_sentinel(index) && !type_is_int(index)) {
                REPORT(k, step->b, "list index must be an integer, found %s",
                       type_name(types, index, name, sizeof name));
            }
            type = ck_check_c_index(k, path[i], type);
            what = "this element";
        } else if (record == UINT32_MAX) {
            REPORT(k, step->b, "cannot access field '%.*s' on value of type %s",
                   STR_ARG(ast_node_text(k->c->ast, step->b)),
                   type_name(types, type, name, sizeof name));
            type = TYPE_ERROR;
        } else {
            str_t field = ast_node_text(k->c->ast, step->b);
            type = ck_check_c_field(k, step->b, record, field);
            what = field_name(k, c_table(k)->records.items[record].name, field);
        }
        ck_set_type(k, path[i], type);
    }
    if (type_is_sentinel(type)) {
        (void)ck_check_expr(k, value);
        return;
    }
    if (type_is_c_const(types, ptr)) {
        char name[64];
        REPORT(k, path[0],
               "cannot write through a %s: the C header says that what is there must not change",
               type_name(types, ptr, name, sizeof name));
    }
    (void)check_stored(k, what, type, value, true);
}
