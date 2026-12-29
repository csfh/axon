/*
 * ir/tasks/sync.c - Copies of what goes in and out of a sync value during a turn.
 *
 * What a sync value has inside is only safe if nothing outside has it too. The operations of
 * types/syncop.h see to that at the start and end of a turn. In between runs a function that
 * was given what is inside, and that may have captured lists and maps from outside. Where it
 * puts one of these in, or takes one out, that has to be a copy.
 *
 * Such a function can also be called without a turn, or for things that are on one side anyway.
 * What it puts somewhere may then be changed later, and that has to be seen there. So a copy is
 * only made in a turn (IR_F_COPY_IN_TURN), and not in calls that put nothing from one side to the
 * other (IR_F_ONE_SIDE).
 */

#include "ir/tasks/internal.h"

#include <string.h>

/* A function that gets at the inside of a sync value. */
typedef struct body_t {
    uint64_t *inside;  /* its inputs that may be from there, or null if it is not one */
    uint64_t *outside; /* and those that may be from outside: each is in one, or in both */
    flow_t flow;
    uint64_t *in;  /* the objects that are inside, or get there */
    uint64_t *out; /* the same for outside */
    bool copies;   /* it has copies, or calls a function that has */
} body_t;

typedef struct sync_t {
    arena_t *arena;
    tasks_t *tasks;
    ir_module_t *mod;
    body_t *bodies; /* for each function */
    bool more;      /* a function was found, or an input of one */
} sync_t;

bool tasks_is_turn_start(const ir_fn_t *fn, ir_val_t v) {
    for (size_t i = 0; i < fn->insts.len; i++) {
        const ir_inst_t *in = &fn->insts.items[i];
        if (in->result == v && v != IR_VAL_NONE) {
            return in->op == IR_SYNC && in->sync.op == SYNC_START;
        }
    }
    return false;
}

/* Notes where input `i` of `fn` may be from. */
static bool add_input(sync_t *s, uint32_t fn, uint32_t i, bool inside, bool outside) {
    body_t *body = &s->bodies[fn];
    if (body->inside == nullptr) {
        size_t bits = (size_t)count_inputs(&s->mod->fns.items[fn]) + 1;
        body->inside = bitset_alloc(s->arena, bits);
        body->outside = bitset_alloc(s->arena, bits);
        if (body->inside == nullptr || body->outside == nullptr) {
            return false;
        }
    }
    s->more |= inside && bitset_set(body->inside, i);
    s->more |= outside && bitset_set(body->outside, i);
    return true;
}

/* The functions that `in` may call, one after the other, or UINT32_MAX. */
static uint32_t callee_at(const sync_t *s, const ir_inst_t *in, type_id_t type, size_t *at) {
    if (in->op == IR_CALL) {
        return (*at)++ == 0 && in->call.target < s->mod->fns.len ? in->call.target : UINT32_MAX;
    }
    while (in->op == IR_CALL_INDIRECT && *at < s->tasks->kept.len) {
        const kept_t *one = &s->tasks->kept.items[(*at)++];
        if (one->type == type) {
            return one->fn;
        }
    }
    return UINT32_MAX;
}

/* Finds the functions that are run in a turn: those that get what SYNC_START gives. */
static bool find_first(sync_t *s) {
    for (uint32_t k = 0; k < s->tasks->norder; k++) {
        const ir_fn_t *fn = &s->mod->fns.items[s->tasks->order[k]];
        type_id_t type = TYPE_NONE;
        for (size_t i = 0; i < fn->insts.len; i++) {
            const ir_inst_t *in = &fn->insts.items[i];
            bool indirect = in->op == IR_CALL_INDIRECT;
            if (in->op != IR_CALL && !indirect) {
                continue;
            }
            uint32_t start = indirect ? in->call_indirect.arg_start : in->call.arg_start;
            uint32_t count = indirect ? in->call_indirect.arg_count : in->call.arg_count;
            if (count != 1 || !tasks_is_turn_start(fn, fn->args.items[start])) {
                continue;
            }
            for (size_t j = 0; j < fn->insts.len && indirect; j++) {
                if (fn->insts.items[j].result == in->call_indirect.callee) {
                    type = fn->insts.items[j].type;
                }
            }
            size_t at = 0;
            uint32_t callee = UINT32_MAX;
            while ((callee = callee_at(s, in, type, &at)) != UINT32_MAX) {
                for (uint32_t k = 0; k < count_inputs(&s->mod->fns.items[callee]); k++) {
                    if (!add_input(s, callee, k, k == 0, k != 0)) {
                        return false;
                    }
                }
            }
        }
    }
    return true;
}

/* ---- What is on which side ---- */

static bool is_input(const body_t *b, uint32_t obj) {
    return obj < 2 * b->flow.ninputs;
}

/* True if the object of an input may be from that side. */
static bool is_from(const body_t *b, uint32_t obj, bool inside) {
    return bitset_test(inside ? b->inside : b->outside, obj / 2);
}

/* Adds to `side` all that is within its objects. */
static void close_over(const body_t *b, uint64_t *side, bool inside) {
    for (bool more = true; more;) {
        more = false;
        for (uint32_t obj = 0; obj < b->flow.nobjs; obj++) {
            const objset_t *within = &b->flow.inside[obj];
            for (uint32_t i = 0; i < within->len && bitset_test(side, obj); i++) {
                uint32_t o = within->items[i];
                /* What is new and gets inside stays there: outside gets a copy of it. */
                if (is_input(b, o) ? is_from(b, o, inside) : inside || !bitset_test(b->in, o)) {
                    more |= bitset_set(side, o);
                }
            }
        }
    }
}

static bool find_sides(sync_t *s, uint32_t id) {
    body_t *b = &s->bodies[id];
    if (!flow_run_turn(&b->flow, s->tasks, s->arena, id, b->inside, b->outside)) {
        return false;
    }
    size_t bits = (size_t)b->flow.nobjs + 1;
    b->in = bitset_alloc(s->arena, bits);
    b->out = bitset_alloc(s->arena, bits);
    if (b->in == nullptr || b->out == nullptr) {
        return false;
    }
    for (uint32_t obj = 0; is_input(b, obj); obj++) {
        if (is_from(b, obj, true)) {
            (void)bitset_set(b->in, obj);
        }
        if (is_from(b, obj, false)) {
            (void)bitset_set(b->out, obj);
        }
    }
    close_over(b, b->in, true);
    close_over(b, b->out, false);
    return true;
}

/* True if `to` cannot really be within `from`, as each time that it was put there it was a copy.
 * That is so if they are on different sides, but not for what `from` was made with. */
static bool is_cut(const body_t *b, uint32_t from, uint32_t to) {
    bool in = bitset_test(b->in, from);
    bool out = bitset_test(b->out, from);
    if (in == out || bitset_test(b->in, to) != out || bitset_test(b->out, to) != in) {
        return false;
    }
    const objset_t *built = &b->flow.built[from];
    for (uint32_t i = 0; i < built->len; i++) {
        if (built->items[i] == to) {
            return false;
        }
    }
    return true;
}

static bool any_on(const objset_t *set, const uint64_t *side) {
    for (uint32_t i = 0; i < set->len; i++) {
        if (bitset_test(side, set->items[i])) {
            return true;
        }
    }
    return false;
}

/* True if something of `set`, or within that, is on `side`. */
static bool any_within_on(sync_t *s, const body_t *b, const objset_t *set, const uint64_t *side,
                          bool *oom) {
    uint32_t *open = arena_alloc(s->arena, ((size_t)b->flow.nobjs + 1) * sizeof *open);
    uint64_t *seen = bitset_alloc(s->arena, (size_t)b->flow.nobjs + 1);
    uint32_t len = 0;
    if (open == nullptr || seen == nullptr) {
        *oom = true;
        return false;
    }
    for (uint32_t i = 0; i < set->len; i++) {
        if (bitset_set(seen, set->items[i])) {
            open[len++] = set->items[i];
        }
    }
    while (len > 0) {
        uint32_t obj = open[--len];
        if (bitset_test(side, obj)) {
            return true;
        }
        const objset_t *within = &b->flow.inside[obj];
        for (uint32_t i = 0; i < within->len; i++) {
            if (!is_cut(b, obj, within->items[i]) && bitset_set(seen, within->items[i])) {
                open[len++] = within->items[i];
            }
        }
    }
    return false;
}

/* True if putting `what` into `boxes` puts something in or takes it out. */
static bool crosses(sync_t *s, const body_t *b, const objset_t *boxes, const objset_t *what,
                    bool *oom) {
    return (any_on(boxes, b->in) && any_within_on(s, b, what, b->out, oom)) ||
           (any_on(boxes, b->out) && any_within_on(s, b, what, b->in, oom));
}

/* ---- Calls ---- */

/* The objects here that `obj` of an input of `callee` stands for, in memory of its own. */
static bool given_to(sync_t *s, body_t *b, const ir_inst_t *in, uint32_t callee, uint32_t obj,
                     objset_t *out) {
    const objset_t *given = flow_given(&b->flow, in, callee, obj);
    *out = (objset_t){.items = arena_alloc(s->arena, ((size_t)given->len + 1) * sizeof(uint32_t)),
                      .len = given->len};
    if (out->items == nullptr) {
        return false;
    }
    if (given->len > 0) {
        memcpy(out->items, given->items, given->len * sizeof *given->items);
    }
    return true;
}

/* Has `callee` copy what it puts from one side to the other when `in` calls it. */
static bool copy_in_callee(sync_t *s, body_t *b, const ir_inst_t *in, uint32_t callee) {
    bool oom = false;
    for (uint32_t i = 0; i < count_inputs(&s->mod->fns.items[callee]); i++) {
        objset_t input;
        if (!given_to(s, b, in, callee, 2 * i, &input)) {
            return false;
        }
        bool inside = any_within_on(s, b, &input, b->in, &oom);
        bool outside = any_within_on(s, b, &input, b->out, &oom);
        if (!add_input(s, callee, i, inside, outside || !inside)) {
            return false;
        }
    }
    return !oom;
}

/* Finds if `callee` puts anything from one side to the other when `in` calls it. */
static bool call_crosses(sync_t *s, body_t *b, const ir_inst_t *in, uint32_t callee, bool *any) {
    const summary_t *sum = &s->tasks->fns[callee];
    uint32_t n = 2 * count_inputs(&s->mod->fns.items[callee]);
    size_t words = bitset_words((size_t)n + 1);
    bool oom = false;
    *any = false;
    for (uint32_t dst = 0; dst < n && !*any; dst++) {
        for (uint32_t src = 0; src < n && !*any; src++) {
            objset_t boxes;
            objset_t what;
            if (!bitset_test(&sum->stores[dst * words], src)) {
                continue;
            }
            if (!given_to(s, b, in, callee, dst, &boxes) ||
                !given_to(s, b, in, callee, src, &what)) {
                return false;
            }
            *any = crosses(s, b, &boxes, &what, &oom);
        }
    }
    return !oom;
}

/* The same for all that `in` may call. These have to make the copies then. */
static bool look_at_call(sync_t *s, body_t *b, const ir_inst_t *in, bool *any) {
    type_id_t type = in->op == IR_CALL ? TYPE_NONE : b->flow.types[in->call_indirect.callee];
    size_t at = 0;
    uint32_t callee = UINT32_MAX;
    *any = false;
    while ((callee = callee_at(s, in, type, &at)) != UINT32_MAX) {
        bool one = false;
        if (!call_crosses(s, b, in, callee, &one) ||
            (one && !copy_in_callee(s, b, in, callee))) {
            return false;
        }
        *any |= one;
    }
    return true;
}

/* Finds all functions that run in a turn and put something in or take it out. */
static bool find_bodies(sync_t *s) {
    if (!find_first(s)) {
        return false;
    }
    while (s->more) {
        s->more = false;
        for (uint32_t k = 0; k < s->tasks->norder; k++) {
            uint32_t id = s->tasks->order[k];
            body_t *b = &s->bodies[id];
            const ir_fn_t *fn = &s->mod->fns.items[id];
            if (b->inside == nullptr) {
                continue;
            }
            if (!find_sides(s, id)) {
                return false;
            }
            for (size_t i = 0; i < fn->insts.len; i++) {
                ir_op_t op = fn->insts.items[i].op;
                bool any = false;
                if ((op == IR_CALL || op == IR_CALL_INDIRECT) &&
                    !look_at_call(s, b, &fn->insts.items[i], &any)) {
                    return false;
                }
            }
        }
    }
    return true;
}

/* ---- Copies ---- */

static bool holds_function(const ir_module_t *mod, type_id_t type, bool *seen) {
    if (type >= mod->types->types.len || seen[type]) {
        return false;
    }
    seen[type] = true;
    if (type_is_closure(mod->types, type) || type_fn_captures(mod->types, type)) {
        return true;
    }
    type_id_t part = TYPE_NONE;
    for (uint32_t i = 0; (part = tasks_part_of(mod, type, i)) != TYPE_NONE; i++) {
        if (holds_function(mod, part, seen)) {
            return true;
        }
    }
    return false;
}

/* Has copies of a value of `type` also copy what functions in it captured. */
static bool copy_captures(sync_t *s, type_id_t type) {
    bool *seen = arena_alloc_zeroed(s->arena, s->mod->types->types.len + 1);
    if (seen == nullptr) {
        return false;
    }
    s->mod->copies_captures = s->mod->copies_captures || holds_function(s->mod, type, seen);
    return true;
}

/* Adds a copy of `*v` to `insts`, and has `*v` be that. */
static bool add_copy(sync_t *s, body_t *b, ir_fn_t *fn, ir_inst_array_t *insts, node_id_t node,
                     ir_val_t *v) {
    b->copies = true;
    ir_inst_t copy = {.op = IR_COPY,
                      .flags = IR_F_COPY_IN_TURN,
                      .tok_op = TOK_EOF,
                      .type = b->flow.types[*v],
                      .aux_type = TYPE_NONE,
                      .node = node,
                      .result = fn->nvalues++,
                      .unop = {.operand = *v}};
    *v = copy.result;
    return copy_captures(s, copy.type) && array_push(s->arena, insts, copy);
}

/* Adds a copy of `*what` to `insts` if it goes to the other side with `boxes`. */
static bool look_at_put(sync_t *s, body_t *b, ir_fn_t *fn, ir_inst_array_t *insts,
                        const ir_inst_t *in, ir_val_t boxes, ir_val_t *what) {
    bool oom = false;
    if (*what >= fn->nvalues ||
        !crosses(s, b, flow_val(&b->flow, boxes), flow_val(&b->flow, *what), &oom)) {
        return !oom;
    }
    return add_copy(s, b, fn, insts, in->node, what);
}

/* Adds the copies that `in` needs to `insts`, and has it use them. */
static bool look_at(sync_t *s, body_t *b, ir_fn_t *fn, ir_inst_array_t *insts, ir_inst_t *in) {
    switch (in->op) {
    case IR_LIST_SET:
        return look_at_put(s, b, fn, insts, in, in->list_set.list, &in->list_set.val);
    case IR_LIST_PUSH:
        return look_at_put(s, b, fn, insts, in, in->binop.lhs, &in->binop.rhs);
    case IR_MAP_PUT:
        return look_at_put(s, b, fn, insts, in, in->map_op.map, &in->map_op.key) &&
               look_at_put(s, b, fn, insts, in, in->map_op.map, &in->map_op.val);
    case IR_CALL:
    case IR_CALL_INDIRECT: {
        bool any = false;
        if (!look_at_call(s, b, in, &any)) {
            return false;
        }
        in->flags |= any ? 0 : IR_F_ONE_SIDE;
        return true;
    }
    default:
        return true;
    }
}

static bool rewrite(sync_t *s, uint32_t id) {
    body_t *b = &s->bodies[id];
    ir_fn_t *fn = &s->mod->fns.items[id];
    ir_inst_array_t insts = {0};
    if (!find_sides(s, id) || !array_reserve(s->arena, &insts, fn->insts.len + 1)) {
        return false;
    }
    for (size_t k = 0; k < fn->blocks.len; k++) {
        ir_block_t *block = &fn->blocks.items[k];
        uint32_t first = (uint32_t)insts.len;
        for (uint32_t i = block->first_inst; i < block->first_inst + block->inst_count; i++) {
            ir_inst_t in = fn->insts.items[i];
            if (!look_at(s, b, fn, &insts, &in) || !array_push(s->arena, &insts, in)) {
                return false;
            }
        }
        block->first_inst = first;
        block->inst_count = (uint32_t)insts.len - first;
    }
    fn->insts = insts;
    return true;
}

/* True if something that `in` calls has copies. */
static bool calls_copies(const sync_t *s, const ir_fn_t *fn, const ir_inst_t *in) {
    type_id_t type = TYPE_NONE;
    for (size_t i = 0; i < fn->insts.len && in->op == IR_CALL_INDIRECT; i++) {
        if (fn->insts.items[i].result == in->call_indirect.callee) {
            type = fn->insts.items[i].type;
        }
    }
    size_t at = 0;
    uint32_t callee = UINT32_MAX;
    while ((callee = callee_at(s, in, type, &at)) != UINT32_MAX) {
        if (s->bodies[callee].copies) {
            return true;
        }
    }
    return false;
}

/* Leaves IR_F_ONE_SIDE only on calls of functions that have copies. */
static void clear_flags(sync_t *s) {
    for (bool more = true; more;) {
        more = false;
        for (uint32_t k = 0; k < s->tasks->norder; k++) {
            body_t *b = &s->bodies[s->tasks->order[k]];
            const ir_fn_t *fn = &s->mod->fns.items[s->tasks->order[k]];
            for (size_t i = 0; i < fn->insts.len && !b->copies; i++) {
                b->copies = calls_copies(s, fn, &fn->insts.items[i]);
                more |= b->copies;
            }
        }
    }
    for (uint32_t k = 0; k < s->tasks->norder; k++) {
        ir_fn_t *fn = &s->mod->fns.items[s->tasks->order[k]];
        for (size_t i = 0; i < fn->insts.len; i++) {
            ir_inst_t *in = &fn->insts.items[i];
            if ((in->op == IR_CALL || in->op == IR_CALL_INDIRECT) && !calls_copies(s, fn, in)) {
                in->flags &= (uint8_t)~IR_F_ONE_SIDE;
            }
        }
    }
}

bool tasks_copy_in_turns(tasks_t *t, ir_module_t *mod) {
    bool any = false;
    sync_t s = {.arena = t->arena, .tasks = t, .mod = mod};
    for (uint32_t k = 0; k < t->norder; k++) {
        const ir_fn_t *fn = &mod->fns.items[t->order[k]];
        for (size_t i = 0; i < fn->insts.len; i++) {
            const ir_inst_t *in = &fn->insts.items[i];
            if (in->op == IR_SYNC) {
                any = true;
                if (!copy_captures(&s, in->type) || !copy_captures(&s, in->aux_type)) {
                    return false;
                }
            }
        }
    }
    if (!any) {
        return true;
    }
    s.bodies = arena_alloc_zeroed(t->arena, (mod->fns.len + 1) * sizeof *s.bodies);
    if (s.bodies == nullptr || !find_bodies(&s)) {
        return false;
    }
    for (uint32_t k = 0; k < t->norder; k++) {
        if (s.bodies[t->order[k]].inside != nullptr && !rewrite(&s, t->order[k])) {
            return false;
        }
    }
    clear_flags(&s);
    return true;
}
