/*
 * llvmgen/hotswap.h - Erlang-style per-function ORC LLJIT hot-swap engine.
 *
 * Overview
 * --------
 * Maintains a long-lived `LLVMOrcLLJITRef` plus a stable mapping from
 * specialization signature keys (`<name>(<param_types>)-><ret_type>`) to
 * address-stable runtime dispatch slots (`@axon.slot.<slot_id>` backed by
 * `runtime/axon_rt_hotswap.c`).
 *
 * Generation lifetime policy (v1)
 * -------------------------------
 * Each reload compiles only functions whose hot-swap hash changed (or brand-new
 * specializations), loads unseen `axon.h.<64-hex>` objects into a fresh
 * `LLVMOrcResourceTrackerRef`, verifies every symbol lookup succeeds, stores
 * new helper slots first, and finally flips updated existing slots with
 * `memory_order_release`. Prior generations remain mapped until
 * `axon_hotswap_destroy()` so in-flight stack frames (including deep recursion)
 * always finish safely on their original code.
 */

#ifndef AXON_LLVMGEN_HOTSWAP_H
#define AXON_LLVMGEN_HOTSWAP_H

#include <stddef.h>
#include <stdint.h>

#include "base/str.h"
#include "types/types.h"

typedef struct axon_hotswap_t axon_hotswap_t;

/* Statistics and diagnostics populated by `axon_hotswap_create` / `axon_hotswap_reload`. */
typedef struct axon_hotswap_stats_t {
    uint32_t gen;
    uint32_t swapped;
    uint32_t added;
    uint32_t unchanged;
    uint32_t cache_hits;
    uint32_t cache_misses;
    double elapsed_ms;
    /* Comma-separated names of swapped functions (heap-owned by `axon_hotswap_t`). */
    const char *swapped_names;
    /* Error diagnostic on failure (heap-owned by `axon_hotswap_t`). */
    const char *error;
} axon_hotswap_stats_t;

/*
 * Creates a hot-swap session and compiles generation 0 from `entry_path`.
 * When `entry_src.ptr == NULL`, reads `entry_path` from disk.
 * Returns NULL on failure and writes a diagnostic into `err_buf` (up to
 * `err_cap` bytes, when non-NULL and `err_cap > 0`).
 */
axon_hotswap_t *axon_hotswap_create(const char *entry_path, str_t entry_src,
                                    bool use_cache, axon_hotswap_stats_t *stats_out,
                                    char *err_buf, size_t err_cap);

/*
 * Reloads `entry_path` (or `entry_src` when `entry_src.ptr != NULL`) as the
 * next generation. On any lex/parse/check/lower/verify/compile/load/signature
 * error, leaves ALL running slots untouched and returns false with
 * `stats_out->error` populated.
 */
bool axon_hotswap_reload(axon_hotswap_t *hs, str_t entry_src,
                         axon_hotswap_stats_t *stats_out);

/* Returns the stable dispatch slot id for the first function matching `name`, or AXON_FN_SLOT_NONE. */
uint32_t axon_hotswap_find_slot(const axon_hotswap_t *hs, const char *name);

/* Executes `<main>` through its dispatch slot and returns its inferred exit code. */
bool axon_hotswap_run_main(axon_hotswap_t *hs, int *exit_code_out,
                           char *err_buf, size_t err_cap);

/* Current local user `.axon` file paths to watch (excludes embedded stdlib). */
const char *const *axon_hotswap_watch_paths(const axon_hotswap_t *hs, size_t *count_out);

/* Whether a watched file has another text now than when it was loaded, as after an edit while
 * that was compiled. Not for a file that cannot be read. */
bool axon_hotswap_is_stale(const axon_hotswap_t *hs);

/* Disposes all generations, resource trackers, ORC LLJIT, and heap state. */
void axon_hotswap_destroy(axon_hotswap_t *hs);

#endif
