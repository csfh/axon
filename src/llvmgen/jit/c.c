/*
 * llvmgen/jit/c.c - The C functions that a program calls: where its libraries are, and for running
 * it right here, where the functions are.
 */

#include "llvmgen/jit/internal.h"

#include <string.h>

#include "cheader/cheader.h"

/* For each C function of `ir`, whether the program calls it. NULL when out of memory. */
static bool *find_used(arena_t *arena, const ir_module_t *ir) {
    bool *used = arena_alloc_zeroed(arena, (ir->c->fns.len + 1) * sizeof *used);
    for (size_t f = 0; f < ir->fns.len && used != nullptr; f++) {
        const ir_fn_t *fn = &ir->fns.items[f];
        for (size_t i = 0; i < fn->insts.len; i++) {
            if (fn->insts.items[i].op == IR_CCALL) {
                used[fn->insts.items[i].ccall.fn] = true;
            }
        }
    }
    return used;
}

bool llvmgen_c_libs(arena_t *arena, const ir_module_t *ir, llvmgen_libs_t *out) {
    *out = (llvmgen_libs_t){0};
    if (ir->c == nullptr) {
        return true;
    }
    const bool *used = find_used(arena, ir);
    bool *seen = arena_alloc_zeroed(arena, (ir->c->headers.len + 1) * sizeof *seen);
    if (used == nullptr || seen == nullptr) {
        return false;
    }
    for (size_t i = 0; i < ir->c->fns.len; i++) {
        uint32_t at = ir->c->fns.items[i].header;
        const c_header_t *header = &ir->c->headers.items[at];
        for (uint32_t k = 0; used[i] && !seen[at] && k < header->nlibs; k++) {
            if (!array_push(arena, out, header->libs[k])) {
                return false;
            }
        }
        seen[at] = seen[at] || used[i];
    }
    return true;
}

bool lg_define_c_fns(arena_t *arena, LLVMOrcLLJITRef jit, LLVMOrcJITDylibRef jd,
                     const ir_module_t *ir, const char **err_out) {
    if (ir == nullptr || ir->c == nullptr) {
        return true;
    }
    size_t n = ir->c->fns.len;
    const bool *used = find_used(arena, ir);
    void **addresses = arena_alloc_zeroed(arena, (n + 1) * sizeof *addresses);
    LLVMOrcCSymbolMapPair *pairs = arena_alloc_zeroed(arena, (n + 1) * sizeof *pairs);
    if (used == nullptr || addresses == nullptr || pairs == nullptr) {
        *err_out = "out of memory";
        return false;
    }
    if (!c_load_fns(arena, ir->c, used, addresses, err_out)) {
        return false;
    }
    size_t len = 0;
    for (size_t i = 0; i < n; i++) {
        if (used[i]) {
            /* Weak, as an earlier version of a program that is watched may have it too. */
            pairs[len++] = (LLVMOrcCSymbolMapPair){
                .Name = LLVMOrcLLJITMangleAndIntern(jit, ir->c->fns.items[i].symbol),
                .Sym = {.Address = (LLVMOrcExecutorAddress)(uintptr_t)addresses[i],
                        .Flags = {.GenericFlags = LLVMJITSymbolGenericFlagsExported |
                                                  LLVMJITSymbolGenericFlagsWeak}},
            };
        }
    }
    LLVMErrorRef err =
        len == 0 ? nullptr : LLVMOrcJITDylibDefine(jd, LLVMOrcAbsoluteSymbols(pairs, len));
    if (err != nullptr) {
        *err_out = lg_take_llvm_error(arena, err, "failed to define the functions of C");
        return false;
    }
    return true;
}
