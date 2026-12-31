/*
 * ir/region/region.c - Region inference driver, placement rewrite, and pass
 * orchestration (borrow analysis, RC insertion, presizing, leaf inlining,
 * bounds-check elimination).
 */

#include "ir/borrow.h"
#include "ir/bounds.h"
#include "ir/effects.h"
#include "ir/inline.h"
#include "ir/presize.h"
#include "ir/rc.h"
#include "ir/region/internal.h"

#include <stdint.h>
#include <string.h>

static bool infer_fn(arena_t *arena, ir_module_t *mod, ir_fn_t *fn,
                     const call_summary_t *summaries) {
    uint32_t ninst = (uint32_t)fn->insts.len;
    uint32_t *inst_alloc_idx = ninst > 0 ? arena_alloc(arena, ninst * sizeof *inst_alloc_idx)
                                         : nullptr;
    if (ninst > 0 && inst_alloc_idx == nullptr) {
        return false;
    }
    uint32_t nalloc = 0;
    for (uint32_t i = 0; i < ninst; i++) {
        if (ir_inst_allocates(&fn->insts.items[i])) {
            inst_alloc_idx[i] = nalloc++;
        } else {
            inst_alloc_idx[i] = UINT32_MAX;
        }
    }
    if (nalloc == 0) {
        return true;
    }

    uint32_t *alloc_inst = arena_alloc(arena, nalloc * sizeof *alloc_inst);
    uint32_t *create_ls = arena_alloc(arena, nalloc * sizeof *create_ls);
    ir_alloc_kind_t *place_kind = arena_alloc(arena, nalloc * sizeof *place_kind);
    uint32_t *place_ls = arena_alloc(arena, nalloc * sizeof *place_ls);
    if (alloc_inst == nullptr || create_ls == nullptr || place_kind == nullptr ||
        place_ls == nullptr) {
        return false;
    }
    for (uint32_t i = 0; i < ninst; i++) {
        if (inst_alloc_idx[i] != UINT32_MAX) {
            alloc_inst[inst_alloc_idx[i]] = i;
            create_ls[inst_alloc_idx[i]] = UINT32_MAX;
        }
    }

    fn_ctx_t ctx = {.arena = arena, .mod = mod, .fn = fn};
    if (!region_derive_scope_tree_and_loops(&ctx, create_ls, inst_alloc_idx)) {
        return false;
    }

    for (uint32_t a = 0; a < nalloc; a++) {
        if (create_ls[a] == UINT32_MAX) {
            place_kind[a] = IR_ALLOC_RC;
            place_ls[a] = UINT32_MAX;
        } else {
            place_kind[a] = IR_ALLOC_REGION;
            place_ls[a] = create_ls[a];
        }
    }
    /* The condition of a loop runs each round, but is in the scope around the loop. What it makes is
     * counted, so that it is freed each round (only tests make an IR_ALLOC, which has no counts). */
    for (size_t li = 0; li < ctx.loops.len; li++) {
        const loop_info_t *loop = &ctx.loops.items[li];
        for (uint32_t b = 0; b < fn->blocks.len; b++) {
            const ir_block_t *blk = &fn->blocks.items[b];
            for (uint32_t i = 0; bitset_test(loop->body_blocks, b) && i < blk->inst_count; i++) {
                uint32_t a = inst_alloc_idx[blk->first_inst + i];
                if (a != UINT32_MAX && create_ls[a] != UINT32_MAX &&
                    fn->insts.items[blk->first_inst + i].op != IR_ALLOC &&
                    !bitset_test(loop->body_scopes, create_ls[a])) {
                    place_kind[a] = IR_ALLOC_RC;
                    place_ls[a] = UINT32_MAX;
                }
            }
        }
    }

    size_t ns = fn->slots.len;
    uint32_t *slot_ls = ns > 0 ? arena_alloc(arena, ns * sizeof *slot_ls) : nullptr;
    if (ns > 0 && slot_ls == nullptr) {
        return false;
    }
    for (size_t s = 0; s < ns; s++) {
        slot_ls[s] = fn->slots.items[s].scope_id != UINT32_MAX
                         ? region_find_local_scope(&ctx, fn->slots.items[s].scope_id)
                         : UINT32_MAX;
    }

    size_t nw = bitset_words(nalloc);
    size_t nv = fn->nvalues > 0 ? fn->nvalues : 1;
    size_t nsa = ns > 0 ? ns : 1;
    uint64_t **pts_val = arena_alloc_zeroed(arena, nv * sizeof *pts_val);
    uint64_t **pts_slot = arena_alloc_zeroed(arena, nsa * sizeof *pts_slot);
    uint64_t **stored_pts = arena_alloc_zeroed(arena, nalloc * sizeof *stored_pts);
    bool *is_rc_val = arena_alloc_zeroed(arena, nv * sizeof(bool));
    bool *is_rc_slot = arena_alloc_zeroed(arena, nsa * sizeof(bool));
    if (pts_val == nullptr || pts_slot == nullptr || stored_pts == nullptr ||
        is_rc_val == nullptr || is_rc_slot == nullptr) {
        return false;
    }

    /* A number does not refer to an allocation, not even to that of the list that it was in. */
    bool any_raw = false;
    for (uint32_t a = 0; a < nalloc; a++) {
        any_raw = any_raw || fn->insts.items[alloc_inst[a]].op == IR_ALLOC; /* of any type */
    }
    for (uint32_t i = 0; i < ninst; i++) {
        const ir_inst_t *in = &fn->insts.items[i];
        if (in->result < fn->nvalues && (any_raw || ir_type_is_rc_capable(mod, in->type))) {
            pts_val[in->result] = bitset_alloc(arena, nalloc);
            if (pts_val[in->result] == nullptr) {
                return false;
            }
        }
    }
    for (size_t s = 0; s < ns; s++) {
        if (any_raw || ir_type_is_rc_capable(mod, fn->slots.items[s].type)) {
            pts_slot[s] = bitset_alloc(arena, nalloc);
            if (pts_slot[s] == nullptr) {
                return false;
            }
        }
    }
    for (uint32_t a = 0; a < nalloc; a++) {
        const ir_inst_t *in = &fn->insts.items[alloc_inst[a]];
        bool holds = in->op == IR_ALLOC || in->op == IR_LIST_NEW || in->op == IR_MAP_NEW ||
                     in->op == IR_CLOSURE_NEW;
        stored_pts[a] = holds ? bitset_alloc(arena, nalloc) : nullptr;
        if (holds && stored_pts[a] == nullptr) {
            return false;
        }
        if (in->result < fn->nvalues && pts_val[in->result] != nullptr) {
            bitset_set(pts_val[in->result], a);
        }
    }
    /* Parameters and captures of RC-capable types may carry external RC-owned values. */
    for (uint32_t p = 0; p < fn->nparams; p++) {
        ir_slot_id_t ps = fn->params[p];
        if (ps < ns && ir_type_is_rc_capable(mod, fn->slots.items[ps].type)) {
            is_rc_slot[ps] = true;
        }
    }
    for (uint32_t c = 0; c < fn->ncaptures; c++) {
        ir_slot_id_t cs = fn->captures[c];
        if (cs < ns && ir_type_is_rc_capable(mod, fn->slots.items[cs].type)) {
            is_rc_slot[cs] = true;
        }
    }


    region_pts_t pts = {
        .nalloc = nalloc,
        .inst_alloc_idx = inst_alloc_idx,
        .alloc_inst = alloc_inst,
        .create_ls = create_ls,
        .place_kind = place_kind,
        .place_ls = place_ls,
        .ns = ns,
        .slot_ls = slot_ls,
        .nw = nw,
        .pts_val = pts_val,
        .pts_slot = pts_slot,
        .stored_pts = stored_pts,
        .is_rc_val = is_rc_val,
        .is_rc_slot = is_rc_slot,
    };
    if (!region_solve_points_to(&ctx, summaries, &pts)) {
        return false;
    }

    size_t nls = ctx.scope_ids.len;
    bool *needs_region = nls > 0 ? arena_alloc_zeroed(arena, nls * sizeof *needs_region) : nullptr;
    if (nls > 0 && needs_region == nullptr) {
        return false;
    }
    bool any_region = false;
    for (uint32_t a = 0; a < nalloc; a++) {
        ir_inst_t *in = &fn->insts.items[alloc_inst[a]];
        if (place_kind[a] == IR_ALLOC_REGION && place_ls[a] < nls) {
            ir_inst_set_alloc(in, IR_ALLOC_REGION, ctx.scope_ids.items[place_ls[a]]);
            needs_region[place_ls[a]] = true;
            any_region = true;
        } else {
            ir_inst_set_alloc(in, IR_ALLOC_RC, UINT32_MAX);
        }
    }

    for (size_t s = 0; s < ns; s++) {
        ir_slot_t *sl = &fn->slots.items[s];
        bool any = false;
        bool rc = false;
        uint32_t joined_ls = UINT32_MAX;
        BITSET_EACH(a, pts_slot[s], nalloc) {
            any = true;
            if (place_kind[a] == IR_ALLOC_RC) {
                rc = true;
                break;
            }
            joined_ls = joined_ls == UINT32_MAX ? place_ls[a]
                                                : region_lca_local_scope(&ctx, joined_ls, place_ls[a]);
        }
        if (!any) {
            sl->alloc_kind = IR_ALLOC_NONE;
            sl->alloc_scope = UINT32_MAX;
        } else if (rc || joined_ls == UINT32_MAX) {
            sl->alloc_kind = IR_ALLOC_RC;
            sl->alloc_scope = UINT32_MAX;
        } else {
            sl->alloc_kind = IR_ALLOC_REGION;
            sl->alloc_scope = ctx.scope_ids.items[joined_ls];
        }
    }

    if (!any_region) {
        return true;
    }

    ir_inst_array_t rebuilt = {0};
    if (!array_reserve(arena, &rebuilt, fn->insts.len + 2 * nls)) {
        return false;
    }
    for (size_t b = 0; b < fn->blocks.len; b++) {
        ir_block_t *blk = &fn->blocks.items[b];
        uint32_t new_first = (uint32_t)rebuilt.len;
        for (uint32_t i = 0; i < blk->inst_count; i++) {
            ir_inst_t in = fn->insts.items[blk->first_inst + i];
            if (in.op == IR_SCOPE_EXIT) {
                uint32_t ls = region_find_local_scope(&ctx, in.scope_id);
                if (ls != UINT32_MAX && needs_region[ls]) {
                    ir_inst_t rex = {
                        .op = IR_REGION_EXIT,
                        .tok_op = TOK_EOF,
                        .result = IR_VAL_NONE,
                        .type = TYPE_UNIT,
                        .aux_type = TYPE_NONE,
                        .scope_id = in.scope_id,
                    };
                    if (!array_push(arena, &rebuilt, rex)) {
                        return false;
                    }
                }
            }
            if (!array_push(arena, &rebuilt, in)) {
                return false;
            }
            if (in.op == IR_SCOPE_ENTER) {
                uint32_t ls = region_find_local_scope(&ctx, in.scope_id);
                if (ls != UINT32_MAX && needs_region[ls]) {
                    ir_inst_t ren = {
                        .op = IR_REGION_ENTER,
                        .tok_op = TOK_EOF,
                        .result = IR_VAL_NONE,
                        .type = TYPE_UNIT,
                        .aux_type = TYPE_NONE,
                        .scope_id = in.scope_id,
                    };
                    if (!array_push(arena, &rebuilt, ren)) {
                        return false;
                    }
                }
            }
        }
        blk->first_inst = new_first;
        blk->inst_count = (uint32_t)(rebuilt.len - new_first);
    }
    fn->insts = rebuilt;
    return true;
}

bool ir_infer_regions_ex(ir_module_t *mod, bool allow_inline) {
    if (mod == nullptr || !mod->ok || mod->oom || mod->arena == nullptr) {
        if (mod != nullptr && !mod->oom && mod->error == nullptr) {
            mod->error = "cannot run region inference on invalid IR module";
        }
        return false;
    }
    if (mod->fns.len == 0) {
        return true;
    }
    call_summary_t summaries = {0};
    if (!region_compute_call_summaries(mod->arena, mod, &summaries)) {
        mod->oom = true;
        return false;
    }
    for (size_t f = 0; f < mod->fns.len; f++) {
        if (!infer_fn(mod->arena, mod, &mod->fns.items[f], &summaries)) {
            mod->oom = true;
            return false;
        }
    }
    bool **param_borrowed = nullptr;
    if (!ir_compute_borrowed_params(mod->arena, mod, &param_borrowed)) {
        mod->oom = true;
        return false;
    }
    for (size_t f = 0; f < mod->fns.len; f++) {
        mod->fns.items[f].param_borrowed = param_borrowed[f];
    }
    /* Without inlining, any function may be replaced by another while the program runs. */
    if (allow_inline && !ir_find_call_effects(mod)) {
        return false;
    }
    if (!ir_insert_rc(mod->arena, mod, (const bool *const *)param_borrowed)) {
        return false;
    }
    if (!ir_make_range_loops(mod) || !ir_presize_lists(mod)) {
        return false;
    }
    if (allow_inline && (!ir_inline_leaves(mod) || !ir_view_cuts(mod))) {
        return false;
    }
    if (!ir_elim_bounds_checks(mod)) {
        return false;
    }
    return true;
}

bool ir_infer_regions(ir_module_t *mod) {
    return ir_infer_regions_ex(mod, true);
}
