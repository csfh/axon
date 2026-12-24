/*
 * types/check/stdlist.c - What the functions of `std/list` need of their
 * arguments, checked where they are called.
 *
 * Functions have no declared parameter types, so an argument of the wrong type
 * is normally reported in the body that uses it, with the calls that led there
 * as notes. For the library that would point into a file the caller did not
 * write. Its functions are therefore described here, and a call that does not
 * fit is reported at the argument before the function is specialized for it.
 */

#include "types/check/internal.h"

#include <inttypes.h>

#include "modules/loader.h"

/* What a function needs of the element type T of its list. */
typedef enum : uint8_t {
    ELEM_ANY,
    ELEM_EQ,    /* `==` */
    ELEM_ORDER, /* `<=` */
    ELEM_SUM,   /* `+`, and a zero */
} elem_need_t;

/* What the argument after the list is. */
typedef enum : uint8_t {
    ARG_NONE,
    ARG_INDEX, /* i64 */
    ARG_ELEM,  /* T */
    ARG_LESS,  /* fn(T, T) -> bool */
    ARG_KEEP,  /* fn(T) -> bool */
    ARG_MAP,   /* fn(T) -> any type that a list can hold */
    ARG_FOLD,  /* A, then fn(A, T) -> A */
} arg_need_t;

typedef struct list_fn_t {
    const char *name;
    elem_need_t elem;
    arg_need_t arg;
} list_fn_t;

/* The exports of std/list.xo. */
static const list_fn_t list_fns[] = {
    {"len", ELEM_ANY, ARG_NONE},      {"is_empty", ELEM_ANY, ARG_NONE},
    {"get", ELEM_ANY, ARG_INDEX},     {"contains", ELEM_EQ, ARG_ELEM},
    {"sum", ELEM_SUM, ARG_NONE},      {"sort", ELEM_ORDER, ARG_NONE},
    {"sort_by", ELEM_ANY, ARG_LESS},  {"map", ELEM_ANY, ARG_MAP},
    {"filter", ELEM_ANY, ARG_KEEP},   {"fold", ELEM_ANY, ARG_FOLD},
};

/* The row of function `fn`, or nullptr when it is not an export of std/list. */
static const list_fn_t *find_list_fn(const checker_t *k, node_id_t fn) {
    const module_graph_t *mods = k->c->names.mods;
    uint32_t fi = k->c->names.fn_index[fn];
    if (mods == nullptr || fi == UINT32_MAX) {
        return nullptr;
    }
    for (size_t i = 0; i < mods->file_spans.len; i++) {
        const mod_src_span_t *span = &mods->file_spans.items[i];
        if (fn < span->node_lo || fn >= span->node_hi) {
            continue;
        }
        const xo_module_t *mod = &mods->modules.items[span->mod_id];
        if (!mod->is_std || !str_eq_cstr(str_from_cstr(mod->key), "std/list")) {
            return nullptr;
        }
        for (size_t f = 0; f < sizeof list_fns / sizeof list_fns[0]; f++) {
            if (str_eq_cstr(k->c->names.fns.items[fi].name, list_fns[f].name)) {
                return &list_fns[f];
            }
        }
        return nullptr;
    }
    return nullptr;
}

/* Whether T is what `lf` needs, reported at `at` when it is not. */
static bool elem_fits(checker_t *k, node_id_t at, const list_fn_t *lf, type_id_t elem) {
    char a[32];
    switch (lf->elem) {
    case ELEM_ANY:
        break;
    case ELEM_EQ:
        return ck_check_operand(k, at, STR("=="), OPS_EQUALITY, elem) &&
               ck_check_comparable(k, at, STR("=="), elem);
    case ELEM_ORDER:
        if (!ck_class_accepts(&k->c->types, OPS_ORDER, elem)) {
            REPORT(k, at, "list.sort needs elements that support '<=', found %s; use list.sort_by",
                   ck_tname(k, elem, a));
            return false;
        }
        break;
    case ELEM_SUM:
        if (!type_is_numeric(elem) && elem != TYPE_DURATION) {
            REPORT(k, at, "list.sum needs numeric or duration elements, found %s",
                   ck_tname(k, elem, a));
            return false;
        }
        break;
    }
    return true;
}

static bool wrong_arg(checker_t *k, node_id_t at, const list_fn_t *lf, uint32_t index,
                      type_id_t found, type_id_t expected) {
    char a[32];
    char b[32];
    REPORT(k, at, "argument %" PRIu32 " to 'list.%s' has type %s, expected %s", index + 1,
           lf->name, ck_tname(k, found, a), ck_tname(k, expected, b));
    return false;
}

/*
 * Whether argument `index`, of type `type`, can be called with `params` and
 * returns `want`, or for TYPE_NONE any type that a list can hold. A type that
 * is not known yet passes: the caller is checked again once it is.
 */
static bool callback_fits(checker_t *k, node_id_t at, const list_fn_t *lf, uint32_t index,
                          type_id_t type, const type_id_t *params, uint32_t nparams,
                          type_id_t want) {
    type_table_t *types = &k->c->types;
    const closure_sig_t *cs = type_closure_sig(types, type);
    node_id_t fn = type_fn_node(types, type);
    type_id_t ret = TYPE_UNKNOWN;
    if (cs != nullptr) {
        bool same = cs->nparams == nparams;
        for (uint32_t i = 0; same && i < nparams; i++) {
            same = cs->params[i] == params[i];
        }
        ret = cs->ret;
        if (!same || (want != TYPE_NONE && ret != want)) {
            type_id_t expected =
                type_closure(types, params, nparams, want != TYPE_NONE ? want : ret);
            if (expected == TYPE_NONE) {
                ck_set_oom(k);
                return false;
            }
            return wrong_arg(k, at, lf, index, type, expected);
        }
    } else if (fn != NODE_NONE) {
        uint32_t takes = k->c->names.fns.items[k->c->names.fn_index[fn]].nparams;
        if (takes != nparams) {
            REPORT(k, at,
                   "argument %" PRIu32 " to 'list.%s' takes %" PRIu32 " argument%s, expected %" PRIu32,
                   index + 1, lf->name, takes, takes == 1 ? "" : "s", nparams);
            return false;
        }
        size_t reported = k->inst->diags.len;
        const fn_instance_t *inst = ck_specialize(k, at, fn, params, nparams);
        if (inst == nullptr) {
            /* Without a report, the types of its captures are not known yet. */
            return k->inst->diags.len == reported;
        }
        ret = inst->return_type;
    } else if (type_is_fn_pending(types, type)) {
        ret = ck_call_pending_group(k, at, type, params, nparams);
    } else {
        char a[32];
        REPORT(k, at, "argument %" PRIu32 " to 'list.%s' must be a function, found %s", index + 1,
               lf->name, ck_tname(k, type, a));
        return false;
    }
    ret = ck_unwrap_pending(k, ret);
    if (ret == TYPE_ERROR) {
        /* The body of the function has the message. */
        return false;
    }
    if (ret == TYPE_UNKNOWN || ck_type_has_pending(types, ret)) {
        ck_saw_unknown(k);
        return true;
    }
    if (want == TYPE_NONE) {
        if (ret == TYPE_UNIT) {
            REPORT(k, at, "cannot store a value of type unit in a list");
        }
        return ret != TYPE_UNIT;
    }
    want = ck_unwrap_pending(k, want);
    if (ret != want && !ck_type_has_pending(types, want)) {
        char a[32];
        char b[32];
        REPORT(k, at, "argument %" PRIu32 " to 'list.%s' returns %s, expected %s", index + 1,
               lf->name, ck_tname(k, ret, a), ck_tname(k, want, b));
        return false;
    }
    return true;
}

bool ck_check_std_list(checker_t *k, node_id_t at, node_id_t fn, const type_id_t *args,
                       uint32_t nargs) {
    const list_fn_t *lf = find_list_fn(k, fn);
    if (lf == nullptr || nargs == 0) {
        return true;
    }
    for (uint32_t i = 0; i < nargs; i++) {
        if (type_is_sentinel(args[i])) {
            return true;
        }
    }
    /* The argument nodes of a call; anything else is reported at `at` itself. */
    node_id_t nodes[3] = {at, at, at};
    const ast_node_t *call = ast_get(k->c->ast, at);
    if (call != nullptr && call->kind == AST_CALL) {
        node_list_t kids = ast_kids(k->c->ast, at);
        for (uint32_t i = 0; kids.len == nargs && i < nargs && i < 3; i++) {
            nodes[i] = kids.items[i];
        }
    }
    if (!type_is_list(&k->c->types, args[0])) {
        char a[32];
        REPORT(k, nodes[0], "list.%s needs a list, found %s", lf->name, ck_tname(k, args[0], a));
        return false;
    }
    type_id_t elem = ck_unwrap_pending(k, type_list_elem(&k->c->types, args[0]));
    if (!elem_fits(k, nodes[0], lf, elem)) {
        return false;
    }
    switch (lf->arg) {
    case ARG_NONE:
        return true;
    case ARG_INDEX:
        return args[1] == TYPE_I64 || wrong_arg(k, nodes[1], lf, 1, args[1], TYPE_I64);
    case ARG_ELEM:
        /* Maps whose types are not settled yet settle on each other in the body. */
        return args[1] == elem || ck_type_has_pending(&k->c->types, elem) ||
               ck_type_has_pending(&k->c->types, args[1]) ||
               wrong_arg(k, nodes[1], lf, 1, args[1], elem);
    case ARG_LESS:
        return callback_fits(k, nodes[1], lf, 1, args[1], (type_id_t[]){elem, elem}, 2,
                             TYPE_BOOL);
    case ARG_KEEP:
        return callback_fits(k, nodes[1], lf, 1, args[1], &elem, 1, TYPE_BOOL);
    case ARG_MAP:
        return callback_fits(k, nodes[1], lf, 1, args[1], &elem, 1, TYPE_NONE);
    case ARG_FOLD:
        return callback_fits(k, nodes[2], lf, 2, args[2], (type_id_t[]){args[1], elem}, 2,
                             args[1]);
    }
    return true;
}
