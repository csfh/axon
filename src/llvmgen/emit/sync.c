/*
 * llvmgen/emit/sync.c - Code for IR_SYNC (types/syncop.h).
 *
 * A sync value is an RC payload of the runtime (runtime/axon_sync.c) with what it has inside at
 * AXON_SYNC_VALUE_AT. Each value that goes in or comes out has lists and maps of its own.
 */

#include "llvmgen/internal.h"

#include <inttypes.h>
#include <stdio.h>

static void count(gen_t *g, LLVMBuilderRef b, type_id_t type, LLVMValueRef val, bool is_retain) {
    if (lg_type_is_rc_cap_raw(g->ir->types, g->ir->shapes, g->ir->shape_field_types, type, 0)) {
        lg_emit_rc_op_raw(g->ctx, g->mod, b, g->ir->types, g->ir->shapes,
                          g->ir->shape_field_types, type, val, is_retain);
    }
}

/* Where the value inside of `sync` is. */
static LLVMValueRef inside_of(gen_t *g, LLVMBuilderRef b, LLVMValueRef sync) {
    LLVMValueRef at = LLVMConstInt(LLVMInt64TypeInContext(g->ctx), AXON_SYNC_VALUE_AT, 0);
    return LLVMBuildGEP2(b, LLVMInt8TypeInContext(g->ctx), sync, &at, 1, "inside");
}

/* Returns `internal void @axon.sync.drop.<type>(ptr %sync)`, or `ptr null` if nothing is counted.
 */
static LLVMValueRef drop_fn(gen_t *g, type_id_t type) {
    LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(g->ctx, 0);
    if (!lg_type_is_rc_cap_raw(g->ir->types, g->ir->shapes, g->ir->shape_field_types, type, 0)) {
        return LLVMConstNull(ptr_ty);
    }
    char name[48];
    snprintf(name, sizeof name, "axon.sync.drop.%" PRIu32, type);
    LLVMValueRef fn = LLVMGetNamedFunction(g->mod, name);
    if (fn != nullptr) {
        return fn;
    }
    fn = LLVMAddFunction(g->mod, name,
                         LLVMFunctionType(LLVMVoidTypeInContext(g->ctx), &ptr_ty, 1, 0));
    LLVMSetLinkage(fn, LLVMInternalLinkage);
    LLVMBuilderRef b = LLVMCreateBuilderInContext(g->ctx);
    LLVMPositionBuilderAtEnd(b, LLVMAppendBasicBlockInContext(g->ctx, fn, "entry"));
    LLVMValueRef at = inside_of(g, b, LLVMGetParam(fn, 0));
    count(g, b, type, LLVMBuildLoad2(b, lg_llvm_type_of(g, type), at, "last"), false);
    LLVMBuildRetVoid(b);
    LLVMDisposeBuilder(b);
    return fn;
}

static LLVMValueRef emit_new(gen_t *g, type_id_t type, LLVMValueRef val) {
    LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(g->ctx, 0);
    LLVMTypeRef i64_ty = LLVMInt64TypeInContext(g->ctx);
    LLVMTypeRef llvm = lg_llvm_type_of(g, type);
    LLVMTargetDataRef dl = lg_get_alloc_datalayout(g);
    if (llvm == nullptr || dl == nullptr) {
        lg_fail(g, "sync value of an invalid type");
        return nullptr;
    }
    LLVMTypeRef params[3] = {i64_ty, i64_ty, ptr_ty};
    LLVMValueRef args[3] = {LLVMConstInt(i64_ty, LLVMABISizeOfType(dl, llvm), 0),
                            LLVMConstInt(i64_ty, LLVMABIAlignmentOfType(dl, llvm), 0),
                            drop_fn(g, type)};
    LLVMTypeRef new_ty = nullptr;
    LLVMValueRef new_fn = lg_get_rt_fn(g->mod, g->ctx, "axon_sync_new", ptr_ty, params, 3, &new_ty);
    LLVMValueRef own = lg_emit_own(g, g->builder, type, val);
    LLVMValueRef sync = LLVMBuildCall2(g->builder, new_ty, new_fn, args, 3, "sync");
    LLVMBuildStore(g->builder, own, inside_of(g, g->builder, sync));
    return sync;
}

static void call_turn(gen_t *g, const char *name, LLVMValueRef sync) {
    LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(g->ctx, 0);
    LLVMTypeRef fn_ty = nullptr;
    LLVMValueRef fn = lg_get_rt_helper(g->mod, g->ctx, name, &ptr_ty, 1, &fn_ty);
    LLVMBuildCall2(g->builder, fn_ty, fn, &sync, 1, "");
}

LLVMValueRef lg_emit_sync(gen_t *g, const ir_inst_t *in) {
    LLVMBuilderRef b = g->builder;
    type_id_t type = in->aux_type;
    LLVMValueRef sync = in->sync.sync != IR_VAL_NONE ? g->vals[in->sync.sync] : nullptr;
    LLVMValueRef val = in->sync.val != IR_VAL_NONE ? g->vals[in->sync.val] : nullptr;
    switch (in->sync.op) {
    case SYNC_FROM:
        return emit_new(g, type, val);
    case SYNC_START:
        call_turn(g, "axon_sync_start", sync);
        break;
    case SYNC_SET: {
        LLVMValueRef at = inside_of(g, b, sync);
        /* Without that of the sync value, `val` has to be copied less often. */
        count(g, b, type, LLVMBuildLoad2(b, lg_llvm_type_of(g, type), at, "old"), false);
        LLVMBuildStore(b, lg_emit_own(g, b, type, val), at);
        break;
    }
    case SYNC_END: {
        LLVMValueRef own = val != nullptr ? lg_emit_own(g, b, in->type, val) : nullptr;
        call_turn(g, "axon_sync_end", sync);
        return own;
    }
    case SYNC_OP_COUNT:
        return nullptr;
    }
    LLVMValueRef inside = LLVMBuildLoad2(b, lg_llvm_type_of(g, type), inside_of(g, b, sync), "in");
    count(g, b, type, inside, true);
    return inside;
}
