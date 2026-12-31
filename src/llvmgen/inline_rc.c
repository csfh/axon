/*
 * llvmgen/inline_rc.c - Inline fast-path LLVM IR emitter for RC retain/release.
 */

#include "llvmgen/inline_rc.h"

#include <stddef.h>
#include <stdint.h>

#include "llvmgen/internal.h"
#include "axon_rt.h"

static LLVMValueRef get_mode(LLVMModuleRef mod, LLVMContextRef ctx) {
    static const char NAME[] = "axon_rt_rc_mode";
    LLVMValueRef g = LLVMGetNamedGlobal(mod, NAME);
    if (g == nullptr) {
        g = LLVMAddGlobal(mod, LLVMInt8TypeInContext(ctx), NAME);
        LLVMSetLinkage(g, LLVMExternalLinkage);
    }
    return g;
}

void llvmgen_emit_rc_update(LLVMContextRef ctx, LLVMModuleRef mod, LLVMBuilderRef builder,
                            LLVMValueRef owner, bool is_retain, LLVMValueRef slow_fn,
                            LLVMTypeRef slow_ty, bool by_call) {
    LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(ctx, 0);
    LLVMTypeRef i8_ty = LLVMInt8TypeInContext(ctx);
    LLVMTypeRef i64_ty = LLVMInt64TypeInContext(ctx);
    LLVMTypeRef cnt_ty = LLVMIntTypeInContext(ctx, (unsigned)(sizeof(size_t) * 8));
    LLVMValueRef cur_fn = LLVMGetBasicBlockParent(LLVMGetInsertBlock(builder));

    LLVMValueRef is_null = LLVMBuildICmp(builder, LLVMIntEQ, owner, LLVMConstNull(ptr_ty),
                                         "rcnull");
    if (by_call) {
        LLVMBasicBlockRef call_bb = LLVMAppendBasicBlockInContext(ctx, cur_fn, "rc.call");
        LLVMBasicBlockRef next_bb = LLVMAppendBasicBlockInContext(ctx, cur_fn, "rc.done");
        LLVMBuildCondBr(builder, is_null, next_bb, call_bb);
        LLVMPositionBuilderAtEnd(builder, call_bb);
        LLVMBuildCall2(builder, slow_ty, slow_fn, &owner, 1, "");
        LLVMBuildBr(builder, next_bb);
        LLVMPositionBuilderAtEnd(builder, next_bb);
        return;
    }

    LLVMBasicBlockRef mode_bb = LLVMAppendBasicBlockInContext(ctx, cur_fn, "rc.mode");
    LLVMBasicBlockRef plain_bb = LLVMAppendBasicBlockInContext(ctx, cur_fn, "rc.plain");
    LLVMBasicBlockRef atomic_bb = LLVMAppendBasicBlockInContext(ctx, cur_fn, "rc.atomic");
    LLVMBasicBlockRef check_bb = LLVMAppendBasicBlockInContext(ctx, cur_fn, "rc.check");
    LLVMBasicBlockRef edge_bb = LLVMAppendBasicBlockInContext(ctx, cur_fn, "rc.edge");
    LLVMBasicBlockRef slow_bb = LLVMAppendBasicBlockInContext(ctx, cur_fn, "rc.slow");
    LLVMBasicBlockRef done_bb = LLVMAppendBasicBlockInContext(ctx, cur_fn, "rc.done");

    LLVMBuildCondBr(builder, is_null, done_bb, mode_bb);

    /* `axon_rc_header_t.count` lies before what `owner` points to. */
    LLVMPositionBuilderAtEnd(builder, mode_bb);
    LLVMValueRef neg_hdr = LLVMConstInt(i64_ty, (uint64_t)(-(int64_t)sizeof(axon_rc_header_t)), 1);
    LLVMValueRef cnt_ptr = LLVMBuildGEP2(builder, i8_ty, owner, &neg_hdr, 1, "rchdr");
    LLVMValueRef one = LLVMConstInt(cnt_ty, 1, 0);
    LLVMValueRef by = LLVMConstInt(cnt_ty, is_retain ? 1 : UINT64_MAX, 1);
    LLVMValueRef mode = LLVMBuildLoad2(builder, i8_ty, get_mode(mod, ctx), "rcmode");
    LLVMValueRef sw = LLVMBuildSwitch(builder, mode, slow_bb, 2);
    LLVMAddCase(sw, LLVMConstInt(i8_ty, AXON_RC_PLAIN, 0), plain_bb);
    LLVMAddCase(sw, LLVMConstInt(i8_ty, AXON_RC_ATOMIC, 0), atomic_bb);

    LLVMPositionBuilderAtEnd(builder, plain_bb);
    LLVMValueRef plain = LLVMBuildLoad2(builder, cnt_ty, cnt_ptr, "rcplain");
    LLVMBuildStore(builder, LLVMBuildAdd(builder, plain, by, "rcnext"), cnt_ptr);
    LLVMBuildBr(builder, check_bb);

    LLVMPositionBuilderAtEnd(builder, atomic_bb);
    LLVMValueRef atomic = LLVMBuildAtomicRMW(builder, LLVMAtomicRMWBinOpAdd, cnt_ptr, by,
                                             is_retain ? LLVMAtomicOrderingMonotonic
                                                       : LLVMAtomicOrderingAcquireRelease,
                                             /*SingleThread=*/0);
    LLVMSetAlignment(atomic, (unsigned)sizeof(size_t));
    LLVMBuildBr(builder, check_bb);

    LLVMPositionBuilderAtEnd(builder, check_bb);
    LLVMValueRef prev = LLVMBuildPhi(builder, cnt_ty, "rcprev");
    LLVMAddIncoming(prev, (LLVMValueRef[]){plain, atomic},
                    (LLVMBasicBlockRef[]){plain_bb, atomic_bb}, 2);
    LLVMValueRef edge = is_retain ? LLVMBuildAdd(builder, prev, one, "rcnew") : prev;
    LLVMBuildCondBr(builder, LLVMBuildICmp(builder, LLVMIntULE, edge, one, "rcedge"), edge_bb,
                    done_bb);

    LLVMPositionBuilderAtEnd(builder, edge_bb);
    LLVMTypeRef edge_ty = nullptr;
    if (is_retain) {
        LLVMValueRef fn = lg_get_rt_helper(mod, ctx, "axon_rc_bad_retain", &cnt_ty, 1, &edge_ty);
        LLVMBuildCall2(builder, edge_ty, fn, &prev, 1, "");
        LLVMBuildUnreachable(builder);
    } else {
        LLVMTypeRef params[2] = {ptr_ty, cnt_ty};
        LLVMValueRef args[2] = {owner, prev};
        LLVMValueRef fn = lg_get_rt_helper(mod, ctx, "axon_rc_release_last", params, 2, &edge_ty);
        LLVMBuildCall2(builder, edge_ty, fn, args, 2, "");
        LLVMBuildBr(builder, done_bb);
    }

    LLVMPositionBuilderAtEnd(builder, slow_bb);
    LLVMBuildCall2(builder, slow_ty, slow_fn, &owner, 1, "");
    LLVMBuildBr(builder, done_bb);

    LLVMPositionBuilderAtEnd(builder, done_bb);
}
