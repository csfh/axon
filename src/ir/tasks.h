/*
 * ir/tasks.h - Keeps tasks from changing lists and maps that others use.
 *
 * Lists and maps are passed on by reference, to tasks too. So a task may read those it got,
 * but only change what it made itself, or what was made in the call that starts it. Runs right
 * after `ir_lower()`, while each instruction still knows its place in the source.
 *
 * It follows lists and maps from where they are made, through variables, fields, other lists,
 * calls and kept functions (ir/tasks/flow.c), and reports each place where a task changes one
 * from outside (ir/tasks/report.c). Others may still change what a task reads, so it gets a
 * copy where that can happen (ir/tasks/copy.c).
 */

#ifndef AXON_IR_TASKS_H
#define AXON_IR_TASKS_H

#include "ir/ir.h"
#include "types/check.h"

/* Which copies tasks get. */
typedef enum : uint8_t {
    TASK_COPIES_NONE,   /* only check */
    TASK_COPIES_NEEDED, /* of what may change later */
    TASK_COPIES_ALWAYS, /* also of what nothing in `mod` changes, as other code can come in */
} task_copies_t;

/*
 * Appends an error to `diags` for each place in `mod` where a task changes a list or map from
 * outside, and the calls that lead there to the notes of `check`.
 *
 * If there is none, it has tasks keep the lists and maps that they get as they were when they
 * started: puts IR_COPY before the start of a task on what may be changed while it may still
 * run, and sets `owns_result` of tasks that may return what others have too.
 *
 * Does nothing if no task is started. Returns false when out of memory.
 */
[[nodiscard]] bool ir_check_tasks(arena_t *arena, ir_module_t *mod, check_t *check,
                                  task_copies_t copies, diag_array_t *diags);

#endif
