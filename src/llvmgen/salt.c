/*
 * llvmgen/salt.c - What besides the program decides the machine code for it, for the cache keys.
 *
 * On x86-64 this asks the processor instead of LLVM, which would have to be loaded for that even
 * when all code is in the cache already. What LLVM knows of the processor comes from there too.
 */

#include "llvmgen/llvmgen.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include <llvm/Config/llvm-config.h>

#include "base/version.h"

#if defined(__x86_64__)

#include <cpuid.h>

/* Writes the numbers that say which processor this is and what it can do. */
static const char *host_cpu(arena_t *arena) {
    /* The leaf, the one below it, and which of eax, ebx, ecx, and edx to take. The others also
     * hold what differs from core to core. */
    static const struct {
        uint32_t leaf, sub, regs;
    } parts[] = {
        {0, 0, 0b1110}, {1, 0, 0b1101},  {7, 0, 0b1110},          {7, 1, 0b1111},
        {13, 1, 0b0001}, {20, 0, 0b0010}, {25, 0, 0b0010},         {36, 0, 0b0010},
        {0x80000001, 0, 0b1100},          {0x80000008, 0, 0b0010},
    };
    size_t cap = sizeof parts / sizeof *parts * 36 + 9;
    char *text = arena_alloc(arena, cap);
    if (text == nullptr) {
        return nullptr;
    }
    size_t len = 0;
    uint32_t has_xgetbv = 0;
    for (size_t i = 0; i < sizeof parts / sizeof *parts; i++) {
        uint32_t r[4] = {0};
        (void)__get_cpuid_count(parts[i].leaf, parts[i].sub, &r[0], &r[1], &r[2], &r[3]);
        for (uint32_t k = 0; k < 4; k++) {
            if ((parts[i].regs >> k & 1) != 0) {
                len += (size_t)snprintf(text + len, cap - len, "%08" PRIx32, r[k]);
            }
        }
        has_xgetbv |= parts[i].leaf == 1 ? r[2] & bit_OSXSAVE : 0;
    }
    /* Which registers the system saves, without which some instructions cannot be used. */
    uint32_t saved = 0;
    if (has_xgetbv != 0) {
        uint32_t high = 0;
        __asm__ volatile("xgetbv" : "=a"(saved), "=d"(high) : "c"(0));
    }
    (void)snprintf(text + len, cap - len, "%08" PRIx32, saved);
    return text;
}

static bool host_info(arena_t *arena, ir_hash_salt_t *out) {
    out->target_triple = LLVM_DEFAULT_TARGET_TRIPLE;
    out->cpu = host_cpu(arena);
    out->features = "";
    return out->cpu != nullptr;
}

#else

static bool host_info(arena_t *arena, ir_hash_salt_t *out) {
    return llvmgen_host_info(arena, &out->target_triple, &out->cpu, &out->features);
}

#endif

bool llvmgen_hash_salt(arena_t *arena, ir_hash_salt_t *out) {
    *out = (ir_hash_salt_t){
        .axon_version = AXON_VERSION,
        .llvm_version = LLVM_VERSION_STRING,
        .opt_pipeline = "default<O2>",
        .ptr_bits = (uint32_t)(sizeof(void *) * 8u),
        .endianness = __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__,
    };
    return host_info(arena, out);
}
