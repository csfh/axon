/*
 * ir/tasks/flow.c - Follows lists and maps through a program (see ir/tasks/internal.h).
 *
 * Within a function it goes by the order of statements for variables that are set more than
 * once, as these often start with what a caller gave and go on with something new. For what is
 * within lists and maps it does not. Calls go by a summary of what is called, and these are
 * found by going over the functions until nothing new comes up.
 */

#include "ir/tasks/internal.h"

#include "cheader/cheader.h"

#include <string.h>

/* ---- Sets of objects ---- */

static objset_t *val_set(const flow_t *f, ir_val_t v) {
    return &f->vals[v];
}

static objset_t *inside_set(const flow_t *f, uint32_t obj) {
    return &f->inside[obj];
}

static objset_t *slot_set(const flow_t *f, ir_slot_id_t slot) {
    return f->state_of[slot] == UINT32_MAX ? &f->slots[slot] : &f->now[f->state_of[slot]];
}

static bool has_boxes(const flow_t *f, type_id_t type) {
    if (type >= f->t->mod->types->types.len) {
        return false;
    }
    const uint64_t *direct = direct_of(f->t, type);
    for (size_t i = 0; i < f->t->box_words; i++) {
        if (direct[i] != 0) {
            return true;
        }
    }
    return false;
}

/* True if a value of `type` may have `obj` itself. */
static bool fits(const flow_t *f, uint32_t obj, type_id_t type) {
    const uint64_t *direct = direct_of(f->t, type);
    const uint64_t *kinds = &f->kinds[obj * f->t->box_words];
    for (size_t i = 0; i < f->t->box_words; i++) {
        if ((direct[i] & kinds[i]) != 0) {
            return true;
        }
    }
    return false;
}

/* Where `obj` is in `set`, or should be. */
static uint32_t find(const objset_t *set, uint32_t obj) {
    uint32_t lo = 0;
    uint32_t hi = set->len;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (set->items[mid] < obj) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return lo;
}

/* Adds `obj` to `set`. Returns whether it is new there. */
static bool put(flow_t *f, objset_t *set, uint32_t obj) {
    uint32_t at = find(set, obj);
    if (at < set->len && set->items[at] == obj) {
        return false;
    }
    if (set->len == set->cap) {
        uint32_t cap = set->cap == 0 ? 2 : 2 * set->cap;
        uint32_t *items = arena_alloc(f->arena, cap * sizeof *items);
        if (items == nullptr) {
            f->oom = true;
            return false;
        }
        if (set->len > 0) {
            memcpy(items, set->items, set->len * sizeof *items);
        }
        set->items = items;
        set->cap = cap;
    }
    memmove(&set->items[at + 1], &set->items[at], (set->len - at) * sizeof *set->items);
    set->items[at] = obj;
    set->len++;
    return true;
}

/* Adds all of `src` to `dst`. Returns whether one is new there. */
static bool put_all(flow_t *f, objset_t *dst, const objset_t *src) {
    bool any = false;
    for (uint32_t i = 0; i < src->len && dst != src; i++) {
        any |= put(f, dst, src->items[i]);
    }
    return any;
}

/* Adds to `dst` what of `src` a value of `type` may have. Returns whether one is new there. */
static bool put_fitting(flow_t *f, objset_t *dst, const objset_t *src, type_id_t type) {
    bool any = false;
    for (uint32_t i = 0; i < src->len && dst != src; i++) {
        any |= fits(f, src->items[i], type) && put(f, dst, src->items[i]);
    }
    return any;
}

/* The same with what is right within the objects of `src`. */
static bool put_inner(flow_t *f, objset_t *dst, const objset_t *src, type_id_t type) {
    bool any = false;
    for (uint32_t i = 0; i < src->len; i++) {
        any |= put_fitting(f, dst, inside_set(f, src->items[i]), type);
    }
    return any;
}

void flow_reach(flow_t *f, const objset_t *src) {
    objset_t *all = &f->reached;
    /* This one is in the order of discovery, so `seen` says what is in it. */
    all->len = 0;
    memset(f->seen, 0, bitset_words(f->nobjs + 1) * sizeof *f->seen);
    for (uint32_t i = 0; i < src->len + all->len; i++) {
        const objset_t *in = inside_set(f, i < src->len ? src->items[i] : all->items[i - src->len]);
        for (uint32_t k = 0; k < in->len; k++) {
            if (bitset_set(f->seen, in->items[k])) {
                all->items[all->len++] = in->items[k];
            }
        }
    }
}

/* True if `a` and `b` are inputs from different sides of a turn, so that one only gets a copy of
 * the other. */
static bool are_apart(const flow_t *f, uint32_t a, uint32_t b) {
    if (!f->is_turn || a >= 2 * f->ninputs || b >= 2 * f->ninputs) {
        return false;
    }
    bool in = bitset_test(f->from_in, a / 2);
    bool out = bitset_test(f->from_out, a / 2);
    return in != out && bitset_test(f->from_in, b / 2) == out &&
           bitset_test(f->from_out, b / 2) == in;
}

/* Puts the objects of `what` into those of `boxes`. */
static void put_inside(flow_t *f, const objset_t *boxes, const objset_t *what) {
    for (uint32_t i = 0; i < boxes->len; i++) {
        uint32_t box = boxes->items[i];
        for (uint32_t k = 0; k < what->len; k++) {
            f->changed |= !are_apart(f, box, what->items[k]) &&
                          put(f, inside_set(f, box), what->items[k]);
        }
    }
}

/* The object `made` is new, and has `what` within it. */
static void build_with(flow_t *f, uint32_t made, const objset_t *what) {
    f->changed |= put_all(f, inside_set(f, made), what);
    if (f->built != nullptr) {
        (void)put_all(f, &f->built[made], what);
    }
}

/* ---- Calls ---- */

ir_val_t flow_input(const flow_t *f, const ir_inst_t *in, uint32_t callee, uint32_t i) {
    uint32_t start = 0;
    uint32_t count = 0;
    ir_val_t env = IR_VAL_NONE;
    switch (in->op) {
    case IR_CALL:
        start = in->call.arg_start;
        count = in->call.arg_count;
        env = in->call.env;
        break;
    case IR_CALL_INDIRECT:
        start = in->call_indirect.arg_start;
        count = in->call_indirect.arg_count;
        env = in->call_indirect.callee;
        break;
    case IR_C_FN:
        env = in->unop.operand;
        break;
    case IR_SPAWN:
        /* A task has no parameters: all it gets is captured. */
        start = in->spawn.arg_start;
        count = in->spawn.arg_count;
        return i < count ? f->fn->args.items[start + i] : IR_VAL_NONE;
    default:
        return IR_VAL_NONE;
    }
    if (i < f->t->mod->fns.items[callee].nparams) {
        return i < count ? f->fn->args.items[start + i] : IR_VAL_NONE;
    }
    return env;
}

const objset_t *flow_given(flow_t *f, const ir_inst_t *in, uint32_t callee, uint32_t obj) {
    const ir_fn_t *g = &f->t->mod->fns.items[callee];
    uint32_t i = obj / 2;
    f->given.len = 0;
    ir_val_t v = flow_input(f, in, callee, i);
    if (v >= f->fn->nvalues) {
        return &f->given;
    }
    /* What a function captured is in its value, or within that of a kept one. */
    type_id_t type = g->slots.items[input_slot(g, i)].type;
    (void)put_fitting(f, &f->given, val_set(f, v), type);
    if (i >= g->nparams && in->op != IR_SPAWN && f->t->box_of[f->types[v]] != UINT32_MAX) {
        (void)put_inner(f, &f->given, val_set(f, v), type);
    }
    if (obj % 2 == 0) {
        return &f->given;
    }
    flow_reach(f, &f->given);
    return &f->reached;
}

/* The numbers of the kinds that `obj` stands for become those of `type` and all within. */
static void set_kinds(flow_t *f, uint32_t obj, type_id_t type) {
    uint64_t *kinds = &f->kinds[obj * f->t->box_words];
    (void)bitset_or(kinds, direct_of(f->t, type), f->t->box_words);
    (void)bitset_or(kinds, within_of(f->t, type), f->t->box_words);
}

/* Notes that this function changes those of `boxes` that callers have. */
static bool note_change(flow_t *f, const objset_t *boxes, uint32_t box, uint32_t inst,
                        uint32_t callee, uint32_t next) {
    summary_t *s = &f->t->fns[f->fn->id];
    if (f->same != nullptr) {
        return true;
    }
    for (uint32_t b = 0; b < boxes->len; b++) {
        uint32_t o = boxes->items[b];
        if (o >= 2 * f->ninputs) {
            continue;
        }
        bool known = !flow_may_be(f, o, box);
        for (size_t i = 0; i < s->changes.len && !known; i++) {
            known = s->changes.items[i].obj == o && s->changes.items[i].box == box;
        }
        change_t change = {.obj = o, .box = box, .inst = inst, .callee = callee, .next = next};
        if (!known && !array_push(f->t->arena, &s->changes, change)) {
            return false;
        }
    }
    return true;
}

/* What the instruction `inst` does by calling or starting `callee`. */
static bool walk_call(flow_t *f, uint32_t inst, uint32_t callee) {
    const ir_inst_t *in = &f->fn->insts.items[inst];
    const summary_t *s = &f->t->fns[callee];
    uint32_t objs = 2 * count_inputs(&f->t->mod->fns.items[callee]);
    size_t words = bitset_words(objs + 1);
    uint32_t made = f->obj_of[inst];
    for (uint32_t dst = 0; dst < objs; dst++) {
        const uint64_t *stores = &s->stores[dst * words];
        bool any = bitset_test(s->new_in, dst);
        for (size_t i = 0; i < words && !any; i++) {
            any = stores[i] != 0;
        }
        if (!any) {
            continue;
        }
        f->here.len = 0;
        (void)put_all(f, &f->here, flow_given(f, in, callee, dst));
        for (uint32_t src = 0; src < objs; src++) {
            if (bitset_test(stores, src)) {
                put_inside(f, &f->here, flow_given(f, in, callee, src));
            }
        }
        if (made != UINT32_MAX && bitset_test(s->new_in, dst)) {
            for (uint32_t i = 0; i < f->here.len; i++) {
                f->changed |= put(f, inside_set(f, f->here.items[i]), made);
            }
        }
    }
    for (size_t i = 0; i < s->changes.len; i++) {
        const change_t *change = &s->changes.items[i];
        if (!note_change(f, flow_given(f, in, callee, change->obj), change->box, inst, callee,
                         (uint32_t)i)) {
            return false;
        }
    }
    if (made == UINT32_MAX) {
        return true;
    }
    if (in->op == IR_SPAWN) {
        /* What a task returns is its own, or a copy. */
        f->changed |= put(f, val_set(f, in->result), made);
        return true;
    }
    bool has_result = in->result < f->fn->nvalues && has_boxes(f, in->type);
    for (uint32_t src = 0; src < objs && has_result; src++) {
        if (bitset_test(s->ret, src)) {
            f->changed |=
                put_fitting(f, val_set(f, in->result), flow_given(f, in, callee, src), in->type);
        }
        if (bitset_test(s->ret_in, src)) {
            build_with(f, made, flow_given(f, in, callee, src));
        }
    }
    if (s->ret_new && has_result) {
        f->changed |= put(f, val_set(f, in->result), made);
    }
    return true;
}

/* A call of a kept function: of any that is kept as one of that type. */
static bool walk_call_of_kept(flow_t *f, uint32_t inst, type_id_t type) {
    for (size_t i = 0; i < f->t->kept.len; i++) {
        const kept_t *one = &f->t->kept.items[i];
        if (one->type == type && !walk_call(f, inst, one->fn)) {
            return false;
        }
    }
    return true;
}

/* ---- Instructions ---- */

/* The list or map `boxes` is changed by `inst`, where `what` goes in if it is a value. */
static bool walk_change(flow_t *f, uint32_t inst, ir_val_t boxes, ir_val_t what) {
    if (boxes >= f->fn->nvalues) {
        return true;
    }
    if (what < f->fn->nvalues) {
        put_inside(f, val_set(f, boxes), val_set(f, what));
    }
    /* A list or map is a box, so its type has a number. */
    uint32_t box = f->t->box_of[f->types[boxes]];
    return box == UINT32_MAX ||
           note_change(f, val_set(f, boxes), box, inst, UINT32_MAX, 0);
}

ir_val_t flow_c_list(const flow_t *f, const ir_inst_t *in, uint32_t i) {
    const ir_module_t *mod = f->t->mod;
    ir_val_t v = f->fn->args.items[in->ccall.arg_start + i];
    return in->ccall.sets_lists && v < f->fn->nvalues && type_is_list(mod->types, f->types[v]) &&
                   !c_is_const(mod->c, mod->c->fns.items[in->ccall.fn].params[i].type)
               ? v
               : IR_VAL_NONE;
}

static void set_slot(flow_t *f, ir_slot_id_t slot, ir_val_t v, bool all) {
    if (v >= f->fn->nvalues || !has_boxes(f, f->fn->slots.items[slot].type)) {
        return;
    }
    objset_t *has = slot_set(f, slot);
    if (f->state_of[slot] == UINT32_MAX) {
        f->changed |= put_all(f, has, val_set(f, v));
    } else if (all) {
        /* What `now` has only counts as something new at the start of a block (see go_to). */
        has->len = 0;
        (void)put_all(f, has, val_set(f, v));
    } else {
        (void)put_all(f, has, val_set(f, v));
    }
    if (f->fn->slots.items[slot].name.len > 0) {
        (void)put_all(f, &f->named, val_set(f, v));
    }
}

static void add_args(flow_t *f, objset_t *dst, uint32_t start, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        ir_val_t v = f->fn->args.items[start + i];
        if (v < f->fn->nvalues) {
            f->changed |= put_all(f, dst, val_set(f, v));
        }
    }
}

static void build_with_args(flow_t *f, uint32_t made, uint32_t start, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        ir_val_t v = f->fn->args.items[start + i];
        if (v < f->fn->nvalues) {
            build_with(f, made, val_set(f, v));
        }
    }
}

static bool walk_inst(flow_t *f, uint32_t inst) {
    const ir_inst_t *in = &f->fn->insts.items[inst];
    uint32_t made = f->obj_of[inst];
    objset_t *result = in->result < f->fn->nvalues && has_boxes(f, in->type)
                           ? val_set(f, in->result)
                           : nullptr;
    /* What only makes, reads or passes on values without boxes needs no look. */
    switch (in->op) {
    case IR_STORE_SLOT:
        set_slot(f, in->slot_op.slot, in->slot_op.val, true);
        return true;
    case IR_FIELD_SET:
        set_slot(f, in->field_set.slot, in->field_set.val, false);
        return true;
    case IR_LIST_SET:
        return walk_change(f, inst, in->list_set.list, in->list_set.val);
    case IR_LIST_PUSH:
        return walk_change(f, inst, in->binop.lhs, in->binop.rhs);
    case IR_LIST_SORT:
    case IR_LIST_ORDER:
    case IR_LIST_RESERVE:
        return walk_change(f, inst, in->binop.lhs, IR_VAL_NONE);
    case IR_CCALL:
        for (uint32_t i = 0; i < in->ccall.arg_count; i++) {
            if (!walk_change(f, inst, flow_c_list(f, in, i), IR_VAL_NONE)) {
                return false;
            }
        }
        return true;
    case IR_MAP_PUT:
        if (!walk_change(f, inst, in->map_op.map, in->map_op.key) ||
            !walk_change(f, inst, in->map_op.map, in->map_op.val)) {
            return false;
        }
        break;
    case IR_MAP_SEED:
    case IR_MAP_REMOVE:
        if (!walk_change(f, inst, in->map_op.map, IR_VAL_NONE)) {
            return false;
        }
        break;
    case IR_CALL:
        return in->call.target >= f->t->mod->fns.len || walk_call(f, inst, in->call.target);
    case IR_SPAWN:
        return in->spawn.target >= f->t->mod->fns.len || walk_call(f, inst, in->spawn.target);
    case IR_CALL_INDIRECT:
    case IR_C_FN:
        return walk_call_of_kept(f, inst, f->types[kept_callee(in)]);
    default:
        break;
    }
    if (result == nullptr) {
        return true;
    }
    if (made != UINT32_MAX) {
        f->changed |= put(f, result, made);
    }
    switch (in->op) {
    case IR_LOAD_SLOT:
        f->changed |= put_fitting(f, result, slot_set(f, in->slot_op.slot), in->type);
        break;
    case IR_FIELD_GET:
    case IR_TUPLE_GET:
        f->changed |= put_fitting(f, result, val_set(f, in->field_get.base), in->type);
        break;
    case IR_UNION_WRAP:
    case IR_UNION_UNWRAP:
        f->changed |= put_fitting(f, result, val_set(f, in->union_op.operand), in->type);
        break;
    case IR_STRUCT_INIT:
    case IR_TUPLE_INIT:
        add_args(f, result, in->struct_init.arg_start, in->struct_init.arg_count);
        break;
    case IR_LIST_NEW:
        build_with_args(f, made, in->list_new.arg_start, in->list_new.arg_count);
        break;
    case IR_CLOSURE_NEW:
        if (made != UINT32_MAX) {
            build_with_args(f, made, in->closure_new.arg_start, in->closure_new.arg_count);
        } else {
            add_args(f, result, in->closure_new.arg_start, in->closure_new.arg_count);
        }
        break;
    case IR_CLOSURE_AS:
        if (made != UINT32_MAX) {
            const objset_t *as = val_set(f, in->closure_as.val);
            build_with(f, made, as);
            for (uint32_t i = 0; i < as->len; i++) {
                build_with(f, made, inside_set(f, as->items[i]));
            }
        }
        break;
    case IR_LIST_GET:
        f->changed |= put_inner(f, result, val_set(f, in->binop.lhs), in->type);
        break;
    case IR_JOIN:
        f->changed |= put_inner(f, result, val_set(f, in->unop.operand), in->type);
        break;
    case IR_MAP_PUT:
    case IR_MAP_SEED:
        f->changed |= put_fitting(f, result, val_set(f, in->map_op.map), in->type);
        break;
    case IR_MAP_GET:
    case IR_MAP_REMOVE:
        f->changed |= put_inner(f, result, val_set(f, in->map_op.map), in->type);
        break;
    case IR_MAP_KEYS:
    case IR_MAP_VALUES:
    case IR_MAP_ENTRIES:
        for (uint32_t i = 0; i < val_set(f, in->map_op.map)->len; i++) {
            uint32_t map = val_set(f, in->map_op.map)->items[i];
            build_with(f, made, inside_set(f, map));
        }
        break;
    case IR_COPY:
        /* Only made for a sync value here, and that is only sometimes a copy. */
        f->changed |= put_fitting(f, result, val_set(f, in->unop.operand), in->type);
        break;
    case IR_MAP_NEW:
    case IR_CONST_FN:
    case IR_RTCALL:
    case IR_SYNC: /* nothing else has what is in a sync value */
    case IR_ALLOC:
        break;
    default:
        /* Who knows, as with the error of some task: any that fits. */
        for (uint32_t o = 0; o < f->nobjs; o++) {
            if (fits(f, o, in->type)) {
                f->changed |= put(f, result, o);
            }
        }
        break;
    }
    return true;
}

/* ---- A function ---- */

static bool any_has_boxes(const flow_t *f, uint32_t start, uint32_t count) {
    for (uint32_t i = 0; i < count; i++) {
        ir_val_t v = f->fn->args.items[start + i];
        if (v < f->fn->nvalues && has_boxes(f, f->types[v])) {
            return true;
        }
    }
    return false;
}

/* True if `in` may make boxes that others get, or call something that does. */
static bool makes_boxes(const flow_t *f, const ir_inst_t *in) {
    switch (in->op) {
    case IR_LIST_NEW:
    case IR_MAP_NEW:
    case IR_MAP_KEYS:
    case IR_MAP_VALUES:
    case IR_MAP_ENTRIES:
    case IR_RTCALL:
    case IR_SYNC:
    case IR_ALLOC:
        return has_boxes(f, in->type);
    case IR_CONST_FN:
    case IR_CLOSURE_NEW:
    case IR_CLOSURE_AS:
        return in->type < f->t->mod->types->types.len && f->t->box_of[in->type] != UINT32_MAX;
    case IR_CALL:
        return has_boxes(f, in->type) || (in->call.env < f->fn->nvalues) ||
               any_has_boxes(f, in->call.arg_start, in->call.arg_count);
    case IR_CALL_INDIRECT:
    case IR_SPAWN:
        return true;
    default:
        return false;
    }
}

/* Counts how often each slot is set, and gives a place in `states` to those set more often. */
static bool find_states(flow_t *f) {
    const ir_fn_t *fn = f->fn;
    uint32_t *times = arena_alloc_zeroed(f->arena, (fn->slots.len + 1) * sizeof *times);
    f->state_of = arena_alloc(f->arena, (fn->slots.len + 1) * sizeof *f->state_of);
    if (times == nullptr || f->state_of == nullptr) {
        return false;
    }
    for (uint32_t i = 0; i < f->ninputs; i++) {
        times[input_slot(fn, i)]++;
    }
    for (size_t i = 0; i < fn->insts.len; i++) {
        if (fn->insts.items[i].op == IR_STORE_SLOT) {
            times[fn->insts.items[i].slot_op.slot]++;
        }
    }
    for (size_t s = 0; s < fn->slots.len; s++) {
        bool many = times[s] > 1 && has_boxes(f, fn->slots.items[s].type);
        f->state_of[s] = many ? f->nstates++ : UINT32_MAX;
    }
    return true;
}

/* True if the object that `op` makes also stands for what is within it. */
static bool has_itself(const flow_t *f, ir_op_t op) {
    switch (op) {
    case IR_CALL:
    case IR_CALL_INDIRECT:
    case IR_SPAWN:
    case IR_RTCALL:
    case IR_SYNC:
        return true;
    case IR_CONST_FN:
    case IR_CLOSURE_NEW:
    case IR_CLOSURE_AS:
        return false;
    default:
        return f->is_turn;
    }
}

/* Gives each object its number, and says what kinds of boxes it stands for. */
static bool find_objects(flow_t *f) {
    const ir_fn_t *fn = f->fn;
    f->obj_of = arena_alloc(f->arena, (fn->insts.len + 1) * sizeof *f->obj_of);
    if (f->obj_of == nullptr) {
        return false;
    }
    f->nobjs = 2 * f->ninputs;
    for (size_t i = 0; i < fn->insts.len; i++) {
        f->obj_of[i] = makes_boxes(f, &fn->insts.items[i]) ? f->nobjs++ : UINT32_MAX;
    }
    size_t box_words = f->t->box_words;
    f->kinds = bitset_alloc(f->arena, ((size_t)f->nobjs + 1) * box_words * 64);
    if (f->kinds == nullptr) {
        return false;
    }
    for (uint32_t i = 0; i < f->ninputs; i++) {
        type_id_t type = fn->slots.items[input_slot(fn, i)].type;
        (void)bitset_or(&f->kinds[2 * i * box_words], direct_of(f->t, type), box_words);
        (void)bitset_or(&f->kinds[(2 * i + 1) * box_words], within_of(f->t, type), box_words);
    }
    for (size_t i = 0; i < fn->insts.len; i++) {
        const ir_inst_t *in = &fn->insts.items[i];
        uint32_t obj = f->obj_of[i];
        if (obj == UINT32_MAX) {
            continue;
        }
        if (in->op == IR_CALL || in->op == IR_CALL_INDIRECT) {
            /* It may also stand for what the callee makes and puts somewhere. */
            for (uint32_t box = 0; box < f->t->nboxes; box++) {
                (void)bitset_set(&f->kinds[obj * box_words], box);
            }
        } else if (has_itself(f, in->op)) {
            set_kinds(f, obj, in->type);
        } else {
            (void)bitset_or(&f->kinds[obj * box_words], direct_of(f->t, in->type), box_words);
        }
    }
    return true;
}

static bool find_types(flow_t *f) {
    f->types = arena_alloc_zeroed(f->arena, ((size_t)f->fn->nvalues + 1) * sizeof *f->types);
    for (size_t i = 0; i < f->fn->insts.len && f->types != nullptr; i++) {
        const ir_inst_t *in = &f->fn->insts.items[i];
        if (in->result < f->fn->nvalues && in->type < f->t->mod->types->types.len) {
            f->types[in->result] = in->type;
        }
    }
    return f->types != nullptr;
}

static objset_t *make_sets(flow_t *f, size_t n) {
    return arena_alloc_zeroed(f->arena, (n + 1) * sizeof(objset_t));
}

static bool make_all_sets(flow_t *f) {
    f->vals = make_sets(f, f->fn->nvalues);
    f->inside = make_sets(f, f->nobjs);
    f->built = f->is_turn ? make_sets(f, f->nobjs) : nullptr;
    f->slots = make_sets(f, f->fn->slots.len);
    f->states = make_sets(f, f->fn->blocks.len * f->nstates);
    f->now = make_sets(f, f->nstates);
    f->seen = bitset_alloc(f->arena, (size_t)f->nobjs + 1);
    f->shared = bitset_alloc(f->arena, (size_t)f->nobjs + 1);
    f->reached.items = arena_alloc(f->arena, ((size_t)f->nobjs + 1) * sizeof *f->reached.items);
    return f->vals != nullptr && f->inside != nullptr && (f->built != nullptr || !f->is_turn) &&
           f->slots != nullptr && f->states != nullptr && f->now != nullptr &&
           f->seen != nullptr && f->shared != nullptr && f->reached.items != nullptr;
}

/* What the inputs have at the start. */
static void set_inputs(flow_t *f) {
    for (uint32_t i = 0; i < f->ninputs; i++) {
        ir_slot_id_t slot = input_slot(f->fn, i);
        if (!has_boxes(f, f->fn->slots.items[slot].type)) {
            continue;
        }
        uint32_t state = f->state_of[slot];
        (void)put(f, state == UINT32_MAX ? &f->slots[slot] : &f->states[state], 2 * i);
        (void)put(f, inside_set(f, 2 * i), 2 * i + 1);
        (void)put(f, inside_set(f, 2 * i + 1), 2 * i + 1);
    }
    /* Where one is that may be the same as another, that is too. */
    uint32_t inputs = 2 * f->ninputs;
    for (uint32_t obj = 0; obj < inputs && f->same != nullptr; obj++) {
        const uint64_t *same = &f->same[obj * bitset_words((size_t)inputs + 1)];
        uint32_t state = f->state_of[input_slot(f->fn, obj / 2)];
        for (uint32_t o = 0; o < inputs; o++) {
            if (!bitset_test(same, o)) {
                continue;
            }
            if (obj % 2 == 0) {
                (void)put(f, state == UINT32_MAX ? &f->slots[input_slot(f->fn, obj / 2)]
                                                 : &f->states[state], o);
            } else {
                (void)put(f, inside_set(f, obj - 1), o);
                (void)put(f, inside_set(f, obj), o);
            }
        }
    }
    /* What a call made may be within something else that it made. */
    for (size_t i = 0; i < f->fn->insts.len; i++) {
        uint32_t obj = f->obj_of[i];
        if (obj != UINT32_MAX && has_itself(f, f->fn->insts.items[i].op)) {
            (void)put(f, inside_set(f, obj), obj);
        }
    }
}

/* Where the walk is goes on to the start of `block`. */
static void go_to(flow_t *f, ir_block_id_t block) {
    for (uint32_t i = 0; i < f->nstates && block < f->fn->blocks.len; i++) {
        f->changed |= put_all(f, &f->states[(size_t)block * f->nstates + i], &f->now[i]);
    }
}

/* Sets the bits of the inputs that are within `obj`, which this function made. */
static bool sum_up_within(flow_t *f, uint64_t *bits, uint32_t obj) {
    bool any = false;
    flow_reach(f, &(objset_t){.items = &obj, .len = 1});
    for (uint32_t i = 0; i < f->reached.len; i++) {
        any |= f->reached.items[i] < 2 * f->ninputs && bitset_set(bits, f->reached.items[i]);
    }
    return any;
}

/* Adds what is seen at the end to the summary of the function. */
static void sum_up(flow_t *f, bool *more) {
    summary_t *s = &f->t->fns[f->fn->id];
    uint32_t inputs = 2 * f->ninputs;
    size_t words = bitset_words(inputs + 1);
    for (size_t b = 0; b < f->fn->blocks.len; b++) {
        const ir_term_t *term = &f->fn->blocks.items[b].term;
        if (term->kind != IR_TERM_RET || term->ret_val >= f->fn->nvalues) {
            continue;
        }
        const objset_t *ret = val_set(f, term->ret_val);
        for (uint32_t i = 0; i < ret->len; i++) {
            if (ret->items[i] < inputs) {
                *more |= bitset_set(s->ret, ret->items[i]);
                continue;
            }
            *more |= !s->ret_new;
            s->ret_new = true;
            *more |= sum_up_within(f, s->ret_in, ret->items[i]);
        }
    }
    for (uint32_t dst = 0; dst < inputs; dst++) {
        const objset_t *in = inside_set(f, dst);
        for (uint32_t i = 0; i < in->len; i++) {
            uint32_t o = in->items[i];
            if (o < inputs) {
                *more |= o != (dst | 1) && bitset_set(&s->stores[dst * words], o);
                continue;
            }
            *more |= bitset_set(s->new_in, dst);
            *more |= sum_up_within(f, &s->stores[dst * words], o);
        }
    }
}

/* For flow_run() and flow_run_turn(), with what these have set. */
static bool run(flow_t *f) {
    const ir_fn_t *fn = f->fn;
    if (!find_types(f) || !find_states(f) || !find_objects(f) || !make_all_sets(f)) {
        return false;
    }
    set_inputs(f);
    do {
        f->changed = false;
        for (uint32_t b = 0; b < fn->blocks.len; b++) {
            const ir_block_t *block = &fn->blocks.items[b];
            for (uint32_t i = 0; i < f->nstates; i++) {
                f->now[i].len = 0;
                (void)put_all(f, &f->now[i], &f->states[(size_t)b * f->nstates + i]);
            }
            for (uint32_t i = 0; i < block->inst_count; i++) {
                if (!walk_inst(f, block->first_inst + i)) {
                    return false;
                }
            }
            if (block->term.kind == IR_TERM_BR || block->term.kind == IR_TERM_COND_BR) {
                go_to(f, block->term.target);
            }
            if (block->term.kind == IR_TERM_COND_BR) {
                go_to(f, block->term.else_bb);
            }
        }
    } while (f->changed && !f->oom);
    /* Others have what a caller or a variable has, and all within that. */
    for (uint32_t o = 0; o < 2 * f->ninputs; o++) {
        (void)put(f, &f->named, o);
    }
    flow_reach(f, &f->named);
    for (uint32_t i = 0; i < f->named.len + f->reached.len; i++) {
        (void)bitset_set(f->shared, i < f->named.len ? f->named.items[i]
                                                     : f->reached.items[i - f->named.len]);
    }
    return !f->oom;
}

bool flow_run(flow_t *f, tasks_t *t, arena_t *arena, uint32_t fn_id) {
    const ir_fn_t *fn = &t->mod->fns.items[fn_id];
    *f = (flow_t){.t = t, .arena = arena, .fn = fn, .ninputs = count_inputs(fn)};
    return run(f);
}

bool flow_run_same(flow_t *f, tasks_t *t, arena_t *arena, uint32_t fn_id, const uint64_t *same) {
    const ir_fn_t *fn = &t->mod->fns.items[fn_id];
    *f = (flow_t){.t = t, .arena = arena, .fn = fn, .ninputs = count_inputs(fn), .same = same};
    return run(f);
}

bool flow_run_turn(flow_t *f, tasks_t *t, arena_t *arena, uint32_t fn_id, const uint64_t *in,
                   const uint64_t *out) {
    const ir_fn_t *fn = &t->mod->fns.items[fn_id];
    *f = (flow_t){.t = t,
                  .arena = arena,
                  .fn = fn,
                  .ninputs = count_inputs(fn),
                  .is_turn = true,
                  .from_in = in,
                  .from_out = out};
    return run(f);
}

/* True if a function that `fn` may call has another summary since `then`. */
static bool is_outdated(const tasks_t *t, const ir_fn_t *fn, const uint64_t *news, uint64_t then) {
    for (size_t i = 0; i < fn->insts.len; i++) {
        const ir_inst_t *in = &fn->insts.items[i];
        if (kept_callee(in) != IR_VAL_NONE) {
            for (size_t k = 0; k < t->kept.len; k++) {
                if (news[t->kept.items[k].fn] > then) {
                    return true;
                }
            }
        } else if (in->op == IR_CALL || in->op == IR_SPAWN) {
            uint32_t target = ir_inst_target(in);
            if (target < t->mod->fns.len && news[target] > then) {
                return true;
            }
        }
    }
    return false;
}

bool tasks_summarize(tasks_t *t) {
    arena_t *scratch = arena_create(256 * 1024);
    /* When each function was looked at, and when its summary last got something new. */
    uint64_t *seen = arena_alloc_zeroed(t->arena, (t->mod->fns.len + 1) * sizeof *seen);
    uint64_t *news = arena_alloc_zeroed(t->arena, (t->mod->fns.len + 1) * sizeof *news);
    bool ok = scratch != nullptr && seen != nullptr && news != nullptr;
    uint64_t now = 0;
    for (bool more = true; more && ok;) {
        more = false;
        for (uint32_t i = 0; i < t->norder && ok; i++) {
            uint32_t id = t->order[i];
            if (seen[id] > 0 && !is_outdated(t, &t->mod->fns.items[id], news, seen[id])) {
                continue;
            }
            seen[id] = ++now;
            flow_t f;
            size_t changes = t->fns[id].changes.len;
            arena_reset(scratch);
            ok = flow_run(&f, t, scratch, id);
            if (ok) {
                bool has_news = false;
                sum_up(&f, &has_news);
                if (has_news || t->fns[id].changes.len != changes) {
                    news[id] = ++now;
                    more = true;
                }
            }
        }
    }
    if (scratch != nullptr) {
        arena_destroy(scratch);
    }
    return ok;
}

static bool add_changed(flow_t *f, uint32_t obj, uint32_t box, changed_array_t *out) {
    if (!flow_may_be(f, obj, box)) {
        return true;
    }
    return array_push(f->arena, out, ((changed_t){.obj = obj, .box = box}));
}

static bool add_changes(flow_t *f, const ir_inst_t *in, uint32_t callee, changed_array_t *out) {
    const change_array_t *changes = &f->t->fns[callee].changes;
    for (size_t i = 0; i < changes->len; i++) {
        const change_t *change = &changes->items[i];
        const objset_t *given = flow_given(f, in, callee, change->obj);
        for (uint32_t k = 0; k < given->len; k++) {
            if (!add_changed(f, given->items[k], change->box, out)) {
                return false;
            }
        }
    }
    return !f->oom;
}

static bool add_boxes(flow_t *f, ir_val_t boxes, changed_array_t *out) {
    if (boxes >= f->fn->nvalues) {
        return true;
    }
    const objset_t *changed = val_set(f, boxes);
    for (uint32_t i = 0; i < changed->len; i++) {
        if (!add_changed(f, changed->items[i], f->t->box_of[f->types[boxes]], out)) {
            return false;
        }
    }
    return true;
}

bool flow_changes(flow_t *f, uint32_t inst, changed_array_t *out) {
    const ir_inst_t *in = &f->fn->insts.items[inst];
    switch (in->op) {
    case IR_LIST_SET:
        return add_boxes(f, in->list_set.list, out);
    case IR_LIST_PUSH:
    case IR_LIST_SORT:
    case IR_LIST_ORDER:
    case IR_LIST_RESERVE:
        return add_boxes(f, in->binop.lhs, out);
    case IR_CCALL:
        for (uint32_t i = 0; i < in->ccall.arg_count; i++) {
            if (!add_boxes(f, flow_c_list(f, in, i), out)) {
                return false;
            }
        }
        return true;
    case IR_MAP_PUT:
    case IR_MAP_SEED:
    case IR_MAP_REMOVE:
        return add_boxes(f, in->map_op.map, out);
    case IR_CALL:
        return in->call.target >= f->t->mod->fns.len ||
               add_changes(f, in, in->call.target, out);
    case IR_CALL_INDIRECT:
    case IR_C_FN:
        for (size_t i = 0; i < f->t->kept.len; i++) {
            const kept_t *one = &f->t->kept.items[i];
            if (one->type == f->types[kept_callee(in)] &&
                !add_changes(f, in, one->fn, out)) {
                return false;
            }
        }
        return true;
    default:
        /* A task only changes its own. */
        return true;
    }
}
