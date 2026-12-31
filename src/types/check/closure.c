/*
 * types/check/closure.c - Capture type collection, TYPE_KIND_FN ->
 * TYPE_KIND_CLOSURE coercion, and pending callable unification groups.
 */

#include "types/check/internal.h"

#include <inttypes.h>
#include <string.h>

static uint32_t fn_nparams(const checker_t *k, node_id_t fn_node) {
    uint32_t fi = k->c->names.fn_index[fn_node];
    if (fi == UINT32_MAX) {
        return 0;
    }
    return k->c->names.fns.items[fi].nparams;
}

bool ck_fn_has_captures(const checker_t *k, node_id_t fn_node) {
    /* Function node ids always index the main AST, even while checking an interpolation hole. */
    const ast_t *main_ast = k->in_hole ? k->main_ast : k->c->ast;
    if (fn_node == NODE_NONE || main_ast == nullptr || fn_node >= main_ast->nodes.len) {
        return false;
    }
    uint32_t fi = k->c->names.fn_index[fn_node];
    if (fi == UINT32_MAX) {
        return false;
    }
    return k->c->names.fns.items[fi].captures.len > 0;
}

bool ck_is_callable_type(const type_table_t *types, type_id_t ty) {
    const type_t *t = type_get(types, ty);
    if (t == nullptr) {
        return false;
    }
    return t->kind == TYPE_KIND_FN || t->kind == TYPE_KIND_CLOSURE ||
           t->kind == TYPE_KIND_FN_PENDING;
}

typedef struct map_group_t {
    instance_id_t owner_inst;
    node_id_t call_at;
    type_id_t self_type;
    type_id_t key_type;
    type_id_t val_type;
    type_id_t resolved_map;
    node_id_t key_needed_at;
    node_id_t val_needed_at;
    uint32_t merged_into;
    bool has_error;
} map_group_t;

static uint32_t map_group_root(const checker_t *k, uint32_t gid) {
    while ((size_t)gid < k->map_groups_len &&
           k->map_groups_items[gid].merged_into != UINT32_MAX) {
        gid = k->map_groups_items[gid].merged_into;
    }
    return gid;
}

bool ck_is_map_like(const type_table_t *types, type_id_t ty) {
    return type_is_map(types, ty) || type_is_map_pending(types, ty);
}

bool ck_is_valid_map_key(const type_table_t *types, type_id_t ty, uint32_t depth) {
    if (depth > 32) {
        return false;
    }
    if (type_is_int(ty) || ty == TYPE_BOOL || type_is_str_like(ty) || ty == TYPE_DURATION) {
        return true;
    }
    if (type_is_tuple(types, ty)) {
        const tuple_sig_t *ts = type_tuple_sig(types, ty);
        if (ts == nullptr || ts->nelems < 2) {
            return false;
        }
        for (uint32_t i = 0; i < ts->nelems; i++) {
            if (!ck_is_valid_map_key(types, ts->elems[i], depth + 1)) {
                return false;
            }
        }
        return true;
    }
    if (type_is_union(types, ty)) {
        const union_sig_t *us = type_union_sig(types, ty);
        if (us == nullptr || us->nvariants == 0) {
            return false;
        }
        for (uint32_t i = 0; i < us->nvariants; i++) {
            if (!ck_is_valid_map_key(types, us->variants[i], depth + 1)) {
                return false;
            }
        }
        return true;
    }
    return false;
}

static uint32_t group_root(const checker_t *k, uint32_t gid) {
    while (gid < k->fn_groups.len && k->fn_groups.items[gid].merged_into != UINT32_MAX) {
        gid = k->fn_groups.items[gid].merged_into;
    }
    return gid;
}

static bool type_has_pending_rec(const type_table_t *types, type_id_t ty, uint32_t depth) {
    if (depth > 32) {
        return false;
    }
    const type_t *t = type_get(types, ty);
    if (t == nullptr) {
        return false;
    }
    switch (t->kind) {
    case TYPE_KIND_FN_PENDING:
    case TYPE_KIND_MAP_PENDING:
        return true;
    case TYPE_KIND_MAP: {
        const map_sig_t *ms = type_map_sig(types, ty);
        return ms != nullptr && (type_has_pending_rec(types, ms->key, depth + 1) ||
                                 type_has_pending_rec(types, ms->val, depth + 1));
    }
    case TYPE_KIND_LIST:
    case TYPE_KIND_OPTION:
    case TYPE_KIND_SYNC:
        return type_has_pending_rec(types, t->elem_type, depth + 1);
    case TYPE_KIND_SHAPE: {
        const shape_sig_t *ss = type_shape_sig(types, ty);
        for (uint32_t i = 0; ss != nullptr && i < ss->nargs; i++) {
            if (type_has_pending_rec(types, ss->args[i], depth + 1)) {
                return true;
            }
        }
        return false;
    }
    case TYPE_KIND_TUPLE: {
        const tuple_sig_t *ts = type_tuple_sig(types, ty);
        if (ts == nullptr) {
            return false;
        }
        for (uint32_t i = 0; i < ts->nelems; i++) {
            if (type_has_pending_rec(types, ts->elems[i], depth + 1)) {
                return true;
            }
        }
        return false;
    }
    case TYPE_KIND_RESULT: {
        const result_sig_t *rs = type_result_sig(types, ty);
        return rs != nullptr && (type_has_pending_rec(types, rs->ok, depth + 1) ||
                                 type_has_pending_rec(types, rs->err, depth + 1));
    }
    case TYPE_KIND_TASK: {
        const task_sig_t *ts = type_task_sig(types, ty);
        return ts != nullptr && (type_has_pending_rec(types, ts->ok, depth + 1) ||
                                 type_has_pending_rec(types, ts->err, depth + 1));
    }
    case TYPE_KIND_UNION: {
        const union_sig_t *us = type_union_sig(types, ty);
        if (us == nullptr) {
            return false;
        }
        for (uint32_t i = 0; i < us->nvariants; i++) {
            if (type_has_pending_rec(types, us->variants[i], depth + 1)) {
                return true;
            }
        }
        return false;
    }
    case TYPE_KIND_FN: {
        fn_sig_t sig = type_fn_sig(types, ty);
        for (uint32_t i = 0; i < sig.ncaps; i++) {
            if (type_has_pending_rec(types, sig.caps[i], depth + 1)) {
                return true;
            }
        }
        return false;
    }
    case TYPE_KIND_CLOSURE: {
        const closure_sig_t *cs = type_closure_sig(types, ty);
        if (cs == nullptr) {
            return false;
        }
        for (uint32_t i = 0; i < cs->nparams; i++) {
            if (type_has_pending_rec(types, cs->params[i], depth + 1)) {
                return true;
            }
        }
        return type_has_pending_rec(types, cs->ret, depth + 1);
    }
    default:
        return false;
    }
}

bool ck_type_has_pending(const type_table_t *types, type_id_t ty) {
    return type_has_pending_rec(types, ty, 0);
}

/*
 * Unwraps a resolved `TYPE_KIND_FN_PENDING` (or compound type containing one)
 * to its concrete `TYPE_KIND_CLOSURE`. Unresolved pending types are returned as-is.
 * While type-checking (`!finalizing`), groups with `has_error` stay pending so
 * re-checks do not emit secondary signature diagnostics after the first mismatch.
 */
static type_id_t unwrap_pending_rec(checker_t *k, type_id_t ty, bool finalizing, uint32_t depth);

static type_id_t finalize_one_map_group(checker_t *k, uint32_t gid, uint32_t depth) {
    if (depth > 32 || (size_t)gid >= k->map_groups_len) {
        return TYPE_ERROR;
    }
    map_group_t *g = &k->map_groups_items[gid];
    if (g->merged_into != UINT32_MAX) {
        return finalize_one_map_group(k, map_group_root(k, gid), depth + 1);
    }
    if (g->has_error) {
        return TYPE_ERROR;
    }
    if (g->resolved_map != TYPE_NONE) {
        return g->resolved_map;
    }
    if (g->key_type != TYPE_NONE) {
        g->key_type = unwrap_pending_rec(k, g->key_type, true, depth + 1);
        if (g->key_type == TYPE_ERROR) {
            g->has_error = true;
            return TYPE_ERROR;
        }
    }
    if (g->val_type != TYPE_NONE) {
        g->val_type = unwrap_pending_rec(k, g->val_type, true, depth + 1);
        if (g->val_type == TYPE_ERROR) {
            g->has_error = true;
            return TYPE_ERROR;
        }
    }
    const fn_instance_t *owner = g->owner_inst < k->c->instances.len
                                     ? k->c->instances.items[g->owner_inst]
                                     : nullptr;
    if (g->val_needed_at != NODE_NONE && g->val_type == TYPE_NONE) {
        REPORT_PERSIST(k, owner, g->val_needed_at,
                       "cannot infer value type of empty map");
        g->has_error = true;
        return TYPE_ERROR;
    }
    if (g->key_needed_at != NODE_NONE && g->key_type == TYPE_NONE) {
        REPORT_PERSIST(k, owner, g->key_needed_at,
                       "cannot infer key type of empty map");
        g->has_error = true;
        return TYPE_ERROR;
    }
    type_id_t fk = g->key_type != TYPE_NONE ? g->key_type : TYPE_I64;
    type_id_t fv = g->val_type != TYPE_NONE ? g->val_type : TYPE_I64;
    g->resolved_map = type_map(&k->c->types, fk, fv);
    if (g->resolved_map == TYPE_NONE) {
        ck_set_oom(k);
        g->has_error = true;
        return TYPE_ERROR;
    }
    return g->resolved_map;
}

static type_id_t unwrap_pending_rec(checker_t *k, type_id_t ty, bool finalizing, uint32_t depth) {
    if (depth > 32) {
        return ty;
    }
    const type_t *t = type_get(&k->c->types, ty);
    if (t == nullptr) {
        return ty;
    }
    if (t->kind == TYPE_KIND_FN_PENDING) {
        uint32_t gid = group_root(k, t->pending_id);
        if (gid < k->fn_groups.len) {
            const fn_group_t *g = &k->fn_groups.items[gid];
            if (g->resolved_closure != TYPE_NONE && (finalizing || !g->has_error)) {
                return g->resolved_closure;
            }
            if (g->has_error) {
                return g->resolved_closure != TYPE_NONE ? g->self_type : TYPE_ERROR;
            }
            return g->self_type;
        }
        return ty;
    }
    if (t->kind == TYPE_KIND_MAP_PENDING) {
        uint32_t gid = map_group_root(k, t->pending_id);
        if ((size_t)gid < k->map_groups_len) {
            if (finalizing) {
                return finalize_one_map_group(k, gid, depth + 1);
            }
            return k->map_groups_items[gid].self_type;
        }
        return ty;
    }
    if (t->kind == TYPE_KIND_MAP) {
        const map_sig_t *ms = type_map_sig(&k->c->types, ty);
        if (ms == nullptr) {
            return ty;
        }
        type_id_t nk = unwrap_pending_rec(k, ms->key, finalizing, depth + 1);
        type_id_t nv = unwrap_pending_rec(k, ms->val, finalizing, depth + 1);
        if (nk == TYPE_ERROR || nv == TYPE_ERROR) {
            return TYPE_ERROR;
        }
        if (nk != ms->key || nv != ms->val) {
            type_id_t mty = type_map(&k->c->types, nk, nv);
            if (mty == TYPE_NONE) {
                ck_set_oom(k);
                return TYPE_ERROR;
            }
            return mty;
        }
        return ty;
    }
    if (t->kind == TYPE_KIND_FN) {
        fn_sig_t sig = type_fn_sig(&k->c->types, ty);
        if (!type_has_pending_rec(&k->c->types, ty, depth)) {
            return ty;
        }
        type_id_t *caps = ck_alloc_u32(k->c->arena, sig.ncaps);
        if (caps == nullptr) {
            ck_set_oom(k);
            return TYPE_ERROR;
        }
        for (uint32_t i = 0; i < sig.ncaps; i++) {
            caps[i] = unwrap_pending_rec(k, sig.caps[i], finalizing, depth + 1);
            if (caps[i] == TYPE_ERROR) {
                return TYPE_ERROR;
            }
        }
        type_id_t fn = type_fn(&k->c->types, sig.node, caps, sig.ncaps);
        if (fn == TYPE_NONE) {
            ck_set_oom(k);
            return TYPE_ERROR;
        }
        return fn;
    }
    if (t->kind == TYPE_KIND_LIST) {
        type_id_t inner = unwrap_pending_rec(k, t->elem_type, finalizing, depth + 1);
        if (inner == TYPE_ERROR) {
            return TYPE_ERROR;
        }
        if (inner != t->elem_type) {
            type_id_t list_ty = type_list(&k->c->types, inner);
            if (list_ty == TYPE_NONE) {
                ck_set_oom(k);
                return TYPE_ERROR;
            }
            return list_ty;
        }
        return ty;
    }
    if (t->kind == TYPE_KIND_SHAPE) {
        if (!type_has_pending_rec(&k->c->types, ty, depth)) {
            return ty;
        }
        shape_id_t sid = t->shape_id;
        const shape_info_t *shape = &k->c->names.shapes.items[sid];
        shape_id_t decl = shape->decl_shape;
        type_id_t *types = ck_alloc_u32(k->c->arena, shape->nfields);
        if (types == nullptr) {
            ck_set_oom(k);
            return TYPE_ERROR;
        }
        for (uint32_t f = 0; f < shape->nfields; f++) {
            types[f] = TYPE_NONE;
            if (shape->open[f]) {
                types[f] = unwrap_pending_rec(k, k->c->shape_field_types[sid][f], finalizing,
                                              depth + 1);
                if (types[f] == TYPE_ERROR) {
                    return TYPE_ERROR;
                }
            }
        }
        return ck_shape_version(k, decl, types);
    }
    if (t->kind == TYPE_KIND_TUPLE) {
        const tuple_sig_t *ts = type_tuple_sig(&k->c->types, ty);
        if (ts == nullptr) {
            return ty;
        }
        bool changed = false;
        type_id_t *elems = arena_alloc(k->c->arena, ts->nelems * sizeof(type_id_t));
        if (elems == nullptr) {
            ck_set_oom(k);
            return TYPE_ERROR;
        }
        for (uint32_t i = 0; i < ts->nelems; i++) {
            type_id_t ne = unwrap_pending_rec(k, ts->elems[i], finalizing, depth + 1);
            if (ne == TYPE_ERROR) {
                return TYPE_ERROR;
            }
            if (ne != ts->elems[i]) {
                changed = true;
            }
            elems[i] = ne;
        }
        if (changed) {
            type_id_t tty = type_tuple(&k->c->types, elems, ts->nelems);
            if (tty == TYPE_NONE) {
                ck_set_oom(k);
                return TYPE_ERROR;
            }
            return tty;
        }
        return ty;
    }
    if (t->kind == TYPE_KIND_SYNC) {
        type_id_t inner = unwrap_pending_rec(k, t->elem_type, finalizing, depth + 1);
        if (inner == TYPE_ERROR || inner == type_sync_elem(&k->c->types, ty)) {
            return inner == TYPE_ERROR ? TYPE_ERROR : ty;
        }
        type_id_t sync_ty = type_sync(&k->c->types, inner);
        if (sync_ty == TYPE_NONE) {
            ck_set_oom(k);
            return TYPE_ERROR;
        }
        return sync_ty;
    }
    if (t->kind == TYPE_KIND_OPTION) {
        type_id_t inner = unwrap_pending_rec(k, t->elem_type, finalizing, depth + 1);
        if (inner == TYPE_ERROR) {
            return TYPE_ERROR;
        }
        if (inner != t->elem_type) {
            type_id_t opt_ty = type_option(&k->c->types, inner);
            if (opt_ty == TYPE_NONE) {
                ck_set_oom(k);
                return TYPE_ERROR;
            }
            return opt_ty;
        }
        return ty;
    }
    if (t->kind == TYPE_KIND_RESULT) {
        const result_sig_t *rs = type_result_sig(&k->c->types, ty);
        if (rs == nullptr) {
            return ty;
        }
        type_id_t ok_ty = rs->ok;
        type_id_t err_ty = rs->err;
        type_id_t new_ok = unwrap_pending_rec(k, ok_ty, finalizing, depth + 1);
        type_id_t new_err = unwrap_pending_rec(k, err_ty, finalizing, depth + 1);
        if (new_ok == TYPE_ERROR || new_err == TYPE_ERROR) {
            return TYPE_ERROR;
        }
        if (new_ok != ok_ty || new_err != err_ty) {
            type_id_t res_ty = type_result(&k->c->types, new_ok, new_err);
            if (res_ty == TYPE_NONE) {
                ck_set_oom(k);
                return TYPE_ERROR;
            }
            return res_ty;
        }
        return ty;
    }
    if (t->kind == TYPE_KIND_TASK) {
        const task_sig_t *ts = type_task_sig(&k->c->types, ty);
        if (ts == nullptr) {
            return ty;
        }
        type_id_t ok_ty = ts->ok;
        type_id_t err_ty = ts->err;
        type_id_t new_ok = unwrap_pending_rec(k, ok_ty, finalizing, depth + 1);
        type_id_t new_err = unwrap_pending_rec(k, err_ty, finalizing, depth + 1);
        if (new_ok == TYPE_ERROR || new_err == TYPE_ERROR) {
            return TYPE_ERROR;
        }
        if (new_ok != ok_ty || new_err != err_ty) {
            type_id_t task_ty = type_task(&k->c->types, new_ok, new_err);
            if (task_ty == TYPE_NONE) {
                ck_set_oom(k);
                return TYPE_ERROR;
            }
            return task_ty;
        }
        return ty;
    }
    if (t->kind == TYPE_KIND_UNION) {
        const union_sig_t *us = type_union_sig(&k->c->types, ty);
        if (us == nullptr || us->nvariants == 0) {
            return ty;
        }
        uint32_t nv = us->nvariants;
        type_id_t stack_buf[16];
        type_id_t *vars = nv <= 16 ? stack_buf : arena_alloc(k->c->arena, nv * sizeof(type_id_t));
        if (vars == nullptr) {
            ck_set_oom(k);
            return TYPE_ERROR;
        }
        bool changed = false;
        bool still_pending = false;
        for (uint32_t i = 0; i < nv; i++) {
            type_id_t orig = type_union_sig(&k->c->types, ty)->variants[i];
            type_id_t uw = unwrap_pending_rec(k, orig, finalizing, depth + 1);
            if (uw == TYPE_ERROR) {
                return TYPE_ERROR;
            }
            if (ck_type_has_pending(&k->c->types, uw)) {
                still_pending = true;
            }
            if (uw != orig) {
                changed = true;
            }
            vars[i] = uw;
        }
        if (changed && !still_pending) {
            type_id_t uni_ty = type_union(&k->c->types, vars, nv);
            if (uni_ty == TYPE_NONE) {
                ck_set_oom(k);
                return TYPE_ERROR;
            }
            return uni_ty;
        }
        return ty;
    }
    if (t->kind == TYPE_KIND_CLOSURE) {
        const closure_sig_t *cs = type_closure_sig(&k->c->types, ty);
        if (cs == nullptr) {
            return ty;
        }
        uint32_t np = cs->nparams;
        type_id_t stack_buf[16];
        type_id_t *params = np <= 16 ? stack_buf : arena_alloc(k->c->arena, np * sizeof(type_id_t));
        if (np > 0 && params == nullptr) {
            ck_set_oom(k);
            return TYPE_ERROR;
        }
        bool changed = false;
        for (uint32_t i = 0; i < np; i++) {
            type_id_t orig = type_closure_sig(&k->c->types, ty)->params[i];
            type_id_t uw = unwrap_pending_rec(k, orig, finalizing, depth + 1);
            if (uw == TYPE_ERROR) {
                return TYPE_ERROR;
            }
            if (uw != orig) {
                changed = true;
            }
            params[i] = uw;
        }
        type_id_t orig_ret = type_closure_sig(&k->c->types, ty)->ret;
        type_id_t new_ret = unwrap_pending_rec(k, orig_ret, finalizing, depth + 1);
        if (new_ret == TYPE_ERROR) {
            return TYPE_ERROR;
        }
        if (new_ret != orig_ret) {
            changed = true;
        }
        if (changed) {
            type_id_t cl_ty = type_closure(&k->c->types, np > 0 ? params : nullptr, np, new_ret);
            if (cl_ty == TYPE_NONE) {
                ck_set_oom(k);
                return TYPE_ERROR;
            }
            return cl_ty;
        }
        return ty;
    }
    return ty;
}

type_id_t ck_unwrap_pending(checker_t *k, type_id_t ty) {
    return unwrap_pending_rec(k, ty, false, 0);
}

/*
 * What a function captures of the variable `symbol`, which has the type `type`: its value, or the
 * box that it is in (`symbol_t.boxed`).
 */
static type_id_t capture_type(checker_t *k, symbol_id_t symbol, type_id_t type) {
    if (type == TYPE_UNKNOWN && k->learning) {
        /* Any value for one that is not there, but keeps the function from being checked. */
        return TYPE_UNKNOWN;
    }
    if (!k->c->names.symbols.items[symbol].boxed || type == TYPE_NONE || type_is_sentinel(type)) {
        return type;
    }
    type_id_t box = type_list(&k->c->types, type);
    if (box == TYPE_NONE) {
        ck_set_oom(k);
        return TYPE_ERROR;
    }
    return box;
}

/*
 * Collects capture types for `fn_node` from the active enclosing instance
 * (`k->inst`). Returns TYPE_NONE on success, TYPE_UNKNOWN if any captured
 * binding's type is still unknown, or TYPE_ERROR on failure/OOM.
 */
type_id_t ck_collect_cap_types(checker_t *k, node_id_t fn_node,
                               const type_id_t **out_caps, uint32_t *out_ncaps) {
    *out_caps = nullptr;
    *out_ncaps = 0;
    uint32_t fi = k->c->names.fn_index[fn_node];
    if (fi == UINT32_MAX) {
        return TYPE_ERROR;
    }
    const fn_info_t *info = &k->c->names.fns.items[fi];
    uint32_t ncaps = (uint32_t)info->captures.len;
    if (ncaps == 0) {
        return TYPE_NONE;
    }
    type_id_t *caps = arena_alloc(k->c->arena, ncaps * sizeof(type_id_t));
    if (caps == nullptr) {
        ck_set_oom(k);
        return TYPE_ERROR;
    }
    bool saw_unk = false;
    bool saw_err = false;
    for (uint32_t i = 0; i < ncaps; i++) {
        symbol_id_t outer_sym = info->captures.items[i].outer_sym;
        const symbol_t *sym = &k->c->names.symbols.items[outer_sym];
        /* A match says what a variable is now, but the function also sees it later. */
        type_id_t ct = sym->boxed ? k->inst->slot_types[sym->slot.index]
                                  : ck_symbol_type(k, outer_sym);
        if (ct == TYPE_UNKNOWN) {
            saw_unk = saw_unk || !k->learning;
        } else if (ct == TYPE_ERROR || ct == TYPE_NONE) {
            saw_err = true;
        } else {
            ct = capture_type(k, outer_sym, ck_unwrap_pending(k, ct));
            saw_err = saw_err || ct == TYPE_ERROR;
        }
        caps[i] = ct;
    }
    if (saw_err) {
        return TYPE_ERROR;
    }
    if (saw_unk) {
        ck_saw_unknown(k);
        return TYPE_UNKNOWN;
    }
    *out_caps = caps;
    *out_ncaps = ncaps;
    return TYPE_NONE;
}

/*
 * Finds the types of what `fn_node` captures where `k->inst` names it: they
 * are bindings of `k->inst`, or it captures them too. TYPE_NONE on success,
 * TYPE_UNKNOWN when one is not known yet, else TYPE_ERROR.
 */
static type_id_t visible_cap_types(checker_t *k, node_id_t fn_node, const type_id_t **out_caps,
                                   uint32_t *out_ncaps) {
    const fn_info_t *info = &k->c->names.fns.items[k->c->names.fn_index[fn_node]];
    if (k->inst->key.fn.node == info->parent_fn) {
        return ck_collect_cap_types(k, fn_node, out_caps, out_ncaps);
    }
    const fn_info_t *own = ck_inst_info(k, k->inst);
    uint32_t ncaps = (uint32_t)info->captures.len;
    type_id_t *caps = ck_alloc_u32(k->c->arena, ncaps);
    if (caps == nullptr) {
        ck_set_oom(k);
        return TYPE_ERROR;
    }
    type_id_t status = TYPE_NONE;
    for (uint32_t i = 0; i < ncaps; i++) {
        caps[i] = TYPE_NONE;
        for (size_t j = 0; j < own->captures.len && caps[i] == TYPE_NONE; j++) {
            if (own->captures.items[j].root_sym == info->captures.items[i].root_sym) {
                caps[i] = capture_type(
                    k, own->captures.items[j].local_sym,
                    ck_unwrap_pending(k, k->inst->slot_types[own->captures.items[j].slot_index]));
            }
        }
        if (caps[i] == TYPE_NONE || caps[i] == TYPE_ERROR) {
            return TYPE_ERROR;
        }
        if (caps[i] == TYPE_UNKNOWN && !k->learning) {
            status = TYPE_UNKNOWN;
        }
    }
    *out_caps = caps;
    *out_ncaps = ncaps;
    return status;
}

type_id_t ck_fn_type(checker_t *k, node_id_t fn_node) {
    const type_id_t *caps = nullptr;
    uint32_t ncaps = 0;
    if (ck_fn_has_captures(k, fn_node)) {
        type_id_t status = visible_cap_types(k, fn_node, &caps, &ncaps);
        if (status == TYPE_UNKNOWN) {
            ck_saw_unknown(k);
        }
        if (status != TYPE_NONE) {
            return status;
        }
    }
    type_id_t type = type_fn(&k->c->types, fn_node, caps, ncaps);
    if (type == TYPE_NONE) {
        ck_set_oom(k);
        return TYPE_ERROR;
    }
    return type;
}

/*
 * Whether `g` has the function `fn_node` with captures of the types `caps`,
 * as far as these are known by now.
 */
static bool group_has_member(checker_t *k, const fn_group_t *g, node_id_t fn_node,
                             const type_id_t *caps, uint32_t ncaps) {
    for (size_t i = 0; i < g->members.len; i++) {
        const fn_group_member_t *m = &g->members.items[i];
        uint32_t same = 0;
        while (m->fn_node == fn_node && same < ncaps &&
               ck_unwrap_pending(k, m->cap_types[same]) == ck_unwrap_pending(k, caps[same])) {
            same++;
        }
        if (m->fn_node == fn_node && same == ncaps) {
            return true;
        }
    }
    return false;
}

static bool group_add_member(checker_t *k, fn_group_t *g, node_id_t fn_node,
                             const type_id_t *cap_types, uint32_t ncaps) {
    if (group_has_member(k, g, fn_node, cap_types, ncaps)) {
        return true;
    }
    fn_group_member_t mem = {
        .fn_node = fn_node,
        .cap_types = cap_types,
        .ncaps = ncaps,
        .resolved_inst = INSTANCE_NONE,
    };
    if (!array_push(k->c->arena, &g->members, mem)) {
        ck_set_oom(k);
        return false;
    }
    return true;
}

/* The first part of the value of `node`, which is stored there. */
static fn_site_t fn_site(const checker_t *k, node_id_t node) {
    return (fn_site_t){.inst = k->inst->id, .ast = k->c->ast, .node = node};
}

static bool same_site(const fn_site_t *a, const fn_site_t *b) {
    return a->node == b->node && a->part == b->part && a->inst == b->inst && a->ast == b->ast;
}

static fn_group_t *new_fn_group(checker_t *k, fn_site_t site, uint32_t nparams) {
    uint32_t gid = (uint32_t)k->fn_groups.len;
    type_id_t self_ty = type_fn_pending(&k->c->types, gid);
    if (self_ty == TYPE_NONE) {
        ck_set_oom(k);
        return nullptr;
    }
    fn_group_t g = {
        .self_type = self_ty,
        .nparams = nparams,
        .resolved_closure = TYPE_NONE,
        .merged_into = UINT32_MAX,
        .site = site,
        .at = k->in_hole ? k->hole_at : site.node,
    };
    if (!array_push(k->c->arena, &k->fn_groups, g)) {
        ck_set_oom(k);
        return nullptr;
    }
    return &k->fn_groups.items[gid];
}

/* Whether `type` is, or has in it, a kept function of which it is not known what it takes. */
static bool has_open_fn(const type_table_t *types, type_id_t type) {
    const tuple_sig_t *sig = type_tuple_sig(types, type);
    for (uint32_t i = 0; sig != nullptr && i < sig->nelems; i++) {
        if (has_open_fn(types, sig->elems[i])) {
            return true;
        }
    }
    return type_is_fn_pending(types, type);
}

/*
 * Specializes every member of `g` using `g->args` (or 0 args when nparams==0)
 * and sets `g->resolved_closure` when all members settle on the same concrete
 * return type.
 */
static type_id_t resolve_group(checker_t *k, node_id_t at, fn_group_t *g) {
    if (g->has_error) {
        return TYPE_ERROR;
    }
    if (g->resolved_closure != TYPE_NONE) {
        return g->resolved_closure;
    }
    if (g->nparams > 0 && !g->has_args) {
        ck_saw_unknown(k);
        return g->self_type;
    }
    uint32_t gid = type_fn_pending_id(&k->c->types, g->self_type);
    type_id_t ret = TYPE_NONE;
    for (uint32_t i = 0; i < g->nparams; i++) {
        g->args[i] = ck_unwrap_pending(k, g->args[i]);
    }
    bool saw_unk = false;
    bool saw_err = false;
    size_t nmembers = g->members.len;
    for (size_t i = 0; i < nmembers; i++) {
        node_id_t fn_node = k->fn_groups.items[gid].members.items[i].fn_node;
        const type_id_t *caps = k->fn_groups.items[gid].members.items[i].cap_types;
        uint32_t ncaps = k->fn_groups.items[gid].members.items[i].ncaps;
        const type_id_t *args = k->fn_groups.items[gid].args;
        uint32_t nparams = k->fn_groups.items[gid].nparams;
        fn_instance_t *inst = ck_specialize_caps(k, at, fn_node, args, nparams, caps, ncaps);
        if (inst == nullptr) {
            saw_err = true;
            continue;
        }
        k->fn_groups.items[gid].members.items[i].resolved_inst = inst->id;
        type_id_t rty = ck_unwrap_pending(k, inst->return_type);
        if (rty == TYPE_UNKNOWN || type_is_fn_pending(&k->c->types, rty)) {
            saw_unk = true;
            ck_saw_unknown(k);
            continue;
        }
        if (rty == TYPE_ERROR) {
            saw_err = true;
            continue;
        }
        if (ret == TYPE_NONE) {
            ret = rty;
        } else if (ret != rty) {
            char a[32];
            char b[32];
            REPORT_PERSIST(k, k->inst, at, "incompatible function return types: %s and %s",
                           ck_tname(k, rty, a), ck_tname(k, ret, b));
            saw_err = true;
        }
    }
    g = &k->fn_groups.items[gid];
    if (saw_err) {
        g->has_error = true;
        return TYPE_ERROR;
    }
    for (uint32_t i = 0; i < g->nparams; i++) {
        g->args[i] = ck_unwrap_pending(k, g->args[i]);
        saw_unk = saw_unk || has_open_fn(&k->c->types, g->args[i]);
    }
    if ((saw_unk && !g->settle) || ret == TYPE_NONE) {
        ck_saw_unknown(k);
        return g->self_type;
    }
    type_id_t closure_ty = type_closure(&k->c->types, g->args, g->nparams, ret);
    if (closure_ty == TYPE_NONE) {
        ck_set_oom(k);
        g->has_error = true;
        return TYPE_ERROR;
    }
    g->resolved_closure = closure_ty;
    k->field_progress = true;
    for (size_t i = 0; i < g->members.len; i++) {
        if (g->members.items[i].resolved_inst != INSTANCE_NONE) {
            ck_register_closure_member(k, closure_ty, g->members.items[i].resolved_inst);
        }
    }
    return closure_ty;
}

static bool has_node(const node_id_array_t *list, node_id_t node) {
    for (size_t i = 0; i < list->len; i++) {
        if (list->items[i] == node) {
            return true;
        }
    }
    return false;
}

static void add_node(checker_t *k, node_id_array_t *list, node_id_t node) {
    if (!has_node(list, node) && !array_push(k->c->arena, list, node)) {
        ck_set_oom(k);
    }
}

static bool has_place(const fn_place_array_t *list, const fn_place_t *place) {
    for (size_t i = 0; i < list->len; i++) {
        const fn_place_t *it = &list->items[i];
        if (it->node == place->node && it->part == place->part && it->at == place->at) {
            return true;
        }
    }
    return false;
}

static void add_place(checker_t *k, fn_place_array_t *list, const fn_place_t *place) {
    if (!has_place(list, place) && !array_push(k->c->arena, list, *place)) {
        ck_set_oom(k);
    }
}

/* `site` in all instances, with `at` as for its group. */
static fn_place_t place_of(const fn_site_t *site, node_id_t at) {
    return (fn_place_t){.at = at, .node = site->node, .part = site->part};
}

/* Whether the function `type` at `site` stays what it is; see fn_uses_t. */
static bool is_direct(checker_t *k, const fn_site_t *site, type_id_t type) {
    fn_place_t place = place_of(site, k->in_hole ? k->hole_at : site->node);
    if (!has_place(&k->uses->direct, &place) || has_place(&k->uses->mixed, &place)) {
        return false;
    }
    direct_fn_t direct = {
        .place = place, .inst = site->inst, .holder = NODE_NONE, .type = type};
    if (!array_push(k->c->arena, &k->directs, direct)) {
        ck_set_oom(k);
    }
    return true;
}

/*
 * Another function comes to where the function `type` stayed what it is: not in
 * the next check. That is the last such place here, which got it from the others.
 */
static void note_mixed(checker_t *k, type_id_t type) {
    for (size_t i = k->directs.len; i-- > 0;) {
        const direct_fn_t *direct = &k->directs.items[i];
        if (direct->type == type && direct->inst == k->inst->id && direct->holder == NODE_NONE) {
            add_place(k, &k->uses->mixed, &direct->place);
            return;
        }
    }
}

/* note_mixed() for each function in `type`, at all places from where `holder` got it. */
static void note_held_mixed(checker_t *k, node_id_t holder, type_id_t type) {
    const tuple_sig_t *sig = type_tuple_sig(&k->c->types, type);
    for (uint32_t i = 0; sig != nullptr && i < sig->nelems; i++) {
        note_held_mixed(k, holder, sig->elems[i]);
    }
    for (size_t i = 0; holder != NODE_NONE && i < k->directs.len; i++) {
        if (k->directs.items[i].type == type && k->directs.items[i].holder == holder) {
            add_place(k, &k->uses->mixed, &k->directs.items[i].place);
        }
    }
}

bool ck_replaces_fn(checker_t *k, node_id_t at, node_id_t holder, type_id_t held, type_id_t type) {
    if (held == type || type_is_sentinel(type) || !ck_has_known_fn(&k->c->types, held)) {
        return false;
    }
    note_held_mixed(k, holder, held);
    char a[64];
    char b[64];
    REPORT(k, at, "incompatible function types: %s and %s", ck_tname(k, held, a),
           ck_tname(k, type, b));
    return true;
}

/* Whether a call with a `type` instead of a `want` is one with another function. */
static bool other_fn(const checker_t *k, type_id_t want, type_id_t type) {
    return ck_has_known_fn(&k->c->types, want) || ck_has_known_fn(&k->c->types, type);
}

type_id_t ck_pending_arg(const checker_t *k, type_id_t callee, uint32_t index) {
    const fn_group_t *g =
        &k->fn_groups.items[group_root(k, type_fn_pending_id(&k->c->types, callee))];
    return g->has_args && index < g->nparams ? g->args[index] : TYPE_NONE;
}

bool ck_takes_kept(const checker_t *k, type_id_t callee) {
    const fn_group_t *g =
        &k->fn_groups.items[group_root(k, type_fn_pending_id(&k->c->types, callee))];
    for (size_t i = 0; i < g->members.len; i++) {
        if (has_node(&k->uses->takes_kept, g->members.items[i].fn_node)) {
            return true;
        }
    }
    return false;
}

/* Has the kept functions `a` and `b`, one of which is pending, be of one type. */
static bool join_kept(checker_t *k, node_id_t at, type_id_t a, type_id_t b) {
    const type_table_t *types = &k->c->types;
    bool a_pd = type_is_fn_pending(types, a);
    bool b_pd = type_is_fn_pending(types, b);
    if (!(a_pd && (b_pd || type_is_closure(types, b))) && !(b_pd && type_is_closure(types, a))) {
        return false;
    }
    return ck_unify_callable(k, at, a, b) != TYPE_ERROR;
}

static bool set_group_args(checker_t *k, node_id_t at, fn_group_t *g,
                           const type_id_t *args, uint32_t nargs) {
    if (g->nparams != nargs) {
        if (!g->arity_mismatch) {
            REPORT_PERSIST(k, k->inst, at,
                           "function takes %" PRIu32 " argument%s, but %" PRIu32 " %s given",
                           g->nparams, g->nparams == 1 ? "" : "s", nargs,
                           nargs == 1 ? "was" : "were");
            g->arity_mismatch = true;
        }
        g->has_error = true;
        return false;
    }
    if (g->has_args) {
        uint32_t gid = type_fn_pending_id(&k->c->types, g->self_type);
        for (uint32_t i = 0; i < nargs; i++) {
            type_id_t want = ck_unwrap_pending(k, g->args[i]);
            type_id_t type = ck_unwrap_pending(k, args[i]);
            bool same = want == type || join_kept(k, at, want, type);
            g = &k->fn_groups.items[gid];
            if (!same) {
                char a[32];
                char b[32];
                REPORT_PERSIST(k, k->inst, at,
                               "mismatched function argument type: %s, expected %s",
                               ck_tname(k, args[i], a), ck_tname(k, g->args[i], b));
                g->has_error = true;
                g->no_type = !other_fn(k, g->args[i], args[i]);
                for (size_t m = 0; !g->no_type && m < g->members.len; m++) {
                    add_node(k, &k->uses->takes_kept, g->members.items[m].fn_node);
                }
                note_mixed(k, want);
                note_mixed(k, type);
                return false;
            }
        }
        return true;
    }
    if (nargs > 0) {
        type_id_t *copy = arena_alloc(k->c->arena, nargs * sizeof(type_id_t));
        if (copy == nullptr) {
            ck_set_oom(k);
            g->has_error = true;
            return false;
        }
        memcpy(copy, args, nargs * sizeof(type_id_t));
        g->args = copy;
    }
    g->has_args = true;
    k->field_progress = true;
    return true;
}

/* The type `target_closure` when the function `fn_ty` can be one, else an error or unknown. */
static type_id_t coerce_fn(checker_t *k, node_id_t at, type_id_t fn_ty,
                           type_id_t target_closure) {
    const closure_sig_t *cs = type_closure_sig(&k->c->types, target_closure);
    node_id_t fn_node = type_fn_node(&k->c->types, fn_ty);
    if (cs == nullptr || fn_node == NODE_NONE) {
        return TYPE_ERROR;
    }
    uint32_t np = fn_nparams(k, fn_node);
    if (np != cs->nparams) {
        char buf[64];
        type_name(&k->c->types, target_closure, buf, sizeof buf);
        REPORT(k, at, "function takes %" PRIu32 " argument%s, expected %s",
               np, np == 1 ? "" : "s", buf);
        return TYPE_ERROR;
    }
    fn_instance_t *inst = ck_specialize(k, at, fn_ty, cs->params, cs->nparams);
    if (inst == nullptr) {
        return TYPE_ERROR;
    }
    type_id_t rty = ck_unwrap_pending(k, inst->return_type);
    if (rty == TYPE_UNKNOWN || type_is_fn_pending(&k->c->types, rty)) {
        ck_saw_unknown(k);
        return TYPE_UNKNOWN;
    }
    if (rty == TYPE_ERROR) {
        return TYPE_ERROR;
    }
    if (rty != cs->ret) {
        char a[32];
        char b[32];
        REPORT(k, at, "function returns %s, expected %s",
               ck_tname(k, rty, a), ck_tname(k, cs->ret, b));
        return TYPE_ERROR;
    }
    ck_register_closure_member(k, target_closure, inst->id);
    return target_closure;
}

static closure_spawn_info_t *ensure_closure_spawn_info(checker_t *k, type_id_t closure_ty) {
    const type_t *t = type_get(&k->c->types, closure_ty);
    if (t == nullptr || t->kind != TYPE_KIND_CLOSURE) {
        return nullptr;
    }
    uint32_t cid = t->closure_id;
    while (k->closure_spawns.len <= cid) {
        closure_spawn_info_t empty = {0};
        if (!array_push(k->c->arena, &k->closure_spawns, empty)) {
            ck_set_oom(k);
            return nullptr;
        }
    }
    return &k->closure_spawns.items[cid];
}

static bool sync_one_closure_spawn_info(checker_t *k, closure_spawn_info_t *info) {
    bool changed = false;
    bool any_unk = false;
    for (size_t i = 0; i < info->members.len; i++) {
        instance_id_t mid = info->members.items[i];
        if (mid >= k->c->instances.len) {
            continue;
        }
        const fn_instance_t *m = k->c->instances.items[mid];
        if (!k->spawns_settled && (m->spawned_unknown || !m->checked)) {
            any_unk = true;
        }
        for (size_t j = 0; j < m->spawned_err_types.len; j++) {
            type_id_t ety = m->spawned_err_types.items[j];
            if (ety == TYPE_NEVER || ety == TYPE_NONE || ety == TYPE_ERROR ||
                ety == TYPE_UNKNOWN) {
                continue;
            }
            bool dup = false;
            for (size_t d = 0; d < info->err_types.len; d++) {
                if (info->err_types.items[d] == ety) {
                    dup = true;
                    break;
                }
            }
            if (!dup) {
                if (!array_push(k->c->arena, &info->err_types, ety)) {
                    ck_set_oom(k);
                    return false;
                }
                changed = true;
            }
        }
    }
    if (any_unk != info->saw_unknown) {
        info->saw_unknown = any_unk;
        changed = true;
    }
    if (changed) {
        k->field_progress = true;
        for (size_t c = 0; c < info->callers.len; c++) {
            instance_id_t caller_id = info->callers.items[c];
            if (caller_id < k->c->instances.len) {
                k->c->instances.items[caller_id]->saw_unknown = true;
            }
        }
    }
    return changed;
}

void ck_note_other_arg(checker_t *k, type_id_t closure, type_id_t want, type_id_t type) {
    const closure_spawn_info_t *info = ensure_closure_spawn_info(k, closure);
    if (!other_fn(k, want, type)) {
        if (!array_push(k->c->arena, &k->other_args, closure)) {
            ck_set_oom(k);
        }
        return;
    }
    for (size_t i = 0; info != nullptr && i < info->members.len; i++) {
        add_node(k, &k->uses->takes_kept,
                 k->c->instances.items[info->members.items[i]]->key.fn.node);
    }
}

static void register_closure_caller(checker_t *k, closure_spawn_info_t *info) {
    instance_id_t cid = k->inst->id;
    for (size_t i = 0; i < info->callers.len; i++) {
        if (info->callers.items[i] == cid) {
            return;
        }
    }
    if (!array_push(k->c->arena, &info->callers, cid)) {
        ck_set_oom(k);
    }
}

void ck_register_closure_member(checker_t *k, type_id_t closure_ty, instance_id_t member_id) {
    if (member_id == INSTANCE_NONE) {
        return;
    }
    closure_spawn_info_t *info = ensure_closure_spawn_info(k, closure_ty);
    if (info == nullptr) {
        return;
    }
    bool found = false;
    for (size_t i = 0; i < info->members.len; i++) {
        if (info->members.items[i] == member_id) {
            found = true;
            break;
        }
    }
    if (!found && !array_push(k->c->arena, &info->members, member_id)) {
        ck_set_oom(k);
        return;
    }
    (void)sync_one_closure_spawn_info(k, info);
}

void ck_sync_closure_spawns(checker_t *k) {
    for (size_t i = 0; i < k->closure_spawns.len && !k->c->oom; i++) {
        (void)sync_one_closure_spawn_info(k, &k->closure_spawns.items[i]);
    }
}

void ck_propagate_closure_spawns(checker_t *k, type_id_t closure_ty) {
    closure_spawn_info_t *info = ensure_closure_spawn_info(k, closure_ty);
    if (info == nullptr) {
        return;
    }
    register_closure_caller(k, info);
    (void)sync_one_closure_spawn_info(k, info);
    if (info->saw_unknown) {
        ck_record_spawned_task(k, SYMBOL_NONE, TYPE_UNKNOWN);
    }
    for (size_t i = 0; i < info->err_types.len; i++) {
        ck_record_spawned_task(k, SYMBOL_NONE, info->err_types.items[i]);
    }
}

void ck_closure_spawn_status(checker_t *k, type_id_t closure_ty, bool *out_err, bool *out_unk) {
    *out_err = false;
    *out_unk = false;
    closure_spawn_info_t *info = ensure_closure_spawn_info(k, closure_ty);
    if (info == nullptr) {
        return;
    }
    register_closure_caller(k, info);
    (void)sync_one_closure_spawn_info(k, info);
    *out_err = info->err_types.len > 0;
    *out_unk = info->saw_unknown;
}

/* What a kept function of the type `closure_ty` calls when it is `fn_ty`, or INSTANCE_NONE. */
static instance_id_t kept_target(checker_t *k, node_id_t expr, type_id_t fn_ty,
                                 type_id_t closure_ty) {
    const closure_sig_t *cs = type_closure_sig(&k->c->types, closure_ty);
    if (cs == nullptr) {
        return INSTANCE_NONE;
    }
    /* What it captured may have been unknown when the closure type was found. */
    const fn_instance_t *target = ck_specialize(k, expr, fn_ty, cs->params, cs->nparams);
    if (target == nullptr) {
        return INSTANCE_NONE;
    }
    type_id_t ret = ck_unwrap_pending(k, target->return_type);
    if (ret != cs->ret && !type_is_sentinel(ret) && !ck_type_has_pending(&k->c->types, ret)) {
        char a[32];
        char b[32];
        REPORT(k, expr, "incompatible function return types: %s and %s", ck_tname(k, ret, a),
               ck_tname(k, cs->ret, b));
        return INSTANCE_NONE;
    }
    ck_register_closure_member(k, closure_ty, target->id);
    return target->id;
}

/*
 * Adds to `out` what the functions call that are named in `from` and kept in
 * `to`, the same value converted. False when that is not known for all.
 */
static bool conversion_targets(checker_t *k, node_id_t expr, type_id_t from, type_id_t to,
                               instance_id_array_t *out) {
    if (from == to) {
        return true;
    }
    if (type_fn_node(&k->c->types, from) != NODE_NONE) {
        instance_id_t target = kept_target(k, expr, from, to);
        if (target != INSTANCE_NONE && !array_push(k->c->arena, out, target)) {
            ck_set_oom(k);
        }
        return target != INSTANCE_NONE;
    }
    const tuple_sig_t *parts = type_tuple_sig(&k->c->types, from);
    const tuple_sig_t *kept = type_tuple_sig(&k->c->types, to);
    bool known = true;
    for (uint32_t i = 0; known && parts != nullptr && kept != nullptr && i < parts->nelems; i++) {
        known = conversion_targets(k, expr, parts->elems[i], kept->elems[i], out);
    }
    return known;
}

/* Whether `node` is computed, rather than the name or the text of a function. */
static bool gives_value(const checker_t *k, node_id_t id, const ast_node_t *node) {
    return node->kind == AST_CALL || node->kind == AST_TUPLE_INDEX || node->kind == AST_INDEX ||
           node->kind == AST_RECEIVER || node->kind == AST_EFFECT ||
           (node->kind == AST_FIELD && (k->c->names.flags[id] & RESOLVE_F_MOD_REF) == 0);
}

/* Has the value of `expr` converted from the type `from` to `to` once it is there. */
static void record_conversion(checker_t *k, node_id_t expr, type_id_t from, type_id_t to) {
    instance_id_array_t targets = {0};
    if (!conversion_targets(k, expr, from, to, &targets)) {
        return;
    }
    fn_instance_t *inst = k->inst;
    const ast_node_t *node = ast_get(k->c->ast, expr);
    type_id_t whole = check_type_of(k->c, inst->id, expr);
    if (type_is_result(&k->c->types, whole) || type_is_option(&k->c->types, whole)) {
        /* Only when what the call returns stays what it is; see fn_uses_t. */
        REPORT(k, expr, "bind this function to a name first");
        return;
    }
    ck_set_type(k, expr, to);
    while (node != nullptr && node->kind == AST_GROUP) {
        expr = node->a;
        node = ast_get(k->c->ast, expr);
        ck_set_type(k, expr, to);
    }
    if (node == nullptr || expr < inst->lo || expr - inst->lo >= inst->count) {
        return;
    }
    if (type_fn_node(&k->c->types, from) != NODE_NONE && !gives_value(k, expr, node)) {
        /* It is made as a kept one right away. */
        inst->targets[expr - inst->lo] = targets.items[0];
        return;
    }
    for (size_t i = 0; i < inst->convs.len; i++) {
        if (inst->convs.items[i].node == expr) {
            /* What was found before may be converted already in `from`. */
            inst->convs.items[i].targets = targets.items;
            return;
        }
    }
    fn_conv_t conv = {.node = expr, .from = from, .targets = targets.items};
    if (!array_push(k->c->arena, &inst->convs, conv)) {
        ck_set_oom(k);
    }
}

type_id_t ck_unify_callable(checker_t *k, node_id_t at, type_id_t a, type_id_t b) {
    a = ck_unwrap_pending(k, a);
    b = ck_unwrap_pending(k, b);
    if (a == TYPE_ERROR || b == TYPE_ERROR) {
        return TYPE_ERROR;
    }
    if (a == TYPE_UNKNOWN || b == TYPE_UNKNOWN) {
        ck_saw_unknown(k);
        return TYPE_UNKNOWN;
    }
    if (a == b) {
        return a;
    }
    bool a_cl = type_is_closure(&k->c->types, a);
    bool b_cl = type_is_closure(&k->c->types, b);
    if (a_cl && b_cl) {
        if (!array_push(k->c->arena, &k->other_args, a) ||
            !array_push(k->c->arena, &k->other_args, b)) {
            ck_set_oom(k);
        }
        char ab[64];
        char bb[64];
        type_name(&k->c->types, a, ab, sizeof ab);
        type_name(&k->c->types, b, bb, sizeof bb);
        REPORT(k, at, "incompatible function types: %s and %s", ab, bb);
        return TYPE_ERROR;
    }
    if (a_cl || b_cl) {
        type_id_t cl = a_cl ? a : b;
        type_id_t other = a_cl ? b : a;
        const closure_sig_t *cs = type_closure_sig(&k->c->types, cl);
        if (type_fn_node(&k->c->types, other) != NODE_NONE) {
            return coerce_fn(k, at, other, cl);
        }
        if (type_is_fn_pending(&k->c->types, other)) {
            uint32_t gid = group_root(k, type_fn_pending_id(&k->c->types, other));
            if (gid >= k->fn_groups.len) {
                return TYPE_ERROR;
            }
            if (!set_group_args(k, at, &k->fn_groups.items[gid], cs->params, cs->nparams)) {
                return TYPE_ERROR;
            }
            type_id_t r = resolve_group(k, at, &k->fn_groups.items[gid]);
            if (type_is_closure(&k->c->types, r) && r != cl) {
                char ab[64];
                char bb[64];
                type_name(&k->c->types, r, ab, sizeof ab);
                type_name(&k->c->types, cl, bb, sizeof bb);
                REPORT(k, at, "incompatible function types: %s and %s", ab, bb);
                return TYPE_ERROR;
            }
            return r;
        }
        return TYPE_ERROR;
    }
    bool a_fn = type_fn_node(&k->c->types, a) != NODE_NONE;
    bool b_fn = type_fn_node(&k->c->types, b) != NODE_NONE;
    bool a_pd = type_is_fn_pending(&k->c->types, a);
    bool b_pd = type_is_fn_pending(&k->c->types, b);
    if (!((a_fn || a_pd) && (b_fn || b_pd))) {
        return TYPE_ERROR;
    }
    uint32_t np_a = a_fn ? fn_nparams(k, type_fn_node(&k->c->types, a))
                         : k->fn_groups.items[type_fn_pending_id(&k->c->types, a)].nparams;
    uint32_t np_b = b_fn ? fn_nparams(k, type_fn_node(&k->c->types, b))
                         : k->fn_groups.items[type_fn_pending_id(&k->c->types, b)].nparams;
    if (np_a != np_b) {
        REPORT(k, at, "incompatible function arities: %" PRIu32 " and %" PRIu32, np_a, np_b);
        return TYPE_ERROR;
    }
    uint32_t gid = UINT32_MAX;
    if (a_pd) {
        gid = group_root(k, type_fn_pending_id(&k->c->types, a));
        uint32_t other = b_pd ? group_root(k, type_fn_pending_id(&k->c->types, b)) : gid;
        /* Into the older one: instances that have it as an argument stay the same ones. */
        gid = other < gid ? other : gid;
    } else if (b_pd) {
        gid = group_root(k, type_fn_pending_id(&k->c->types, b));
    } else {
        /* Reuse an existing group created at this same site across fixpoint passes. */
        fn_site_t site = fn_site(k, at);
        for (uint32_t i = 0; i < k->fn_groups.len; i++) {
            if (same_site(&k->fn_groups.items[i].site, &site) &&
                k->fn_groups.items[i].nparams == np_a) {
                gid = group_root(k, i);
                break;
            }
        }
        if (gid == UINT32_MAX) {
            fn_group_t *g = new_fn_group(k, site, np_a);
            if (g == nullptr) {
                return TYPE_ERROR;
            }
            gid = type_fn_pending_id(&k->c->types, g->self_type);
        }
    }
    /* Add members from a and b. */
    type_id_t pair[2] = {a, b};
    for (int p = 0; p < 2; p++) {
        type_id_t ty = pair[p];
        fn_sig_t sig = type_fn_sig(&k->c->types, ty);
        if (sig.node != NODE_NONE) {
            if (!group_add_member(k, &k->fn_groups.items[gid], sig.node, sig.caps, sig.ncaps)) {
                return TYPE_ERROR;
            }
        } else {
            uint32_t ogid = group_root(k, type_fn_pending_id(&k->c->types, ty));
            if (ogid == gid || ogid >= k->fn_groups.len) {
                continue;
            }
            if (k->fn_groups.items[ogid].has_args) {
                if (!set_group_args(k, at, &k->fn_groups.items[gid],
                                    k->fn_groups.items[ogid].args,
                                    k->fn_groups.items[ogid].nparams)) {
                    return TYPE_ERROR;
                }
            }
            size_t om = k->fn_groups.items[ogid].members.len;
            for (size_t i = 0; i < om; i++) {
                fn_group_member_t m = k->fn_groups.items[ogid].members.items[i];
                if (!group_add_member(k, &k->fn_groups.items[gid], m.fn_node,
                                      m.cap_types, m.ncaps)) {
                    return TYPE_ERROR;
                }
            }
            k->fn_groups.items[ogid].resolved_closure = TYPE_NONE;
            k->fn_groups.items[ogid].merged_into = gid;
        }
    }
    return resolve_group(k, at, &k->fn_groups.items[gid]);
}

bool ck_has_known_fn(const type_table_t *types, type_id_t type) {
    const tuple_sig_t *sig = type_tuple_sig(types, type);
    for (uint32_t i = 0; sig != nullptr && i < sig->nelems; i++) {
        if (ck_has_known_fn(types, sig->elems[i])) {
            return true;
        }
    }
    return type_fn_node(types, type) != NODE_NONE;
}

type_id_t ck_open_kept_type(checker_t *k, node_id_t node, uint32_t part, uint32_t nparams) {
    fn_site_t site = fn_site(k, node);
    site.part = part;
    for (uint32_t i = 0; i < k->fn_groups.len; i++) {
        if (same_site(&k->fn_groups.items[i].site, &site)) {
            return ck_unwrap_pending(k, k->fn_groups.items[i].self_type);
        }
    }
    const fn_group_t *g = new_fn_group(k, site, nparams);
    return g == nullptr ? TYPE_ERROR : g->self_type;
}

/* The type of the function `type`, which is at `site`, as a kept one. */
static type_id_t kept_fn(checker_t *k, fn_site_t site, type_id_t type) {
    fn_sig_t sig = type_fn_sig(&k->c->types, type);
    uint32_t gid = UINT32_MAX;
    for (uint32_t i = 0; i < k->fn_groups.len && gid == UINT32_MAX; i++) {
        uint32_t root = group_root(k, i);
        if (same_site(&k->fn_groups.items[i].site, &site) &&
            group_has_member(k, &k->fn_groups.items[root], sig.node, sig.caps, sig.ncaps)) {
            gid = root;
        }
    }
    if (gid == UINT32_MAX) {
        fn_group_t *g = new_fn_group(k, site, fn_nparams(k, sig.node));
        if (g == nullptr || !group_add_member(k, g, sig.node, sig.caps, sig.ncaps)) {
            return TYPE_ERROR;
        }
        gid = type_fn_pending_id(&k->c->types, g->self_type);
    }
    return resolve_group(k, site.node, &k->fn_groups.items[gid]);
}

/* The type with kept functions of a value of `type`, or a part of one, at `site`: ck_keep_fns(). */
static type_id_t kept_type(checker_t *k, fn_site_t *site, type_id_t type, type_id_t want) {
    const type_table_t *types = &k->c->types;
    type = ck_unwrap_pending(k, type);
    want = ck_unwrap_pending(k, want);
    const tuple_sig_t *sig = type_tuple_sig(types, type);
    if (sig == nullptr) {
        fn_site_t own = *site;
        site->part++;
        bool named = type_fn_node(types, type) != NODE_NONE;
        if (type != want && (named || type_is_fn_pending(types, type)) &&
            (type_is_closure(types, want) || type_is_fn_pending(types, want))) {
            return ck_unify_callable(k, own.node, want, type);
        }
        if (type != want && ck_is_callable_type(types, type)) {
            note_mixed(k, want);
        }
        return named && !is_direct(k, &own, type) ? kept_fn(k, own, type) : type;
    }
    const tuple_sig_t *wanted = type_tuple_sig(types, want);
    uint32_t nelems = sig->nelems;
    type_id_t *kept = ck_alloc_u32(k->c->arena, nelems);
    if (kept == nullptr) {
        ck_set_oom(k);
        return TYPE_ERROR;
    }
    for (uint32_t i = 0; i < nelems; i++) {
        kept[i] = kept_type(k, site, sig->elems[i],
                            wanted != nullptr && i < wanted->nelems ? wanted->elems[i]
                                                                    : TYPE_NONE);
        if (type_is_sentinel(kept[i])) {
            return kept[i];
        }
    }
    type_id_t tuple = type_tuple(&k->c->types, kept, nelems);
    if (tuple == TYPE_NONE) {
        ck_set_oom(k);
        return TYPE_ERROR;
    }
    return tuple;
}

type_id_t ck_kept_type(checker_t *k, node_id_t at, type_id_t type, type_id_t want) {
    fn_site_t site = fn_site(k, at);
    return kept_type(k, &site, type, want);
}

/* ck_keep_fns() for a tuple literal, whose parts are made as what they become. */
static type_id_t keep_tuple_fns(checker_t *k, node_id_t id, type_id_t type, type_id_t want) {
    const type_id_t *elems = type_tuple_sig(&k->c->types, type)->elems;
    const tuple_sig_t *wanted = type_tuple_sig(&k->c->types, want);
    node_list_t kids = ast_kids(k->c->ast, id);
    type_id_t *kept = ck_alloc_u32(k->c->arena, kids.len);
    if (kept == nullptr) {
        ck_set_oom(k);
        return TYPE_ERROR;
    }
    for (uint32_t i = 0; i < kids.len; i++) {
        kept[i] = ck_keep_fns(k, kids.items[i], elems[i],
                              wanted != nullptr && i < wanted->nelems ? wanted->elems[i]
                                                                      : TYPE_NONE);
        if (type_is_sentinel(kept[i])) {
            return kept[i];
        }
    }
    type_id_t tuple = type_tuple(&k->c->types, kept, kids.len);
    if (tuple == TYPE_NONE) {
        ck_set_oom(k);
        return TYPE_ERROR;
    }
    ck_set_type(k, id, tuple);
    return tuple;
}

type_id_t ck_keep_fns(checker_t *k, node_id_t expr, type_id_t type, type_id_t want) {
    const type_table_t *types = &k->c->types;
    type = ck_unwrap_pending(k, type);
    bool named = ck_has_known_fn(types, type);
    if (!named && !ck_type_has_pending(types, type) && !ck_has_known_fn(types, want)) {
        return type;
    }
    const ast_node_t *node = ast_get(k->c->ast, expr);
    if (type_is_tuple(types, type) && node != nullptr && node->kind == AST_TUPLE) {
        return keep_tuple_fns(k, expr, type, ck_unwrap_pending(k, want));
    }
    fn_site_t site = fn_site(k, expr);
    type_id_t kept = kept_type(k, &site, type, want);
    if (named && !type_is_sentinel(kept) && kept != type) {
        record_conversion(k, expr, type, kept);
    }
    return kept;
}

type_id_t ck_keep_fns_in(checker_t *k, node_id_t holder, node_id_t expr, type_id_t type,
                         type_id_t want) {
    size_t before = k->directs.len;
    type_id_t kept = ck_keep_fns(k, expr, type, want);
    for (size_t i = before; i < k->directs.len; i++) {
        k->directs.items[i].holder = holder;
    }
    return kept;
}

/* Whether `type` is `part`, or a function or tuple with that in it. */
static bool type_holds(const type_table_t *types, type_id_t type, type_id_t part) {
    fn_sig_t sig = type_fn_sig(types, type);
    bool holds = type == part;
    for (uint32_t i = 0; i < sig.ncaps && !holds; i++) {
        holds = type_holds(types, sig.caps[i], part);
    }
    const tuple_sig_t *tuple = type_tuple_sig(types, type);
    for (uint32_t i = 0; tuple != nullptr && i < tuple->nelems && !holds; i++) {
        holds = type_holds(types, tuple->elems[i], part);
    }
    return holds;
}

/* Whether what is being checked was given a value of `type`, or one with that in it. */
static bool was_given(const checker_t *k, type_id_t type) {
    const inst_key_t *key = &k->inst->key;
    bool given = false;
    for (uint32_t i = 0; i < key->nargs && !given; i++) {
        given = type_holds(&k->c->types, key->args[i], type);
    }
    for (uint32_t i = 0; i < key->ncaps && !given; i++) {
        given = type_holds(&k->c->types, key->cap_types[i], type);
    }
    return given;
}

/* Whether `type` has the function `node` in it, in a version that was_given(). */
static bool wraps_given(const checker_t *k, type_id_t type, node_id_t node) {
    const type_table_t *types = &k->c->types;
    fn_sig_t sig = type_fn_sig(types, type);
    bool wraps = false;
    for (uint32_t i = 0; i < sig.ncaps && !wraps; i++) {
        wraps = (type_fn_node(types, sig.caps[i]) == node && was_given(k, sig.caps[i])) ||
                wraps_given(k, sig.caps[i], node);
    }
    const tuple_sig_t *tuple = type_tuple_sig(types, type);
    for (uint32_t i = 0; tuple != nullptr && i < tuple->nelems && !wraps; i++) {
        wraps = (type_fn_node(types, tuple->elems[i]) == node &&
                 was_given(k, tuple->elems[i])) ||
                wraps_given(k, tuple->elems[i], node);
    }
    return wraps;
}

/* Whether the function that is being checked is there because it was called before. */
static bool in_recursion(const checker_t *k) {
    const fn_instance_t *inst = k->inst;
    for (instance_id_t id = inst->caller; id != INSTANCE_NONE;
         id = k->c->instances.items[id]->caller) {
        if (k->c->instances.items[id]->key.fn.node == inst->key.fn.node) {
            return true;
        }
    }
    return false;
}

/* Whether the kept function `type` can be a version of one that `g` has. */
static bool has_version(checker_t *k, type_id_t type, const fn_group_t *g) {
    const type_table_t *types = &k->c->types;
    const closure_spawn_info_t *known = ensure_closure_spawn_info(k, type);
    const fn_group_t *open = nullptr;
    if (type_is_fn_pending(types, type)) {
        open = &k->fn_groups.items[group_root(k, type_fn_pending_id(types, type))];
    }
    for (size_t i = 0; i < g->members.len; i++) {
        node_id_t node = g->members.items[i].fn_node;
        for (size_t j = 0; known != nullptr && j < known->members.len; j++) {
            if (k->c->instances.items[known->members.items[j]]->key.fn.node == node) {
                return true;
            }
        }
        for (size_t j = 0; open != nullptr && j < open->members.len; j++) {
            if (open->members.items[j].fn_node == node) {
                return true;
            }
        }
    }
    return false;
}

/* The type of a kept function in `type`, other than `pending`, that has_version() of it. */
static type_id_t earlier_version(checker_t *k, type_id_t type, type_id_t pending) {
    const type_table_t *types = &k->c->types;
    type = ck_unwrap_pending(k, type);
    if (type_is_fn_pending(types, type) || type_is_closure(types, type)) {
        const fn_group_t *g =
            &k->fn_groups.items[group_root(k, type_fn_pending_id(types, pending))];
        return type != pending && has_version(k, type, g) ? type : TYPE_NONE;
    }
    if (type_is_list(types, type)) {
        return earlier_version(k, type_list_elem(types, type), pending);
    }
    type_id_t found = TYPE_NONE;
    fn_sig_t sig = type_fn_sig(types, type);
    for (uint32_t i = 0; i < sig.ncaps && found == TYPE_NONE; i++) {
        found = earlier_version(k, sig.caps[i], pending);
    }
    const tuple_sig_t *tuple = type_tuple_sig(types, type);
    for (uint32_t i = 0; tuple != nullptr && i < tuple->nelems && found == TYPE_NONE; i++) {
        found = earlier_version(k, tuple->elems[i], pending);
    }
    return found;
}

/*
 * In a recursion, has the kept functions in `type`, for the next turn, be of
 * one type with the versions of them that this turn was given.
 */
static void join_turns(checker_t *k, node_id_t arg, type_id_t type) {
    const type_table_t *types = &k->c->types;
    type = ck_unwrap_pending(k, type);
    if (type_is_list(types, type)) {
        join_turns(k, arg, type_list_elem(types, type));
        return;
    }
    const tuple_sig_t *tuple = type_tuple_sig(types, type);
    for (uint32_t i = 0; tuple != nullptr && i < tuple->nelems; i++) {
        join_turns(k, arg, tuple->elems[i]);
    }
    if (!type_is_fn_pending(types, type)) {
        return;
    }
    const inst_key_t *key = &k->inst->key;
    type_id_t earlier = TYPE_NONE;
    for (uint32_t i = 0; i < key->nargs && earlier == TYPE_NONE; i++) {
        earlier = earlier_version(k, key->args[i], type);
    }
    for (uint32_t i = 0; i < key->ncaps && earlier == TYPE_NONE; i++) {
        earlier = earlier_version(k, key->cap_types[i], type);
    }
    if (earlier != TYPE_NONE) {
        (void)ck_unify_callable(k, arg, earlier, type);
    }
}

/*
 * In a recursion, whether a function that is in the tuple or list `type` wraps
 * one that this turn was given: with one type for each turn there is no end.
 * It only stayed what it is because of fn_uses_t, so not in the next check.
 */
static bool grows_inside(checker_t *k, type_id_t type) {
    const type_table_t *types = &k->c->types;
    if (type_is_list(types, type)) {
        return grows_inside(k, type_list_elem(types, type));
    }
    node_id_t fn = type_fn_node(types, type);
    if (fn != NODE_NONE && !was_given(k, type) && wraps_given(k, type, fn)) {
        note_mixed(k, type);
        return true;
    }
    const tuple_sig_t *tuple = type_tuple_sig(types, type);
    bool grows = false;
    for (uint32_t i = 0; tuple != nullptr && i < tuple->nelems; i++) {
        grows = grows_inside(k, tuple->elems[i]) || grows;
    }
    return grows;
}

type_id_t ck_check_arg(checker_t *k, node_id_t arg) {
    type_id_t type = ck_unwrap_pending(k, ck_check_expr(k, arg));
    if (ck_type_has_pending(&k->c->types, type) && in_recursion(k)) {
        join_turns(k, arg, type);
        type = ck_unwrap_pending(k, type);
    }
    node_id_t fn = type_fn_node(&k->c->types, type);
    if (fn != NODE_NONE && !was_given(k, type) && wraps_given(k, type, fn) && in_recursion(k)) {
        if (ck_type_has_pending(&k->c->types, type)) {
            /* A closure in it is not known yet, so this is a later turn: that one comes first. */
            type = TYPE_UNKNOWN;
        } else {
            /* One type for all turns, each of which is an instance. */
            fn_site_t site = fn_site(k, arg);
            site.inst = INSTANCE_NONE;
            type_id_t kept = kept_fn(k, site, type);
            if (!type_is_sentinel(kept)) {
                record_conversion(k, arg, type, kept);
            }
            type = kept;
        }
    }
    bool holds = type_is_list(&k->c->types, type) || type_is_tuple(&k->c->types, type);
    if (holds && in_recursion(k) && grows_inside(k, type)) {
        REPORT(k, arg, "calls nest too deeply to check");
        return TYPE_ERROR;
    }
    if (ck_type_has_pending(&k->c->types, type)) {
        ck_saw_unknown(k);
    }
    return type;
}

type_id_t ck_call_pending_group(checker_t *k, node_id_t at, type_id_t callee,
                                const type_id_t *args, uint32_t nargs) {
    uint32_t gid = group_root(k, type_fn_pending_id(&k->c->types, callee));
    if (gid >= k->fn_groups.len) {
        return TYPE_ERROR;
    }
    if (!set_group_args(k, at, &k->fn_groups.items[gid], args, nargs)) {
        return TYPE_ERROR;
    }
    type_id_t r = resolve_group(k, at, &k->fn_groups.items[gid]);
    const closure_sig_t *cs = type_closure_sig(&k->c->types, r);
    if (cs != nullptr) {
        ck_saw_unknown(k);
        return cs->ret;
    }
    if (r == TYPE_ERROR) {
        return TYPE_ERROR;
    }
    /* Propagate a common pending return group so curried calls like make(1)(2)(3) resolve. */
    const fn_group_t *g = &k->fn_groups.items[gid];
    type_id_t common_ret = TYPE_NONE;
    for (size_t i = 0; i < g->members.len; i++) {
        instance_id_t mid = g->members.items[i].resolved_inst;
        if (mid == INSTANCE_NONE) {
            common_ret = TYPE_NONE;
            break;
        }
        type_id_t mrt = ck_unwrap_pending(k, k->c->instances.items[mid]->return_type);
        if (!type_is_fn_pending(&k->c->types, mrt) && !type_is_closure(&k->c->types, mrt)) {
            common_ret = TYPE_NONE;
            break;
        }
        if (common_ret == TYPE_NONE) {
            common_ret = mrt;
        } else if (common_ret != mrt) {
            common_ret = TYPE_NONE;
            break;
        }
    }
    ck_saw_unknown(k);
    return common_ret != TYPE_NONE ? common_ret : TYPE_UNKNOWN;
}

/*
 * Has a kept function that nothing calls take what the same function takes
 * where it is kept elsewhere and called. True if there is one.
 */
static bool adopt_args(checker_t *k, fn_group_t *g) {
    if (g->merged_into != UINT32_MAX || g->has_error || g->has_args || g->nparams == 0) {
        return false;
    }
    for (size_t i = 0; i < k->fn_groups.len; i++) {
        const fn_group_t *other = &k->fn_groups.items[i];
        for (size_t m = 0; m < g->members.len && other->has_args && !other->has_error &&
                           !other->no_type && other->nparams == g->nparams; m++) {
            const fn_group_member_t *mem = &g->members.items[m];
            if (group_has_member(k, other, mem->fn_node, mem->cap_types, mem->ncaps)) {
                /* If that does not work out, one alone can stay what it is; see fn_uses_t. */
                g->no_type = g->members.len == 1;
                return set_group_args(k, g->at, g, other->args, other->nparams);
            }
        }
    }
    return false;
}

bool ck_settle_closures(checker_t *k) {
    bool settled = false;
    for (size_t i = 0; i < k->c->instances.len && !k->spawns_settled; i++) {
        fn_instance_t *inst = k->c->instances.items[i];
        inst->saw_unknown = inst->saw_unknown || inst->spawned_unknown;
        settled = settled || inst->spawned_unknown;
    }
    k->spawns_settled = k->spawns_settled || settled;
    for (uint32_t gid = 0; gid < k->fn_groups.len && !k->c->oom; gid++) {
        fn_group_t *g = &k->fn_groups.items[gid];
        if (g->merged_into != UINT32_MAX || g->resolved_closure != TYPE_NONE || g->has_error ||
            g->settle || (g->nparams > 0 && !g->has_args)) {
            continue;
        }
        g->settle = true;
        settled = type_is_closure(&k->c->types, resolve_group(k, g->at, g)) || settled;
    }
    for (uint32_t gid = 0; gid < k->fn_groups.len && !settled && !k->c->oom; gid++) {
        settled = adopt_args(k, &k->fn_groups.items[gid]);
    }
    return settled;
}

/*
 * Rewrites any surviving `TYPE_KIND_FN_PENDING` types after the fixpoint loop
 * ends. Any unresolved group with >0 params reports a clear error.
 */
void ck_finalize_fn_groups(checker_t *k) {
    check_t *c = k->c;
    if (k->fn_groups.len == 0 && k->map_groups_len == 0) {
        return;
    }
    for (uint32_t gid = 0; gid < k->fn_groups.len && !c->oom; gid++) {
        fn_group_t *g = &k->fn_groups.items[gid];
        if (g->merged_into != UINT32_MAX) {
            continue;
        }
        if (g->resolved_closure == TYPE_NONE && !g->has_error) {
            (void)resolve_group(k, g->at, g);
            g = &k->fn_groups.items[gid];
            if (g->resolved_closure == TYPE_NONE && !g->has_error) {
                REPORT_PERSIST(k, nullptr, g->at,
                               "cannot infer parameter types of function value");
                g->has_error = true;
                g->no_type = true;
            }
        }
    }
    for (size_t i = 0; i < k->other_args.len; i++) {
        for (uint32_t gid = 0; gid < k->fn_groups.len; gid++) {
            fn_group_t *g = &k->fn_groups.items[gid];
            g->no_type = g->no_type || g->resolved_closure == k->other_args.items[i];
        }
    }
    for (uint32_t gid = 0; gid < k->fn_groups.len && !c->oom; gid++) {
        const fn_group_t *g = &k->fn_groups.items[gid];
        if (k->fn_groups.items[group_root(k, gid)].no_type) {
            fn_place_t place = place_of(&g->site, g->at);
            add_place(k, &k->uses->direct, &place);
        }
    }
    for (size_t gid = 0; gid < k->map_groups_len && !c->oom; gid++) {
        if (k->map_groups_items[gid].merged_into != UINT32_MAX) {
            continue;
        }
        (void)finalize_one_map_group(k, (uint32_t)gid, 0);
    }
    for (size_t i = 0; i < c->instances.len && !c->oom; i++) {
        fn_instance_t *inst = c->instances.items[i];
        inst->return_type = unwrap_pending_rec(k, inst->return_type, true, 0);
        inst->ok_type = unwrap_pending_rec(k, inst->ok_type, true, 0);
        inst->err_type = unwrap_pending_rec(k, inst->err_type, true, 0);
        if (inst->key.nargs > 0 && inst->key.args != nullptr) {
            bool changed = false;
            for (uint32_t a = 0; a < inst->key.nargs; a++) {
                type_id_t uw = unwrap_pending_rec(k, inst->key.args[a], true, 0);
                if (uw != TYPE_ERROR && uw != inst->key.args[a]) {
                    changed = true;
                    break;
                }
            }
            if (changed) {
                type_id_t *copy = ck_alloc_u32(c->arena, inst->key.nargs);
                if (copy == nullptr) {
                    ck_set_oom(k);
                    return;
                }
                for (uint32_t a = 0; a < inst->key.nargs; a++) {
                    type_id_t uw = unwrap_pending_rec(k, inst->key.args[a], true, 0);
                    copy[a] = uw != TYPE_ERROR ? uw : inst->key.args[a];
                }
                inst->key.args = copy;
            }
        }
        if (inst->key.ncaps > 0 && inst->key.cap_types != nullptr) {
            bool changed = false;
            for (uint32_t a = 0; a < inst->key.ncaps; a++) {
                type_id_t uw = unwrap_pending_rec(k, inst->key.cap_types[a], true, 0);
                if (uw != TYPE_ERROR && uw != inst->key.cap_types[a]) {
                    changed = true;
                    break;
                }
            }
            if (changed) {
                type_id_t *copy = ck_alloc_u32(c->arena, inst->key.ncaps);
                if (copy == nullptr) {
                    ck_set_oom(k);
                    return;
                }
                for (uint32_t a = 0; a < inst->key.ncaps; a++) {
                    type_id_t uw = unwrap_pending_rec(k, inst->key.cap_types[a], true, 0);
                    copy[a] = uw != TYPE_ERROR ? uw : inst->key.cap_types[a];
                }
                inst->key.cap_types = copy;
            }
        }
        instance_id_t same = check_find_instance(c, inst->key);
        if (same != INSTANCE_NONE && same != inst->id) {
            /* From before a type in its key was known. The other one has the messages. */
            inst->diags.len = 0;
            inst->kept.len = 0;
        }
        for (uint32_t j = 0; j < inst->count; j++) {
            inst->types[j] = unwrap_pending_rec(k, inst->types[j], true, 0);
        }
        for (size_t j = 0; j < inst->convs.len; j++) {
            inst->convs.items[j].from = unwrap_pending_rec(k, inst->convs.items[j].from, true, 0);
        }
        if (inst->join_err_types != nullptr) {
            for (uint32_t j = 0; j < inst->count; j++) {
                if (inst->join_err_types[j] != TYPE_NONE) {
                    type_id_t uw = unwrap_pending_rec(k, inst->join_err_types[j], true, 0);
                    inst->join_err_types[j] = uw;
                    if (uw != TYPE_NONE && uw != TYPE_NEVER && !type_is_sentinel(uw)) {
                        (void)type_result(&k->c->types, TYPE_UNIT, uw);
                    }
                }
            }
        }
        for (uint32_t j = 0; j < inst->nslots; j++) {
            inst->slot_types[j] = unwrap_pending_rec(k, inst->slot_types[j], true, 0);
        }
        if (inst->interp_types != nullptr) {
            for (uint32_t j = 0; j < inst->count; j++) {
                interp_instance_t *ii = inst->interp_types[j];
                if (ii == nullptr) {
                    continue;
                }
                for (uint32_t h = 0; h < ii->nholes; h++) {
                    interp_hole_types_t *ht = &ii->holes[h];
                    ht->expr_type = unwrap_pending_rec(k, ht->expr_type, true, 0);
                    for (uint32_t t = 0; t < ht->count; t++) {
                        ht->types[t] = unwrap_pending_rec(k, ht->types[t], true, 0);
                    }
                    for (size_t t = 0; t < ht->convs.len; t++) {
                        ht->convs.items[t].from =
                            unwrap_pending_rec(k, ht->convs.items[t].from, true, 0);
                    }
                }
            }
        }
    }
    if (c->shape_field_types != nullptr) {
        /* Unwrapping one shape's fields may add versions, which come after it. */
        for (size_t s = 0; s < c->names.shapes.len && !c->oom; s++) {
            const shape_info_t *shape = &c->names.shapes.items[s];
            for (uint32_t f = 0; f < shape->nfields; f++) {
                type_id_t type = unwrap_pending_rec(k, c->shape_field_types[s][f], true, 0);
                c->shape_field_types[s][f] = type;
            }
        }
    }
}

/* ---- Pending map specialization groups ---- */

static map_group_t *alloc_map_group(checker_t *k, instance_id_t owner_inst, node_id_t call_at) {
    if (k->map_groups_len >= k->map_groups_cap) {
        size_t ncap = k->map_groups_cap == 0 ? 8 : k->map_groups_cap * 2;
        map_group_t *nitems = arena_alloc(k->c->arena, ncap * sizeof *nitems);
        if (nitems == nullptr) {
            ck_set_oom(k);
            return nullptr;
        }
        if (k->map_groups_len > 0) {
            memcpy(nitems, k->map_groups_items, k->map_groups_len * sizeof *nitems);
        }
        k->map_groups_items = nitems;
        k->map_groups_cap = ncap;
    }
    uint32_t gid = (uint32_t)k->map_groups_len;
    type_id_t self = type_map_pending(&k->c->types, gid);
    if (self == TYPE_NONE) {
        ck_set_oom(k);
        return nullptr;
    }
    map_group_t *g = &k->map_groups_items[k->map_groups_len++];
    *g = (map_group_t){
        .owner_inst = owner_inst,
        .call_at = call_at,
        .self_type = self,
        .key_type = TYPE_NONE,
        .val_type = TYPE_NONE,
        .resolved_map = TYPE_NONE,
        .key_needed_at = NODE_NONE,
        .val_needed_at = NODE_NONE,
        .merged_into = UINT32_MAX,
        .has_error = false,
    };
    return g;
}

static bool widen_map_key_types(checker_t *k, type_id_t a, type_id_t b, type_id_t *out) {
    if (a == TYPE_NONE) {
        *out = b;
        return true;
    }
    if (b == TYPE_NONE || a == b) {
        *out = a;
        return true;
    }
    type_id_t pair[2] = {a, b};
    type_id_t u = type_union(&k->c->types, pair, 2);
    if (u == TYPE_NONE) {
        ck_set_oom(k);
        return false;
    }
    *out = u;
    return true;
}

/* True when `sub` equals `sup` or every variant of `sub` belongs to union `sup`. */
static bool ck_type_fits_union(const type_table_t *types, type_id_t sub, type_id_t sup) {
    if (sub == sup) {
        return true;
    }
    if (!type_is_union(types, sup)) {
        return false;
    }
    if (!type_is_union(types, sub)) {
        return type_union_variant_index(types, sup, sub) != UINT32_MAX;
    }
    const union_sig_t *us = type_union_sig(types, sub);
    if (us == nullptr || us->nvariants == 0) {
        return false;
    }
    for (uint32_t i = 0; i < us->nvariants; i++) {
        if (type_union_variant_index(types, sup, us->variants[i]) == UINT32_MAX) {
            return false;
        }
    }
    return true;
}

static bool unify_map_val_types(checker_t *k, node_id_t at, node_id_t val_node, node_id_t holder,
                                node_id_t other, type_id_t cur_v, type_id_t new_v,
                                type_id_t *out) {
    if (ck_has_known_fn(&k->c->types, new_v) && val_node != NODE_NONE) {
        type_id_t wrapped = ck_keep_fns_in(k, holder, val_node, new_v, cur_v);
        if (wrapped == TYPE_ERROR) {
            return false;
        }
        if (wrapped == TYPE_UNKNOWN) {
            ck_saw_unknown(k);
            *out = cur_v;
            return true;
        }
        new_v = wrapped;
    }
    if (cur_v == TYPE_NONE) {
        *out = new_v;
        return true;
    }
    if (new_v != TYPE_NONE &&
        (ck_replaces_fn(k, val_node != NODE_NONE ? val_node : at, holder, cur_v, new_v) ||
         ck_replaces_fn(k, val_node != NODE_NONE ? val_node : at, other, new_v, cur_v))) {
        return false;
    }
    if (new_v == TYPE_NONE || cur_v == new_v || ck_type_fits_union(&k->c->types, new_v, cur_v)) {
        *out = cur_v;
        return true;
    }
    if (ck_type_fits_union(&k->c->types, cur_v, new_v)) {
        *out = new_v;
        return true;
    }
    if (ck_is_callable_type(&k->c->types, cur_v) && ck_is_callable_type(&k->c->types, new_v)) {
        type_id_t u = ck_unify_callable(k, val_node != NODE_NONE ? val_node : at, cur_v, new_v);
        if (u == TYPE_ERROR) {
            return false;
        }
        if (u == TYPE_UNKNOWN) {
            ck_saw_unknown(k);
            *out = cur_v;
            return true;
        }
        if (val_node != NODE_NONE && type_is_closure(&k->c->types, u)) {
            (void)ck_keep_fns(k, val_node, new_v, u);
        }
        *out = u;
        return true;
    }
    if (ck_is_map_like(&k->c->types, cur_v) && ck_is_map_like(&k->c->types, new_v)) {
        type_id_t u = ck_unify_map_types(k, val_node != NODE_NONE ? val_node : at, cur_v, new_v);
        if (u == TYPE_ERROR) {
            return false;
        }
        *out = u;
        return true;
    }
    type_id_t su = ck_unify_shape_types(k, val_node != NODE_NONE ? val_node : at, cur_v, new_v);
    if (su == TYPE_ERROR) {
        return false;
    }
    if (su != TYPE_NONE) {
        *out = su;
        return true;
    }
    char ab[64];
    char bb[64];
    REPORT(k, val_node != NODE_NONE ? val_node : at,
           "map value has type %s, expected %s",
           ck_tname(k, new_v, ab), ck_tname(k, cur_v, bb));
    return false;
}

type_id_t ck_map_make_pending(checker_t *k, node_id_t call_at, type_id_t hint) {
    instance_id_t owner_id = (k->inst != nullptr && k->inst != k->scratch)
                                 ? k->inst->id
                                 : INSTANCE_NONE;
    map_group_t *g = nullptr;
    if (owner_id != INSTANCE_NONE) {
        for (size_t i = 0; i < k->map_groups_len; i++) {
            if (k->map_groups_items[i].owner_inst == owner_id &&
                k->map_groups_items[i].call_at == call_at) {
                uint32_t root = map_group_root(k, (uint32_t)i);
                g = &k->map_groups_items[root];
                break;
            }
        }
    }
    if (g == nullptr) {
        g = alloc_map_group(k, owner_id, call_at);
        if (g == nullptr) {
            return TYPE_ERROR;
        }
    }
    type_id_t self = g->self_type;
    if (hint != TYPE_NONE && ck_is_map_like(&k->c->types, hint)) {
        type_id_t u = ck_unify_map_types(k, call_at, self, hint);
        if (u != TYPE_ERROR) {
            return u;
        }
    }
    return self;
}

bool ck_map_query_kv(const checker_t *k, type_id_t mty, type_id_t *out_k, type_id_t *out_v) {
    if (type_is_map(&k->c->types, mty)) {
        const map_sig_t *ms = type_map_sig(&k->c->types, mty);
        if (ms == nullptr) {
            return false;
        }
        *out_k = ms->key;
        *out_v = ms->val;
        return true;
    }
    if (type_is_map_pending(&k->c->types, mty)) {
        uint32_t gid = map_group_root(k, type_map_pending_id(&k->c->types, mty));
        if ((size_t)gid >= k->map_groups_len) {
            return false;
        }
        const map_group_t *g = &k->map_groups_items[gid];
        *out_k = g->key_type;
        *out_v = g->val_type;
        return true;
    }
    return false;
}

void ck_map_mark_needed(checker_t *k, type_id_t mty, node_id_t at, bool need_k, bool need_v) {
    if (!type_is_map_pending(&k->c->types, mty)) {
        return;
    }
    uint32_t gid = map_group_root(k, type_map_pending_id(&k->c->types, mty));
    if ((size_t)gid >= k->map_groups_len) {
        return;
    }
    map_group_t *g = &k->map_groups_items[gid];
    if (need_k && g->key_needed_at == NODE_NONE) {
        g->key_needed_at = at;
    }
    if (need_v && g->val_needed_at == NODE_NONE) {
        g->val_needed_at = at;
    }
}

type_id_t ck_map_constrain_put(checker_t *k, node_id_t call_at, node_id_t key_node,
                               node_id_t val_node, type_id_t mty, type_id_t kty, type_id_t vty) {
    char kb[64];
    char vb[64];
    if (!ck_is_valid_map_key(&k->c->types, kty, 0)) {
        REPORT(k, key_node, "cannot use value of type %s as a map key",
               ck_tname(k, kty, kb));
        return TYPE_ERROR;
    }
    if (vty == TYPE_UNIT) {
        REPORT(k, val_node, "cannot store a value of type unit in a map");
        return TYPE_ERROR;
    }
    if (type_is_map(&k->c->types, mty)) {
        const map_sig_t *ms = type_map_sig(&k->c->types, mty);
        if (ms == nullptr) {
            return TYPE_ERROR;
        }
        bool key_ok = ck_type_fits_union(&k->c->types, kty, ms->key);
        if (!key_ok) {
            REPORT(k, key_node, "map key has type %s, expected %s",
                   ck_tname(k, kty, kb), ck_tname(k, ms->key, vb));
            return TYPE_ERROR;
        }
        if (type_is_closure(&k->c->types, ms->val) || type_is_tuple(&k->c->types, ms->val)) {
            vty = ck_keep_fns(k, val_node, vty, ms->val);
        }
        bool val_ok = ck_type_fits_union(&k->c->types, vty, ms->val);
        if (!val_ok) {
            REPORT(k, val_node, "map value has type %s, expected %s",
                   ck_tname(k, vty, kb), ck_tname(k, ms->val, vb));
            return TYPE_ERROR;
        }
        return mty;
    }
    if (!type_is_map_pending(&k->c->types, mty)) {
        return TYPE_ERROR;
    }
    uint32_t gid = map_group_root(k, type_map_pending_id(&k->c->types, mty));
    if ((size_t)gid >= k->map_groups_len) {
        return TYPE_ERROR;
    }
    type_id_t old_k = k->map_groups_items[gid].key_type;
    type_id_t old_v = k->map_groups_items[gid].val_type;
    type_id_t next_k = old_k;
    if (!widen_map_key_types(k, old_k, kty, &next_k)) {
        k->map_groups_items[gid].has_error = true;
        return TYPE_ERROR;
    }
    type_id_t next_v = old_v;
    node_id_t holder = k->map_groups_items[gid].call_at;
    if (!unify_map_val_types(k, call_at, val_node, holder, NODE_NONE, old_v, vty, &next_v)) {
        k->map_groups_items[gid].has_error = true;
        return TYPE_ERROR;
    }
    map_group_t *g = &k->map_groups_items[gid];
    if (next_k != old_k || next_v != old_v) {
        g->key_type = next_k;
        g->val_type = next_v;
        k->field_progress = true;
        ck_saw_unknown(k);
    }
    return g->self_type;
}

bool ck_map_constrain_lookup_key(checker_t *k, node_id_t key_node, type_id_t mty,
                                 type_id_t *io_kty) {
    char kb[64];
    char eb[64];
    type_id_t cur_k = TYPE_NONE;
    type_id_t cur_v = TYPE_NONE;
    if (!ck_map_query_kv(k, mty, &cur_k, &cur_v)) {
        return false;
    }
    if (ck_adopts(k, key_node, cur_k)) {
        *io_kty = ck_check_literal_as(k, key_node, cur_k);
    }
    type_id_t kty = *io_kty;
    if (type_is_sentinel(kty)) {
        if (kty == TYPE_UNKNOWN) {
            ck_saw_unknown(k);
        }
        return false;
    }
    if (!ck_is_valid_map_key(&k->c->types, kty, 0)) {
        REPORT(k, key_node, "cannot use value of type %s as a map key",
               ck_tname(k, kty, kb));
        return false;
    }
    if (type_is_map(&k->c->types, mty)) {
        bool key_ok = ck_type_fits_union(&k->c->types, kty, cur_k);
        if (!key_ok) {
            REPORT(k, key_node, "map key has type %s, expected %s",
                   ck_tname(k, kty, kb), ck_tname(k, cur_k, eb));
            return false;
        }
        return true;
    }
    uint32_t gid = map_group_root(k, type_map_pending_id(&k->c->types, mty));
    if ((size_t)gid >= k->map_groups_len) {
        return false;
    }
    type_id_t next_k = cur_k;
    if (!widen_map_key_types(k, cur_k, kty, &next_k)) {
        k->map_groups_items[gid].has_error = true;
        return false;
    }
    if (next_k != cur_k) {
        k->map_groups_items[gid].key_type = next_k;
        k->field_progress = true;
        ck_saw_unknown(k);
    }
    return true;
}

type_id_t ck_unify_map_types(checker_t *k, node_id_t at, type_id_t a, type_id_t b) {
    if (a == b) {
        return a;
    }
    if (type_is_map(&k->c->types, a) && type_is_map(&k->c->types, b)) {
        char ab[64];
        char bb[64];
        REPORT(k, at, "incompatible map types %s and %s",
               ck_tname(k, a, ab), ck_tname(k, b, bb));
        return TYPE_ERROR;
    }
    if (type_is_map(&k->c->types, b) && type_is_map_pending(&k->c->types, a)) {
        type_id_t tmp = a;
        a = b;
        b = tmp;
    }
    if (type_is_map(&k->c->types, a) && type_is_map_pending(&k->c->types, b)) {
        const map_sig_t *ms = type_map_sig(&k->c->types, a);
        uint32_t gid = map_group_root(k, type_map_pending_id(&k->c->types, b));
        if (ms == nullptr || (size_t)gid >= k->map_groups_len) {
            return TYPE_ERROR;
        }
        type_id_t old_k = k->map_groups_items[gid].key_type;
        type_id_t old_v = k->map_groups_items[gid].val_type;
        if (old_k != TYPE_NONE && !ck_type_fits_union(&k->c->types, old_k, ms->key)) {
            char ab[64];
            char bb[64];
            REPORT(k, at, "map key type %s does not match expected %s",
                   ck_tname(k, old_k, ab), ck_tname(k, ms->key, bb));
            k->map_groups_items[gid].has_error = true;
            return TYPE_ERROR;
        }
        type_id_t next_v = ms->val;
        node_id_t other = k->map_groups_items[gid].call_at;
        if (old_v != TYPE_NONE && !unify_map_val_types(k, at, NODE_NONE, NODE_NONE, other, ms->val,
                                                       old_v, &next_v)) {
            k->map_groups_items[gid].has_error = true;
            return TYPE_ERROR;
        }
        if (next_v != ms->val) {
            char ab[64];
            char bb[64];
            REPORT(k, at, "map value type %s does not match expected %s",
                   ck_tname(k, old_v, ab), ck_tname(k, ms->val, bb));
            k->map_groups_items[gid].has_error = true;
            return TYPE_ERROR;
        }
        if (old_k != ms->key || old_v != ms->val) {
            k->map_groups_items[gid].key_type = ms->key;
            k->map_groups_items[gid].val_type = ms->val;
            k->field_progress = true;
            ck_saw_unknown(k);
        }
        return a;
    }
    if (!type_is_map_pending(&k->c->types, a) || !type_is_map_pending(&k->c->types, b)) {
        return TYPE_ERROR;
    }
    uint32_t ga = map_group_root(k, type_map_pending_id(&k->c->types, a));
    uint32_t gb = map_group_root(k, type_map_pending_id(&k->c->types, b));
    if ((size_t)ga >= k->map_groups_len || (size_t)gb >= k->map_groups_len) {
        return TYPE_ERROR;
    }
    if (ga == gb) {
        return k->map_groups_items[ga].self_type;
    }
    /* Merge higher id into lower id for determinism across passes. */
    if (ga > gb) {
        uint32_t tmp = ga;
        ga = gb;
        gb = tmp;
    }
    type_id_t ka = k->map_groups_items[ga].key_type;
    type_id_t kb_ty = k->map_groups_items[gb].key_type;
    type_id_t va = k->map_groups_items[ga].val_type;
    type_id_t vb_ty = k->map_groups_items[gb].val_type;
    type_id_t next_k = ka;
    if (!widen_map_key_types(k, ka, kb_ty, &next_k)) {
        k->map_groups_items[ga].has_error = true;
        return TYPE_ERROR;
    }
    type_id_t next_v = va;
    node_id_t holder = k->map_groups_items[ga].call_at;
    node_id_t other = k->map_groups_items[gb].call_at;
    if (!unify_map_val_types(k, at, NODE_NONE, holder, other, va, vb_ty, &next_v)) {
        k->map_groups_items[ga].has_error = true;
        return TYPE_ERROR;
    }
    map_group_t *ra = &k->map_groups_items[ga];
    map_group_t *rb = &k->map_groups_items[gb];
    ra->key_type = next_k;
    ra->val_type = next_v;
    if (ra->key_needed_at == NODE_NONE) {
        ra->key_needed_at = rb->key_needed_at;
    }
    if (ra->val_needed_at == NODE_NONE) {
        ra->val_needed_at = rb->val_needed_at;
    }
    ra->has_error = ra->has_error || rb->has_error;
    rb->merged_into = ga;
    for (size_t i = 0; i < k->directs.len; i++) {
        if (k->directs.items[i].holder == other) {
            k->directs.items[i].holder = holder;
        }
    }
    k->field_progress = true;
    ck_saw_unknown(k);
    return ra->self_type;
}
