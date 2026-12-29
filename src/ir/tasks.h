/*
 * ir/tasks.h - Keeps tasks from changing lists and maps that others use.
 *
 * Lists and maps are passed on by reference, to tasks too. So a task may read those it got,
 * but only change what it made itself, or what was made in the call that starts it. Runs right
 * after `ir_lower()`, while each instruction still knows its place in the source.
 *
 * It follows lists and maps from where they are made, through variables, fields, other lists,
 * calls and kept functions (ir/tasks/flow.c), and reports each place where a task changes one
 * from outside (ir/tasks/report.c).
 */

#ifndef XO_IR_TASKS_H
#define XO_IR_TASKS_H

#include "ir/ir.h"
#include "types/check.h"

/*
 * Appends an error to `diags` for each place in `mod` where a task changes a list or map from
 * outside, and the calls that lead there to the notes of `check`. Does nothing if no task is
 * started. Returns false when out of memory.
 */
[[nodiscard]] bool ir_check_tasks(arena_t *arena, const ir_module_t *mod, check_t *check,
                                  diag_array_t *diags);

#endif
