/*
 * llvmgen/hotswap/internal.h - Shared state and helpers for ORC LLJIT
 * hot-swap sessions.
 */

#ifndef AXON_LLVMGEN_HOTSWAP_INTERNAL_H
#define AXON_LLVMGEN_HOTSWAP_INTERNAL_H

#include "llvmgen/hotswap.h"

#include <llvm-c/Core.h>
#include <llvm-c/Error.h>
#include <llvm-c/LLJIT.h>
#include <llvm-c/Orc.h>

#include "base/arena.h"
#include "base/blake3.h"
#include "ir/hash.h"
#include "ir/ir.h"
#include "llvmgen/internal.h"
#include "modules/loader.h"

typedef struct hs_slot_entry_t {
    char *sig_key;
    char *display_name;
    uint32_t slot_id;
    uint8_t hash[AXON_BLAKE3_OUT_LEN];
} hs_slot_entry_t;

typedef struct hs_loaded_hash_t {
    uint8_t hash[AXON_BLAKE3_OUT_LEN];
} hs_loaded_hash_t;

struct axon_hotswap_t {
    char *entry_path;
    bool use_cache;

    LLVMOrcLLJITRef jit;
    LLVMOrcJITDylibRef main_jd;

    uint32_t gen;
    uint32_t main_slot_id;
    char *main_sig_key;
    type_id_t main_return_type;
    bool main_uses_wrapper;

    hs_slot_entry_t *entries;
    size_t entries_len;
    size_t entries_cap;

    /* Content-addressed hashes already materialized in `main_jd`. */
    hs_loaded_hash_t *loaded;
    size_t loaded_len;
    size_t loaded_cap;

    /* One ResourceTracker per committed generation (kept alive until destroy). */
    LLVMOrcResourceTrackerRef *gen_rts;
    size_t gen_rts_len;
    size_t gen_rts_cap;

    /* Local user `.axon` files from the most recent successful load. */
    char **watch_paths;
    uint8_t (*watch_hashes)[AXON_BLAKE3_OUT_LEN]; /* of the text that was loaded */
    size_t watch_len;

    /* Heap-owned status strings returned in `axon_hotswap_stats_t`. */
    char *last_swapped;
    char *last_error;
};

typedef struct str_builder_t {
    char *buf;
    size_t len;
    size_t cap;
    bool oom;
} str_builder_t;

char *hs_dup_cstr(const char *s);
void hs_sb_append(str_builder_t *sb, const char *s, size_t n);
void hs_sb_cstr(str_builder_t *sb, const char *s);
void hs_set_err(axon_hotswap_t *hs, const char *msg);
void hs_set_err_buf(char *buf, size_t cap, const char *msg);
bool hs_read_file_into_arena(arena_t *arena, const char *path, str_t *out,
                             char *err_buf, size_t err_cap);
char *hs_build_fn_sig_key(const ir_module_t *ir, const ir_fn_t *fn, char **display_out);
/*
 * Tells reachable functions with the same key apart by their order and number,
 * as the versions of one function for several function arguments. With another
 * number of them there is no telling which is which: they get new slots, and
 * code that is running keeps the ones it had. False when out of memory.
 */
bool hs_number_same_keys(char **sig_keys, const bool *reachable, size_t nfns);
bool hs_hash_is_loaded(const axon_hotswap_t *hs, const uint8_t hash[AXON_BLAKE3_OUT_LEN]);
bool hs_record_loaded_hash(axon_hotswap_t *hs, const uint8_t hash[AXON_BLAKE3_OUT_LEN]);
hs_slot_entry_t *hs_find_entry(axon_hotswap_t *hs, const char *sig_key);
bool hs_register_slot_symbol(axon_hotswap_t *hs, uint32_t slot_id, char *err_buf, size_t err_cap);
void hs_collect_watch_paths(axon_hotswap_t *hs, const module_graph_t *mods);
bool hs_load_generation(axon_hotswap_t *hs, str_t entry_src, bool is_initial,
                        axon_hotswap_stats_t *stats_out, char *err_buf, size_t err_cap);

#endif
