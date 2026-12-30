/*
 * ir/borrow.c - Which parameters a function only borrows.
 *
 * A borrowed parameter costs the caller nothing: the caller keeps its count for
 * as long as the call takes. Where a function returns, stores or captures what
 * is in such a parameter, `ir/rc` retains it at that point. So only a function
 * that writes to the slot of a parameter, and so drops what the caller put
 * there, has to own it. Changing a list in place does not write to the slot.
 *
 * A string is different if the last thing that a function does with it is to keep
 * it or to append to it, as in `(s) { ^ s + 'x' }`. Such a function owns it too: a
 * caller that has no more use for it gives its count, and `ir/rc` can then append in
 * place instead of copying it.
 */

#include "ir/borrow.h"

#include <stdint.h>
#include <string.h>

static bool is_borrowed(const ir_fn_t *fn, ir_slot_id_t slot, const bool *borrowed) {
    for (uint32_t p = 0; p < fn->nparams; p++) {
        if (fn->params[p] == slot) {
            return borrowed[p];
        }
    }
    return false;
}

static void disown(const ir_fn_t *fn, ir_slot_id_t slot, bool *borrowed) {
    for (uint32_t p = 0; p < fn->nparams; p++) {
        if (fn->params[p] == slot) {
            borrowed[p] = false;
        }
    }
}

/* Whether the value of the load at `i` is stored, or is what a longer string starts with. */
static bool is_kept(const ir_fn_t *fn, const ir_block_t *blk, uint32_t i) {
    const ir_inst_t *load = &fn->insts.items[blk->first_inst + i];
    for (uint32_t k = i + 1; k < blk->inst_count; k++) {
        const ir_inst_t *in = load - i + k;
        if (in->op == IR_STORE_SLOT && in->slot_op.val == load->result) {
            return true;
        }
        if (in->op == IR_STR_BUILD && in->str_build.part_count > 1) {
            const ir_str_part_t *first = &fn->str_parts.items[in->str_build.part_start];
            if (first->is_hole && first->val == load->result && first->type == in->type &&
                first->json == TYPE_NONE) {
                return true;
            }
        }
    }
    return false;
}

/*
 * Disowns the strings of which the last use, in a block that returns or in the first one, is to
 * keep them. In any other block there may be another round, with one more use.
 * `reads` and `read_in` have an element for each slot.
 */
static void disown_kept(const ir_fn_t *fn, uint32_t *reads, size_t *read_in, bool *borrowed) {
    memset(reads, 0, fn->slots.len * sizeof *reads);
    for (size_t b = fn->blocks.len; b-- > 0;) {
        const ir_block_t *blk = &fn->blocks.items[b];
        for (uint32_t i = blk->inst_count; i-- > 0;) {
            const ir_inst_t *in = &fn->insts.items[blk->first_inst + i];
            ir_slot_id_t s = in->slot_op.slot;
            if (in->op != IR_LOAD_SLOT || fn->slots.items[s].type != TYPE_STR) {
                continue;
            }
            bool is_last = blk->term.kind == IR_TERM_RET ? reads[s] == 0 || read_in[s] != b
                                                         : b == 0 && reads[s] == 0;
            if (is_last && is_borrowed(fn, s, borrowed) && is_kept(fn, blk, i)) {
                disown(fn, s, borrowed);
            }
            reads[s]++;
            read_in[s] = b;
        }
    }
}

bool ir_compute_borrowed_params(arena_t *arena, const ir_module_t *mod, bool ***out_borrowed) {
    bool **borrowed = arena_alloc_zeroed(arena, mod->fns.len * sizeof *borrowed);
    if (borrowed == nullptr) {
        return false;
    }
    size_t max = 1;
    for (size_t f = 0; f < mod->fns.len; f++) {
        max = mod->fns.items[f].slots.len > max ? mod->fns.items[f].slots.len : max;
    }
    uint32_t *reads = arena_alloc(arena, max * sizeof *reads);
    size_t *read_in = arena_alloc(arena, max * sizeof *read_in);
    if (reads == nullptr || read_in == nullptr) {
        return false;
    }
    for (size_t f = 0; f < mod->fns.len; f++) {
        const ir_fn_t *fn = &mod->fns.items[f];
        borrowed[f] = arena_alloc_zeroed(arena, (fn->nparams > 0 ? fn->nparams : 1) * sizeof(bool));
        if (borrowed[f] == nullptr) {
            return false;
        }
        for (uint32_t p = 0; p < fn->nparams; p++) {
            ir_slot_id_t s = fn->params[p];
            borrowed[f][p] = s < fn->slots.len && ir_type_is_rc_capable(mod, fn->slots.items[s].type);
        }
        for (size_t b = 0; b < fn->blocks.len; b++) {
            const ir_block_t *blk = &fn->blocks.items[b];
            for (uint32_t i = 0; i < blk->inst_count; i++) {
                const ir_inst_t *in = &fn->insts.items[blk->first_inst + i];
                if (in->op == IR_STORE_SLOT) {
                    disown(fn, in->slot_op.slot, borrowed[f]);
                } else if (in->op == IR_FIELD_SET && ir_type_is_rc_capable(mod, in->aux_type)) {
                    disown(fn, in->field_set.slot, borrowed[f]);
                }
            }
        }
        disown_kept(fn, reads, read_in, borrowed[f]);
    }
    *out_borrowed = borrowed;
    return true;
}
