/*
 * llvmgen/inline_rc.h - Inline fast-path LLVM IR emitter for RC retain/release.
 */

#ifndef AXON_LLVMGEN_INLINE_RC_H
#define AXON_LLVMGEN_INLINE_RC_H

#include <llvm-c/Core.h>

/*
 * Emits an inline retain/release fast path for `owner` (an opaque pointer that
 * may be NULL).
 *
 * Without an owner (static literals and region values) there is nothing to do. The count
 * is updated in place, and atomically only while tasks run (`axon_rt_rc_mode`). While updates
 * are being counted, `slow_fn(owner)` does it: `axon_rc_retain` or `axon_rc_release`.
 *
 * With `by_call` that function always does it. This is a little slower, but LLVM takes a long
 * time for a function with hundreds of the other kind.
 */
void llvmgen_emit_rc_update(LLVMContextRef ctx, LLVMModuleRef mod, LLVMBuilderRef builder,
                            LLVMValueRef owner, bool is_retain, LLVMValueRef slow_fn,
                            LLVMTypeRef slow_ty, bool by_call);

#endif
