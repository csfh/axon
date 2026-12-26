/*
 * ir/bounds/push.c - Appends without a capacity check in loops that reserved room.
 *
 * `ir_presize_lists()` reserves, on the way into a loop, room for one more element
 * per round in each list that the loop appends to. If nothing else can use up that
 * room, the appends need no check. What can is an append to the same list through
 * another slot, or to the list that the loop goes over, which makes it longer. So the
 * lists are compared by address first, and the loop is kept twice:
 *
 *   for.res:   reserve
 *   ver.guard: two of the lists are the same one?  yes: the loop as it was
 *   for.fast:  a copy of the loop, with `IR_F_UNCHECKED` on its appends
 *
 * The copy of a range loop is entered and labelled like the loop itself, so that
 * `bounds_version_range_loops()` finds it and does the same for its reads.
 */

#include "ir/bounds/internal.h"

/* With more pairs of lists to compare than this, the loop stays as it is. */
static constexpr size_t MAX_PAIRS = 6;

typedef struct slot_pair_t {
    ir_slot_id_t a;
    ir_slot_id_t b;
} slot_pair_t;

typedef array_t(slot_pair_t) slot_pair_array_t;

typedef struct push_loop_t {
    ir_block_id_t entry; /* where `for.res` goes: `for.body`, or `for.cond` of a list loop */
    ir_block_id_t body;
    ir_block_id_t exit;
    block_id_array_t blocks; /* `entry` first */
    bool is_range;
    ir_slot_id_t cur; /* range: the current value; list loop: the index */
    ir_slot_id_t end; /* range: the last value; list loop: the list */
    type_id_t cur_type;
} push_loop_t;

static const ir_inst_t *inst_at(const ir_fn_t *fn, const ir_block_t *blk, uint32_t i) {
    return &fn->insts.items[blk->first_inst + i];
}

/* Finds the loop that `for.res` block `res` enters, whose body is one block. */
static bool match_loop(arena_t *arena, const ir_fn_t *fn, const ir_block_t *res,
                       push_loop_t *out, bool *oom) {
    ir_block_id_t entry = res->term.target;
    const ir_block_t *first = &fn->blocks.items[entry];
    *out = (push_loop_t){.entry = entry, .is_range = bounds_is_label(first, "for.body")};
    out->body = out->is_range ? entry : first->term.target;
    if (!out->is_range && (!bounds_is_label(first, "for.cond") ||
                           first->term.kind != IR_TERM_COND_BR || first->inst_count != 4)) {
        return false;
    }
    const ir_block_t *body = &fn->blocks.items[out->body];
    if (!bounds_is_label(body, "for.body") || body->term.kind != IR_TERM_BR) {
        return false;
    }
    ir_block_id_t latch_bb = body->term.target;
    const ir_block_t *latch = &fn->blocks.items[latch_bb];
    if (!bounds_is_label(latch, "for.latch")) {
        return false;
    }
    ir_block_id_t last = latch_bb;
    /* The two loads that say how far the loop is, and the block that has them. */
    const ir_block_t *test = out->is_range ? latch : first;
    if (out->is_range) {
        if (latch->term.kind != IR_TERM_COND_BR || latch->inst_count != 3) {
            return false;
        }
        last = latch->term.target;
        out->exit = latch->term.else_bb;
        out->cur = inst_at(fn, test, 0)->slot_op.slot;
        out->end = inst_at(fn, test, 1)->slot_op.slot;
        out->cur_type = inst_at(fn, test, 0)->type;
    } else {
        out->exit = first->term.else_bb;
        out->end = inst_at(fn, test, 0)->slot_op.slot;
        out->cur = inst_at(fn, test, 2)->slot_op.slot;
        out->cur_type = TYPE_I64;
    }
    /* `cur = cur + 1`, then back to the start. */
    const ir_block_t *step = &fn->blocks.items[last];
    if (step->term.kind != IR_TERM_BR || step->term.target != entry || step->inst_count != 4) {
        return false;
    }
    const ir_inst_t *load = inst_at(fn, step, 0);
    const ir_inst_t *one = inst_at(fn, step, 1);
    const ir_inst_t *add = inst_at(fn, step, 2);
    const ir_inst_t *store = inst_at(fn, step, 3);
    if (load->op != IR_LOAD_SLOT || load->slot_op.slot != out->cur || one->op != IR_CONST_INT ||
        one->ival != 1 || add->op != IR_BINOP || add->tok_op != TOK_PLUS ||
        store->op != IR_STORE_SLOT || store->slot_op.slot != out->cur ||
        store->slot_op.val != add->result) {
        return false;
    }
    ir_block_id_t ids[3] = {entry, out->is_range ? latch_bb : out->body, last};
    for (size_t i = 0; i < 3; i++) {
        if (!array_push(arena, &out->blocks, ids[i])) {
            *oom = true;
            return false;
        }
    }
    return true;
}

/* True if `in` cannot append to a list, run other code, or wait for it. */
static bool leaves_lists_alone(const ir_inst_t *in) {
    switch (in->op) {
    case IR_CONST_INT:
    case IR_CONST_FLOAT:
    case IR_CONST_BOOL:
    case IR_CONST_STR:
    case IR_CONST_UNIT:
    case IR_LOAD_SLOT:
    case IR_STORE_SLOT:
    case IR_RELEASE_SLOT:
    case IR_RETAIN:
    case IR_RELEASE:
    case IR_LIST_NEW:
    case IR_LIST_LEN:
    case IR_LIST_GET:
    case IR_LIST_SET:
    case IR_STR_BUILD:
    case IR_STR_LEN:
    case IR_STR_GET:
    case IR_STR_SLICE:
    case IR_STR_CASE:
    case IR_STR_REPEAT:
    case IR_STR_JOIN:
    case IR_STR_PARSE_INT:
    case IR_STR_PARSE_FLOAT:
    case IR_STRUCT_INIT:
    case IR_FIELD_GET:
    case IR_FIELD_SET:
    case IR_TUPLE_INIT:
    case IR_TUPLE_GET:
    case IR_UNION_WRAP:
    case IR_UNION_TAG:
    case IR_UNION_UNWRAP:
    case IR_BINOP:
    case IR_UNOP:
    case IR_CAST:
    case IR_SCOPE_ENTER:
    case IR_SCOPE_EXIT:
    case IR_REGION_ENTER:
    case IR_REGION_EXIT:
        return true;
    default:
        return false;
    }
}

static bool has_slot(const slot_id_array_t *slots, ir_slot_id_t s) {
    for (size_t i = 0; i < slots->len; i++) {
        if (slots->items[i] == s) {
            return true;
        }
    }
    return false;
}

/*
 * Finds the appends of `loop` and the lists they go to. Returns false if one of the
 * lists may get more than the one element per round that `res` made room for.
 */
static bool find_appends(arena_t *arena, const ir_fn_t *fn, const ir_block_t *res,
                         const push_loop_t *loop, inst_mark_array_t *marks,
                         slot_id_array_t *targets, bool *oom) {
    slot_id_array_t reserved = {0};
    for (uint32_t i = 0; i < res->inst_count; i++) {
        const ir_inst_t *in = inst_at(fn, res, i);
        if (in->op == IR_LIST_RESERVE &&
            !bounds_add_unique_slot(arena, &reserved,
                                    bounds_trace_load_slot(fn, res->first_inst, i, in->binop.lhs),
                                    oom)) {
            return false;
        }
    }
    const ir_block_t *body = &fn->blocks.items[loop->body];
    for (uint32_t i = 0; i < body->inst_count; i++) {
        const ir_inst_t *in = inst_at(fn, body, i);
        if (in->op == IR_LIST_PUSH) {
            ir_slot_id_t to = bounds_trace_load_slot(fn, body->first_inst, i, in->binop.lhs);
            if (to == UINT32_MAX || !has_slot(&reserved, to) || has_slot(targets, to)) {
                return false;
            }
            if (!array_push(arena, targets, to) ||
                !array_push(arena, marks, ((inst_mark_t){.orig_bb = loop->body, .offset = i}))) {
                *oom = true;
                return false;
            }
        } else if (!leaves_lists_alone(in) || bounds_slot_is_written(in, loop->cur) ||
                   bounds_slot_is_written(in, loop->end)) {
            return false;
        }
    }
    for (uint32_t i = 0; i < body->inst_count; i++) {
        for (size_t t = 0; t < targets->len; t++) {
            if (bounds_slot_is_written(inst_at(fn, body, i), targets->items[t])) {
                return false;
            }
        }
    }
    return targets->len > 0;
}

/* Emits a block that goes to `same_bb` if both slots hold the same list, else to the next. */
static bool emit_same_list_guard(arena_t *arena, ir_fn_t *fn, slot_pair_t pair,
                                 ir_block_id_t same_bb, bool *oom) {
    type_id_t type = fn->slots.items[pair.a].type;
    ir_block_t blk = {.label = "ver.guard", .first_inst = (uint32_t)fn->insts.len};
    ir_val_t a = bounds_emit_inst(arena, fn, (ir_inst_t){
        .op = IR_LOAD_SLOT, .tok_op = TOK_EOF, .type = type, .aux_type = TYPE_NONE,
        .slot_op = {.slot = pair.a},
    }, true, oom);
    ir_val_t b = bounds_emit_inst(arena, fn, (ir_inst_t){
        .op = IR_LOAD_SLOT, .tok_op = TOK_EOF, .type = type, .aux_type = TYPE_NONE,
        .slot_op = {.slot = pair.b},
    }, true, oom);
    ir_val_t same = bounds_emit_inst(arena, fn, (ir_inst_t){
        .op = IR_BINOP, .tok_op = TOK_EQ_EQ, .flags = IR_F_BY_ADDRESS, .type = TYPE_BOOL,
        .aux_type = type, .binop = {.lhs = a, .rhs = b},
    }, true, oom);
    blk.inst_count = (uint32_t)fn->insts.len - blk.first_inst;
    blk.has_term = true;
    blk.term = (ir_term_t){
        .kind = IR_TERM_COND_BR,
        .cond = same,
        .target = same_bb,
        .else_bb = (ir_block_id_t)(fn->blocks.len + 1),
    };
    if (*oom || !array_push(arena, &fn->blocks, blk)) {
        *oom = true;
        return false;
    }
    return true;
}

/* Emits the block that enters the copy: for a range loop, as the loop itself is entered. */
static bool emit_fast_entry(arena_t *arena, ir_fn_t *fn, const push_loop_t *loop,
                            ir_block_id_t fast_bb, bool *oom) {
    ir_block_t blk = {.label = "for.fast", .first_inst = (uint32_t)fn->insts.len, .has_term = true};
    blk.term = (ir_term_t){.kind = IR_TERM_BR, .target = fast_bb};
    if (loop->is_range) {
        ir_val_t cur = bounds_emit_inst(arena, fn, (ir_inst_t){
            .op = IR_LOAD_SLOT, .tok_op = TOK_EOF, .type = loop->cur_type,
            .aux_type = TYPE_NONE, .slot_op = {.slot = loop->cur},
        }, true, oom);
        ir_val_t end = bounds_emit_inst(arena, fn, (ir_inst_t){
            .op = IR_LOAD_SLOT, .tok_op = TOK_EOF, .type = loop->cur_type,
            .aux_type = TYPE_NONE, .slot_op = {.slot = loop->end},
        }, true, oom);
        ir_val_t any = bounds_emit_inst(arena, fn, (ir_inst_t){
            .op = IR_BINOP, .tok_op = TOK_LT_EQ, .type = TYPE_BOOL,
            .aux_type = loop->cur_type, .binop = {.lhs = cur, .rhs = end},
        }, true, oom);
        blk.term = (ir_term_t){
            .kind = IR_TERM_COND_BR, .cond = any, .target = fast_bb, .else_bb = loop->exit,
        };
    }
    blk.inst_count = (uint32_t)fn->insts.len - blk.first_inst;
    if (*oom || !array_push(arena, &fn->blocks, blk)) {
        *oom = true;
        return false;
    }
    return true;
}

bool bounds_version_push_loops(arena_t *arena, ir_fn_t *fn, bool *oom) {
    size_t orig_blocks = fn->blocks.len;
    for (size_t b = 0; b < orig_blocks; b++) {
        ir_block_t res = fn->blocks.items[b];
        if (!bounds_is_label(&res, "for.res") || res.term.kind != IR_TERM_BR) {
            continue;
        }
        push_loop_t loop;
        inst_mark_array_t marks = {0};
        slot_id_array_t targets = {0};
        if (!match_loop(arena, fn, &res, &loop, oom) ||
            !find_appends(arena, fn, &res, &loop, &marks, &targets, oom)) {
            if (*oom) return false;
            continue;
        }

        /* The pairs of lists that can be one: those of the same type. */
        slot_pair_array_t pairs = {0};
        if (!loop.is_range && !array_push(arena, &targets, loop.end)) {
            *oom = true;
            return false;
        }
        for (size_t i = 0; i < targets.len; i++) {
            for (size_t j = i + 1; j < targets.len; j++) {
                slot_pair_t pair = {.a = targets.items[i], .b = targets.items[j]};
                if (fn->slots.items[pair.a].type == fn->slots.items[pair.b].type &&
                    !array_push(arena, &pairs, pair)) {
                    *oom = true;
                    return false;
                }
            }
        }
        if (pairs.len > MAX_PAIRS) {
            continue;
        }
        if (!loop.is_range && pairs.len == 0) {
            /* This is the only way in, and nothing to ask: no copy is needed. */
            for (size_t i = 0; i < marks.len; i++) {
                uint32_t first = fn->blocks.items[loop.body].first_inst;
                fn->insts.items[first + marks.items[i].offset].flags |= IR_F_UNCHECKED;
            }
            continue;
        }

        size_t first_copy = fn->blocks.len;
        ir_block_id_t fast_bb = UINT32_MAX;
        if (!bounds_clone_loop_unchecked(arena, fn, &loop.blocks, &marks, &fast_bb, oom)) {
            return false;
        }
        for (size_t i = 0; i < loop.blocks.len; i++) {
            fn->blocks.items[first_copy + i].label =
                fn->blocks.items[loop.blocks.items[i]].label;
        }
        fn->blocks.items[b].term.target = (ir_block_id_t)fn->blocks.len;
        for (size_t i = 0; i < pairs.len; i++) {
            if (!emit_same_list_guard(arena, fn, pairs.items[i], loop.entry, oom)) {
                return false;
            }
        }
        if (!emit_fast_entry(arena, fn, &loop, fast_bb, oom)) {
            return false;
        }
    }
    return true;
}
