/*
 * llvmgen/ops.c - Numeric casts, equality, div/rem traps, shifts, and operators.
 */

#include "llvmgen/internal.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

/* ---- Numeric casts, equality, arithmetic ---- */

LLVMValueRef lg_emit_cast(gen_t *g, LLVMValueRef val, type_id_t src, type_id_t dst) {
    if (src == dst) {
        return val;
    }
    LLVMTypeRef dst_ty = lg_llvm_type_of(g, dst);
    if (dst_ty == nullptr) {
        return nullptr;
    }
    bool src_int = type_is_int(src);
    bool dst_int = type_is_int(dst);
    bool src_flt = type_is_float(src);
    bool dst_flt = type_is_float(dst);
    unsigned src_bits = lg_type_bits(src);
    unsigned dst_bits = lg_type_bits(dst);

    if (src_int && dst_int) {
        if (dst_bits < src_bits) {
            return LLVMBuildTrunc(g->builder, val, dst_ty, "trunc");
        }
        if (dst_bits > src_bits) {
            return type_is_signed_int(src) ? LLVMBuildSExt(g->builder, val, dst_ty, "sext")
                                           : LLVMBuildZExt(g->builder, val, dst_ty, "zext");
        }
        return val;
    }
    if (src_int && dst_flt) {
        return type_is_signed_int(src) ? LLVMBuildSIToFP(g->builder, val, dst_ty, "sitofp")
                                       : LLVMBuildUIToFP(g->builder, val, dst_ty, "uitofp");
    }
    if (src_flt && dst_int) {
        LLVMTypeRef src_ty = lg_llvm_type_of(g, src);
        if (src_ty == nullptr) {
            return nullptr;
        }
        bool dst_sig = type_is_signed_int(dst);
        const char *name = dst_sig ? "llvm.fptosi.sat" : "llvm.fptoui.sat";
        unsigned intr_id = LLVMLookupIntrinsicID(name, strlen(name));
        if (intr_id == 0) {
            lg_fail(g, "missing LLVM intrinsic %s", name);
            return nullptr;
        }
        LLVMTypeRef overload_tys[2] = {dst_ty, src_ty};
        LLVMValueRef intr_fn = LLVMGetIntrinsicDeclaration(g->mod, intr_id, overload_tys, 2);
        LLVMTypeRef intr_ty = LLVMIntrinsicGetType(g->ctx, intr_id, overload_tys, 2);
        LLVMValueRef args[1] = {val};
        return LLVMBuildCall2(g->builder, intr_ty, intr_fn, args, 1,
                              dst_sig ? "fptosi.sat" : "fptoui.sat");
    }
    if (src_flt && dst_flt) {
        if (dst_bits < src_bits) {
            return LLVMBuildFPTrunc(g->builder, val, dst_ty, "fptrunc");
        }
        if (dst_bits > src_bits) {
            return LLVMBuildFPExt(g->builder, val, dst_ty, "fpext");
        }
        return val;
    }
    lg_fail(g, "unsupported cast from type %" PRIu32 " to %" PRIu32, src, dst);
    return nullptr;
}

/* Calls the LLVM intrinsic `name` for values of type `ty`. */
static LLVMValueRef call_intrinsic(gen_t *g, const char *name, LLVMTypeRef ty, LLVMValueRef *args,
                                   unsigned nargs) {
    unsigned id = LLVMLookupIntrinsicID(name, strlen(name));
    if (id == 0) {
        lg_fail(g, "missing LLVM intrinsic %s", name);
        return nullptr;
    }
    LLVMValueRef fn = LLVMGetIntrinsicDeclaration(g->mod, id, &ty, 1);
    return LLVMBuildCall2(g->builder, LLVMIntrinsicGetType(g->ctx, id, &ty, 1), fn, args, nargs,
                          "math");
}

/* Calls a function of the C library that only depends on its arguments, `errno` aside. */
static LLVMValueRef call_libm(gen_t *g, const char *name, LLVMTypeRef ty, LLVMValueRef *args,
                              unsigned nargs) {
    LLVMTypeRef params[2] = {ty, ty};
    LLVMTypeRef fn_ty = LLVMFunctionType(ty, params, nargs, 0);
    LLVMValueRef fn = LLVMGetNamedFunction(g->mod, name);
    if (fn == nullptr) {
        fn = LLVMAddFunction(g->mod, name, fn_ty);
        static const char *const attrs[] = {"memory", "nounwind", "willreturn"};
        for (size_t i = 0; i < sizeof attrs / sizeof attrs[0]; i++) {
            unsigned kind = LLVMGetEnumAttributeKindForName(attrs[i], strlen(attrs[i]));
            /* memory(none) is 0. */
            LLVMAddAttributeAtIndex(fn, LLVMAttributeFunctionIndex,
                                    LLVMCreateEnumAttribute(g->ctx, kind, 0));
        }
    }
    return LLVMBuildCall2(g->builder, fn_ty, fn, args, nargs, "math");
}

static LLVMValueRef emit_sign(gen_t *g, type_id_t type, LLVMTypeRef ty, LLVMValueRef a) {
    LLVMBuilderRef b = g->builder;
    LLVMValueRef zero = LLVMConstNull(ty);
    if (type_is_float(type)) {
        LLVMValueRef below = LLVMBuildFCmp(b, LLVMRealOLT, a, zero, "neg");
        LLVMValueRef above = LLVMBuildFCmp(b, LLVMRealOGT, a, zero, "pos");
        LLVMValueRef rest = LLVMBuildSelect(b, below, LLVMConstReal(ty, -1.0), a, "sign");
        return LLVMBuildSelect(b, above, LLVMConstReal(ty, 1.0), rest, "sign");
    }
    bool is_signed = type_is_signed_int(type) || type == TYPE_DURATION;
    LLVMValueRef above = LLVMBuildICmp(b, is_signed ? LLVMIntSGT : LLVMIntUGT, a, zero, "pos");
    LLVMValueRef sign = LLVMBuildZExt(b, above, ty, "sign");
    if (!is_signed) {
        return sign;
    }
    LLVMValueRef below = LLVMBuildICmp(b, LLVMIntSLT, a, zero, "neg");
    return LLVMBuildOr(b, sign, LLVMBuildSExt(b, below, ty, "negs"), "sign");
}

LLVMValueRef lg_emit_math(gen_t *g, math_fn_t fn, type_id_t type, LLVMValueRef a, LLVMValueRef b) {
    const mathfn_t *row = mathfn_get(fn);
    LLVMTypeRef ty = lg_llvm_type_of(g, type);
    if (ty == nullptr) {
        return nullptr;
    }
    LLVMValueRef args[2] = {a, b};
    if (fn == MATH_SIGN) {
        return emit_sign(g, type, ty, a);
    }
    if (type_is_float(type)) {
        if (fn == MATH_IS_NAN) {
            return LLVMBuildFCmp(g->builder, LLVMRealUNO, a, a, "nan");
        }
        if (fn == MATH_REM) {
            return LLVMBuildFRem(g->builder, a, b, "rem");
        }
        if (row->intrinsic != nullptr) {
            return call_intrinsic(g, row->intrinsic, ty, args, row->nargs);
        }
        char name[16];
        snprintf(name, sizeof name, "%s%s", row->libm, type == TYPE_F32 ? "f" : "");
        return call_libm(g, name, ty, args, row->nargs);
    }
    bool is_signed = type_is_signed_int(type) || type == TYPE_DURATION;
    switch (fn) {
    case MATH_MIN:
        return call_intrinsic(g, is_signed ? "llvm.smin" : "llvm.umin", ty, args, 2);
    case MATH_MAX:
        return call_intrinsic(g, is_signed ? "llvm.smax" : "llvm.umax", ty, args, 2);
    case MATH_ABS:
        if (!is_signed) {
            return a;
        }
        /* The least integer is not poison: it stays what it is. */
        args[1] = LLVMConstInt(LLVMInt1TypeInContext(g->ctx), 0, 0);
        return call_intrinsic(g, "llvm.abs", ty, args, 2);
    default:
        lg_fail(g, "math function '%s' of integers", row->name);
        return nullptr;
    }
}

/* True when values of `ty` can contain an IEEE-754 float (so `x == x` may be false on NaN). */
static bool type_may_hold_float(const gen_t *g, type_id_t ty, uint32_t depth) {
    if (type_is_float(ty) || depth > 16) {
        return true;
    }
    const type_t *t = type_get(g->ir->types, ty);
    if (t == nullptr) {
        return false;
    }
    if (t->kind == TYPE_KIND_LIST) {
        return type_may_hold_float(g, t->elem_type, depth + 1);
    }
    if (t->kind == TYPE_KIND_MAP) {
        const map_sig_t *ms = type_map_sig(g->ir->types, ty);
        return ms != nullptr && (type_may_hold_float(g, ms->key, depth + 1) ||
                                 type_may_hold_float(g, ms->val, depth + 1));
    }
    if (t->kind == TYPE_KIND_TUPLE) {
        const tuple_sig_t *ts = type_tuple_sig(g->ir->types, ty);
        for (uint32_t i = 0; ts != nullptr && i < ts->nelems; i++) {
            if (type_may_hold_float(g, ts->elems[i], depth + 1)) {
                return true;
            }
        }
        return false;
    }
    if (t->kind == TYPE_KIND_SHAPE) {
        const shape_info_t *sh = &g->ir->shapes->items[t->shape_id];
        for (uint32_t f = 0; f < sh->nfields; f++) {
            if (type_may_hold_float(g, ir_field_type(g->ir, t->shape_id, f), depth + 1)) {
                return true;
            }
        }
        return false;
    }
    uint32_t nv = type_sum_variant_count(g->ir->types, ty);
    for (uint32_t v = 0; v < nv; v++) {
        if (type_may_hold_float(g, type_sum_variant_type(g->ir->types, ty, v), depth + 1)) {
            return true;
        }
    }
    return false;
}

/* Emits (once) `internal i1 @axon.eq.<list_ty>(ptr %a, ptr %b)` for deep list equality. */
LLVMValueRef lg_emit_same_bytes(LLVMModuleRef mod, LLVMBuilderRef b, LLVMValueRef x,
                                LLVMValueRef y, LLVMValueRef n) {
    /* LLVM knows what this does, and has no call if `n` is known. */
    LLVMContextRef ctx = LLVMGetModuleContext(mod);
    LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(ctx, 0);
    LLVMTypeRef i32_ty = LLVMInt32TypeInContext(ctx);
    LLVMTypeRef params[3] = {ptr_ty, ptr_ty, LLVMInt64TypeInContext(ctx)};
    LLVMTypeRef fn_ty = LLVMFunctionType(i32_ty, params, 3, 0);
    LLVMValueRef fn = LLVMGetNamedFunction(mod, "memcmp");
    if (fn == nullptr) {
        fn = LLVMAddFunction(mod, "memcmp", fn_ty);
    }
    LLVMValueRef order = LLVMBuildCall2(b, fn_ty, fn, (LLVMValueRef[]){x, y, n}, 3, "order");
    return LLVMBuildICmp(b, LLVMIntEQ, order, LLVMConstInt(i32_ty, 0, 0), "same");
}

/* Whether two texts are equal. Most that are not have another length or first byte, so only
 * the rest is left to the runtime, and this much is inlined. */
static LLVMValueRef get_text_eq_fn(gen_t *g) {
    static const char NAME[] = "axon.text_eq";
    LLVMValueRef fn = LLVMGetNamedFunction(g->mod, NAME);
    if (fn != nullptr) {
        return fn;
    }
    LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(g->ctx, 0);
    LLVMTypeRef i1_ty = LLVMInt1TypeInContext(g->ctx);
    LLVMTypeRef i8_ty = LLVMInt8TypeInContext(g->ctx);
    LLVMTypeRef i64_ty = LLVMInt64TypeInContext(g->ctx);
    LLVMTypeRef params[4] = {ptr_ty, i64_ty, ptr_ty, i64_ty};
    fn = LLVMAddFunction(g->mod, NAME, LLVMFunctionType(i1_ty, params, 4, 0));
    LLVMSetLinkage(fn, LLVMInternalLinkage);
    lg_add_fn_attr(g, fn, "alwaysinline");

    LLVMBuilderRef b = LLVMCreateBuilderInContext(g->ctx);
    LLVMBasicBlockRef len_bb = LLVMAppendBasicBlockInContext(g->ctx, fn, "len");
    LLVMBasicBlockRef some_bb = LLVMAppendBasicBlockInContext(g->ctx, fn, "some");
    LLVMBasicBlockRef first_bb = LLVMAppendBasicBlockInContext(g->ctx, fn, "first");
    LLVMBasicBlockRef rest_bb = LLVMAppendBasicBlockInContext(g->ctx, fn, "rest");
    LLVMBasicBlockRef yes_bb = LLVMAppendBasicBlockInContext(g->ctx, fn, "yes");
    LLVMBasicBlockRef no_bb = LLVMAppendBasicBlockInContext(g->ctx, fn, "no");
    LLVMValueRef args[4];
    LLVMGetParams(fn, args);

    LLVMPositionBuilderAtEnd(b, len_bb);
    LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntEQ, args[1], args[3], "leneq"), some_bb, no_bb);
    LLVMPositionBuilderAtEnd(b, some_bb);
    LLVMBuildCondBr(b, LLVMBuildIsNull(b, args[1], "empty"), yes_bb, first_bb);
    LLVMPositionBuilderAtEnd(b, first_bb);
    LLVMValueRef x = LLVMBuildLoad2(b, i8_ty, args[0], "x");
    LLVMValueRef y = LLVMBuildLoad2(b, i8_ty, args[2], "y");
    LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntEQ, x, y, "firsteq"), rest_bb, no_bb);
    LLVMPositionBuilderAtEnd(b, rest_bb);
    LLVMBuildRet(b, lg_emit_same_bytes(g->mod, b, args[0], args[2], args[1]));
    LLVMPositionBuilderAtEnd(b, yes_bb);
    LLVMBuildRet(b, LLVMConstInt(i1_ty, 1, 0));
    LLVMPositionBuilderAtEnd(b, no_bb);
    LLVMBuildRet(b, LLVMConstInt(i1_ty, 0, 0));
    LLVMDisposeBuilder(b);
    return fn;
}

static LLVMValueRef get_list_eq_fn(gen_t *g, type_id_t list_ty) {
    char ename[48];
    snprintf(ename, sizeof ename, "axon.eq.%" PRIu32, list_ty);
    LLVMValueRef existing = LLVMGetNamedFunction(g->mod, ename);
    if (existing != nullptr) {
        return existing;
    }
    LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(g->ctx, 0);
    LLVMTypeRef i1_ty = LLVMInt1TypeInContext(g->ctx);
    LLVMTypeRef i64_ty = LLVMInt64TypeInContext(g->ctx);
    LLVMTypeRef hdr_ty = lg_llvm_list_header_type(g->ctx);
    LLVMTypeRef params[2] = {ptr_ty, ptr_ty};
    LLVMTypeRef fn_ty = LLVMFunctionType(i1_ty, params, 2, 0);
    LLVMValueRef fn = LLVMAddFunction(g->mod, ename, fn_ty);
    LLVMSetLinkage(fn, LLVMInternalLinkage);

    type_id_t elem_ty = type_list_elem(g->ir->types, list_ty);
    LLVMTypeRef elem_llvm_ty = lg_llvm_type_of(g, elem_ty);

    LLVMBuilderRef saved = g->builder;
    LLVMBuilderRef b = LLVMCreateBuilderInContext(g->ctx);
    g->builder = b;

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(g->ctx, fn, "entry");
    LLVMBasicBlockRef cmp_len = LLVMAppendBasicBlockInContext(g->ctx, fn, "cmp_len");
    LLVMBasicBlockRef loop_init = LLVMAppendBasicBlockInContext(g->ctx, fn, "loop_init");
    LLVMBasicBlockRef cond = LLVMAppendBasicBlockInContext(g->ctx, fn, "cond");
    LLVMBasicBlockRef body = LLVMAppendBasicBlockInContext(g->ctx, fn, "body");
    LLVMBasicBlockRef step = LLVMAppendBasicBlockInContext(g->ctx, fn, "step");
    LLVMBasicBlockRef ret_true = LLVMAppendBasicBlockInContext(g->ctx, fn, "ret_true");
    LLVMBasicBlockRef ret_false = LLVMAppendBasicBlockInContext(g->ctx, fn, "ret_false");

    LLVMPositionBuilderAtEnd(b, entry);
    LLVMValueRef pa = LLVMGetParam(fn, 0);
    LLVMValueRef pb = LLVMGetParam(fn, 1);
    if (!type_may_hold_float(g, elem_ty, 0)) {
        LLVMValueRef same_ptr = LLVMBuildICmp(b, LLVMIntEQ, pa, pb, "samep");
        LLVMBuildCondBr(b, same_ptr, ret_true, cmp_len);
    } else {
        LLVMBuildBr(b, cmp_len);
    }

    LLVMPositionBuilderAtEnd(b, cmp_len);
    LLVMValueRef alen = LLVMBuildLoad2(b, i64_ty, LLVMBuildStructGEP2(b, hdr_ty, pa, 1, "alp"), "alen");
    LLVMValueRef blen = LLVMBuildLoad2(b, i64_ty, LLVMBuildStructGEP2(b, hdr_ty, pb, 1, "blp"), "blen");
    LLVMValueRef len_eq = LLVMBuildICmp(b, LLVMIntEQ, alen, blen, "leq");
    LLVMBuildCondBr(b, len_eq, loop_init, ret_false);

    LLVMPositionBuilderAtEnd(b, loop_init);
    LLVMValueRef adata = LLVMBuildLoad2(b, ptr_ty, LLVMBuildStructGEP2(b, hdr_ty, pa, 0, "adp"), "adata");
    LLVMValueRef bdata = LLVMBuildLoad2(b, ptr_ty, LLVMBuildStructGEP2(b, hdr_ty, pb, 0, "bdp"), "bdata");
    LLVMValueRef idx_slot = LLVMBuildAlloca(b, i64_ty, "i");
    LLVMBuildStore(b, LLVMConstInt(i64_ty, 0, 0), idx_slot);
    LLVMBuildBr(b, cond);

    LLVMPositionBuilderAtEnd(b, cond);
    LLVMValueRef ci = LLVMBuildLoad2(b, i64_ty, idx_slot, "ci");
    LLVMValueRef lt = LLVMBuildICmp(b, LLVMIntSLT, ci, alen, "lt");
    LLVMBuildCondBr(b, lt, body, ret_true);

    LLVMPositionBuilderAtEnd(b, body);
    LLVMValueRef aev = LLVMBuildLoad2(b, elem_llvm_ty, LLVMBuildGEP2(b, elem_llvm_ty, adata, &ci, 1, "aep"), "aev");
    LLVMValueRef bev = LLVMBuildLoad2(b, elem_llvm_ty, LLVMBuildGEP2(b, elem_llvm_ty, bdata, &ci, 1, "bep"), "bev");
    LLVMValueRef eq = lg_emit_eq(g, aev, bev, elem_ty, false);
    LLVMBuildCondBr(b, eq, step, ret_false);

    LLVMPositionBuilderAtEnd(b, step);
    LLVMBuildStore(b, LLVMBuildAdd(b, ci, LLVMConstInt(i64_ty, 1, 0), "ni"), idx_slot);
    LLVMBuildBr(b, cond);

    LLVMPositionBuilderAtEnd(b, ret_true);
    LLVMBuildRet(b, LLVMConstInt(i1_ty, 1, 0));

    LLVMPositionBuilderAtEnd(b, ret_false);
    LLVMBuildRet(b, LLVMConstInt(i1_ty, 0, 0));

    g->builder = saved;
    LLVMDisposeBuilder(b);
    return fn;
}

/* Emits (once) `internal i1 @axon.eq.sum.<ty>(sum_ty %a, sum_ty %b)` for structural sum equality.
 */
static LLVMValueRef get_sum_eq_fn(gen_t *g, type_id_t sum_ty) {
    char ename[48];
    snprintf(ename, sizeof ename, "axon.eq.sum.%" PRIu32, sum_ty);
    LLVMValueRef existing = LLVMGetNamedFunction(g->mod, ename);
    if (existing != nullptr) {
        return existing;
    }
    LLVMTypeRef sum_llvm = lg_llvm_type_of(g, sum_ty);
    LLVMTypeRef i1_ty = LLVMInt1TypeInContext(g->ctx);
    LLVMTypeRef i8_ty = LLVMInt8TypeInContext(g->ctx);
    LLVMTypeRef params[2] = {sum_llvm, sum_llvm};
    LLVMTypeRef fn_ty = LLVMFunctionType(i1_ty, params, 2, 0);
    LLVMValueRef fn = LLVMAddFunction(g->mod, ename, fn_ty);
    LLVMSetLinkage(fn, LLVMInternalLinkage);

    LLVMBuilderRef saved = g->builder;
    LLVMBuilderRef b = LLVMCreateBuilderInContext(g->ctx);
    g->builder = b;

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(g->ctx, fn, "entry");
    LLVMBasicBlockRef cmp_pay = LLVMAppendBasicBlockInContext(g->ctx, fn, "cmp_pay");
    LLVMBasicBlockRef ret_true = LLVMAppendBasicBlockInContext(g->ctx, fn, "ret_true");
    LLVMBasicBlockRef ret_false = LLVMAppendBasicBlockInContext(g->ctx, fn, "ret_false");

    LLVMPositionBuilderAtEnd(b, entry);
    LLVMValueRef sa = LLVMBuildAlloca(b, sum_llvm, "sa");
    LLVMValueRef sb = LLVMBuildAlloca(b, sum_llvm, "sb");
    LLVMValueRef a = LLVMGetParam(fn, 0);
    LLVMValueRef bv = LLVMGetParam(fn, 1);
    LLVMValueRef ta = LLVMBuildExtractValue(b, a, 0, "ta");
    LLVMValueRef tb = LLVMBuildExtractValue(b, bv, 0, "tb");
    LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntEQ, ta, tb, "teq"), cmp_pay, ret_false);

    LLVMPositionBuilderAtEnd(b, cmp_pay);
    LLVMBuildStore(b, a, sa);
    LLVMBuildStore(b, bv, sb);
    LLVMValueRef pa = LLVMBuildStructGEP2(b, sum_llvm, sa, 1, "pa");
    LLVMValueRef pb = LLVMBuildStructGEP2(b, sum_llvm, sb, 1, "pb");
    uint32_t nv = type_sum_variant_count(g->ir->types, sum_ty);
    LLVMValueRef sw = LLVMBuildSwitch(b, ta, ret_false, nv);
    for (uint32_t v = 0; v < nv; v++) {
        type_id_t vty = type_sum_variant_type(g->ir->types, sum_ty, v);
        LLVMBasicBlockRef vbb = LLVMAppendBasicBlockInContext(g->ctx, fn, "veq");
        LLVMAddCase(sw, LLVMConstInt(i8_ty, v, 0), vbb);
        LLVMPositionBuilderAtEnd(b, vbb);
        if (vty == TYPE_UNIT) {
            LLVMBuildBr(b, ret_true);
        } else {
            LLVMTypeRef vllvm = lg_llvm_type_of(g, vty);
            LLVMValueRef va = LLVMBuildLoad2(b, vllvm, pa, "va");
            LLVMValueRef vb = LLVMBuildLoad2(b, vllvm, pb, "vb");
            LLVMValueRef eq = lg_emit_eq(g, va, vb, vty, false);
            LLVMBuildRet(b, eq);
        }
    }

    LLVMPositionBuilderAtEnd(b, ret_true);
    LLVMBuildRet(b, LLVMConstInt(i1_ty, 1, 0));
    LLVMPositionBuilderAtEnd(b, ret_false);
    LLVMBuildRet(b, LLVMConstInt(i1_ty, 0, 0));

    g->builder = saved;
    LLVMDisposeBuilder(b);
    return fn;
}

/* Emits (once) `internal i1 @axon.eq.map.<map_ty>(ptr %a, ptr %b)` for order-independent map equality. */
static LLVMValueRef get_map_val_eq_fn(gen_t *g, type_id_t map_ty) {
    char ename[48];
    snprintf(ename, sizeof ename, "axon.eq.map.%" PRIu32, map_ty);
    LLVMValueRef existing = LLVMGetNamedFunction(g->mod, ename);
    if (existing != nullptr) {
        return existing;
    }
    const map_sig_t *ms = type_map_sig(g->ir->types, map_ty);
    if (ms == nullptr) {
        return nullptr;
    }
    lg_map_layout_t ml = lg_compute_map_layout_raw(g->ctx, g->ir->types, g->ir->shapes, 0, map_ty);
    LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(g->ctx, 0);
    LLVMTypeRef i1_ty = LLVMInt1TypeInContext(g->ctx);
    LLVMTypeRef i8_ty = LLVMInt8TypeInContext(g->ctx);
    LLVMTypeRef i64_ty = LLVMInt64TypeInContext(g->ctx);
    LLVMTypeRef mhdr_ty = lg_llvm_map_header_type(g->ctx);
    LLVMTypeRef klt = lg_llvm_type_of(g, ms->key);
    LLVMTypeRef vlt = lg_llvm_type_of(g, ms->val);
    LLVMValueRef hash_fn = lg_get_map_key_hash_fn(g, ms->key);
    LLVMValueRef find_fn = lg_get_map_find_fn(g, map_ty);
    if (klt == nullptr || vlt == nullptr || hash_fn == nullptr || find_fn == nullptr) {
        return nullptr;
    }

    LLVMTypeRef params[2] = {ptr_ty, ptr_ty};
    LLVMTypeRef fn_ty = LLVMFunctionType(i1_ty, params, 2, 0);
    LLVMValueRef fn = LLVMAddFunction(g->mod, ename, fn_ty);
    LLVMSetLinkage(fn, LLVMInternalLinkage);

    LLVMBuilderRef saved = g->builder;
    LLVMBuilderRef b = LLVMCreateBuilderInContext(g->ctx);
    g->builder = b;

    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(g->ctx, fn, "entry");
    LLVMBasicBlockRef cmp_len = LLVMAppendBasicBlockInContext(g->ctx, fn, "cmp_len");
    LLVMBasicBlockRef chk_empty = LLVMAppendBasicBlockInContext(g->ctx, fn, "chk_empty");
    LLVMBasicBlockRef loop_init = LLVMAppendBasicBlockInContext(g->ctx, fn, "loop_init");
    LLVMBasicBlockRef cond = LLVMAppendBasicBlockInContext(g->ctx, fn, "cond");
    LLVMBasicBlockRef body = LLVMAppendBasicBlockInContext(g->ctx, fn, "body");
    LLVMBasicBlockRef live = LLVMAppendBasicBlockInContext(g->ctx, fn, "live");
    LLVMBasicBlockRef cmp_val = LLVMAppendBasicBlockInContext(g->ctx, fn, "cmp_val");
    LLVMBasicBlockRef step = LLVMAppendBasicBlockInContext(g->ctx, fn, "step");
    LLVMBasicBlockRef ret_true = LLVMAppendBasicBlockInContext(g->ctx, fn, "ret_true");
    LLVMBasicBlockRef ret_false = LLVMAppendBasicBlockInContext(g->ctx, fn, "ret_false");

    LLVMPositionBuilderAtEnd(b, entry);
    LLVMValueRef pa = LLVMGetParam(fn, 0);
    LLVMValueRef pb = LLVMGetParam(fn, 1);
    LLVMValueRef idx_slot = LLVMBuildAlloca(b, i64_ty, "i");
    if (!type_may_hold_float(g, ms->val, 0)) {
        LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntEQ, pa, pb, "samep"), ret_true, cmp_len);
    } else {
        LLVMBuildBr(b, cmp_len);
    }

    LLVMPositionBuilderAtEnd(b, cmp_len);
    LLVMValueRef alen =
        LLVMBuildLoad2(b, i64_ty, LLVMBuildStructGEP2(b, mhdr_ty, pa, 2, "alp"), "alen");
    LLVMValueRef blen =
        LLVMBuildLoad2(b, i64_ty, LLVMBuildStructGEP2(b, mhdr_ty, pb, 2, "blp"), "blen");
    LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntEQ, alen, blen, "leq"), chk_empty, ret_false);

    LLVMPositionBuilderAtEnd(b, chk_empty);
    LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntEQ, alen, LLVMConstInt(i64_ty, 0, 0), "isz"),
                    ret_true, loop_init);

    LLVMPositionBuilderAtEnd(b, loop_init);
    LLVMValueRef aentries =
        LLVMBuildLoad2(b, ptr_ty, LLVMBuildStructGEP2(b, mhdr_ty, pa, 0, "aep"), "aent");
    LLVMValueRef aused =
        LLVMBuildLoad2(b, i64_ty, LLVMBuildStructGEP2(b, mhdr_ty, pa, 3, "aup"), "aused");
    LLVMBuildStore(b, LLVMConstInt(i64_ty, 0, 0), idx_slot);
    LLVMBuildBr(b, cond);

    LLVMPositionBuilderAtEnd(b, cond);
    LLVMValueRef ci = LLVMBuildLoad2(b, i64_ty, idx_slot, "ci");
    LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntSLT, ci, aused, "lt"), body, ret_true);

    LLVMPositionBuilderAtEnd(b, body);
    LLVMValueRef abase = LLVMBuildMul(b, ci, LLVMConstInt(i64_ty, ml.entry_sz, 0), "abase");
    LLVMValueRef aoff = LLVMBuildAdd(b, abase, LLVMConstInt(i64_ty, 8, 0), "aoff");
    LLVMValueRef alive =
        LLVMBuildLoad2(b, i8_ty, LLVMBuildGEP2(b, i8_ty, aentries, &aoff, 1, "aptr"), "alive");
    LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntNE, alive, LLVMConstInt(i8_ty, 0, 0), "islive"),
                    live, step);

    LLVMPositionBuilderAtEnd(b, live);
    LLVMValueRef akoff = LLVMBuildAdd(b, abase, LLVMConstInt(i64_ty, ml.key_off, 0), "akoff");
    LLVMValueRef ak =
        LLVMBuildLoad2(b, klt, LLVMBuildGEP2(b, i8_ty, aentries, &akoff, 1, "akptr"), "ak");
    LLVMValueRef hargs[2] = {pb, ak};
    LLVMValueRef bh =
        LLVMBuildCall2(b, LLVMGlobalGetValueType(hash_fn), hash_fn, hargs, 2, "bh");
    LLVMValueRef fargs[3] = {pb, bh, ak};
    LLVMValueRef bentry =
        LLVMBuildCall2(b, LLVMGlobalGetValueType(find_fn), find_fn, fargs, 3, "bentry");
    LLVMBuildCondBr(b, LLVMBuildIsNotNull(b, bentry, "bfound"), cmp_val, ret_false);

    LLVMPositionBuilderAtEnd(b, cmp_val);
    LLVMValueRef avoff = LLVMBuildAdd(b, abase, LLVMConstInt(i64_ty, ml.val_off, 0), "avoff");
    LLVMValueRef av =
        LLVMBuildLoad2(b, vlt, LLVMBuildGEP2(b, i8_ty, aentries, &avoff, 1, "avptr"), "av");
    LLVMValueRef voff = LLVMConstInt(i64_ty, ml.val_off, 0);
    LLVMValueRef bv =
        LLVMBuildLoad2(b, vlt, LLVMBuildGEP2(b, i8_ty, bentry, &voff, 1, "bvptr"), "bv");
    LLVMValueRef veq = lg_emit_eq(g, av, bv, ms->val, false);
    LLVMBuildCondBr(b, veq, step, ret_false);

    LLVMPositionBuilderAtEnd(b, step);
    LLVMBuildStore(b, LLVMBuildAdd(b, ci, LLVMConstInt(i64_ty, 1, 0), "ni"), idx_slot);
    LLVMBuildBr(b, cond);

    LLVMPositionBuilderAtEnd(b, ret_true);
    LLVMBuildRet(b, LLVMConstInt(i1_ty, 1, 0));

    LLVMPositionBuilderAtEnd(b, ret_false);
    LLVMBuildRet(b, LLVMConstInt(i1_ty, 0, 0));

    g->builder = saved;
    LLVMDisposeBuilder(b);
    return fn;
}

LLVMValueRef lg_emit_eq(gen_t *g, LLVMValueRef lhs, LLVMValueRef rhs, type_id_t ty,
                        bool negate) {
    if (ty == TYPE_UNIT) {
        return LLVMConstInt(LLVMInt1TypeInContext(g->ctx), negate ? 0 : 1, 0);
    }
    if (type_is_sum(g->ir->types, ty)) {
        LLVMValueRef eq_fn = get_sum_eq_fn(g, ty);
        LLVMValueRef args[2] = {lhs, rhs};
        LLVMValueRef eq = LLVMBuildCall2(g->builder, LLVMGlobalGetValueType(eq_fn), eq_fn, args, 2,
                                         "sumeq");
        return negate ? LLVMBuildXor(g->builder, eq,
                                     LLVMConstInt(LLVMInt1TypeInContext(g->ctx), 1, 0), "sumne")
                      : eq;
    }
    if (type_is_shape(g->ir->types, ty)) {
        shape_id_t sid = type_shape_id(g->ir->types, ty);
        const shape_info_t *sh = &g->ir->shapes->items[sid];
        LLVMValueRef acc = LLVMConstInt(LLVMInt1TypeInContext(g->ctx), 1, 0);
        for (uint32_t f = 0; f < sh->nfields; f++) {
            type_id_t fty = ir_field_type(g->ir, sid, f);
            LLVMValueRef fl = LLVMBuildExtractValue(g->builder, lhs, f, "fl");
            LLVMValueRef fr = LLVMBuildExtractValue(g->builder, rhs, f, "fr");
            LLVMValueRef feq = lg_emit_eq(g, fl, fr, fty, false);
            acc = LLVMBuildAnd(g->builder, acc, feq, "seqf");
        }
        return negate ? LLVMBuildXor(g->builder, acc,
                                     LLVMConstInt(LLVMInt1TypeInContext(g->ctx), 1, 0), "shne")
                      : acc;
    }
    if (type_is_tuple(g->ir->types, ty)) {
        const tuple_sig_t *ts = type_tuple_sig(g->ir->types, ty);
        LLVMValueRef acc = LLVMConstInt(LLVMInt1TypeInContext(g->ctx), 1, 0);
        for (uint32_t i = 0; ts != nullptr && i < ts->nelems; i++) {
            LLVMValueRef el = LLVMBuildExtractValue(g->builder, lhs, i, "tl");
            LLVMValueRef er = LLVMBuildExtractValue(g->builder, rhs, i, "tr");
            LLVMValueRef eeq = lg_emit_eq(g, el, er, ts->elems[i], false);
            acc = LLVMBuildAnd(g->builder, acc, eeq, "teqf");
        }
        return negate ? LLVMBuildXor(g->builder, acc,
                                     LLVMConstInt(LLVMInt1TypeInContext(g->ctx), 1, 0), "tne")
                      : acc;
    }
    if (type_is_str_like(ty)) {
        LLVMValueRef fn = get_text_eq_fn(g);
        LLVMValueRef args[4] = {
            LLVMBuildExtractValue(g->builder, lhs, 0, "aptr"),
            LLVMBuildExtractValue(g->builder, lhs, 1, "alen"),
            LLVMBuildExtractValue(g->builder, rhs, 0, "bptr"),
            LLVMBuildExtractValue(g->builder, rhs, 1, "blen"),
        };
        LLVMValueRef eq = LLVMBuildCall2(g->builder, LLVMGlobalGetValueType(fn), fn, args, 4,
                                         "streq");
        return negate ? LLVMBuildNot(g->builder, eq, "strne") : eq;
    }
    if (type_is_list(g->ir->types, ty)) {
        LLVMValueRef eq_fn = get_list_eq_fn(g, ty);
        LLVMValueRef args[2] = {lhs, rhs};
        LLVMValueRef eq = LLVMBuildCall2(g->builder, LLVMGlobalGetValueType(eq_fn), eq_fn, args, 2,
                                         "listeq");
        if (negate) {
            return LLVMBuildXor(g->builder, eq, LLVMConstInt(LLVMInt1TypeInContext(g->ctx), 1, 0),
                                "listne");
        }
        return eq;
    }
    if (type_is_map(g->ir->types, ty)) {
        LLVMValueRef eq_fn = get_map_val_eq_fn(g, ty);
        LLVMValueRef args[2] = {lhs, rhs};
        LLVMValueRef eq = LLVMBuildCall2(g->builder, LLVMGlobalGetValueType(eq_fn), eq_fn, args, 2,
                                         "mapeq");
        if (negate) {
            return LLVMBuildXor(g->builder, eq, LLVMConstInt(LLVMInt1TypeInContext(g->ctx), 1, 0),
                                "mapne");
        }
        return eq;
    }
    if (type_is_float(ty)) {
        LLVMRealPredicate pred = negate ? LLVMRealUNE : LLVMRealOEQ;
        return LLVMBuildFCmp(g->builder, pred, lhs, rhs, negate ? "fne" : "feq");
    }
    LLVMIntPredicate pred = negate ? LLVMIntNE : LLVMIntEQ;
    return LLVMBuildICmp(g->builder, pred, lhs, rhs, negate ? "ne" : "eq");
}

static LLVMValueRef emit_int_divrem(gen_t *g, LLVMValueRef lhs, LLVMValueRef rhs, type_id_t ty,
                                    bool is_rem) {
    LLVMTypeRef int_ty = lg_llvm_type_of(g, ty);
    LLVMValueRef zero = LLVMConstInt(int_ty, 0, 0);
    LLVMValueRef is_zero = LLVMBuildICmp(g->builder, LLVMIntEQ, rhs, zero, "divzero");
    if (type_is_signed_int(ty)) {
        unsigned bits = lg_type_bits(ty);
        uint64_t min_bits = UINT64_C(1) << (bits - 1);
        LLVMValueRef int_min = LLVMConstInt(int_ty, min_bits, 0);
        LLVMValueRef neg_one = LLVMConstAllOnes(int_ty);
        LLVMValueRef lhs_min = LLVMBuildICmp(g->builder, LLVMIntEQ, lhs, int_min, "is_min");
        LLVMValueRef rhs_m1 = LLVMBuildICmp(g->builder, LLVMIntEQ, rhs, neg_one, "is_neg1");
        LLVMValueRef overflow = LLVMBuildAnd(g->builder, lhs_min, rhs_m1, "divovf");
        LLVMValueRef bad = LLVMBuildOr(g->builder, is_zero, overflow, "divbad");
        lg_emit_trap_if(g, bad, "divtrap");
        return is_rem ? LLVMBuildSRem(g->builder, lhs, rhs, "srem")
                      : LLVMBuildSDiv(g->builder, lhs, rhs, "sdiv");
    }
    lg_emit_trap_if(g, is_zero, "divtrap");
    return is_rem ? LLVMBuildURem(g->builder, lhs, rhs, "urem")
                  : LLVMBuildUDiv(g->builder, lhs, rhs, "udiv");
}

static LLVMValueRef emit_shift(gen_t *g, LLVMValueRef lhs, LLVMValueRef rhs, type_id_t ty,
                               bool is_right) {
    LLVMTypeRef int_ty = lg_llvm_type_of(g, ty);
    unsigned bits = lg_type_bits(ty);
    LLVMValueRef mask = LLVMConstInt(int_ty, (uint64_t)(bits - 1), 0);
    LLVMValueRef count = LLVMBuildAnd(g->builder, rhs, mask, "shamt");
    if (!is_right) {
        return LLVMBuildShl(g->builder, lhs, count, "shl");
    }
    return type_is_signed_int(ty) ? LLVMBuildAShr(g->builder, lhs, count, "ashr")
                                  : LLVMBuildLShr(g->builder, lhs, count, "lshr");
}

LLVMValueRef lg_emit_binary_op(gen_t *g, token_kind_t op, LLVMValueRef lhs, LLVMValueRef rhs,
                                   type_id_t op_ty) {
    bool is_flt = type_is_float(op_ty);
    bool is_sig = type_is_signed_int(op_ty) || op_ty == TYPE_DURATION;
    switch (op) {
    case TOK_PLUS:
        return is_flt ? LLVMBuildFAdd(g->builder, lhs, rhs, "fadd")
                      : LLVMBuildAdd(g->builder, lhs, rhs, "add");
    case TOK_MINUS:
        return is_flt ? LLVMBuildFSub(g->builder, lhs, rhs, "fsub")
                      : LLVMBuildSub(g->builder, lhs, rhs, "sub");
    case TOK_STAR:
        return is_flt ? LLVMBuildFMul(g->builder, lhs, rhs, "fmul")
                      : LLVMBuildMul(g->builder, lhs, rhs, "mul");
    case TOK_SLASH:
        return is_flt ? LLVMBuildFDiv(g->builder, lhs, rhs, "fdiv")
                      : emit_int_divrem(g, lhs, rhs, op_ty, false);
    case TOK_PERCENT:
        return emit_int_divrem(g, lhs, rhs, op_ty, true);
    case TOK_AMP:
        return LLVMBuildAnd(g->builder, lhs, rhs, "band");
    case TOK_PIPE:
        return LLVMBuildOr(g->builder, lhs, rhs, "bor");
    case TOK_CARET:
        return LLVMBuildXor(g->builder, lhs, rhs, "bxor");
    case TOK_LT_LT:
        return emit_shift(g, lhs, rhs, op_ty, false);
    case TOK_GT_GT:
        return emit_shift(g, lhs, rhs, op_ty, true);
    case TOK_LT:
    case TOK_LT_EQ:
    case TOK_GT:
    case TOK_GT_EQ:
        if (type_is_str_like(op_ty)) {
            LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(g->ctx, 0);
            LLVMTypeRef i64_ty = LLVMInt64TypeInContext(g->ctx);
            LLVMTypeRef i32_ty = LLVMInt32TypeInContext(g->ctx);
            LLVMTypeRef params[4] = {ptr_ty, i64_ty, ptr_ty, i64_ty};
            LLVMTypeRef fn_ty = nullptr;
            LLVMValueRef fn = lg_get_rt_fn(g->mod, g->ctx, "axon_str_cmp", i32_ty, params, 4,
                                           &fn_ty);
            LLVMValueRef args[4] = {
                LLVMBuildExtractValue(g->builder, lhs, 0, "aptr"),
                LLVMBuildExtractValue(g->builder, lhs, 1, "alen"),
                LLVMBuildExtractValue(g->builder, rhs, 0, "bptr"),
                LLVMBuildExtractValue(g->builder, rhs, 1, "blen"),
            };
            LLVMValueRef cmp = LLVMBuildCall2(g->builder, fn_ty, fn, args, 4, "scmp");
            LLVMIntPredicate pred = op == TOK_LT      ? LLVMIntSLT
                                    : op == TOK_LT_EQ ? LLVMIntSLE
                                    : op == TOK_GT    ? LLVMIntSGT
                                                      : LLVMIntSGE;
            return LLVMBuildICmp(g->builder, pred, cmp, LLVMConstInt(i32_ty, 0, 0), "scmpb");
        }
        if (op == TOK_LT) {
            return is_flt ? LLVMBuildFCmp(g->builder, LLVMRealOLT, lhs, rhs, "flt")
                          : LLVMBuildICmp(g->builder, is_sig ? LLVMIntSLT : LLVMIntULT, lhs, rhs, "lt");
        }
        if (op == TOK_LT_EQ) {
            return is_flt ? LLVMBuildFCmp(g->builder, LLVMRealOLE, lhs, rhs, "fle")
                          : LLVMBuildICmp(g->builder, is_sig ? LLVMIntSLE : LLVMIntULE, lhs, rhs, "le");
        }
        if (op == TOK_GT) {
            return is_flt ? LLVMBuildFCmp(g->builder, LLVMRealOGT, lhs, rhs, "fgt")
                          : LLVMBuildICmp(g->builder, is_sig ? LLVMIntSGT : LLVMIntUGT, lhs, rhs, "gt");
        }
        return is_flt ? LLVMBuildFCmp(g->builder, LLVMRealOGE, lhs, rhs, "fge")
                      : LLVMBuildICmp(g->builder, is_sig ? LLVMIntSGE : LLVMIntUGE, lhs, rhs, "ge");
    case TOK_EQ_EQ:
    case TOK_EQ_EQ_EQ:
        return lg_emit_eq(g, lhs, rhs, op_ty, false);
    case TOK_BANG_EQ:
    case TOK_BANG_EQ_EQ:
        return lg_emit_eq(g, lhs, rhs, op_ty, true);
    case IR_OP_BEFORE:
        return lg_emit_before(g, lhs, rhs, op_ty);
    default:
        lg_fail(g, "unsupported binary operator %s", token_kind_name(op));
        return nullptr;
    }
}

LLVMValueRef lg_emit_unary_op(gen_t *g, token_kind_t op, LLVMValueRef val, type_id_t ty) {
    if (op == TOK_MINUS) {
        return type_is_float(ty) ? LLVMBuildFNeg(g->builder, val, "fneg")
                                 : LLVMBuildNeg(g->builder, val, "neg");
    }
    if (op == TOK_BANG) {
        LLVMValueRef one = LLVMConstInt(LLVMInt1TypeInContext(g->ctx), 1, 0);
        return LLVMBuildXor(g->builder, val, one, "lnot");
    }
    if (op == TOK_TILDE) {
        return LLVMBuildXor(g->builder, val, LLVMConstAllOnes(lg_llvm_type_of(g, ty)), "bnot");
    }
    lg_fail(g, "unsupported unary operator %s", token_kind_name(op));
    return nullptr;
}

