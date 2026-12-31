/*
 * ir/bounds/range.c - Pass 2: Range `for-in` loop versioning with support for
 * monotonic secondary cursors (e.g. `i` in `quicksort.axon`'s `partition`).
 *
 * Matches the preheader (`cur <= end`), `for.body` (optionally multi-block),
 * `for.latch` (`cur < end`), and `for.inc` (`cur = cur + 1`), and copies the loop. In
 * the copy, the list reads and writes that the guards in front of it cover are marked
 * `IR_F_UNCHECKED`. Covered are lists that the loop leaves as they are (a slot, a field,
 * or a row like `a[i]` while `j` runs), if the index is one of:
 *
 *   - the loop variable:  (ui64)cur < len && (ui64)end < len
 *   - with something fixed added or taken away, like `j - 1`, `i * w + j` or `n - j`. It
 *     goes up or down by one per round, so it is in between its values in the first and
 *     the last round, unless it wraps around, which makes the last one the smaller one:
 *                         (ui64)first <= (ui64)last && (ui64)last < len
 *   - something fixed:    (ui64)index < len
 *   - the remainder of the second by something fixed, with or without something fixed
 *     added, like `(i + k) % n` or `y * w + i % n`: `base + n - 1 < len`, if `n` is more
 *     than 0 and the rest is never negative
 *   - a secondary cursor `c`: a distinct slot of the loop variable's type that is owned
 *     outside the loop body, incremented exactly once in an acyclic block inside
 *     `loop_bbs` via `c = c + 1` (and never written anywhere else in `loop_bbs`), and
 *     used as an index only before that increment can run. One extra guard `c == cur`
 *     then proves by induction that on every iteration (before `c` is incremented)
 *     `lo <= c <= cur <= end < xs.len`.
 *
 * If a guard fails, the loop runs as it was, with all its checks. A read that not every
 * round gets to may be out of bounds without harm (`? i > 0 { xs[i - 1] }`), so the
 * guards for those are in front of a second copy, which falls back to the first one.
 *
 * The loops inside a copy get copies of their own, but not those inside the loop that a
 * copy falls back to: the number of copies would double with each loop around it.
 */

#include "ir/bounds/range.h"

#include <string.h>

/* With more to check before a loop than this, the rest is checked in the loop. */
static constexpr size_t MAX_CHECKS = 16;

typedef array_t(bool) block_flag_array_t;

/* Matches the block in front of a range loop, which ends in `cur <= end`. */
static bool match_preheader(const ir_fn_t *fn, ir_block_id_t b, range_loop_t *loop) {
    const ir_block_t *pre = &fn->blocks.items[b];
    if (!pre->has_term || pre->term.kind != IR_TERM_COND_BR || pre->inst_count < 3 ||
        pre->term.target >= fn->blocks.len || pre->term.else_bb >= fn->blocks.len) {
        return false;
    }
    const ir_block_t *body = &fn->blocks.items[pre->term.target];
    if (!bounds_is_label(body, "for.body") && !bounds_is_label(body, "ver.for.body")) {
        /* Skips `presize` `for.pre` headers. */
        return false;
    }
    const ir_inst_t *cmp = &fn->insts.items[pre->first_inst + pre->inst_count - 1];
    const ir_inst_t *end = cmp - 1;
    const ir_inst_t *cur = cmp - 2;
    if (cmp->op != IR_BINOP || cmp->tok_op != TOK_LT_EQ || pre->term.cond != cmp->result ||
        end->op != IR_LOAD_SLOT || cur->op != IR_LOAD_SLOT || cmp->binop.lhs != cur->result ||
        cmp->binop.rhs != end->result || !type_is_int(cmp->aux_type) ||
        cur->type != cmp->aux_type || end->type != cmp->aux_type ||
        cur->slot_op.slot >= fn->slots.len || end->slot_op.slot >= fn->slots.len ||
        cur->slot_op.slot == end->slot_op.slot) {
        return false;
    }
    *loop = (range_loop_t){
        .body = pre->term.target,
        .latch = UINT32_MAX,
        .inc = UINT32_MAX,
        .exit = pre->term.else_bb,
        .nblocks = fn->blocks.len,
        .type = cmp->aux_type,
        .var = {.cur = cur->slot_op.slot, .idx = UINT32_MAX},
        .end = end->slot_op.slot,
    };
    loop->broken = loop->exit;
    const ir_block_t *exit = &fn->blocks.items[loop->exit];
    if (bounds_is_label(exit, "for.done") || bounds_is_label(exit, "ver.for.done")) {
        /* From while.c: goes back to the condition of the loop. */
        loop->broken = fn->blocks.items[exit->term.target].term.else_bb;
    }
    return true;
}

static bool is_latch(const ir_fn_t *fn, const range_loop_t *loop, ir_block_id_t b) {
    const ir_block_t *blk = &fn->blocks.items[b];
    return (bounds_is_label(blk, "for.latch") || bounds_is_label(blk, "ver.for.latch")) &&
           blk->has_term && blk->term.kind == IR_TERM_COND_BR &&
           blk->term.else_bb == loop->exit && blk->inst_count == 3;
}

/* Collects the blocks from the body up to the latch. False if it is no such loop. */
static bool collect_blocks(arena_t *arena, const ir_fn_t *fn, ir_block_id_t pre,
                           range_loop_t *loop, bool *oom) {
    loop->in_set = arena_alloc_zeroed(arena, loop->nblocks * sizeof(bool));
    if (loop->in_set == nullptr || !array_push(arena, &loop->blocks, loop->body)) {
        *oom = true;
        return false;
    }
    loop->in_set[loop->body] = true;
    for (size_t i = 0; i < loop->blocks.len; i++) {
        const ir_block_t *blk = &fn->blocks.items[loop->blocks.items[i]];
        if (blk->has_term && blk->term.kind == IR_TERM_RET) {
            loop->leaves_early = true;
        }
        ir_block_id_t succs[2];
        uint32_t n = bounds_successors(blk, succs);
        for (uint32_t s = 0; s < n; s++) {
            ir_block_id_t t = succs[s];
            if (t >= loop->nblocks || t == pre) {
                return false;
            }
            if (t == loop->exit || t == loop->broken) {
                loop->leaves_early = true;
            } else if (is_latch(fn, loop, t)) {
                if (loop->latch != UINT32_MAX && loop->latch != t) {
                    return false;
                }
                loop->latch = t;
            } else if (!loop->in_set[t]) {
                loop->in_set[t] = true;
                if (!array_push(arena, &loop->blocks, t)) {
                    *oom = true;
                    return false;
                }
            }
        }
    }
    return loop->latch != UINT32_MAX;
}

/* Matches `cur < end` in the latch, and then `cur = cur + 1` and back to the body. */
static bool match_latch(arena_t *arena, const ir_fn_t *fn, range_loop_t *loop, bool *oom) {
    const ir_block_t *latch = &fn->blocks.items[loop->latch];
    const ir_inst_t *cur = &fn->insts.items[latch->first_inst];
    const ir_inst_t *end = cur + 1;
    const ir_inst_t *cmp = cur + 2;
    loop->inc = latch->term.target;
    if (cur->op != IR_LOAD_SLOT || cur->slot_op.slot != loop->var.cur ||
        end->op != IR_LOAD_SLOT || end->slot_op.slot != loop->end || cmp->op != IR_BINOP ||
        cmp->tok_op != TOK_LT || cmp->binop.lhs != cur->result ||
        cmp->binop.rhs != end->result || latch->term.cond != cmp->result ||
        loop->inc >= loop->nblocks || loop->in_set[loop->inc]) {
        return false;
    }
    const ir_block_t *inc = &fn->blocks.items[loop->inc];
    if ((!bounds_is_label(inc, "for.inc") && !bounds_is_label(inc, "ver.for.inc")) ||
        !inc->has_term || inc->term.kind != IR_TERM_BR || inc->term.target != loop->body ||
        inc->inst_count != 4) {
        return false;
    }
    const ir_inst_t *load = &fn->insts.items[inc->first_inst];
    const ir_inst_t *one = load + 1;
    const ir_inst_t *add = load + 2;
    const ir_inst_t *store = load + 3;
    if (load->op != IR_LOAD_SLOT || load->slot_op.slot != loop->var.cur ||
        one->op != IR_CONST_INT || one->ival != 1 || add->op != IR_BINOP ||
        add->tok_op != TOK_PLUS || add->binop.lhs != load->result ||
        add->binop.rhs != one->result || store->op != IR_STORE_SLOT ||
        store->slot_op.slot != loop->var.cur || store->slot_op.val != add->result) {
        return false;
    }
    loop->in_set[loop->latch] = true;
    loop->in_set[loop->inc] = true;
    if (!array_push(arena, &loop->blocks, loop->latch) ||
        !array_push(arena, &loop->blocks, loop->inc)) {
        *oom = true;
        return false;
    }
    return true;
}

/* True if the body is the only block of the loop that is entered from outside. */
static bool has_one_entry(const ir_fn_t *fn, const range_loop_t *loop) {
    for (size_t p = 0; p < loop->nblocks; p++) {
        ir_block_id_t succs[2];
        uint32_t n = loop->in_set[p] ? 0 : bounds_successors(&fn->blocks.items[p], succs);
        for (uint32_t s = 0; s < n; s++) {
            if (succs[s] < loop->nblocks && loop->in_set[succs[s]] && succs[s] != loop->body) {
                return false;
            }
        }
    }
    return true;
}

/* The one place in the loop, outside of `inc`, where `slot` is written, or false. */
static bool find_only_write(const ir_fn_t *fn, const range_loop_t *loop, ir_slot_id_t slot,
                            ir_block_id_t *bb, uint32_t *at) {
    uint32_t writes = 0;
    for (size_t i = 0; i < loop->blocks.len; i++) {
        const ir_block_t *blk = &fn->blocks.items[loop->blocks.items[i]];
        for (uint32_t k = 0; k < blk->inst_count && loop->blocks.items[i] != loop->inc; k++) {
            if (bounds_slot_is_written(&fn->insts.items[blk->first_inst + k], slot)) {
                *bb = loop->blocks.items[i];
                *at = k;
                writes++;
            }
        }
    }
    return writes == 1;
}

static bool is_written(const ir_fn_t *fn, const range_loop_t *loop, ir_slot_id_t slot) {
    ir_block_id_t bb = UINT32_MAX;
    uint32_t at = 0;
    return find_only_write(fn, loop, slot, &bb, &at) || bb != UINT32_MAX;
}

/*
 * Finds the loop variable, which the body first sets to `cur`, if there is one: a `while`
 * loop reads `cur` itself. False if the loop writes `cur` or `end` anywhere else.
 */
static bool match_var(const ir_fn_t *fn, range_loop_t *loop) {
    if (is_written(fn, loop, loop->var.cur) || is_written(fn, loop, loop->end)) {
        return false;
    }
    const ir_block_t *body = &fn->blocks.items[loop->body];
    for (uint32_t k = 0; k < body->inst_count; k++) {
        const ir_inst_t *in = &fn->insts.items[body->first_inst + k];
        if (in->op == IR_STORE_SLOT &&
            bounds_trace_load_slot(fn, body->first_inst, k, in->slot_op.val) == loop->var.cur) {
            ir_block_id_t bb = UINT32_MAX;
            uint32_t at = 0;
            if (find_only_write(fn, loop, in->slot_op.slot, &bb, &at)) {
                loop->var.idx = in->slot_op.slot;
            }
            return true;
        }
        if (in->op != IR_SCOPE_ENTER && in->op != IR_REGION_ENTER &&
            !(in->op == IR_LOAD_SLOT && in->slot_op.slot == loop->var.cur)) {
            /* From here on, something may read the slot as the last round left it. */
            return true;
        }
    }
    return true;
}

static bool match_loop(arena_t *arena, const ir_fn_t *fn, ir_block_id_t pre, range_loop_t *loop,
                       bool *oom) {
    return match_preheader(fn, pre, loop) && collect_blocks(arena, fn, pre, loop, oom) &&
           match_latch(arena, fn, loop, oom) && has_one_entry(fn, loop) && match_var(fn, loop);
}

bool bounds_runs_every_round(arena_t *arena, const ir_fn_t *fn, const range_loop_t *loop,
                             ir_block_id_t b, bool *oom) {
    if (loop->leaves_early) {
        return false;
    }
    if (b == loop->body) {
        return true;
    }
    /* Looks for a way from the body to the latch around `b`. */
    bool *seen = arena_alloc_zeroed(arena, loop->nblocks * sizeof(bool));
    block_id_array_t todo = {0};
    if (seen == nullptr || !array_push(arena, &todo, loop->body)) {
        *oom = true;
        return false;
    }
    seen[b] = true;
    seen[loop->body] = true;
    for (size_t i = 0; i < todo.len; i++) {
        ir_block_id_t succs[2];
        uint32_t n = bounds_successors(&fn->blocks.items[todo.items[i]], succs);
        for (uint32_t s = 0; s < n; s++) {
            if (succs[s] == loop->latch) {
                return false;
            }
            if (!seen[succs[s]]) {
                seen[succs[s]] = true;
                if (!array_push(arena, &todo, succs[s])) {
                    *oom = true;
                    return false;
                }
            }
        }
    }
    return true;
}

/*
 * True if slot `s`, read in block `b` at instruction `k`, is a cursor that is not ahead of
 * the loop variable there. The plan remembers it, as not used yet.
 */
static bool is_cursor(arena_t *arena, const ir_fn_t *fn, const range_loop_t *loop,
                      ir_slot_id_t s, ir_block_id_t b, uint32_t k, copy_plan_t *plan, bool *oom) {
    if (s == loop->end || s >= fn->slots.len) {
        return false;
    }
    size_t c = 0;
    while (c < plan->cursors.len && plan->cursors.items[c].slot != s) {
        c++;
    }
    if (c == plan->cursors.len) {
        cursor_info_t info = {0};
        if (!bounds_check_monotonic_cursor(arena, fn, &loop->blocks, loop->in_set, loop->nblocks,
                                           loop->latch, loop->inc, s, loop->type, &info, oom)) {
            return false;
        }
        if (!array_push(arena, &plan->cursors, info)) {
            *oom = true;
            return false;
        }
    }
    cursor_info_t *info = &plan->cursors.items[c];
    bool before_inc = b == info->inc_bb
                          ? k < info->inc_off
                          : !bounds_reachable_in_body(arena, fn, loop->in_set, loop->nblocks,
                                                      info->inc_bb, b, loop->latch, loop->inc,
                                                      oom);
    return !*oom && before_inc;
}

bool bounds_add_guard(arena_t *arena, const ir_fn_t *fn, const range_loop_t *loop, guard_t g,
                      copy_plan_t *plan, bool *oom) {
    for (size_t i = 0; i < plan->guards.len; i++) {
        const guard_t *have = &plan->guards.items[i];
        if (have->kind == g.kind && have->has_base == g.has_base &&
            (g.kind >= VALUE_POSITIVE || bounds_expr_same(fn, loop->var, have->list, g.list)) &&
            (g.kind == INDEX_VAR || bounds_expr_same(fn, loop->var, have->index, g.index)) &&
            (!g.has_base || bounds_expr_same(fn, loop->var, have->base, g.base))) {
            return true;
        }
    }
    if (plan->guards.len >= MAX_CHECKS) {
        return false;
    }
    if (!array_push(arena, &plan->guards, g)) {
        *oom = true;
        return false;
    }
    plan->any_moving |= g.kind != INDEX_FIXED && g.kind != VALUE_POSITIVE;
    return true;
}

/* Adds guards for the list reads and divisions that `e` consists of, and marks the reads. */
static bool add_inner_guards(arena_t *arena, const ir_fn_t *fn, const range_loop_t *loop,
                             ir_block_id_t b, bounds_expr_t e, copy_plan_t *plan, bool *oom) {
    inst_id_array_t traps = {0};
    if (!bounds_expr_traps(arena, fn, e, &traps, oom)) {
        return false;
    }
    for (size_t i = 0; i < traps.len; i++) {
        uint32_t at = traps.items[i];
        const ir_inst_t *in = &fn->insts.items[at];
        bool is_get = in->op == IR_LIST_GET;
        guard_t g = {
            .list = {.first = e.first, .before = at, .val = in->binop.lhs},
            .index = {.first = e.first, .before = at, .val = in->binop.rhs},
            .index_type = is_get ? in->aux_type : in->type,
            .kind = is_get ? INDEX_FIXED : VALUE_POSITIVE,
        };
        if (!bounds_add_guard(arena, fn, loop, g, plan, oom)) {
            return false;
        }
        inst_mark_t mark = {.orig_bb = b, .offset = at - e.first};
        if (is_get && !array_push(arena, &plan->marks, mark)) {
            *oom = true;
            return false;
        }
    }
    return true;
}

/* Adds what must hold for `w`, the index of `g`, to be at most `base + mod - 1`. */
static bool add_wrapped_guards(arena_t *arena, const ir_fn_t *fn, const range_loop_t *loop,
                               const wrapped_expr_t *w, copy_plan_t *plan, bool *oom) {
    guard_t moving = {.index = w->moving, .index_type = TYPE_I64,
                      .kind = w->step > 0 ? VALUE_UP : VALUE_DOWN};
    guard_t base = {.index = w->base, .index_type = TYPE_I64, .kind = VALUE_NATURAL};
    return bounds_add_guard(arena, fn, loop, moving, plan, oom) &&
           (!w->has_base || bounds_add_guard(arena, fn, loop, base, plan, oom));
}

/*
 * Adds the read or write at instruction `k` of block `b` to the plan, if guards can cover
 * it. With `all`, that is also if not every round gets to it.
 */
static void plan_access(arena_t *arena, const ir_module_t *mod, const ir_fn_t *fn,
                        const range_loop_t *loop, const loop_writes_t *writes, ir_block_id_t b,
                        uint32_t k, bool all, copy_plan_t *plan, bool *oom) {
    const ir_block_t *blk = &fn->blocks.items[b];
    const ir_inst_t *in = &fn->insts.items[blk->first_inst + k];
    if ((in->op != IR_LIST_GET && in->op != IR_LIST_SET) || (in->flags & IR_F_UNCHECKED) != 0) {
        return;
    }
    bool is_get = in->op == IR_LIST_GET;
    guard_t g = {
        .list = {.first = blk->first_inst, .before = blk->first_inst + k,
                 .val = is_get ? in->binop.lhs : in->list_set.list},
        .index = {.first = blk->first_inst, .before = blk->first_inst + k,
                  .val = is_get ? in->binop.rhs : in->list_set.index},
        .index_type = is_get ? in->aux_type : in->list_set.index_type,
    };
    if (!bounds_expr_is_fixed(fn, writes, g.list)) {
        return;
    }
    wrapped_expr_t wrapped = {0};
    ir_slot_id_t list_slot = bounds_trace_load_slot(fn, g.list.first, k, g.list.val);
    ir_slot_id_t index_slot = bounds_trace_load_slot(fn, g.index.first, k, g.index.val);
    bool same_type = g.index_type == loop->type;
    if (list_slot != UINT32_MAX && !type_is_list(mod->types, fn->slots.items[list_slot].type)) {
        return;
    }
    if (same_type && index_slot != UINT32_MAX &&
        (index_slot == loop->var.cur || index_slot == loop->var.idx ||
         is_cursor(arena, fn, loop, index_slot, b, k, plan, oom))) {
        g.kind = INDEX_VAR;
    } else if (bounds_expr_is_fixed(fn, writes, g.index)) {
        g.kind = INDEX_FIXED;
    } else if (!same_type) {
        return;
    } else {
        int step = bounds_expr_step(fn, writes, loop->var, g.index);
        g.kind = step > 0 ? INDEX_UP : INDEX_DOWN;
        if (step == 0) {
            if (!bounds_expr_wrapped(fn, writes, loop->var, g.index, &wrapped)) {
                return;
            }
            g.kind = INDEX_WRAPPED;
        }
    }
    if (*oom) {
        return;
    }
    bool no_new = false;
    if (list_slot == UINT32_MAX || g.kind != INDEX_VAR) {
        /* What a loop inside this one repeats is up to the guards of that loop. */
        if (bounds_reachable_in_body(arena, fn, loop->in_set, loop->nblocks, b, b, loop->latch,
                                     loop->inc, oom) || *oom) {
            return;
        }
        no_new = !all && !bounds_runs_every_round(arena, fn, loop, b, oom);
    }
    copy_plan_t before = *plan;
    bool planned = add_inner_guards(arena, fn, loop, b, g.list, plan, oom) &&
                   add_inner_guards(arena, fn, loop, b, g.index, plan, oom);
    if (planned && g.kind == INDEX_WRAPPED) {
        planned = add_wrapped_guards(arena, fn, loop, &wrapped, plan, oom);
        g.index = wrapped.mod;
        g.base = wrapped.base;
        g.has_base = wrapped.has_base;
    }
    planned = planned && bounds_add_guard(arena, fn, loop, g, plan, oom);
    if (no_new && !*oom && (!planned || plan->guards.len > before.guards.len)) {
        /* A read that not every round gets to is only covered by what is asked anyway. */
        *plan = before;
        plan->left_out = true;
        return;
    }
    if (!planned) {
        return;
    }
    if (!array_push(arena, &plan->marks, ((inst_mark_t){.orig_bb = b, .offset = k}))) {
        *oom = true;
    }
    for (size_t i = 0; i < plan->cursors.len; i++) {
        plan->cursors.items[i].used |= plan->cursors.items[i].slot == index_slot;
    }
}

static bool plan_copy(arena_t *arena, const ir_module_t *mod, const ir_fn_t *fn,
                      const range_loop_t *loop, const loop_writes_t *writes, bool all,
                      copy_plan_t *plan, bool *oom) {
    for (size_t i = 0; i < loop->blocks.len; i++) {
        ir_block_id_t b = loop->blocks.items[i];
        if (b == loop->latch || b == loop->inc) {
            continue;
        }
        for (uint32_t k = 0; k < fn->blocks.items[b].inst_count; k++) {
            plan_access(arena, mod, fn, loop, writes, b, k, all, plan, oom);
            if (*oom) {
                return false;
            }
        }
    }
    return true;
}

/* A side of a guard's comparison: the index when slot `at` is the loop variable, or the length. */
static ir_val_t emit_index(arena_t *arena, ir_fn_t *fn, const range_loop_t *loop,
                           const guard_t *g, ir_slot_id_t at, bool *oom) {
    ir_val_t v = g->kind == INDEX_VAR
                     ? bounds_emit_inst(arena, fn, (ir_inst_t){
                           .op = IR_LOAD_SLOT, .tok_op = TOK_EOF, .type = loop->type,
                           .aux_type = TYPE_NONE, .slot_op = {.slot = at},
                       }, true, oom)
                     : bounds_expr_emit(arena, fn, g->index, loop->var, at, oom);
    return bounds_emit_to_ui64(arena, fn, v, g->index_type, oom);
}

static ir_val_t emit_len(arena_t *arena, ir_fn_t *fn, const range_loop_t *loop, const guard_t *g,
                         bool *oom) {
    if (g->of_rows) {
        return bounds_emit_inst(arena, fn, (ir_inst_t){
            .op = IR_LOAD_SLOT, .tok_op = TOK_EOF, .type = TYPE_UI64, .aux_type = TYPE_NONE,
            .slot_op = {.slot = g->shortest},
        }, true, oom);
    }
    type_id_t type = fn->insts.items[bounds_expr_def(fn, g->list)].type;
    ir_val_t list = bounds_expr_emit(arena, fn, g->list, loop->var, loop->var.cur, oom);
    ir_val_t len = bounds_emit_inst(arena, fn, (ir_inst_t){
        .op = IR_LIST_LEN, .tok_op = TOK_EOF, .type = TYPE_I64, .aux_type = type,
        .unop = {.operand = list},
    }, true, oom);
    return bounds_emit_to_ui64(arena, fn, len, TYPE_I64, oom);
}

bool bounds_end_guard(arena_t *arena, ir_fn_t *fn, uint32_t first, ir_val_t lhs,
                      token_kind_t op, ir_val_t rhs, type_id_t type, ir_block_id_t fail,
                      bool *oom) {
    ir_val_t ok = bounds_emit_inst(arena, fn, (ir_inst_t){
        .op = IR_BINOP, .tok_op = op, .type = TYPE_BOOL, .aux_type = type,
        .binop = {.lhs = lhs, .rhs = rhs},
    }, true, oom);
    ir_block_t blk = {
        .label = "ver.guard",
        .first_inst = first,
        .inst_count = (uint32_t)fn->insts.len - first,
        .has_term = true,
        .term = {.kind = IR_TERM_COND_BR, .cond = ok,
                 .target = (ir_block_id_t)(fn->blocks.len + 1), .else_bb = fail},
    };
    if (*oom || !array_push(arena, &fn->blocks, blk)) {
        *oom = true;
        return false;
    }
    return true;
}

ir_val_t bounds_emit_int(arena_t *arena, ir_fn_t *fn, uint64_t v, type_id_t type, bool *oom) {
    return bounds_emit_inst(arena, fn, (ir_inst_t){
        .op = IR_CONST_INT, .tok_op = TOK_EOF, .type = type, .aux_type = TYPE_NONE, .ival = v,
    }, true, oom);
}

/* Asks whether the index when slot `at` is the loop variable, a value, is more than `than`. */
static bool emit_more_than(arena_t *arena, ir_fn_t *fn, const range_loop_t *loop,
                           const guard_t *g, ir_slot_id_t at, uint64_t than, ir_block_id_t fail,
                           bool *oom) {
    uint32_t first = (uint32_t)fn->insts.len;
    ir_val_t v = bounds_expr_emit(arena, fn, g->index, loop->var, at, oom);
    ir_val_t least = bounds_emit_int(arena, fn, than, g->index_type, oom);
    return bounds_end_guard(arena, fn, first, v, TOK_GT, least, g->index_type, fail, oom);
}

/* `base + mod - 1`, of two that are not negative and more than 0: fits in 64 bits. */
static ir_val_t emit_wrapped_max(arena_t *arena, ir_fn_t *fn, const range_loop_t *loop,
                                 const guard_t *g, bool *oom) {
    ir_val_t max = bounds_expr_emit(arena, fn, g->index, loop->var, loop->end, oom);
    ir_val_t one = bounds_emit_int(arena, fn, 1, TYPE_I64, oom);
    ir_inst_t sum = {.op = IR_BINOP, .tok_op = TOK_MINUS, .type = TYPE_I64,
                     .aux_type = TYPE_I64, .binop = {.lhs = max, .rhs = one}};
    max = bounds_emit_inst(arena, fn, sum, true, oom);
    if (g->has_base) {
        sum.tok_op = TOK_PLUS;
        sum.binop.lhs = max;
        sum.binop.rhs = bounds_expr_emit(arena, fn, g->base, loop->var, loop->end, oom);
        max = bounds_emit_inst(arena, fn, sum, true, oom);
    }
    return bounds_emit_to_ui64(arena, fn, max, TYPE_I64, oom);
}

bool bounds_emit_guard(arena_t *arena, ir_fn_t *fn, const range_loop_t *loop, const guard_t *g,
                       ir_block_id_t fail, bool *oom) {
    /* The slots that are the loop variable in the rounds with the smallest and largest index. */
    bool down = g->kind == INDEX_DOWN || g->kind == VALUE_DOWN;
    ir_slot_id_t low = down ? loop->end : loop->var.cur;
    ir_slot_id_t high = down ? loop->var.cur : loop->end;
    if (g->kind == VALUE_POSITIVE || g->kind == VALUE_NATURAL) {
        return emit_more_than(arena, fn, loop, g, high, g->kind == VALUE_POSITIVE ? 0 : UINT64_MAX,
                              fail, oom);
    }
    uint32_t first = (uint32_t)fn->insts.len;
    if (g->kind == INDEX_VAR) {
        ir_val_t v = emit_index(arena, fn, loop, g, low, oom);
        ir_val_t len = emit_len(arena, fn, loop, g, oom);
        if (!bounds_end_guard(arena, fn, first, v, TOK_LT, len, TYPE_UI64, fail, oom)) {
            return false;
        }
    } else if (g->kind != INDEX_FIXED && g->kind != INDEX_WRAPPED) {
        ir_val_t v = emit_index(arena, fn, loop, g, low, oom);
        ir_val_t w = emit_index(arena, fn, loop, g, high, oom);
        if (!bounds_end_guard(arena, fn, first, v, TOK_LT_EQ, w, TYPE_UI64, fail, oom)) {
            return false;
        }
    }
    if (g->kind == VALUE_UP || g->kind == VALUE_DOWN) {
        return emit_more_than(arena, fn, loop, g, high, UINT64_MAX, fail, oom);
    }
    first = (uint32_t)fn->insts.len;
    ir_val_t v = g->kind == INDEX_WRAPPED ? emit_wrapped_max(arena, fn, loop, g, oom)
                                          : emit_index(arena, fn, loop, g, high, oom);
    ir_val_t len = emit_len(arena, fn, loop, g, oom);
    return bounds_end_guard(arena, fn, first, v, TOK_LT, len, TYPE_UI64, fail, oom);
}

/*
 * Makes the planned copy and the guards in front of it, which go to `*entry` if one fails.
 * Then sets `*entry` to the first guard.
 */
static bool make_copy(arena_t *arena, ir_fn_t *fn, const range_loop_t *loop,
                      const copy_plan_t *plan, ir_block_id_t *entry, bool *oom) {
    ir_block_id_t fast_bb = UINT32_MAX;
    if (!bounds_clone_loop_unchecked(arena, fn, &loop->blocks, &plan->marks, &fast_bb, oom)) {
        return false;
    }
    ir_block_id_t first_guard = (ir_block_id_t)fn->blocks.len;
    for (size_t i = 0; i < plan->cursors.len; i++) {
        const cursor_info_t *c = &plan->cursors.items[i];
        if (c->used && !bounds_emit_guard_eq_slot(arena, fn, c->slot, loop->var.cur, loop->type,
                                                  (ir_block_id_t)(fn->blocks.len + 1), *entry,
                                                  oom)) {
            return false;
        }
    }
    for (size_t i = 0; i < plan->guards.len; i++) {
        if (!bounds_emit_guard(arena, fn, loop, &plan->guards.items[i], *entry, oom)) {
            return false;
        }
    }
    fn->blocks.items[fn->blocks.len - 1].term.target = fast_bb;
    *entry = first_guard;
    return true;
}

/* Sets the flags of the blocks from `from` up to `to`. */
static bool set_flags(arena_t *arena, block_flag_array_t *flags, size_t from, size_t to,
                      bool *oom) {
    while (flags->len < to) {
        if (!array_push(arena, flags, false)) {
            *oom = true;
            return false;
        }
    }
    for (size_t i = from; i < to; i++) {
        flags->items[i] = true;
    }
    return true;
}

/* Remembers `loop`, or the copy of it whose first block is `copy`, for the loops inside. */
static bool add_outer(arena_t *arena, outer_loop_array_t *outer, const range_loop_t *loop,
                      const loop_writes_t *writes, ir_block_id_t copy, size_t nblocks, bool *oom) {
    outer_loop_t o = {.loop = *loop, .writes = *writes};
    if (copy != loop->body) {
        o.loop.nblocks = nblocks;
        o.loop.blocks = (block_id_array_t){0};
        o.loop.in_set = arena_alloc_zeroed(arena, nblocks * sizeof(bool));
        for (size_t i = 0; i < loop->blocks.len && o.loop.in_set != nullptr; i++) {
            /* Copied in this order, the body first. */
            ir_block_id_t was = loop->blocks.items[i];
            ir_block_id_t now = copy + (ir_block_id_t)i;
            o.loop.in_set[now] = true;
            o.loop.latch = was == loop->latch ? now : o.loop.latch;
            o.loop.inc = was == loop->inc ? now : o.loop.inc;
            if (!array_push(arena, &o.loop.blocks, now)) {
                *oom = true;
            }
        }
        o.loop.body = copy;
    }
    if (*oom || o.loop.in_set == nullptr || !array_push(arena, outer, o)) {
        *oom = true;
        return false;
    }
    return true;
}

bool bounds_version_range_loops(arena_t *arena, const ir_module_t *mod, ir_fn_t *fn, bool *oom) {
    /* The blocks whose loops get no copies. */
    block_flag_array_t done = {0};
    outer_loop_array_t outer = {0};
    /* This gets to the copies too, which are added at the end. */
    for (size_t b = 0; b < fn->blocks.len; b++) {
        range_loop_t loop;
        loop_writes_t writes;
        if ((b < done.len && done.items[b]) ||
            !match_loop(arena, fn, (ir_block_id_t)b, &loop, oom)) {
            if (*oom) {
                return false;
            }
            continue;
        }
        copy_plan_t sure = {0};
        copy_plan_t all = {0};
        if (!bounds_find_writes(arena, mod, fn, &loop.blocks, &writes, oom) ||
            !plan_copy(arena, mod, fn, &loop, &writes, false, &sure, oom) ||
            (sure.left_out && !plan_copy(arena, mod, fn, &loop, &writes, true, &all, oom))) {
            return false;
        }
        bool is_copy = bounds_is_label(&fn->blocks.items[loop.body], "ver.for.body");
        ir_block_id_t entry = loop.body;
        ir_block_id_t copy = loop.body;
        if (sure.any_moving) {
            copy = (ir_block_id_t)fn->blocks.len;
        }
        if (sure.any_moving && !make_copy(arena, fn, &loop, &sure, &entry, oom)) {
            return false;
        }
        if (all.any_moving) {
            /* Only the loops inside the best copy get copies. */
            copy = (ir_block_id_t)fn->blocks.len;
            if (!set_flags(arena, &done, loop.nblocks, fn->blocks.len, oom) ||
                !make_copy(arena, fn, &loop, &all, &entry, oom)) {
                return false;
            }
        }
        size_t nblocks = fn->blocks.len;
        if (entry != loop.body &&
            !bounds_plan_rows(arena, mod, fn, &outer, (ir_block_id_t)b, &loop, copy, oom)) {
            return false;
        }
        if (!add_outer(arena, &outer, &loop, &writes, copy, nblocks, oom)) {
            return false;
        }
        if (entry == loop.body) {
            continue;
        }
        fn->blocks.items[b].term.target = entry;
        for (size_t i = 0; i < loop.blocks.len && is_copy; i++) {
            size_t id = loop.blocks.items[i];
            if (!set_flags(arena, &done, id, id + 1, oom)) {
                return false;
            }
        }
    }
    return bounds_make_rows(arena, mod, fn, &outer, oom);
}
