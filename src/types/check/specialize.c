/*
 * types/check/specialize.c - Monomorphic function specialization and
 * multi-pass checking.
 */

#include "types/check/internal.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "modules/loader.h"

/*
 * the first check already reports "f64 and i64" (`f(n) + 2.5` takes the
 * f64 of its known operand) and f returns TYPE_ERROR; the next
 * one sees TYPE_ERROR from `f(n)`, and errors do not cascade, so it reports
 * nothing. Without this, f's callers would hold errors no message explains.
 */
void ck_fail_return(checker_t *k, fn_instance_t *inst) {
    inst->return_type = TYPE_ERROR;
    for (size_t i = 0; i < inst->diags.len; i++) {
        if (!array_push(k->c->arena, &inst->kept, inst->diags.items[i])) {
            ck_set_oom(k);
            return;
        }
    }
}

/*
 * One check of `inst`'s body: starts its tables and diagnostics over, binds
 * the parameters, walks the statements, and settles the return type.
 */
static void check_pass(checker_t *k, fn_instance_t *inst) {
    const fn_info_t *info = ck_inst_info(k, inst);
    fn_instance_t *outer = k->inst;
    k->inst = inst;
    /* A callee first checked from a caller's `^` clause has its own `.`. */
    type_id_t outer_result = k->result_type;
    size_t outer_effect_base = k->effect_base;
    size_t outer_effects_len = k->effects.len;
    effect_exit_array_t outer_task_ok = k->task_ok_exits;
    effect_exit_array_t outer_task_err = k->task_err_exits;
    spawned_handle_array_t outer_fn_spawned = k->fn_spawned;
    bool outer_fn_spawn_unk = k->fn_spawn_unknown;
    symbol_id_array_t outer_joined = k->joined_syms;
    uint32_t outer_branch_depth = k->branch_depth;
    size_t outer_loop_eff = k->loop_effect_depth;
    bool outer_in_spawn_call = k->in_spawn_call;
    type_id_array_t outer_arms = k->arm_shapes;
    k->arm_shapes = (type_id_array_t){0};
    k->result_type = TYPE_NONE;
    k->effect_base = k->effects.len;
    k->task_ok_exits = (effect_exit_array_t){0};
    k->task_err_exits = (effect_exit_array_t){0};
    k->fn_spawned = (spawned_handle_array_t){0};
    k->fn_spawn_unknown = false;
    k->joined_syms = (symbol_id_array_t){0};
    k->branch_depth = 0;
    k->loop_effect_depth = k->effect_base;
    k->in_spawn_call = false;

    ck_fill_u32(inst->types, inst->count, TYPE_NONE);
    ck_fill_u32(inst->targets, inst->count, INSTANCE_NONE);
    inst->convs.len = 0;
    memset(inst->node_flags, 0, inst->count);
    if (inst->join_err_types != nullptr) {
        ck_fill_u32(inst->join_err_types, inst->count, TYPE_NONE);
    }
    ck_fill_u32(inst->slot_types, inst->nslots, TYPE_NONE);
    for (uint32_t i = 0; inst->empty_lists != nullptr && i < inst->nslots; i++) {
        inst->empty_lists[i].state = EMPTY_LIST_NONE;
    }
    inst->diags.len = 0;
    inst->saw_unknown = false;
    inst->returned_unknown = false;
    inst->returned_error = false;
    inst->returned_literal = false;
    inst->returned_err_unknown = false;
    inst->returned_err_literal = false;
    inst->has_unjoined_err_children = false;
    if (inst->has_err_return && !ck_is_main(inst) && !info->is_task) {
        if (!info->has_val_return && inst->ok_type == TYPE_UNKNOWN) {
            inst->ok_type = TYPE_UNIT;
        }
    }

    const resolve_t *names = &k->c->names;
    if (ck_is_main(inst)) {
        /* The file's statements, like a block's: see ck_check_stmts(). */
        ck_check_stmts(k, 0);
    } else {
        uint32_t param_base = 0;
        if (info->is_method && inst->key.nargs > 0) {
            type_id_t rty = ck_unwrap_pending(k, inst->key.args[0]);
            if (ck_type_has_pending(&k->c->types, rty)) {
                ck_saw_unknown(k);
            }
            if (info->recv_sym != SYMBOL_NONE) {
                const symbol_t *rsym = &names->symbols.items[info->recv_sym];
                inst->slot_types[rsym->slot.index] = rty;
            }
            param_base = 1;
        }
        node_list_t params = ast_kids(k->c->ast, info->node);
        for (uint32_t i = 0; i < params.len && param_base + i < inst->key.nargs; i++) {
            type_id_t pty = ck_unwrap_pending(k, inst->key.args[param_base + i]);
            if (ck_type_has_pending(&k->c->types, pty)) {
                ck_saw_unknown(k);
            }
            type_id_t slot_ty = pty;
            symbol_id_t symbol = names->symbol_of[params.items[i]];
            if (symbol != SYMBOL_NONE && names->symbols.items[symbol].decl == params.items[i]) {
                uint32_t slot = names->symbols.items[symbol].slot.index;
                type_id_t shint = (inst->slot_hints != nullptr && slot < inst->nslots)
                                      ? ck_unwrap_pending(k, inst->slot_hints[slot])
                                      : TYPE_NONE;
                if (shint != TYPE_NONE && shint != pty) {
                    if ((type_is_closure(&k->c->types, shint) &&
                         (type_fn_node(&k->c->types, pty) != NODE_NONE ||
                          type_is_fn_pending(&k->c->types, pty))) ||
                        (type_is_tuple(&k->c->types, shint) && type_is_tuple(&k->c->types, pty))) {
                        type_id_t coerced =
                            ck_keep_fns(k, params.items[i], pty, shint);
                        if (coerced == shint) {
                            slot_ty = shint;
                        }
                    } else if (type_is_union(&k->c->types, shint)) {
                        type_id_t sunified = ck_unify_shape_types(k, params.items[i], shint, pty);
                        if (sunified == shint) {
                            slot_ty = shint;
                        }
                    }
                }
                if (names->symbols.items[symbol].boxed) {
                    slot_ty = ck_keep_fns(k, params.items[i], slot_ty, TYPE_NONE);
                }
                inst->slot_types[slot] = slot_ty;
            }
            ck_set_type(k, params.items[i], slot_ty);
        }
        for (uint32_t i = 0; i < info->captures.len && i < inst->key.ncaps; i++) {
            type_id_t cty = ck_unwrap_pending(k, inst->key.cap_types[i]);
            if (names->symbols.items[info->captures.items[i].local_sym].boxed &&
                type_is_list(&k->c->types, cty)) {
                cty = type_list_elem(&k->c->types, cty);
            }
            if (ck_type_has_pending(&k->c->types, cty)) {
                ck_saw_unknown(k);
            }
            inst->slot_types[info->captures.items[i].slot_index] = cty;
        }
        if (ck_is_invariant(k, info->node)) {
            ck_check_shape_invariant(k, info->node);
            inst->return_type = TYPE_BOOL;
            k->effects.len = outer_effects_len;
            k->effect_base = outer_effect_base;
            k->task_ok_exits = outer_task_ok;
            k->task_err_exits = outer_task_err;
            k->fn_spawned = outer_fn_spawned;
            k->fn_spawn_unknown = outer_fn_spawn_unk;
            k->joined_syms = outer_joined;
            k->branch_depth = outer_branch_depth;
            k->loop_effect_depth = outer_loop_eff;
            k->in_spawn_call = outer_in_spawn_call;
            k->arm_shapes = outer_arms;
            k->result_type = outer_result;
            k->inst = outer;
            return;
        }
        if (!info->is_task) {
            ck_check_preconditions(k);
        }
        ck_check_block(k, info->body);
    }

    if (info->is_task) {
        if (info->falls_off) {
            ck_task_add_exit(k, info->node, NODE_NONE, TYPE_UNIT, false);
        }
        if (k->fn_spawn_unknown) {
            inst->returned_err_unknown = true;
            ck_saw_unknown(k);
        } else {
            for (size_t si = 0; si < k->fn_spawned.len; si++) {
                if (!k->fn_spawned.items[si].joined &&
                    k->fn_spawned.items[si].err_ty != TYPE_NEVER) {
                    inst->has_unjoined_err_children = true;
                    break;
                }
            }
            if (inst->has_unjoined_err_children) {
                ck_task_add_exit(k, info->node, NODE_NONE, TYPE_STR, true);
            }
        }
        if (inst->returned_error) {
            ck_fail_return(k, inst);
            inst->ok_type = TYPE_ERROR;
            inst->err_type = TYPE_ERROR;
        } else if (inst->returned_unknown || inst->returned_err_unknown) {
            ck_saw_unknown(k);
        } else {
            bool saw_pending = false;
            type_id_t ok_ty = ck_join_exit_types(k, &k->task_ok_exits, &saw_pending);
            type_id_t err_ty = ck_join_exit_types(k, &k->task_err_exits, &saw_pending);
            if (ok_ty == TYPE_ERROR || err_ty == TYPE_ERROR) {
                ck_fail_return(k, inst);
                inst->ok_type = TYPE_ERROR;
                inst->err_type = TYPE_ERROR;
            } else if (saw_pending) {
                ck_saw_unknown(k);
            } else {
                if (ok_ty == TYPE_NONE) {
                    ok_ty = TYPE_NEVER;
                }
                if (err_ty == TYPE_NONE) {
                    err_ty = TYPE_NEVER;
                }
                inst->ok_type = ok_ty;
                inst->err_type = err_ty;
                inst->has_err_return = err_ty != TYPE_NEVER;
                if (err_ty == TYPE_NEVER) {
                    inst->return_type = ok_ty;
                } else if (ok_ty == TYPE_NEVER) {
                    inst->return_type = err_ty;
                } else {
                    type_id_t rty = type_result(&k->c->types, ok_ty, err_ty);
                    if (rty == TYPE_NONE) {
                        ck_set_oom(k);
                        ck_fail_return(k, inst);
                    } else {
                        inst->return_type = rty;
                    }
                }
                if (ck_type_has_pending(&k->c->types, inst->return_type)) {
                    ck_saw_unknown(k);
                }
            }
        }
    } else if (inst->has_err_return && !ck_is_main(inst)) {
        if (!info->has_val_return && inst->ok_type == TYPE_UNKNOWN) {
            inst->ok_type = TYPE_UNIT;
        }
        if (inst->ok_type == TYPE_UNKNOWN && !inst->returned_unknown && inst->returned_literal) {
            inst->ok_type = TYPE_I64;
        }
        if (inst->err_type == TYPE_UNKNOWN && !inst->returned_err_unknown &&
            inst->returned_err_literal) {
            inst->err_type = TYPE_I64;
        }
        if (inst->ok_type == TYPE_ERROR || inst->err_type == TYPE_ERROR || inst->returned_error) {
            ck_fail_return(k, inst);
        } else if (inst->ok_type != TYPE_UNKNOWN && inst->err_type != TYPE_UNKNOWN) {
            inst->ok_type = ck_unwrap_pending(k, inst->ok_type);
            inst->err_type = ck_unwrap_pending(k, inst->err_type);
            if (inst->ok_type == TYPE_ERROR || inst->err_type == TYPE_ERROR) {
                ck_fail_return(k, inst);
            } else {
                type_id_t ok_final = inst->ok_type;
                if (inst->is_option && ok_final != TYPE_UNIT) {
                    ok_final = type_option(&k->c->types, ok_final);
                    if (ok_final == TYPE_NONE) {
                        ck_set_oom(k);
                        ck_fail_return(k, inst);
                        ok_final = TYPE_ERROR;
                    }
                }
                if (ok_final != TYPE_ERROR) {
                    type_id_t rty = type_result(&k->c->types, ok_final, inst->err_type);
                    if (rty == TYPE_NONE) {
                        ck_set_oom(k);
                        ck_fail_return(k, inst);
                    } else {
                        inst->return_type = rty;
                        if (ck_type_has_pending(&k->c->types, rty)) {
                            ck_saw_unknown(k);
                        }
                    }
                }
            }
        } else {
            ck_saw_unknown(k);
        }
    } else if (inst->is_option && !ck_is_main(inst)) {
        if (!info->has_val_return && inst->ok_type == TYPE_UNKNOWN) {
            inst->ok_type = TYPE_UNIT; /* a `none` ends it, as a bare `^` does */
        }
        if (inst->ok_type == TYPE_UNKNOWN && !inst->returned_unknown && inst->returned_literal) {
            inst->ok_type = TYPE_I64;
        }
        if (inst->ok_type == TYPE_ERROR || inst->returned_error) {
            ck_fail_return(k, inst);
        } else if (inst->ok_type != TYPE_UNKNOWN) {
            inst->ok_type = ck_unwrap_pending(k, inst->ok_type);
            if (inst->ok_type == TYPE_ERROR) {
                ck_fail_return(k, inst);
            } else if (inst->ok_type == TYPE_UNIT) {
                inst->return_type = TYPE_UNIT;
            } else {
                type_id_t oty = type_option(&k->c->types, inst->ok_type);
                if (oty == TYPE_NONE) {
                    ck_set_oom(k);
                    ck_fail_return(k, inst);
                } else {
                    inst->return_type = oty;
                    if (ck_type_has_pending(&k->c->types, oty)) {
                        ck_saw_unknown(k);
                    }
                }
            }
        } else {
            ck_saw_unknown(k);
        }
    } else if (inst->return_type == TYPE_UNKNOWN && !inst->returned_unknown) {
        /*
         * Every `^` was checked and none gave a type: only untagged integer
         * literals did, and they default to i64 (check_literal_return()); or
         * one was already diagnosed (do not also call it uninferable); or
         * a plain method with no `^` falls off and returns its receiver `.`;
         * or there is no `^` with a value and the body returns unit. While some
         * `^` is still unknown nothing is decided here: a later check may
         * give it a type, and resolve_unknown_returns() decides for the rest.
         */
        if (inst->returned_literal) {
            inst->return_type = TYPE_I64;
        } else if (inst->returned_error) {
            ck_fail_return(k, inst);
        } else if (info->is_method && inst->key.nargs > 0) {
            inst->return_type = ck_unwrap_pending(k, inst->key.args[0]);
        } else {
            inst->return_type = TYPE_UNIT;
        }
    } else if (inst->return_type != TYPE_UNKNOWN && inst->return_type != TYPE_ERROR) {
        inst->return_type = ck_unwrap_pending(k, inst->return_type);
        if (ck_type_has_pending(&k->c->types, inst->return_type)) {
            ck_saw_unknown(k);
        }
    }
    /*
     * A body that returns values and can also reach its end, where it
     * returns none, is option-shaped: the resolve pass reports it, and its
     * instances get TYPE_ERROR from the start (fn_info_t.return_unsupported),
     * so there is nothing left to report here.
     */
    if (!info->is_task) {
        /* Record unjoined fallible task error types spawned outside join blocks. */
        type_id_array_t next_spawned = {0};
        for (size_t si = 0; si < k->fn_spawned.len; si++) {
            const spawned_handle_t *sh = &k->fn_spawned.items[si];
            if (sh->joined || sh->err_ty == TYPE_NEVER || sh->err_ty == TYPE_ERROR ||
                sh->err_ty == TYPE_UNKNOWN) {
                continue;
            }
            bool dup = false;
            for (size_t di = 0; di < next_spawned.len; di++) {
                if (next_spawned.items[di] == sh->err_ty) {
                    dup = true;
                    break;
                }
            }
            if (!dup && !array_push(k->c->arena, &next_spawned, sh->err_ty)) {
                ck_set_oom(k);
            }
        }
        bool spawned_changed = (inst->spawned_unknown != k->fn_spawn_unknown) ||
                               (inst->spawned_err_types.len != next_spawned.len);
        if (!spawned_changed) {
            for (size_t si = 0; si < next_spawned.len; si++) {
                if (inst->spawned_err_types.items[si] != next_spawned.items[si]) {
                    spawned_changed = true;
                    break;
                }
            }
        }
        if (spawned_changed) {
            inst->spawned_err_types = next_spawned;
            inst->spawned_unknown = k->fn_spawn_unknown;
            k->field_progress = true;
            ck_sync_closure_spawns(k);
        }
    }
    if (!ck_is_main(inst) && !info->is_task) {
        /* Once the body has said what is returned. */
        ck_check_postconditions(k);
    }
    k->effects.len = outer_effects_len;
    k->effect_base = outer_effect_base;
    k->task_ok_exits = outer_task_ok;
    k->task_err_exits = outer_task_err;
    k->fn_spawned = outer_fn_spawned;
    k->fn_spawn_unknown = outer_fn_spawn_unk;
    k->joined_syms = outer_joined;
    k->branch_depth = outer_branch_depth;
    k->loop_effect_depth = outer_loop_eff;
    k->in_spawn_call = outer_in_spawn_call;
    k->arm_shapes = outer_arms;
    k->result_type = outer_result;
    k->inst = outer;
}

/*
 * Checks `inst`. If the first pass discovered error propagation through an
 * unbound effect block, or saw TYPE_UNKNOWN and still resolved `return_type`,
 * re-run at once so `^` returns and recursive calls see the resolved shape.
 */
void ck_run_passes(checker_t *k, fn_instance_t *inst) {
    type_id_t before = inst->return_type;
    bool before_err = inst->has_err_return;
    inst->state = INST_CHECKING;
    check_pass(k, inst);
    if (before_err != inst->has_err_return && !k->c->oom) {
        before = inst->return_type;
        check_pass(k, inst);
    }
    if (inst->saw_unknown && before != inst->return_type && inst->return_type != TYPE_UNKNOWN &&
        !k->c->oom) {
        check_pass(k, inst);
    }
    inst->state = INST_DONE;
    inst->checked = true;
}


/* Checks a new instance, counting the nested specialization as depth. */
void ck_check_new_instance(checker_t *k, fn_instance_t *inst, node_id_t at) {
    if (!ck_enter(k, at)) {
        inst->return_type = TYPE_ERROR;
        inst->state = INST_DONE;
        return;
    }
    ck_run_passes(k, inst);
    ck_leave(k);
}

/* Builds the bytes of `key` into k->key. Returns false on OOM. */
bool ck_build_key(checker_t *k, const inst_key_t *key, str_t *out) {
    size_t len = (size_t)key->nargs + key->ncaps + 2;
    k->key.len = 0;
    if (!array_reserve(k->c->arena, &k->key, len)) {
        return false;
    }
    k->key.items[0] = key->fn.node;
    k->key.items[1] = key->ret;
    for (uint32_t i = 0; i < key->nargs; i++) {
        k->key.items[2 + i] = key->args[i];
    }
    for (uint32_t i = 0; i < key->ncaps; i++) {
        k->key.items[2 + key->nargs + i] = key->cap_types[i];
    }
    k->key.len = len;
    *out = (str_t){.ptr = (const char *)k->key.items, .len = k->key.len * sizeof(uint32_t)};
    return true;
}


/* Creates and registers the instance for `key`, whose bytes are `text`, unchecked. NULL on OOM. */
fn_instance_t *ck_new_instance(checker_t *k, const inst_key_t *key, str_t text) {
    check_t *c = k->c;
    node_id_t fn = key->fn.node;
    uint32_t nargs = key->nargs;
    uint32_t ncaps = key->ncaps;
    uint32_t info_index = c->names.fn_index[fn];
    const fn_info_t *info = &c->names.fns.items[info_index];
    fn_instance_t *inst = arena_new(c->arena, fn_instance_t);
    uint32_t *copy = ck_alloc_u32(c->arena, nargs);
    uint32_t *cap_copy = ncaps > 0 ? ck_alloc_u32(c->arena, ncaps) : nullptr;
    if (inst == nullptr || copy == nullptr || (ncaps > 0 && cap_copy == nullptr) ||
        c->instances.len >= (size_t)INSTANCE_NONE) {
        ck_set_oom(k);
        return nullptr;
    }
    for (uint32_t i = 0; i < nargs; i++) {
        copy[i] = key->args[i];
    }
    for (uint32_t i = 0; i < ncaps; i++) {
        cap_copy[i] = key->cap_types[i];
    }
    *inst = (fn_instance_t){
        .id = (instance_id_t)c->instances.len,
        .key = {.fn = {.node = fn},
                .args = copy,
                .nargs = nargs,
                .cap_types = cap_copy,
                .ncaps = ncaps,
                .ret = key->ret},
        .fn_info = info_index,
        /* ck_specialize() fills in the call; `<main>` has none. */
        .caller = INSTANCE_NONE,
        .outer = INSTANCE_NONE,
        .state = INST_CHECKING,
        /* See fn_info_t.return_unsupported: the resolve pass reported why. */
        .return_type = info->return_unsupported ? TYPE_ERROR
                       : ck_is_invariant(k, fn) ? TYPE_BOOL
                                                : TYPE_UNKNOWN,
        .has_err_return = info->has_err_return,
        .is_option = info->is_option,
        .ok_type = TYPE_UNKNOWN,
        .err_type = TYPE_UNKNOWN,
        .lo = info->lo,
        .count = info->hi - info->lo + 1,
        .nslots = info->nslots,
    };
    inst->types = ck_alloc_u32(c->arena, inst->count);
    inst->targets = ck_alloc_u32(c->arena, inst->count);
    inst->node_flags = arena_alloc_zeroed(c->arena, inst->count);
    inst->slot_types = ck_alloc_u32(c->arena, inst->nslots);
    if (inst->types == nullptr || inst->targets == nullptr || inst->node_flags == nullptr ||
        inst->slot_types == nullptr || !array_push(c->arena, &c->instances, inst) ||
        !map_put(&c->index, text, inst)) {
        ck_set_oom(k);
        return nullptr;
    }
    /* Filled again by every check_pass(); filled here so they are never unset. */
    ck_fill_u32(inst->types, inst->count, TYPE_NONE);
    ck_fill_u32(inst->targets, inst->count, INSTANCE_NONE);
    memset(inst->node_flags, 0, inst->count);
    ck_fill_u32(inst->slot_types, inst->nslots, TYPE_NONE);
    return inst;
}

/*
 * Returns the instance for `want`, creating and checking it on
 * first use. A call that finds an instance still being checked gets it as
 * it is, return type TYPE_UNKNOWN included. NULL on OOM, or when `fn` is of
 * `std/list` and the arguments do not fit it, which has been reported.
 */
static fn_instance_t *find_or_make(checker_t *k, node_id_t at, const inst_key_t *want) {
    bool fits = ck_check_std_call(k, at, want->fn.node, want->args, want->nargs);
    str_t key = {0};
    if (!ck_build_key(k, want, &key)) {
        ck_set_oom(k);
        return nullptr;
    }
    void *found = nullptr;
    bool exists = map_lookup(&k->c->index, key, &found);
    if (!fits) {
        /*
         * An instance may be there from before the type of a function argument
         * was known. The call has the message, so its body reports nothing.
         */
        fn_instance_t *early = exists ? found : nullptr;
        if (early != nullptr) {
            early->diags.len = 0;
            early->kept.len = 0;
            early->return_type = TYPE_ERROR;
            early->saw_unknown = false;
        }
        return nullptr;
    }
    if (exists) {
        return found;
    }
    if (k->c->instances.len >= CHECK_MAX_INSTANCES) {
        if (!k->limit_reported) {
            REPORT_PERSIST(k, k->inst, at,
                           "too many specializations to check (more than %" PRIu32 ")",
                           CHECK_MAX_INSTANCES);
            k->limit_reported = true;
        }
        return nullptr;
    }
    fn_instance_t *inst = ck_new_instance(k, want, key);
    if (inst != nullptr) {
        /* The call chain for notes; see "Notes" in types/check.h. */
        const fn_instance_t *caller = k->inst;
        inst->called_at = k->in_hole ? k->hole_at : at;
        inst->caller = caller->id;
        inst->chain = caller->chain + 1;
        inst->outer = ck_is_main(caller) ? inst->id : caller->outer;

        const ast_t *saved_ast = k->c->ast;
        symbol_id_t *saved_sym = k->c->names.symbol_of;
        shape_id_t *saved_shape = k->c->names.shape_of;
        uint32_t *saved_mem = k->c->names.member_of;
        uint32_t *saved_scope = k->c->names.scope_of;
        interp_info_t **saved_interp = k->c->names.interp_of;
        uint32_t *saved_flags = k->c->names.flags;
        bool saved_in_hole = k->in_hole;
        if (saved_in_hole) {
            k->c->ast = k->main_ast;
            k->c->names.symbol_of = k->main_symbol_of;
            k->c->names.shape_of = k->main_shape_of;
            k->c->names.member_of = k->main_member_of;
            k->c->names.scope_of = k->main_scope_of;
            k->c->names.interp_of = k->main_interp_of;
            k->c->names.flags = k->main_flags;
            k->in_hole = false;
        }

        ck_check_new_instance(k, inst, at);

        if (saved_in_hole) {
            k->c->ast = saved_ast;
            k->c->names.symbol_of = saved_sym;
            k->c->names.shape_of = saved_shape;
            k->c->names.member_of = saved_mem;
            k->c->names.scope_of = saved_scope;
            k->c->names.interp_of = saved_interp;
            k->c->names.flags = saved_flags;
            k->in_hole = true;
        }
    }
    return inst;
}

fn_instance_t *ck_specialize_caps(checker_t *k, node_id_t at, node_id_t fn,
                                  const type_id_t *args, uint32_t nargs,
                                  const type_id_t *cap_types, uint32_t ncaps) {
    inst_key_t want = {.fn = {.node = fn}, .args = args, .nargs = nargs, .cap_types = cap_types,
                       .ncaps = ncaps};
    return find_or_make(k, at, &want);
}

fn_instance_t *ck_specialize(checker_t *k, node_id_t at, type_id_t fn_type, const type_id_t *args,
                             uint32_t nargs) {
    fn_sig_t sig = type_fn_sig(&k->c->types, fn_type);
    return ck_specialize_caps(k, at, sig.node, args, nargs, sig.caps, sig.ncaps);
}

fn_instance_t *ck_specialize_kept(checker_t *k, node_id_t at, type_id_t fn_type,
                                  type_id_t closure) {
    const closure_sig_t *cs = type_closure_sig(&k->c->types, closure);
    fn_sig_t sig = type_fn_sig(&k->c->types, fn_type);
    inst_key_t want = {.fn = {.node = sig.node}, .args = cs->params, .nargs = cs->nparams,
                       .cap_types = sig.caps, .ncaps = sig.ncaps};
    for (size_t i = 0; i < k->for_c.len; i++) {
        want.ret = k->for_c.items[i] == closure && cs->ret != TYPE_UNIT ? cs->ret : want.ret;
    }
    return find_or_make(k, at, &want);
}

/* Ensures k->scratch is allocated (used for constant and field-default checks). */
bool ck_ensure_scratch(checker_t *k) {
    check_t *c = k->c;
    if (k->scratch != nullptr) {
        return true;
    }
    fn_instance_t *scratch = arena_new(c->arena, fn_instance_t);
    if (scratch == nullptr) {
        ck_set_oom(k);
        return false;
    }
    *scratch = *k->main;
    scratch->types = ck_alloc_u32(c->arena, scratch->count);
    scratch->targets = ck_alloc_u32(c->arena, scratch->count);
    scratch->node_flags = arena_alloc_zeroed(c->arena, scratch->count);
    scratch->slot_types = ck_alloc_u32(c->arena, scratch->nslots);
    scratch->diags = (diag_array_t){0};
    scratch->kept = (diag_array_t){0};
    if (scratch->types == nullptr || scratch->targets == nullptr ||
        scratch->node_flags == nullptr || scratch->slot_types == nullptr) {
        ck_set_oom(k);
        return false;
    }
    ck_fill_u32(scratch->slot_types, scratch->nslots, TYPE_NONE);
    k->scratch = scratch;
    return true;
}

