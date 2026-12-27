/*
 * ir/bounds/while.c - Turns `while` loops that count by one into range loops.
 *
 *   * i < xs.len {               loop.cond:  i < xs.len ?              no: loop.end
 *     ...                        for.set:    end = xs.len - 1
 *     ~ i = i + 1                for.body:   ...
 *   }                            for.latch:  i < end ?                 no: for.done
 *                                for.inc:    i = i + 1, on to for.body
 *                                for.done:   i = i + 1, on to loop.cond
 *
 * What is done for range loops is then done for these too: reserving room for appends
 * (ir/presize.c), and checking list indexes once before the loop (range.c).
 *
 * The limit is only computed at the start, so it must not get smaller. It may get larger,
 * as `xs.len` does if `xs` gets longer: `loop.cond` asks again when the rounds are done.
 * That also covers `i <= n` for the largest number there is, where `i` wraps around.
 */

#include "ir/bounds/internal.h"

typedef struct while_loop_t {
    ir_block_id_t cond;
    ir_block_id_t body;
    ir_block_id_t last; /* the block that goes back to `cond` */
    block_id_array_t blocks;
    ir_slot_id_t i;
    type_id_t type;
    bounds_expr_t limit;
    bool inclusive;   /* `<=` */
    uint32_t step_at; /* the instruction that stores `i + 1` */
} while_loop_t;

static const ir_inst_t *find_def(const ir_fn_t *fn, bounds_expr_t e) {
    uint32_t def = bounds_expr_def(fn, e);
    return def == UINT32_MAX ? nullptr : &fn->insts.items[def];
}

/* Matches `i < limit` or `i <= limit` in a block that does nothing else. */
static bool match_cond(const ir_fn_t *fn, ir_block_id_t b, while_loop_t *loop) {
    const ir_block_t *cond = &fn->blocks.items[b];
    if (!bounds_is_label(cond, "loop.cond") || !cond->has_term ||
        cond->term.kind != IR_TERM_COND_BR || cond->inst_count < 3) {
        return false;
    }
    uint32_t last = cond->first_inst + cond->inst_count - 1;
    const ir_inst_t *cmp = &fn->insts.items[last];
    if (cmp->op != IR_BINOP || (cmp->tok_op != TOK_LT && cmp->tok_op != TOK_LT_EQ) ||
        !type_is_int(cmp->aux_type) || cond->term.cond != cmp->result) {
        return false;
    }
    for (uint32_t k = cond->first_inst; k < last; k++) {
        ir_op_t op = fn->insts.items[k].op;
        if (op != IR_LOAD_SLOT && op != IR_CONST_INT && op != IR_LIST_LEN && op != IR_LIST_GET &&
            op != IR_FIELD_GET && op != IR_TUPLE_GET && op != IR_BINOP) {
            return false;
        }
    }
    *loop = (while_loop_t){
        .cond = b,
        .body = cond->term.target,
        .last = UINT32_MAX,
        .i = bounds_trace_load_slot(fn, cond->first_inst, cond->inst_count - 1, cmp->binop.lhs),
        .type = cmp->aux_type,
        .limit = {.first = cond->first_inst, .before = last, .val = cmp->binop.rhs},
        .inclusive = cmp->tok_op == TOK_LT_EQ,
    };
    return loop->i != UINT32_MAX && bounds_is_label(&fn->blocks.items[loop->body], "loop.body");
}

/* Collects the blocks of the body. False if more than one of them goes back to the start. */
static bool collect_blocks(arena_t *arena, const ir_fn_t *fn, while_loop_t *loop, bool *oom) {
    ir_block_id_t exit = fn->blocks.items[loop->cond].term.else_bb;
    bool *seen = arena_alloc_zeroed(arena, fn->blocks.len * sizeof(bool));
    if (seen == nullptr || !array_push(arena, &loop->blocks, loop->body)) {
        *oom = true;
        return false;
    }
    seen[loop->body] = true;
    for (size_t n = 0; n < loop->blocks.len; n++) {
        ir_block_id_t b = loop->blocks.items[n];
        ir_block_id_t to[2];
        uint32_t count = bounds_successors(&fn->blocks.items[b], to);
        for (uint32_t s = 0; s < count; s++) {
            if (to[s] == loop->cond) {
                if (loop->last != UINT32_MAX || count != 1) {
                    return false;
                }
                loop->last = b;
            } else if (to[s] != exit && !seen[to[s]]) {
                seen[to[s]] = true;
                if (!array_push(arena, &loop->blocks, to[s])) {
                    *oom = true;
                    return false;
                }
            }
        }
    }
    return loop->last != UINT32_MAX;
}

/* Finds `i = i + 1` in the last block: the only write to `i`, after which nothing reads it. */
static bool match_step(const ir_fn_t *fn, while_loop_t *loop) {
    uint32_t writes = 0;
    for (size_t n = 0; n < loop->blocks.len; n++) {
        const ir_block_t *blk = &fn->blocks.items[loop->blocks.items[n]];
        for (uint32_t k = blk->first_inst; k < blk->first_inst + blk->inst_count; k++) {
            if (bounds_slot_is_written(&fn->insts.items[k], loop->i)) {
                loop->step_at = k;
                writes++;
            }
        }
    }
    const ir_block_t *last = &fn->blocks.items[loop->last];
    uint32_t first = last->first_inst;
    uint32_t end = first + last->inst_count;
    if (writes != 1 || loop->step_at < first || loop->step_at >= end) {
        return false;
    }
    const ir_inst_t *store = &fn->insts.items[loop->step_at];
    if (store->op != IR_STORE_SLOT) {
        return false;
    }
    for (uint32_t k = loop->step_at + 1; k < end; k++) {
        const ir_inst_t *in = &fn->insts.items[k];
        if (in->op == IR_LOAD_SLOT && in->slot_op.slot == loop->i) {
            return false;
        }
    }
    const ir_inst_t *add = find_def(fn, (bounds_expr_t){first, loop->step_at, store->slot_op.val});
    if (add == nullptr || add->op != IR_BINOP || add->tok_op != TOK_PLUS ||
        add->type != loop->type) {
        return false;
    }
    const ir_inst_t *one = find_def(fn, (bounds_expr_t){first, loop->step_at, add->binop.rhs});
    return one != nullptr && one->op == IR_CONST_INT && one->ival == 1 &&
           bounds_trace_load_slot(fn, first, loop->step_at - first, add->binop.lhs) == loop->i;
}

/* True if a list of the variable `list` is appended to by name, as in a list of things to do. */
static bool appends_to(const ir_fn_t *fn, const while_loop_t *loop, ir_slot_id_t list) {
    for (size_t n = 0; n < loop->blocks.len; n++) {
        const ir_block_t *blk = &fn->blocks.items[loop->blocks.items[n]];
        for (uint32_t k = 0; k < blk->inst_count; k++) {
            const ir_inst_t *in = &fn->insts.items[blk->first_inst + k];
            if (in->op == IR_LIST_PUSH &&
                bounds_trace_load_slot(fn, blk->first_inst, k, in->binop.lhs) == list) {
                return true;
            }
        }
    }
    return false;
}

/*
 * True if the limit cannot get smaller while the loop runs. It is also refused if it
 * plainly gets larger all the time, since there would be few rounds before asking again.
 */
static bool limit_holds(const ir_fn_t *fn, const while_loop_t *loop, const loop_writes_t *writes) {
    bounds_expr_t e = loop->limit;
    if (bounds_expr_is_fixed(fn, writes, e)) {
        return true;
    }
    const ir_inst_t *in = find_def(fn, e);
    if (in != nullptr && in->op == IR_BINOP && in->type == TYPE_I64 &&
        (in->tok_op == TOK_PLUS || in->tok_op == TOK_MINUS)) {
        /* `xs.len - 1`: far too small to wrap around. */
        const ir_inst_t *off = find_def(fn, (bounds_expr_t){e.first, e.before, in->binop.rhs});
        if (off == nullptr || off->op != IR_CONST_INT || off->ival > INT32_MAX) {
            return false;
        }
        e.val = in->binop.lhs;
        in = find_def(fn, e);
    }
    if (in == nullptr || in->op != IR_LIST_LEN) {
        return false;
    }
    e.val = in->unop.operand;
    ir_slot_id_t list = bounds_trace_load_slot(fn, e.first, e.before - e.first, e.val);
    return bounds_expr_is_fixed(fn, writes, e) &&
           (list == UINT32_MAX || !appends_to(fn, loop, list));
}

static ir_val_t emit_load(arena_t *arena, ir_fn_t *fn, ir_slot_id_t slot, type_id_t type,
                          bool *oom) {
    return bounds_emit_inst(arena, fn, (ir_inst_t){
        .op = IR_LOAD_SLOT, .tok_op = TOK_EOF, .type = type, .aux_type = TYPE_NONE,
        .slot_op = {.slot = slot},
    }, true, oom);
}

static ir_val_t emit_binop(arena_t *arena, ir_fn_t *fn, token_kind_t op, type_id_t type,
                           type_id_t of, ir_val_t lhs, ir_val_t rhs, bool *oom) {
    return bounds_emit_inst(arena, fn, (ir_inst_t){
        .op = IR_BINOP, .tok_op = op, .type = type, .aux_type = of,
        .binop = {.lhs = lhs, .rhs = rhs},
    }, true, oom);
}

/* `to = val op 1` */
static void emit_step(arena_t *arena, ir_fn_t *fn, ir_slot_id_t to, ir_val_t val,
                      token_kind_t op, type_id_t type, bool *oom) {
    ir_val_t one = bounds_emit_inst(arena, fn, (ir_inst_t){
        .op = IR_CONST_INT, .tok_op = TOK_EOF, .type = type, .aux_type = TYPE_NONE, .ival = 1,
    }, true, oom);
    ir_val_t next = emit_binop(arena, fn, op, type, type, val, one, oom);
    (void)bounds_emit_inst(arena, fn, (ir_inst_t){
        .op = IR_STORE_SLOT, .tok_op = TOK_EOF, .type = TYPE_UNIT, .aux_type = TYPE_NONE,
        .slot_op = {.slot = to, .val = next},
    }, false, oom);
}

/* Compares `i` and `end` the way range loops do. */
static ir_val_t emit_test(arena_t *arena, ir_fn_t *fn, const while_loop_t *loop, ir_slot_id_t end,
                          token_kind_t op, bool *oom) {
    ir_val_t i = emit_load(arena, fn, loop->i, loop->type, oom);
    ir_val_t last = emit_load(arena, fn, end, loop->type, oom);
    return emit_binop(arena, fn, op, TYPE_BOOL, loop->type, i, last, oom);
}

static void end_block(arena_t *arena, ir_fn_t *fn, const char *label, uint32_t first,
                      ir_term_t term, bool *oom) {
    ir_block_t blk = {.label = label, .first_inst = first,
                      .inst_count = (uint32_t)fn->insts.len - first, .has_term = true,
                      .term = term};
    if (*oom || !array_push(arena, &fn->blocks, blk)) {
        *oom = true;
    }
}

static bool make_range_loop(arena_t *arena, ir_fn_t *fn, const while_loop_t *loop, bool *oom) {
    ir_slot_id_t end = (ir_slot_id_t)fn->slots.len;
    ir_slot_t slot = {.type = loop->type, .scope_id = fn->slots.items[loop->i].scope_id,
                      .kind = BIND_TILDE, .alloc_kind = IR_ALLOC_NONE, .alloc_scope = UINT32_MAX};
    if (!array_push(arena, &fn->slots, slot)) {
        *oom = true;
        return false;
    }
    /* The body no longer counts. */
    ir_block_t *last = &fn->blocks.items[loop->last];
    for (uint32_t k = loop->step_at; k + 1 < last->first_inst + last->inst_count; k++) {
        fn->insts.items[k] = fn->insts.items[k + 1];
    }
    last->inst_count--;

    ir_block_id_t set = (ir_block_id_t)fn->blocks.len;
    ir_block_id_t latch = set + 1, inc = set + 2, done = set + 3;
    last->term.target = latch;
    fn->blocks.items[loop->body].label = "for.body";
    fn->blocks.items[loop->cond].term.target = set;

    uint32_t first = (uint32_t)fn->insts.len;
    loop_var_t none = {.cur = UINT32_MAX, .idx = UINT32_MAX};
    ir_val_t limit = bounds_expr_emit(arena, fn, loop->limit, none, UINT32_MAX, oom);
    if (loop->inclusive) {
        (void)bounds_emit_inst(arena, fn, (ir_inst_t){
            .op = IR_STORE_SLOT, .tok_op = TOK_EOF, .type = TYPE_UNIT, .aux_type = TYPE_NONE,
            .slot_op = {.slot = end, .val = limit},
        }, false, oom);
    } else {
        emit_step(arena, fn, end, limit, TOK_MINUS, loop->type, oom);
    }
    ir_val_t test = emit_test(arena, fn, loop, end, TOK_LT_EQ, oom);
    end_block(arena, fn, "for.set", first, (ir_term_t){
        .kind = IR_TERM_COND_BR, .cond = test, .target = loop->body, .else_bb = done}, oom);

    first = (uint32_t)fn->insts.len;
    test = emit_test(arena, fn, loop, end, TOK_LT, oom);
    end_block(arena, fn, "for.latch", first, (ir_term_t){
        .kind = IR_TERM_COND_BR, .cond = test, .target = inc, .else_bb = done}, oom);

    first = (uint32_t)fn->insts.len;
    ir_val_t i = emit_load(arena, fn, loop->i, loop->type, oom);
    emit_step(arena, fn, loop->i, i, TOK_PLUS, loop->type, oom);
    end_block(arena, fn, "for.inc", first, (ir_term_t){
        .kind = IR_TERM_BR, .target = loop->body}, oom);

    first = (uint32_t)fn->insts.len;
    i = emit_load(arena, fn, loop->i, loop->type, oom);
    emit_step(arena, fn, loop->i, i, TOK_PLUS, loop->type, oom);
    end_block(arena, fn, "for.done", first, (ir_term_t){
        .kind = IR_TERM_BR, .target = loop->cond}, oom);
    return !*oom;
}

static bool make_range_loops(arena_t *arena, const ir_module_t *mod, ir_fn_t *fn, bool *oom) {
    size_t orig_blocks = fn->blocks.len;
    for (size_t b = 0; b < orig_blocks && !*oom; b++) {
        while_loop_t loop;
        loop_writes_t writes;
        if (match_cond(fn, (ir_block_id_t)b, &loop) && collect_blocks(arena, fn, &loop, oom) &&
            match_step(fn, &loop) &&
            bounds_find_writes(arena, mod, fn, &loop.blocks, &writes, oom) &&
            limit_holds(fn, &loop, &writes)) {
            (void)make_range_loop(arena, fn, &loop, oom);
        }
    }
    return !*oom;
}

bool ir_make_range_loops(ir_module_t *mod) {
    if (mod == nullptr || !mod->ok || mod->oom || mod->arena == nullptr) {
        return false;
    }
    for (size_t f = 0; f < mod->fns.len; f++) {
        bool oom = false;
        if (!make_range_loops(mod->arena, mod, &mod->fns.items[f], &oom)) {
            mod->oom = true;
            return false;
        }
    }
    return true;
}
