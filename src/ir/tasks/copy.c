/*
 * ir/tasks/copy.c - Copies for tasks, so that they keep the old values.
 *
 * A task only reads the lists and maps from outside. A copy of one is needed if another may
 * change it before the task is done. So from each start of a task this follows the function
 * until it surely waited for the task, and looks at what may change on the way. A task can also
 * go on after the function has returned. Then it matters what the callers change after that.
 *
 * What a task returns may still be changed later, by those who have the result and by those who
 * have what the task got. If it may be the same, the result is copied when the task is done, but
 * only the part that others really have then (`owns_result`).
 */

#include "ir/joins.h"
#include "ir/tasks/internal.h"

#include <stdlib.h>
#include <string.h>

/* An instruction that starts a task, or calls a function that may leave one running. */
typedef struct site_t {
    uint32_t inst;
    uint32_t callee;
    uint64_t *soon; /* what may change until the function waited for the task, see `changed` */
    uint64_t *ever; /* what may change at any time after */
    bool soon_ends; /* the function may return before it waited */
    bool ever_ends;
} site_t;

typedef array_t(site_t) site_array_t;

/* What is known of a function that can start tasks, directly or through calls. */
typedef struct starter_t {
    bool is_new; /* for find_same(): it has to look at the function again */
    flow_t flow;
    site_array_t sites;
    changed_array_t changed; /* all that anything in it changes, in order, each once */
    changed_array_t *changes; /* for each instruction, what it changes */
    uint32_t *defs;           /* the instruction that makes each value */
    uint32_t *depths;
    uint64_t *left;  /* the objects of inputs that tasks may have after the function returned */
    uint64_t *later; /* for each of them, the types of boxes that may be changed then */
    uint64_t *given; /* the objects made here that callers may get */
} starter_t;

typedef struct copies_t {
    arena_t *arena;
    ir_module_t *mod;
    task_copies_t which;
    tasks_t *tasks;
    starter_t **starters; /* for each function, or NULL */
    uint64_t **same;      /* for each of these, which objects of inputs may be the same */
    uint64_t **returned;  /* for each function, the objects of inputs that it may return */
    uint64_t *copied;     /* the types of boxes that IR_COPY copies */
    uint64_t *handles;    /* those of handles that tasks get */
    uint64_t *found;      /* for add_later() */
    bool any_handles;
} copies_t;

/* ---- What may change while a task runs ---- */

static int compare_changed(const void *a, const void *b) {
    const changed_t *x = a;
    const changed_t *y = b;
    if (x->obj != y->obj) {
        return x->obj < y->obj ? -1 : 1;
    }
    return x->box == y->box ? 0 : x->box < y->box ? -1 : 1;
}

/* Where in `s->changed` something with that or a later object starts. */
static size_t first_changed(const starter_t *s, uint32_t obj) {
    size_t from = 0;
    size_t to = s->changed.len;
    while (from < to) {
        size_t mid = from + (to - from) / 2;
        if (s->changed.items[mid].obj < obj) {
            from = mid + 1;
        } else {
            to = mid;
        }
    }
    return from;
}

/*
 * Adds to `out`, if that is not null, the types in `boxes` that change in `obj`, as `bits` over
 * `s->changed` says. Returns whether there is any.
 */
static bool changed_in(const starter_t *s, const uint64_t *bits, uint32_t obj,
                       const uint64_t *boxes, uint64_t *out) {
    bool any = false;
    for (size_t i = first_changed(s, obj); i < s->changed.len && s->changed.items[i].obj == obj;
         i++) {
        uint32_t box = s->changed.items[i].box;
        if (bitset_test(bits, (uint32_t)i) && bitset_test(boxes, box)) {
            any = true;
            if (out == nullptr) {
                break;
            }
            (void)bitset_set(out, box);
        }
    }
    return any;
}

/* The walk from one instruction to all that may run after it. */
typedef struct walk_t {
    const starter_t *s;
    uint32_t inst;
    uint32_t block;
    uint32_t slot;  /* of the handle, or UINT32_MAX */
    uint32_t depth; /* of join blocks at `inst` */
    bool joins;     /* stop where the function waits for the handle */
    bool frames;    /* and at the end of the join block */
    uint64_t *changed;
    bool ends;
} walk_t;

typedef enum : uint8_t {
    WALK_ON,
    WALK_DONE,  /* surely waited for the task */
    WALK_AGAIN, /* back at `inst`: from here on the handle may be of another task */
} walk_step_t;

static walk_step_t walk_block(walk_t *w, uint32_t block, uint32_t from, uint32_t depth) {
    const ir_fn_t *fn = w->s->flow.fn;
    const ir_block_t *b = &fn->blocks.items[block];
    for (uint32_t i = from; i < b->first_inst + b->inst_count; i++) {
        const ir_inst_t *in = &fn->insts.items[i];
        if (i == w->inst && w->joins) {
            return WALK_AGAIN;
        }
        if (w->joins && in->op == IR_JOIN &&
            ir_is_handle(fn, w->s->defs, in->unop.operand, fn->insts.items[w->inst].result,
                         w->slot)) {
            return WALK_DONE;
        }
        if (in->op == IR_JOIN_FRAME_ENTER) {
            depth++;
        } else if (in->op == IR_JOIN_FRAME_EXIT && depth > 0) {
            if (w->frames && depth == w->depth) {
                return WALK_DONE;
            }
            depth--;
        }
        for (size_t k = 0; k < w->s->changes[i].len; k++) {
            const changed_t *one = &w->s->changes[i].items[k];
            size_t at = first_changed(w->s, one->obj);
            while (compare_changed(&w->s->changed.items[at], one) != 0) {
                at++;
            }
            (void)bitset_set(w->changed, (uint32_t)at);
        }
    }
    return WALK_ON;
}

/* Fills in `w->changed` and `w->ends`. Returns false when out of memory. */
static bool walk(copies_t *c, walk_t *w) {
    const ir_fn_t *fn = w->s->flow.fn;
    size_t n = fn->blocks.len;
    bool *seen = arena_alloc_zeroed(c->arena, n + 1);
    uint32_t *open = arena_alloc(c->arena, (n + 1) * sizeof *open);
    if (seen == nullptr || open == nullptr) {
        return false;
    }
    uint32_t nopen = 0;
    uint32_t block = w->block;
    uint32_t from = w->inst + 1;
    uint32_t depth = w->depth;
    for (;;) {
        walk_step_t step = walk_block(w, block, from, depth);
        if (step == WALK_AGAIN) {
            /* What was found so far stays right. */
            w->joins = false;
            return walk(c, w);
        }
        const ir_term_t *term = &fn->blocks.items[block].term;
        if (step == WALK_ON) {
            uint32_t next[2] = {
                term->kind == IR_TERM_BR || term->kind == IR_TERM_COND_BR ? term->target
                                                                          : UINT32_MAX,
                term->kind == IR_TERM_COND_BR ? term->else_bb : UINT32_MAX,
            };
            w->ends |= term->kind == IR_TERM_RET;
            for (uint32_t i = 0; i < 2; i++) {
                if (next[i] < n && !seen[next[i]]) {
                    seen[next[i]] = true;
                    open[nopen++] = next[i];
                }
            }
        }
        if (nopen == 0) {
            return true;
        }
        block = open[--nopen];
        from = fn->blocks.items[block].first_inst;
        depth = w->s->depths[block];
    }
}

/* ---- The functions that can start tasks ---- */

static uint32_t input_objs(const ir_fn_t *fn) {
    return 2 * count_inputs(fn);
}

/* The functions that `in` may call or start, one after the other, or UINT32_MAX. */
static uint32_t callee_of(const copies_t *c, const flow_t *f, const ir_inst_t *in, size_t *at) {
    size_t n = c->mod->fns.len;
    if (kept_callee(in) != IR_VAL_NONE) {
        for (; *at < c->tasks->kept.len; (*at)++) {
            const kept_t *one = &c->tasks->kept.items[*at];
            if (one->type == f->types[kept_callee(in)]) {
                (*at)++;
                return one->fn;
            }
        }
        return UINT32_MAX;
    }
    bool calls = in->op == IR_CALL || in->op == IR_SPAWN;
    uint32_t target = calls && *at == 0 ? ir_inst_target(in) : UINT32_MAX;
    (*at)++;
    return target < n ? target : UINT32_MAX;
}

/* Finds the functions that can start tasks. */
static bool find_starters(copies_t *c) {
    size_t n = c->mod->fns.len;
    c->starters = arena_alloc_zeroed(c->arena, (n + 1) * sizeof(starter_t *));
    if (c->starters == nullptr) {
        return false;
    }
    for (bool more = true; more;) {
        more = false;
        for (uint32_t i = 0; i < c->tasks->norder; i++) {
            uint32_t id = c->tasks->order[i];
            const ir_fn_t *fn = &c->mod->fns.items[id];
            bool starts = false;
            for (size_t k = 0; k < fn->insts.len && c->starters[id] == nullptr && !starts; k++) {
                const ir_inst_t *in = &fn->insts.items[k];
                starts = in->op == IR_SPAWN ||
                         (in->op == IR_CALL && in->call.target < n &&
                          c->starters[in->call.target] != nullptr);
                for (size_t j = 0; j < c->tasks->kept.len && kept_callee(in) != IR_VAL_NONE; j++) {
                    starts |= c->starters[c->tasks->kept.items[j].fn] != nullptr;
                }
            }
            if (starts) {
                c->starters[id] = arena_alloc_zeroed(c->arena, sizeof *c->starters[id]);
                if (c->starters[id] == nullptr) {
                    return false;
                }
                more = true;
            }
        }
    }
    return true;
}

/* ---- Inputs that may be the same ---- */

/* The types of boxes that `obj` of an input of the type `type` can stand for. */
static const uint64_t *boxes_of(const copies_t *c, type_id_t type, uint32_t obj) {
    return (obj & 1) == 0 ? direct_of(c->tasks, type) : within_of(c->tasks, type);
}

/*
 * Fills in `set` with the objects here that `obj` of an input of `callee` stands for at `in`,
 * which calls or starts it or makes a value of it.
 */
static void objects_at(flow_t *f, const ir_inst_t *in, uint32_t callee, uint32_t obj,
                       uint64_t *set) {
    const objset_t *given = nullptr;
    uint32_t nparams = f->t->mod->fns.items[callee].nparams;
    memset(set, 0, bitset_words((size_t)f->nobjs + 1) * sizeof *set);
    if (in->op != IR_CLOSURE_NEW) {
        given = flow_given(f, in, callee, obj);
    } else if (obj / 2 >= nparams && obj / 2 - nparams < in->closure_new.arg_count) {
        given = flow_val(f, f->fn->args.items[in->closure_new.arg_start + obj / 2 - nparams]);
        if (obj % 2 == 1) {
            flow_reach(f, given);
            given = &f->reached;
        }
    }
    for (uint32_t i = 0; given != nullptr && i < given->len; i++) {
        (void)bitset_set(set, given->items[i]);
    }
}

static bool shares_word(const uint64_t *a, const uint64_t *b, size_t words) {
    for (size_t i = 0; i < words; i++) {
        if ((a[i] & b[i]) != 0) {
            return true;
        }
    }
    return false;
}

/* Finds the inputs of `callee` that may be the same at `in`. Sets `more` if one is new. */
static bool look_at_inputs(copies_t *c, flow_t *f, const ir_inst_t *in, uint32_t callee,
                           bool *more) {
    const ir_fn_t *g = &c->mod->fns.items[callee];
    uint32_t n = 2 * count_inputs(g);
    size_t words = bitset_words((size_t)n + 1);
    size_t here = bitset_words((size_t)f->nobjs + 1);
    uint64_t *sets = bitset_alloc(c->arena, (size_t)n * here * 64 + 1);
    if (sets == nullptr) {
        return false;
    }
    for (uint32_t obj = 0; obj < n; obj++) {
        objects_at(f, in, callee, obj, &sets[obj * here]);
    }
    /* Of what was captured the place where the function was made says more than a call. */
    bool calls = in->op == IR_CALL || kept_callee(in) != IR_VAL_NONE;
    for (uint32_t a = 0; a < n; a++) {
        const uint64_t *boxes = boxes_of(c, g->slots.items[input_slot(g, a / 2)].type, a);
        for (uint32_t b = 2 * (a / 2) + 2; b < n && !(calls && a / 2 >= g->nparams); b++) {
            type_id_t type = g->slots.items[input_slot(g, b / 2)].type;
            if (shares_word(boxes, boxes_of(c, type, b), c->tasks->box_words) &&
                shares_word(&sets[a * here], &sets[b * here], here)) {
                *more |= bitset_set(&c->same[callee][a * words], b);
                (void)bitset_set(&c->same[callee][b * words], a);
            }
        }
    }
    return true;
}

/* Follows the lists and maps in the function `id`, and says what is new about what it calls. */
static bool look_at_uses(copies_t *c, uint32_t id, flow_t *f) {
    const ir_fn_t *fn = &c->mod->fns.items[id];
    if (!flow_run_same(f, c->tasks, c->arena, id, c->same[id])) {
        return false;
    }
    for (size_t k = 0; k < fn->insts.len; k++) {
        const ir_inst_t *in = &fn->insts.items[k];
        size_t at = 0;
        bool makes = in->op == IR_CLOSURE_NEW;
        uint32_t callee = makes ? ir_inst_target(in) : callee_of(c, f, in, &at);
        while (callee < c->mod->fns.len) {
            starter_t *s = c->starters[callee];
            if (s != nullptr && !look_at_inputs(c, f, in, callee, &s->is_new)) {
                return false;
            }
            callee = makes ? UINT32_MAX : callee_of(c, f, in, &at);
        }
    }
    return true;
}

/* True if `fn` makes a value of a function that can start tasks. */
static bool makes_starter(const copies_t *c, const ir_fn_t *fn) {
    for (size_t k = 0; k < fn->insts.len; k++) {
        const ir_inst_t *in = &fn->insts.items[k];
        if (in->op == IR_CLOSURE_NEW && ir_inst_target(in) < c->mod->fns.len &&
            c->starters[ir_inst_target(in)] != nullptr) {
            return true;
        }
    }
    return false;
}

/*
 * Finds which inputs may be the same, and where the lists and maps are. All that call a function
 * that can start tasks are such functions too, so this goes from callers to what they call. Only
 * a function that makes a value of one may not be. For its inputs this takes it that they are.
 */
static bool find_same(copies_t *c) {
    c->same = arena_alloc_zeroed(c->arena, (c->mod->fns.len + 1) * sizeof *c->same);
    if (c->same == nullptr) {
        return false;
    }
    for (uint32_t i = 0; i < c->tasks->norder; i++) {
        uint32_t id = c->tasks->order[i];
        const ir_fn_t *fn = &c->mod->fns.items[id];
        bool makes = c->starters[id] == nullptr && makes_starter(c, fn);
        if (c->starters[id] == nullptr && !makes) {
            continue;
        }
        size_t n = input_objs(fn);
        c->same[id] = bitset_alloc(c->arena, (n + 1) * bitset_words(n + 1) * 64);
        if (c->same[id] == nullptr) {
            return false;
        }
        if (makes) {
            memset(c->same[id], 0xFF, n * bitset_words(n + 1) * sizeof(uint64_t));
        } else {
            c->starters[id]->is_new = true;
        }
    }
    for (uint32_t i = 0; i < c->tasks->norder; i++) {
        uint32_t id = c->tasks->order[i];
        flow_t f;
        if (c->starters[id] == nullptr && c->same[id] != nullptr && !look_at_uses(c, id, &f)) {
            return false;
        }
    }
    for (bool more = true; more;) {
        more = false;
        for (uint32_t i = c->tasks->norder; i-- > 0;) {
            uint32_t id = c->tasks->order[i];
            starter_t *s = c->starters[id];
            if (s != nullptr && s->is_new) {
                s->is_new = false;
                more = true;
                if (!look_at_uses(c, id, &s->flow)) {
                    return false;
                }
            }
        }
    }
    return true;
}

/* Adds the site of `callee` at `inst`. */
static bool add_site(copies_t *c, starter_t *s, uint32_t block, uint32_t inst, uint32_t depth,
                     uint32_t callee) {
    const ir_fn_t *fn = s->flow.fn;
    const ir_inst_t *in = &fn->insts.items[inst];
    bool spawns = in->op == IR_SPAWN;
    size_t bits = s->changed.len + 1;
    site_t site = {.inst = inst, .callee = callee, .soon = bitset_alloc(c->arena, bits),
                   .ever = bitset_alloc(c->arena, bits)};
    if (site.soon == nullptr || site.ever == nullptr) {
        return false;
    }
    walk_t w = {.s = s, .inst = inst, .block = block, .depth = depth, .joins = spawns,
                .slot = spawns ? ir_handle_slot(fn, block, inst, in->result) : UINT32_MAX,
                .frames = depth > 0, .changed = site.soon};
    if (!walk(c, &w)) {
        return false;
    }
    site.soon_ends = w.ends;
    w = (walk_t){.s = s, .inst = inst, .block = block, .depth = depth, .changed = site.ever};
    if (!walk(c, &w)) {
        return false;
    }
    site.ever_ends = w.ends;
    return array_push(c->arena, &s->sites, site);
}

/* Finds what callers may get of what the function makes. */
static bool find_given(copies_t *c, starter_t *s) {
    flow_t *f = &s->flow;
    s->given = bitset_alloc(c->arena, (size_t)f->nobjs + 1);
    if (s->given == nullptr) {
        return false;
    }
    for (size_t b = 0; b < f->fn->blocks.len && f->fn->id != 0; b++) {
        const ir_term_t *term = &f->fn->blocks.items[b].term;
        if (term->kind == IR_TERM_RET && term->ret_val < f->fn->nvalues) {
            const objset_t *ret = flow_val(f, term->ret_val);
            for (uint32_t i = 0; i < ret->len; i++) {
                (void)bitset_set(s->given, ret->items[i]);
            }
            flow_reach(f, ret);
            for (uint32_t i = 0; i < f->reached.len; i++) {
                (void)bitset_set(s->given, f->reached.items[i]);
            }
        }
    }
    for (uint32_t obj = 0; obj < input_objs(f->fn); obj++) {
        flow_reach(f, &(objset_t){.items = &obj, .len = 1});
        for (uint32_t i = 0; i < f->reached.len; i++) {
            (void)bitset_set(s->given, f->reached.items[i]);
        }
    }
    return true;
}

/* Finds the sites of a function, and what may change after each. */
static bool find_sites(copies_t *c, starter_t *s) {
    const ir_fn_t *fn = s->flow.fn;
    s->changes = arena_alloc_zeroed(c->arena, (fn->insts.len + 1) * sizeof *s->changes);
    s->defs = arena_alloc(c->arena, ((size_t)fn->nvalues + 1) * sizeof *s->defs);
    s->depths = ir_frame_depths(c->arena, fn);
    s->left = bitset_alloc(c->arena, input_objs(fn) + 1);
    s->later = bitset_alloc(c->arena, (input_objs(fn) + 1) * c->tasks->box_words * 64);
    if (s->changes == nullptr || s->defs == nullptr || s->depths == nullptr ||
        s->left == nullptr || s->later == nullptr || !find_given(c, s)) {
        return false;
    }
    memset(s->defs, 0xFF, ((size_t)fn->nvalues + 1) * sizeof *s->defs);
    for (uint32_t i = 0; i < fn->insts.len; i++) {
        if (fn->insts.items[i].result < fn->nvalues) {
            s->defs[fn->insts.items[i].result] = i;
        }
        if (!flow_changes(&s->flow, i, &s->changes[i])) {
            return false;
        }
        for (size_t k = 0; k < s->changes[i].len; k++) {
            if (!array_push(c->arena, &s->changed, s->changes[i].items[k])) {
                return false;
            }
        }
    }
    if (s->changed.len > 0) {
        qsort(s->changed.items, s->changed.len, sizeof *s->changed.items, compare_changed);
        size_t n = 1;
        for (size_t i = 1; i < s->changed.len; i++) {
            if (compare_changed(&s->changed.items[n - 1], &s->changed.items[i]) != 0) {
                s->changed.items[n++] = s->changed.items[i];
            }
        }
        s->changed.len = n;
    }
    for (uint32_t b = 0; b < fn->blocks.len; b++) {
        const ir_block_t *block = &fn->blocks.items[b];
        uint32_t depth = s->depths[b];
        for (uint32_t i = block->first_inst; i < block->first_inst + block->inst_count; i++) {
            const ir_inst_t *in = &fn->insts.items[i];
            if (in->op == IR_JOIN_FRAME_ENTER) {
                depth++;
            } else if (in->op == IR_JOIN_FRAME_EXIT && depth > 0) {
                depth--;
            }
            size_t at = 0;
            uint32_t callee = UINT32_MAX;
            while ((callee = callee_of(c, &s->flow, in, &at)) != UINT32_MAX) {
                if ((in->op == IR_SPAWN || c->starters[callee] != nullptr) &&
                    !add_site(c, s, b, i, depth, callee)) {
                    return false;
                }
            }
        }
    }
    return true;
}

/* ---- Tasks that go on after a function returned ---- */

/* True if a task still has what `obj` of an input of `callee` is, after that returned. */
static bool is_left(const copies_t *c, uint32_t callee, uint32_t obj) {
    return c->starters[callee] != nullptr && bitset_test(c->starters[callee]->left, obj);
}

/* True if `callee` may return what `obj` of an input of it is, or something with that in it. */
static bool is_returned(const copies_t *c, uint32_t callee, uint32_t obj) {
    return bitset_test(c->returned[callee], obj);
}

/* Finds what the function `id` may return of what its inputs are. */
static bool find_returned(copies_t *c, uint32_t id) {
    const summary_t *sum = &c->tasks->fns[id];
    uint32_t n = input_objs(&c->mod->fns.items[id]);
    size_t words = bitset_words((size_t)n + 1);
    uint64_t *returned = bitset_alloc(c->arena, (size_t)n + 1);
    if (returned == nullptr) {
        return false;
    }
    (void)bitset_or(returned, sum->ret, words);
    (void)bitset_or(returned, sum->ret_in, words);
    for (bool more = true; more;) {
        more = false;
        for (uint32_t obj = 0; obj < n; obj++) {
            if (bitset_test(returned, obj)) {
                /* With an input goes what is within it, also what the function put there. */
                more |= bitset_set(returned, obj | 1);
                more |= bitset_or(returned, &sum->stores[obj * words], words);
            }
        }
    }
    c->returned[id] = returned;
    return true;
}

/* Adds the inputs of the function that a task at `site` may have after it returned. */
static bool add_left(copies_t *c, starter_t *s, const site_t *site) {
    const ir_inst_t *in = &s->flow.fn->insts.items[site->inst];
    bool any = false;
    for (uint32_t obj = 0; obj < input_objs(&c->mod->fns.items[site->callee]); obj++) {
        bool own = in->op == IR_SPAWN && site->soon_ends;
        bool inner = is_left(c, site->callee, obj) &&
                     (in->op == IR_SPAWN ? site->ever_ends : site->soon_ends);
        if (!own && !inner) {
            continue;
        }
        const objset_t *given = flow_given(&s->flow, in, site->callee, obj);
        for (uint32_t i = 0; i < given->len; i++) {
            any |= given->items[i] < input_objs(s->flow.fn) &&
                   bitset_set(s->left, given->items[i]);
        }
    }
    return any;
}

/*
 * True if a box in `obj` of one of the types in `boxes` may be changed after the function of `s`
 * returned. Adds those types to `out`, if that is not null.
 */
static bool changes_later(const copies_t *c, const starter_t *s, uint32_t obj,
                          const uint64_t *boxes, uint64_t *out) {
    bool is_input = obj < input_objs(s->flow.fn);
    if (!is_input && !bitset_test(s->given, obj)) {
        return false;
    }
    /* The callers may do anything with what they get. */
    uint64_t any = 0;
    for (size_t i = 0; i < c->tasks->box_words; i++) {
        uint64_t later = is_input ? s->later[obj * c->tasks->box_words + i] & boxes[i] : boxes[i];
        any |= later;
        if (out != nullptr) {
            out[i] |= later;
        }
    }
    return any != 0;
}

/* Adds what this function or its callers may change later of the inputs of the call at `site`. */
static bool add_later(copies_t *c, starter_t *s, const site_t *site) {
    starter_t *callee = c->starters[site->callee];
    const ir_inst_t *in = &s->flow.fn->insts.items[site->inst];
    /* What a task gets changes only before it is done, and then it got a copy. */
    if (callee == nullptr || in->op == IR_SPAWN) {
        return false;
    }
    size_t words = c->tasks->box_words;
    uint64_t *found = c->found;
    bool any = false;
    for (uint32_t obj = 0; obj < input_objs(callee->flow.fn); obj++) {
        if (!bitset_test(callee->left, obj)) {
            continue;
        }
        const ir_fn_t *fn = callee->flow.fn;
        const uint64_t *boxes = boxes_of(c, fn->slots.items[input_slot(fn, obj / 2)].type, obj);
        const objset_t *given = flow_given(&s->flow, in, site->callee, obj);
        memset(found, 0, words * sizeof *found);
        for (uint32_t i = 0; i < given->len; i++) {
            (void)changed_in(s, site->soon, given->items[i], boxes, found);
            if (site->soon_ends) {
                (void)changes_later(c, s, given->items[i], boxes, found);
            }
        }
        any |= bitset_or(&callee->later[obj * words], found, words);
    }
    return any;
}

static void find_later(copies_t *c) {
    for (bool more = true; more;) {
        more = false;
        for (uint32_t i = 0; i < c->tasks->norder; i++) {
            starter_t *s = c->starters[c->tasks->order[i]];
            for (size_t k = 0; s != nullptr && k < s->sites.len; k++) {
                more |= add_left(c, s, &s->sites.items[k]);
            }
        }
    }
    for (bool more = true; more;) {
        more = false;
        for (uint32_t i = c->tasks->norder; i-- > 0;) {
            starter_t *s = c->starters[c->tasks->order[i]];
            for (size_t k = 0; s != nullptr && k < s->sites.len; k++) {
                more |= add_later(c, s, &s->sites.items[k]);
            }
        }
    }
}

/* ---- Copies ---- */

/* True if a value of `type` has a box itself that is in `boxes`. */
static bool has_box_in(const copies_t *c, type_id_t type, const uint64_t *boxes) {
    const uint64_t *direct = direct_of(c->tasks, type);
    for (size_t i = 0; i < c->tasks->box_words; i++) {
        if ((direct[i] & boxes[i]) != 0) {
            return true;
        }
    }
    return false;
}

/* True if the task started at `site` needs a copy of its input `i`. */
static bool needs_copy(copies_t *c, starter_t *s, const site_t *site, uint32_t i) {
    const ir_inst_t *in = &s->flow.fn->insts.items[site->inst];
    ir_val_t v = s->flow.fn->args.items[in->spawn.arg_start + i];
    if (v >= s->flow.fn->nvalues || !has_box_in(c, s->flow.types[v], c->copied)) {
        return false;
    }
    for (uint32_t obj = 2 * i; obj < 2 * i + 2; obj++) {
        bool left = is_left(c, site->callee, obj);
        const uint64_t *boxes = boxes_of(c, s->flow.types[v], obj);
        const objset_t *given = flow_given(&s->flow, in, site->callee, obj);
        for (uint32_t k = 0; k < given->len; k++) {
            uint32_t o = given->items[k];
            /* What was made in the call that starts the task is its own. */
            if (!bitset_test(s->flow.shared, o)) {
                continue;
            }
            if (c->which == TASK_COPIES_ALWAYS ||
                changed_in(s, site->soon, o, boxes, nullptr) ||
                (site->soon_ends && changes_later(c, s, o, boxes, nullptr)) ||
                (left && (changed_in(s, site->ever, o, boxes, nullptr) ||
                          (site->ever_ends && changes_later(c, s, o, boxes, nullptr))))) {
                return true;
            }
        }
    }
    return false;
}

/* True if the task started at `site` may return a list or map that others have too. */
static bool returns_shared(copies_t *c, starter_t *s, const site_t *site) {
    const ir_inst_t *in = &s->flow.fn->insts.items[site->inst];
    const ir_fn_t *task = &c->mod->fns.items[site->callee];
    if (!has_box_in(c, task->return_type, c->copied)) {
        return false;
    }
    for (uint32_t obj = 0; obj < input_objs(task); obj++) {
        const objset_t *given = is_returned(c, site->callee, obj)
                                    ? flow_given(&s->flow, in, site->callee, obj)
                                    : nullptr;
        for (uint32_t k = 0; given != nullptr && k < given->len; k++) {
            if (bitset_test(s->flow.shared, given->items[k])) {
                return true;
            }
        }
    }
    return false;
}

/* Adds the types of handles that are in `type`, or in what a kept function captured. */
static void add_handles(copies_t *c, type_id_t type, bool *seen) {
    const type_table_t *types = c->mod->types;
    if (seen[type]) {
        return;
    }
    seen[type] = true;
    if (type_is_task(types, type)) {
        (void)bitset_set(c->handles, c->tasks->box_of[type]);
        c->any_handles = true;
    }
    type_id_t part = TYPE_NONE;
    for (uint32_t i = 0; (part = tasks_part_of(c->mod, type, i)) != TYPE_NONE; i++) {
        add_handles(c, part, seen);
    }
    for (size_t i = 0; i < c->tasks->kept.len && type_is_closure(types, type); i++) {
        if (c->tasks->kept.items[i].type == type) {
            const ir_fn_t *fn = &c->mod->fns.items[c->tasks->kept.items[i].fn];
            for (uint32_t k = 0; k < fn->ncaptures; k++) {
                add_handles(c, fn->slots.items[fn->captures[k]].type, seen);
            }
        }
    }
}

/*
 * True if the result of `in` has to be copied: it waits for a task whose handle other tasks may
 * have too, so they may get the same lists.
 */
static bool is_shared_result(const copies_t *c, const ir_inst_t *in) {
    if ((in->op != IR_JOIN && in->op != IR_JOIN_FRAME_EXIT) || in->result == IR_VAL_NONE ||
        in->type >= c->mod->types->types.len || !has_box_in(c, in->type, c->copied)) {
        return false;
    }
    if (c->which == TASK_COPIES_ALWAYS) {
        return true;
    }
    return in->op == IR_JOIN ? has_box_in(c, in->aux_type, c->handles) : c->any_handles;
}

/* Finds the types that IR_COPY copies, and those of the handles that tasks get. */
static bool find_types(copies_t *c) {
    const type_table_t *types = c->mod->types;
    size_t n = types->types.len;
    c->copied = bitset_alloc(c->arena, (size_t)c->tasks->nboxes + 1);
    c->handles = bitset_alloc(c->arena, (size_t)c->tasks->nboxes + 1);
    c->found = bitset_alloc(c->arena, (size_t)c->tasks->nboxes + 1);
    bool *seen = arena_alloc_zeroed(c->arena, n + 1);
    if (c->copied == nullptr || c->handles == nullptr || c->found == nullptr || seen == nullptr) {
        return false;
    }
    for (type_id_t type = 0; type < n; type++) {
        if (type_is_list(types, type) || type_is_map(types, type)) {
            (void)bitset_set(c->copied, c->tasks->box_of[type]);
        }
    }
    bool captured = c->which == TASK_COPIES_ALWAYS;
    for (uint32_t i = 0; i < c->tasks->norder; i++) {
        const ir_fn_t *fn = &c->mod->fns.items[c->tasks->order[i]];
        for (size_t k = 0; k < fn->insts.len; k++) {
            const ir_inst_t *in = &fn->insts.items[k];
            uint32_t target = ir_inst_target(in);
            if (in->op == IR_SYNC) {
                add_handles(c, in->aux_type, seen);
            }
            if ((in->op != IR_CLOSURE_NEW && in->op != IR_SPAWN) || target >= c->mod->fns.len) {
                continue;
            }
            const ir_fn_t *g = &c->mod->fns.items[target];
            for (uint32_t j = 0; j < g->ncaptures; j++) {
                type_id_t type = g->slots.items[g->captures[j]].type;
                if (in->op == IR_SPAWN) {
                    add_handles(c, type, seen);
                } else {
                    captured |= has_box_in(c, type, c->copied);
                }
            }
        }
    }
    for (type_id_t type = 0; type < n && captured; type++) {
        if (type_is_closure(types, type)) {
            (void)bitset_set(c->copied, c->tasks->box_of[type]);
        }
    }
    return true;
}

/* True if IR_COPY has to copy what a function captured in a value of `type`. */
static bool has_captures(const copies_t *c, type_id_t type, bool *seen) {
    const type_table_t *types = c->mod->types;
    if (seen[type]) {
        return false;
    }
    seen[type] = true;
    if (type_is_closure(types, type) || type_fn_captures(types, type)) {
        return has_box_in(c, type, c->copied);
    }
    type_id_t part = TYPE_NONE;
    for (uint32_t i = 0; (part = tasks_part_of(c->mod, type, i)) != TYPE_NONE; i++) {
        if (has_captures(c, part, seen)) {
            return true;
        }
    }
    return false;
}

/* Notes that a value of `type` is copied. */
static bool note_copied(copies_t *c, type_id_t type) {
    bool *seen = arena_alloc_zeroed(c->arena, c->mod->types->types.len + 1);
    if (seen == nullptr) {
        return false;
    }
    c->mod->copies_captures = c->mod->copies_captures || has_captures(c, type, seen);
    return true;
}

/* Adds an IR_COPY of `operand` to `insts`, for what `in` is for. */
static bool add_copy(copies_t *c, ir_inst_array_t *insts, const ir_inst_t *in, type_id_t type,
                     ir_val_t operand, ir_val_t result) {
    ir_inst_t copy = {.op = IR_COPY,
                      .tok_op = TOK_EOF,
                      .type = type,
                      .aux_type = TYPE_NONE,
                      .node = in->node,
                      .result = result,
                      .unop = {.operand = operand}};
    return note_copied(c, type) && array_push(c->arena, insts, copy);
}

/* An argument of an IR_SPAWN that needs a copy. */
typedef struct copy_arg_t {
    uint32_t inst;
    uint32_t arg;
} copy_arg_t;

typedef array_t(copy_arg_t) copy_arg_array_t;

/* Writes the instructions of `fn` anew, with copies for `args` and of shared results. */
static bool add_copies(copies_t *c, ir_fn_t *fn, const copy_arg_array_t *args,
                       const type_id_t *types) {
    ir_inst_array_t insts = {0};
    size_t next = 0;
    if (!array_reserve(c->arena, &insts, fn->insts.len + args->len + 1)) {
        return false;
    }
    for (size_t b = 0; b < fn->blocks.len; b++) {
        ir_block_t *block = &fn->blocks.items[b];
        uint32_t first = (uint32_t)insts.len;
        for (uint32_t i = block->first_inst; i < block->first_inst + block->inst_count; i++) {
            ir_inst_t in = fn->insts.items[i];
            for (; next < args->len && args->items[next].inst == i; next++) {
                ir_val_t *arg = &fn->args.items[in.spawn.arg_start + args->items[next].arg];
                ir_val_t copy = fn->nvalues++;
                if (!add_copy(c, &insts, &in, types[*arg], *arg, copy)) {
                    return false;
                }
                if (next + 1 < args->len && args->items[next + 1].inst == i) {
                    insts.items[insts.len - 1].flags |= IR_F_COPY_MORE;
                }
                *arg = copy;
            }
            bool shared = is_shared_result(c, &in);
            ir_val_t result = in.result;
            if (shared) {
                in.result = fn->nvalues++;
            }
            if (!array_push(c->arena, &insts, in) ||
                (shared && !add_copy(c, &insts, &in, in.type, in.result, result))) {
                return false;
            }
        }
        block->first_inst = first;
        block->inst_count = (uint32_t)insts.len - first;
    }
    fn->insts = insts;
    return true;
}

bool tasks_copy(tasks_t *t, ir_module_t *mod, task_copies_t which) {
    arena_t *arena = t->arena;
    copies_t c = {.arena = arena, .mod = mod, .which = which, .tasks = t};
    if (!find_types(&c) || !find_starters(&c) || !find_same(&c)) {
        return false;
    }
    c.returned = arena_alloc_zeroed(arena, (mod->fns.len + 1) * sizeof *c.returned);
    if (c.returned == nullptr) {
        return false;
    }
    for (uint32_t i = 0; i < c.tasks->norder; i++) {
        starter_t *s = c.starters[c.tasks->order[i]];
        if (!find_returned(&c, c.tasks->order[i]) || (s != nullptr && !find_sites(&c, s))) {
            return false;
        }
    }
    find_later(&c);
    /* First all decisions, as they need the functions as they are. */
    copy_arg_array_t *args = arena_alloc_zeroed(arena, (mod->fns.len + 1) * sizeof *args);
    if (args == nullptr) {
        return false;
    }
    for (uint32_t i = 0; i < c.tasks->norder; i++) {
        starter_t *s = c.starters[c.tasks->order[i]];
        for (size_t k = 0; s != nullptr && k < s->sites.len; k++) {
            const site_t *site = &s->sites.items[k];
            const ir_inst_t *in = &s->flow.fn->insts.items[site->inst];
            /* Else each result is copied where something waits for it. */
            if (in->op == IR_SPAWN && which == TASK_COPIES_NEEDED && returns_shared(&c, s, site)) {
                ir_fn_t *task = &mod->fns.items[site->callee];
                task->owns_result = true;
                if (!note_copied(&c, task->return_type)) {
                    return false;
                }
            }
            for (uint32_t a = 0; in->op == IR_SPAWN && a < in->spawn.arg_count; a++) {
                copy_arg_t one = {.inst = site->inst, .arg = a};
                if (needs_copy(&c, s, site, a) &&
                    !array_push(arena, &args[s->flow.fn->id], one)) {
                    return false;
                }
            }
        }
    }
    for (uint32_t i = 0; i < c.tasks->norder; i++) {
        uint32_t id = c.tasks->order[i];
        ir_fn_t *fn = &mod->fns.items[id];
        bool any = args[id].len > 0;
        for (size_t k = 0; k < fn->insts.len && !any; k++) {
            any = is_shared_result(&c, &fn->insts.items[k]);
        }
        if (any && !add_copies(&c, fn, &args[id],
                               c.starters[id] != nullptr ? c.starters[id]->flow.types : nullptr)) {
            return false;
        }
    }
    return true;
}
