/*
 * llvmgen/emit/map_table.c - Finding, putting and removing map entries, in code made
 * for each map type.
 *
 * With the type known, keys are compared in place and sizes are constants. The table is
 * the one of runtime/axon_map.c, which does what is rare: making room.
 */

#include "llvmgen/internal.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

/* The fields of `axon_map_t`. */
enum { MAP_ENTRIES = 0, MAP_BUCKETS = 1, MAP_LEN = 2, MAP_USED = 3, MAP_ENTRY_CAP = 4,
       MAP_BUCKET_CAP = 5 };

/* What a bucket holds when it is not of an entry. */
static constexpr int32_t BUCKET_EMPTY = -1;
static constexpr int32_t BUCKET_TOMBSTONE = -2;

/* Of an entry: `{ i64 hash, i8 alive, key, value }`. */
static constexpr uint64_t ENTRY_ALIVE_OFF = 8;

/* A function `(ptr map, i64 hash, key, ...)` that is being emitted. */
typedef struct table_fn_t {
    gen_t *g;
    LLVMBuilderRef caller; /* what `g->builder` was */
    LLVMValueRef fn;
    lg_map_layout_t ml;
    type_id_t key_ty;
    type_id_t val_ty;
    LLVMValueRef map;
    LLVMValueRef hash;
    LLVMValueRef key;
} table_fn_t;

/* Where a search ended. */
typedef struct probe_t {
    LLVMBasicBlockRef miss; /* the block for when no entry has the key */
    LLVMValueRef free_slot; /* in `miss`: the bucket for a new entry, if asked for */
    LLVMValueRef slot;      /* the bucket of the entry that was found */
    LLVMValueRef entry;     /* the entry itself */
} probe_t;

static LLVMValueRef const_i64(gen_t *g, uint64_t v) {
    return LLVMConstInt(LLVMInt64TypeInContext(g->ctx), v, 0);
}

static LLVMValueRef const_i32(gen_t *g, int32_t v) {
    return LLVMConstInt(LLVMInt32TypeInContext(g->ctx), (uint64_t)(int64_t)v, 1);
}

static LLVMValueRef field_ptr(table_fn_t *t, unsigned field) {
    return LLVMBuildStructGEP2(t->g->builder, lg_llvm_map_header_type(t->g->ctx), t->map, field,
                               "fieldp");
}

static LLVMValueRef load_field(table_fn_t *t, unsigned field, const char *name) {
    LLVMTypeRef ty = field == MAP_ENTRIES || field == MAP_BUCKETS
                         ? LLVMPointerTypeInContext(t->g->ctx, 0)
                         : LLVMInt64TypeInContext(t->g->ctx);
    return LLVMBuildLoad2(t->g->builder, ty, field_ptr(t, field), name);
}

static void add_to_field(table_fn_t *t, unsigned field, int64_t by) {
    LLVMValueRef sum = LLVMBuildAdd(t->g->builder, load_field(t, field, "old"),
                                    const_i64(t->g, (uint64_t)by), "new");
    LLVMBuildStore(t->g->builder, sum, field_ptr(t, field));
}

static LLVMValueRef byte_ptr(gen_t *g, LLVMValueRef base, uint64_t off) {
    LLVMValueRef at = const_i64(g, off);
    return LLVMBuildInBoundsGEP2(g->builder, LLVMInt8TypeInContext(g->ctx), base, &at, 1, "at");
}

static LLVMValueRef entry_ptr(table_fn_t *t, LLVMValueRef entries, LLVMValueRef idx) {
    LLVMValueRef off = LLVMBuildMul(t->g->builder, idx, const_i64(t->g, t->ml.entry_sz), "eoff");
    return LLVMBuildInBoundsGEP2(t->g->builder, LLVMInt8TypeInContext(t->g->ctx), entries, &off, 1,
                                 "entry");
}

static LLVMValueRef bucket_ptr(table_fn_t *t, LLVMValueRef buckets, LLVMValueRef slot) {
    return LLVMBuildInBoundsGEP2(t->g->builder, LLVMInt32TypeInContext(t->g->ctx), buckets, &slot,
                                 1, "bucketp");
}

/* What a bucket that holds an entry with this hash is, apart from the index: the bits of the hash
 * above it, and no sign. `mask` is one less than the number of buckets. */
static LLVMValueRef tag_of(table_fn_t *t, LLVMValueRef mask) {
    LLVMBuilderRef b = t->g->builder;
    LLVMTypeRef i32_ty = LLVMInt32TypeInContext(t->g->ctx);
    LLVMValueRef rest = LLVMBuildAnd(b, t->hash, LLVMBuildNot(b, mask, "above"), "rest");
    return LLVMBuildAnd(b, LLVMBuildTrunc(b, rest, i32_ty, "rest32"), const_i32(t->g, INT32_MAX),
                        "tag");
}

static LLVMBasicBlockRef add_block(table_fn_t *t, const char *name) {
    return LLVMAppendBasicBlockInContext(t->g->ctx, t->fn, name);
}

/* Runs `rare` when `cond` holds, which LLVM is told it seldom does. Goes on in `next`. */
static void branch_rare(gen_t *g, LLVMValueRef cond, LLVMBasicBlockRef rare,
                        LLVMBasicBlockRef next) {
    LLVMTypeRef i32_ty = LLVMInt32TypeInContext(g->ctx);
    LLVMMetadataRef weights[3] = {
        LLVMMDStringInContext2(g->ctx, "branch_weights", 14),
        LLVMValueAsMetadata(LLVMConstInt(i32_ty, 1, 0)),
        LLVMValueAsMetadata(LLVMConstInt(i32_ty, 2000, 0)),
    };
    LLVMValueRef br = LLVMBuildCondBr(g->builder, cond, rare, next);
    LLVMSetMetadata(br, LLVMGetMDKindIDInContext(g->ctx, "prof", 4),
                    LLVMMetadataAsValue(g->ctx, LLVMMDNodeInContext2(g->ctx, weights, 3)));
}

/*
 * Starts `internal ret @axon.map.<what>.<map_ty>(ptr map, i64 hash, key[, value])`. Returns
 * false when there is nothing to emit: `t->fn` is then the function from before, or null
 * for a type that has no LLVM type.
 */
static bool begin_fn(table_fn_t *t, gen_t *g, type_id_t map_ty, const char *what,
                     LLVMTypeRef ret_ty, bool with_val) {
    char name[64];
    snprintf(name, sizeof name, "axon.map.%s.%" PRIu32, what, map_ty);
    *t = (table_fn_t){.g = g, .fn = LLVMGetNamedFunction(g->mod, name)};
    const map_sig_t *sig = type_map_sig(g->ir->types, map_ty);
    if (t->fn != nullptr || sig == nullptr) {
        return false;
    }
    LLVMTypeRef params[4] = {
        LLVMPointerTypeInContext(g->ctx, 0),
        LLVMInt64TypeInContext(g->ctx),
        lg_llvm_type_of(g, sig->key),
        with_val ? lg_llvm_type_of(g, sig->val) : nullptr,
    };
    if (params[2] == nullptr || (with_val && params[3] == nullptr)) {
        return false;
    }
    t->fn = LLVMAddFunction(g->mod, name,
                            LLVMFunctionType(ret_ty, params, with_val ? 4 : 3, 0));
    LLVMSetLinkage(t->fn, LLVMInternalLinkage);
    lg_add_fn_attr(g, t->fn, "nounwind");
    lg_add_fn_attr(g, t->fn, "inlinehint");
    lg_add_ref_attrs(g, t->fn, 1, map_ty);
    t->ml = lg_compute_map_layout_raw(g->ctx, g->ir->types, g->ir->shapes, 0, map_ty);
    t->key_ty = sig->key;
    t->val_ty = sig->val;
    t->map = LLVMGetParam(t->fn, 0);
    t->hash = LLVMGetParam(t->fn, 1);
    t->key = LLVMGetParam(t->fn, 2);
    t->caller = g->builder;
    g->builder = LLVMCreateBuilderInContext(g->ctx);
    LLVMPositionBuilderAtEnd(g->builder, add_block(t, "entry"));
    return true;
}

static LLVMValueRef end_fn(table_fn_t *t) {
    LLVMDisposeBuilder(t->g->builder);
    t->g->builder = t->caller;
    return t->fn;
}

/* Goes to `differs` unless `entry` has the key. Comparing the hash first saves longer keys. */
static void compare_key(table_fn_t *t, LLVMValueRef entry, LLVMBasicBlockRef same,
                        LLVMBasicBlockRef differs) {
    gen_t *g = t->g;
    if (!type_is_int(t->key_ty) && t->key_ty != TYPE_BOOL && t->key_ty != TYPE_DURATION) {
        LLVMValueRef hash =
            LLVMBuildLoad2(g->builder, LLVMInt64TypeInContext(g->ctx), entry, "ehash");
        LLVMBasicBlockRef same_hash = add_block(t, "same_hash");
        LLVMBuildCondBr(g->builder,
                        LLVMBuildICmp(g->builder, LLVMIntEQ, hash, t->hash, "hasheq"), same_hash,
                        differs);
        LLVMPositionBuilderAtEnd(g->builder, same_hash);
    }
    LLVMValueRef key = LLVMBuildLoad2(g->builder, lg_llvm_type_of(g, t->key_ty),
                                      byte_ptr(g, entry, t->ml.key_off), "ekey");
    LLVMBuildCondBr(g->builder, lg_emit_eq(g, key, t->key, t->key_ty, false), same, differs);
}

/* The bucket in `tomb`, or `slot` if there is none in it yet. */
static LLVMValueRef this_or_tomb(gen_t *g, LLVMValueRef slot, LLVMValueRef tomb) {
    LLVMValueRef seen =
        LLVMBuildLoad2(g->builder, LLVMInt64TypeInContext(g->ctx), tomb, "seen");
    LLVMValueRef none =
        LLVMBuildICmp(g->builder, LLVMIntEQ, seen, const_i64(g, UINT64_MAX), "no_tomb");
    return LLVMBuildSelect(g->builder, none, slot, seen, "free_slot");
}

/*
 * Searches for the key, and leaves the builder where it was found. There is always an
 * empty bucket to stop at, and a bucket never holds the index of an entry that is dead.
 */
static probe_t emit_probe(table_fn_t *t, bool want_free_slot) {
    gen_t *g = t->g;
    LLVMTypeRef i64_ty = LLVMInt64TypeInContext(g->ctx);
    LLVMBasicBlockRef start = LLVMGetInsertBlock(g->builder);
    LLVMBasicBlockRef head = add_block(t, "probe");
    LLVMBasicBlockRef other = add_block(t, "other");
    LLVMBasicBlockRef no_entry = add_block(t, "no_entry");
    LLVMBasicBlockRef tombstone = add_block(t, "tombstone");
    LLVMBasicBlockRef compare = add_block(t, "compare");
    LLVMBasicBlockRef next = add_block(t, "next");
    LLVMBasicBlockRef found = add_block(t, "found");
    LLVMBasicBlockRef miss = add_block(t, "miss");
    probe_t p = {.miss = miss};

    LLVMValueRef mask = LLVMBuildSub(g->builder, load_field(t, MAP_BUCKET_CAP, "bucket_cap"),
                                     const_i64(g, 1), "mask");
    LLVMValueRef buckets = load_field(t, MAP_BUCKETS, "buckets");
    LLVMValueRef entries = load_field(t, MAP_ENTRIES, "entries");
    LLVMValueRef first = LLVMBuildAnd(g->builder, t->hash, mask, "first");
    LLVMValueRef tag = tag_of(t, mask);
    LLVMTypeRef i32_ty = LLVMInt32TypeInContext(g->ctx);
    LLVMValueRef index_bits = LLVMBuildTrunc(g->builder, mask, i32_ty, "index_bits");
    LLVMValueRef tomb = nullptr; /* holds the first tombstone that was passed */
    if (want_free_slot) {
        tomb = LLVMBuildAlloca(g->builder, i64_ty, "tomb");
        LLVMBuildStore(g->builder, const_i64(g, UINT64_MAX), tomb);
    }
    LLVMBuildBr(g->builder, head);

    LLVMPositionBuilderAtEnd(g->builder, head);
    p.slot = LLVMBuildPhi(g->builder, i64_ty, "slot");
    LLVMValueRef bucket = LLVMBuildLoad2(g->builder, i32_ty,
                                         bucket_ptr(t, buckets, p.slot), "bucket");
    /* Without the tag, only the index is left. If the tag or the sign is another, more is. */
    LLVMValueRef idx = LLVMBuildXor(g->builder, bucket, tag, "idx");
    LLVMBuildCondBr(g->builder,
                    LLVMBuildICmp(g->builder, LLVMIntULE, idx, index_bits, "same_tag"), compare,
                    other);

    LLVMPositionBuilderAtEnd(g->builder, other);
    LLVMBuildCondBr(g->builder,
                    LLVMBuildICmp(g->builder, LLVMIntSGE, bucket, const_i32(g, 0), "is_entry"),
                    next, no_entry);

    LLVMPositionBuilderAtEnd(g->builder, no_entry);
    LLVMBuildCondBr(g->builder,
                    LLVMBuildICmp(g->builder, LLVMIntEQ, bucket, const_i32(g, BUCKET_EMPTY),
                                  "is_empty"),
                    miss, tombstone);

    LLVMPositionBuilderAtEnd(g->builder, tombstone);
    if (want_free_slot) {
        LLVMBuildStore(g->builder, this_or_tomb(g, p.slot, tomb), tomb);
    }
    LLVMBuildBr(g->builder, next);

    LLVMPositionBuilderAtEnd(g->builder, compare);
    LLVMValueRef idx64 = LLVMBuildZExt(g->builder, idx, i64_ty, "idx64");
    p.entry = entry_ptr(t, entries, idx64);
    compare_key(t, p.entry, found, next);

    LLVMPositionBuilderAtEnd(g->builder, next);
    LLVMValueRef after = LLVMBuildAnd(
        g->builder, LLVMBuildAdd(g->builder, p.slot, const_i64(g, 1), "inc"), mask, "after");
    LLVMBuildBr(g->builder, head);
    LLVMAddIncoming(p.slot, (LLVMValueRef[]){first, after}, (LLVMBasicBlockRef[]){start, next}, 2);

    if (want_free_slot) {
        LLVMPositionBuilderAtEnd(g->builder, miss);
        p.free_slot = this_or_tomb(g, p.slot, tomb);
    }
    LLVMPositionBuilderAtEnd(g->builder, found);
    return p;
}

static void release(table_fn_t *t, type_id_t ty, LLVMValueRef entry, uint64_t off) {
    gen_t *g = t->g;
    if (!lg_type_is_rc_cap_raw(g->ir->types, g->ir->shapes, g->ir->shape_field_types, ty, 0)) {
        return;
    }
    LLVMValueRef val =
        entry == nullptr ? t->key
                         : LLVMBuildLoad2(g->builder, lg_llvm_type_of(g, ty),
                                          byte_ptr(g, entry, off), "dropped");
    lg_emit_rc_op_raw(g->ctx, g->mod, g->builder, g->ir->types, g->ir->shapes,
                      g->ir->shape_field_types, ty,
                      val, false);
}

/* `ptr (map, hash, key)`: the entry with the key, or null. */
LLVMValueRef lg_get_map_find_fn(gen_t *g, type_id_t map_ty) {
    LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(g->ctx, 0);
    table_fn_t t;
    if (!begin_fn(&t, g, map_ty, "find", ptr_ty, false)) {
        return t.fn;
    }
    probe_t p = emit_probe(&t, false);
    LLVMBuildRet(g->builder, p.entry);
    LLVMPositionBuilderAtEnd(g->builder, p.miss);
    LLVMBuildRet(g->builder, LLVMConstNull(ptr_ty));
    return end_fn(&t);
}

/*
 * `ptr (map, hash, key)`: takes the entry with the key out of the map and returns it, or
 * null. Its value stays readable until the map changes, and is the caller's to release.
 */
LLVMValueRef lg_get_map_remove_fn(gen_t *g, type_id_t map_ty) {
    LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(g->ctx, 0);
    table_fn_t t;
    if (!begin_fn(&t, g, map_ty, "remove", ptr_ty, false)) {
        return t.fn;
    }
    probe_t p = emit_probe(&t, false);
    LLVMBuildStore(g->builder, LLVMConstInt(LLVMInt8TypeInContext(g->ctx), 0, 0),
                   byte_ptr(g, p.entry, ENTRY_ALIVE_OFF));
    LLVMBuildStore(g->builder, const_i32(g, BUCKET_TOMBSTONE),
                   bucket_ptr(&t, load_field(&t, MAP_BUCKETS, "buckets"), p.slot));
    add_to_field(&t, MAP_LEN, -1);
    release(&t, t.key_ty, p.entry, t.ml.key_off);
    LLVMBuildRet(g->builder, p.entry);
    LLVMPositionBuilderAtEnd(g->builder, p.miss);
    LLVMBuildRet(g->builder, LLVMConstNull(ptr_ty));
    return end_fn(&t);
}

/* Calls `name(map, entry_size[, entry_align])` when `cond` holds. */
static void make_room_if(table_fn_t *t, LLVMValueRef cond, const char *name, bool with_align) {
    gen_t *g = t->g;
    LLVMTypeRef i64_ty = LLVMInt64TypeInContext(g->ctx);
    LLVMTypeRef params[3] = {LLVMPointerTypeInContext(g->ctx, 0), i64_ty, i64_ty};
    LLVMValueRef args[3] = {t->map, const_i64(g, t->ml.entry_sz), const_i64(g, t->ml.entry_al)};
    LLVMBasicBlockRef grow = add_block(t, "grow");
    LLVMBasicBlockRef roomy = add_block(t, "roomy");
    branch_rare(g, cond, grow, roomy);
    LLVMPositionBuilderAtEnd(g->builder, grow);
    LLVMTypeRef fn_ty = nullptr;
    unsigned n = with_align ? 3 : 2;
    LLVMValueRef fn = lg_get_rt_helper(g->mod, g->ctx, name, params, n, &fn_ty);
    LLVMBuildCall2(g->builder, fn_ty, fn, args, n, "");
    LLVMBuildBr(g->builder, roomy);
    LLVMPositionBuilderAtEnd(g->builder, roomy);
}

/* `void (map, hash, key, value)`: takes over the key and the value. */
LLVMValueRef lg_get_map_put_fn(gen_t *g, type_id_t map_ty) {
    table_fn_t t;
    if (!begin_fn(&t, g, map_ty, "put", LLVMVoidTypeInContext(g->ctx), true)) {
        return t.fn;
    }
    LLVMValueRef val = LLVMGetParam(t.fn, 3);
    /* More than 7 in 10 buckets in use would make searches long. */
    LLVMValueRef need = LLVMBuildMul(
        g->builder,
        LLVMBuildAdd(g->builder, load_field(&t, MAP_USED, "used"), const_i64(g, 1), "need"),
        const_i64(g, 10), "need10");
    LLVMValueRef most = LLVMBuildMul(g->builder, load_field(&t, MAP_BUCKET_CAP, "bucket_cap"),
                                     const_i64(g, 7), "cap7");
    make_room_if(&t, LLVMBuildICmp(g->builder, LLVMIntSGE, need, most, "crowded"),
                 "axon_map_make_room", false);

    probe_t p = emit_probe(&t, true);
    release(&t, t.key_ty, nullptr, 0);
    release(&t, t.val_ty, p.entry, t.ml.val_off);
    LLVMBuildStore(g->builder, val, byte_ptr(g, p.entry, t.ml.val_off));
    LLVMBuildRetVoid(g->builder);

    LLVMPositionBuilderAtEnd(g->builder, p.miss);
    LLVMValueRef idx = load_field(&t, MAP_USED, "used");
    make_room_if(&t,
                 LLVMBuildICmp(g->builder, LLVMIntSGE, idx,
                               load_field(&t, MAP_ENTRY_CAP, "entry_cap"), "full"),
                 "axon_map_grow_entries", true);
    LLVMValueRef entry = entry_ptr(&t, load_field(&t, MAP_ENTRIES, "entries"), idx);
    LLVMBuildStore(g->builder, t.hash, entry);
    LLVMBuildStore(g->builder, LLVMConstInt(LLVMInt8TypeInContext(g->ctx), 1, 0),
                   byte_ptr(g, entry, ENTRY_ALIVE_OFF));
    LLVMBuildStore(g->builder, t.key, byte_ptr(g, entry, t.ml.key_off));
    LLVMBuildStore(g->builder, val, byte_ptr(g, entry, t.ml.val_off));
    LLVMValueRef idx32 =
        LLVMBuildTrunc(g->builder, idx, LLVMInt32TypeInContext(g->ctx), "idx32");
    LLVMValueRef mask = LLVMBuildSub(g->builder, load_field(&t, MAP_BUCKET_CAP, "bucket_cap"),
                                     const_i64(g, 1), "mask");
    LLVMBuildStore(g->builder,
                   LLVMBuildOr(g->builder, idx32, tag_of(&t, mask), "bucket"),
                   bucket_ptr(&t, load_field(&t, MAP_BUCKETS, "buckets"), p.free_slot));
    add_to_field(&t, MAP_USED, 1);
    add_to_field(&t, MAP_LEN, 1);
    LLVMBuildRetVoid(g->builder);
    return end_fn(&t);
}
