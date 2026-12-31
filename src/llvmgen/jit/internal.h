/*
 * llvmgen/jit/internal.h - Shared helpers for ORC LLJIT execution and
 * benchmarking.
 */

#ifndef AXON_LLVMGEN_JIT_INTERNAL_H
#define AXON_LLVMGEN_JIT_INTERNAL_H

#include "llvmgen/internal.h"

/* A function that linked code may use by its name. */
typedef struct lg_symbol_t {
    const char *name;
    void *address;
} lg_symbol_t;

/* Code in memory that is ready to run. */
typedef struct lg_linked_t {
    void *mem;
    size_t size;
    void *entry;
} lg_linked_t;

/* True if `bytes` are an object file that lg_link() takes. */
bool lg_can_link(const uint8_t *bytes, size_t size);

/*
 * Links objects with each other, the `known` functions, and those of the C library, and gives the
 * address of `entry`. Returns false if that needs more than this can do; LLVM may still do it.
 */
[[nodiscard]] bool lg_link(arena_t *arena, const llvmgen_obj_t *objs, size_t nobjs,
                           const lg_symbol_t *known, size_t nknown, const char *entry,
                           lg_linked_t *out);
void lg_unlink(lg_linked_t *linked);

/* Finds the functions of C libraries that `ir` calls. `*out` holds `*n` of them. */
[[nodiscard]] bool lg_find_c_fns(arena_t *arena, const ir_module_t *ir, lg_symbol_t **out,
                                 size_t *n, const char **err_out);

int lg_jit_run_exit_code(type_id_t ty, LLVMOrcExecutorAddress addr);
int lg_jit_cmp_u64(const void *a, const void *b);
int lg_jit_mute_stdout_begin(void);
void lg_jit_mute_stdout_end(int saved);
void lg_jit_call_entry_discard(type_id_t ty, bool is_wrapper, LLVMOrcExecutorAddress addr);

#endif
