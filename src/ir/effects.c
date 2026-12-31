/*
 * ir/effects.c - What a call may do to lists that the caller has.
 */

#include "ir/effects.h"

/* A function that does something to lists of more types than this may do anything. */
static constexpr size_t MAX_TYPES = 32;

typedef array_t(type_id_t) type_set_t;
typedef array_t(uint32_t) fn_index_array_t;

struct ir_call_effects_t {
    bool any;            /* runs code that is not known here, or waits for some */
    type_set_t sets;     /* the types of the list elements that are replaced */
    type_set_t pushes;   /* and of those that are appended */
    fn_index_array_t to; /* the functions that are called */
};

static bool has_type(const type_set_t *set, type_id_t type) {
    for (size_t i = 0; i < set->len; i++) {
        if (set->items[i] == type) {
            return true;
        }
    }
    return false;
}

/* True if `in` runs or waits for code that is not known, or writes to who knows what. */
static bool may_do_anything(const ir_module_t *mod, const ir_inst_t *in) {
    switch (in->op) {
    case IR_CALL_INDIRECT:
    case IR_SPAWN:
    case IR_JOIN:
    case IR_JOIN_FRAME_ENTER:
    case IR_JOIN_FRAME_EXIT:
    case IR_SLEEP_MS:
    case IR_LIST_SORT:
    case IR_LIST_ORDER:
    case IR_PTR_STORE:
        return true;
    case IR_CCALL:
        return in->ccall.sets_lists || mod->calls_back;
    default:
        return false;
    }
}

/* Adds `type` to a set of `e`. Returns false when out of memory. */
static bool add_type(arena_t *arena, ir_call_effects_t *e, type_set_t *set, type_id_t type,
                     bool *changed) {
    if (e->any || has_type(set, type)) {
        return true;
    }
    *changed = true;
    if (set->len == MAX_TYPES) {
        e->any = true;
        return true;
    }
    return array_push(arena, set, type);
}

/* Adds what `from` does to `e`. Returns false when out of memory. */
static bool add_effects(arena_t *arena, ir_call_effects_t *e, const ir_call_effects_t *from,
                        bool *changed) {
    if (from->any && !e->any) {
        e->any = true;
        *changed = true;
    }
    for (size_t i = 0; i < from->sets.len; i++) {
        if (!add_type(arena, e, &e->sets, from->sets.items[i], changed)) {
            return false;
        }
    }
    for (size_t i = 0; i < from->pushes.len; i++) {
        if (!add_type(arena, e, &e->pushes, from->pushes.items[i], changed)) {
            return false;
        }
    }
    return true;
}

/* Finds what `fn` itself does, and what it calls. Returns false when out of memory. */
static bool find_own_effects(arena_t *arena, const ir_module_t *mod, const ir_fn_t *fn,
                             ir_call_effects_t *e) {
    bool changed = false;
    for (size_t i = 0; i < fn->insts.len && !e->any; i++) {
        const ir_inst_t *in = &fn->insts.items[i];
        bool ok = true;
        if (in->op == IR_LIST_SET) {
            ok = add_type(arena, e, &e->sets, in->aux_type, &changed);
        } else if (in->op == IR_LIST_PUSH) {
            ok = add_type(arena, e, &e->pushes, in->aux_type, &changed);
        } else if (in->op == IR_CALL && in->call.target < mod->fns.len) {
            ok = array_push(arena, &e->to, in->call.target);
        } else if (in->op == IR_CALL || may_do_anything(mod, in)) {
            e->any = true;
        }
        if (!ok) {
            return false;
        }
    }
    return true;
}

bool ir_find_call_effects(ir_module_t *mod) {
    size_t n = mod->fns.len;
    ir_call_effects_t *all = arena_alloc_zeroed(mod->arena, (n + 1) * sizeof *all);
    if (all == nullptr) {
        mod->oom = true;
        return false;
    }
    for (size_t f = 0; f < n; f++) {
        if (!find_own_effects(mod->arena, mod, &mod->fns.items[f], &all[f])) {
            mod->oom = true;
            return false;
        }
    }
    /* What is called adds to what calls it, until nothing new comes up. */
    for (bool changed = true; changed; ) {
        changed = false;
        for (size_t f = n; f-- > 0; ) {
            for (size_t c = 0; c < all[f].to.len && !all[f].any; c++) {
                if (!add_effects(mod->arena, &all[f], &all[all[f].to.items[c]], &changed)) {
                    mod->oom = true;
                    return false;
                }
            }
        }
    }
    mod->call_effects = all;
    return true;
}

/* What the call `in` does, or NULL if that is not known. */
static const ir_call_effects_t *effects_of(const ir_module_t *mod, const ir_inst_t *in) {
    if (mod->call_effects == nullptr || in->call.target >= mod->fns.len ||
        mod->call_effects[in->call.target].any) {
        return nullptr;
    }
    return &mod->call_effects[in->call.target];
}

bool ir_inst_may_set(const ir_module_t *mod, const ir_inst_t *in, type_id_t elem) {
    if (in->op == IR_CALL) {
        const ir_call_effects_t *e = effects_of(mod, in);
        return e == nullptr || has_type(&e->sets, elem);
    }
    return in->op == IR_LIST_SET || in->op == IR_ROWS_SET ? in->aux_type == elem
                                                          : may_do_anything(mod, in);
}

bool ir_inst_may_push(const ir_module_t *mod, const ir_inst_t *in, type_id_t elem) {
    if (in->op == IR_CALL) {
        const ir_call_effects_t *e = effects_of(mod, in);
        return e == nullptr || has_type(&e->pushes, elem);
    }
    return in->op == IR_LIST_PUSH ? in->aux_type == elem
           : in->op == IR_CCALL   ? mod->calls_back
                                  : may_do_anything(mod, in);
}
