/*
 * llvmgen/inline_list.h - Inline fast-path LLVM IR emitter for `list.push`.
 */

#ifndef AXON_LLVMGEN_INLINE_LIST_H
#define AXON_LLVMGEN_INLINE_LIST_H

#include <stdint.h>

#include <llvm-c/Core.h>

/*
 * Disjoint TBAA metadata tags for list header fields (`data`, `len`, `cap`)
 * versus list element storage (`elem`), letting LLVM hoist header loads out of
 * element-mutating loops without custom alias/range proofs. Elements that are numbers
 * and those that refer to a list, map or object are never the same memory either, so a
 * number stored in a row does not make LLVM load the row again. `elem` is for elements
 * of several parts, which may have both.
 */
typedef struct axon_list_tbaa_t {
    unsigned md_kind;
    LLVMValueRef data;
    LLVMValueRef len;
    LLVMValueRef cap;
    LLVMValueRef elem;
    LLVMValueRef elem_ref;
    LLVMValueRef elem_num;
} axon_list_tbaa_t;

void llvmgen_init_list_tbaa(LLVMContextRef ctx, axon_list_tbaa_t *out);
/* Tags `inst`, which loads or stores a whole list element of type `elem_ty`. */
void llvmgen_set_elem_tbaa(LLVMValueRef inst, LLVMTypeRef elem_ty, const axon_list_tbaa_t *tbaa);

static inline void llvmgen_set_tbaa(LLVMValueRef inst, unsigned md_kind, LLVMValueRef tag) {
    if (tag != nullptr) {
        LLVMSetMetadata(inst, md_kind, tag);
    }
}

/*
 * Emits an inline `list.push` capacity check:
 *   if (len >= cap) axon_list_reserve(lp, len + 1, elem_size, elem_align);
 *   data[len] = val;
 *   len = len + 1;
 *
 * Without `reserve_fn` the list has room for sure, and there is no check.
 *
 * Avoids calling into `axon_rt.c` on the common path where spare capacity exists,
 * keeping `data`, `len`, and `cap` visible to LLVM optimization passes.
 */
void llvmgen_emit_list_push(LLVMContextRef ctx, LLVMBuilderRef builder,
                            LLVMTypeRef hdr_ty, LLVMValueRef lp, LLVMTypeRef elem_ty,
                            uint64_t elem_size, uint64_t elem_align, LLVMValueRef val,
                            LLVMValueRef reserve_fn, LLVMTypeRef reserve_ty,
                            const axon_list_tbaa_t *tbaa);

#endif
