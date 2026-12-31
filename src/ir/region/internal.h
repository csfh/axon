/*
 * ir/region/internal.h - Shared types and helpers for region inference.
 */

#ifndef AXON_IR_REGION_INTERNAL_H
#define AXON_IR_REGION_INTERNAL_H

#include "ir/bitset.h"
#include "ir/region.h"

typedef struct call_summary_t {
    /*
     * Per function: param_escapes[f][p] is true when param p may escape callee f. What it
     * captured comes after the parameters.
     */
    bool **param_escapes;
    /* Per function: Tarjan SCC id and whether that SCC is part of a cycle. */
    uint32_t *scc_id;
    bool *in_cycle;
} call_summary_t;

typedef struct loop_info_t {
    ir_block_id_t header;
    uint64_t *body_blocks; /* bitset over 0..nblocks-1 */
    uint64_t *body_scopes; /* bitset over local scope indices 0..nscopes-1 */
} loop_info_t;

typedef struct scope_entry_t {
    uint32_t *items;
    uint32_t len;
    bool set;
} scope_entry_t;

typedef struct fn_ctx_t {
    arena_t *arena;
    ir_module_t *mod;
    ir_fn_t *fn;

    array_t(uint32_t) scope_ids;
    array_t(uint32_t) scope_parent;
    array_t(uint32_t) scope_depth;
    array_t(loop_info_t) loops;
} fn_ctx_t;

typedef struct region_pts_t {
    uint32_t nalloc;
    uint32_t *inst_alloc_idx;
    uint32_t *alloc_inst;
    uint32_t *create_ls;
    ir_alloc_kind_t *place_kind;
    uint32_t *place_ls;
    size_t ns;
    uint32_t *slot_ls;
    size_t nw;
    /* The allocations that a value or a slot may refer to, and those that are stored in an
     * allocation. It is nullptr where there can be none. */
    uint64_t **pts_val;
    uint64_t **pts_slot;
    uint64_t **stored_pts;
    bool *is_rc_val;
    bool *is_rc_slot;
} region_pts_t;

/* True if something allocated that function `f` captured may escape it. */
bool region_captures_escape(const ir_module_t *mod, const call_summary_t *s, uint32_t f);

bool region_compute_call_summaries(arena_t *arena, const ir_module_t *mod,
                                   call_summary_t *out);

uint32_t region_find_local_scope(const fn_ctx_t *ctx, uint32_t scope_id);
uint32_t region_intern_local_scope(fn_ctx_t *ctx, uint32_t scope_id);
uint32_t region_lca_local_scope(const fn_ctx_t *ctx, uint32_t a, uint32_t b);
bool region_derive_scope_tree_and_loops(fn_ctx_t *ctx, uint32_t *alloc_create_ls,
                                        const uint32_t *inst_alloc_idx);
bool region_promote_alloc_to_rc(uint32_t a, ir_alloc_kind_t *place_kind, uint32_t *place_ls);
bool region_promote_alloc_to_scope(const fn_ctx_t *ctx, uint32_t a, uint32_t target_ls,
                                   ir_alloc_kind_t *place_kind, uint32_t *place_ls);
/*
 * For something that block `b` puts in a place in `holder_ls`, where the next value replaces it.
 * If it was made in a loop that `b` is in too, but the place is not, each round replaces what the
 * one before it made. A region would keep all of that, so it is counted, and freed right then.
 */
bool region_promote_alloc_for_store(const fn_ctx_t *ctx, uint32_t a, const uint32_t *create_ls,
                                    uint32_t b, uint32_t holder_ls, ir_alloc_kind_t *place_kind,
                                    uint32_t *place_ls);

bool region_solve_points_to(fn_ctx_t *ctx, const call_summary_t *summaries, region_pts_t *st);

#endif
