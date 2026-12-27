/*
 * llvmgen/emit/inst_map.c - Map instruction lowering, structural kind-tagged
 * key hashing, and key equality helpers for LLVM IR emission.
 */

#include "llvmgen/internal.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

static LLVMValueRef entry_alloca(gen_t *g, LLVMTypeRef ty, const char *name) {
    LLVMBasicBlockRef entry = LLVMGetEntryBasicBlock(g->cur_fn);
    LLVMValueRef first = LLVMGetFirstInstruction(entry);
    LLVMBuilderRef eb = LLVMCreateBuilderInContext(g->ctx);
    if (first != nullptr) {
        LLVMPositionBuilderBefore(eb, first);
    } else {
        LLVMPositionBuilderAtEnd(eb, entry);
    }
    LLVMValueRef slot = LLVMBuildAlloca(eb, ty, name);
    LLVMDisposeBuilder(eb);
    return slot;
}

static LLVMValueRef emit_siphash_call(gen_t *g, LLVMBuilderRef b, LLVMValueRef k0,
                                      LLVMValueRef k1, uint8_t tag, LLVMValueRef data_ptr,
                                      LLVMValueRef data_len) {
    LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(g->ctx, 0);
    LLVMTypeRef i64_ty = LLVMInt64TypeInContext(g->ctx);
    LLVMTypeRef i8_ty = LLVMInt8TypeInContext(g->ctx);
    LLVMTypeRef params[5] = {i64_ty, i64_ty, i8_ty, ptr_ty, i64_ty};
    LLVMTypeRef fn_ty = nullptr;
    LLVMValueRef rfn = lg_get_rt_fn(g->mod, g->ctx, "xo_map_siphash24", i64_ty, params, 5, &fn_ty);
    LLVMValueRef args[5] = {k0, k1, LLVMConstInt(i8_ty, tag, 0), data_ptr, data_len};
    return LLVMBuildCall2(b, fn_ty, rfn, args, 5, "siphash");
}

static LLVMValueRef emit_rotl(LLVMBuilderRef b, LLVMValueRef x, uint64_t by) {
    LLVMTypeRef ty = LLVMTypeOf(x);
    return LLVMBuildOr(b, LLVMBuildShl(b, x, LLVMConstInt(ty, by, 0), "sip"),
                       LLVMBuildLShr(b, x, LLVMConstInt(ty, 64 - by, 0), "sip"), "rotl");
}

static void emit_sip_rounds(LLVMBuilderRef b, LLVMValueRef v[4], int n) {
    /* Each step: v[x] += v[y]; v[y] = rotl(v[y], by) ^ v[x]; and v[x] = rotl(v[x], 32) if `half`. */
    static const struct {
        uint8_t x, y, by;
        bool half;
    } STEPS[] = {{0, 1, 13, true}, {2, 3, 16, false}, {0, 3, 21, false}, {2, 1, 17, true}};
    for (size_t i = 0; i < (size_t)n * 4; i++) {
        uint8_t x = STEPS[i % 4].x;
        uint8_t y = STEPS[i % 4].y;
        v[x] = LLVMBuildAdd(b, v[x], v[y], "sip");
        v[y] = LLVMBuildXor(b, emit_rotl(b, v[y], STEPS[i % 4].by), v[x], "sip");
        if (STEPS[i % 4].half) {
            v[x] = emit_rotl(b, v[x], 32);
        }
    }
}

/*
 * The hash that `xo_map_siphash24` gives for `n` words, or for the low `tail_len` bytes of
 * `tail` (6 at most, and zeros above them) when `n` is 0.
 */
static LLVMValueRef emit_siphash_words(LLVMBuilderRef b, LLVMValueRef k0, LLVMValueRef k1,
                                       uint8_t tag, const LLVMValueRef *words, uint32_t n,
                                       LLVMValueRef tail, uint64_t tail_len) {
    LLVMTypeRef i64_ty = LLVMTypeOf(k0);
    LLVMValueRef v[4] = {
        LLVMBuildXor(b, k0, LLVMConstInt(i64_ty, UINT64_C(0x736f6d6570736575), 0), "sip"),
        LLVMBuildXor(b, k1, LLVMConstInt(i64_ty, UINT64_C(0x646f72616e646f6d), 0), "sip"),
        LLVMBuildXor(b, k0, LLVMConstInt(i64_ty, UINT64_C(0x6c7967656e657261), 0), "sip"),
        LLVMBuildXor(b, k1, LLVMConstInt(i64_ty, UINT64_C(0x7465646279746573), 0), "sip"),
    };
    LLVMValueRef eight = LLVMConstInt(i64_ty, 8, 0);
    LLVMValueRef low = LLVMConstInt(i64_ty, tag, 0);
    for (uint32_t i = 0; i <= n; i++) {
        LLVMValueRef m = nullptr;
        if (i < n) {
            m = LLVMBuildOr(b, low, LLVMBuildShl(b, words[i], eight, "sip"), "sip");
            low = LLVMBuildLShr(b, words[i], LLVMConstInt(i64_ty, 56, 0), "sip");
        } else {
            uint64_t len = n > 0 ? (uint64_t)n * 8 : tail_len;
            m = LLVMBuildOr(b, low, LLVMConstInt(i64_ty, (len + 1) << 56, 0), "sip");
            if (n == 0) {
                m = LLVMBuildOr(b, m, LLVMBuildShl(b, tail, eight, "sip"), "sip");
            }
        }
        v[3] = LLVMBuildXor(b, v[3], m, "sip");
        emit_sip_rounds(b, v, 2);
        v[0] = LLVMBuildXor(b, v[0], m, "sip");
    }
    v[2] = LLVMBuildXor(b, v[2], LLVMConstInt(i64_ty, 0xff, 0), "sip");
    emit_sip_rounds(b, v, 4);
    return LLVMBuildXor(b, LLVMBuildXor(b, v[0], v[1], "sip"), LLVMBuildXor(b, v[2], v[3], "sip"),
                        "siphash");
}

/* Hashes an integer of `size` bytes. */
static LLVMValueRef emit_siphash_int(LLVMBuilderRef b, LLVMValueRef k0, LLVMValueRef k1,
                                     uint8_t tag, LLVMValueRef val, uint64_t size) {
    LLVMValueRef word = LLVMBuildZExt(b, val, LLVMTypeOf(k0), "word");
    return emit_siphash_words(b, k0, k1, tag, &word, size == 8 ? 1 : 0, word, size);
}

/*
 * Emits (once) `internal i64 @xo.map.hash.<key_ty>(i64 %k0, i64 %k1, Key %k)`
 * computing a structural, kind-tagged SipHash-2-4 digest without reading
 * struct/union padding or raw string pointers.
 */
LLVMValueRef lg_get_map_key_hash_fn(gen_t *g, type_id_t key_ty) {
    char hname[64];
    snprintf(hname, sizeof hname, "xo.map.hash.%" PRIu32, key_ty);
    LLVMValueRef existing = LLVMGetNamedFunction(g->mod, hname);
    if (existing != nullptr) {
        return existing;
    }

    LLVMTypeRef klt = lg_llvm_type_of(g, key_ty);
    if (klt == nullptr) {
        return nullptr;
    }
    LLVMTypeRef i64_ty = LLVMInt64TypeInContext(g->ctx);
    LLVMTypeRef i8_ty = LLVMInt8TypeInContext(g->ctx);
    LLVMTypeRef params[3] = {i64_ty, i64_ty, klt};
    LLVMTypeRef fn_ty = LLVMFunctionType(i64_ty, params, 3, 0);
    LLVMValueRef fn = LLVMAddFunction(g->mod, hname, fn_ty);
    LLVMSetLinkage(fn, LLVMInternalLinkage);

    LLVMBuilderRef b = LLVMCreateBuilderInContext(g->ctx);
    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(g->ctx, fn, "entry");
    LLVMPositionBuilderAtEnd(b, entry);

    LLVMValueRef k0 = LLVMGetParam(fn, 0);
    LLVMValueRef k1 = LLVMGetParam(fn, 1);
    LLVMValueRef kval = LLVMGetParam(fn, 2);

    if (type_is_str_like(key_ty)) {
        LLVMValueRef sptr = LLVMBuildExtractValue(b, kval, 0, "sptr");
        LLVMValueRef slen = LLVMBuildExtractValue(b, kval, 1, "slen");
        uint8_t tag = key_ty == TYPE_STR ? 3 : (key_ty == TYPE_BYTES ? 4 : 5);
        LLVMValueRef h = emit_siphash_call(g, b, k0, k1, tag, sptr, slen);
        LLVMBuildRet(b, h);
        LLVMDisposeBuilder(b);
        return fn;
    }
    if (key_ty == TYPE_DURATION || key_ty == TYPE_BOOL || type_is_int(key_ty)) {
        uint64_t size = 1;
        uint64_t align = 1;
        lg_llvm_type_size_align(klt, &size, &align);
        uint8_t tag = key_ty == TYPE_BOOL       ? 2
                      : key_ty == TYPE_DURATION ? 6
                                                : (uint8_t)(10u + (uint32_t)key_ty);
        LLVMBuildRet(b, emit_siphash_int(b, k0, k1, tag, kval, size));
        LLVMDisposeBuilder(b);
        return fn;
    }
    if (type_is_tuple(g->ir->types, key_ty)) {
        const tuple_sig_t *ts = type_tuple_sig(g->ir->types, key_ty);
        uint32_t n = ts != nullptr ? ts->nelems : 0;
        LLVMValueRef *hashes = arena_alloc_zeroed(g->arena, (size_t)(n + 1) * sizeof *hashes);
        for (uint32_t i = 0; i < n; i++) {
            LLVMValueRef eh_fn = lg_get_map_key_hash_fn(g, ts->elems[i]);
            if (eh_fn == nullptr) {
                LLVMDisposeBuilder(b);
                return nullptr;
            }
            LLVMValueRef hargs[3] = {k0, k1, LLVMBuildExtractValue(b, kval, i, "tev")};
            hashes[i] = LLVMBuildCall2(b, LLVMGlobalGetValueType(eh_fn), eh_fn, hargs, 3, "teh");
        }
        LLVMValueRef none = LLVMConstInt(i64_ty, 0, 0);
        LLVMBuildRet(b, emit_siphash_words(b, k0, k1, 4, hashes, n, none, 0));
        LLVMDisposeBuilder(b);
        return fn;
    }
    if (type_is_union(g->ir->types, key_ty)) {
        const union_sig_t *us = type_union_sig(g->ir->types, key_ty);
        uint32_t nv = us != nullptr ? us->nvariants : 0;
        LLVMValueRef slot = LLVMBuildAlloca(b, klt, "ukslot");
        LLVMBuildStore(b, kval, slot);
        LLVMValueRef utag = LLVMBuildExtractValue(b, kval, 0, "utag");
        LLVMValueRef pay_ptr = LLVMBuildStructGEP2(b, klt, slot, 1, "upay");
        LLVMBasicBlockRef def_bb = LLVMAppendBasicBlockInContext(g->ctx, fn, "udef");
        LLVMValueRef sw = LLVMBuildSwitch(b, utag, def_bb, nv);
        for (uint32_t v = 0; v < nv; v++) {
            type_id_t vty = us->variants[v];
            LLVMBasicBlockRef vbb = LLVMAppendBasicBlockInContext(g->ctx, fn, "uv");
            LLVMAddCase(sw, LLVMConstInt(i8_ty, v, 0), vbb);
            LLVMPositionBuilderAtEnd(b, vbb);
            if (vty == TYPE_UNIT) {
                LLVMBuildRet(b, LLVMConstInt(i64_ty, 0, 0));
            } else {
                LLVMTypeRef vlt = lg_llvm_type_of(g, vty);
                LLVMValueRef vh_fn = lg_get_map_key_hash_fn(g, vty);
                if (vlt == nullptr || vh_fn == nullptr) {
                    LLVMDisposeBuilder(b);
                    return nullptr;
                }
                LLVMValueRef vv = LLVMBuildLoad2(b, vlt, pay_ptr, "uvv");
                LLVMValueRef hargs[3] = {k0, k1, vv};
                LLVMValueRef vh =
                    LLVMBuildCall2(b, LLVMGlobalGetValueType(vh_fn), vh_fn, hargs, 3, "uvh");
                LLVMBuildRet(b, vh);
            }
        }
        LLVMPositionBuilderAtEnd(b, def_bb);
        LLVMBuildRet(b, LLVMConstInt(i64_ty, 0, 0));
        LLVMDisposeBuilder(b);
        return fn;
    }

    lg_fail(g, "unsupported map key type id %" PRIu32, key_ty);
    LLVMBuildRet(b, LLVMConstInt(i64_ty, 0, 0));
    LLVMDisposeBuilder(b);
    return fn;
}

/*
 * Emits (once) `internal i1 @xo.map.eq.<key_ty>(ptr %a, ptr %b)` delegating
 * directly to structural `lg_emit_eq`.
 */
LLVMValueRef lg_get_map_key_eq_fn(gen_t *g, type_id_t key_ty) {
    char name[64];
    snprintf(name, sizeof name, "xo.map.eq.%" PRIu32, key_ty);
    LLVMValueRef existing = LLVMGetNamedFunction(g->mod, name);
    if (existing != nullptr) {
        return existing;
    }
    LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(g->ctx, 0);
    LLVMTypeRef i1_ty = LLVMInt1TypeInContext(g->ctx);
    LLVMTypeRef klt = lg_llvm_type_of(g, key_ty);
    if (klt == nullptr) {
        return nullptr;
    }
    LLVMTypeRef params[2] = {ptr_ty, ptr_ty};
    LLVMTypeRef fn_ty = LLVMFunctionType(i1_ty, params, 2, 0);
    LLVMValueRef fn = LLVMAddFunction(g->mod, name, fn_ty);
    LLVMSetLinkage(fn, LLVMInternalLinkage);

    LLVMBuilderRef saved = g->builder;
    LLVMBuilderRef b = LLVMCreateBuilderInContext(g->ctx);
    g->builder = b;

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(g->ctx, fn, "entry");
    LLVMPositionBuilderAtEnd(b, entry);
    LLVMValueRef ap = LLVMGetParam(fn, 0);
    LLVMValueRef bp = LLVMGetParam(fn, 1);
    LLVMValueRef av = LLVMBuildLoad2(b, klt, ap, "kav");
    LLVMValueRef bv = LLVMBuildLoad2(b, klt, bp, "kbv");
    LLVMValueRef eq = lg_emit_eq(g, av, bv, key_ty, false);
    LLVMBuildRet(b, eq);

    g->builder = saved;
    LLVMDisposeBuilder(b);
    return fn;
}

static LLVMValueRef emit_map_hash(gen_t *g, LLVMValueRef mval, LLVMValueRef kval,
                                  type_id_t key_ty) {
    LLVMTypeRef i64_ty = LLVMInt64TypeInContext(g->ctx);
    LLVMTypeRef hdr_ty = lg_llvm_map_header_type(g->ctx);
    LLVMValueRef k0 = LLVMBuildLoad2(
        g->builder, i64_ty, LLVMBuildStructGEP2(g->builder, hdr_ty, mval, 6, "k0p"), "k0");
    LLVMValueRef k1 = LLVMBuildLoad2(
        g->builder, i64_ty, LLVMBuildStructGEP2(g->builder, hdr_ty, mval, 7, "k1p"), "k1");
    LLVMValueRef hfn = lg_get_map_key_hash_fn(g, key_ty);
    if (hfn == nullptr) {
        return LLVMConstInt(i64_ty, 0, 0);
    }
    LLVMValueRef args[3] = {k0, k1, kval};
    return LLVMBuildCall2(g->builder, LLVMGlobalGetValueType(hfn), hfn, args, 3, "mhash");
}

/*
 * Calls a function of map_table.c with the map and the key of `in`, and with `val` if it
 * takes one. Returns null if there is no such function.
 */
static LLVMValueRef call_table_fn(gen_t *g, LLVMValueRef fn, const ir_inst_t *in,
                                  LLVMValueRef val) {
    if (fn == nullptr) {
        return nullptr;
    }
    LLVMValueRef map = g->vals[in->map_op.map];
    LLVMValueRef key = g->vals[in->map_op.key];
    LLVMValueRef args[4] = {map, emit_map_hash(g, map, key, in->map_op.key_type), key, val};
    return LLVMBuildCall2(g->builder, LLVMGlobalGetValueType(fn), fn, args,
                          val != nullptr ? 4 : 3, "");
}

bool lg_emit_map_inst(gen_t *g, const ir_inst_t *in, LLVMValueRef *out_val) {
    LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(g->ctx, 0);
    LLVMTypeRef i64_ty = LLVMInt64TypeInContext(g->ctx);
    LLVMTypeRef i8_ty = LLVMInt8TypeInContext(g->ctx);
    LLVMValueRef out = nullptr;

    switch (in->op) {
    case IR_MAP_NEW: {
        lg_map_layout_t ml =
            lg_compute_map_layout_raw(g->ctx, g->ir->types, g->ir->shapes, 0, in->type);
        LLVMValueRef sz_val = LLVMConstInt(i64_ty, ml.entry_sz, 0);
        LLVMValueRef al_val = LLVMConstInt(i64_ty, ml.entry_al, 0);
        if (in->map_new.kind == IR_ALLOC_REGION) {
            LLVMValueRef reg = lg_find_region_alloca(g, in->map_new.scope_id);
            if (reg == nullptr) {
                lg_fail(g, "IR_MAP_NEW references missing region %" PRIu32, in->map_new.scope_id);
                return true;
            }
            LLVMTypeRef params[3] = {ptr_ty, i64_ty, i64_ty};
            LLVMTypeRef fn_ty = nullptr;
            LLVMValueRef rfn =
                lg_get_rt_fn(g->mod, g->ctx, "xo_map_new_region", ptr_ty, params, 3, &fn_ty);
            LLVMValueRef args[3] = {reg, sz_val, al_val};
            out = LLVMBuildCall2(g->builder, fn_ty, rfn, args, 3, "map");
        } else {
            LLVMValueRef drop_fn = lg_get_map_drop_fn(g, in->type);
            if (drop_fn == nullptr) {
                return true;
            }
            LLVMTypeRef params[3] = {i64_ty, i64_ty, ptr_ty};
            LLVMTypeRef fn_ty = nullptr;
            LLVMValueRef rfn =
                lg_get_rt_fn(g->mod, g->ctx, "xo_map_new_rc", ptr_ty, params, 3, &fn_ty);
            LLVMValueRef args[3] = {sz_val, al_val, drop_fn};
            out = LLVMBuildCall2(g->builder, fn_ty, rfn, args, 3, "rcmap");
        }
        break;
    }
    case IR_MAP_LEN: {
        LLVMValueRef mval = g->vals[in->map_op.map];
        if (mval == nullptr) {
            return true;
        }
        LLVMTypeRef params[1] = {ptr_ty};
        LLVMTypeRef fn_ty = nullptr;
        LLVMValueRef rfn = lg_get_rt_fn(g->mod, g->ctx, "xo_map_len", i64_ty, params, 1, &fn_ty);
        out = LLVMBuildCall2(g->builder, fn_ty, rfn, &mval, 1, "mlen");
        break;
    }
    case IR_MAP_SEED: {
        LLVMValueRef mval = g->vals[in->map_op.map];
        LLVMValueRef k0 = g->vals[in->map_op.key];
        LLVMValueRef k1 = g->vals[in->map_op.val];
        LLVMTypeRef res_ty = lg_llvm_type_of(g, in->type);
        if (res_ty == nullptr) {
            return true;
        }
        LLVMValueRef res_slot = entry_alloca(g, res_ty, "mseed.res");
        LLVMBuildStore(g->builder, LLVMConstNull(res_ty), res_slot);

        LLVMTypeRef params[3] = {ptr_ty, i64_ty, i64_ty};
        LLVMTypeRef fn_ty = nullptr;
        LLVMValueRef rfn = lg_get_rt_fn(g->mod, g->ctx, "xo_map_seed", i8_ty, params, 3, &fn_ty);
        LLVMValueRef args[3] = {mval, k0, k1};
        LLVMValueRef ok_i8 = LLVMBuildCall2(g->builder, fn_ty, rfn, args, 3, "mseed.ok");
        LLVMValueRef is_ok =
            LLVMBuildICmp(g->builder, LLVMIntNE, ok_i8, LLVMConstInt(i8_ty, 0, 0), "mseed.cond");

        LLVMBasicBlockRef ok_bb = LLVMAppendBasicBlockInContext(g->ctx, g->cur_fn, "mseed.hit");
        LLVMBasicBlockRef err_bb = LLVMAppendBasicBlockInContext(g->ctx, g->cur_fn, "mseed.err");
        LLVMBasicBlockRef end_bb = LLVMAppendBasicBlockInContext(g->ctx, g->cur_fn, "mseed.end");
        LLVMBuildCondBr(g->builder, is_ok, ok_bb, err_bb);

        LLVMPositionBuilderAtEnd(g->builder, ok_bb);
        lg_emit_rc_op_raw(g->ctx, g->mod, g->builder, g->ir->types, g->ir->shapes,
                          g->ir->shape_field_types, g->ir->cap_fn_nodes, g->ir->n_cap_fn_nodes,
                          in->aux_type, mval, true);
        LLVMBuildStore(g->builder, LLVMConstInt(i8_ty, 0, 0),
                       LLVMBuildStructGEP2(g->builder, res_ty, res_slot, 0, "mseed.okt"));
        LLVMBuildStore(g->builder, mval,
                       LLVMBuildStructGEP2(g->builder, res_ty, res_slot, 1, "mseed.okp"));
        LLVMBuildBr(g->builder, end_bb);

        LLVMPositionBuilderAtEnd(g->builder, err_bb);
        static const char err_msg[] = "cannot reseed non-empty map";
        constexpr size_t err_len = sizeof(err_msg) - 1;
        LLVMValueRef gv = LLVMGetNamedGlobal(g->mod, ".xo.map.seed.err");
        if (gv == nullptr) {
            LLVMValueRef init =
                LLVMConstStringInContext(g->ctx, err_msg, (unsigned)err_len, /*DontNullTerminate=*/1);
            gv = LLVMAddGlobal(g->mod, LLVMArrayType2(i8_ty, err_len), ".xo.map.seed.err");
            LLVMSetInitializer(gv, init);
            LLVMSetGlobalConstant(gv, 1);
            LLVMSetLinkage(gv, LLVMPrivateLinkage);
            LLVMSetUnnamedAddress(gv, LLVMGlobalUnnamedAddr);
        }
        LLVMValueRef sparts[3] = {gv, LLVMConstInt(i64_ty, err_len, 0), LLVMConstNull(ptr_ty)};
        LLVMValueRef err_str = LLVMConstStructInContext(g->ctx, sparts, 3, /*Packed=*/0);
        LLVMBuildStore(g->builder, LLVMConstInt(i8_ty, 1, 0),
                       LLVMBuildStructGEP2(g->builder, res_ty, res_slot, 0, "mseed.errt"));
        LLVMBuildStore(g->builder, err_str,
                       LLVMBuildStructGEP2(g->builder, res_ty, res_slot, 1, "mseed.errp"));
        LLVMBuildBr(g->builder, end_bb);

        LLVMPositionBuilderAtEnd(g->builder, end_bb);
        out = LLVMBuildLoad2(g->builder, res_ty, res_slot, "mseed");
        break;
    }
    case IR_MAP_HASH_KEY: {
        out = emit_map_hash(g, g->vals[in->map_op.map], g->vals[in->map_op.key],
                            in->map_op.key_type);
        break;
    }
    case IR_MAP_BUCKET_INDEX: {
        LLVMValueRef mval = g->vals[in->map_op.map];
        LLVMValueRef hval = emit_map_hash(g, mval, g->vals[in->map_op.key], in->map_op.key_type);
        LLVMTypeRef params[2] = {ptr_ty, i64_ty};
        LLVMTypeRef fn_ty = nullptr;
        LLVMValueRef rfn =
            lg_get_rt_fn(g->mod, g->ctx, "xo_map_bucket_index", i64_ty, params, 2, &fn_ty);
        LLVMValueRef args[2] = {mval, hval};
        out = LLVMBuildCall2(g->builder, fn_ty, rfn, args, 2, "mbucket");
        break;
    }
    case IR_MAP_HAS: {
        LLVMValueRef entry = call_table_fn(g, lg_get_map_find_fn(g, in->aux_type), in, nullptr);
        if (entry == nullptr) {
            return true;
        }
        out = LLVMBuildIsNotNull(g->builder, entry, "mhas");
        break;
    }
    case IR_MAP_PUT: {
        LLVMValueRef mval = g->vals[in->map_op.map];
        if (call_table_fn(g, lg_get_map_put_fn(g, in->aux_type), in, g->vals[in->map_op.val]) ==
            nullptr) {
            return true;
        }
        /* Produce a +1 owned reference for the fluent return value. */
        lg_emit_rc_op_raw(g->ctx, g->mod, g->builder, g->ir->types, g->ir->shapes,
                          g->ir->shape_field_types, g->ir->cap_fn_nodes, g->ir->n_cap_fn_nodes,
                          in->type, mval, true);
        out = mval;
        break;
    }
    case IR_MAP_GET:
    case IR_MAP_REMOVE: {
        LLVMTypeRef vlt = lg_llvm_type_of(g, in->map_op.val_type);
        LLVMTypeRef opt_ty = lg_llvm_type_of(g, in->type);
        LLVMValueRef fn = in->op == IR_MAP_GET ? lg_get_map_find_fn(g, in->aux_type)
                                               : lg_get_map_remove_fn(g, in->aux_type);
        if (vlt == nullptr || opt_ty == nullptr) {
            return true;
        }
        LLVMValueRef res_slot = entry_alloca(g, opt_ty, "mget.res");
        LLVMValueRef entry = call_table_fn(g, fn, in, nullptr);
        if (entry == nullptr) {
            return true;
        }
        LLVMBuildStore(g->builder, LLVMConstNull(opt_ty), res_slot);
        LLVMBuildStore(g->builder, LLVMConstInt(i8_ty, 1, 0),
                       LLVMBuildStructGEP2(g->builder, opt_ty, res_slot, 0, "mget.nonet"));
        LLVMBasicBlockRef hit_bb = LLVMAppendBasicBlockInContext(g->ctx, g->cur_fn, "mget.hit");
        LLVMBasicBlockRef end_bb = LLVMAppendBasicBlockInContext(g->ctx, g->cur_fn, "mget.end");
        LLVMBuildCondBr(g->builder, LLVMBuildIsNotNull(g->builder, entry, "mgetfound"), hit_bb,
                        end_bb);

        LLVMPositionBuilderAtEnd(g->builder, hit_bb);
        lg_map_layout_t ml =
            lg_compute_map_layout_raw(g->ctx, g->ir->types, g->ir->shapes, 0, in->aux_type);
        LLVMValueRef voff = LLVMConstInt(i64_ty, ml.val_off, 0);
        LLVMValueRef vptr = LLVMBuildGEP2(g->builder, i8_ty, entry, &voff, 1, "vptr");
        LLVMValueRef val = LLVMBuildLoad2(g->builder, vlt, vptr, "mval");
        LLVMBuildStore(g->builder, LLVMConstInt(i8_ty, 0, 0),
                       LLVMBuildStructGEP2(g->builder, opt_ty, res_slot, 0, "mget.somet"));
        LLVMBuildStore(g->builder, val,
                       LLVMBuildStructGEP2(g->builder, opt_ty, res_slot, 1, "mget.somev"));
        LLVMBuildBr(g->builder, end_bb);

        LLVMPositionBuilderAtEnd(g->builder, end_bb);
        out = LLVMBuildLoad2(g->builder, opt_ty, res_slot, "mget");
        break;
    }
    case IR_MAP_KEYS: {
        lg_map_layout_t ml =
            lg_compute_map_layout_raw(g->ctx, g->ir->types, g->ir->shapes, 0, in->aux_type);
        LLVMValueRef retain_fn = lg_get_val_retain_fn(g, in->map_op.key_type);
        LLVMValueRef drop_fn = lg_get_list_drop_fn(g, in->type);
        LLVMTypeRef params[7] = {ptr_ty, i64_ty, i64_ty, i64_ty, i64_ty, ptr_ty, ptr_ty};
        LLVMTypeRef fn_ty = nullptr;
        LLVMValueRef rfn = lg_get_rt_fn(g->mod, g->ctx, "xo_map_keys", ptr_ty, params, 7, &fn_ty);
        LLVMValueRef args[7] = {g->vals[in->map_op.map],
                                LLVMConstInt(i64_ty, ml.entry_sz, 0),
                                LLVMConstInt(i64_ty, ml.key_off, 0),
                                LLVMConstInt(i64_ty, ml.key_sz, 0),
                                LLVMConstInt(i64_ty, ml.key_al, 0),
                                retain_fn,
                                drop_fn};
        out = LLVMBuildCall2(g->builder, fn_ty, rfn, args, 7, "mkeys");
        break;
    }
    case IR_MAP_VALUES: {
        lg_map_layout_t ml =
            lg_compute_map_layout_raw(g->ctx, g->ir->types, g->ir->shapes, 0, in->aux_type);
        LLVMValueRef retain_fn = lg_get_val_retain_fn(g, in->map_op.val_type);
        LLVMValueRef drop_fn = lg_get_list_drop_fn(g, in->type);
        LLVMTypeRef params[7] = {ptr_ty, i64_ty, i64_ty, i64_ty, i64_ty, ptr_ty, ptr_ty};
        LLVMTypeRef fn_ty = nullptr;
        LLVMValueRef rfn = lg_get_rt_fn(g->mod, g->ctx, "xo_map_values", ptr_ty, params, 7, &fn_ty);
        LLVMValueRef args[7] = {g->vals[in->map_op.map],
                                LLVMConstInt(i64_ty, ml.entry_sz, 0),
                                LLVMConstInt(i64_ty, ml.val_off, 0),
                                LLVMConstInt(i64_ty, ml.val_sz, 0),
                                LLVMConstInt(i64_ty, ml.val_al, 0),
                                retain_fn,
                                drop_fn};
        out = LLVMBuildCall2(g->builder, fn_ty, rfn, args, 7, "mvals");
        break;
    }
    case IR_MAP_ENTRIES: {
        lg_map_layout_t ml =
            lg_compute_map_layout_raw(g->ctx, g->ir->types, g->ir->shapes, 0, in->aux_type);
        type_id_t pair_ty = type_list_elem(g->ir->types, in->type);
        LLVMTypeRef pair_lt = lg_llvm_type_of(g, pair_ty);
        uint64_t pair_sz = 0;
        uint64_t pair_al = 1;
        lg_llvm_type_size_align(pair_lt, &pair_sz, &pair_al);
        uint64_t pair_val_off = (ml.key_sz + ml.val_al - 1) & ~(ml.val_al - 1);
        LLVMValueRef key_retain = lg_get_val_retain_fn(g, in->map_op.key_type);
        LLVMValueRef val_retain = lg_get_val_retain_fn(g, in->map_op.val_type);
        LLVMValueRef drop_fn = lg_get_list_drop_fn(g, in->type);
        LLVMTypeRef params[12] = {ptr_ty, i64_ty, i64_ty, i64_ty, i64_ty, i64_ty,
                                  i64_ty, i64_ty, i64_ty, ptr_ty, ptr_ty, ptr_ty};
        LLVMTypeRef fn_ty = nullptr;
        LLVMValueRef rfn =
            lg_get_rt_fn(g->mod, g->ctx, "xo_map_entries", ptr_ty, params, 12, &fn_ty);
        LLVMValueRef args[12] = {g->vals[in->map_op.map],
                                 LLVMConstInt(i64_ty, ml.entry_sz, 0),
                                 LLVMConstInt(i64_ty, ml.key_off, 0),
                                 LLVMConstInt(i64_ty, ml.key_sz, 0),
                                 LLVMConstInt(i64_ty, ml.val_off, 0),
                                 LLVMConstInt(i64_ty, ml.val_sz, 0),
                                 LLVMConstInt(i64_ty, pair_val_off, 0),
                                 LLVMConstInt(i64_ty, pair_sz, 0),
                                 LLVMConstInt(i64_ty, pair_al, 0),
                                 key_retain,
                                 val_retain,
                                 drop_fn};
        out = LLVMBuildCall2(g->builder, fn_ty, rfn, args, 12, "mentries");
        break;
    }
    default:
        return false;
    }

    *out_val = out;
    return true;
}
