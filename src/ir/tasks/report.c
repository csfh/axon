/*
 * ir/tasks/report.c - Errors for tasks that change lists and maps from outside, and for turns with
 * sync values that may never end.
 */

#include "ir/tasks/internal.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "cheader/cheader.h"
#include "modules/loader.h"

/* The longest name of what is changed that a message says in full. */
static constexpr size_t MAX_NAME = 64;

/* An instruction that a task runs, or that starts it. */
typedef struct step_t {
    uint32_t fn;
    uint32_t inst;
    ir_val_t boxes; /* what has the list or map that is changed */
    uint32_t box;   /* its type, by number */
} step_t;

typedef array_t(step_t) step_array_t;

typedef struct report_t {
    arena_t *arena;
    const ir_module_t *mod;
    check_t *check;
    diag_array_t *diags;
    tasks_t tasks;
} report_t;

static const ir_inst_t *inst_of(const report_t *r, step_t step) {
    return &r->mod->fns.items[step.fn].insts.items[step.inst];
}

/* What changes the list or map in the instruction `in`, which does so itself. */
static ir_val_t changed_by(const report_t *r, const ir_fn_t *fn, const ir_inst_t *in,
                           uint32_t box) {
    switch (in->op) {
    case IR_CCALL:
        /* The first list with elements of that type which C may change. */
        for (uint32_t i = 0; i < in->ccall.arg_count; i++) {
            ir_val_t v = fn->args.items[in->ccall.arg_start + i];
            for (size_t k = 0; k < fn->insts.len; k++) {
                const ir_inst_t *def = &fn->insts.items[k];
                if (def->result == v && r->tasks.box_of[def->type] == box &&
                    !c_is_const(r->mod->c, r->mod->c->fns.items[in->ccall.fn].params[i].type)) {
                    return v;
                }
            }
        }
        return IR_VAL_NONE;
    case IR_LIST_SET:
        return in->list_set.list;
    case IR_MAP_PUT:
    case IR_MAP_REMOVE:
    case IR_MAP_SEED:
        return in->map_op.map;
    default:
        return in->binop.lhs;
    }
}

/* The way from the instruction that starts a task to what changes something. */
static bool find_steps(report_t *r, flow_t *f, uint32_t spawn, const change_t *change,
                       step_array_t *steps) {
    uint32_t fn = f->fn->id;
    uint32_t inst = spawn;
    uint32_t callee = f->fn->insts.items[spawn].spawn.target;
    for (;;) {
        /* `flow_input` only needs to know the function. */
        flow_t at = {.t = f->t, .fn = &r->mod->fns.items[fn]};
        ir_val_t boxes = flow_input(&at, &at.fn->insts.items[inst], callee, change->obj / 2);
        step_t call = {.fn = fn, .inst = inst, .boxes = boxes, .box = change->box};
        if (!array_push(r->arena, steps, call)) {
            return false;
        }
        fn = callee;
        inst = change->inst;
        callee = change->callee;
        if (callee == UINT32_MAX) {
            step_t last = {.fn = fn,
                           .inst = inst,
                           .boxes = changed_by(r, &r->mod->fns.items[fn],
                                               &r->mod->fns.items[fn].insts.items[inst],
                                               change->box),
                           .box = change->box};
            return array_push(r->arena, steps, last);
        }
        change = &f->t->fns[callee].changes.items[change->next];
    }
}

/* True if `node` is in a file of the program, not of the standard library. */
static bool is_own(const report_t *r, node_id_t node) {
    const module_graph_t *mods = r->check->names.mods;
    if (node == NODE_NONE || mods == nullptr) {
        return node != NODE_NONE;
    }
    for (size_t i = 0; i < mods->file_spans.len; i++) {
        const mod_src_span_t *span = &mods->file_spans.items[i];
        if (node >= span->node_lo && node < span->node_hi) {
            return span->mod_id >= mods->modules.len || !mods->modules.items[span->mod_id].is_std;
        }
    }
    return true;
}

/* The name of a field of a shape, or an empty one. */
static str_t field_name(const ir_module_t *mod, shape_id_t id, uint32_t index) {
    if (id < mod->shapes->len) {
        const shape_member_array_t *members = &mod->shapes->items[id].members;
        for (size_t i = 0; i < members->len; i++) {
            if (members->items[i].kind == MEMBER_FIELD && members->items[i].field_index == index) {
                return members->items[i].name;
            }
        }
    }
    return (str_t){0};
}

/* Writes how the source calls the value `v` to `out`, or returns false if it has no name. */
static bool name_value(const ir_module_t *mod, const ir_fn_t *fn, ir_val_t v, char *out,
                       size_t size, uint32_t depth) {
    const ir_inst_t *in = nullptr;
    for (size_t i = 0; i < fn->insts.len && in == nullptr; i++) {
        in = fn->insts.items[i].result == v ? &fn->insts.items[i] : nullptr;
    }
    if (v >= fn->nvalues || in == nullptr || depth > 4) {
        return false;
    }
    int wrote = -1;
    size_t len = 0;
    switch (in->op) {
    case IR_LOAD_SLOT: {
        const ir_slot_t *slot = &fn->slots.items[in->slot_op.slot];
        if (slot->name.len == 0) {
            return false;
        }
        wrote = snprintf(out, size, "%.*s", (int)slot->name.len, slot->name.ptr);
        break;
    }
    case IR_FIELD_GET: {
        str_t field = field_name(mod, in->field_get.shape, in->field_get.field_index);
        if (field.len == 0 ||
            !name_value(mod, fn, in->field_get.base, out, size, depth + 1)) {
            return false;
        }
        /* The receiver of a method is '.', and its field '.name'. */
        len = strcmp(out, ".") == 0 ? 0 : strlen(out);
        wrote = snprintf(out + len, size - len, ".%.*s", (int)field.len, field.ptr);
        break;
    }
    case IR_LIST_GET:
        if (!name_value(mod, fn, in->binop.lhs, out, size, depth + 1)) {
            return false;
        }
        len = strlen(out);
        wrote = snprintf(out + len, size - len, "[..]");
        break;
    default:
        return false;
    }
    return wrote > 0 && (size_t)wrote < size - len;
}

/* Adds a note under the last error. */
static bool add_note(report_t *r, node_id_t node, const char *message) {
    diag_array_t one = {0};
    return types_report(r->arena, &one, r->check->ast, node, "%s", message) &&
           array_push(r->arena, &r->check->notes,
                      ((check_note_t){.diag = r->diags->len - 1, .note = one.items[0]}));
}

/* Adds the note that `fn` is called at `node`. */
static bool add_call_note(report_t *r, node_id_t node, uint32_t fn_id) {
    const ir_fn_t *fn = &r->mod->fns.items[fn_id];
    char text[160];
    if (fn->name.len > 0) {
        snprintf(text, sizeof text, "in %.*s, called here", (int)fn->name.len, fn->name.ptr);
    } else {
        snprintf(text, sizeof text, "in <fn#%" PRIu32 ">, called here", fn->node);
    }
    return add_note(r, node, text);
}

/* Adds notes to the last error, which is at `at` of `steps`, from there back to `first`. */
static bool add_notes(report_t *r, const step_array_t *steps, size_t at, size_t first) {
    uint32_t notes = 0;
    for (size_t i = at; i-- > first;) {
        const ir_inst_t *in = inst_of(r, steps->items[i]);
        uint32_t next = steps->items[i + 1].fn;
        /* What only passes on arguments is not in the source. */
        if (r->mod->fns.items[steps->items[i].fn].is_task_call_wrapper ||
            notes >= CHECK_MAX_NOTES) {
            continue;
        }
        notes++;
        if (!(in->op == IR_SPAWN ? add_note(r, in->node, "in a task, started here")
                                 : add_call_note(r, in->node, next))) {
            return false;
        }
    }
    /* And if that is in the standard library, on to where the program calls it. */
    const fn_instance_t *inst = check_instance(r->check, steps->items[0].fn);
    node_id_t started = inst_of(r, steps->items[0])->node;
    while (inst != nullptr && !is_own(r, started) && inst->caller != INSTANCE_NONE &&
           notes < CHECK_MAX_NOTES) {
        started = inst->called_at;
        if (is_own(r, started)) {
            return add_call_note(r, started, inst->id);
        }
        inst = check_instance(r->check, inst->caller);
    }
    return true;
}

/* The last of `steps` that is not in the standard library. */
static size_t find_place(const report_t *r, const step_array_t *steps) {
    size_t at = steps->len - 1;
    while (at > 0 && !is_own(r, inst_of(r, steps->items[at])->node)) {
        at--;
    }
    return at;
}

/* Reports the change at the end of `steps`, once for each place. */
static bool report_steps(report_t *r, const step_array_t *steps) {
    size_t at = find_place(r, steps);
    step_t step = steps->items[at];
    node_id_t node = inst_of(r, step)->node;
    char name[MAX_NAME + 8] = "'";
    if (name_value(r->mod, &r->mod->fns.items[step.fn], step.boxes, name + 1, MAX_NAME, 0)) {
        strcat(name, "'");
    } else {
        bool is_map = false;
        for (type_id_t id = 0; id < r->mod->types->types.len; id++) {
            if (r->tasks.box_of[id] == step.box) {
                is_map = type_get(r->mod->types, id)->kind == TYPE_KIND_MAP;
            }
        }
        strcpy(name, is_map ? "this map" : "this list");
    }
    size_t before = r->diags->len;
    if (!types_report(r->arena, r->diags, r->check->ast, node,
                      "a task cannot change %s, because others may use it at the same time; "
                      "keep it in sync.from(..)",
                      name)) {
        return false;
    }
    const diag_t *diag = &r->diags->items[before];
    for (size_t i = 0; i < before; i++) {
        const diag_t *other = &r->diags->items[i];
        if (other->offset == diag->offset && strcmp(other->message, diag->message) == 0) {
            r->diags->len = before;
            return true;
        }
    }
    return add_notes(r, steps, at, 0);
}

/*
 * True if a value of `type` has a pointer of C in it, also one that a kept function captured. What
 * is in a sync value does not count. `seen` has a bit for each type that was looked at.
 */
static bool has_c_ptr(const report_t *r, type_id_t type, uint64_t *seen) {
    const type_table_t *types = r->mod->types;
    if (type >= types->types.len || bitset_test(seen, type)) {
        return false;
    }
    bitset_set(seen, type);
    if (type_is_c_ptr(types, type)) {
        return true;
    }
    if (type_is_c_bytes(types, type)) {
        return c_has_pointer(types->c, type_get(types, type)->c_type);
    }
    for (size_t i = 0; i < r->tasks.kept.len; i++) {
        const ir_fn_t *fn = &r->mod->fns.items[r->tasks.kept.items[i].fn];
        for (uint32_t c = 0; r->tasks.kept.items[i].type == type && c < fn->ncaptures; c++) {
            if (has_c_ptr(r, fn->slots.items[fn->captures[c]].type, seen)) {
                return true;
            }
        }
    }
    type_id_t part = TYPE_NONE;
    for (uint32_t i = 0; (part = tasks_part_of(r->mod, type, i)) != TYPE_NONE; i++) {
        if (has_c_ptr(r, part, seen)) {
            return true;
        }
    }
    return false;
}

/* The node in `fn` that first reads input `i`, or NODE_NONE. */
static node_id_t find_use(const ir_fn_t *fn, uint32_t i) {
    for (size_t k = 0; k < fn->insts.len; k++) {
        const ir_inst_t *in = &fn->insts.items[k];
        if (in->op == IR_LOAD_SLOT && in->slot_op.slot == input_slot(fn, i)) {
            return in->node;
        }
    }
    return NODE_NONE;
}

/* Reports the pointers of C that the task gets that `inst` of `f->fn` starts. */
static bool report_c_ptrs(report_t *r, const flow_t *f, uint32_t inst) {
    const ir_inst_t *in = &f->fn->insts.items[inst];
    const ir_fn_t *task = &r->mod->fns.items[in->spawn.target];
    for (uint32_t i = 0; i < count_inputs(task); i++) {
        type_id_t type = task->slots.items[input_slot(task, i)].type;
        uint64_t *seen = bitset_alloc(r->arena, r->mod->types->types.len + 1);
        if (seen == nullptr) {
            return false;
        }
        if (!has_c_ptr(r, type, seen)) {
            continue;
        }
        char name[MAX_NAME] = "";
        ir_val_t given = flow_input(f, in, in->spawn.target, i);
        bool named = name_value(r->mod, f->fn, given, name, sizeof name, 0);
        bool is_whole = type_is_c_ptr(r->mod->types, type);
        /* What only passes on arguments is not in the source. */
        node_id_t use = task->is_task_call_wrapper ? NODE_NONE : find_use(task, i);
        step_array_t steps = {0};
        step_t first = {.fn = f->fn->id, .inst = inst, .boxes = IR_VAL_NONE, .box = UINT32_MAX};
        if (!array_push(r->arena, &steps, first) ||
            !types_report(r->arena, r->diags, r->check->ast, use != NODE_NONE ? use : in->node,
                          "a task cannot use %s%s%s%s from outside, because others may use it at "
                          "the same time; keep it in sync.from(..)",
                          is_whole ? "the C pointer" : "a C pointer in",
                          named ? " '" : is_whole ? "" : " a value", name, named ? "'" : "") ||
            (use != NODE_NONE && !add_note(r, in->node, "in a task, started here")) ||
            !add_notes(r, &steps, 0, 0)) {
            return false;
        }
    }
    return true;
}

/* Reports what the tasks change that `fn_id` starts, and which pointers of C they get. */
static bool report_fn(report_t *r, arena_t *scratch, uint32_t fn_id) {
    const ir_fn_t *fn = &r->mod->fns.items[fn_id];
    bool starts = false;
    for (size_t i = 0; i < fn->insts.len && !starts; i++) {
        starts = fn->insts.items[i].op == IR_SPAWN;
    }
    flow_t f;
    arena_reset(scratch);
    if (!starts) {
        return true;
    }
    if (!flow_run(&f, &r->tasks, scratch, fn_id)) {
        return false;
    }
    for (uint32_t i = 0; i < fn->insts.len; i++) {
        const ir_inst_t *in = &fn->insts.items[i];
        if (in->op != IR_SPAWN || in->spawn.target >= r->mod->fns.len) {
            continue;
        }
        if (!report_c_ptrs(r, &f, i)) {
            return false;
        }
        const change_array_t *changes = &r->tasks.fns[in->spawn.target].changes;
        for (size_t c = 0; c < changes->len; c++) {
            const change_t *change = &changes->items[c];
            const objset_t *given = flow_given(&f, in, in->spawn.target, change->obj);
            bool outside = false;
            for (uint32_t k = 0; k < given->len && !outside; k++) {
                outside = flow_may_be(&f, given->items[k], change->box) &&
                          bitset_test(f.shared, given->items[k]);
            }
            step_array_t steps = {0};
            if (outside && (!find_steps(r, &f, i, change, &steps) || !report_steps(r, &steps))) {
                return false;
            }
        }
    }
    return true;
}

/* What `in` does that may wait for another task, or null. */
static const char *waits_by(const ir_inst_t *in) {
    switch (in->op) {
    case IR_SPAWN:
        return "start a task";
    case IR_JOIN:
        return "wait for a task";
    case IR_SYNC:
        return in->sync.op == SYNC_START ? "use a sync value" : nullptr;
    default:
        return nullptr;
    }
}

/* Finds the way from the last of `steps`, a call of `fn`, to something that may wait. */
static bool find_wait(report_t *r, uint32_t fn_id, bool *seen, step_array_t *steps, bool *found) {
    const ir_fn_t *fn = &r->mod->fns.items[fn_id];
    if (seen[fn_id]) {
        return true;
    }
    seen[fn_id] = true;
    for (uint32_t i = 0; i < fn->insts.len && !*found; i++) {
        const ir_inst_t *in = &fn->insts.items[i];
        bool calls = in->op == IR_CALL && in->call.target < r->mod->fns.len;
        if (waits_by(in) == nullptr && !calls) {
            continue;
        }
        step_t step = {.fn = fn_id, .inst = i, .boxes = IR_VAL_NONE, .box = UINT32_MAX};
        if (!array_push(r->arena, steps, step)) {
            return false;
        }
        *found = waits_by(in) != nullptr;
        if (!*found && !find_wait(r, in->call.target, seen, steps, found)) {
            return false;
        }
        steps->len -= *found ? 0 : 1;
    }
    return true;
}

/* Reports what may wait in the functions that `fn_id` runs in a turn with a sync value. */
static bool report_turns(report_t *r, uint32_t fn_id) {
    const ir_fn_t *fn = &r->mod->fns.items[fn_id];
    for (uint32_t i = 0; i < fn->insts.len; i++) {
        const ir_inst_t *in = &fn->insts.items[i];
        if (in->op != IR_CALL || in->call.target >= r->mod->fns.len || in->call.arg_count != 1 ||
            !tasks_is_turn_start(fn, fn->args.items[in->call.arg_start])) {
            continue;
        }
        bool *seen = arena_alloc_zeroed(r->arena, r->mod->fns.len + 1);
        step_array_t steps = {0};
        step_t first = {.fn = fn_id, .inst = i, .boxes = IR_VAL_NONE, .box = UINT32_MAX};
        bool found = false;
        if (seen == nullptr || !array_push(r->arena, &steps, first) ||
            !find_wait(r, in->call.target, seen, &steps, &found)) {
            return false;
        }
        if (!found) {
            continue;
        }
        size_t at = find_place(r, &steps);
        if (!types_report(r->arena, r->diags, r->check->ast, inst_of(r, steps.items[at])->node,
                          "a function that 'use' or 'change' runs cannot %s, because tasks could "
                          "then wait for each other forever",
                          waits_by(inst_of(r, steps.items[steps.len - 1]))) ||
            !add_notes(r, &steps, at, 1)) {
            return false;
        }
    }
    return true;
}

bool ir_check_tasks(arena_t *arena, ir_module_t *mod, check_t *check, task_copies_t copies,
                    diag_array_t *diags) {
    /* Other code can come in with what functions captured before that. */
    mod->copies_captures = copies == TASK_COPIES_ALWAYS;
    size_t errors = diags->len;
    if (!tasks_any(mod)) {
        return true;
    }
    report_t r = {.arena = arena, .mod = mod, .check = check, .diags = diags};
    arena_t *scratch = arena_create(256 * 1024);
    bool ok = scratch != nullptr && tasks_begin(&r.tasks, arena, mod) &&
              tasks_summarize(&r.tasks);
    for (uint32_t i = 0; i < r.tasks.norder && ok; i++) {
        ok = report_fn(&r, scratch, r.tasks.order[i]) && report_turns(&r, r.tasks.order[i]);
    }
    if (scratch != nullptr) {
        arena_destroy(scratch);
    }
    if (ok && diags->len == errors && copies != TASK_COPIES_NONE) {
        ok = tasks_copy_in_turns(&r.tasks, mod) && tasks_copy(&r.tasks, mod, copies);
    }
    return ok;
}
