/*
 * ir/tasks/begin.c - What the search for changes by tasks has to know about a program: which
 * types have lists and maps in them, and which functions can run (see ir/tasks/internal.h).
 */

#include "ir/tasks/internal.h"

/* ---- Types ---- */

static bool is_box(const type_t *type) {
    return type->kind == TYPE_KIND_LIST || type->kind == TYPE_KIND_MAP ||
           type->kind == TYPE_KIND_TASK || type->kind == TYPE_KIND_CLOSURE;
}

type_id_t tasks_part_of(const ir_module_t *mod, type_id_t id, uint32_t i) {
    const type_table_t *types = mod->types;
    const type_t *type = type_get(types, id);
    switch (type->kind) {
    case TYPE_KIND_LIST:
        return i == 0 ? type->elem_type : TYPE_NONE;
    case TYPE_KIND_MAP: {
        const map_sig_t *sig = type_map_sig(types, id);
        return sig == nullptr || i > 1 ? TYPE_NONE : i == 0 ? sig->key : sig->val;
    }
    case TYPE_KIND_TASK: {
        const task_sig_t *sig = type_task_sig(types, id);
        return sig == nullptr || i > 1 ? TYPE_NONE : i == 0 ? sig->ok : sig->err;
    }
    case TYPE_KIND_TUPLE: {
        const tuple_sig_t *sig = type_tuple_sig(types, id);
        return sig == nullptr || i >= sig->nelems ? TYPE_NONE : sig->elems[i];
    }
    case TYPE_KIND_FN: {
        fn_sig_t sig = type_fn_sig(types, id);
        return i < sig.ncaps ? sig.caps[i] : TYPE_NONE;
    }
    case TYPE_KIND_SHAPE:
        return type->shape_id < mod->shapes->len && i < mod->shapes->items[type->shape_id].nfields
                   ? ir_field_type(mod, type->shape_id, i)
                   : TYPE_NONE;
    default:
        return i < type_sum_variant_count(types, id) ? type_sum_variant_type(types, id, i)
                                                     : TYPE_NONE;
    }
}

/* Gives the types of boxes their numbers, and finds which ones are in what type. */
static bool find_boxes(tasks_t *t) {
    const type_table_t *types = t->mod->types;
    size_t n = types->types.len;
    t->box_of = arena_alloc(t->arena, (n + 1) * sizeof *t->box_of);
    if (t->box_of == nullptr) {
        return false;
    }
    for (type_id_t id = 0; id < n; id++) {
        t->box_of[id] = is_box(type_get(types, id)) ? t->nboxes++ : UINT32_MAX;
    }
    t->box_words = bitset_words(t->nboxes + 1);
    t->direct = bitset_alloc(t->arena, (n + 1) * t->box_words * 64);
    t->within = bitset_alloc(t->arena, (n + 1) * t->box_words * 64);
    if (t->direct == nullptr || t->within == nullptr) {
        return false;
    }
    for (type_id_t id = 0; id < n; id++) {
        if (t->box_of[id] == UINT32_MAX) {
            continue;
        }
        (void)bitset_set(direct_of(t, id), t->box_of[id]);
        if (type_get(types, id)->kind == TYPE_KIND_CLOSURE) {
            /* A kept function may have captured anything. */
            for (uint32_t box = 0; box < t->nboxes; box++) {
                (void)bitset_set(within_of(t, id), box);
            }
        }
    }
    /* Shapes and lists may contain each other. */
    for (bool changed = true; changed;) {
        changed = false;
        for (type_id_t id = 0; id < n; id++) {
            uint64_t *direct = t->box_of[id] == UINT32_MAX ? direct_of(t, id) : within_of(t, id);
            type_id_t part = TYPE_NONE;
            for (uint32_t i = 0; (part = tasks_part_of(t->mod, id, i)) != TYPE_NONE; i++) {
                if (part < n) {
                    changed |= bitset_or(direct, direct_of(t, part), t->box_words);
                    changed |= bitset_or(within_of(t, id), within_of(t, part), t->box_words);
                }
            }
        }
    }
    return true;
}

/* ---- The functions that can run ---- */

typedef struct visit_t {
    uint32_t fn;
    size_t inst;
} visit_t;

/* Puts what can run into `t->order`, so that a function comes after what it calls. */
static bool find_order(tasks_t *t) {
    size_t n = t->mod->fns.len;
    bool *seen = arena_alloc_zeroed(t->arena, n + 1);
    visit_t *open = arena_alloc(t->arena, (n + 1) * sizeof *open);
    t->order = arena_alloc(t->arena, (n + 1) * sizeof *t->order);
    if (seen == nullptr || open == nullptr || t->order == nullptr) {
        return false;
    }
    size_t nopen = 0;
    if (n > 0) {
        open[nopen++] = (visit_t){.fn = 0};
        seen[0] = true;
    }
    while (nopen > 0) {
        visit_t *at = &open[nopen - 1];
        const ir_fn_t *fn = &t->mod->fns.items[at->fn];
        uint32_t next = UINT32_MAX;
        while (at->inst < fn->insts.len && next == UINT32_MAX) {
            uint32_t target = ir_inst_target(&fn->insts.items[at->inst++]);
            if (target < n && !seen[target]) {
                next = target;
            }
        }
        if (next == UINT32_MAX) {
            t->order[t->norder++] = at->fn;
            nopen--;
        } else {
            seen[next] = true;
            open[nopen++] = (visit_t){.fn = next};
        }
    }
    return true;
}

/* Finds which functions are kept, and as what. */
static bool find_kept(tasks_t *t) {
    for (uint32_t i = 0; i < t->norder; i++) {
        const ir_fn_t *fn = &t->mod->fns.items[t->order[i]];
        for (size_t k = 0; k < fn->insts.len; k++) {
            const ir_inst_t *in = &fn->insts.items[k];
            if (in->op != IR_CONST_FN && in->op != IR_CLOSURE_NEW && in->op != IR_CLOSURE_AS) {
                continue;
            }
            kept_t one = {.type = in->type, .fn = ir_inst_target(in)};
            bool known = one.fn >= t->mod->fns.len || !type_is_closure(t->mod->types, one.type);
            for (size_t j = 0; j < t->kept.len && !known; j++) {
                known = t->kept.items[j].type == one.type && t->kept.items[j].fn == one.fn;
            }
            if (!known && !array_push(t->arena, &t->kept, one)) {
                return false;
            }
        }
    }
    return true;
}

bool tasks_begin(tasks_t *t, arena_t *arena, const ir_module_t *mod) {
    *t = (tasks_t){.arena = arena, .mod = mod};
    t->fns = arena_alloc_zeroed(arena, (mod->fns.len + 1) * sizeof *t->fns);
    if (t->fns == nullptr || !find_boxes(t) || !find_order(t) || !find_kept(t)) {
        return false;
    }
    for (size_t i = 0; i < mod->fns.len; i++) {
        size_t objs = 2 * (size_t)count_inputs(&mod->fns.items[i]);
        size_t bits = bitset_words(objs + 1) * 64;
        summary_t *s = &t->fns[i];
        s->ret = bitset_alloc(arena, bits);
        s->ret_in = bitset_alloc(arena, bits);
        s->new_in = bitset_alloc(arena, bits);
        s->stores = bitset_alloc(arena, (objs + 1) * bits);
        if (s->ret == nullptr || s->ret_in == nullptr || s->new_in == nullptr ||
            s->stores == nullptr) {
            return false;
        }
    }
    return true;
}

bool tasks_any(const ir_module_t *mod) {
    for (size_t f = 0; f < mod->fns.len; f++) {
        const ir_fn_t *fn = &mod->fns.items[f];
        for (size_t i = 0; i < fn->insts.len; i++) {
            if (fn->insts.items[i].op == IR_SPAWN || fn->insts.items[i].op == IR_SYNC) {
                return true;
            }
        }
    }
    return false;
}
