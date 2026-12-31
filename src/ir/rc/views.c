/*
 * ir/rc/views.c - Lets `str.cut` give a part of the text it cuts instead of a copy.
 *
 * That is right as long as the variable with the text keeps it, and nothing keeps the part: it is
 * only compared, printed, looked up, or copied into another text, all in the block that cut it.
 * Like any text without an owner, the part has a count that nothing changes.
 */

#include "ir/rc/internal.h"

#include <string.h>

#include "types/rtcall.h"

static bool is_cut(const ir_inst_t *in) {
    return in->op == IR_RTCALL && strcmp(rtcall_get(in->rtcall.id)->name, "str_cut") == 0;
}

/* True if `in` is done with the texts it is given when it ends. */
static bool only_reads_texts(const ir_inst_t *in) {
    switch (in->op) {
    case IR_BINOP:
    case IR_PRINT:
    case IR_STR_BUILD:
    case IR_STR_LEN:
    case IR_STR_GET:
    case IR_STR_PARSE_INT:
    case IR_STR_PARSE_FLOAT:
    case IR_MAP_GET:
    case IR_MAP_HAS:
    case IR_RTCALL:
    case IR_RELEASE:
        return true;
    default:
        return false;
    }
}

/* Counts the uses of each value, except for those that give up its count. */
static bool count_uses(arena_t *arena, const ir_module_t *mod, const ir_fn_t *fn,
                       uint32_t *count) {
    rc_use_array_t uses = {0};
    for (size_t b = 0; b < fn->blocks.len; b++) {
        const ir_block_t *blk = &fn->blocks.items[b];
        for (uint32_t k = 0; k < blk->inst_count; k++) {
            const ir_inst_t *in = &fn->insts.items[blk->first_inst + k];
            ir_val_t other = in->op == IR_RETAIN      ? in->unop.operand
                             : in->op == IR_PTR_STORE ? in->binop.rhs
                                                      : IR_VAL_NONE;
            if (other < fn->nvalues) {
                count[other]++;
            }
            if (!rc_inst_uses(arena, mod, fn, in, nullptr, &uses)) {
                return false;
            }
            for (size_t u = 0; u < uses.len; u++) {
                count[uses.items[u].val]++;
            }
        }
        if (blk->has_term && blk->term.kind == IR_TERM_RET && blk->term.ret_val < fn->nvalues) {
            count[blk->term.ret_val]++;
        }
    }
    return true;
}

/* The slot that the text of the cut at `at` was loaded from, and where, or UINT32_MAX. */
static ir_slot_id_t find_source(const ir_fn_t *fn, const ir_block_t *blk, uint32_t at,
                                uint32_t *loaded_at) {
    const ir_inst_t *insts = &fn->insts.items[blk->first_inst];
    for (uint32_t k = at; k-- > 0;) {
        if (insts[k].result == insts[at].rtcall.args[0]) {
            *loaded_at = k;
            return insts[k].op == IR_LOAD_SLOT ? insts[k].slot_op.slot : UINT32_MAX;
        }
    }
    return UINT32_MAX;
}

/* True if all `count` uses of the cut at `at` read it while its text is still in its variable. */
static bool may_be_view(arena_t *arena, const ir_module_t *mod, const ir_fn_t *fn,
                        const ir_block_t *blk, uint32_t at, uint32_t count, bool *oom) {
    const ir_inst_t *insts = &fn->insts.items[blk->first_inst];
    uint32_t loaded_at = 0;
    ir_slot_id_t source = find_source(fn, blk, at, &loaded_at);
    if (source == UINT32_MAX) {
        return false;
    }
    rc_use_array_t uses = {0};
    for (uint32_t k = loaded_at + 1; k < blk->inst_count && count > 0; k++) {
        const ir_inst_t *in = &insts[k];
        if (rc_inst_may_clobber_slot(in, source)) {
            return false;
        }
        if (k <= at) {
            continue;
        }
        if (!rc_inst_uses(arena, mod, fn, in, nullptr, &uses)) {
            *oom = true;
            return false;
        }
        for (size_t u = 0; u < uses.len; u++) {
            if (uses.items[u].val != insts[at].result) {
                continue;
            }
            bool taken = in->op == IR_STR_BUILD && (in->flags & IR_F_MOVED) != 0 && u == 0;
            if (taken || !only_reads_texts(in)) {
                return false;
            }
            count--;
        }
    }
    return count == 0;
}

bool ir_view_cuts(ir_module_t *mod) {
    for (size_t f = 0; f < mod->fns.len; f++) {
        ir_fn_t *fn = &mod->fns.items[f];
        uint32_t *count = nullptr;
        for (size_t b = 0; b < fn->blocks.len; b++) {
            const ir_block_t *blk = &fn->blocks.items[b];
            for (uint32_t k = 0; k < blk->inst_count; k++) {
                ir_inst_t *in = &fn->insts.items[blk->first_inst + k];
                if (!is_cut(in)) {
                    continue;
                }
                if (count == nullptr) {
                    count = arena_alloc_zeroed(mod->arena, fn->nvalues * sizeof *count);
                    if (count == nullptr || !count_uses(mod->arena, mod, fn, count)) {
                        mod->oom = true;
                        return false;
                    }
                }
                if (may_be_view(mod->arena, mod, fn, blk, k, count[in->result], &mod->oom)) {
                    in->flags |= IR_F_VIEW;
                }
                if (mod->oom) {
                    return false;
                }
            }
        }
    }
    return true;
}
