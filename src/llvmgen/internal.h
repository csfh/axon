/*
 * llvmgen/internal.h - Private state and helpers shared by llvmgen modules.
 */

#ifndef AXON_LLVMGEN_INTERNAL_H
#define AXON_LLVMGEN_INTERNAL_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include <llvm-c/Core.h>
#include <llvm-c/Error.h>
#include <llvm-c/LLJIT.h>
#include <llvm-c/Orc.h>
#include <llvm-c/TargetMachine.h>

#include "base/arena.h"
#include "base/array.h"
#include "ir/ir.h"
#include "llvmgen/inline_list.h"
#include "llvmgen/llvmgen.h"

/* Per-module lowering state. */
/* Memory that holds a value for as long as its slot is not written again. */
typedef struct lg_place_t {
    LLVMValueRef addr; /* or NULL */
    ir_slot_id_t slot;
    uint32_t writes; /* to the slot before the value was read */
} lg_place_t;

typedef struct gen_t {
    arena_t *arena;
    const ir_module_t *ir;
    LLVMContextRef ctx;
    LLVMModuleRef mod;
    LLVMBuilderRef builder;

    /* One LLVM function and its LLVMFunctionType per ir_fn_t. */
    LLVMValueRef *fn_vals;
    LLVMTypeRef *fn_types;

    /* One named LLVM struct type (`axon.shape.<id>`) per shape. */
    LLVMTypeRef *shape_types;

    /* Arena-owned shape print metadata (shared with `print(shape)` and result printers). */
    llvmgen_shape_t *shape_descs;
    uint32_t nshape_descs;

    /* One constant `{ ptr, i64, ptr }` fat slice per deduplicated string pool entry. */
    LLVMValueRef *str_vals;
    uint32_t str_counter;

    /* Lazily declared @llvm.trap() intrinsic. */
    LLVMValueRef trap_fn;
    LLVMTypeRef trap_ty;

    /* Lazily initialized TBAA metadata tags for list headers vs elements. */
    axon_list_tbaa_t list_tbaa;
    bool has_list_tbaa;

    /* Lazily created host data layout for IR_ALLOC/list/strbuf size/align (never mutates mod). */
    LLVMTargetMachineRef alloc_tm;
    LLVMTargetDataRef alloc_dl;

    /* Current function being emitted. */
    const ir_fn_t *fn;
    LLVMValueRef cur_fn;
    LLVMValueRef *slots;         /* alloca per frame slot (or NULL if unused) */
    bool *slot_is_ptr;           /* true ONLY for synthetic IR_ALLOC i64/shape ptr slots */
    LLVMValueRef *vals;          /* LLVMValueRef per ir_val_t in current function */
    lg_place_t *places;          /* where each value was read from */
    uint32_t *slot_writes;       /* how often each slot was written so far */
    LLVMBasicBlockRef *blocks;   /* one LLVM basic block per ir_block_t */
    bool rc_by_call;             /* counts are changed by calls in the current block */
    array_t(uint32_t) region_ids;
    array_t(LLVMValueRef) region_allocas;
    array_t(uint32_t) join_frame_ids;
    array_t(LLVMValueRef) join_frame_allocas;
    LLVMValueRef strbuf_alloca;  /* entry-block axon_strbuf_t (when fn has IR_STR_BUILD) */
    LLVMValueRef strlen_alloca;  /* entry-block i64 out-len (when fn has IR_STR_BUILD) */
    LLVMValueRef texts_alloca;   /* for the parts of an IR_STR_BUILD of more than two texts */
    type_id_t *c_types;          /* of each value, or NULL until a call to C needs them */
    LLVMValueRef *c_homes;       /* per slot, what C gets the address of, or NULL */
    array_t(LLVMValueRef) c_rooms; /* for texts passed to C: the n-th one of any call */
    LLVMValueRef rows_alloca; /* where IR_ROWS_FIND gets its table from the runtime */
    LLVMValueRef main_result;    /* `<main>` result alloca when non-unit */
    LLVMBasicBlockRef main_exit;
    bool main_has_return;

    /* Per-function object emission mode (uses `axon.h.<hex>` symbols, omits `main.exit`). */
    bool per_fn_mode;
    bool hotswap_mode;
    const uint8_t (*fn_hashes)[AXON_BLAKE3_OUT_LEN];
    const uint32_t *fn_slots;

    /* Failure state. */
    bool oom;
    const char *error;
} gen_t;


[[gnu::format(printf, 2, 3)]]
const char *lg_fmt_error(arena_t *arena, const char *fmt, ...);
[[gnu::format(printf, 2, 3)]]
void lg_fail(gen_t *g, const char *fmt, ...);
const char *lg_take_llvm_error(arena_t *arena, LLVMErrorRef err, const char *prefix);
typedef struct lg_map_layout_t {
    uint64_t key_sz;
    uint64_t key_al;
    uint64_t val_sz;
    uint64_t val_al;
    uint64_t entry_al;
    uint64_t key_off;
    uint64_t val_off;
    uint64_t entry_sz;
} lg_map_layout_t;

unsigned lg_type_bits(type_id_t id);
LLVMTypeRef lg_llvm_list_header_type(LLVMContextRef ctx);
LLVMTypeRef lg_llvm_map_header_type(LLVMContextRef ctx);
lg_map_layout_t lg_compute_map_layout_raw(LLVMContextRef ctx, const type_table_t *types,
                                          const shape_info_array_t *shapes, uint32_t nshapes,
                                          type_id_t map_ty);
LLVMTypeRef lg_llvm_type_of_raw(LLVMContextRef ctx, const type_table_t *types,
                                const shape_info_array_t *shapes, type_id_t id);
void lg_llvm_type_size_align(LLVMTypeRef t, uint64_t *size_out, uint64_t *align_out);
LLVMTypeRef lg_llvm_sum_type_of_raw(LLVMContextRef ctx, const type_table_t *types,
                                    const shape_info_array_t *shapes, uint32_t nshapes,
                                    type_id_t id);
LLVMTypeRef lg_llvm_type_of(gen_t *g, type_id_t id);
void lg_emit_trap_if(gen_t *g, LLVMValueRef cond, const char *reason);
LLVMValueRef lg_get_rt_fn(LLVMModuleRef mod, LLVMContextRef ctx, const char *name,
                          LLVMTypeRef ret_ty, LLVMTypeRef *params, unsigned nparams,
                          LLVMTypeRef *fn_ty_out);
/* Tells LLVM that a parameter or the result `at`, or what `load` reads, is a list or map. */
void lg_add_ref_attrs(gen_t *g, LLVMValueRef fn, LLVMAttributeIndex at, type_id_t type);
void lg_add_ref_metadata(gen_t *g, LLVMValueRef load, type_id_t type);
void lg_add_fn_attr(gen_t *g, LLVMValueRef fn, const char *name);
LLVMValueRef lg_get_rt_helper(LLVMModuleRef mod, LLVMContextRef ctx, const char *name,
                              LLVMTypeRef *params, unsigned nparams, LLVMTypeRef *fn_ty_out);
bool lg_run_passes(arena_t *arena, llvmgen_result_t *res, const char *pipeline,
                   LLVMTargetMachineRef tm);
/* Emits what AOT `main(argc, argv)` does first: runtime setup and program arguments. */
void lg_emit_aot_init(LLVMContextRef ctx, LLVMModuleRef mod, LLVMBuilderRef builder,
                      LLVMValueRef main_fn);
/* The type of C `int main(int, char **)`. */
LLVMTypeRef lg_c_main_type(LLVMContextRef ctx);
bool lg_emit_main_value_printer(arena_t *arena, llvmgen_result_t *res,
                                const char *target_fn_name, const char *fn_name,
                                bool returns_i32, bool print_it);
bool lg_type_is_rc_cap_raw(const type_table_t *types, const shape_info_array_t *shapes,
                          type_id_t *const *sft, type_id_t tid, uint32_t depth);
void lg_emit_rc_op_raw(LLVMContextRef ctx, LLVMModuleRef mod, LLVMBuilderRef builder,
                       const type_table_t *types, const shape_info_array_t *shapes,
                       type_id_t *const *sft, type_id_t ty, LLVMValueRef val,
                       bool is_retain);
/* The same where the builder of `g` is, in the way that is best for the block. */
void lg_emit_rc_op(gen_t *g, type_id_t ty, LLVMValueRef val, bool is_retain);
/* The type of axon_text_t of the runtime. */
LLVMTypeRef lg_llvm_text_type(LLVMContextRef ctx);
/* How many parts the string that `in` builds has if all are texts, or else 0. */
uint32_t lg_text_parts(const ir_fn_t *fn, const ir_inst_t *in);
/* Sets up LLVM for this machine, once. Any thread may call it. */
void lg_init_native_target(void);
/*
 * What this machine's CPU, called `cpu`, has, and how to use it well where LLVM does not
 * know. Released with LLVMDisposeMessage().
 */
char *lg_cpu_features(const char *cpu);
/* Defines the C functions that `ir` calls. */
bool lg_define_c_fns(arena_t *arena, LLVMOrcLLJITRef jit, LLVMOrcJITDylibRef jd,
                     const ir_module_t *ir, const char **err_out);
bool lg_create_jit_with_rt(arena_t *arena, LLVMOrcLLJITRef *jit_out,
                           LLVMOrcJITDylibRef *jd_out, const char **err_out);
/*
 * With `once`, all of the module is code that runs once: it is made into an object faster, unless
 * there is a loop in it.
 */
bool lg_emit_module_to_bytes(arena_t *arena, llvmgen_result_t *res,
                             const char *pipeline, bool once,
                             const uint8_t **out_bytes, size_t *out_size,
                             axon_profile_t *prof);

/* ops.c */
LLVMValueRef lg_emit_eq(gen_t *g, LLVMValueRef lhs, LLVMValueRef rhs, type_id_t ty, bool negate);
LLVMValueRef lg_emit_cast(gen_t *g, LLVMValueRef val, type_id_t src, type_id_t dst);
/* The function `fn` of `a`, and of `b` if it takes two, both of `type`. */
LLVMValueRef lg_emit_math(gen_t *g, math_fn_t fn, type_id_t type, LLVMValueRef a, LLVMValueRef b);
LLVMValueRef lg_emit_binary_op(gen_t *g, token_kind_t op, LLVMValueRef lhs, LLVMValueRef rhs,
                               type_id_t ty);
LLVMValueRef lg_emit_unary_op(gen_t *g, token_kind_t op, LLVMValueRef val, type_id_t ty);

/* Whether the `n` bytes at `x` and at `y` are the same. */
LLVMValueRef lg_emit_same_bytes(LLVMModuleRef mod, LLVMBuilderRef b, LLVMValueRef x,
                                LLVMValueRef y, LLVMValueRef n);

/* emit/text.c. Whether `text` is the constant `str_id`. */
LLVMValueRef lg_emit_text_is(gen_t *g, LLVMValueRef text, uint32_t str_id);
/*
 * Ends block `b` with a switch if it and those it goes on to compare one slot with one constant
 * after the other. Marks the others in `skip`. False if there is no such chain.
 */
bool lg_emit_switch(gen_t *g, const ir_fn_t *fn, size_t b, const uint32_t *npreds, bool *skip);

/* order.c */
LLVMValueRef lg_emit_before(gen_t *g, LLVMValueRef lhs, LLVMValueRef rhs, type_id_t ty);

/*
 * print/fmt.c. Adds `val` to the string buffer `sb`, as print() shows it or, when `json` is
 * not TYPE_NONE, as JSON. It then is the type of `value` in std/json, which holds JSON.
 */
void lg_emit_fmt_value(arena_t *arena, LLVMContextRef ctx, LLVMModuleRef mod,
                       LLVMBuilderRef builder, LLVMValueRef sb,
                       const type_table_t *types, const llvmgen_shape_t *shapes,
                       uint32_t nshapes, type_id_t ty, LLVMValueRef val,
                       bool quote_str, type_id_t json, const char **err_out,
                       bool *oom_out);
void lg_emit_print_value(arena_t *arena, LLVMContextRef ctx, LLVMModuleRef mod,
                         LLVMBuilderRef builder, const type_table_t *types,
                         const llvmgen_shape_t *shapes, uint32_t nshapes,
                         type_id_t ty, LLVMValueRef val, const char **err_out,
                         bool *oom_out);


/* Shared helpers across `src/llvmgen/emit/`. */
#include "axon_rt.h"
static constexpr size_t AXON_REGION_ABI_SIZE =
    ((sizeof(axon_region_t) + alignof(max_align_t) - 1) / alignof(max_align_t)) *
    alignof(max_align_t);
static constexpr size_t AXON_JOIN_FRAME_ABI_SIZE =
    ((sizeof(axon_join_frame_t) + alignof(max_align_t) - 1) / alignof(max_align_t)) *
    alignof(max_align_t);
LLVMTypeRef lg_llvm_str_type(LLVMContextRef ctx);
LLVMTypeRef lg_llvm_strbuf_type(LLVMContextRef ctx);
/* Makes the text at `sb`, which is of that type, empty: it starts in its own room. */
void lg_emit_strbuf_open(LLVMContextRef ctx, LLVMBuilderRef builder, LLVMValueRef sb);
LLVMTypeRef lg_llvm_closure_type(LLVMContextRef ctx);
LLVMTypeRef lg_build_env_type(gen_t *g, const ir_fn_t *target);
void lg_begin_env(gen_t *g, LLVMBuilderRef b, LLVMTypeRef env_ty, LLVMValueRef env);
LLVMValueRef lg_env_field(gen_t *g, LLVMBuilderRef b, LLVMTypeRef env_ty, LLVMValueRef env,
                          uint32_t c, const char *name);
LLVMValueRef lg_get_env_drop_fn(gen_t *g, uint32_t target_id);
LLVMValueRef lg_get_env_copy_fn(gen_t *g, uint32_t target_id);
void lg_emit_one_side(gen_t *g, const ir_inst_t *in);
void lg_emit_copies(gen_t *g, const ir_inst_t *in);
LLVMValueRef lg_emit_own(gen_t *g, LLVMBuilderRef b, type_id_t type, LLVMValueRef val);
LLVMValueRef lg_emit_sync(gen_t *g, const ir_inst_t *in);

/* Emits an IR_CCALL (emit/c.c). Returns its result, a call without a value for unit. */
LLVMValueRef lg_emit_ccall(gen_t *g, const ir_inst_t *in);
LLVMValueRef lg_emit_c_load(gen_t *g, const ir_inst_t *in);
void lg_emit_c_store(gen_t *g, const ir_inst_t *in);
LLVMValueRef lg_emit_c_member(gen_t *g, const ir_inst_t *in);
LLVMValueRef lg_emit_c_fn(gen_t *g, const ir_inst_t *in);
LLVMValueRef lg_get_val_drop_fn(gen_t *g, type_id_t ty);
LLVMValueRef lg_get_val_retain_fn(gen_t *g, type_id_t ty);
LLVMValueRef lg_get_map_drop_fn(gen_t *g, type_id_t map_ty);
LLVMValueRef lg_get_map_key_hash_fn(gen_t *g, type_id_t key_ty);
LLVMValueRef lg_get_map_key_eq_fn(gen_t *g, type_id_t key_ty);
LLVMValueRef lg_get_map_find_fn(gen_t *g, type_id_t map_ty);
LLVMValueRef lg_get_map_put_fn(gen_t *g, type_id_t map_ty);
LLVMValueRef lg_get_map_remove_fn(gen_t *g, type_id_t map_ty);
bool lg_emit_map_inst(gen_t *g, const ir_inst_t *in, LLVMValueRef *out_val);
uint64_t lg_type_hash(const gen_t *g, type_id_t tid);
uint64_t lg_type_max_leaf_size(gen_t *g, type_id_t ty);
LLVMValueRef lg_get_task_runner(gen_t *g, uint32_t target_id);
LLVMValueRef lg_decode_leaf_into_type(gen_t *g, type_id_t dst_ty,
                                      LLVMValueRef buf_ptr, LLVMValueRef hash_val);
LLVMValueRef lg_get_closure_thunk(gen_t *g, uint32_t target_id, type_id_t closure_ty);
void lg_build_trap(gen_t *g);
LLVMValueRef lg_get_str_const(gen_t *g, uint32_t str_id);
LLVMValueRef lg_get_list_drop_fn(gen_t *g, type_id_t list_ty);
LLVMValueRef lg_find_region_alloca(const gen_t *g, uint32_t scope_id);
LLVMValueRef lg_find_join_frame_alloca(const gen_t *g, uint32_t frame_id);
LLVMTargetDataRef lg_get_alloc_datalayout(gen_t *g);
LLVMValueRef lg_idx_to_i64(gen_t *g, LLVMValueRef idx, type_id_t idx_ty);
/* Whether a function gets the address of an argument, as copying it at each call
 * takes time. The function must not write there, and the caller only later. */
bool lg_passes_address(gen_t *g, type_id_t type);
LLVMValueRef lg_entry_alloca(gen_t *g, LLVMTypeRef ty, const char *name);
LLVMTypeRef lg_build_fn_type(gen_t *g, const ir_fn_t *fn);
bool lg_declare_fn(gen_t *g, const ir_fn_t *fn);
bool lg_emit_heap_inst(gen_t *g, const ir_fn_t *fn, const ir_inst_t *in, LLVMValueRef *out_val);
void lg_emit_ir_inst(gen_t *g, const ir_inst_t *in);
void lg_emit_fn(gen_t *g, const ir_fn_t *fn);
bool lg_init_shapes(gen_t *g);

#endif

