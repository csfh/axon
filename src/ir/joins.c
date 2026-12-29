/*
 * ir/joins.c - Where a function waits for a task that it started.
 */

#include "ir/joins.h"

#include <string.h>

uint32_t *ir_frame_depths(arena_t *arena, const ir_fn_t *fn) {
    uint32_t nb = (uint32_t)fn->blocks.len;
    uint32_t *depth = arena_alloc(arena, ((size_t)nb + 1) * sizeof *depth);
    bool *seen = arena_alloc_zeroed(arena, (size_t)nb + 1);
    uint32_t *work = arena_alloc(arena, ((size_t)nb + 1) * sizeof *work);
    if (depth == nullptr || seen == nullptr || work == nullptr) {
        return nullptr;
    }
    memset(depth, 0, ((size_t)nb + 1) * sizeof *depth);
    if (nb == 0) {
        return depth;
    }
    seen[0] = true;
    uint32_t top = 0;
    work[top++] = 0;
    while (top > 0) {
        uint32_t b = work[--top];
        const ir_block_t *blk = &fn->blocks.items[b];
        uint32_t d = depth[b];
        for (uint32_t k = 0; k < blk->inst_count; k++) {
            const ir_inst_t *in = &fn->insts.items[blk->first_inst + k];
            if (in->op == IR_JOIN_FRAME_ENTER) {
                d++;
            } else if (in->op == IR_JOIN_FRAME_EXIT && d > 0) {
                d--;
            }
        }
        const ir_term_t *t = &blk->term;
        if ((t->kind == IR_TERM_BR || t->kind == IR_TERM_COND_BR) && t->target < nb &&
            !seen[t->target]) {
            seen[t->target] = true;
            depth[t->target] = d;
            work[top++] = t->target;
        }
        if (t->kind == IR_TERM_COND_BR && t->else_bb < nb && !seen[t->else_bb]) {
            seen[t->else_bb] = true;
            depth[t->else_bb] = d;
            work[top++] = t->else_bb;
        }
    }
    return depth;
}

uint32_t ir_handle_slot(const ir_fn_t *fn, uint32_t start_block, uint32_t start_inst,
                        ir_val_t val) {
    if (val == IR_VAL_NONE || start_block >= fn->blocks.len) {
        return UINT32_MAX;
    }
    const ir_block_t *sb = &fn->blocks.items[start_block];
    uint32_t end = sb->first_inst + sb->inst_count;
    for (uint32_t idx = start_inst + 1; idx < end; idx++) {
        const ir_inst_t *nxt = &fn->insts.items[idx];
        if (nxt->op == IR_RETAIN || nxt->op == IR_RELEASE || nxt->op == IR_RELEASE_SLOT) {
            continue;
        }
        if (nxt->op == IR_STORE_SLOT && nxt->slot_op.val == val) {
            uint32_t cand = nxt->slot_op.slot;
            for (size_t i = 0; i < fn->insts.len; i++) {
                if (i == idx) {
                    continue;
                }
                const ir_inst_t *in = &fn->insts.items[i];
                if ((in->op == IR_STORE_SLOT && in->slot_op.slot == cand) ||
                    (in->op == IR_FIELD_SET && in->field_set.slot == cand)) {
                    return UINT32_MAX;
                }
            }
            return cand;
        }
        break;
    }
    return UINT32_MAX;
}

bool ir_is_handle(const ir_fn_t *fn, const uint32_t *defs, ir_val_t hv, ir_val_t spawn_val,
                  uint32_t h_slot) {
    if (spawn_val == IR_VAL_NONE) {
        return false;
    }
    if (hv == spawn_val) {
        return true;
    }
    if (h_slot != UINT32_MAX && hv < fn->nvalues && defs[hv] != UINT32_MAX) {
        const ir_inst_t *d = &fn->insts.items[defs[hv]];
        return d->op == IR_LOAD_SLOT && d->slot_op.slot == h_slot;
    }
    return false;
}
