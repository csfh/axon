/*
 * ir/tasks/internal.h - Where lists and maps go, as ir/tasks/flow.c finds it.
 *
 * Words used here
 * ---------------
 * - A box is what a value refers to, and what it is changed through by all who have it: a list
 *   or a map, and here also a task and a kept function. Each type of a box has a number.
 * - An object stands for boxes that this looks at together. For each input of a function
 *   (parameters, then what it captured) there are two: the boxes that the caller's value has
 *   itself, and those within them. Besides, each instruction that makes boxes has one.
 */

#ifndef AXON_IR_TASKS_INTERNAL_H
#define AXON_IR_TASKS_INTERNAL_H

#include "ir/bitset.h"
#include "ir/tasks.h"

/* A function changes a box that it was given. */
typedef struct change_t {
    uint32_t obj;    /* an object of an input */
    uint32_t box;    /* the type of the box, by number */
    uint32_t inst;   /* what does it: a change itself, or a call of `callee` */
    uint32_t callee; /* or UINT32_MAX */
    uint32_t next;   /* the change in `callee`, by index */
} change_t;

typedef array_t(change_t) change_array_t;

/* What callers of a function have to know. The sets are of objects of its inputs. */
typedef struct summary_t {
    change_array_t changes;
    uint64_t *ret;       /* boxes that the result may have itself */
    uint64_t *ret_in;    /* and those that may be within new ones in it */
    bool ret_new;        /* the result may have new boxes */
    uint64_t *stores;    /* for each object of an input, a set of what may be put into it */
    uint64_t *new_in;    /* the objects of inputs that new boxes may be put into */
} summary_t;

/* A function that is kept as a value of the type `type`, so calls of one may be calls of it. */
typedef struct kept_t {
    type_id_t type;
    uint32_t fn;
} kept_t;

typedef array_t(kept_t) kept_array_t;

/* What does not change from function to function. */
typedef struct tasks_t {
    arena_t *arena;
    const ir_module_t *mod;

    uint32_t nboxes;
    size_t box_words;
    uint32_t *box_of;  /* the number of the box with that type id, or UINT32_MAX */
    uint64_t *direct;  /* for each type id, the boxes that a value has itself */
    uint64_t *within;  /* and those within them */

    summary_t *fns;
    kept_array_t kept;
    uint32_t *order;   /* the functions that can run, what is called before what calls it */
    uint32_t norder;
} tasks_t;

/* The boxes that a value of `type` has itself, as bits, and those within them. */
static inline uint64_t *direct_of(const tasks_t *t, type_id_t type) {
    return &t->direct[type * t->box_words];
}

static inline uint64_t *within_of(const tasks_t *t, type_id_t type) {
    return &t->within[type * t->box_words];
}

/* The parameters of `fn` and what it captured. */
static inline uint32_t count_inputs(const ir_fn_t *fn) {
    return fn->nparams + fn->ncaptures;
}

static inline ir_slot_id_t input_slot(const ir_fn_t *fn, uint32_t i) {
    return i < fn->nparams ? fn->params[i] : fn->captures[i - fn->nparams];
}

/* A set of objects, in order. Nearly all have one or two. */
typedef struct objset_t {
    uint32_t *items;
    uint32_t len;
    uint32_t cap;
} objset_t;

/* Where boxes are in one function. */
typedef struct flow_t {
    tasks_t *t;
    arena_t *arena; /* for this function only */
    const ir_fn_t *fn;
    const uint64_t *same;     /* see flow_run_same() */
    bool is_turn;             /* see flow_run_turn() */
    const uint64_t *from_in;  /* for that: the inputs that may be from inside */
    const uint64_t *from_out; /* and those that may be from outside */
    uint32_t ninputs;
    uint32_t nobjs;
    uint32_t *obj_of;   /* the object of an instruction, or UINT32_MAX */
    uint64_t *kinds;    /* for each object, the numbers of the boxes it stands for */
    type_id_t *types;   /* of each value */
    objset_t *vals;     /* for each value, the objects that it may have itself */
    objset_t *inside;   /* for each object, those that may be within it */
    objset_t *built;    /* those that were within it from the start, or null (flow_run_turn) */
    objset_t named;     /* the objects that were in a variable */
    uint64_t *shared;   /* those that not only the call has which they are made in, as bits */
    uint32_t *state_of; /* where a slot is in `states`, or UINT32_MAX if it is set once */
    uint32_t nstates;
    objset_t *slots;    /* for each slot that is set once, what it may have */
    objset_t *states;   /* for each block and each other slot, what that may have at its start */
    objset_t *now;      /* the same, where the walk is */
    objset_t given;     /* what an object of an input is here, for the call at hand */
    objset_t here;
    objset_t reached;   /* what flow_reach() found */
    uint64_t *seen;
    bool changed;
    bool oom;
} flow_t;

/*
 * The kept function that `in` calls, or IR_VAL_NONE. One that goes to C counts as called there: C
 * may do so at once, and what it gets from C has no lists or maps.
 */
static inline ir_val_t kept_callee(const ir_inst_t *in) {
    return in->op == IR_CALL_INDIRECT ? in->call_indirect.callee
           : in->op == IR_C_FN        ? in->unop.operand
                                      : IR_VAL_NONE;
}

/* The argument `i` of `in`, an IR_CCALL, if it is a list that C may change, or IR_VAL_NONE. */
ir_val_t flow_c_list(const flow_t *f, const ir_inst_t *in, uint32_t i);

/* The types that a value or box of `type` is made of, one after the other, or TYPE_NONE. */
type_id_t tasks_part_of(const ir_module_t *mod, type_id_t type, uint32_t i);

/* True if something in `mod` starts a task or uses a sync value. */
bool tasks_any(const ir_module_t *mod);

/* Finds the functions that can run and the types of boxes. Returns false when out of memory. */
[[nodiscard]] bool tasks_begin(tasks_t *t, arena_t *arena, const ir_module_t *mod);

/* Fills in `t->fns`. Returns false when out of memory. */
[[nodiscard]] bool tasks_summarize(tasks_t *t);

/* Follows the boxes in one function. Returns false when out of memory. */
[[nodiscard]] bool flow_run(flow_t *f, tasks_t *t, arena_t *arena, uint32_t fn_id);

/* The same where inputs may be the same list, as with f(xs, xs): `same` has a set of objects of
 * inputs for each object of an input. This adds nothing to the summary of the function. */
[[nodiscard]] bool flow_run_same(flow_t *f, tasks_t *t, arena_t *arena, uint32_t fn_id,
                                 const uint64_t *same);

/* The same for one that may run in a turn, with `built`. What is put into a new list or map may
 * be a copy then, which the object of that list or map also stands for. `in` and `out` have a
 * bit for each input that may be from that side of the sync value. */
[[nodiscard]] bool flow_run_turn(flow_t *f, tasks_t *t, arena_t *arena, uint32_t fn_id,
                                 const uint64_t *in, const uint64_t *out);

/* Boxes that change: those of the type `box` that `obj` stands for. */
typedef struct changed_t {
    uint32_t obj;
    uint32_t box;
} changed_t;

typedef array_t(changed_t) changed_array_t;

/* Adds to `out` what the instruction `inst` changes. Returns false when out of memory. */
[[nodiscard]] bool flow_changes(flow_t *f, uint32_t inst, changed_array_t *out);

/* Sets `f->reached` to all that is within the objects of `src`, however deep. */
void flow_reach(flow_t *f, const objset_t *src);

/* What the value `v` may be. */
static inline const objset_t *flow_val(const flow_t *f, ir_val_t v) {
    return &f->vals[v];
}

/*
 * The objects here that `obj` of an input of `callee` stands for, when `in` calls or starts it.
 * The set is only valid until the next call of this.
 */
const objset_t *flow_given(flow_t *f, const ir_inst_t *in, uint32_t callee, uint32_t obj);

/* The value that `in` gives to input `i` of what it calls or starts, or IR_VAL_NONE. */
ir_val_t flow_input(const flow_t *f, const ir_inst_t *in, uint32_t callee, uint32_t i);

/* True if `obj` may be a box of the type with number `box`. */
static inline bool flow_may_be(const flow_t *f, uint32_t obj, uint32_t box) {
    return bitset_test(&f->kinds[obj * f->t->box_words], box);
}

/* True if `v` in `fn` is what a sync value has inside, given at the start of a turn. */
bool tasks_is_turn_start(const ir_fn_t *fn, ir_val_t v);

/* Has functions in `mod` that run in a turn with a sync value copy what they put in or take out
 * (ir/tasks/sync.c). Comes before tasks_copy(). Returns false when out of memory. */
[[nodiscard]] bool tasks_copy_in_turns(tasks_t *t, ir_module_t *mod);

/* Makes the copies `which` in `mod`, that of `t`. Returns false when out of memory. */
[[nodiscard]] bool tasks_copy(tasks_t *t, ir_module_t *mod, task_copies_t which);

#endif
