/*
 * llvmgen/order.c - `runtime.before(a, b)`: one total order for every type
 * that `==` compares, which `list.sort` sorts by.
 *
 *   numbers, durations  by value; a NaN comes after every other float
 *   bool                `_` before `|`
 *   str, bytes, locator by their bytes, a prefix first
 *   tuple, shape        by the first field that differs; the fields of a named
 *                       shape in the order it declares them, else by name
 *   list                by the first element that differs, a prefix first
 *   map                 fewer entries first, then by the least key that is in
 *                       one only, whose map comes first, or has other values
 *   option              none before any value
 *   result              ok before err, then by what is in them
 *   union               in the order the shapes are declared, then by fields
 *
 * Values that neither come before the other are equal by `==`, but for NaNs.
 */

#include "llvmgen/internal.h"

#include <inttypes.h>
#include <stdio.h>

/* Whether `<` of one LLVM instruction, or two for a float, orders `ty`. */
static bool is_scalar(type_id_t ty) {
    return type_is_primitive(ty) || ty == TYPE_DURATION;
}

/* i1: scalar `a` comes before scalar `b`. */
static LLVMValueRef scalar_before(gen_t *g, LLVMValueRef a, LLVMValueRef b, type_id_t ty) {
    if (type_is_float(ty)) {
        /* `a` is less or one is NaN, and it is not `a`. */
        LLVMValueRef less = LLVMBuildFCmp(g->builder, LLVMRealULT, a, b, "fult");
        LLVMValueRef num = LLVMBuildFCmp(g->builder, LLVMRealORD, a, a, "ford");
        return LLVMBuildAnd(g->builder, less, num, "fbefore");
    }
    bool is_signed = type_is_signed_int(ty) || ty == TYPE_DURATION;
    return LLVMBuildICmp(g->builder, is_signed ? LLVMIntSLT : LLVMIntULT, a, b, "before");
}

/* i32 below, equal to, or above 0 for two scalars. */
static LLVMValueRef scalar_cmp(gen_t *g, LLVMValueRef a, LLVMValueRef b, type_id_t ty) {
    LLVMTypeRef i32_ty = LLVMInt32TypeInContext(g->ctx);
    LLVMValueRef above = LLVMBuildZExt(g->builder, scalar_before(g, b, a, ty), i32_ty, "above");
    LLVMValueRef below = LLVMBuildZExt(g->builder, scalar_before(g, a, b, ty), i32_ty, "below");
    return LLVMBuildSub(g->builder, above, below, "cmp");
}

static LLVMValueRef str_cmp(gen_t *g, LLVMValueRef a, LLVMValueRef b) {
    LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(g->ctx, 0);
    LLVMTypeRef i64_ty = LLVMInt64TypeInContext(g->ctx);
    LLVMTypeRef params[4] = {ptr_ty, i64_ty, ptr_ty, i64_ty};
    LLVMTypeRef fn_ty = nullptr;
    LLVMValueRef fn = lg_get_rt_fn(g->mod, g->ctx, "axon_str_cmp", LLVMInt32TypeInContext(g->ctx),
                                   params, 4, &fn_ty);
    LLVMValueRef args[4] = {
        LLVMBuildExtractValue(g->builder, a, 0, "aptr"),
        LLVMBuildExtractValue(g->builder, a, 1, "alen"),
        LLVMBuildExtractValue(g->builder, b, 0, "bptr"),
        LLVMBuildExtractValue(g->builder, b, 1, "blen"),
    };
    return LLVMBuildCall2(g->builder, fn_ty, fn, args, 4, "scmp");
}

static LLVMValueRef get_cmp_fn(gen_t *g, type_id_t ty);

/* The result of comparing the `ty` at `pa` with the one at `pb`; nullptr after lg_fail(). */
static LLVMValueRef call_cmp(gen_t *g, type_id_t ty, LLVMValueRef pa, LLVMValueRef pb) {
    LLVMValueRef fn = get_cmp_fn(g, ty);
    if (fn == nullptr) {
        return nullptr;
    }
    LLVMValueRef args[2] = {pa, pb};
    return LLVMBuildCall2(g->builder, LLVMGlobalGetValueType(fn), fn, args, 2, "cmp");
}

/*
 * Emits (once) `internal i64 @axon.map.hashp.<key>(ptr %map, ptr %key)`:
 * the runtime cannot pass a key by value the way LLVM does.
 */
static LLVMValueRef get_key_hash_fn(gen_t *g, type_id_t key_ty) {
    char name[48];
    snprintf(name, sizeof name, "axon.map.hashp.%" PRIu32, key_ty);
    LLVMValueRef fn = LLVMGetNamedFunction(g->mod, name);
    LLVMValueRef hash_fn = lg_get_map_key_hash_fn(g, key_ty);
    if (fn != nullptr || hash_fn == nullptr) {
        return fn;
    }
    LLVMTypeRef i64_ty = LLVMInt64TypeInContext(g->ctx);
    LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(g->ctx, 0);
    LLVMTypeRef params[2] = {ptr_ty, ptr_ty};
    fn = LLVMAddFunction(g->mod, name, LLVMFunctionType(i64_ty, params, 2, 0));
    LLVMSetLinkage(fn, LLVMInternalLinkage);
    LLVMBuilderRef b = LLVMCreateBuilderInContext(g->ctx);
    LLVMPositionBuilderAtEnd(b, LLVMAppendBasicBlockInContext(g->ctx, fn, "entry"));
    LLVMValueRef args[2] = {
        LLVMGetParam(fn, 0),
        LLVMBuildLoad2(b, lg_llvm_type_of(g, key_ty), LLVMGetParam(fn, 1), "key"),
    };
    LLVMBuildRet(b, LLVMBuildCall2(b, LLVMGlobalGetValueType(hash_fn), hash_fn, args, 2, "hash"));
    LLVMDisposeBuilder(b);
    return fn;
}

static LLVMValueRef list_cmp(gen_t *g, LLVMValueRef a, LLVMValueRef b, type_id_t ty) {
    type_id_t elem = type_list_elem(g->ir->types, ty);
    LLVMValueRef elem_cmp = get_cmp_fn(g, elem);
    if (elem_cmp == nullptr) {
        return nullptr;
    }
    uint64_t size = 0;
    uint64_t align = 0;
    lg_llvm_type_size_align(lg_llvm_type_of(g, elem), &size, &align);
    LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(g->ctx, 0);
    LLVMTypeRef i64_ty = LLVMInt64TypeInContext(g->ctx);
    LLVMTypeRef params[4] = {ptr_ty, ptr_ty, i64_ty, ptr_ty};
    LLVMTypeRef fn_ty = nullptr;
    LLVMValueRef fn = lg_get_rt_fn(g->mod, g->ctx, "axon_list_cmp", LLVMInt32TypeInContext(g->ctx),
                                   params, 4, &fn_ty);
    LLVMValueRef args[4] = {a, b, LLVMConstInt(i64_ty, size, 0), elem_cmp};
    return LLVMBuildCall2(g->builder, fn_ty, fn, args, 4, "listcmp");
}

static LLVMValueRef map_cmp(gen_t *g, LLVMValueRef a, LLVMValueRef b, type_id_t ty) {
    const map_sig_t *ms = type_map_sig(g->ir->types, ty);
    LLVMValueRef hash = get_key_hash_fn(g, ms->key);
    LLVMValueRef key_eq = lg_get_map_key_eq_fn(g, ms->key);
    LLVMValueRef key_cmp = get_cmp_fn(g, ms->key);
    LLVMValueRef val_cmp = get_cmp_fn(g, ms->val);
    if (hash == nullptr || key_eq == nullptr || key_cmp == nullptr || val_cmp == nullptr) {
        return nullptr;
    }
    lg_map_layout_t ml = lg_compute_map_layout_raw(g->ctx, g->ir->types, g->ir->shapes, 0, ty);
    LLVMTypeRef ptr = LLVMPointerTypeInContext(g->ctx, 0);
    LLVMTypeRef i64 = LLVMInt64TypeInContext(g->ctx);
    LLVMTypeRef params[9] = {ptr, ptr, i64, i64, i64, ptr, ptr, ptr, ptr};
    LLVMTypeRef fn_ty = nullptr;
    LLVMValueRef fn = lg_get_rt_fn(g->mod, g->ctx, "axon_map_cmp", LLVMInt32TypeInContext(g->ctx),
                                   params, 9, &fn_ty);
    LLVMValueRef args[9] = {a,
                            b,
                            LLVMConstInt(i64, ml.entry_sz, 0),
                            LLVMConstInt(i64, ml.key_off, 0),
                            LLVMConstInt(i64, ml.val_off, 0),
                            hash,
                            key_eq,
                            key_cmp,
                            val_cmp};
    return LLVMBuildCall2(g->builder, fn_ty, fn, args, 9, "mapcmp");
}

/* Returns the comparison of the first of the `n` fields that differs, or 0. */
static bool ret_fields_cmp(gen_t *g, LLVMValueRef fn, type_id_t ty, uint32_t n) {
    LLVMTypeRef llvm_ty = lg_llvm_type_of(g, ty);
    LLVMValueRef zero = LLVMConstInt(LLVMInt32TypeInContext(g->ctx), 0, 0);
    const tuple_sig_t *ts = type_tuple_sig(g->ir->types, ty);
    for (uint32_t i = 0; i < n; i++) {
        type_id_t field = ts != nullptr
                              ? ts->elems[i]
                              : ir_field_type(g->ir, type_shape_id(g->ir->types, ty), i);
        LLVMValueRef pa = LLVMBuildStructGEP2(g->builder, llvm_ty, LLVMGetParam(fn, 0), i, "pa");
        LLVMValueRef pb = LLVMBuildStructGEP2(g->builder, llvm_ty, LLVMGetParam(fn, 1), i, "pb");
        LLVMValueRef cmp = call_cmp(g, field, pa, pb);
        if (cmp == nullptr) {
            return false;
        }
        LLVMBasicBlockRef differ = LLVMAppendBasicBlockInContext(g->ctx, fn, "differ");
        LLVMBasicBlockRef next = LLVMAppendBasicBlockInContext(g->ctx, fn, "next");
        LLVMBuildCondBr(g->builder, LLVMBuildICmp(g->builder, LLVMIntNE, cmp, zero, "ne"), differ,
                        next);
        LLVMPositionBuilderAtEnd(g->builder, differ);
        LLVMBuildRet(g->builder, cmp);
        LLVMPositionBuilderAtEnd(g->builder, next);
    }
    LLVMBuildRet(g->builder, zero);
    return true;
}

/* Returns the comparison of the variants, or of the payloads when they are the same. */
static bool ret_sum_cmp(gen_t *g, LLVMValueRef fn, type_id_t ty) {
    LLVMTypeRef llvm_ty = lg_llvm_type_of(g, ty);
    LLVMTypeRef i8_ty = LLVMInt8TypeInContext(g->ctx);
    LLVMValueRef zero = LLVMConstInt(LLVMInt32TypeInContext(g->ctx), 0, 0);
    LLVMValueRef tag[2];
    LLVMValueRef payload[2];
    for (unsigned i = 0; i < 2; i++) {
        LLVMValueRef p = LLVMGetParam(fn, i);
        tag[i] = LLVMBuildLoad2(g->builder, i8_ty,
                                LLVMBuildStructGEP2(g->builder, llvm_ty, p, 0, "tagp"), "tag");
        payload[i] = LLVMBuildStructGEP2(g->builder, llvm_ty, p, 1, "payload");
    }
    LLVMBasicBlockRef differ = LLVMAppendBasicBlockInContext(g->ctx, fn, "differ");
    LLVMBasicBlockRef same = LLVMAppendBasicBlockInContext(g->ctx, fn, "same");
    LLVMBasicBlockRef equal = LLVMAppendBasicBlockInContext(g->ctx, fn, "equal");
    LLVMBuildCondBr(g->builder, LLVMBuildICmp(g->builder, LLVMIntNE, tag[0], tag[1], "ne"), differ,
                    same);

    LLVMPositionBuilderAtEnd(g->builder, differ);
    /* The tag of none is the last one, but nothing comes before something. */
    unsigned first = type_is_option(g->ir->types, ty) ? 1 : 0;
    LLVMBuildRet(g->builder, scalar_cmp(g, tag[first], tag[1 - first], TYPE_UI8));

    LLVMPositionBuilderAtEnd(g->builder, equal);
    LLVMBuildRet(g->builder, zero);

    LLVMPositionBuilderAtEnd(g->builder, same);
    uint32_t n = type_sum_variant_count(g->ir->types, ty);
    LLVMValueRef sw = LLVMBuildSwitch(g->builder, tag[0], equal, n);
    for (uint32_t v = 0; v < n; v++) {
        type_id_t variant = type_sum_variant_type(g->ir->types, ty, v);
        if (variant == TYPE_UNIT || variant == TYPE_NEVER) {
            continue;
        }
        LLVMBasicBlockRef block = LLVMAppendBasicBlockInContext(g->ctx, fn, "variant");
        LLVMAddCase(sw, LLVMConstInt(i8_ty, v, 0), block);
        LLVMPositionBuilderAtEnd(g->builder, block);
        LLVMValueRef cmp = call_cmp(g, variant, payload[0], payload[1]);
        if (cmp == nullptr) {
            return false;
        }
        LLVMBuildRet(g->builder, cmp);
    }
    return true;
}

/* Fills the body of the comparison function `fn` of `ty`. */
static bool emit_cmp_body(gen_t *g, LLVMValueRef fn, type_id_t ty) {
    const type_table_t *types = g->ir->types;
    if (type_is_tuple(types, ty)) {
        return ret_fields_cmp(g, fn, ty, type_tuple_sig(types, ty)->nelems);
    }
    if (type_is_shape(types, ty)) {
        return ret_fields_cmp(g, fn, ty, g->ir->shapes->items[type_shape_id(types, ty)].nfields);
    }
    if (type_is_sum(types, ty)) {
        return ret_sum_cmp(g, fn, ty);
    }
    if (ty == TYPE_UNIT) {
        LLVMBuildRet(g->builder, LLVMConstInt(LLVMInt32TypeInContext(g->ctx), 0, 0));
        return true;
    }
    LLVMTypeRef llvm_ty = lg_llvm_type_of(g, ty);
    if (llvm_ty == nullptr) {
        return false;
    }
    LLVMValueRef a = LLVMBuildLoad2(g->builder, llvm_ty, LLVMGetParam(fn, 0), "a");
    LLVMValueRef b = LLVMBuildLoad2(g->builder, llvm_ty, LLVMGetParam(fn, 1), "b");
    LLVMValueRef cmp = nullptr;
    if (is_scalar(ty)) {
        cmp = scalar_cmp(g, a, b, ty);
    } else if (type_is_str_like(ty)) {
        cmp = str_cmp(g, a, b);
    } else if (type_is_list(types, ty)) {
        cmp = list_cmp(g, a, b, ty);
    } else if (type_is_map(types, ty)) {
        cmp = map_cmp(g, a, b, ty);
    } else {
        lg_fail(g, "type id %" PRIu32 " has no order", ty);
    }
    if (cmp == nullptr) {
        return false;
    }
    LLVMBuildRet(g->builder, cmp);
    return true;
}

/*
 * Emits (once) `internal i32 @axon.cmp.<ty>(ptr %a, ptr %b)`: below, equal to, or
 * above 0 when the value at `a` comes before, with, or after the one at `b`. It
 * takes pointers so that the runtime can call it for elements and entries.
 */
static LLVMValueRef get_cmp_fn(gen_t *g, type_id_t ty) {
    char name[48];
    snprintf(name, sizeof name, "axon.cmp.%" PRIu32, ty);
    LLVMValueRef fn = LLVMGetNamedFunction(g->mod, name);
    if (fn != nullptr) {
        return fn;
    }
    LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(g->ctx, 0);
    LLVMTypeRef params[2] = {ptr_ty, ptr_ty};
    fn = LLVMAddFunction(g->mod, name,
                         LLVMFunctionType(LLVMInt32TypeInContext(g->ctx), params, 2, 0));
    LLVMSetLinkage(fn, LLVMInternalLinkage);
    LLVMBuilderRef saved = g->builder;
    g->builder = LLVMCreateBuilderInContext(g->ctx);
    LLVMPositionBuilderAtEnd(g->builder, LLVMAppendBasicBlockInContext(g->ctx, fn, "entry"));
    bool ok = emit_cmp_body(g, fn, ty);
    LLVMDisposeBuilder(g->builder);
    g->builder = saved;
    return ok ? fn : nullptr;
}

/* Stores `val` in a slot of the entry block, so that a loop does not grow the stack. */
static LLVMValueRef spill(gen_t *g, LLVMValueRef val) {
    LLVMBasicBlockRef entry = LLVMGetEntryBasicBlock(g->cur_fn);
    LLVMBuilderRef b = LLVMCreateBuilderInContext(g->ctx);
    LLVMValueRef first = LLVMGetFirstInstruction(entry);
    if (first != nullptr) {
        LLVMPositionBuilderBefore(b, first);
    } else {
        LLVMPositionBuilderAtEnd(b, entry);
    }
    LLVMValueRef slot = LLVMBuildAlloca(b, LLVMTypeOf(val), "ordslot");
    LLVMDisposeBuilder(b);
    LLVMBuildStore(g->builder, val, slot);
    return slot;
}

LLVMValueRef lg_emit_before(gen_t *g, LLVMValueRef lhs, LLVMValueRef rhs, type_id_t ty) {
    if (is_scalar(ty)) {
        return scalar_before(g, lhs, rhs, ty);
    }
    LLVMValueRef cmp = type_is_str_like(ty) ? str_cmp(g, lhs, rhs)
                                            : call_cmp(g, ty, spill(g, lhs), spill(g, rhs));
    if (cmp == nullptr) {
        return nullptr;
    }
    return LLVMBuildICmp(g->builder, LLVMIntSLT, cmp,
                         LLVMConstInt(LLVMInt32TypeInContext(g->ctx), 0, 0), "before");
}
