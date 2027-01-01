/*
 * types/check/expr.c - Binary, unary, cast, and call expression checking.
 */

#include "types/check/internal.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "modules/loader.h"
#include "types/mathfn.h"
#include "types/rtcall.h"
#include "types/syncop.h"

/*
 * Whether operator `op` of class `cls` takes an operand of type `type`, reported
 * at `at` when it does not. A type that is unknown or an error passes.
 */
bool ck_check_operand(checker_t *k, node_id_t at, str_t op, op_class_t cls, type_id_t type) {
    bool plus = str_eq_cstr(op, "+");
    char a[32];
    if (type == TYPE_UNKNOWN || type == TYPE_ERROR ||
        (plus && (type == TYPE_STR || type == TYPE_BYTES)) ||
        ((plus || str_eq_cstr(op, "-")) && type == TYPE_DURATION) ||
        ck_class_accepts(&k->c->types, cls, type)) {
        return true;
    }
    if (type_is_list(&k->c->types, type)) {
        REPORT(k, at, "operator '%.*s' on list %s is not supported yet", STR_ARG(op),
               ck_tname(k, type, a));
    } else if (type_is_task(&k->c->types, type) && cls == OPS_EQUALITY) {
        REPORT(k, at, "cannot compare task handles");
    } else {
        REPORT(k, at, "operator '%.*s' needs %s, found %s", STR_ARG(op), ck_class_needs(cls),
               ck_tname(k, type, a));
    }
    return false;
}

/*
 * Whether equality `op`, whose class takes `type`, can compare everything in a
 * value of that type, reported at `at` when it cannot.
 */
bool ck_check_comparable(checker_t *k, node_id_t at, str_t op, type_id_t type) {
    const type_table_t *types = &k->c->types;
    if (type_is_list(types, type) && !ck_list_supports_eq(types, type)) {
        REPORT(k, at, "cannot compare task handles");
        return false;
    }
    if ((type_is_shape(types, type) || type_is_list(types, type) || type_is_sum(types, type) ||
         type_is_tuple(types, type) || ck_is_map_like(types, type)) &&
        !ck_sum_supports_eq(k, type)) {
        char a[32];
        REPORT(k, at, "operator '%.*s' is not supported on %s (contains non-comparable variant)",
               STR_ARG(op), ck_tname(k, type, a));
        return false;
    }
    return true;
}

/*
 * Checks `a` and `b`, which need the same type. An untagged literal on one side adopts the other
 * side's number type (see "Literals" in types/check.h); against a side still TYPE_UNKNOWN an
 * integer must not decide the result, so it stays unknown. With `equality` a literal 0 can be a
 * pointer of C. Returns whether one side takes its type from the other.
 */
bool ck_check_pair(checker_t *k, node_id_t a, node_id_t b, bool equality, type_id_t *left,
                   type_id_t *right) {
    literal_rank_t rank_left = ck_literal_rank(k, a);
    literal_rank_t rank_right = ck_literal_rank(k, b);
    if (rank_left == rank_right) {
        if (rank_left == RANK_C_CONST) {
            type_id_t type = ck_c_const_pair(k, a, b);
            *left = ck_check_literal_as(k, a, type);
            *right = ck_check_literal_as(k, b, type);
        } else {
            *left = ck_check_expr(k, a);
            *right = ck_check_expr(k, b);
        }
        return false;
    }
    bool literal_left = rank_left > rank_right;
    node_id_t literal = literal_left ? a : b;
    type_id_t other = ck_check_expr(k, literal_left ? b : a);
    bool is_int = ck_int_literal(k, literal) != NODE_NONE;
    /* Next to an error, the type it would adopt is not known either. */
    type_id_t own = ck_adopts(k, literal, other) ? ck_check_literal_as(k, literal, other)
                    : (other == TYPE_UNKNOWN && is_int) || other == TYPE_ERROR
                        ? ck_literal_pending(k, literal)
                    : equality && is_int && ck_may_be_null(k, other)
                        ? ck_check_null(k, literal, other)
                        : ck_check_expr(k, literal);
    *left = literal_left ? own : other;
    *right = literal_left ? other : own;
    return is_int || other != TYPE_UNKNOWN;
}

type_id_t ck_check_binary(checker_t *k, node_id_t id, const ast_node_t *node) {
    op_class_t cls = ck_binary_class((token_kind_t)node->op);
    /* Logic, order, and equality give bool whatever went wrong. */
    type_id_t fixed = cls == OPS_ARITH || cls == OPS_INT ? TYPE_NONE : TYPE_BOOL;
    type_id_t failed = fixed != TYPE_NONE ? fixed : TYPE_ERROR;
    type_id_t left = TYPE_ERROR;
    type_id_t right = TYPE_ERROR;
    bool empty_left = cls == OPS_EQUALITY && ck_is_empty_list(k, node->a);
    bool empty_right = cls == OPS_EQUALITY && ck_is_empty_list(k, node->b);
    bool adopting = empty_left != empty_right;
    if (empty_left != empty_right) {
        node_id_t empty = empty_left ? node->a : node->b;
        type_id_t other = ck_check_expr(k, empty_left ? node->b : node->a);
        type_id_t hint = type_is_list(&k->c->types, other) ? other : TYPE_NONE;
        type_id_t own = other == TYPE_UNKNOWN ? TYPE_UNKNOWN
                        : other == TYPE_ERROR ? TYPE_ERROR
                        : ck_check_expr_hint(k, empty, hint);
        left = empty_left ? own : other;
        right = empty_left ? other : own;
    } else if (cls == OPS_LOGIC) {
        left = ck_check_expr(k, node->a);
        right = ck_check_expr(k, node->b);
    } else {
        adopting = ck_check_pair(k, node->a, node->b, cls == OPS_EQUALITY, &left, &right);
    }
    str_t op = ck_op_text(k, node);
    char a[32];
    char b[32];
    /*
     * An operand of the wrong class (unit for '+', say) is wrong whatever
     * the other one is, so it is reported even next to an error operand:
     * that is no cascade, and it does not depend on whether the other side
     * was already known to be an error when this check ran.
     */
    type_id_t sides[2] = {left, right};
    for (int i = 0; i < 2; i++) {
        if (ck_reports_c_failure(k, i == 0 ? node->a : node->b, sides[i]) ||
            !ck_check_operand(k, id, op, cls, sides[i])) {
            return failed;
        }
    }
    if (cls == OPS_EQUALITY) {
        for (int i = 0; i < 2; i++) {
            if (!ck_check_comparable(k, id, op, sides[i])) {
                return failed;
            }
        }
        if (ck_is_map_like(&k->c->types, left) && ck_is_map_like(&k->c->types, right) &&
            left != right) {
            type_id_t um = ck_unify_map_types(k, id, left, right);
            if (um != TYPE_ERROR) {
                left = um;
                right = um;
            } else {
                return failed;
            }
        }
    }
    if (left == TYPE_ERROR || right == TYPE_ERROR) {
        return failed;
    }
    if (left == TYPE_UNKNOWN || right == TYPE_UNKNOWN) {
        ck_saw_unknown(k);
        if (fixed != TYPE_NONE || adopting) {
            return fixed != TYPE_NONE ? fixed : TYPE_UNKNOWN;
        }
        /* The operands must match, so the known one is the result. */
        return left == TYPE_UNKNOWN ? right : left;
    }
    if (left != right && !(cls == OPS_EQUALITY && type_c_ptrs_meet(&k->c->types, left, right))) {
        REPORT(k, id, "mismatched operand types for '%.*s': %s and %s (no implicit conversion)",
               STR_ARG(op), ck_tname(k, left, a), ck_tname(k, right, b));
        return failed;
    }
    return fixed != TYPE_NONE ? fixed : left;
}

type_id_t ck_check_unary(checker_t *k, node_id_t id, const ast_node_t *node) {
    type_id_t operand = TYPE_ERROR;
    const ast_node_t *literal = ast_get(k->c->ast, node->a);
    if (node->op == TOK_MINUS && literal != nullptr && literal->kind == AST_NUMBER) {
        /*
         * `-` on a literal is part of its range, as in the resolve pass. A
         * tagged literal after `-` was rejected there (RESOLVE_F_REJECTED).
         */
        type_id_t type = TYPE_ERROR;
        if (type_check_literal(k->c->ast, node->a, true, &type) == LITERAL_OK) {
            operand = type;
        }
        ck_set_type(k, node->a, operand);
    } else if (node->op == TOK_MINUS && literal != nullptr &&
               literal->kind == AST_DURATION) {
        operand = type_parse_duration(k->c->ast, node->a, true, nullptr) ? TYPE_DURATION
                                                                         : TYPE_ERROR;
        ck_set_type(k, node->a, operand);
    } else {
        operand = ck_check_expr(k, node->a);
    }
    str_t op = ck_op_text(k, node);
    char a[32];
    if (node->op == TOK_BANG) {
        if (operand == TYPE_UNKNOWN) {
            ck_saw_unknown(k);
        } else if (operand != TYPE_ERROR && operand != TYPE_BOOL) {
            REPORT(k, id, "operator '!' needs a bool operand, found %s", ck_tname(k, operand, a));
        }
        return TYPE_BOOL;
    }
    if (operand == TYPE_ERROR) {
        return TYPE_ERROR;
    }
    if (operand == TYPE_UNKNOWN) {
        ck_saw_unknown(k);
        return TYPE_UNKNOWN;
    }
    if (node->op == TOK_MINUS) {
        if (type_is_signed_int(operand) || type_is_float(operand) || operand == TYPE_DURATION) {
            return operand;
        }
        if (type_is_unsigned_int(operand)) {
            REPORT(k, id, "cannot negate a value of unsigned type %s", ck_tname(k, operand, a));
        } else {
            REPORT(k, id, "operator '-' needs a signed integer or float operand, found %s",
                   ck_tname(k, operand, a));
        }
        return TYPE_ERROR;
    }
    if (type_is_int(operand)) {
        return operand;
    }
    REPORT(k, id, "operator '%.*s' needs an integer operand, found %s", STR_ARG(op),
           ck_tname(k, operand, a));
    return TYPE_ERROR;
}

type_id_t ck_check_cast(checker_t *k, node_id_t id, const ast_node_t *node) {
    type_id_t target = TYPE_NONE;
    if ((node->flags & AST_F_KNOWN_WIDTH) != 0) {
        target = type_from_width_name(ast_node_text(k->c->ast, node->a));
    }
    type_id_t operand = ck_check_expr(k, node->b);
    if (target == TYPE_NONE) {
        /* An unknown tag was reported by the resolve pass. */
        return TYPE_ERROR;
    }
    if (operand == TYPE_UNKNOWN) {
        ck_saw_unknown(k);
    } else if (operand != TYPE_ERROR && !type_is_numeric(operand)) {
        char a[32];
        char b[32];
        REPORT(k, id, "cannot cast %s to %s: casts convert between numeric types only",
               ck_tname(k, operand, a), ck_tname(k, target, b));
    }
    /* The tag says what the result is, so later uses need not cascade. */
    return target;
}


/* A call from the table in types/rtcall.h; the resolve pass checked the arity. */
static type_id_t check_rtcall(checker_t *k, node_id_t id, const ast_node_t *node) {
    str_t name = ast_node_text(k->c->ast, ast_get(k->c->ast, node->a)->b);
    const rtcall_t *call = rtcall_get(rtcall_find(name));
    node_list_t args = ast_kids(k->c->ast, id);
    bool any_err = call == nullptr || args.len != call->nargs;
    type_id_t text = TYPE_NONE; /* of the first argument that is text */
    for (uint32_t i = 0; i < args.len; i++) {
        type_id_t want = any_err ? TYPE_NONE : rtcall_arg_type(&k->c->types, call, i);
        type_id_t aty = (type_is_int(want) && ck_int_literal(k, args.items[i]) != NODE_NONE)
                            ? ck_check_literal_as(k, args.items[i], want)
                            : ck_check_expr(k, args.items[i]);
        if (aty == TYPE_UNKNOWN) {
            ck_saw_unknown(k);
            text = want == RTCALL_ARG_TEXT && text == TYPE_NONE ? TYPE_UNKNOWN : text;
        } else if (aty == TYPE_ERROR) {
            any_err = true;
        } else if (want == RTCALL_ARG_PTR) {
            if (!type_is_c_ptr(&k->c->types, aty)) {
                char ab[64];
                REPORT(k, args.items[i], "expected a pointer of a C library, got %s",
                       ck_tname(k, aty, ab));
                any_err = true;
            }
        } else if (want == RTCALL_ARG_DATA) {
            if (!type_is_str_like(aty)) {
                char ab[64];
                REPORT(k, args.items[i], "expected str or bytes, got %s", ck_tname(k, aty, ab));
                any_err = true;
            }
        } else if (want == RTCALL_ARG_TEXT) {
            char ab[64];
            char wb[64];
            if (!type_is_str_like(aty)) {
                REPORT(k, args.items[i], "expected str or bytes, got %s", ck_tname(k, aty, ab));
                any_err = true;
            } else if (text == TYPE_NONE) {
                text = aty;
            } else if (text != TYPE_UNKNOWN && aty != text) {
                REPORT(k, args.items[i], "expected %s, got %s: str and bytes do not mix",
                       ck_tname(k, text, wb), ck_tname(k, aty, ab));
                any_err = true;
            }
        } else if (want == TYPE_UI8 && aty != TYPE_UI8) {
            char ab[64];
            REPORT(k, args.items[i],
                   type_is_int(aty) ? "expected a byte, got %s: cast it with <ui8>"
                                    : "expected a byte (ui8), got %s", ck_tname(k, aty, ab));
            any_err = true;
        } else if (want != TYPE_NONE && aty != want) {
            char ab[64];
            char wb[64];
            REPORT(k, args.items[i], "'runtime.%.*s' expects %s, got %s", STR_ARG(name),
                   ck_tname(k, want, wb), ck_tname(k, aty, ab));
            any_err = true;
        }
    }
    if (any_err) {
        return TYPE_ERROR;
    }
    if (call->ret == RTCALL_TEXT && text != TYPE_NONE) {
        return text;
    }
    if (call->ret == RTCALL_TEXTS && text == TYPE_UNKNOWN) {
        return TYPE_UNKNOWN;
    }
    type_id_t type = call->ret == RTCALL_TEXTS ? type_list(&k->c->types, text)
                                               : rtcall_type(&k->c->types, call);
    if (type == TYPE_NONE) {
        ck_set_oom(k);
        return TYPE_ERROR;
    }
    return type;
}

/* A call from the table in types/mathfn.h. The messages are for who calls `std/math`. */
static type_id_t check_math(checker_t *k, node_id_t id, const ast_node_t *node) {
    math_fn_t fn = mathfn_find(ast_node_text(k->c->ast, ast_get(k->c->ast, node->a)->b));
    const mathfn_t *row = mathfn_get(fn);
    node_list_t args = ast_kids(k->c->ast, id);
    type_id_t type = TYPE_NONE;
    bool any_err = row == nullptr || args.len != row->nargs;
    bool any_unk = false;
    for (uint32_t i = 0; i < args.len; i++) {
        type_id_t aty = ck_check_expr(k, args.items[i]);
        char a[32];
        char b[32];
        if (aty == TYPE_UNKNOWN) {
            ck_saw_unknown(k);
            any_unk = true;
        } else if (aty == TYPE_ERROR || any_err) {
            any_err = true;
        } else if (!mathfn_takes(row, aty)) {
            REPORT(k, args.items[i],
                   row->ints        ? "'math.%s' takes numbers, got %s"
                   : type_is_int(aty) ? "'math.%s' takes f32 or f64, got %s: write 2.0 for 2, or "
                                        "cast with <f64>"
                                      : "'math.%s' takes f32 or f64, got %s",
                   row->name, ck_tname(k, aty, a));
            any_err = true;
        } else if (type != TYPE_NONE && aty != type) {
            REPORT(k, id, "'math.%s' takes numbers of one type, got %s and %s", row->name,
                   ck_tname(k, type, a), ck_tname(k, aty, b));
            any_err = true;
        } else {
            type = aty;
        }
    }
    return any_err ? TYPE_ERROR : any_unk ? TYPE_UNKNOWN : mathfn_result(fn, type);
}

/* The types that not_json() is in. */
typedef struct json_path_t {
    type_id_t type;
    const struct json_path_t *outer;
} json_path_t;

/* What of `ty` JSON cannot hold, or TYPE_NONE. `value` is the type of std/json for what it
 * read. */
static type_id_t not_json(const checker_t *k, type_id_t ty, type_id_t value,
                          const json_path_t *outer) {
    const type_table_t *types = &k->c->types;
    for (const json_path_t *at = outer; at != nullptr; at = at->outer) {
        if (at->type == ty) {
            return TYPE_NONE; /* a shape that holds more of itself, in a list */
        }
    }
    json_path_t here = {.type = ty, .outer = outer};
    if (ty == TYPE_NONE || ty == value || ty == TYPE_UNIT || type_is_sentinel(ty)) {
        return TYPE_NONE;
    }
    if (type_is_primitive(ty) || ty == TYPE_STR || ty == TYPE_LOCATOR || ty == TYPE_DURATION) {
        return TYPE_NONE;
    }
    if (type_is_list(types, ty)) {
        return not_json(k, type_list_elem(types, ty), value, &here);
    }
    if (type_is_option(types, ty)) {
        return not_json(k, type_option_elem(types, ty), value, &here);
    }
    if (type_is_map(types, ty) || type_is_map_pending(types, ty)) {
        /* Nothing is known of one that nobody has put anything in. */
        type_id_t key = TYPE_NONE;
        type_id_t val = TYPE_NONE;
        if (type_is_map(types, ty)) {
            key = type_map_sig(types, ty)->key;
            val = type_map_sig(types, ty)->val;
        } else if (!ck_map_query_kv(k, ty, &key, &val)) {
            return TYPE_NONE;
        }
        return key != TYPE_NONE && key != TYPE_STR && !type_is_sentinel(key)
                   ? ty
                   : not_json(k, val, value, &here);
    }
    const type_id_t *parts = nullptr;
    uint32_t n = 0;
    if (type_is_tuple(types, ty)) {
        const tuple_sig_t *ts = type_tuple_sig(types, ty);
        parts = ts->elems;
        n = ts->nelems;
    } else if (type_is_union(types, ty)) {
        const union_sig_t *us = type_union_sig(types, ty);
        parts = us->variants;
        n = us->nvariants;
    } else if (type_is_shape(types, ty) && type_shape_id(types, ty) < k->c->names.shapes.len) {
        n = k->c->names.shapes.items[type_shape_id(types, ty)].nfields;
    } else {
        return ty;
    }
    for (uint32_t i = 0; i < n; i++) {
        type_id_t part = parts != nullptr ? parts[i]
                                          : ck_field_type(k, type_shape_id(types, ty), i);
        type_id_t bad = not_json(k, part, value, &here);
        if (bad != TYPE_NONE) {
            return bad;
        }
    }
    return TYPE_NONE;
}

/* Reports that `name` takes `nparams` arguments when the call `id` gives another number. */
static bool check_nargs(checker_t *k, node_id_t id, str_t name, uint32_t nparams, uint32_t nargs) {
    if (nargs != nparams) {
        REPORT(k, id, "'%.*s' takes %" PRIu32 " argument%s, but %" PRIu32 " %s given",
               STR_ARG(name), nparams, nparams == 1 ? "" : "s", nargs, nargs == 1 ? "was" : "were");
    }
    return nargs == nparams;
}

/* ck_call_value() for a kept function: of a type that is known, or not yet. */
static type_id_t call_kept(checker_t *k, node_id_t id, str_t name, type_id_t callee, size_t base) {
    const type_table_t *types = &k->c->types;
    node_list_t args = ast_kids(k->c->ast, id);
    const closure_sig_t *sig = type_closure_sig(types, callee);
    if (sig != nullptr && !check_nargs(k, id, name, sig->nparams, args.len)) {
        return TYPE_ERROR;
    }
    bool takes_kept = sig == nullptr && ck_takes_kept(k, callee);
    bool any_error = false;
    bool any_unknown = false;
    for (uint32_t i = 0; i < args.len; i++) {
        type_id_t type = k->arg_types.items[base + i];
        type_id_t want = sig != nullptr ? sig->params[i] : ck_pending_arg(k, callee, i);
        if (sig != nullptr && ck_adopts(k, args.items[i], want)) {
            type = ck_check_literal_as(k, args.items[i], want);
        } else if (type != want &&
                   (takes_kept || (sig != nullptr && (type_is_closure(types, want) ||
                                                      type_is_tuple(types, want))))) {
            type = ck_keep_fns(k, args.items[i], type, want);
        }
        k->arg_types.items[base + i] = type;
        any_error = any_error || type == TYPE_ERROR;
        any_unknown = any_unknown || type == TYPE_UNKNOWN;
        if (sig != nullptr && !type_is_sentinel(type) && type != want) {
            char a[32];
            char b[32];
            REPORT(k, args.items[i], "argument %" PRIu32 " to '%.*s' has type %s, expected %s",
                   i + 1, STR_ARG(name), ck_tname(k, type, a), ck_tname(k, want, b));
            any_error = true;
            ck_note_other_arg(k, callee, want, type);
        }
    }
    if (any_error) {
        return TYPE_ERROR;
    }
    if (any_unknown) {
        ck_saw_unknown(k);
    }
    if (sig == nullptr) {
        /* Observed argument types decide the type of a pending group. */
        return any_unknown ? TYPE_UNKNOWN
                           : ck_call_pending_group(k, id, callee, k->arg_types.items + base,
                                                   args.len);
    }
    if (!k->in_spawn_call) {
        ck_propagate_closure_spawns(k, callee);
    }
    return sig->ret;
}

type_id_t ck_call_value(checker_t *k, node_id_t id, str_t name, type_id_t callee, size_t base,
                        type_id_t hint) {
    if (type_is_closure(&k->c->types, callee) || type_is_fn_pending(&k->c->types, callee)) {
        return call_kept(k, id, name, callee, base);
    }
    node_id_t fn = type_fn_node(&k->c->types, callee);
    if (fn == NODE_NONE) {
        char a[32];
        REPORT(k, ast_get(k->c->ast, id)->a, "'%.*s' is not a function; it has type %s",
               STR_ARG(name), ck_tname(k, callee, a));
        return TYPE_ERROR;
    }
    uint32_t fi = k->c->names.fn_index[fn];
    if (fi == UINT32_MAX) {
        return TYPE_ERROR;
    }
    node_list_t args = ast_kids(k->c->ast, id);
    const fn_info_t *info = &k->c->names.fns.items[fi];
    if (!check_nargs(k, id, name, info->nparams, args.len)) {
        return TYPE_ERROR;
    }
    uint32_t nrecv = info->is_method ? 1 : 0;
    bool any_error = false;
    bool any_unknown = false;
    for (uint32_t i = 0; i < args.len; i++) {
        type_id_t type = k->arg_types.items[base + nrecv + i];
        if (i < 32 && (info->byte_params >> i & 1) != 0 &&
            ck_int_literal(k, args.items[i]) != NODE_NONE) {
            type = ck_check_literal_as(k, args.items[i], TYPE_UI8);
            k->arg_types.items[base + nrecv + i] = type;
        }
        if (type == TYPE_UNIT) {
            /* A parameter is a binding, and a unit value cannot be bound. */
            REPORT(k, args.items[i], "cannot pass a value of type unit to '%.*s'", STR_ARG(name));
        }
        any_error = any_error || type == TYPE_ERROR || type == TYPE_UNIT;
        any_unknown = any_unknown || type == TYPE_UNKNOWN;
    }
    if (any_error) {
        return TYPE_ERROR;
    }
    if (any_unknown) {
        /*
         * Specialize only on concrete types; the re-check will get here. A
         * function whose return type is not supported returns TYPE_ERROR for
         * all of them (see new_instance()), so that is known already.
         */
        ck_saw_unknown(k);
        return info->return_unsupported ? TYPE_ERROR : TYPE_UNKNOWN;
    }
    if (info->is_map_make && args.len == 0) {
        return ck_map_make_pending(k, id, hint);
    }
    fn_instance_t *callee_inst =
        ck_specialize(k, id, callee, k->arg_types.items + base, nrecv + args.len);
    if (callee_inst == nullptr) {
        return TYPE_ERROR;
    }
    fn_instance_t *inst = k->inst;
    if (id >= inst->lo && id - inst->lo < inst->count) {
        inst->targets[id - inst->lo] = callee_inst->id;
    }
    if (!k->in_spawn_call) {
        ck_propagate_callee_spawns(k, callee_inst);
    }
    type_id_t ret = ck_unwrap_pending(k, callee_inst->return_type);
    if (ret == TYPE_UNKNOWN || ck_type_has_pending(&k->c->types, ret)) {
        ck_saw_unknown(k);
    }
    return ret;
}

/* `runtime.json_text(x, value)`: x as JSON. The message is for who calls `std/json`. */
static type_id_t check_json_text(checker_t *k, node_list_t args) {
    if (args.len != 2) {
        return TYPE_ERROR;
    }
    type_id_t ty = ck_check_expr(k, args.items[0]);
    type_id_t value = ck_check_expr(k, args.items[1]);
    if (ty == TYPE_UNKNOWN) {
        ck_saw_unknown(k);
        return TYPE_STR;
    }
    if (ty == TYPE_ERROR || value == TYPE_ERROR) {
        return TYPE_ERROR;
    }
    type_id_t bad = not_json(k, ty, value, nullptr);
    if (bad == TYPE_NONE) {
        return TYPE_STR;
    }
    const type_table_t *types = &k->c->types;
    const char *what = "a function";
    const char *why = "";
    if (type_is_map(types, bad) || type_is_map_pending(types, bad)) {
        what = "a map";
        why = ": its keys have to be str";
    } else if (type_is_result(types, bad)) {
        what = "a result";
        why = ": take the value out first";
    } else if (type_is_task(types, bad)) {
        what = "a task";
    } else if (type_is_sync(types, bad)) {
        what = "a sync value";
        why = ": write what its 'get' returns";
    } else if (bad == TYPE_BYTES) {
        what = "bytes";
        why = ": JSON is text";
    } else if (type_is_c_ptr(types, bad)) {
        what = "a C pointer";
    } else if (type_is_c_bytes(types, bad)) {
        what = "a C array or union";
    }
    REPORT(k, args.items[0],
           bad == ty ? "cannot write %s as JSON%s"
                     : "cannot write this as JSON, because it holds %s%s", what, why);
    return TYPE_ERROR;
}

/* The calls of types/syncop.h. ck_check_std_call() let only functions get here that fit. */
static type_id_t check_sync(checker_t *k, node_id_t id, const ast_node_t *node) {
    node_list_t args = ast_kids(k->c->ast, id);
    sync_op_t op =
        sync_op_find(ast_node_text(k->c->ast, ast_get(k->c->ast, node->a)->b));
    type_id_t types[2] = {TYPE_ERROR, TYPE_ERROR};
    for (uint32_t i = 0; i < args.len; i++) {
        types[i < 2 ? i : 1] = ck_check_expr(k, args.items[i]);
    }
    if (args.len != sync_op_nargs(op)) {
        return TYPE_ERROR;
    }
    for (uint32_t i = 0; i < args.len; i++) {
        if (types[i] == TYPE_UNKNOWN) {
            ck_saw_unknown(k);
        }
        if (type_is_sentinel(types[i])) {
            return types[i];
        }
    }
    if (op == SYNC_FROM) {
        type_id_t type = type_sync(&k->c->types, types[0]);
        if (type == TYPE_NONE) {
            REPORT(k, args.items[0], "a sync value needs something inside");
            return TYPE_ERROR;
        }
        return type;
    }
    if (!type_is_sync(&k->c->types, types[0])) {
        char a[64];
        REPORT(k, args.items[0], "expected a sync value, found %s", ck_tname(k, types[0], a));
        return TYPE_ERROR;
    }
    if (op == SYNC_END && ck_has_c_ptr(k, types[1])) {
        REPORT(k, id, "a C pointer cannot leave a sync value, because tasks could then use it at "
                      "the same time; use it inside 'use'");
        return TYPE_ERROR;
    }
    return op == SYNC_END ? types[1] : type_sync_elem(&k->c->types, types[0]);
}

static type_id_t check_call_at(checker_t *k, node_id_t id, const ast_node_t *node, size_t base,
                               type_id_t hint) {
    if ((k->c->names.flags[id] & RESOLVE_F_BUILTIN_PRINT) != 0) {
        node_list_t args = ast_kids(k->c->ast, id);
        for (uint32_t i = 0; i < args.len; i++) {
            type_id_t aty = ck_check_expr(k, args.items[i]);
            if (args.len != 1) {
                continue;
            }
            if (aty == TYPE_UNKNOWN) {
                ck_saw_unknown(k);
            } else if (aty == TYPE_UNIT) {
                REPORT(k, args.items[i], "cannot print a value of type unit");
            } else if (aty != TYPE_ERROR) {
                const type_t *t = type_get(&k->c->types, aty);
                if (t != nullptr && (t->kind == TYPE_KIND_FN || t->kind == TYPE_KIND_CLOSURE ||
                                     t->kind == TYPE_KIND_FN_PENDING)) {
                    REPORT(k, args.items[i], "cannot print a function value");
                } else if (t != nullptr && t->kind == TYPE_KIND_TASK) {
                    REPORT(k, args.items[i], "cannot print a task handle");
                } else if (ck_is_sync_value(&k->c->types, aty)) {
                    REPORT(k, args.items[i],
                           "cannot print a sync value: print what its 'get' returns");
                } else if (!ck_is_printable_type(&k->c->types, aty)) {
                    char buf[64];
                    REPORT(k, args.items[i], "cannot print a value of type %s",
                           type_name(&k->c->types, aty, buf, sizeof buf));
                }
            }
        }
        return TYPE_UNIT;
    }
    if ((k->c->names.flags[id] & RESOLVE_F_SLEEP_MS) != 0) {
        node_list_t args = ast_kids(k->c->ast, id);
        for (uint32_t i = 0; i < args.len; i++) {
            type_id_t aty = ck_check_expr(k, args.items[i]);
            if (args.len != 1) {
                continue;
            }
            if (aty == TYPE_UNKNOWN) {
                ck_saw_unknown(k);
            } else if (aty != TYPE_ERROR && aty != TYPE_I64) {
                char buf[32];
                REPORT(k, args.items[i], "'runtime.sleep_ms' expects i64, got %s",
                       ck_tname(k, aty, buf));
            }
        }
        return TYPE_UNIT;
    }
    if ((k->c->names.flags[id] & RESOLVE_F_NOW_MS) != 0) {
        node_list_t args = ast_kids(k->c->ast, id);
        for (uint32_t i = 0; i < args.len; i++) {
            (void)ck_check_expr(k, args.items[i]);
        }
        return TYPE_I64;
    }
    if ((k->c->names.flags[id] & RESOLVE_F_MAP_MAKE) != 0) {
        node_list_t args = ast_kids(k->c->ast, id);
        for (uint32_t i = 0; i < args.len; i++) {
            (void)ck_check_expr(k, args.items[i]);
        }
        if (args.len != 0) {
            REPORT(k, id, "'runtime.map_make' expects 0 arguments, got %u", args.len);
        }
        return ck_map_make_pending(k, id, hint);
    }
    if ((k->c->names.flags[id] & RESOLVE_F_BEFORE) != 0) {
        /* ck_check_std_call() let only elements of one type with an order get here. */
        node_list_t args = ast_kids(k->c->ast, id);
        for (uint32_t i = 0; i < args.len; i++) {
            if (ck_check_expr(k, args.items[i]) == TYPE_UNKNOWN) {
                ck_saw_unknown(k);
            }
        }
        return TYPE_BOOL;
    }
    if ((k->c->names.flags[id] & (RESOLVE_F_SORT_NUMBERS | RESOLVE_F_TEXT_ORDER)) != 0) {
        bool order = (k->c->names.flags[id] & RESOLVE_F_TEXT_ORDER) != 0;
        node_list_t args = ast_kids(k->c->ast, id);
        type_id_t types[2] = {TYPE_ERROR, TYPE_ERROR};
        for (uint32_t i = 0; i < args.len; i++) {
            type_id_t aty = ck_check_expr(k, args.items[i]);
            if (aty == TYPE_UNKNOWN) {
                ck_saw_unknown(k);
            }
            types[i < 2 ? i : 1] = aty;
        }
        if (!type_is_sentinel(types[0]) && !type_is_sentinel(types[1]) &&
            (order ? type_list_elem(&k->c->types, types[0]) != TYPE_I64 : types[0] != types[1] ||
                         !type_is_list(&k->c->types, types[0]))) {
            REPORT(k, id, order ? "'runtime.text_order' expects a list of i64 and one of anything"
                                : "'runtime.sort_numbers' expects two lists of one type");
            return TYPE_ERROR;
        }
        return TYPE_BOOL;
    }
    if ((k->c->names.flags[id] & RESOLVE_F_FIRST) != 0) {
        node_list_t args = ast_kids(k->c->ast, id);
        type_id_t first = args.len > 0 ? ck_check_expr(k, args.items[0]) : TYPE_ERROR;
        if (first == TYPE_UNKNOWN) {
            ck_saw_unknown(k);
        }
        if (args.len > 1) {
            ck_check_expr_stmt(k, args.items[1]);
        }
        return first;
    }
    if ((k->c->names.flags[id] & RESOLVE_F_SYNC) != 0) {
        return check_sync(k, id, node);
    }
    if ((k->c->names.flags[id] & RESOLVE_F_MATH) != 0) {
        return check_math(k, id, node);
    }
    if ((k->c->names.flags[id] & RESOLVE_F_RTCALL) != 0) {
        return check_rtcall(k, id, node);
    }
    if ((k->c->names.flags[id] & RESOLVE_F_C_CALL) != 0) {
        return ck_check_c_call(k, id, node);
    }
    if ((k->c->names.flags[id] & RESOLVE_F_STR_INTRINSIC) != 0) {
        const ast_node_t *callee = ast_get(k->c->ast, node->a);
        str_t mname = callee != nullptr ? ast_node_text(k->c->ast, callee->b) : STR("");
        node_list_t args = ast_kids(k->c->ast, id);
        if (str_eq_cstr(mname, "json_text")) {
            return check_json_text(k, args);
        }
        bool is_len = str_eq_cstr(mname, "str_len");
        bool is_slice = str_eq_cstr(mname, "str_slice");
        bool is_repeat = str_eq_cstr(mname, "str_repeat");
        bool is_join = str_eq_cstr(mname, "str_join");
        bool is_pi = str_eq_cstr(mname, "str_parse_int");
        bool is_pf = str_eq_cstr(mname, "str_parse_float");
        type_id_t str_list_ty = is_join ? type_list(&k->c->types, TYPE_STR) : TYPE_NONE;
        if (is_join && str_list_ty == TYPE_NONE) {
            ck_set_oom(k);
            return TYPE_ERROR;
        }
        /* These take bytes too, and give bytes for them. */
        bool any_text = is_len || is_slice || is_join;
        type_id_t text = TYPE_STR;
        bool any_err = false;
        bool any_unk = false;
        for (uint32_t i = 0; i < args.len; i++) {
            type_id_t want = text;
            if (is_slice && i >= 1) {
                want = TYPE_I64;
            } else if (is_repeat && i == 1) {
                want = TYPE_I64;
            } else if (is_join && i == 0) {
                want = str_list_ty;
            }
            type_id_t aty = (want == TYPE_I64 && ck_int_literal(k, args.items[i]) != NODE_NONE)
                                ? ck_check_literal_as(k, args.items[i], TYPE_I64)
                                : ck_check_expr_hint(k, args.items[i], want);
            if (aty == TYPE_ERROR) {
                any_err = true;
            } else if (aty == TYPE_UNKNOWN) {
                any_unk = true;
                text = any_text && i == 0 ? TYPE_UNKNOWN : text;
            } else if (any_text && i == 0 &&
                       (is_join ? type_is_list(&k->c->types, aty) &&
                                      type_list_elem(&k->c->types, aty) == TYPE_BYTES
                                : aty == TYPE_BYTES)) {
                text = TYPE_BYTES;
            } else if (want != TYPE_UNKNOWN && aty != want) {
                char ab[64];
                char wb[64];
                ck_tname(k, aty, ab);
                if (any_text && i == 0) {
                    REPORT(k, args.items[i], "expected %s, got %s",
                           is_join ? "[str] or [bytes]" : "str or bytes", ab);
                } else if (is_join) {
                    REPORT(k, args.items[i], "expected %s, got %s: str and bytes do not mix",
                           ck_tname(k, want, wb), ab);
                } else {
                    REPORT(k, args.items[i], "'runtime.%.*s' expects %s, got %s", STR_ARG(mname),
                           ck_tname(k, want, wb), ab);
                }
                any_err = true;
            }
        }
        if (any_unk) {
            ck_saw_unknown(k);
        }
        if (any_err) {
            return TYPE_ERROR;
        }
        if (is_len) {
            return TYPE_I64;
        }
        if (text == TYPE_UNKNOWN) {
            return TYPE_UNKNOWN;
        }
        if (is_slice) {
            type_id_t rty = type_result(&k->c->types, text, TYPE_STR);
            if (rty == TYPE_NONE) {
                ck_set_oom(k);
                return TYPE_ERROR;
            }
            return rty;
        }
        if (is_pi || is_pf) {
            type_id_t rty = type_result(&k->c->types, is_pi ? TYPE_I64 : TYPE_F64, TYPE_STR);
            if (rty == TYPE_NONE) {
                ck_set_oom(k);
                return TYPE_ERROR;
            }
            return rty;
        }
        return text;
    }
    const ast_node_t *callee_node = ast_get(k->c->ast, node->a);
    if (callee_node != nullptr &&
        ((callee_node->kind == AST_FIELD &&
          (k->c->names.flags[node->a] & RESOLVE_F_MOD_REF) == 0) ||
         (callee_node->kind == AST_RECEIVER && callee_node->a != NODE_NONE))) {
        return ck_check_method_call_at(k, id, node, base);
    }
    /* The callee is a name or an error node; resolve_unsupported() did the rest. */
    type_id_t callee = ck_check_expr(k, node->a);
    node_list_t args = ast_kids(k->c->ast, id);
    if (!array_reserve(k->c->arena, &k->arg_types, base + args.len)) {
        ck_set_oom(k);
        return TYPE_ERROR;
    }
    k->arg_types.len = base + args.len;
    for (uint32_t i = 0; i < args.len; i++) {
        /* A call in the argument may grow the stack, so index it afresh. */
        type_id_t type = ck_check_arg(k, args.items[i]);
        k->arg_types.items[base + i] = type;
    }
    if (callee == TYPE_UNKNOWN) {
        ck_saw_unknown(k);
    }
    return type_is_sentinel(callee)
               ? callee
               : ck_call_value(k, id, ast_node_text(k->c->ast, node->a), callee, base, hint);
}

/*
 * Checks call `id`. Its argument types sit on top of k->arg_types while it
 * is checked and are given back as it returns, whichever way it returns.
 */
type_id_t ck_check_call(checker_t *k, node_id_t id, const ast_node_t *node, type_id_t hint) {
    size_t base = k->arg_types.len;
    type_id_t result = check_call_at(k, id, node, base, hint);
    k->arg_types.len = base;
    return result;
}

