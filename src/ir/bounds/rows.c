/*
 * ir/bounds/rows.c - Walks down the columns of a list of lists by way of a table.
 *
 * In `b[k][j]` with `k` running, each round looks at another row: it loads the row, and
 * where the elements of that are. If a loop around this one leaves the rows as they are,
 * all of that is the same each time that the inner loop runs. So this puts in front of the
 * outer loop
 *
 *     if the outer loop has enough rounds, and the inner one enough rows
 *         shortest = rows.find(table, b, first k, last k)
 *         if the largest j < shortest
 *             go to the copy
 *
 * where the copy is one of the whole outer loop. In the best copy of the inner loop there,
 * which range.c made, `rows.get` and `rows.set` find `b[k][j]`: they load where the elements
 * are from the table, and then the element, and check nothing.
 *
 * The rows stay as they are if nothing in the outer loop may replace a row in a list of
 * them, or append to a list like the rows. The inner loop has to run in every round of the
 * outer one, or the table could cost more than all the rest.
 */

#include "ir/bounds/range.h"
#include "ir/effects.h"

/* With fewer rounds of the outer loop, or fewer rows, the table takes longer than it saves. */
static constexpr uint64_t MIN_ROUNDS = 16;
static constexpr uint64_t MIN_ROWS = 64;

/* The most tables for one inner loop. */
static constexpr size_t MAX_TABLES = 4;

/* Larger outer loops than this, in instructions and with all copies in them, get no copy. */
static constexpr uint32_t MAX_COPY = 1500;

/* The rows `row` of `list`, for all rounds of the inner loop. */
typedef struct rows_table_t {
    bounds_expr_t list;
    bounds_expr_t row;
    int step;           /* of `row`, in the inner loop */
    ir_slot_id_t slot;  /* the table */
    ir_slot_id_t shortest;
    copy_plan_t cols;   /* guards about columns, for all rounds of the outer loop */
} rows_table_t;

/* An element that is read or written by way of table `table`. */
typedef struct rows_use_t {
    ir_block_id_t block; /* in the best copy of the inner loop */
    uint32_t offset;     /* of the read or write */
    uint32_t row_at;     /* of the read of its row, in the same block */
    size_t table;
} rows_use_t;

/* A value that the outer loop leaves as it is, or that goes up or down by one per round. */
typedef struct bound_t {
    bounds_expr_t e;
    int step;
} bound_t;

/* What the inner loop `loop` needs, and where it uses that. */
typedef struct rows_plan_t {
    range_loop_t loop;
    bound_t start; /* its first and last value */
    bound_t end;
    rows_table_t tables[MAX_TABLES];
    size_t ntables;
    array_t(rows_use_t) uses;
} rows_plan_t;

/* The smallest of the loops of `outer` that block `b` is in, or NULL. */
static outer_loop_t *find_outer(outer_loop_array_t *outer, ir_block_id_t b) {
    outer_loop_t *best = nullptr;
    for (size_t i = 0; i < outer->len; i++) {
        const range_loop_t *loop = &outer->items[i].loop;
        if (b < loop->nblocks && loop->in_set[b] &&
            (best == nullptr || loop->blocks.len < best->loop.blocks.len)) {
            best = &outer->items[i];
        }
    }
    return best;
}

/* True if there is no loop inside `loop`. */
static bool is_innermost(const ir_fn_t *fn, const range_loop_t *loop) {
    for (size_t i = 0; i < loop->blocks.len; i++) {
        /* Blocks of loops come in the order of the way through them. */
        ir_block_id_t succs[2];
        const ir_block_t *blk = &fn->blocks.items[loop->blocks.items[i]];
        uint32_t n = loop->blocks.items[i] == loop->inc ? 0 : bounds_successors(blk, succs);
        for (uint32_t s = 0; s < n; s++) {
            const ir_block_t *to = &fn->blocks.items[succs[s]];
            if (bounds_is_label(to, "for.body") || bounds_is_label(to, "ver.for.body") ||
                bounds_is_label(to, "for.cond") || bounds_is_label(to, "loop.cond") ||
                bounds_is_label(to, "ver.loop.cond")) {
                return false;
            }
        }
    }
    return true;
}

/* True if no round of `outer` replaces a row of type `row`, or moves the elements of one. */
static bool rows_stay(const ir_module_t *mod, const ir_fn_t *fn, const range_loop_t *outer,
                      type_id_t row) {
    type_id_t elem = type_list_elem(mod->types, row);
    for (size_t i = 0; i < outer->blocks.len; i++) {
        const ir_block_t *blk = &fn->blocks.items[outer->blocks.items[i]];
        for (uint32_t k = 0; k < blk->inst_count; k++) {
            const ir_inst_t *in = &fn->insts.items[blk->first_inst + k];
            if (ir_inst_may_set(mod, in, row) || ir_inst_may_push(mod, in, elem) ||
                (in->op == IR_LIST_RESERVE && in->aux_type == elem)) {
                return false;
            }
        }
    }
    return true;
}

/* True if `e` can be computed in front of `outer`, and neither reads a list nor divides. */
static bool is_plain(arena_t *arena, const ir_fn_t *fn, bounds_expr_t e, bool *oom) {
    inst_id_array_t traps = {0};
    return bounds_expr_def(fn, e) != UINT32_MAX && bounds_expr_traps(arena, fn, e, &traps, oom) &&
           traps.len == 0;
}

/* The first or last value of the inner loop, if it is known for all rounds of `outer`. */
static bool find_bound(arena_t *arena, const ir_fn_t *fn, const outer_loop_t *outer,
                       bounds_expr_t e, bound_t *out, bool *oom) {
    *out = (bound_t){.e = e};
    if (!bounds_expr_is_fixed(fn, &outer->writes, e)) {
        out->step = bounds_expr_step(fn, &outer->writes, outer->loop.var, e);
        if (out->step == 0) {
            return false;
        }
    }
    return is_plain(arena, fn, e, oom);
}

/* Finds the kind of guard for the column `g->index` of type `g->index_type`. */
static bool match_column(const ir_fn_t *fn, const outer_loop_t *outer, guard_t *g) {
    const loop_writes_t *w = &outer->writes;
    ir_slot_id_t slot =
        bounds_trace_load_slot(fn, g->index.first, g->index.before - g->index.first, g->index.val);
    if (g->index_type == outer->loop.type && slot != UINT32_MAX &&
        (slot == outer->loop.var.cur || slot == outer->loop.var.idx)) {
        g->kind = INDEX_VAR;
        return true;
    }
    if (bounds_expr_is_fixed(fn, w, g->index)) {
        g->kind = INDEX_FIXED;
        return true;
    }
    int step = bounds_expr_step(fn, w, outer->loop.var, g->index);
    g->kind = step > 0 ? INDEX_UP : INDEX_DOWN;
    return step != 0 && g->index_type == outer->loop.type;
}

/* The table for the rows `row` of `list`, a new one if need be. Or NULL if there are too many. */
static rows_table_t *get_table(const ir_fn_t *fn, const range_loop_t *loop, bounds_expr_t list,
                               bounds_expr_t row, int step, rows_plan_t *plan) {
    for (size_t i = 0; i < plan->ntables; i++) {
        rows_table_t *t = &plan->tables[i];
        if (bounds_expr_same(fn, loop->var, t->list, list) &&
            bounds_expr_same(fn, loop->var, t->row, row)) {
            return t;
        }
    }
    if (plan->ntables == MAX_TABLES) {
        return nullptr;
    }
    plan->tables[plan->ntables] = (rows_table_t){.list = list, .row = row, .step = step};
    return &plan->tables[plan->ntables++];
}

/*
 * Plans to use a table for the read or write at offset `k` of the loop's block `i`, if it
 * can. The best copy of the loop starts at block `copy`.
 */
static bool plan_use(arena_t *arena, const ir_module_t *mod, const ir_fn_t *fn,
                     const outer_loop_t *outer, ir_block_id_t copy, size_t i, uint32_t k,
                     rows_plan_t *plan, bool *oom) {
    const range_loop_t *loop = &plan->loop;
    uint32_t first = fn->blocks.items[loop->blocks.items[i]].first_inst;
    const ir_inst_t *in = &fn->insts.items[first + k];
    bool is_get = in->op == IR_LIST_GET;
    if (!is_get && in->op != IR_LIST_SET) {
        return true;
    }
    type_id_t elem = is_get ? in->type : in->aux_type;
    uint32_t row_at = bounds_expr_def(fn, (bounds_expr_t){
        .first = first, .before = first + k, .val = is_get ? in->binop.lhs : in->list_set.list});
    if (ir_type_is_rc_capable(mod, elem) || row_at == UINT32_MAX) {
        return true;
    }
    const ir_inst_t *row = &fn->insts.items[row_at];
    if (row->op != IR_LIST_GET || type_list_elem(mod->types, row->type) != elem) {
        return true;
    }
    bounds_expr_t list = {.first = first, .before = row_at, .val = row->binop.lhs};
    bounds_expr_t index = {.first = first, .before = row_at, .val = row->binop.rhs};
    int step = bounds_expr_step(fn, &outer->writes, loop->var, index);
    guard_t g = {
        .list = list,
        .index = {.first = first, .before = first + k,
                  .val = is_get ? in->binop.rhs : in->list_set.index},
        .index_type = is_get ? in->aux_type : in->list_set.index_type,
        .of_rows = true,
    };
    if (step == 0 || row->aux_type != loop->type ||
        !bounds_expr_is_fixed(fn, &outer->writes, list) || !match_column(fn, outer, &g) ||
        !is_plain(arena, fn, list, oom) || !is_plain(arena, fn, index, oom) ||
        !is_plain(arena, fn, g.index, oom) || !rows_stay(mod, fn, &outer->loop, row->type)) {
        return !*oom;
    }
    rows_table_t *t = get_table(fn, loop, list, index, step, plan);
    if (t == nullptr || !bounds_add_guard(arena, fn, &outer->loop, g, &t->cols, oom)) {
        return !*oom;
    }
    rows_use_t use = {.block = copy + (ir_block_id_t)i, .offset = k, .row_at = row_at - first,
                      .table = (size_t)(t - plan->tables)};
    if (!array_push(arena, &plan->uses, use)) {
        *oom = true;
        return false;
    }
    return true;
}

static ir_slot_id_t add_slot(arena_t *arena, ir_fn_t *fn, type_id_t type, uint32_t scope,
                             bool *oom) {
    ir_slot_t slot = {.type = type, .scope_id = scope, .kind = BIND_TILDE,
                      .alloc_kind = IR_ALLOC_NONE, .alloc_scope = UINT32_MAX};
    if (!array_push(arena, &fn->slots, slot)) {
        *oom = true;
        return 0;
    }
    return (ir_slot_id_t)(fn->slots.len - 1);
}

static ir_val_t emit_load(arena_t *arena, ir_fn_t *fn, ir_slot_id_t slot, bool *oom) {
    return bounds_emit_inst(arena, fn, (ir_inst_t){
        .op = IR_LOAD_SLOT, .tok_op = TOK_EOF, .type = fn->slots.items[slot].type,
        .aux_type = TYPE_NONE, .slot_op = {.slot = slot},
    }, true, oom);
}

static void emit_store(arena_t *arena, ir_fn_t *fn, ir_slot_id_t slot, ir_val_t val, bool *oom) {
    (void)bounds_emit_inst(arena, fn, (ir_inst_t){
        .op = IR_STORE_SLOT, .tok_op = TOK_EOF, .type = TYPE_UNIT, .aux_type = TYPE_NONE,
        .slot_op = {.slot = slot, .val = val},
    }, false, oom);
}

/* Ends the block that starts at instruction `first`, which goes to `target`. */
static void end_block(arena_t *arena, ir_fn_t *fn, uint32_t first, ir_block_id_t target,
                      bool *oom) {
    ir_block_t blk = {.label = "rows.find", .first_inst = first,
                      .inst_count = (uint32_t)fn->insts.len - first, .has_term = true,
                      .term = {.kind = IR_TERM_BR, .target = target}};
    if (*oom || !array_push(arena, &fn->blocks, blk)) {
        *oom = true;
    }
}

/*
 * Stores the smallest value that `b` has in the rounds of `outer`, or the largest one, in
 * `slot`. Goes to `fail` if it wraps around in between.
 */
static bool emit_bound(arena_t *arena, ir_fn_t *fn, const range_loop_t *outer, const bound_t *b,
                       bool largest, ir_slot_id_t slot, ir_block_id_t fail, bool *oom) {
    ir_slot_id_t low = b->step < 0 ? outer->end : outer->var.cur;
    ir_slot_id_t high = b->step < 0 ? outer->var.cur : outer->end;
    uint32_t first = (uint32_t)fn->insts.len;
    ir_val_t v = bounds_expr_emit(arena, fn, b->e, outer->var, low, oom);
    ir_val_t w = bounds_expr_emit(arena, fn, b->e, outer->var, high, oom);
    if (*oom) {
        return false;
    }
    emit_store(arena, fn, slot, largest ? w : v, oom);
    return bounds_end_guard(arena, fn, first, v, TOK_LT_EQ, w, fn->slots.items[slot].type, fail,
                            oom);
}

/* The row of `t` when the inner loop is at the value in slot `at`. */
static ir_val_t emit_row(arena_t *arena, ir_fn_t *fn, const range_loop_t *loop,
                         const rows_table_t *t, ir_slot_id_t at, bool *oom) {
    ir_val_t v = bounds_expr_emit(arena, fn, t->row, loop->var, at, oom);
    return bounds_emit_to_ui64(arena, fn, v, loop->type, oom);
}

/* Fills the table `t` for the inner loop from `from` to `to`, and checks its columns. */
static bool emit_table(arena_t *arena, const ir_module_t *mod, ir_fn_t *fn,
                       const range_loop_t *outer, const range_loop_t *loop, rows_table_t *t,
                       ir_slot_id_t from, ir_slot_id_t to, uint32_t scope, bool *oom) {
    type_id_t type = fn->insts.items[bounds_expr_def(fn, t->list)].type;
    t->slot = add_slot(arena, fn, type, scope, oom);
    t->shortest = add_slot(arena, fn, TYPE_UI64, scope, oom);
    uint32_t first = (uint32_t)fn->insts.len;
    ir_inst_t find = {
        .op = IR_ROWS_FIND, .tok_op = TOK_EOF, .type = TYPE_UI64,
        .aux_type = type_list_elem(mod->types, type_list_elem(mod->types, type)),
    };
    find.rows_find.slot = t->slot;
    find.rows_find.list = bounds_expr_emit(arena, fn, t->list, outer->var, outer->var.cur, oom);
    find.rows_find.first = emit_row(arena, fn, loop, t, t->step > 0 ? from : to, oom);
    find.rows_find.last = emit_row(arena, fn, loop, t, t->step > 0 ? to : from, oom);
    emit_store(arena, fn, t->shortest, bounds_emit_inst(arena, fn, find, true, oom), oom);
    end_block(arena, fn, first, (ir_block_id_t)(fn->blocks.len + 1), oom);
    for (size_t i = 0; i < t->cols.guards.len && !*oom; i++) {
        guard_t g = t->cols.guards.items[i];
        g.shortest = t->shortest;
        if (!bounds_emit_guard(arena, fn, outer, &g, outer->body, oom)) {
            return false;
        }
    }
    return !*oom;
}

/* Goes to `fail` if there are fewer than `least` values from that in slot `low` to `high`. */
static bool emit_enough(arena_t *arena, ir_fn_t *fn, ir_slot_id_t low, ir_slot_id_t high,
                        uint64_t least, ir_block_id_t fail, bool *oom) {
    uint32_t first = (uint32_t)fn->insts.len;
    type_id_t type = fn->slots.items[low].type;
    ir_val_t to = bounds_emit_to_ui64(arena, fn, emit_load(arena, fn, high, oom), type, oom);
    ir_val_t from = bounds_emit_to_ui64(arena, fn, emit_load(arena, fn, low, oom), type, oom);
    ir_val_t more = bounds_emit_inst(arena, fn, (ir_inst_t){
        .op = IR_BINOP, .tok_op = TOK_MINUS, .type = TYPE_UI64, .aux_type = TYPE_UI64,
        .binop = {.lhs = to, .rhs = from},
    }, true, oom);
    ir_val_t rest = bounds_emit_int(arena, fn, least - 1, TYPE_UI64, oom);
    return bounds_end_guard(arena, fn, first, more, TOK_GT_EQ, rest, TYPE_UI64, fail, oom);
}

/* Goes to the next block if there are tables for the inner loop of `plan`, else to `outer`. */
static bool emit_tables(arena_t *arena, const ir_module_t *mod, ir_fn_t *fn,
                        const range_loop_t *outer, rows_plan_t *plan, bool *oom) {
    uint32_t scope = fn->slots.items[outer->var.cur].scope_id;
    ir_slot_id_t from = add_slot(arena, fn, plan->loop.type, scope, oom);
    ir_slot_id_t to = add_slot(arena, fn, plan->loop.type, scope, oom);
    if (*oom || !emit_bound(arena, fn, outer, &plan->start, false, from, outer->body, oom) ||
        !emit_bound(arena, fn, outer, &plan->end, true, to, outer->body, oom) ||
        !emit_enough(arena, fn, from, to, MIN_ROWS, outer->body, oom)) {
        return false;
    }
    for (size_t i = 0; i < plan->ntables; i++) {
        if (!emit_table(arena, mod, fn, outer, &plan->loop, &plan->tables[i], from, to, scope,
                        oom)) {
            return false;
        }
    }
    return true;
}

/* Makes the read or write `use` use its table, in the block `b`, a copy of its own. */
static void use_table(ir_fn_t *fn, const rows_plan_t *plan, const rows_use_t *use,
                      ir_block_id_t b) {
    uint32_t first = fn->blocks.items[b].first_inst;
    ir_inst_t *row = &fn->insts.items[first + use->row_at];
    ir_inst_t *in = &fn->insts.items[first + use->offset];
    /* There is such a row. Mostly nothing uses it anymore. */
    row->flags |= IR_F_UNCHECKED;
    ir_inst_t out = *in;
    bool is_get = in->op == IR_LIST_GET;
    out.op = is_get ? IR_ROWS_GET : IR_ROWS_SET;
    out.flags = 0;
    out.aux_type = is_get ? in->type : in->aux_type;
    out.rows_op.slot = plan->tables[use->table].slot;
    out.rows_op.row = row->binop.rhs;
    out.rows_op.col = is_get ? in->binop.rhs : in->list_set.index;
    out.rows_op.val = is_get ? IR_VAL_NONE : in->list_set.val;
    out.rows_op.row_type = row->aux_type;
    out.rows_op.col_type = is_get ? in->aux_type : in->list_set.index_type;
    *in = out;
}

bool bounds_plan_rows(arena_t *arena, const ir_module_t *mod, const ir_fn_t *fn,
                      outer_loop_array_t *outers, ir_block_id_t pre, const range_loop_t *loop,
                      ir_block_id_t copy, bool *oom) {
    outer_loop_t *outer = find_outer(outers, pre);
    if (outer == nullptr || !is_innermost(fn, loop)) {
        return true;
    }
    rows_plan_t *plan = arena_alloc_zeroed(arena, sizeof *plan);
    if (plan == nullptr) {
        *oom = true;
        return false;
    }
    plan->loop = *loop;
    /* The block ends in `first value <= last value`: see match_preheader() in range.c. */
    const ir_block_t *blk = &fn->blocks.items[pre];
    uint32_t cmp = blk->first_inst + blk->inst_count - 1;
    bounds_expr_t from = {blk->first_inst, cmp, fn->insts.items[cmp].binop.lhs};
    bounds_expr_t to = {blk->first_inst, cmp, fn->insts.items[cmp].binop.rhs};
    if (!find_bound(arena, fn, outer, from, &plan->start, oom) ||
        !find_bound(arena, fn, outer, to, &plan->end, oom)) {
        return !*oom;
    }
    for (size_t i = 0; i < loop->blocks.len; i++) {
        for (uint32_t k = 0; k < fn->blocks.items[loop->blocks.items[i]].inst_count; k++) {
            if (!plan_use(arena, mod, fn, outer, copy, i, k, plan, oom)) {
                return false;
            }
        }
    }
    /* The copies of loops inside `outer` are blocks of it too. */
    range_loop_t all = outer->loop;
    all.nblocks = fn->blocks.len;
    if (plan->uses.len == 0 || !bounds_runs_every_round(arena, fn, &all, pre, oom)) {
        return !*oom;
    }
    if (!array_push(arena, &outer->rows, plan)) {
        *oom = true;
        return false;
    }
    return true;
}

/*
 * Collects the blocks of `outer` and of all copies in it, its body first, and sets their
 * flags in `in_set`. False if that is too much to copy.
 */
static bool collect_all(arena_t *arena, const ir_fn_t *fn, const range_loop_t *outer,
                        bool *in_set, block_id_array_t *out, bool *oom) {
    uint32_t size = 0;
    in_set[outer->body] = true;
    *oom = !array_push(arena, out, outer->body);
    for (size_t i = 0; i < out->len && !*oom; i++) {
        const ir_block_t *blk = &fn->blocks.items[out->items[i]];
        size += blk->inst_count;
        ir_block_id_t succs[2];
        uint32_t n = bounds_successors(blk, succs);
        for (uint32_t s = 0; s < n && !*oom; s++) {
            if (succs[s] != outer->exit && !in_set[succs[s]]) {
                in_set[succs[s]] = true;
                *oom = !array_push(arena, out, succs[s]);
            }
        }
    }
    return !*oom && size <= MAX_COPY;
}

/* Makes the copy of `outer`, and the tables in front of it. */
static bool make_copy(arena_t *arena, const ir_module_t *mod, ir_fn_t *fn,
                      const outer_loop_t *outer, bool *oom) {
    const range_loop_t *loop = &outer->loop;
    ir_block_id_t copy = (ir_block_id_t)fn->blocks.len;
    block_id_array_t blocks = {0};
    bool *in_set = arena_alloc_zeroed(arena, fn->blocks.len * sizeof(bool));
    if (in_set == nullptr) {
        *oom = true;
        return false;
    }
    if (!collect_all(arena, fn, loop, in_set, &blocks, oom)) {
        return !*oom;
    }
    inst_mark_array_t none = {0};
    ir_block_id_t body = UINT32_MAX;
    if (!bounds_clone_loop_unchecked(arena, fn, &blocks, &none, &body, oom)) {
        return false;
    }

    /* All ways into the loop ask for the tables first. */
    ir_block_id_t entry = (ir_block_id_t)fn->blocks.len;
    for (ir_block_id_t b = 0; b < copy; b++) {
        ir_term_t *term = &fn->blocks.items[b].term;
        if (in_set[b] || (term->kind != IR_TERM_BR && term->kind != IR_TERM_COND_BR)) {
            continue;
        }
        term->target = term->target == loop->body ? entry : term->target;
        if (term->kind == IR_TERM_COND_BR && term->else_bb == loop->body) {
            term->else_bb = entry;
        }
    }
    if (!emit_enough(arena, fn, loop->var.cur, loop->end, MIN_ROUNDS, loop->body, oom)) {
        return false;
    }
    for (size_t p = 0; p < outer->rows.len; p++) {
        if (!emit_tables(arena, mod, fn, loop, outer->rows.items[p], oom)) {
            return false;
        }
    }
    fn->blocks.items[fn->blocks.len - 1].term.target = body;

    for (size_t p = 0; p < outer->rows.len; p++) {
        const rows_plan_t *plan = outer->rows.items[p];
        for (size_t u = 0; u < plan->uses.len; u++) {
            for (size_t i = 0; i < blocks.len; i++) {
                if (blocks.items[i] == plan->uses.items[u].block) {
                    use_table(fn, plan, &plan->uses.items[u], copy + (ir_block_id_t)i);
                }
            }
        }
    }
    return true;
}

bool bounds_make_rows(arena_t *arena, const ir_module_t *mod, ir_fn_t *fn,
                      const outer_loop_array_t *outers, bool *oom) {
    /* From the inside out, so that a copy has those inside of it. */
    for (size_t i = outers->len; i-- > 0; ) {
        if (outers->items[i].rows.len > 0 &&
            !make_copy(arena, mod, fn, &outers->items[i], oom)) {
            return false;
        }
    }
    return true;
}
