/*
 * base/blake3.h - Clean-room standalone C23 implementation of BLAKE3 (32-byte
 * digest). Zero external dependencies beyond the C standard library.
 */

#ifndef AXON_BASE_BLAKE3_H
#define AXON_BASE_BLAKE3_H

#include <stddef.h>
#include <stdint.h>

static constexpr size_t AXON_BLAKE3_OUT_LEN = 32;
static constexpr size_t AXON_BLAKE3_KEY_LEN = 32;
static constexpr size_t AXON_BLAKE3_BLOCK_LEN = 64;
static constexpr size_t AXON_BLAKE3_CHUNK_LEN = 1024;
static constexpr size_t AXON_BLAKE3_MAX_DEPTH = 54;

typedef struct axon_blake3_t {
    uint32_t cv[8];
    uint8_t buf[AXON_BLAKE3_BLOCK_LEN];
    uint8_t buf_len;
    uint8_t blocks_compressed;
    uint64_t chunk_counter;
    uint32_t cv_stack_len;
    uint32_t cv_stack[AXON_BLAKE3_MAX_DEPTH * 8];
} axon_blake3_t;

void axon_blake3_init(axon_blake3_t *h);
void axon_blake3_update(axon_blake3_t *h, const void *data, size_t len);
void axon_blake3_final(const axon_blake3_t *h, uint8_t out[AXON_BLAKE3_OUT_LEN]);

/* Convenience one-shot hash helper. */
void axon_blake3_hash(const void *data, size_t len, uint8_t out[AXON_BLAKE3_OUT_LEN]);

/* Formats a 32-byte digest as 64 lowercase hex chars + NUL (`buf` >= 65). */
void axon_blake3_hex(const uint8_t digest[AXON_BLAKE3_OUT_LEN], char buf[65]);

/* Convenience typed writers used by canonical IR hashing. */
void axon_blake3_u8(axon_blake3_t *h, uint8_t v);
void axon_blake3_u32(axon_blake3_t *h, uint32_t v);
void axon_blake3_u64(axon_blake3_t *h, uint64_t v);
void axon_blake3_bytes(axon_blake3_t *h, const void *data, size_t len);

#endif
