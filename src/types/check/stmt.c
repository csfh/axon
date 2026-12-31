/*
 * types/check/stmt.c - Conditions, blocks, bindings, returns, match, and
 * statement checking.
 */

#include "types/check/internal.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "modules/loader.h"

/* Checks a condition, which must be bool. */
static void check_cond(checker_t *k, node_id_t id) {
    type_id_t type = ck_check_expr(k, id);
    if (!type_is_sentinel(type) && type != TYPE_BOOL && !ck_reports_c_failure(k, id, type)) {
        char a[32];
        REPORT(k, id, "condition must be bool, found %s", ck_tname(k, type, a));
    }
}

/* Checks a block's statements. Scopes were the resolve pass's concern. */
void ck_check_block(checker_t *k, node_id_t id) {
    const ast_node_t *node = ast_get(k->c->ast, id);
    if (node != nullptr && node->kind == AST_BLOCK) {
        ck_check_stmts(k, id);
    }
}

/* Makes room for the slot hints of `inst`. Returns false when out of memory. */
static bool has_slot_hints(checker_t *k, fn_instance_t *inst) {
    if (inst->slot_hints == nullptr) {
        inst->slot_hints = ck_alloc_u32(k->c->arena, inst->nslots);
        if (inst->slot_hints == nullptr) {
            ck_set_oom(k);
            return false;
        }
        ck_fill_u32(inst->slot_hints, inst->nslots, TYPE_NONE);
    }
    return true;
}

/* Records a widened type hint for a slot in the active instance and schedules a re-check. */
static void record_slot_hint(checker_t *k, symbol_id_t symbol, type_id_t hint) {
    const symbol_t *sym = &k->c->names.symbols.items[symbol];
    if (sym->fn != k->inst->key.fn.node || sym->slot.index >= k->inst->nslots ||
        !has_slot_hints(k, k->inst)) {
        return;
    }
    if (k->inst->slot_hints[sym->slot.index] != hint) {
        k->inst->slot_hints[sym->slot.index] = hint;
        if (sym->boxed && type_is_union(&k->c->types, hint)) {
            ck_learn(k, symbol, hint);
        }
        k->field_progress = true;
        ck_saw_unknown(k);
    }
}

/* What is known of the list in the slot of `symbol`, or NULL when it does not start as `[]`. */
static empty_list_t *empty_list(const checker_t *k, symbol_id_t symbol) {
    if (symbol == SYMBOL_NONE || k->inst->empty_lists == nullptr) {
        return nullptr;
    }
    const symbol_t *sym = &k->c->names.symbols.items[symbol];
    if (sym->fn != k->inst->key.fn.node || sym->slot.index >= k->inst->nslots) {
        return nullptr;
    }
    empty_list_t *list = &k->inst->empty_lists[sym->slot.index];
    return list->state == EMPTY_LIST_NONE ? nullptr : list;
}

/*
 * The type of the `[]` at `value` that `symbol` starts with, where `hint` is what an append gave
 * it in an earlier check, or TYPE_NONE.
 */
static type_id_t check_empty_list(checker_t *k, symbol_id_t symbol, node_id_t value,
                                  type_id_t hint) {
    fn_instance_t *inst = k->inst;
    uint32_t slot = k->c->names.symbols.items[symbol].slot.index;
    if (inst->empty_lists == nullptr) {
        inst->empty_lists =
            arena_alloc_zeroed(k->c->arena, inst->nslots * sizeof *inst->empty_lists);
        if (inst->empty_lists == nullptr) {
            ck_set_oom(k);
            return TYPE_ERROR;
        }
    }
    inst->empty_lists[slot].state = EMPTY_LIST_OPEN;
    if (hint == TYPE_NONE) {
        ck_saw_unknown(k);
        ck_set_type(k, value, TYPE_UNKNOWN);
        return TYPE_UNKNOWN;
    }
    if (hint == TYPE_ERROR && inst->empty_lists[slot].quiet) {
        ck_set_type(k, value, TYPE_ERROR);
        return TYPE_ERROR;
    }
    return ck_check_expr_hint(k, value, hint);
}

/* Whether the list in `slot`, which starts as `[]`, still has no type. */
static bool is_open(const fn_instance_t *inst, uint32_t slot) {
    return inst->empty_lists[slot].state != EMPTY_LIST_NONE &&
           (inst->slot_hints == nullptr || inst->slot_hints[slot] == TYPE_NONE);
}

/* The type of a list with nothing but `value`, which has the type `type`, or a sentinel. */
static type_id_t list_of_one(checker_t *k, node_id_t value, type_id_t type) {
    if (type == TYPE_UNIT) {
        REPORT(k, value, "cannot store a value of type unit in a list");
        return TYPE_ERROR;
    }
    if (!type_is_sentinel(type)) {
        type = ck_unwrap_pending(k, ck_keep_fns(k, value, type, TYPE_NONE));
    }
    if (type_is_sentinel(type)) {
        return type;
    }
    type_id_t list = type_list(&k->c->types, type);
    if (list == TYPE_NONE) {
        ck_set_oom(k);
        return TYPE_ERROR;
    }
    return list;
}

/*
 * Gives the slot of `symbol`, which has the type `target`, the type `type`, since it gets a value
 * for which that is needed. If it is a capture, then where the variable is bound; the function
 * that is being checked is then another version of itself.
 */
static void widen_slot(checker_t *k, symbol_id_t symbol, type_id_t target, type_id_t type) {
    const symbol_t *sym = &k->c->names.symbols.items[symbol];
    if (!sym->is_capture) {
        if (sym->fn == k->inst->key.fn.node) {
            k->inst->slot_types[sym->slot.index] = type;
        }
        return;
    }
    type = ck_unwrap_pending(k, type);
    if (type == ck_unwrap_pending(k, target)) {
        return;
    }
    symbol_id_t root = ck_captured_symbol(k, symbol);
    ck_learn(k, root, type);
    fn_instance_t *own = k->inst;
    sym = &k->c->names.symbols.items[root];
    for (size_t i = 0; i < k->c->instances.len; i++) {
        fn_instance_t *inst = k->c->instances.items[i];
        if (inst->key.fn.node == sym->fn && inst->slot_types != nullptr &&
            ck_unwrap_pending(k, inst->slot_types[sym->slot.index]) == target) {
            k->inst = inst;
            record_slot_hint(k, root, type);
        }
    }
    k->inst = own;
    ck_saw_unknown(k);
}

bool ck_append_type(checker_t *k, symbol_id_t symbol, node_id_t value, bool *first) {
    *first = false;
    if (symbol == SYMBOL_NONE) {
        return false; /* an unknown name, which is reported */
    }
    empty_list_t *list = empty_list(k, symbol);
    if (list == nullptr && k->learning && k->c->names.symbols.items[symbol].is_capture &&
        ck_symbol_type(k, symbol) == TYPE_UNKNOWN && !ck_is_empty_list(k, value)) {
        type_id_t type = list_of_one(k, value, ck_check_effect_rhs(k, value, TYPE_NONE));
        if (!type_is_sentinel(type)) {
            widen_slot(k, symbol, TYPE_UNKNOWN, type);
        }
        return true;
    }
    if (list == nullptr) {
        return false;
    }
    type_id_t held = ck_symbol_type(k, symbol);
    if (!type_is_sentinel(held)) {
        *first = list->state == EMPTY_LIST_OPEN;
        list->state = EMPTY_LIST_DECIDED;
        return false;
    }
    ck_saw_unknown(k);
    if (held == TYPE_UNKNOWN && list->state != EMPTY_LIST_OPEN && !k->inst->any_append) {
        /* An append before this one decides, and its type is not known. */
        (void)ck_check_effect_assigned(k, value, TYPE_UNKNOWN);
        return true;
    }
    type_id_t type = TYPE_UNKNOWN;
    if (ck_is_empty_list(k, value)) {
        ck_set_type(k, value, held);
    } else {
        type = list_of_one(k, value, ck_check_effect_rhs(k, value, TYPE_NONE));
    }
    if (held == TYPE_ERROR || type_is_sentinel(type)) {
        list->state = type == TYPE_ERROR ? EMPTY_LIST_FAILED : EMPTY_LIST_WAITS;
        return true;
    }
    list->state = EMPTY_LIST_DECIDED;
    k->inst->slot_types[k->c->names.symbols.items[symbol].slot.index] = type;
    record_slot_hint(k, symbol, type);
    return true;
}

bool ck_append_retype(checker_t *k, symbol_id_t symbol, type_id_t type) {
    enum { MAX_CHANGES = 8 };
    empty_list_t *list = empty_list(k, symbol);
    if (list == nullptr || k->inst->any_append || list->changes >= MAX_CHANGES ||
        type == TYPE_UNIT || type_is_sentinel(type)) {
        return false;
    }
    type_id_t held = type_list(&k->c->types, type);
    if (held == TYPE_NONE) {
        ck_set_oom(k);
        return false;
    }
    list->changes++;
    k->inst->slot_types[k->c->names.symbols.items[symbol].slot.index] = held;
    record_slot_hint(k, symbol, held);
    return true;
}

bool ck_settle_empty_lists(checker_t *k) {
    bool settled = false;
    for (size_t i = k->c->instances.len; i-- > 0 && !settled;) {
        fn_instance_t *inst = k->c->instances.items[i];
        for (uint32_t slot = 0; inst->empty_lists != nullptr && slot < inst->nslots; slot++) {
            settled = settled || (inst->saw_unknown && is_open(inst, slot) && !inst->any_append);
        }
        inst->any_append = inst->any_append || settled;
    }
    /* What this one gives may be what the others wait for, so they get another check first. */
    for (size_t i = k->c->instances.len; i-- > 0 && !settled;) {
        fn_instance_t *inst = k->c->instances.items[i];
        for (uint32_t slot = 0; inst->empty_lists != nullptr && slot < inst->nslots; slot++) {
            if (inst->saw_unknown && is_open(inst, slot) && has_slot_hints(k, inst)) {
                empty_list_t *list = &inst->empty_lists[slot];
                list->quiet = list->state == EMPTY_LIST_FAILED;
                inst->slot_hints[slot] = TYPE_ERROR;
                settled = true;
            }
        }
    }
    return settled;
}

/* Reports at `at` when a value of type `value` cannot be stored in `target`. */
void ck_check_assign_types(checker_t *k, node_id_t at, symbol_id_t symbol, type_id_t target,
                               type_id_t value) {
    if (type_is_sentinel(target) || type_is_sentinel(value) || target == value) {
        return;
    }
    type_id_t held = target;
    const ast_node_t *assign = ast_get(k->c->ast, at);
    if (type_is_tuple(&k->c->types, target) && type_is_tuple(&k->c->types, value) &&
        assign != nullptr && assign->b != NODE_NONE &&
        (ck_has_known_fn(&k->c->types, target) || ck_has_known_fn(&k->c->types, value))) {
        value = ck_keep_fns(k, assign->b, value, target);
        target = ck_kept_type(k, at, target, value);
        if (type_is_sentinel(target) || type_is_sentinel(value)) {
            return;
        }
    }
    type_id_t sunified = ck_unify_shape_types(k, at, target, value);
    if (sunified != TYPE_NONE && sunified != TYPE_ERROR) {
        widen_slot(k, symbol, held, sunified);
        if (!k->c->names.symbols.items[symbol].is_capture) {
            record_slot_hint(k, symbol, sunified);
        }
        return;
    }
    if (sunified == TYPE_ERROR) {
        return;
    }
    if (ck_is_map_like(&k->c->types, target) && ck_is_map_like(&k->c->types, value)) {
        type_id_t um = ck_unify_map_types(k, at, target, value);
        if (um != TYPE_ERROR) {
            widen_slot(k, symbol, held, um);
        }
        return;
    }
    if (ck_is_callable_type(&k->c->types, target) && ck_is_callable_type(&k->c->types, value)) {
        type_id_t unified = ck_unify_callable(k, at, target, value);
        if (unified != TYPE_ERROR && unified != TYPE_UNKNOWN) {
            widen_slot(k, symbol, held, unified);
            type_id_t unwrapped = ck_unwrap_pending(k, unified);
            if (!k->c->names.symbols.items[symbol].is_capture) {
                record_slot_hint(k, symbol, unwrapped);
            }
            if (type_is_closure(&k->c->types, unwrapped)) {
                const ast_node_t *stmt = ast_get(k->c->ast, at);
                node_id_t rhs = stmt != nullptr ? stmt->b : NODE_NONE;
                if (rhs != NODE_NONE) {
                    (void)ck_keep_fns(k, rhs, value, unwrapped);
                }
            }
            return;
        }
        if (unified == TYPE_UNKNOWN) {
            return;
        }
        return;
    }
    char a[32];
    char b[32];
    const symbol_t *sym = &k->c->names.symbols.items[symbol];
    REPORT(k, at, "cannot assign %s to '%.*s' of type %s", ck_tname(k, value, a),
           STR_ARG(sym->name), ck_tname(k, target, b));
}

/*
 * Checks `value`, assigned to a binding of type `target`: an untagged
 * literal adopts the target's number type.
 */
type_id_t ck_check_assigned(checker_t *k, node_id_t value, type_id_t target) {
    if (ck_adopts(k, value, target)) {
        return ck_check_literal_as(k, value, target);
    }
    if (ck_int_literal(k, value) != NODE_NONE) {
        if (target == TYPE_UNKNOWN) {
            ck_saw_unknown(k);
            return ck_literal_pending(k, value);
        }
        if (target == TYPE_ERROR) {
            return ck_literal_pending(k, value);
        }
        if (type_is_c_ptr(&k->c->types, target)) {
            return ck_check_null(k, value, target);
        }
    }
    return ck_check_expr_hint(k, value,
                              (type_is_list(&k->c->types, target) ||
                               ck_is_map_like(&k->c->types, target) ||
                               type_is_closure(&k->c->types, target))
                                  ? target
                                  : TYPE_NONE);
}

static void check_err_return(checker_t *k, node_id_t id, node_id_t expr, type_id_t type);
static void check_literal_err_return(checker_t *k, node_id_t id, node_id_t value);

/* True when an `&` effect block is active in the current function (enables auto-unwrap). */
static bool in_effect_block(const checker_t *k) {
    for (size_t i = k->effects.len; i > k->effect_base; i--) {
        if (!k->effects.items[i - 1].is_join) {
            return true;
        }
    }
    return false;
}

/* True when any `&` effect block or `- { ... }` join block is active in the current function. */
static bool in_exit_block(const checker_t *k) {
    return k->effects.len > k->effect_base;
}

static effect_ctx_t *find_bound_effect(checker_t *k, size_t *out_depth) {
    for (size_t i = k->effects.len; i > k->effect_base; i--) {
        if (k->effects.items[i - 1].bound) {
            if (out_depth != nullptr) {
                *out_depth = i;
            }
            return &k->effects.items[i - 1];
        }
    }
    return nullptr;
}

static effect_ctx_t *find_join_block(checker_t *k) {
    for (size_t i = k->effects.len; i > k->effect_base; i--) {
        if (k->effects.items[i - 1].is_join) {
            return &k->effects.items[i - 1];
        }
    }
    return nullptr;
}

void ck_set_join_owned_err(checker_t *k, node_id_t node, type_id_t err_ty) {
    fn_instance_t *inst = k->inst;
    if (node < inst->lo || node - inst->lo >= inst->count) {
        return;
    }
    if (inst->join_err_types == nullptr) {
        inst->join_err_types = ck_alloc_u32(k->c->arena, inst->count);
        if (inst->join_err_types == nullptr) {
            ck_set_oom(k);
            return;
        }
        ck_fill_u32(inst->join_err_types, inst->count, TYPE_NONE);
    }
    if (err_ty != TYPE_NONE && err_ty != TYPE_NEVER && !type_is_sentinel(err_ty)) {
        /* Pre-intern `result(unit, err_ty)` for `IR_JOIN_FRAME_EXIT` lowering. */
        if (type_result(&k->c->types, TYPE_UNIT, err_ty) == TYPE_NONE) {
            ck_set_oom(k);
        }
    }
    inst->join_err_types[node - inst->lo] = err_ty;
}

void ck_record_spawned_task(checker_t *k, symbol_id_t sym, type_id_t err_ty) {
    if (err_ty == TYPE_ERROR || err_ty == TYPE_NEVER || err_ty == TYPE_NONE) {
        return;
    }
    effect_ctx_t *jb = find_join_block(k);
    if (err_ty == TYPE_UNKNOWN) {
        if (jb != nullptr) {
            jb->saw_spawn_unknown = !k->spawns_settled;
        } else {
            k->fn_spawn_unknown = !k->spawns_settled;
        }
        ck_saw_unknown(k);
        return;
    }
    spawned_handle_t entry = {
        .sym = sym,
        .err_ty = err_ty,
        .branch_depth = k->branch_depth,
        .effect_depth = k->effects.len,
        .maybe_bypassed = false,
        .joined = false,
    };
    spawned_handle_array_t *dst = jb != nullptr ? &jb->spawned : &k->fn_spawned;
    if (!array_push(k->c->arena, dst, entry)) {
        ck_set_oom(k);
    }
}

/*
 * Marks any currently-unjoined spawned tasks at `effect_depth >= target_effect_depth`
 * as potentially bypassed by an early exit (`^`, `<`, `>`, or an error caught by an
 * inner bound `&` block), so a subsequent `- h` cannot mark `h` unconditionally joined.
 */
static void mark_spawned_maybe_bypassed(checker_t *k, size_t target_effect_depth) {
    for (size_t i = k->effects.len; i > k->effect_base; i--) {
        effect_ctx_t *ctx = &k->effects.items[i - 1];
        if (!ctx->is_join) {
            continue;
        }
        for (size_t j = 0; j < ctx->spawned.len; j++) {
            spawned_handle_t *sh = &ctx->spawned.items[j];
            if (!sh->joined && sh->effect_depth >= target_effect_depth) {
                sh->maybe_bypassed = true;
            }
        }
    }
    if (target_effect_depth <= k->effect_base) {
        for (size_t j = 0; j < k->fn_spawned.len; j++) {
            if (!k->fn_spawned.items[j].joined) {
                k->fn_spawned.items[j].maybe_bypassed = true;
            }
        }
    }
}

static void mark_spawned_joined(checker_t *k, symbol_id_t sym) {
    if (sym == SYMBOL_NONE) {
        return;
    }
    for (size_t i = k->effects.len; i > k->effect_base; i--) {
        effect_ctx_t *ctx = &k->effects.items[i - 1];
        if (!ctx->is_join) {
            continue;
        }
        for (size_t j = ctx->spawned.len; j-- > 0;) {
            spawned_handle_t *sh = &ctx->spawned.items[j];
            if (sh->sym == sym && !sh->joined) {
                if (!sh->maybe_bypassed && sh->branch_depth == k->branch_depth &&
                    sh->effect_depth == k->effects.len) {
                    sh->joined = true;
                }
                return;
            }
        }
    }
    for (size_t j = k->fn_spawned.len; j-- > 0;) {
        spawned_handle_t *sh = &k->fn_spawned.items[j];
        if (sh->sym == sym && !sh->joined) {
            if (!sh->maybe_bypassed && sh->branch_depth == k->branch_depth &&
                sh->effect_depth == k->effects.len) {
                sh->joined = true;
            }
            return;
        }
    }
}

void ck_propagate_callee_spawns(checker_t *k, const fn_instance_t *callee) {
    if (callee == nullptr) {
        return;
    }
    if (callee->spawned_unknown) {
        ck_record_spawned_task(k, SYMBOL_NONE, TYPE_UNKNOWN);
    }
    for (size_t i = 0; i < callee->spawned_err_types.len; i++) {
        ck_record_spawned_task(k, SYMBOL_NONE, callee->spawned_err_types.items[i]);
    }
}

void ck_clear_joined_sym(checker_t *k, symbol_id_t sym) {
    if (sym == SYMBOL_NONE) {
        return;
    }
    for (size_t i = 0; i < k->joined_syms.len; i++) {
        if (k->joined_syms.items[i] == sym) {
            k->joined_syms.items[i] = SYMBOL_NONE;
        }
    }
}

static bool has_joined_sym(const checker_t *k, symbol_id_t sym) {
    if (sym == SYMBOL_NONE) {
        return false;
    }
    for (size_t i = 0; i < k->joined_syms.len; i++) {
        if (k->joined_syms.items[i] == sym) {
            return true;
        }
    }
    return false;
}

/* Saves `joined_syms` before a non-straight-line branch/loop, preserving outer clears. */
static void check_block_branch(checker_t *k, node_id_t block_id) {
    size_t saved_len = k->joined_syms.len;
    k->branch_depth++;
    ck_check_block(k, block_id);
    k->branch_depth--;
    /* Any symbol added inside the branch does not carry past it; outer clears survive. */
    k->joined_syms.len = saved_len;
}

/* Makes the function that the checked expression `expr` is one of the type `closure`. */
static void keep_checked(checker_t *k, node_id_t expr, type_id_t closure) {
    type_id_t type = check_type_of(k->c, k->inst->id, expr);
    if (type_fn_node(&k->c->types, type) != NODE_NONE) {
        (void)ck_keep_fns(k, expr, type, closure);
    }
}

static void add_exit_to_list(checker_t *k, effect_exit_array_t *list, bool *saw_err,
                             bool *saw_unk, node_id_t at_id, node_id_t expr_id,
                             type_id_t ty) {
    if (ty == TYPE_ERROR) {
        *saw_err = true;
        return;
    }
    if (ty == TYPE_UNKNOWN) {
        *saw_unk = true;
        ck_saw_unknown(k);
        return;
    }
    ty = ck_unwrap_pending(k, ty);
    if (ty == TYPE_ERROR) {
        *saw_err = true;
        return;
    }
    if (*saw_err && ck_is_callable_type(&k->c->types, ty)) {
        return;
    }
    type_id_t hint = TYPE_NONE;
    for (size_t i = 0; i < list->len; i++) {
        type_id_t uw = ck_unwrap_pending(k, list->items[i].type);
        if (type_is_closure(&k->c->types, uw) ||
            (type_is_tuple(&k->c->types, uw) && type_is_tuple(&k->c->types, ty))) {
            hint = uw;
            break;
        }
    }
    if (type_is_tuple(&k->c->types, ty) ||
        (type_fn_node(&k->c->types, ty) != NODE_NONE &&
         ck_fn_has_captures(k, type_fn_node(&k->c->types, ty)))) {
        ty = ck_keep_fns(k, expr_id != NODE_NONE ? expr_id : at_id, ty, hint);
        if (ty == TYPE_ERROR) {
            *saw_err = true;
            return;
        }
        if (ty == TYPE_UNKNOWN) {
            *saw_unk = true;
            ck_saw_unknown(k);
            return;
        }
        ty = ck_unwrap_pending(k, ty);
    }
    if (ck_type_has_pending(&k->c->types, ty)) {
        ck_saw_unknown(k);
    }
    for (size_t i = 0; i < list->len; i++) {
        type_id_t existing = ck_unwrap_pending(k, list->items[i].type);
        if (existing == ty) {
            list->items[i].type = existing;
            if (type_is_closure(&k->c->types, existing) && expr_id != NODE_NONE) {
                keep_checked(k, expr_id, existing);
            }
            if (type_fn_node(&k->c->types, existing) != NODE_NONE &&
                expr_id != NODE_NONE && expr_id != list->items[i].expr) {
                /* Keep distinct bare-fn exit expressions so later unification coerces all of them. */
                continue;
            }
            return;
        }
        if (ck_is_callable_type(&k->c->types, existing) &&
            ck_is_callable_type(&k->c->types, ty)) {
            type_id_t unified = ck_unify_callable(k, at_id, existing, ty);
            if (unified == TYPE_ERROR) {
                *saw_err = true;
                list->items[i].type = TYPE_ERROR;
                return;
            }
            if (unified == TYPE_UNKNOWN) {
                *saw_unk = true;
                ck_saw_unknown(k);
                return;
            }
            if (type_is_closure(&k->c->types, unified)) {
                for (size_t j = 0; j < list->len; j++) {
                    if (!ck_is_callable_type(&k->c->types,
                                             ck_unwrap_pending(k, list->items[j].type))) {
                        continue;
                    }
                    list->items[j].type = unified;
                    if (list->items[j].expr != NODE_NONE) {
                        keep_checked(k, list->items[j].expr, unified);
                    }
                }
                if (expr_id != NODE_NONE) {
                    keep_checked(k, expr_id, unified);
                }
            } else {
                if (ck_type_has_pending(&k->c->types, unified)) {
                    ck_saw_unknown(k);
                }
                for (size_t j = 0; j < list->len; j++) {
                    if (ck_is_callable_type(&k->c->types,
                                            ck_unwrap_pending(k, list->items[j].type))) {
                        list->items[j].type = unified;
                    }
                }
            }
            return;
        }
    }
    effect_exit_t entry = {.type = ty, .expr = expr_id};
    if (!array_push(k->c->arena, list, entry)) {
        ck_set_oom(k);
    }
}

void ck_task_add_exit(checker_t *k, node_id_t at_id, node_id_t expr_id, type_id_t ty, bool is_err) {
    effect_exit_array_t *list = is_err ? &k->task_err_exits : &k->task_ok_exits;
    bool *unk_flag = is_err ? &k->inst->returned_err_unknown : &k->inst->returned_unknown;
    add_exit_to_list(k, list, &k->inst->returned_error, unk_flag, at_id, expr_id, ty);
}

static void effect_add_exit_type(checker_t *k, effect_ctx_t *eff, node_id_t at_id,
                                 node_id_t expr_id, type_id_t ty, bool is_err) {
    effect_exit_array_t *list = is_err ? &eff->err_exits : &eff->ok_exits;
    add_exit_to_list(k, list, &eff->saw_error, &eff->saw_unknown, at_id, expr_id, ty);
}

type_id_t ck_join_exit_types(checker_t *k, const effect_exit_array_t *list, bool *saw_pending) {
    if (list->len == 0) {
        return TYPE_NONE;
    }
    if (list->len == 1) {
        return ck_unwrap_pending(k, list->items[0].type);
    }
    type_id_t stack_buf[16];
    type_id_t *types = list->len <= 16
                           ? stack_buf
                           : arena_alloc(k->c->arena, list->len * sizeof(type_id_t));
    if (types == nullptr) {
        ck_set_oom(k);
        return TYPE_ERROR;
    }
    for (size_t i = 0; i < list->len; i++) {
        type_id_t ty = ck_unwrap_pending(k, list->items[i].type);
        if (ty == TYPE_ERROR) {
            return TYPE_ERROR;
        }
        if (ck_type_has_pending(&k->c->types, ty)) {
            *saw_pending = true;
            ck_saw_unknown(k);
            return TYPE_UNKNOWN;
        }
        types[i] = ty;
    }
    type_id_t u = type_union(&k->c->types, types, (uint32_t)list->len);
    if (u == TYPE_NONE) {
        ck_set_oom(k);
        return TYPE_ERROR;
    }
    return u;
}

static void record_effect_err(checker_t *k, node_id_t at_id, node_id_t expr_id, type_id_t err_ty) {
    size_t bound_depth = 0;
    effect_ctx_t *bound = find_bound_effect(k, &bound_depth);
    if (bound != nullptr) {
        effect_add_exit_type(k, bound, at_id, expr_id, err_ty, true);
        if (!bound->is_join) {
            mark_spawned_maybe_bypassed(k, bound_depth);
        }
        return;
    }
    if (ck_inst_info(k, k->inst)->is_task) {
        ck_task_add_exit(k, at_id, expr_id, err_ty, true);
        return;
    }
    if (ck_is_main(k->inst)) {
        return;
    }
    if (!k->inst->has_err_return) {
        k->inst->has_err_return = true;
        k->inst->return_type = TYPE_UNKNOWN;
        ck_saw_unknown(k);
    }
    if (expr_id != NODE_NONE && ck_number_literal(k, expr_id) != NODE_NONE) {
        check_literal_err_return(k, at_id, expr_id);
    } else {
        check_err_return(k, at_id, expr_id, err_ty);
    }
}

/*
 * A `none` in a task ends its outermost block `outer`, and the task goes on after it. If
 * nothing else gets past that block, this may be how the task reaches its end.
 */
static void record_task_none(checker_t *k, node_id_t outer) {
    const fn_info_t *info = ck_inst_info(k, k->inst);
    if (info->falls_off || (k->c->names.flags[outer] & RESOLVE_F_FALLS_OFF) != 0) {
        return;
    }
    node_list_t stmts = ast_kids(k->c->ast, info->body);
    for (uint32_t i = 0; i + 1 < stmts.len; i++) {
        if (stmts.items[i] == outer) {
            return;
        }
    }
    ck_task_add_exit(k, outer, NODE_NONE, TYPE_UNIT, false);
}

static void record_effect_none(checker_t *k) {
    size_t bound_depth = 0;
    effect_ctx_t *bound = find_bound_effect(k, &bound_depth);
    if (bound != nullptr) {
        bound->saw_none = true;
        if (bound->is_join) {
            /* Like a `^` without a value. */
            effect_add_exit_type(k, bound, bound->node, NODE_NONE, TYPE_UNIT, false);
        } else {
            mark_spawned_maybe_bypassed(k, bound_depth);
        }
        return;
    }
    if (ck_is_main(k->inst)) {
        return;
    }
    if (ck_inst_info(k, k->inst)->is_task) {
        record_task_none(k, k->effects.items[0].node);
        return;
    }
    if (!k->inst->is_option) {
        k->inst->is_option = true;
        if (!k->inst->has_err_return) {
            k->inst->return_type = TYPE_UNKNOWN;
        }
        ck_saw_unknown(k);
    }
}

/*
 * Checks an expression in an auto-unwrap position inside an `&` effect block
 * (`$`/`~` RHS, expression statement, or `^` operand). A direct or method call
 * returning `result(Ok, Err)` is unwrapped to `Ok`, recording `Err` on the
 * enclosing bound effect block or propagating to the enclosing function.
 * Likewise, a call returning `option(T)` is unwrapped to `T`, recording `none`.
 */
type_id_t ck_check_effect_rhs(checker_t *k, node_id_t expr_id, type_id_t hint) {
    if (in_effect_block(k)) {
        const ast_node_t *expr = ast_get(k->c->ast, expr_id);
        if (expr != nullptr && expr->kind == AST_CALL) {
            type_id_t raw = ck_check_expr_hint(k, expr_id, TYPE_NONE);
            if (raw == TYPE_UNKNOWN) {
                effect_ctx_t *bound = find_bound_effect(k, nullptr);
                if (bound != nullptr) {
                    bound->saw_unknown = true;
                }
                ck_saw_unknown(k);
                return TYPE_UNKNOWN;
            }
            if (raw == TYPE_ERROR) {
                effect_ctx_t *bound = find_bound_effect(k, nullptr);
                if (bound != nullptr) {
                    bound->saw_error = true;
                }
                return TYPE_ERROR;
            }
            if (type_is_result(&k->c->types, raw)) {
                const result_sig_t *rs = type_result_sig(&k->c->types, raw);
                if (rs == nullptr) {
                    return TYPE_ERROR;
                }
                record_effect_err(k, expr_id, NODE_NONE, rs->err);
                if (type_is_option(&k->c->types, rs->ok)) {
                    record_effect_none(k);
                    return type_option_elem(&k->c->types, rs->ok);
                }
                return rs->ok;
            }
            if (type_is_option(&k->c->types, raw)) {
                record_effect_none(k);
                return type_option_elem(&k->c->types, raw);
            }
            return raw;
        }
    }
    return ck_check_expr_hint(k, expr_id, hint);
}

type_id_t ck_check_effect_assigned(checker_t *k, node_id_t value, type_id_t target) {
    if (in_effect_block(k)) {
        const ast_node_t *expr = ast_get(k->c->ast, value);
        if (expr != nullptr && expr->kind == AST_CALL) {
            return ck_check_effect_rhs(k, value, TYPE_NONE);
        }
    }
    return ck_check_assigned(k, value, target);
}

static void check_tuple_pat_types(checker_t *k, node_id_t pat_id, type_id_t val_ty) {
    const ast_node_t *pat = ast_get(k->c->ast, pat_id);
    if (pat == nullptr || pat->kind != AST_TUPLE_PAT) {
        return;
    }
    node_list_t elems = ast_kids(k->c->ast, pat_id);
    if (type_is_sentinel(val_ty)) {
        if (val_ty == TYPE_UNKNOWN) {
            ck_saw_unknown(k);
        }
        for (uint32_t i = 0; i < elems.len; i++) {
            const ast_node_t *el = ast_get(k->c->ast, elems.items[i]);
            if (el == nullptr) continue;
            if (el->kind == AST_TUPLE_PAT) {
                check_tuple_pat_types(k, elems.items[i], val_ty);
            } else if (el->kind == AST_IDENT) {
                symbol_id_t s = k->c->names.symbol_of[elems.items[i]];
                if (s != SYMBOL_NONE) {
                    const symbol_t *sym = &k->c->names.symbols.items[s];
                    if (sym->fn == k->inst->key.fn.node) {
                        k->inst->slot_types[sym->slot.index] = val_ty;
                    }
                }
                ck_set_type(k, elems.items[i], val_ty);
            }
        }
        return;
    }
    if (!type_is_tuple(&k->c->types, val_ty)) {
        char a[64];
        REPORT(k, pat_id, "cannot destructure value of type %s as a tuple",
               ck_tname(k, val_ty, a));
        return;
    }
    const tuple_sig_t *ts = type_tuple_sig(&k->c->types, val_ty);
    if (ts == nullptr || elems.len != ts->nelems) {
        char a[64];
        REPORT(k, pat_id, "tuple pattern has %" PRIu32 " elements, expected %" PRIu32 " for %s",
               elems.len, ts != nullptr ? ts->nelems : 0, ck_tname(k, val_ty, a));
        return;
    }
    for (uint32_t i = 0; i < elems.len; i++) {
        const ast_node_t *el = ast_get(k->c->ast, elems.items[i]);
        if (el == nullptr) continue;
        type_id_t et = ts->elems[i];
        if (el->kind == AST_TUPLE_PAT) {
            check_tuple_pat_types(k, elems.items[i], et);
        } else if (el->kind == AST_IDENT) {
            node_id_t eid = elems.items[i];
            symbol_id_t s = k->c->names.symbol_of[eid];
            if ((k->c->names.flags[eid] & RESOLVE_F_ASSIGN) != 0) {
                type_id_t target = ck_target_type(k, s);
                ck_set_type(k, eid, target);
                ck_check_assign_types(k, eid, s, target, et);
                ck_clear_joined_sym(k, s);
            } else {
                if (s != SYMBOL_NONE) {
                    const symbol_t *sym = &k->c->names.symbols.items[s];
                    if (sym->fn == k->inst->key.fn.node) {
                        k->inst->slot_types[sym->slot.index] = et;
                    }
                }
                ck_set_type(k, eid, et);
            }
        }
    }
    ck_set_type(k, pat_id, val_ty);
}

/* Whether the tuple pattern `pat` gives a value to a binding that is there already. */
static bool assigns(const checker_t *k, node_id_t pat) {
    node_list_t elems = ast_kids(k->c->ast, pat);
    for (uint32_t i = 0; i < elems.len; i++) {
        const ast_node_t *elem = ast_get(k->c->ast, elems.items[i]);
        if ((k->c->names.flags[elems.items[i]] & RESOLVE_F_ASSIGN) != 0 ||
            (elem != nullptr && elem->kind == AST_TUPLE_PAT && assigns(k, elems.items[i]))) {
            return true;
        }
    }
    return false;
}

/* Whether the tuple pattern `pat` binds a variable that functions share. */
static bool has_boxed(const checker_t *k, node_id_t pat) {
    node_list_t elems = ast_kids(k->c->ast, pat);
    for (uint32_t i = 0; i < elems.len; i++) {
        const ast_node_t *elem = ast_get(k->c->ast, elems.items[i]);
        symbol_id_t symbol = k->c->names.symbol_of[elems.items[i]];
        if ((symbol != SYMBOL_NONE && k->c->names.symbols.items[symbol].boxed) ||
            (elem != nullptr && elem->kind == AST_TUPLE_PAT && has_boxed(k, elems.items[i]))) {
            return true;
        }
    }
    return false;
}

/* True when `name` is `_`: also nothing may be ignored. */
static bool ignores(const checker_t *k, node_id_t name) {
    const ast_node_t *node = ast_get(k->c->ast, name);
    return node != nullptr && node->kind == AST_FALSE;
}

void ck_check_expr_stmt(checker_t *k, node_id_t expr_id) {
    type_id_t type = ck_check_effect_rhs(k, expr_id, TYPE_NONE);
    if (!type_is_result(&k->c->types, type)) {
        return;
    }
    const ast_node_t *expr = ast_get(k->c->ast, expr_id);
    if (expr != nullptr && expr->kind == AST_CALL) {
        REPORT(k, expr_id,
               "this can fail, and nothing looks at the error: put it in '& { ... }', "
               "match it with '|', or ignore it with '$ _ = ...'");
    } else {
        /* Effect blocks only look at calls. */
        REPORT(k, expr_id,
               "this can be an error, and nothing looks at it: match it with '|', "
               "or ignore it with '$ _ = ...'");
    }
}

/* Checks one item of a `$`, `~`, or `#` statement. */
static void check_bind_item(checker_t *k, ast_kind_t stmt_kind, node_id_t id) {
    const ast_node_t *item = ast_get(k->c->ast, id);
    if (item == nullptr || item->kind != AST_BIND_ITEM) {
        return;
    }
    const ast_node_t *name_node = ast_get(k->c->ast, item->a);
    if (name_node != nullptr && name_node->kind == AST_TUPLE_PAT) {
        if (stmt_kind == AST_HASH_BIND) {
            if (item->b != NODE_NONE) {
                (void)ck_check_expr_hint(k, item->b, TYPE_NONE);
            }
            ck_set_type(k, id, TYPE_ERROR);
            return;
        }
        type_id_t rhs_ty = item->b != NODE_NONE ? ck_check_effect_rhs(k, item->b, TYPE_NONE)
                                                : TYPE_ERROR;
        if (assigns(k, item->a) || has_boxed(k, item->a)) {
            rhs_ty = ck_keep_fns(k, item->b, rhs_ty, TYPE_NONE);
        }
        check_tuple_pat_types(k, item->a, rhs_ty);
        ck_set_type(k, id, rhs_ty);
        return;
    }
    if (name_node != nullptr && name_node->kind == AST_FALSE) {
        /* `$ _ = f()` ignores whatever `f` gives, also nothing. */
        type_id_t ignored = item->b != NODE_NONE ? ck_check_effect_rhs(k, item->b, TYPE_NONE)
                                                 : TYPE_ERROR;
        ck_set_type(k, id, ignored);
        return;
    }
    symbol_id_t symbol = k->c->names.symbol_of[id];
    if ((k->c->names.flags[id] & RESOLVE_F_ASSIGN) != 0) {
        type_id_t target = ck_target_type(k, symbol);
        type_id_t value = ck_check_effect_assigned(k, item->b, target);
        ck_set_type(k, id, target);
        ck_check_assign_types(k, id, symbol, target, value);
        ck_clear_joined_sym(k, symbol);
        return;
    }
    type_id_t shint = TYPE_NONE;
    if (k->inst->slot_hints != nullptr && symbol != SYMBOL_NONE) {
        const symbol_t *sym = &k->c->names.symbols.items[symbol];
        if (sym->fn == k->inst->key.fn.node && sym->slot.index < k->inst->nslots) {
            shint = ck_unwrap_pending(k, k->inst->slot_hints[sym->slot.index]);
        }
    }
    if (shint == TYPE_NONE && symbol != SYMBOL_NONE) {
        shint = ck_learned_type(k, symbol);
    }
    type_id_t type = TYPE_ERROR;
    if (stmt_kind == AST_TILDE_BIND && symbol != SYMBOL_NONE && item->b != NODE_NONE &&
        ck_is_empty_list(k, item->b) && k->c->names.symbols.items[symbol].appended) {
        type = check_empty_list(k, symbol, item->b, shint);
    } else if (item->b != NODE_NONE) {
        type = stmt_kind == AST_HASH_BIND ? ck_check_expr_hint(k, item->b, shint)
                                          : ck_check_effect_rhs(k, item->b, shint);
        if (stmt_kind == AST_HASH_BIND) {
            ck_check_constant(k, id);
        }
    }
    if (shint != TYPE_NONE && ck_is_callable_type(&k->c->types, type) &&
        ck_is_callable_type(&k->c->types, shint)) {
        if (type_is_closure(&k->c->types, shint)) {
            type = ck_keep_fns(k, item->b, type, shint);
        } else {
            type = ck_unify_callable(k, item->b, shint, type);
        }
    } else if (type_is_tuple(&k->c->types, shint) && type_is_tuple(&k->c->types, type)) {
        type = ck_keep_fns(k, item->b, type, shint);
        if (ck_type_has_pending(&k->c->types, type)) {
            ck_saw_unknown(k);
        }
    } else if (shint != TYPE_NONE &&
               (type_is_union(&k->c->types, shint) || type_is_c_ptr(&k->c->types, shint))) {
        type_id_t sunified = ck_unify_shape_types(k, item->b, shint, type);
        if (sunified == shint) {
            type = shint;
        }
    }
    if (symbol != SYMBOL_NONE && k->c->names.symbols.items[symbol].boxed &&
        item->b != NODE_NONE && !type_is_sentinel(type)) {
        /* What is in a box is a value, so not just the name of a function. */
        type = ck_keep_fns(k, item->b, type, TYPE_NONE);
        if (ck_type_has_pending(&k->c->types, type)) {
            ck_saw_unknown(k);
        }
    }
    if (item->b == NODE_NONE) {
        /* `~ db`: the C function that gets `&db` decides what this is. */
    } else if (type == TYPE_UNIT) {
        /* Nothing can use a unit value, so binding one is a mistake. */
        str_t name = ast_node_text(k->c->ast, item->a);
        REPORT(k, item->b, "cannot bind a value of type unit to '%.*s'", STR_ARG(name));
        type = TYPE_ERROR;
    }
    if (symbol != SYMBOL_NONE) {
        const symbol_t *sym = &k->c->names.symbols.items[symbol];
        if (sym->fn == k->inst->key.fn.node) {
            k->inst->slot_types[sym->slot.index] = type;
        }
    }
    ck_set_type(k, id, type);
}

/*
 * Checks `^ value` where `value` is an untagged literal: it adopts the
 * return type when that is a known number type. While the return type is
 * still unknown an integer does not decide it, since another `^` may
 * give a narrower one (`^ 1` before `^ n` with n i32): the check records
 * that it saw one and, once every `^` has a type or none can get one, an
 * otherwise unknown return type is i64. The literal is typed i64 for now,
 * and ck_saw_unknown() gets it checked again with the final type. Next to a
 * TYPE_ERROR return type it adopts nothing and reports nothing.
 */
static void check_literal_return(checker_t *k, node_id_t id, node_id_t value);

/* Folds the type of one `^` or `!` return into the active instance's slot. */
static void fold_return_slot(checker_t *k, node_id_t id, node_id_t expr, type_id_t type,
                             type_id_t *slot, bool *unknown_flag, bool is_err) {
    fn_instance_t *inst = k->inst;
    if (type == TYPE_ERROR) {
        inst->returned_error = true;
        return;
    }
    if (type == TYPE_UNKNOWN) {
        *unknown_flag = true;
        ck_saw_unknown(k);
        return;
    }
    /*
     * A function that captures something, or that is in a result, an option or a tuple next to
     * another one, is a kept one for the caller.
     */
    type_id_t held = ck_unwrap_pending(k, *slot);
    bool named = ck_has_known_fn(&k->c->types, type);
    bool joins = held != type && type_is_tuple(&k->c->types, held) &&
                 type_is_tuple(&k->c->types, type) &&
                 (named || ck_has_known_fn(&k->c->types, held));
    if (!ck_is_main(inst) &&
        (joins || (named && (inst->has_err_return || inst->is_option)) ||
         (type_fn_node(&k->c->types, type) != NODE_NONE &&
          ck_fn_has_captures(k, type_fn_node(&k->c->types, type))))) {
        type = ck_keep_fns(k, expr != NODE_NONE ? expr : id, type, held);
        if (joins && !type_is_sentinel(type)) {
            held = ck_kept_type(k, id, held, type);
            if (type_is_sentinel(held)) {
                type = held;
            } else if (held != *slot) {
                *slot = held;
                ck_saw_unknown(k);
            }
        }
        if (type == TYPE_ERROR) {
            inst->returned_error = true;
            return;
        }
        if (type == TYPE_UNKNOWN) {
            *unknown_flag = true;
            ck_saw_unknown(k);
            return;
        }
    }
    if (*slot == TYPE_UNKNOWN) {
        *slot = ck_unwrap_pending(k, type);
        if (ck_type_has_pending(&k->c->types, *slot)) {
            ck_saw_unknown(k);
        }
    } else if (*slot != TYPE_ERROR && *slot != type) {
        type_id_t uw_ret = ck_unwrap_pending(k, *slot);
        type_id_t uw_ty = ck_unwrap_pending(k, type);
        if (uw_ret == uw_ty) {
            *slot = uw_ret;
            if (ck_type_has_pending(&k->c->types, uw_ret)) {
                ck_saw_unknown(k);
            }
            if (type_is_closure(&k->c->types, uw_ret) && expr != NODE_NONE) {
                keep_checked(k, expr, uw_ret);
            }
            return;
        }
        type_id_t sunified = ck_unify_shape_types(k, id, uw_ret, uw_ty);
        if (sunified != TYPE_NONE && sunified != TYPE_ERROR) {
            if (sunified != *slot) {
                *slot = sunified;
                ck_saw_unknown(k);
            }
            return;
        }
        if (ck_is_map_like(&k->c->types, *slot) && ck_is_map_like(&k->c->types, type)) {
            type_id_t um = ck_unify_map_types(k, id, *slot, type);
            if (um == TYPE_ERROR) {
                inst->returned_error = true;
            } else if (um != *slot) {
                *slot = um;
                ck_saw_unknown(k);
            }
            return;
        }
        if (ck_is_callable_type(&k->c->types, *slot) &&
            ck_is_callable_type(&k->c->types, type)) {
            type_id_t unified = ck_unify_callable(k, id, *slot, type);
            if (unified == TYPE_ERROR) {
                inst->returned_error = true;
            } else if (unified == TYPE_UNKNOWN) {
                *unknown_flag = true;
                ck_saw_unknown(k);
            } else {
                if (unified != *slot) {
                    *slot = unified;
                    /* Re-check this instance so earlier return sites coerce to `unified`. */
                    ck_saw_unknown(k);
                }
                if (type_is_closure(&k->c->types, unified) && expr != NODE_NONE) {
                    (void)ck_keep_fns(k, expr, type, unified);
                }
            }
            return;
        }
        char a[64];
        char b[64];
        const char *who = ck_fn_label(k, inst);
        if (is_err) {
            const ast_node_t *at_node = ast_get(k->c->ast, id);
            bool from_call = at_node != nullptr && at_node->kind == AST_CALL;
            if (from_call) {
                REPORT(k, id,
                       "error return type mismatch: this unwrapped call returns error %s, "
                       "but %s returns error %s",
                       ck_tname(k, type, a), who, ck_tname(k, *slot, b));
            } else {
                REPORT(k, id,
                       "error return type mismatch: this '!' returns %s, but %s returns error %s",
                       ck_tname(k, type, a), who, ck_tname(k, *slot, b));
            }
        } else {
            REPORT(k, id, "return type mismatch: this '^' returns %s, but %s returns %s",
                   ck_tname(k, type, a), who, ck_tname(k, *slot, b));
        }
    } else if (type_is_closure(&k->c->types, *slot) && expr != NODE_NONE) {
        keep_checked(k, expr, *slot);
    }
}

/* Folds the type of one `!` error return into the current instance's err_type. */
static void check_err_return(checker_t *k, node_id_t id, node_id_t expr, type_id_t type) {
    fn_instance_t *inst = k->inst;
    if (ck_is_main(inst)) {
        /* `<main>` exits with status 1 on `!`, regardless of payload type. */
        (void)expr;
        return;
    }
    fold_return_slot(k, id, expr, type, &inst->err_type, &inst->returned_err_unknown, true);
}

/* Folds the type of one `^` into the current instance's return (or ok) type. */
static void check_return(checker_t *k, node_id_t id, node_id_t expr, type_id_t type) {
    fn_instance_t *inst = k->inst;
    bool is_sum_ret = (inst->has_err_return || inst->is_option) && !ck_is_main(inst);
    type_id_t *slot = is_sum_ret ? &inst->ok_type : &inst->return_type;
    fold_return_slot(k, id, expr, type, slot, &inst->returned_unknown, false);
}

static void check_literal_return(checker_t *k, node_id_t id, node_id_t value) {
    fn_instance_t *inst = k->inst;
    type_id_t cur = ((inst->has_err_return || inst->is_option) && !ck_is_main(inst))
                        ? inst->ok_type
                        : inst->return_type;
    if (cur == TYPE_ERROR) {
        (void)ck_literal_pending(k, value);
        return;
    }
    if (ck_adopts(k, value, cur)) {
        if (ck_check_literal_as(k, value, cur) == TYPE_ERROR) {
            inst->returned_error = true;
        }
        return;
    }
    if (cur == TYPE_UNKNOWN && ck_literal_rank(k, value) == RANK_LITERAL) {
        if (ck_literal_pending(k, value) == TYPE_ERROR) {
            inst->returned_error = true;
            return;
        }
        inst->returned_literal = true;
        ck_saw_unknown(k);
        return;
    }
    check_return(k, id, value, ck_check_expr(k, value));
}

static void check_literal_err_return(checker_t *k, node_id_t id, node_id_t value) {
    fn_instance_t *inst = k->inst;
    if (ck_is_main(inst)) {
        (void)ck_check_expr(k, value);
        return;
    }
    if (inst->err_type == TYPE_ERROR) {
        (void)ck_literal_pending(k, value);
        return;
    }
    if (ck_adopts(k, value, inst->err_type)) {
        if (ck_check_literal_as(k, value, inst->err_type) == TYPE_ERROR) {
            inst->returned_error = true;
        }
        return;
    }
    if (inst->err_type == TYPE_UNKNOWN && ck_literal_rank(k, value) == RANK_LITERAL) {
        if (ck_literal_pending(k, value) == TYPE_ERROR) {
            inst->returned_error = true;
            return;
        }
        inst->returned_err_literal = true;
        ck_saw_unknown(k);
        return;
    }
    check_err_return(k, id, value, ck_check_expr(k, value));
}

/*
 * The type that a `% name` arm for shape `sid` matches in `subject`. For an
 * open shape that is the version `subject` is or holds; of two or more, the
 * arm would have to be checked for each, which is reported at `at`.
 */
static type_id_t arm_shape_type(checker_t *k, node_id_t at, shape_id_t sid, type_id_t subject) {
    if (!shape_is_open(&k->c->names.shapes.items[sid])) {
        return type_shape(&k->c->types, sid);
    }
    if (type_is_sentinel(subject)) {
        return subject;
    }
    const union_sig_t *us = type_union_sig(&k->c->types, subject);
    uint32_t n = us != nullptr ? us->nvariants : 1;
    type_id_t match = TYPE_NONE;
    for (uint32_t i = 0; i < n; i++) {
        type_id_t type = us != nullptr ? us->variants[i] : subject;
        if (!type_is_shape(&k->c->types, type) ||
            ck_decl_shape(k, type_shape_id(&k->c->types, type)) != sid) {
            continue;
        }
        if (match != TYPE_NONE) {
            char a[32];
            char b[32];
            REPORT(k, at, "'%% %.*s' could be %s or %s, and a match arm can only be one of them",
                   STR_ARG(k->c->names.shapes.items[sid].name), ck_tname(k, match, a),
                   ck_tname(k, type, b));
            return TYPE_ERROR;
        }
        match = type;
    }
    /* When there is none, the caller reports it. */
    return match;
}

static void check_match(checker_t *k, node_id_t id, const ast_node_t *node) {
    type_id_t subject = ck_check_expr(k, node->a);
    char a[64];
    char b[64];
    bool is_res = type_is_result(&k->c->types, subject);
    bool is_opt = type_is_option(&k->c->types, subject);
    bool is_uni = type_is_union(&k->c->types, subject);
    bool is_shp = type_is_shape(&k->c->types, subject);
    if (!type_is_sentinel(subject) && !type_is_primitive(subject) &&
        !type_is_str_like(subject) && subject != TYPE_DURATION &&
        !is_res && !is_opt && !is_uni && !is_shp) {
        REPORT(k, node->a, "cannot match on a value of type %s", ck_tname(k, subject, a));
        subject = TYPE_ERROR;
    }
    symbol_id_t subj_sym = SYMBOL_NONE;
    const ast_node_t *subj_node = ast_get(k->c->ast, node->a);
    if (subj_node != nullptr && subj_node->kind == AST_IDENT) {
        subj_sym = k->c->names.symbol_of[node->a];
    }
    bool has_default = false;
    bool has_dollar = false;
    bool has_bang = false;
    bool has_percent = false;
    array_t(shape_id_t) covered = {0};
    node_list_t arms = ast_kids(k->c->ast, id);
    for (uint32_t i = 0; i < arms.len; i++) {
        node_id_t arm_id = arms.items[i];
        const ast_node_t *arm = ast_get(k->c->ast, arm_id);
        if (arm == nullptr ||
            (k->c->names.flags[arm_id] & RESOLVE_F_UNREACHABLE) != 0 ||
            resolve_unsupported(k->c->ast, arm_id) != nullptr) {
            continue;
        }
        if (arm->kind == AST_ARM_COLON) {
            has_default = true;
            check_block_branch(k, arm->a);
            continue;
        }
        if (arm->kind == AST_ARM_DOLLAR || arm->kind == AST_ARM_BANG) {
            bool is_ok = arm->kind == AST_ARM_DOLLAR;
            if (is_ok) {
                has_dollar = true;
            } else {
                has_bang = true;
            }
            type_id_t bind_ty = TYPE_ERROR;
            if (!type_is_sentinel(subject) && !(is_res || (is_ok && is_opt))) {
                REPORT(k, arm_id, "'%s' arm matches a %s, but the matched value has type %s",
                       is_ok ? "$" : "!", is_ok ? "result or option" : "result",
                       ck_tname(k, subject, a));
            } else if (is_res) {
                const result_sig_t *rs = type_result_sig(&k->c->types, subject);
                bind_ty = rs != nullptr ? (is_ok ? rs->ok : rs->err) : TYPE_ERROR;
            } else if (is_opt && is_ok) {
                bind_ty = type_option_elem(&k->c->types, subject);
            } else if (subject == TYPE_UNKNOWN) {
                bind_ty = TYPE_UNKNOWN;
                ck_saw_unknown(k);
            }
            symbol_id_t bsym = k->c->names.symbol_of[arm->a];
            if (bsym != SYMBOL_NONE) {
                const symbol_t *sym = &k->c->names.symbols.items[bsym];
                if (sym->fn == k->inst->key.fn.node) {
                    k->inst->slot_types[sym->slot.index] = bind_ty;
                }
                ck_set_type(k, arm->a, bind_ty);
            }
            check_block_branch(k, arm->b);
            continue;
        }
        if (arm->kind == AST_ARM_PERCENT) {
            has_percent = true;
            shape_id_t sid = k->c->names.shape_of[arm_id];
            if (!type_is_sentinel(subject) && !is_uni && !is_shp) {
                REPORT(k, arm_id, "'%%' arm matches a shape or union, but the matched value has type %s",
                       ck_tname(k, subject, a));
            } else if (sid != SHAPE_NONE) {
                type_id_t arm_ty = arm_shape_type(k, arm->a, sid, subject);
                if (arm_ty == TYPE_ERROR) {
                    subject = TYPE_ERROR;
                }
                bool valid = false;
                if (is_shp) {
                    valid = subject == arm_ty;
                } else if (is_uni) {
                    valid = type_union_variant_index(&k->c->types, subject, arm_ty) != UINT32_MAX;
                } else {
                    valid = true;
                }
                if (!valid && !type_is_sentinel(subject)) {
                    REPORT(k, arm->a, "shape '%.*s' is not a variant of %s",
                           STR_ARG(k->c->names.shapes.items[sid].name),
                           ck_tname(k, subject, a));
                } else if (type_is_shape(&k->c->types, arm_ty) &&
                           !array_push(k->c->arena, &covered,
                                       type_shape_id(&k->c->types, arm_ty))) {
                    ck_set_oom(k);
                }
                bool pushed = false;
                if (subj_sym != SYMBOL_NONE && arm_ty != TYPE_NONE) {
                    narrow_entry_t ne = {.sym = subj_sym, .type = arm_ty};
                    if (!array_push(k->c->arena, &k->narrow_stack, ne)) {
                        ck_set_oom(k);
                    } else {
                        pushed = true;
                    }
                }
                if (!array_push(k->c->arena, &k->arm_shapes,
                                arm_ty != TYPE_NONE ? arm_ty : TYPE_ERROR)) {
                    ck_set_oom(k);
                    return;
                }
                check_block_branch(k, arm->b);
                k->arm_shapes.len--;
                if (pushed) {
                    k->narrow_stack.len--;
                }
                continue;
            }
            check_block_branch(k, arm->b);
            continue;
        }
        if (arm->kind == AST_ARM_COND) {
            if (is_shp && !ck_sum_supports_eq(k, subject)) {
                REPORT(k, arm_id,
                       "operator '==' is not supported on %s (contains non-comparable variant)",
                       ck_tname(k, subject, a));
            }
            node_list_t conds = ast_kids(k->c->ast, arm_id);
            for (uint32_t j = 0; j < conds.len; j++) {
                type_id_t type = ck_check_assigned(k, conds.items[j], subject);
                if (!type_is_sentinel(subject) && !type_is_sentinel(type) && type != subject) {
                    REPORT(k, conds.items[j],
                           "match arm value has type %s, but the matched value has type %s",
                           ck_tname(k, type, a), ck_tname(k, subject, b));
                }
            }
        } else if ((arm->kind == AST_ARM_PIPE || arm->kind == AST_ARM_FALSE) &&
                   !type_is_sentinel(subject) && subject != TYPE_BOOL) {
            REPORT(k, arm_id, "'%s' arm matches a bool, but the matched value has type %s",
                   arm->kind == AST_ARM_PIPE ? "|" : "_", ck_tname(k, subject, a));
        }
        check_block_branch(k, arm->a);
    }
    if (!type_is_sentinel(subject) && is_opt && !(has_dollar && has_default)) {
        if (!has_dollar && !has_default) {
            REPORT(k, id, "non-exhaustive match on %s: missing '$' and ':' arms",
                   ck_tname(k, subject, a));
        } else if (!has_dollar) {
            REPORT(k, id, "non-exhaustive match on %s: missing '$' arm",
                   ck_tname(k, subject, a));
        } else {
            REPORT(k, id, "non-exhaustive match on %s: missing ':' arm",
                   ck_tname(k, subject, a));
        }
    } else if (!has_default && !type_is_sentinel(subject)) {
        if (is_res && (has_dollar || has_bang) && !(has_dollar && has_bang)) {
            REPORT(k, id, "non-exhaustive match on %s: missing '%s' arm",
                   ck_tname(k, subject, a), !has_dollar ? "$" : "!");
        } else if (is_res && !has_dollar && !has_bang) {
            REPORT(k, id, "non-exhaustive match on %s: missing '$' and '!' arms",
                   ck_tname(k, subject, a));
        } else if (is_uni && has_percent) {
            const union_sig_t *us = type_union_sig(&k->c->types, subject);
            if (us != nullptr) {
                for (uint32_t v = 0; v < us->nvariants; v++) {
                    if (!type_is_shape(&k->c->types, us->variants[v])) {
                        REPORT(k, id,
                               "non-exhaustive match on %s: missing ':' arm for non-shape variant %s",
                               ck_tname(k, subject, a), ck_tname(k, us->variants[v], b));
                        continue;
                    }
                    shape_id_t vsid = type_shape_id(&k->c->types, us->variants[v]);
                    bool found = false;
                    for (size_t c = 0; c < covered.len; c++) {
                        if (covered.items[c] == vsid) {
                            found = true;
                            break;
                        }
                    }
                    if (!found) {
                        REPORT(k, id, "non-exhaustive match on %s: missing '%% %.*s' arm",
                               ck_tname(k, subject, a),
                               STR_ARG(k->c->names.shapes.items[vsid].name));
                    }
                }
            }
        } else if (is_uni && !has_percent) {
            REPORT(k, id, "non-exhaustive match on %s: missing variant '%%' arms",
                   ck_tname(k, subject, a));
        }
    }
}


static void check_effect(checker_t *k, node_id_t id, const ast_node_t *node) {
    bool is_bound = node->a != NODE_NONE;
    effect_ctx_t ctx = {.node = id, .bound = is_bound, .is_join = false};
    if (!array_push(k->c->arena, &k->effects, ctx)) {
        ck_set_oom(k);
        return;
    }
    ck_check_block(k, node->b);
    effect_ctx_t done = k->effects.items[--k->effects.len];
    if (!is_bound) {
        return;
    }
    if ((k->c->names.flags[id] & RESOLVE_F_FALLS_OFF) != 0) {
        effect_add_exit_type(k, &done, id, NODE_NONE, TYPE_UNIT, false);
    }
    type_id_t bound_ty = TYPE_ERROR;
    bool wraps_result = false;
    bool wraps_option = false;
    if (done.saw_error) {
        bound_ty = TYPE_ERROR;
    } else if (done.saw_unknown) {
        bound_ty = TYPE_UNKNOWN;
        ck_saw_unknown(k);
    } else {
        bool saw_pending = false;
        type_id_t ok_ty = ck_join_exit_types(k, &done.ok_exits, &saw_pending);
        type_id_t err_ty = ck_join_exit_types(k, &done.err_exits, &saw_pending);
        /* A block that otherwise only fails, as an endless loop does, still succeeds when
         * a `none` ends it. */
        if (done.saw_none && ok_ty == TYPE_NONE) {
            ok_ty = TYPE_UNIT;
        }
        if (ok_ty == TYPE_ERROR || err_ty == TYPE_ERROR) {
            bound_ty = TYPE_ERROR;
        } else if (saw_pending) {
            bound_ty = TYPE_UNKNOWN;
            ck_saw_unknown(k);
        } else if (err_ty == TYPE_NONE) {
            if (done.saw_none && ok_ty != TYPE_NONE && ok_ty != TYPE_UNIT) {
                bound_ty = type_option(&k->c->types, ok_ty);
                if (bound_ty == TYPE_NONE) {
                    ck_set_oom(k);
                    bound_ty = TYPE_ERROR;
                } else {
                    wraps_option = true;
                }
            } else {
                bound_ty = ok_ty == TYPE_NONE ? TYPE_UNIT : ok_ty;
            }
        } else if (ok_ty == TYPE_NONE) {
            bound_ty = err_ty;
        } else {
            type_id_t ok_final = ok_ty;
            if (done.saw_none && ok_final != TYPE_UNIT) {
                ok_final = type_option(&k->c->types, ok_final);
                if (ok_final == TYPE_NONE) {
                    ck_set_oom(k);
                    bound_ty = TYPE_ERROR;
                } else {
                    wraps_option = true;
                }
            }
            if (ok_final != TYPE_ERROR) {
                bound_ty = type_result(&k->c->types, ok_final, err_ty);
                if (bound_ty == TYPE_NONE) {
                    ck_set_oom(k);
                    bound_ty = TYPE_ERROR;
                } else {
                    wraps_result = true;
                }
            }
        }
        if (ck_type_has_pending(&k->c->types, bound_ty)) {
            ck_saw_unknown(k);
        }
    }
    if (bound_ty == TYPE_UNIT && !ignores(k, node->a)) {
        str_t name = ast_node_text(k->c->ast, node->a);
        REPORT(k, id, "cannot bind a value of type unit to '%.*s'", STR_ARG(name));
        bound_ty = TYPE_ERROR;
    }
    if (id >= k->inst->lo && id - k->inst->lo < k->inst->count) {
        if (wraps_result) {
            k->inst->node_flags[id - k->inst->lo] |= CHECK_F_EFFECT_RESULT;
        }
        if (wraps_option) {
            k->inst->node_flags[id - k->inst->lo] |= CHECK_F_EFFECT_OPTION;
        }
    }
    symbol_id_t sym_id = k->c->names.symbol_of[id];
    if (sym_id != SYMBOL_NONE) {
        const symbol_t *sym = &k->c->names.symbols.items[sym_id];
        if (sym->fn == k->inst->key.fn.node) {
            k->inst->slot_types[sym->slot.index] = bound_ty;
        }
    }
    ck_set_type(k, id, bound_ty);
}

static void check_spawn(checker_t *k, node_id_t id, const ast_node_t *node) {
    symbol_id_t sym_id = node->a != NODE_NONE ? k->c->names.symbol_of[id] : SYMBOL_NONE;
    if ((k->c->names.flags[id] & RESOLVE_F_REJECTED) != 0) {
        if (sym_id != SYMBOL_NONE) {
            const symbol_t *sym = &k->c->names.symbols.items[sym_id];
            if (sym->fn == k->inst->key.fn.node) {
                k->inst->slot_types[sym->slot.index] = TYPE_ERROR;
            }
        }
        ck_set_type(k, id, TYPE_ERROR);
        return;
    }
    const ast_node_t *body = ast_get(k->c->ast, node->b);
    type_id_t task_ty = TYPE_ERROR;
    if (body != nullptr && (body->kind == AST_BLOCK || body->kind == AST_CLOSURE)) {
        const type_id_t *caps = nullptr;
        uint32_t ncaps = 0;
        type_id_t cst = ck_collect_cap_types(k, id, &caps, &ncaps);
        if (cst == TYPE_UNKNOWN) {
            task_ty = TYPE_UNKNOWN;
            ck_saw_unknown(k);
        } else if (cst == TYPE_NONE) {
            fn_instance_t *tinst = ck_specialize_caps(k, id, id, nullptr, 0, caps, ncaps);
            if (tinst != nullptr) {
                if (id >= k->inst->lo && id - k->inst->lo < k->inst->count) {
                    k->inst->targets[id - k->inst->lo] = tinst->id;
                }
                if (tinst->return_type == TYPE_ERROR || tinst->ok_type == TYPE_ERROR ||
                    tinst->err_type == TYPE_ERROR) {
                    task_ty = TYPE_ERROR;
                } else if (tinst->return_type == TYPE_UNKNOWN ||
                           tinst->ok_type == TYPE_UNKNOWN ||
                           tinst->err_type == TYPE_UNKNOWN) {
                    task_ty = TYPE_UNKNOWN;
                    ck_saw_unknown(k);
                } else {
                    type_id_t ok_ty = ck_unwrap_pending(k, tinst->ok_type);
                    type_id_t err_ty = ck_unwrap_pending(k, tinst->err_type);
                    if (ok_ty == TYPE_ERROR || err_ty == TYPE_ERROR) {
                        task_ty = TYPE_ERROR;
                    } else {
                        task_ty = type_task(&k->c->types, ok_ty, err_ty);
                        if (task_ty == TYPE_NONE) {
                            ck_set_oom(k);
                            task_ty = TYPE_ERROR;
                        } else if (ck_type_has_pending(&k->c->types, task_ty)) {
                            ck_saw_unknown(k);
                        }
                    }
                }
            }
        }
    } else if (body != nullptr && body->kind == AST_CALL) {
        bool prev_spawn_call = k->in_spawn_call;
        k->in_spawn_call = true;
        type_id_t call_ret = ck_unwrap_pending(k, ck_check_expr(k, node->b));
        k->in_spawn_call = prev_spawn_call;
        instance_id_t callee_id = check_call_target(k->c, k->inst->id, node->b);
        bool child_err = false;
        bool child_unk = false;
        if (callee_id != INSTANCE_NONE) {
            child_err = k->c->instances.items[callee_id]->spawned_err_types.len > 0;
            child_unk = k->c->instances.items[callee_id]->spawned_unknown;
        } else {
            type_id_t callee_ty = check_type_of(k->c, k->inst->id, body->a);
            if (type_is_closure(&k->c->types, callee_ty)) {
                ck_closure_spawn_status(k, callee_ty, &child_err, &child_unk);
            }
        }
        if (child_err && id >= k->inst->lo && id - k->inst->lo < k->inst->count) {
            k->inst->node_flags[id - k->inst->lo] |= CHECK_F_SPAWN_CHILD_ERR;
        }
        if (call_ret == TYPE_ERROR) {
            task_ty = TYPE_ERROR;
        } else if (call_ret == TYPE_UNKNOWN || (child_unk && !k->spawns_settled)) {
            task_ty = TYPE_UNKNOWN;
            ck_saw_unknown(k);
        } else {
            type_id_t ok_ty = call_ret;
            type_id_t err_ty = TYPE_NEVER;
            if (type_is_result(&k->c->types, call_ret)) {
                const result_sig_t *rs = type_result_sig(&k->c->types, call_ret);
                if (rs != nullptr) {
                    ok_ty = rs->ok;
                    err_ty = rs->err;
                }
            }
            if (child_err) {
                if (err_ty == TYPE_NEVER) {
                    err_ty = TYPE_STR;
                } else if (err_ty != TYPE_STR) {
                    type_id_t pair[2] = {err_ty, TYPE_STR};
                    err_ty = type_union(&k->c->types, pair, 2);
                    if (err_ty == TYPE_NONE) {
                        ck_set_oom(k);
                        err_ty = TYPE_ERROR;
                    }
                }
            }
            if (err_ty == TYPE_ERROR) {
                task_ty = TYPE_ERROR;
            } else {
                task_ty = type_task(&k->c->types, ok_ty, err_ty);
                if (task_ty == TYPE_NONE) {
                    ck_set_oom(k);
                    task_ty = TYPE_ERROR;
                } else if (ck_type_has_pending(&k->c->types, task_ty)) {
                    ck_saw_unknown(k);
                }
            }
        }
    }
    if (sym_id != SYMBOL_NONE) {
        const symbol_t *sym = &k->c->names.symbols.items[sym_id];
        if (sym->fn == k->inst->key.fn.node) {
            k->inst->slot_types[sym->slot.index] = task_ty;
        }
    }
    ck_set_type(k, id, task_ty);
    if (task_ty == TYPE_UNKNOWN) {
        ck_record_spawned_task(k, sym_id, TYPE_UNKNOWN);
    } else if (type_is_task(&k->c->types, task_ty)) {
        const task_sig_t *ts = type_task_sig(&k->c->types, task_ty);
        if (ts != nullptr && ts->err != TYPE_NEVER) {
            ck_record_spawned_task(k, sym_id, ts->err);
        }
    }
}

static void check_join(checker_t *k, node_id_t id, const ast_node_t *node) {
    bool is_bound = node->a != NODE_NONE;
    symbol_id_t sym_id = is_bound ? k->c->names.symbol_of[id] : SYMBOL_NONE;
    if ((k->c->names.flags[id] & RESOLVE_F_REJECTED) != 0) {
        if (sym_id != SYMBOL_NONE) {
            const symbol_t *sym = &k->c->names.symbols.items[sym_id];
            if (sym->fn == k->inst->key.fn.node) {
                k->inst->slot_types[sym->slot.index] = TYPE_ERROR;
            }
        }
        ck_set_type(k, id, TYPE_ERROR);
        return;
    }
    const ast_node_t *body = ast_get(k->c->ast, node->b);
    if (body != nullptr && body->kind == AST_BLOCK) {
        effect_ctx_t ctx = {.node = id, .bound = is_bound, .is_join = true};
        if (!array_push(k->c->arena, &k->effects, ctx)) {
            ck_set_oom(k);
            return;
        }
        ck_check_block(k, node->b);
        effect_ctx_t done = k->effects.items[--k->effects.len];

        /* Gather unjoined owned tasks' error types. */
        effect_exit_array_t owned_errs = {0};
        for (size_t si = 0; si < done.spawned.len; si++) {
            const spawned_handle_t *sh = &done.spawned.items[si];
            if (sh->joined || sh->err_ty == TYPE_NEVER || sh->err_ty == TYPE_NONE) {
                continue;
            }
            effect_add_exit_type(k, &done, id, NODE_NONE, sh->err_ty, true);
            bool oerr = false, ounk = false;
            add_exit_to_list(k, &owned_errs, &oerr, &ounk, id, NODE_NONE, sh->err_ty);
        }
        if (done.saw_spawn_unknown) {
            done.saw_unknown = true;
            ck_saw_unknown(k);
        }
        bool owned_pending = false;
        type_id_t owned_err_ty = ck_join_exit_types(k, &owned_errs, &owned_pending);
        if (owned_pending) {
            done.saw_unknown = true;
            ck_saw_unknown(k);
            ck_set_join_owned_err(k, id, TYPE_UNKNOWN);
        } else if (owned_err_ty == TYPE_NONE) {
            ck_set_join_owned_err(k, id, TYPE_NEVER);
        } else {
            ck_set_join_owned_err(k, id, owned_err_ty);
        }

        if (!is_bound) {
            if (done.saw_spawn_unknown) {
                record_effect_err(k, id, NODE_NONE, TYPE_UNKNOWN);
            } else if (owned_err_ty != TYPE_NONE && owned_err_ty != TYPE_NEVER &&
                       owned_err_ty != TYPE_ERROR) {
                record_effect_err(k, id, NODE_NONE, owned_err_ty);
            }
            return;
        }
        if ((k->c->names.flags[id] & RESOLVE_F_FALLS_OFF) != 0) {
            effect_add_exit_type(k, &done, id, NODE_NONE, TYPE_UNIT, false);
        }
        type_id_t bound_ty = TYPE_ERROR;
        bool wraps_result = false;
        if (done.saw_error) {
            bound_ty = TYPE_ERROR;
        } else if (done.saw_unknown) {
            bound_ty = TYPE_UNKNOWN;
            ck_saw_unknown(k);
        } else {
            bool saw_pending = false;
            type_id_t ok_ty = ck_join_exit_types(k, &done.ok_exits, &saw_pending);
            type_id_t err_ty = ck_join_exit_types(k, &done.err_exits, &saw_pending);
            if (ok_ty == TYPE_ERROR || err_ty == TYPE_ERROR) {
                bound_ty = TYPE_ERROR;
            } else if (saw_pending) {
                bound_ty = TYPE_UNKNOWN;
                ck_saw_unknown(k);
            } else if (err_ty == TYPE_NONE) {
                bound_ty = ok_ty == TYPE_NONE ? TYPE_UNIT : ok_ty;
            } else if (ok_ty == TYPE_NONE) {
                bound_ty = err_ty;
            } else {
                bound_ty = type_result(&k->c->types, ok_ty, err_ty);
                if (bound_ty == TYPE_NONE) {
                    ck_set_oom(k);
                    bound_ty = TYPE_ERROR;
                } else {
                    wraps_result = true;
                }
            }
            if (ck_type_has_pending(&k->c->types, bound_ty)) {
                ck_saw_unknown(k);
            }
        }
        if (bound_ty == TYPE_UNIT && !ignores(k, node->a)) {
            str_t name = ast_node_text(k->c->ast, node->a);
            REPORT(k, id, "cannot bind a value of type unit to '%.*s'", STR_ARG(name));
            bound_ty = TYPE_ERROR;
        }
        if (wraps_result && id >= k->inst->lo && id - k->inst->lo < k->inst->count) {
            k->inst->node_flags[id - k->inst->lo] |= CHECK_F_EFFECT_RESULT;
        }
        if (sym_id != SYMBOL_NONE) {
            const symbol_t *sym = &k->c->names.symbols.items[sym_id];
            if (sym->fn == k->inst->key.fn.node) {
                k->inst->slot_types[sym->slot.index] = bound_ty;
            }
        }
        ck_set_type(k, id, bound_ty);
        return;
    }

    /* Handle join: `- h` or `- r = h`. */
    type_id_t h_ty = ck_unwrap_pending(k, ck_check_expr(k, node->b));
    node_id_t h_expr = node->b;
    const ast_node_t *hn = ast_get(k->c->ast, h_expr);
    while (hn != nullptr && hn->kind == AST_GROUP) {
        h_expr = hn->a;
        hn = ast_get(k->c->ast, h_expr);
    }
    symbol_id_t h_sym = (hn != nullptr && hn->kind == AST_IDENT)
                            ? k->c->names.symbol_of[h_expr]
                            : SYMBOL_NONE;
    if (h_ty == TYPE_UNKNOWN) {
        ck_saw_unknown(k);
        if (sym_id != SYMBOL_NONE) {
            const symbol_t *sym = &k->c->names.symbols.items[sym_id];
            if (sym->fn == k->inst->key.fn.node) {
                k->inst->slot_types[sym->slot.index] = TYPE_UNKNOWN;
            }
        }
        ck_set_type(k, id, TYPE_UNKNOWN);
        return;
    }
    if (h_ty == TYPE_ERROR) {
        if (sym_id != SYMBOL_NONE) {
            const symbol_t *sym = &k->c->names.symbols.items[sym_id];
            if (sym->fn == k->inst->key.fn.node) {
                k->inst->slot_types[sym->slot.index] = TYPE_ERROR;
            }
        }
        ck_set_type(k, id, TYPE_ERROR);
        return;
    }
    if (!type_is_task(&k->c->types, h_ty)) {
        char buf[64];
        REPORT(k, node->b, "join expects a task handle, found %s",
               type_name(&k->c->types, h_ty, buf, sizeof buf));
        if (sym_id != SYMBOL_NONE) {
            const symbol_t *sym = &k->c->names.symbols.items[sym_id];
            if (sym->fn == k->inst->key.fn.node) {
                k->inst->slot_types[sym->slot.index] = TYPE_ERROR;
            }
        }
        ck_set_type(k, id, TYPE_ERROR);
        return;
    }
    if (h_sym != SYMBOL_NONE) {
        if (has_joined_sym(k, h_sym)) {
            const symbol_t *sym = &k->c->names.symbols.items[h_sym];
            REPORT(k, id, "task '%.*s' is joined more than once", STR_ARG(sym->name));
        } else if (!array_push(k->c->arena, &k->joined_syms, h_sym)) {
            ck_set_oom(k);
        }
        mark_spawned_joined(k, h_sym);
    }
    const task_sig_t *ts = type_task_sig(&k->c->types, h_ty);
    if (ts == nullptr) {
        return;
    }
    if (!is_bound) {
        if (ts->err != TYPE_NEVER) {
            record_effect_err(k, id, NODE_NONE, ts->err);
        }
        ck_set_type(k, id, TYPE_UNIT);
        return;
    }
    type_id_t bound_ty = TYPE_ERROR;
    bool wraps_result = false;
    bool unwraps_eff = false;
    if (in_effect_block(k) && ts->err != TYPE_NEVER) {
        /* Inside `&`, bound `- v = h` auto-unwraps fallible handles like a call. */
        record_effect_err(k, id, NODE_NONE, ts->err);
        bound_ty = ts->ok;
        unwraps_eff = true;
        if (bound_ty == TYPE_UNIT || bound_ty == TYPE_NEVER) {
            str_t name = ast_node_text(k->c->ast, node->a);
            REPORT(k, id, "cannot bind a value of type %s to '%.*s'",
                   bound_ty == TYPE_UNIT ? "unit" : "never", STR_ARG(name));
            bound_ty = TYPE_ERROR;
        }
    } else {
        if (ts->err == TYPE_NEVER) {
            bound_ty = ts->ok;
        } else if (ts->ok == TYPE_NEVER) {
            bound_ty = ts->err;
        } else {
            bound_ty = type_result(&k->c->types, ts->ok, ts->err);
            if (bound_ty == TYPE_NONE) {
                ck_set_oom(k);
                bound_ty = TYPE_ERROR;
            } else {
                wraps_result = true;
            }
        }
        if (bound_ty == TYPE_UNIT && !ignores(k, node->a)) {
            str_t name = ast_node_text(k->c->ast, node->a);
            REPORT(k, id, "cannot bind a value of type unit to '%.*s'", STR_ARG(name));
            bound_ty = TYPE_ERROR;
        }
    }
    if (ck_type_has_pending(&k->c->types, bound_ty)) {
        ck_saw_unknown(k);
    }
    if (id >= k->inst->lo && id - k->inst->lo < k->inst->count) {
        if (wraps_result) {
            k->inst->node_flags[id - k->inst->lo] |= CHECK_F_EFFECT_RESULT;
        }
        if (unwraps_eff) {
            k->inst->node_flags[id - k->inst->lo] |= CHECK_F_JOIN_UNWRAP;
        }
    }
    if (sym_id != SYMBOL_NONE) {
        const symbol_t *sym = &k->c->names.symbols.items[sym_id];
        if (sym->fn == k->inst->key.fn.node) {
            k->inst->slot_types[sym->slot.index] = bound_ty;
        }
    }
    ck_set_type(k, id, bound_ty);
}

static void check_loop(checker_t *k, node_id_t id, const ast_node_t *node) {
    ck_check_loop_invariants(k, id);
    size_t prev_loop_eff = k->loop_effect_depth;
    k->loop_effect_depth = k->effects.len;
    if (node->a != NODE_NONE) {
        /* For-in loop: `a..b` range (same integer type) or list `[T]`. */
        const ast_node_t *iter = ast_get(k->c->ast, node->b);
        type_id_t elem_ty = TYPE_ERROR;
        if (iter != nullptr && iter->kind == AST_BINARY && iter->op == TOK_DOT_DOT) {
            type_id_t lt = TYPE_ERROR;
            type_id_t rt = TYPE_ERROR;
            (void)ck_check_pair(k, iter->a, iter->b, false, &lt, &rt);
            bool takes = ck_adopts(k, iter->a, rt); /* then the other bound decides */
            if (!type_is_sentinel(lt) && !type_is_int(lt) && !takes) {
                char a[32];
                REPORT(k, iter->a, "range bound must be an integer, found %s",
                       ck_tname(k, lt, a));
            } else if (!type_is_sentinel(rt) && !type_is_int(rt)) {
                char a[32];
                REPORT(k, iter->b, "range bound must be an integer, found %s",
                       ck_tname(k, rt, a));
            } else if (lt == TYPE_UNKNOWN || rt == TYPE_UNKNOWN) {
                ck_saw_unknown(k);
                elem_ty = TYPE_UNKNOWN;
            } else if (lt != TYPE_ERROR && rt != TYPE_ERROR) {
                if (lt != rt) {
                    char a[32];
                    char b[32];
                    REPORT(k, node->b,
                           "mismatched range bounds: %s and %s (no implicit conversion)",
                           ck_tname(k, lt, a), ck_tname(k, rt, b));
                } else {
                    elem_ty = lt;
                }
            }
            ck_set_type(k, node->b, elem_ty);
        } else {
            type_id_t ity = ck_check_expr(k, node->b);
            if (type_is_sentinel(ity)) {
                elem_ty = ity;
                if (ity == TYPE_UNKNOWN) {
                    ck_saw_unknown(k);
                }
            } else if (type_is_list(&k->c->types, ity)) {
                elem_ty = type_list_elem(&k->c->types, ity);
            } else if (ity == TYPE_STR || ity == TYPE_BYTES) {
                elem_ty = TYPE_UI8;
            } else {
                char a[32];
                REPORT(k, node->b, "cannot iterate over a value of type %s",
                       ck_tname(k, ity, a));
            }
        }
        const ast_node_t *pat_node = ast_get(k->c->ast, node->a);
        if (pat_node != nullptr && pat_node->kind == AST_TUPLE_PAT) {
            check_tuple_pat_types(k, node->a, elem_ty);
        } else {
            symbol_id_t vsym = k->c->names.symbol_of[node->a];
            if (vsym != SYMBOL_NONE) {
                const symbol_t *sym = &k->c->names.symbols.items[vsym];
                if (sym->fn == k->inst->key.fn.node) {
                    k->inst->slot_types[sym->slot.index] = elem_ty;
                }
            }
            ck_set_type(k, node->a, elem_ty);
        }
        check_block_branch(k, node->c);
        k->loop_effect_depth = prev_loop_eff;
        return;
    }
    if (node->b != NODE_NONE) {
        check_cond(k, node->b);
    }
    check_block_branch(k, node->c);
    k->loop_effect_depth = prev_loop_eff;
}

static void check_stmt(checker_t *k, node_id_t id) {
    const ast_node_t *node = ast_get(k->c->ast, id);
    if (node == nullptr || k->c->oom || resolve_unsupported(k->c->ast, id) != nullptr) {
        return;
    }
    if ((k->c->names.flags[id] & RESOLVE_F_TOO_DEEP) != 0 || !ck_enter(k, id)) {
        /*
         * Too deep, and reported once: what the statement returns is not
         * known, so the return type becomes TYPE_ERROR rather than what
         * the `^` checked so far give (unit with none).
         */
        k->inst->returned_error = true;
        return;
    }
    switch (node->kind) {
    case AST_PERCENT_SHAPE:
    case AST_AT_SHAPE:
        ck_check_shape_methods(k, id);
        break;
    case AST_EXPR_STMT:
        ck_check_expr_stmt(k, node->a);
        break;
    case AST_TILDE_BIND:
    case AST_DOLLAR_BIND:
    case AST_HASH_BIND: {
        node_list_t items = ast_kids(k->c->ast, id);
        for (uint32_t i = 0; i < items.len && !k->c->oom; i++) {
            check_bind_item(k, node->kind, items.items[i]);
        }
        break;
    }
    case AST_ASSIGN: {
        const ast_node_t *target_node = ast_get(k->c->ast, node->a);
        if (target_node != nullptr &&
            (target_node->kind == AST_FIELD || target_node->kind == AST_RECEIVER ||
             target_node->kind == AST_INDEX)) {
            ck_check_field_assign(k, node);
            break;
        }
        if ((k->c->names.flags[node->a] & RESOLVE_F_ASSIGN) == 0) {
            (void)ck_check_effect_rhs(k, node->b, TYPE_NONE);
            break;
        }
        symbol_id_t symbol = k->c->names.symbol_of[node->a];
        type_id_t target = ck_target_type(k, symbol);
        type_id_t value = ck_check_effect_assigned(k, node->b, target);
        ck_set_type(k, node->a, target);
        ck_check_assign_types(k, id, symbol, target, value);
        ck_clear_joined_sym(k, symbol);
        break;
    }
    case AST_IF:
        check_cond(k, node->a);
        check_block_branch(k, node->b);
        break;
    case AST_ELSE:
        if (node->a != NODE_NONE) {
            check_cond(k, node->a);
        }
        check_block_branch(k, node->b);
        break;
    case AST_RETURN:
        if (in_exit_block(k)) {
            effect_ctx_t *eff = &k->effects.items[k->effects.len - 1];
            type_id_t val_ty =
                node->a == NODE_NONE ? TYPE_UNIT : ck_check_effect_rhs(k, node->a, TYPE_NONE);
            if (eff->bound) {
                effect_add_exit_type(k, eff, id, node->a, val_ty, false);
            } else if (val_ty != TYPE_UNIT && val_ty != TYPE_NEVER && val_ty != TYPE_ERROR &&
                       val_ty != TYPE_UNKNOWN) {
                REPORT(k, node->a,
                       "nothing uses the value of this block: name it with '%c x = { ... }', "
                       "or end the block with a '^' alone",
                       eff->is_join ? '-' : '&');
            }
            mark_spawned_maybe_bypassed(k, k->effects.len);
            break;
        }
        if (ck_inst_info(k, k->inst)->is_task) {
            type_id_t val_ty =
                node->a == NODE_NONE ? TYPE_UNIT : ck_check_expr(k, node->a);
            ck_task_add_exit(k, id, node->a, val_ty, false);
            mark_spawned_maybe_bypassed(k, k->effect_base);
            break;
        }
        /*
         * `^ value` returns the value; a bare `^` returns unit (with a
         * `^ value` too it would be "none", and the return type is
         * TYPE_ERROR already: see fn_info_t.return_unsupported).
         */
        if (k->inst->key.ret != TYPE_ERROR && node->a != NODE_NONE &&
            !k->inst->has_err_return && !k->inst->is_option) {
            type_id_t type = ck_check_c_return(k, k->inst->key.ret, node->a);
            if (type == TYPE_ERROR) {
                k->inst->returned_error = true;
            } else if (type == TYPE_UNKNOWN) {
                k->inst->returned_unknown = true;
            } else {
                k->inst->return_type = k->inst->key.ret;
            }
        } else if (node->a != NODE_NONE && ck_number_literal(k, node->a) != NODE_NONE) {
            check_literal_return(k, id, node->a);
        } else if (node->a == NODE_NONE && k->inst->is_option && !ck_is_main(k->inst)) {
            /* Bare `^` in an option-shaped function is `none`, not `unit`. */
            break;
        } else {
            type_id_t cur_ret = ((k->inst->has_err_return || k->inst->is_option) && !ck_is_main(k->inst))
                                    ? k->inst->ok_type
                                    : k->inst->return_type;
            type_id_t rhint = (type_is_list(&k->c->types, cur_ret) ||
                               type_is_closure(&k->c->types, cur_ret))
                                  ? cur_ret
                                  : TYPE_NONE;
            type_id_t type = TYPE_UNIT;
            if (node->a != NODE_NONE && ck_is_empty_list(k, node->a) &&
                (cur_ret == TYPE_ERROR ||
                 (cur_ret == TYPE_UNKNOWN && k->inst->returned_unknown))) {
                /*
                 * `^ []` takes the type of the `^` before it. That one may wait
                 * for a function still being checked (as in `map` of `std/list`
                 * with a function that calls it): not an error yet, since the
                 * next check may know, and else the return type is reported. Or
                 * it is an error already, which has been reported too.
                 */
                type = cur_ret;
                ck_set_type(k, node->a, type);
            } else if (node->a != NODE_NONE) {
                type = ck_check_expr_hint(k, node->a, rhint);
            }
            check_return(k, id, node->a, type);
        }
        mark_spawned_maybe_bypassed(k, k->effect_base);
        break;
    case AST_ERR_RETURN:
        if (in_exit_block(k)) {
            size_t bound_depth = 0;
            effect_ctx_t *bound = find_bound_effect(k, &bound_depth);
            if (bound != nullptr) {
                type_id_t ety = ck_check_expr(k, node->a);
                effect_add_exit_type(k, bound, id, node->a, ety, true);
                if (!bound->is_join) {
                    mark_spawned_maybe_bypassed(k, bound_depth);
                }
                break;
            }
            if (ck_inst_info(k, k->inst)->is_task) {
                type_id_t ety = ck_check_expr(k, node->a);
                ck_task_add_exit(k, id, node->a, ety, true);
                break;
            }
            if (!ck_is_main(k->inst) && !k->inst->has_err_return) {
                k->inst->has_err_return = true;
                k->inst->return_type = TYPE_UNKNOWN;
                ck_saw_unknown(k);
            }
        }
        if (ck_inst_info(k, k->inst)->is_task) {
            type_id_t ety = ck_check_expr(k, node->a);
            ck_task_add_exit(k, id, node->a, ety, true);
            break;
        }
        if (node->a != NODE_NONE && ck_number_literal(k, node->a) != NODE_NONE) {
            check_literal_err_return(k, id, node->a);
        } else {
            type_id_t ehint = (type_is_list(&k->c->types, k->inst->err_type) ||
                               type_is_closure(&k->c->types, k->inst->err_type))
                                  ? k->inst->err_type
                                  : TYPE_NONE;
            check_err_return(k, id, node->a, ck_check_expr_hint(k, node->a, ehint));
        }
        break;
    case AST_EFFECT:
        check_effect(k, id, node);
        break;
    case AST_SPAWN:
        check_spawn(k, id, node);
        break;
    case AST_JOIN:
        check_join(k, id, node);
        break;
    case AST_LOOP:
        check_loop(k, id, node);
        break;
    case AST_MATCH:
        check_match(k, id, node);
        break;
    case AST_BREAK:
    case AST_CONTINUE:
        mark_spawned_maybe_bypassed(k, k->loop_effect_depth);
        break;
    default:
        /*
         * AST_ERROR and unsupported nodes were reported by the resolve pass.
         */
        break;
    }
    ck_leave(k);
}

/*
 * Checks the statements of `block` that can run: the resolve pass flags
 * the first unreachable one (RESOLVE_F_UNREACHABLE), and it and the rest
 * of the block are not checked, so they add nothing to the return type.
 */
void ck_check_stmts(checker_t *k, node_id_t block) {
    if (block == 0 && k->inst == k->main && k->c->names.mods != nullptr) {
        const module_graph_t *mods = k->c->names.mods;
        for (uint32_t ti = 0; ti < mods->ntopo && !k->c->oom; ti++) {
            module_id_t mi = mods->topo_order[ti];
            const axon_module_t *mod = &mods->modules.items[mi];
            if (mod->is_entry || !module_has_source(mod)) {
                continue;
            }
            node_list_t mstmts = ast_kids(k->c->ast, mod->file_node);
            for (uint32_t si = 0; si < mstmts.len && !k->c->oom; si++) {
                node_id_t sid = mstmts.items[si];
                if (k->c->names.flags[sid] & RESOLVE_F_UNREACHABLE) {
                    break;
                }
                const ast_node_t *st = ast_get(k->c->ast, sid);
                if (st == nullptr || st->kind == AST_IMPORT || st->kind == AST_EXPORT) {
                    continue;
                }
                check_stmt(k, sid);
            }
        }
    }
    node_list_t stmts = ast_kids(k->c->ast, block);
    for (uint32_t i = 0; i < stmts.len && !k->c->oom; i++) {
        if (k->c->names.flags[stmts.items[i]] & RESOLVE_F_UNREACHABLE) {
            break;
        }
        check_stmt(k, stmts.items[i]);
    }
}


