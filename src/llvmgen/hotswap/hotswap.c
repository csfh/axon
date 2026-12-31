/*
 * llvmgen/hotswap/hotswap.c - Public lifecycle and `<main>` execution
 * entry points for ORC LLJIT hot-swap sessions.
 */

#include "llvmgen/hotswap/internal.h"

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/time.h"
#include "cache/cache.h"
#include "ir/lower.h"
#include "ir/region.h"
#include "types/check.h"
#include "axon_rt.h"

axon_hotswap_t *axon_hotswap_create(const char *entry_path, str_t entry_src,
                                    bool use_cache, axon_hotswap_stats_t *stats_out,
                                    char *err_buf, size_t err_cap) {
    if (entry_path == nullptr || entry_path[0] == '\0') {
        hs_set_err_buf(err_buf, err_cap, "empty entry path");
        return nullptr;
    }
    axon_hotswap_t *hs = calloc(1, sizeof *hs);
    if (hs == nullptr) {
        hs_set_err_buf(err_buf, err_cap, "out of memory");
        return nullptr;
    }
    hs->entry_path = hs_dup_cstr(entry_path);
    hs->use_cache = use_cache;
    hs->main_slot_id = AXON_FN_SLOT_NONE;

    arena_t *tmp = arena_create(4096);
    if (tmp == nullptr || hs->entry_path == nullptr) {
        if (tmp != nullptr) arena_destroy(tmp);
        axon_hotswap_destroy(hs);
        hs_set_err_buf(err_buf, err_cap, "out of memory");
        return nullptr;
    }
    const char *jerr = nullptr;
    if (!lg_create_jit_with_rt(tmp, &hs->jit, &hs->main_jd, &jerr)) {
        hs_set_err_buf(err_buf, err_cap, jerr != nullptr ? jerr : "failed to create ORC LLJIT");
        arena_destroy(tmp);
        axon_hotswap_destroy(hs);
        return nullptr;
    }
    arena_destroy(tmp);

    char local_err[512] = {0};
    if (!hs_load_generation(hs, entry_src, true, stats_out, local_err, sizeof local_err)) {
        hs_set_err_buf(err_buf, err_cap, local_err);
        axon_hotswap_destroy(hs);
        return nullptr;
    }
    return hs;
}

bool axon_hotswap_reload(axon_hotswap_t *hs, str_t entry_src,
                         axon_hotswap_stats_t *stats_out) {
    if (hs == nullptr) {
        return false;
    }
    char local_err[512] = {0};
    if (!hs_load_generation(hs, entry_src, false, stats_out, local_err, sizeof local_err)) {
        hs_set_err(hs, local_err);
        if (stats_out != nullptr) {
            *stats_out = (axon_hotswap_stats_t){
                .gen = hs->gen,
                .error = hs->last_error,
            };
        }
        return false;
    }
    return true;
}

uint32_t axon_hotswap_find_slot(const axon_hotswap_t *hs, const char *name) {
    if (hs == nullptr || name == nullptr) {
        return AXON_FN_SLOT_NONE;
    }
    for (size_t i = 0; i < hs->entries_len; i++) {
        if (strcmp(hs->entries[i].display_name, name) == 0) {
            return hs->entries[i].slot_id;
        }
    }
    return AXON_FN_SLOT_NONE;
}

bool axon_hotswap_run_main(axon_hotswap_t *hs, int *exit_code_out,
                           char *err_buf, size_t err_cap) {
    if (hs == nullptr || hs->main_slot_id == AXON_FN_SLOT_NONE) {
        hs_set_err_buf(err_buf, err_cap, "hot-swap session has no <main> slot");
        return false;
    }
    void *fn_ptr = axon_fn_slot_load(hs->main_slot_id);
    if (fn_ptr == nullptr) {
        hs_set_err_buf(err_buf, err_cap, "hot-swap <main> slot is null");
        return false;
    }
    int code = 0;
    type_id_t ty = hs->main_return_type;
    if (hs->main_uses_wrapper) {
        void (*fn)(void) = (void (*)(void))(uintptr_t)fn_ptr;
        fn();
        fflush(stdout);
        code = ty == TYPE_UNIT ? 0 : 1;
        if (axon_take_err_exit()) code = 1;
        if (exit_code_out != nullptr) *exit_code_out = code;
        return true;
    }
    switch (ty) {
    case TYPE_UNIT: {
        void (*fn)(void) = (void (*)(void))(uintptr_t)fn_ptr;
        fn();
        code = 0;
        break;
    }
    case TYPE_I8: {
        int8_t (*fn)(void) = (int8_t (*)(void))(uintptr_t)fn_ptr;
        code = (int)((uint64_t)(int64_t)fn() & 0xFFu);
        break;
    }
    case TYPE_I16: {
        int16_t (*fn)(void) = (int16_t (*)(void))(uintptr_t)fn_ptr;
        code = (int)((uint64_t)(int64_t)fn() & 0xFFu);
        break;
    }
    case TYPE_I32: {
        int32_t (*fn)(void) = (int32_t (*)(void))(uintptr_t)fn_ptr;
        code = (int)((uint64_t)(int64_t)fn() & 0xFFu);
        break;
    }
    case TYPE_I64: {
        int64_t (*fn)(void) = (int64_t (*)(void))(uintptr_t)fn_ptr;
        code = (int)((uint64_t)fn() & 0xFFu);
        break;
    }
    case TYPE_UI8: {
        uint8_t (*fn)(void) = (uint8_t (*)(void))(uintptr_t)fn_ptr;
        code = (int)(fn() & 0xFFu);
        break;
    }
    case TYPE_UI16: {
        uint16_t (*fn)(void) = (uint16_t (*)(void))(uintptr_t)fn_ptr;
        code = (int)(fn() & 0xFFu);
        break;
    }
    case TYPE_UI32: {
        uint32_t (*fn)(void) = (uint32_t (*)(void))(uintptr_t)fn_ptr;
        code = (int)(fn() & 0xFFu);
        break;
    }
    case TYPE_UI64: {
        uint64_t (*fn)(void) = (uint64_t (*)(void))(uintptr_t)fn_ptr;
        code = (int)(fn() & 0xFFu);
        break;
    }
    case TYPE_BOOL: {
        uint8_t (*fn)(void) = (uint8_t (*)(void))(uintptr_t)fn_ptr;
        (void)fn();
        code = 1;
        break;
    }
    case TYPE_F32: {
        float (*fn)(void) = (float (*)(void))(uintptr_t)fn_ptr;
        (void)fn();
        code = 1;
        break;
    }
    case TYPE_F64: {
        double (*fn)(void) = (double (*)(void))(uintptr_t)fn_ptr;
        (void)fn();
        code = 1;
        break;
    }
    default: {
        /* For str/list/shape return types, release any RC-owned return value via glue or skip. */
        if (type_is_str_like(ty)) {
            typedef struct axon_str_abi_t {
                const char *ptr;
                int64_t len;
                void *owner;
            } axon_str_abi_t;
            axon_str_abi_t (*fn)(void) = (axon_str_abi_t (*)(void))(uintptr_t)fn_ptr;
            axon_str_abi_t s = fn();
            axon_rc_release(s.owner);
        } else {
            void *(*fn)(void) = (void *(*)(void))(uintptr_t)fn_ptr;
            (void)fn();
        }
        code = 1;
        break;
    }
    }
    fflush(stdout);
    if (axon_take_err_exit()) {
        code = 1;
    }
    if (exit_code_out != nullptr) {
        *exit_code_out = code;
    }
    return true;
}

const char *const *axon_hotswap_watch_paths(const axon_hotswap_t *hs, size_t *count_out) {
    if (hs == nullptr) {
        if (count_out != nullptr) *count_out = 0;
        return nullptr;
    }
    if (count_out != nullptr) *count_out = hs->watch_len;
    return (const char *const *)hs->watch_paths;
}

bool axon_hotswap_is_stale(const axon_hotswap_t *hs) {
    arena_t *arena = arena_create(64 * 1024);
    bool stale = false;
    for (size_t i = 0; arena != nullptr && i < hs->watch_len && !stale; i++) {
        str_t text = {0};
        char err[256];
        uint8_t hash[AXON_BLAKE3_OUT_LEN];
        if (hs_read_file_into_arena(arena, hs->watch_paths[i], &text, err, sizeof err)) {
            axon_blake3_hash(text.ptr, text.len, hash);
            stale = memcmp(hash, hs->watch_hashes[i], sizeof hash) != 0;
        }
    }
    arena_destroy(arena);
    return stale;
}

void axon_hotswap_destroy(axon_hotswap_t *hs) {
    if (hs == nullptr) {
        return;
    }
    /* Ensure all spawned tasks finish before unmapping any JIT code generations. */
    (void)axon_task_shutdown(0);
    for (size_t i = 0; i < hs->gen_rts_len; i++) {
        if (hs->gen_rts[i] != nullptr) {
            LLVMOrcReleaseResourceTracker(hs->gen_rts[i]);
        }
    }
    free(hs->gen_rts);
    if (hs->jit != nullptr) {
        LLVMErrorRef err = LLVMOrcDisposeLLJIT(hs->jit);
        if (err != nullptr) {
            LLVMConsumeError(err);
        }
    }
    for (size_t i = 0; i < hs->entries_len; i++) {
        free(hs->entries[i].sig_key);
        free(hs->entries[i].display_name);
    }
    free(hs->entries);
    free(hs->loaded);
    for (size_t i = 0; i < hs->watch_len; i++) {
        free(hs->watch_paths[i]);
    }
    free(hs->watch_paths);
    free(hs->watch_hashes);
    free(hs->entry_path);
    free(hs->main_sig_key);
    free(hs->last_swapped);
    free(hs->last_error);
    free(hs);
}
