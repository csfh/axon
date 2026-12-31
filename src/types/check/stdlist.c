/*
 * types/check/stdlist.c - What `std/list`, `std/collection` and `std/sync` need of
 * their arguments, checked where they are called.
 *
 * Functions have no declared parameter types, so an argument of the wrong type
 * is normally reported in the body that uses it, with the calls that led there
 * as notes. For the library that would point into a file the caller did not
 * write. Its functions and methods are therefore described here, and a call
 * that does not fit is reported at the argument before the function is
 * specialized for it.
 */

#include "types/check/internal.h"

#include <inttypes.h>
#include <string.h>

#include "modules/loader.h"

/* What a function needs of the element type T of its list. */
typedef enum : uint8_t {
    ELEM_ANY,
    ELEM_EQ,    /* `==` */
    ELEM_ORDER, /* `runtime.before`, which takes what `==` compares */
} elem_need_t;

/* What the argument after the list is. */
typedef enum : uint8_t {
    ARG_NONE,
    ARG_INDEX,  /* i64 */
    ARG_ELEM,   /* T */
    ARG_LESS,   /* fn(T, T) -> bool */
    ARG_KEEP,   /* fn(T) -> bool */
    ARG_MAP,    /* fn(T) -> any type that a list can hold */
    ARG_REDUCE, /* A, then fn(A, T) -> A */
    ARG_USE,    /* fn(T) -> any type or nothing */
    ARG_CHANGE, /* fn(T) -> T */
} arg_need_t;

typedef struct list_fn_t {
    /* What messages call it. */
    const char *name;
    elem_need_t elem;
    arg_need_t arg;
} list_fn_t;

/* The exports of std/list.axon. */
static const list_fn_t list_fns[] = {
    {"list.len", ELEM_ANY, ARG_NONE},    {"list.is_empty", ELEM_ANY, ARG_NONE},
    {"list.get", ELEM_ANY, ARG_INDEX},   {"list.contains", ELEM_EQ, ARG_ELEM},
    {"list.sort", ELEM_ORDER, ARG_NONE},
};

/* The export of std/collection.axon, and the methods of its shape that need something. */
static const list_fn_t collection_fns[] = {
    {"collection.from", ELEM_ANY, ARG_NONE},
    {"collection.get", ELEM_ANY, ARG_INDEX},   {"collection.contains", ELEM_EQ, ARG_ELEM},
    {"collection.map", ELEM_ANY, ARG_MAP},     {"collection.filter", ELEM_ANY, ARG_KEEP},
    {"collection.sort", ELEM_ORDER, ARG_NONE}, {"collection.sort_by", ELEM_ANY, ARG_LESS},
    {"collection.reduce", ELEM_ANY, ARG_REDUCE},
};

/* The methods of the shape of std/sync.axon that need something. T is what is inside. */
static const list_fn_t sync_fns[] = {
    {"sync.use", ELEM_ANY, ARG_USE},
    {"sync.change", ELEM_ANY, ARG_CHANGE},
};

/* The row of `fns` for function `name`, where rows write `skip` bytes before it; or nullptr. */
static const list_fn_t *find_row(const list_fn_t *fns, size_t n, size_t skip, str_t name) {
    for (size_t i = 0; i < n; i++) {
        if (str_eq_cstr(name, fns[i].name + skip)) {
            return &fns[i];
        }
    }
    return nullptr;
}

/* The row of function or method `fn`, or nullptr when it has none. */
static const list_fn_t *find_list_fn(const checker_t *k, node_id_t fn) {
    const module_graph_t *mods = k->c->names.mods;
    uint32_t fi = k->c->names.fn_index[fn];
    if (mods == nullptr || fi == UINT32_MAX) {
        return nullptr;
    }
    const axon_module_t *mod = nullptr;
    for (size_t i = 0; mod == nullptr && i < mods->file_spans.len; i++) {
        const mod_src_span_t *span = &mods->file_spans.items[i];
        if (fn >= span->node_lo && fn < span->node_hi) {
            mod = &mods->modules.items[span->mod_id];
        }
    }
    if (mod == nullptr || !mod->is_std) {
        return nullptr;
    }
    str_t key = str_from_cstr(mod->key);
    const fn_info_t *info = &k->c->names.fns.items[fi];
    if (str_eq_cstr(key, "std/list")) {
        return find_row(list_fns, sizeof list_fns / sizeof list_fns[0], strlen("list."),
                        info->name);
    }
    if (str_eq_cstr(key, "std/collection")) {
        /* The name of a method already has that of its shape, which is that of the module. */
        return find_row(collection_fns, sizeof collection_fns / sizeof collection_fns[0],
                        info->is_method ? 0 : strlen("collection."), info->name);
    }
    if (str_eq_cstr(key, "std/sync") && info->is_method) {
        return find_row(sync_fns, sizeof sync_fns / sizeof sync_fns[0], 0, info->name);
    }
    return nullptr;
}

/* One call that is checked. */
typedef struct list_call_t {
    const list_fn_t *fn;
    /* Whether it is a method, whose first argument is the receiver. */
    bool method;
} list_call_t;

/* The number of argument `index` as the caller counts them, from 1. */
static uint32_t shown_index(const list_call_t *call, uint32_t index) {
    return call->method ? index : index + 1;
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
        if (!ck_sum_supports_eq(k, elem)) {
            REPORT(k, at, "%s cannot order elements of type %s: functions and tasks have no order",
                   lf->name, ck_tname(k, elem, a));
            return false;
        }
        break;
    }
    return true;
}

static bool wrong_arg(checker_t *k, node_id_t at, const list_call_t *call, uint32_t index,
                      type_id_t found, type_id_t expected) {
    char a[32];
    char b[32];
    REPORT(k, at, "argument %" PRIu32 " to '%s' has type %s, expected %s", shown_index(call, index),
           call->fn->name, ck_tname(k, found, a), ck_tname(k, expected, b));
    return false;
}

/*
 * Whether argument `index`, of type `type`, can be called with `params` and
 * returns `want`, or for TYPE_NONE any type that a list can hold, or for
 * TYPE_UNKNOWN anything. A type that is not known yet passes: the caller is
 * checked again once it is.
 */
static bool callback_fits(checker_t *k, node_id_t at, const list_call_t *call, uint32_t index,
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
        bool any = want == TYPE_NONE || want == TYPE_UNKNOWN;
        if (!same || (!any && ret != want)) {
            type_id_t expected = type_closure(types, params, nparams, any ? ret : want);
            if (expected == TYPE_NONE) {
                ck_set_oom(k);
                return false;
            }
            return wrong_arg(k, at, call, index, type, expected);
        }
    } else if (fn != NODE_NONE) {
        uint32_t takes = k->c->names.fns.items[k->c->names.fn_index[fn]].nparams;
        if (takes != nparams) {
            REPORT(k, at,
                   "argument %" PRIu32 " to '%s' takes %" PRIu32 " argument%s, expected %" PRIu32,
                   shown_index(call, index), call->fn->name, takes, takes == 1 ? "" : "s", nparams);
            return false;
        }
        size_t reported = k->inst->diags.len;
        const fn_instance_t *inst = ck_specialize(k, at, type, params, nparams);
        if (inst == nullptr) {
            /* Without a report, the types of its captures are not known yet. */
            return k->inst->diags.len == reported;
        }
        ret = inst->return_type;
    } else if (type_is_fn_pending(types, type)) {
        ret = ck_call_pending_group(k, at, type, params, nparams);
    } else {
        char a[32];
        REPORT(k, at, "argument %" PRIu32 " to '%s' must be a function, found %s", shown_index(call, index),
               call->fn->name, ck_tname(k, type, a));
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
    if (want == TYPE_UNKNOWN) {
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
        REPORT(k, at, "argument %" PRIu32 " to '%s' returns %s, expected %s", shown_index(call, index),
               call->fn->name, ck_tname(k, ret, a), ck_tname(k, want, b));
        return false;
    }
    return true;
}

bool ck_check_std_call(checker_t *k, node_id_t at, node_id_t fn, const type_id_t *args,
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
    const type_table_t *types = &k->c->types;
    const list_call_t call = {.fn = lf, .method = type_is_shape(types, args[0]) &&
                                                  k->c->names.fns.items[k->c->names.fn_index[fn]].is_method};
    /* The argument nodes of a call; anything else is reported at `at` itself. */
    node_id_t nodes[3] = {at, at, at};
    const ast_node_t *node = ast_get(k->c->ast, at);
    if (node != nullptr && node->kind == AST_CALL) {
        node_list_t kids = ast_kids(k->c->ast, at);
        uint32_t recv = call.method ? 1 : 0;
        for (uint32_t i = 0; kids.len + recv == nargs && i + recv < nargs && i + recv < 3; i++) {
            nodes[i + recv] = kids.items[i];
        }
        const ast_node_t *callee = ast_get(k->c->ast, node->a);
        if (call.method && callee != nullptr && callee->kind == AST_FIELD) {
            nodes[0] = callee->b;
        }
    }
    type_id_t list = call.method ? ck_field_type(k, type_shape_id(types, args[0]), 0) : args[0];
    list = ck_unwrap_pending(k, list);
    if (type_is_sync(types, list)) {
        type_id_t inside = ck_unwrap_pending(k, type_sync_elem(types, list));
        return callback_fits(k, nodes[1], &call, 1, args[1], &inside, 1,
                             lf->arg == ARG_USE ? TYPE_UNKNOWN : inside);
    }
    if (!type_is_list(types, list)) {
        char a[32];
        REPORT(k, nodes[0], "%s needs a list, found %s", lf->name, ck_tname(k, list, a));
        return false;
    }
    type_id_t elem = ck_unwrap_pending(k, type_list_elem(types, list));
    if (!elem_fits(k, nodes[0], lf, elem)) {
        return false;
    }
    switch (lf->arg) {
    case ARG_NONE:
        return true;
    case ARG_INDEX:
        return args[1] == TYPE_I64 || wrong_arg(k, nodes[1], &call, 1, args[1], TYPE_I64);
    case ARG_ELEM:
        /* Maps whose types are not settled yet settle on each other in the body. */
        return args[1] == elem || ck_type_has_pending(types, elem) ||
               ck_type_has_pending(types, args[1]) ||
               wrong_arg(k, nodes[1], &call, 1, args[1], elem);
    case ARG_LESS:
        return callback_fits(k, nodes[1], &call, 1, args[1], (type_id_t[]){elem, elem}, 2,
                             TYPE_BOOL);
    case ARG_KEEP:
        return callback_fits(k, nodes[1], &call, 1, args[1], &elem, 1, TYPE_BOOL);
    case ARG_MAP:
        return callback_fits(k, nodes[1], &call, 1, args[1], &elem, 1, TYPE_NONE);
    case ARG_REDUCE:
        return callback_fits(k, nodes[2], &call, 2, args[2], (type_id_t[]){args[1], elem}, 2,
                             args[1]);
    case ARG_USE:
    case ARG_CHANGE:
        break;
    }
    return true;
}
