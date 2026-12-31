/*
 * llvmgen/inline_list.c - Inline fast-path LLVM IR emitter for `list.push`.
 */

#include "llvmgen/inline_list.h"

#include <string.h>

/* What is tagged with a kind may be the same memory as what has a kind above or below it. */
static LLVMMetadataRef make_kind(LLVMContextRef ctx, LLVMMetadataRef above, const char *name) {
    LLVMMetadataRef ops[3] = {
        LLVMMDStringInContext2(ctx, name, strlen(name)),
        above,
        LLVMValueAsMetadata(LLVMConstInt(LLVMInt64TypeInContext(ctx), 0, 0)),
    };
    return LLVMMDNodeInContext2(ctx, ops, 3);
}

static LLVMValueRef make_tag(LLVMContextRef ctx, LLVMMetadataRef kind) {
    LLVMMetadataRef ops[3] = {
        kind,
        kind,
        LLVMValueAsMetadata(LLVMConstInt(LLVMInt64TypeInContext(ctx), 0, 0)),
    };
    return LLVMMetadataAsValue(ctx, LLVMMDNodeInContext2(ctx, ops, 3));
}

void llvmgen_init_list_tbaa(LLVMContextRef ctx, axon_list_tbaa_t *out) {
    const char *root_name = "axon.tbaa";
    LLVMMetadataRef root_ops[1] = {LLVMMDStringInContext2(ctx, root_name, strlen(root_name))};
    LLVMMetadataRef root = LLVMMDNodeInContext2(ctx, root_ops, 1);
    out->md_kind = LLVMGetMDKindIDInContext(ctx, "tbaa", 4);
    out->data = make_tag(ctx, make_kind(ctx, root, "axon.list.data"));
    out->len = make_tag(ctx, make_kind(ctx, root, "axon.list.len"));
    out->cap = make_tag(ctx, make_kind(ctx, root, "axon.list.cap"));
    LLVMMetadataRef elem = make_kind(ctx, root, "axon.list.elem");
    out->elem = make_tag(ctx, elem);
    out->elem_ref = make_tag(ctx, make_kind(ctx, elem, "axon.list.elem.ref"));
    out->elem_num = make_tag(ctx, make_kind(ctx, elem, "axon.list.elem.num"));
}

void llvmgen_set_elem_tbaa(LLVMValueRef inst, LLVMTypeRef elem_ty, const axon_list_tbaa_t *tbaa) {
    LLVMTypeKind kind = LLVMGetTypeKind(elem_ty);
    bool is_num = kind == LLVMIntegerTypeKind || kind == LLVMFloatTypeKind ||
                  kind == LLVMDoubleTypeKind;
    llvmgen_set_tbaa(inst, tbaa->md_kind,
                     kind == LLVMPointerTypeKind ? tbaa->elem_ref
                     : is_num                    ? tbaa->elem_num
                                                 : tbaa->elem);
}

void llvmgen_emit_list_push(LLVMContextRef ctx, LLVMBuilderRef builder,
                            LLVMTypeRef hdr_ty, LLVMValueRef lp, LLVMTypeRef elem_ty,
                            uint64_t elem_size, uint64_t elem_align, LLVMValueRef val,
                            LLVMValueRef reserve_fn, LLVMTypeRef reserve_ty,
                            const axon_list_tbaa_t *tbaa) {
    LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(ctx, 0);
    LLVMTypeRef i64_ty = LLVMInt64TypeInContext(ctx);
    LLVMBasicBlockRef cur_bb = LLVMGetInsertBlock(builder);
    LLVMValueRef cur_fn = LLVMGetBasicBlockParent(cur_bb);

    LLVMValueRef lenp = LLVMBuildStructGEP2(builder, hdr_ty, lp, 1, "lenp");
    LLVMValueRef len = LLVMBuildLoad2(builder, i64_ty, lenp, "len");
    if (tbaa != nullptr) {
        llvmgen_set_tbaa(len, tbaa->md_kind, tbaa->len);
    }
    LLVMValueRef need = LLVMBuildAdd(builder, len, LLVMConstInt(i64_ty, 1, 0), "need");

    if (reserve_fn != nullptr) {
        LLVMValueRef capp = LLVMBuildStructGEP2(builder, hdr_ty, lp, 2, "capp");
        LLVMValueRef cap = LLVMBuildLoad2(builder, i64_ty, capp, "cap");
        if (tbaa != nullptr) {
            llvmgen_set_tbaa(cap, tbaa->md_kind, tbaa->cap);
        }
        LLVMValueRef full = LLVMBuildICmp(builder, LLVMIntSGE, len, cap, "lfull");
        LLVMBasicBlockRef grow_bb = LLVMAppendBasicBlockInContext(ctx, cur_fn, "list.grow");
        LLVMBasicBlockRef store_bb = LLVMAppendBasicBlockInContext(ctx, cur_fn, "list.store");
        LLVMValueRef br = LLVMBuildCondBr(builder, full, grow_bb, store_bb);
        LLVMTypeRef i32_ty = LLVMInt32TypeInContext(ctx);
        LLVMMetadataRef weights[3] = {
            LLVMMDStringInContext2(ctx, "branch_weights", 14),
            LLVMValueAsMetadata(LLVMConstInt(i32_ty, 1, 0)),
            LLVMValueAsMetadata(LLVMConstInt(i32_ty, 2000, 0)),
        };
        LLVMSetMetadata(br, LLVMGetMDKindIDInContext(ctx, "prof", 4),
                        LLVMMetadataAsValue(ctx, LLVMMDNodeInContext2(ctx, weights, 3)));

        LLVMPositionBuilderAtEnd(builder, grow_bb);
        LLVMValueRef rargs[4] = {
            lp,
            need,
            LLVMConstInt(i64_ty, elem_size, 0),
            LLVMConstInt(i64_ty, elem_align, 0),
        };
        LLVMBuildCall2(builder, reserve_ty, reserve_fn, rargs, 4, "");
        LLVMBuildBr(builder, store_bb);

        LLVMPositionBuilderAtEnd(builder, store_bb);
    }
    LLVMValueRef data = LLVMBuildLoad2(
        builder, ptr_ty, LLVMBuildStructGEP2(builder, hdr_ty, lp, 0, "dp"), "data");
    LLVMValueRef ep = LLVMBuildGEP2(builder, elem_ty, data, &len, 1, "ep");
    LLVMValueRef st_el = LLVMBuildStore(builder, val, ep);
    LLVMValueRef st_len = LLVMBuildStore(builder, need, lenp);
    if (tbaa != nullptr) {
        llvmgen_set_tbaa(data, tbaa->md_kind, tbaa->data);
        llvmgen_set_elem_tbaa(st_el, elem_ty, tbaa);
        llvmgen_set_tbaa(st_len, tbaa->md_kind, tbaa->len);
    }
}
