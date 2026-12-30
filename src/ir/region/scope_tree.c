/*
 * ir/region/scope_tree.c - Per-function scope tree, natural loop detection,
 * and allocation promotion helpers for region inference.
 */

#include "ir/region/internal.h"

#include <stdint.h>
#include <string.h>

uint32_t region_find_local_scope(const fn_ctx_t *ctx, uint32_t scope_id) {
    for (size_t i = 0; i < ctx->scope_ids.len; i++) {
        if (ctx->scope_ids.items[i] == scope_id) {
            return (uint32_t)i;
        }
    }
    return UINT32_MAX;
}

uint32_t region_intern_local_scope(fn_ctx_t *ctx, uint32_t scope_id) {
    uint32_t found = region_find_local_scope(ctx, scope_id);
    if (found != UINT32_MAX) {
        return found;
    }
    uint32_t id = (uint32_t)ctx->scope_ids.len;
    if (!array_push(ctx->arena, &ctx->scope_ids, scope_id) ||
        !array_push(ctx->arena, &ctx->scope_parent, UINT32_MAX) ||
        !array_push(ctx->arena, &ctx->scope_depth, UINT32_MAX)) {
        return UINT32_MAX;
    }
    return id;
}

uint32_t region_lca_local_scope(const fn_ctx_t *ctx, uint32_t a, uint32_t b) {
    if (a == UINT32_MAX || b == UINT32_MAX) {
        return UINT32_MAX;
    }
    while (ctx->scope_depth.items[a] > ctx->scope_depth.items[b]) {
        a = ctx->scope_parent.items[a];
        if (a == UINT32_MAX) {
            return UINT32_MAX;
        }
    }
    while (ctx->scope_depth.items[b] > ctx->scope_depth.items[a]) {
        b = ctx->scope_parent.items[b];
        if (b == UINT32_MAX) {
            return UINT32_MAX;
        }
    }
    while (a != b) {
        a = ctx->scope_parent.items[a];
        b = ctx->scope_parent.items[b];
        if (a == UINT32_MAX || b == UINT32_MAX) {
            return UINT32_MAX;
        }
    }
    return a;
}

typedef array_t(ir_block_id_t) block_list_t;

/* The blocks that can come after `blk`, and how many, without repeats. */
static uint32_t successors(const ir_fn_t *fn, const ir_block_t *blk, ir_block_id_t to[2]) {
    uint32_t n = 0;
    bool two = blk->term.kind == IR_TERM_COND_BR;
    if ((two || blk->term.kind == IR_TERM_BR) && blk->term.target < fn->blocks.len) {
        to[n++] = blk->term.target;
    }
    if (two && blk->term.else_bb < fn->blocks.len && blk->term.else_bb != blk->term.target) {
        to[n++] = blk->term.else_bb;
    }
    return n;
}

/* Dominators, of the blocks that can be reached. */
typedef struct dom_t {
    uint32_t *order; /* the place of each block in reverse postorder, where 0 is the first */
    uint32_t *above; /* by place: the place of the closest block that dominates it */
} dom_t;

/* Whether each way to `b` goes through `a`. */
static bool dominates(const dom_t *dom, ir_block_id_t a, ir_block_id_t b) {
    uint32_t want = dom->order[a];
    uint32_t at = dom->order[b];
    while (at > want) {
        at = dom->above[at];
    }
    return at == want;
}

/* "A Simple, Fast Dominance Algorithm", by Cooper, Harvey and Kennedy. */
static bool find_dominators(arena_t *arena, const ir_fn_t *fn, const block_list_t *preds,
                            dom_t *dom) {
    uint32_t nb = (uint32_t)fn->blocks.len;
    dom->order = arena_alloc(arena, nb * sizeof *dom->order);
    dom->above = arena_alloc(arena, nb * sizeof *dom->above);
    ir_block_id_t *at_place = arena_alloc(arena, nb * sizeof *at_place);
    ir_block_id_t *path = arena_alloc(arena, nb * sizeof *path);
    uint8_t *tried = arena_alloc_zeroed(arena, nb * sizeof *tried); /* successors, and 1 for itself */
    if (dom->order == nullptr || dom->above == nullptr || at_place == nullptr || path == nullptr ||
        tried == nullptr) {
        return false;
    }
    uint32_t first = nb;
    uint32_t depth = 0;
    path[depth++] = 0;
    tried[0] = 1;
    while (depth > 0) {
        ir_block_id_t b = path[depth - 1];
        ir_block_id_t to[2];
        uint32_t n = successors(fn, &fn->blocks.items[b], to);
        if (tried[b] > n) {
            depth--;
            at_place[--first] = b;
            continue;
        }
        ir_block_id_t next = to[tried[b]++ - 1];
        if (tried[next] == 0) {
            tried[next] = 1;
            path[depth++] = next;
        }
    }
    uint32_t count = nb - first;
    for (uint32_t k = 0; k < count; k++) {
        dom->order[at_place[first + k]] = k;
        dom->above[k] = UINT32_MAX;
    }
    dom->above[0] = 0;
    for (bool changed = true; changed;) {
        changed = false;
        for (uint32_t k = 1; k < count; k++) {
            const block_list_t *from = &preds[at_place[first + k]];
            uint32_t above = UINT32_MAX;
            for (size_t p = 0; p < from->len; p++) {
                uint32_t other = dom->order[from->items[p]];
                if (dom->above[other] == UINT32_MAX) {
                    continue;
                }
                while (above != UINT32_MAX && above != other) {
                    if (above > other) {
                        above = dom->above[above];
                    } else {
                        other = dom->above[other];
                    }
                }
                above = other;
            }
            if (dom->above[k] != above) {
                dom->above[k] = above;
                changed = true;
            }
        }
    }
    return true;
}

bool region_derive_scope_tree_and_loops(fn_ctx_t *ctx, uint32_t *alloc_create_ls,
                                        const uint32_t *inst_alloc_idx) {
    const ir_fn_t *fn = ctx->fn;
    uint32_t nb = (uint32_t)fn->blocks.len;
    if (nb == 0) {
        return true;
    }

    scope_entry_t *entry = arena_alloc_zeroed(ctx->arena, nb * sizeof *entry);
    ir_block_id_t *queue = arena_alloc(ctx->arena, nb * sizeof *queue);
    bool *reach = arena_alloc_zeroed(ctx->arena, nb * sizeof *reach);
    array_t(uint32_t) stk = {0};
    if (entry == nullptr || queue == nullptr || reach == nullptr) {
        return false;
    }
    entry[0].set = true;
    reach[0] = true;
    uint32_t head = 0;
    uint32_t tail = 0;
    queue[tail++] = 0;

    while (head < tail) {
        ir_block_id_t b = queue[head++];
        const ir_block_t *blk = &fn->blocks.items[b];
        stk.len = 0;
        if (entry[b].len > 0) {
            if (!array_reserve(ctx->arena, &stk, entry[b].len)) {
                return false;
            }
            memcpy(stk.items, entry[b].items, entry[b].len * sizeof(uint32_t));
            stk.len = entry[b].len;
        }
        for (uint32_t i = 0; i < blk->inst_count; i++) {
            uint32_t idx = blk->first_inst + i;
            const ir_inst_t *in = &fn->insts.items[idx];
            if (in->op == IR_SCOPE_ENTER) {
                uint32_t ls = region_intern_local_scope(ctx, in->scope_id);
                if (ls == UINT32_MAX) {
                    return false;
                }
                if (ctx->scope_depth.items[ls] == UINT32_MAX) {
                    ctx->scope_parent.items[ls] = stk.len > 0 ? stk.items[stk.len - 1] : UINT32_MAX;
                    ctx->scope_depth.items[ls] = (uint32_t)stk.len;
                }
                if (!array_push(ctx->arena, &stk, ls)) {
                    return false;
                }
            } else if (in->op == IR_SCOPE_EXIT) {
                if (stk.len > 0) {
                    stk.len--;
                }
            } else if (ir_inst_allocates(in)) {
                uint32_t ai = inst_alloc_idx[idx];
                alloc_create_ls[ai] = stk.len > 0 ? stk.items[stk.len - 1] : UINT32_MAX;
            }
        }
        ir_block_id_t succs[2];
        uint32_t nsucc = successors(fn, blk, succs);
        for (uint32_t s = 0; s < nsucc; s++) {
            ir_block_id_t t = succs[s];
            if (!entry[t].set) {
                entry[t].set = true;
                reach[t] = true;
                entry[t].len = (uint32_t)stk.len;
                if (stk.len > 0) {
                    entry[t].items = arena_alloc(ctx->arena, stk.len * sizeof(uint32_t));
                    if (entry[t].items == nullptr) {
                        return false;
                    }
                    memcpy(entry[t].items, stk.items, stk.len * sizeof(uint32_t));
                }
                queue[tail++] = t;
            }
        }
    }

    block_list_t *preds = arena_alloc_zeroed(ctx->arena, nb * sizeof *preds);
    if (preds == nullptr) {
        return false;
    }
    for (uint32_t b = 0; b < nb; b++) {
        if (!reach[b]) {
            continue;
        }
        ir_block_id_t succs[2];
        uint32_t nsucc = successors(fn, &fn->blocks.items[b], succs);
        for (uint32_t s = 0; s < nsucc; s++) {
            if (!array_push(ctx->arena, &preds[succs[s]], b)) {
                return false;
            }
        }
    }

    dom_t dom = {0};
    if (!find_dominators(ctx->arena, fn, preds, &dom)) {
        return false;
    }

    size_t nls = ctx->scope_ids.len;
    size_t scope_words = bitset_words(nls);
    for (uint32_t u = 0; u < nb; u++) {
        if (!reach[u]) {
            continue;
        }
        const ir_block_t *blk = &fn->blocks.items[u];
        ir_block_id_t succs[2];
        uint32_t nsucc = successors(fn, blk, succs);
        for (uint32_t s = 0; s < nsucc; s++) {
            ir_block_id_t h = succs[s];
            if (!dominates(&dom, h, u)) {
                continue;
            }
            uint64_t *body_blocks = bitset_alloc(ctx->arena, nb);
            uint64_t *body_scopes = scope_words > 0 ? bitset_alloc(ctx->arena, nls) : nullptr;
            if (body_blocks == nullptr || (scope_words > 0 && body_scopes == nullptr)) {
                return false;
            }
            bitset_set(body_blocks, h);
            if (u != h) {
                uint32_t qh = 0;
                uint32_t qt = 0;
                bitset_set(body_blocks, u);
                queue[qt++] = u;
                while (qh < qt) {
                    ir_block_id_t x = queue[qh++];
                    for (size_t p = 0; p < preds[x].len; p++) {
                        ir_block_id_t pr = preds[x].items[p];
                        if (bitset_set(body_blocks, pr)) {
                            queue[qt++] = pr;
                        }
                    }
                }
            }
            for (uint32_t b = 0; b < nb; b++) {
                if (!bitset_test(body_blocks, b)) {
                    continue;
                }
                const ir_block_t *bb = &fn->blocks.items[b];
                for (uint32_t i = 0; i < bb->inst_count; i++) {
                    const ir_inst_t *in = &fn->insts.items[bb->first_inst + i];
                    if (in->op != IR_SCOPE_ENTER) {
                        continue;
                    }
                    uint32_t ls = region_find_local_scope(ctx, in->scope_id);
                    if (ls == UINT32_MAX) {
                        continue;
                    }
                    bool in_header = false;
                    for (uint32_t k = 0; k < entry[h].len; k++) {
                        if (entry[h].items[k] == ls) {
                            in_header = true;
                            break;
                        }
                    }
                    if (!in_header && body_scopes != nullptr) {
                        bitset_set(body_scopes, ls);
                    }
                }
            }
            loop_info_t li = {
                .header = h,
                .body_blocks = body_blocks,
                .body_scopes = body_scopes,
            };
            if (!array_push(ctx->arena, &ctx->loops, li)) {
                return false;
            }
        }
    }
    return true;
}

bool region_promote_alloc_to_rc(uint32_t a, ir_alloc_kind_t *place_kind, uint32_t *place_ls) {
    if (place_kind[a] == IR_ALLOC_RC) {
        return false;
    }
    place_kind[a] = IR_ALLOC_RC;
    place_ls[a] = UINT32_MAX;
    return true;
}

bool region_promote_alloc_to_scope(const fn_ctx_t *ctx, uint32_t a, uint32_t target_ls,
                                   ir_alloc_kind_t *place_kind, uint32_t *place_ls) {
    if (place_kind[a] == IR_ALLOC_RC) {
        return false;
    }
    if (target_ls == UINT32_MAX) {
        return region_promote_alloc_to_rc(a, place_kind, place_ls);
    }
    uint32_t next = region_lca_local_scope(ctx, place_ls[a], target_ls);
    if (next == UINT32_MAX) {
        return region_promote_alloc_to_rc(a, place_kind, place_ls);
    }
    if (next != place_ls[a]) {
        place_ls[a] = next;
        return true;
    }
    return false;
}

/* True if a loop around both `create_ls` and block `b` is not around `holder_ls`. */
static bool is_replaced_in_loop(const fn_ctx_t *ctx, uint32_t create_ls, uint32_t b,
                                uint32_t holder_ls) {
    for (size_t li = 0; li < ctx->loops.len; li++) {
        const loop_info_t *loop = &ctx->loops.items[li];
        if (bitset_test(loop->body_blocks, b) && bitset_test(loop->body_scopes, create_ls) &&
            (holder_ls == UINT32_MAX || !bitset_test(loop->body_scopes, holder_ls))) {
            return true;
        }
    }
    return false;
}

bool region_promote_alloc_for_store(const fn_ctx_t *ctx, uint32_t a, const uint32_t *create_ls,
                                    uint32_t b, uint32_t holder_ls, ir_alloc_kind_t *place_kind,
                                    uint32_t *place_ls) {
    if (create_ls[a] != UINT32_MAX && is_replaced_in_loop(ctx, create_ls[a], b, holder_ls)) {
        return region_promote_alloc_to_rc(a, place_kind, place_ls);
    }
    return region_promote_alloc_to_scope(ctx, a, holder_ls, place_kind, place_ls);
}
