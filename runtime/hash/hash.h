/*
 * runtime/hash/hash.h - Hash functions for `std/hash`.
 */

#ifndef AXON_HASH_H
#define AXON_HASH_H

#include <stddef.h>
#include <stdint.h>

static constexpr size_t SHA256_BLOCK = 64;
static constexpr size_t SHA256_SIZE = 32;
static constexpr size_t SHA512_SIZE = 64;

typedef struct sha256_t {
    uint32_t state[8];
    uint64_t total; /* bytes so far */
    uint8_t block[SHA256_BLOCK];
} sha256_t;

void sha256_start(sha256_t *h);
void sha256_add(sha256_t *h, const void *data, size_t len);
void sha256_end(sha256_t *h, uint8_t out[SHA256_SIZE]);
void sha512(const void *data, size_t len, uint8_t out[SHA512_SIZE]);

typedef struct argon2_t {
    uint32_t memory; /* in KiB, at least 8 for each lane */
    uint32_t passes;
    uint32_t lanes;
} argon2_t;

/* Argon2id, version 19 (RFC 9106), without a key or associated data. Returns false when there
 * is no memory for it. */
bool argon2id(argon2_t cost, const void *password, size_t password_len, const void *salt,
              size_t salt_len, uint8_t *out, uint32_t out_len);

#endif
