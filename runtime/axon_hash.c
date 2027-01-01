/*
 * runtime/axon_hash.c - `std/hash`: hashes, signatures, and passwords.
 */

#include "axon_internal.h"
#include "hash/hash.h"

#include <stdio.h>
#include <string.h>

/* How passwords are kept: what OWASP advises at least, some 6 to 30 ms. */
static constexpr argon2_t PASSWORD_COST = {.memory = 19456, .passes = 2, .lanes = 1};
static constexpr size_t SALT_LEN = 16;
static constexpr size_t TAG_LEN = 32;
static constexpr size_t MAX_PART = 64; /* of a salt or a tag that is read */

static void give_hex(const uint8_t *bytes, size_t len, axon_str_t *out) {
    char text[2 * SHA512_SIZE];
    axon_hex_put(text, bytes, len);
    *out = axon_rc_str(text, 2 * len);
}

void axon_hash_sha256(const char *ptr, int64_t len, axon_str_t *out) {
    sha256_t h;
    uint8_t sum[SHA256_SIZE];
    sha256_start(&h);
    sha256_add(&h, ptr, (size_t)len);
    sha256_end(&h, sum);
    give_hex(sum, sizeof sum, out);
}

void axon_hash_sha512(const char *ptr, int64_t len, axon_str_t *out) {
    uint8_t sum[SHA512_SIZE];
    sha512(ptr, (size_t)len, sum);
    give_hex(sum, sizeof sum, out);
}

/* HMAC with SHA-256 (RFC 2104). */
void axon_hash_hmac(const char *key, int64_t key_len, const char *ptr, int64_t len,
                    axon_str_t *out) {
    sha256_t h;
    uint8_t sum[SHA256_SIZE];
    uint8_t pad[SHA256_BLOCK] = {0};
    if ((size_t)key_len > sizeof pad) {
        sha256_start(&h);
        sha256_add(&h, key, (size_t)key_len);
        sha256_end(&h, pad);
    } else if (key_len > 0) {
        memcpy(pad, key, (size_t)key_len);
    }
    for (size_t i = 0; i < sizeof pad; i++) {
        pad[i] ^= 0x36;
    }
    sha256_start(&h);
    sha256_add(&h, pad, sizeof pad);
    sha256_add(&h, ptr, (size_t)len);
    sha256_end(&h, sum);
    for (size_t i = 0; i < sizeof pad; i++) {
        pad[i] ^= 0x36 ^ 0x5C;
    }
    sha256_start(&h);
    sha256_add(&h, pad, sizeof pad);
    sha256_add(&h, sum, sizeof sum);
    sha256_end(&h, sum);
    give_hex(sum, sizeof sum, out);
}

/* Looks at all bytes, wherever the first difference is. */
static bool same(const void *a, const void *b, size_t len) {
    const volatile uint8_t *x = a;
    const volatile uint8_t *y = b;
    uint8_t different = 0;
    for (size_t i = 0; i < len; i++) {
        different |= x[i] ^ y[i];
    }
    return different == 0;
}

int64_t axon_hash_same(const char *a, int64_t a_len, const char *b, int64_t b_len) {
    return a_len == b_len && same(a, b, (size_t)a_len);
}

/* "$argon2id$v=19$m=19456,t=2,p=1$<salt>$<tag>", with both in base64 without "=". */
void axon_hash_password(const char *ptr, int64_t len, axon_str_t *out) {
    uint8_t salt[SALT_LEN];
    uint8_t tag[TAG_LEN];
    axon_random_fill(salt, sizeof salt);
    if (len > UINT32_MAX ||
        !argon2id(PASSWORD_COST, ptr, (size_t)len, salt, sizeof salt, tag, sizeof tag)) {
        axon_rt_fatal("out of memory");
    }
    char text[128];
    size_t at = (size_t)snprintf(text, sizeof text, "$argon2id$v=19$m=%u,t=%u,p=%u$",
                                 PASSWORD_COST.memory, PASSWORD_COST.passes, PASSWORD_COST.lanes);
    at += axon_base64_put(text + at, salt, sizeof salt, false, false);
    text[at++] = '$';
    at += axon_base64_put(text + at, tag, sizeof tag, false, false);
    *out = axon_rc_str(text, at);
}

typedef struct reader_t {
    const char *at;
    const char *end;
} reader_t;

static bool take(reader_t *r, const char *text) {
    size_t len = strlen(text);
    if ((size_t)(r->end - r->at) < len || memcmp(r->at, text, len) != 0) {
        return false;
    }
    r->at += len;
    return true;
}

static bool take_number(reader_t *r, uint32_t most, uint32_t *out) {
    uint64_t n = 0;
    const char *start = r->at;
    while (r->at < r->end && *r->at >= '0' && *r->at <= '9' && n <= most) {
        n = n * 10 + (uint64_t)(*r->at++ - '0');
    }
    *out = (uint32_t)n;
    return r->at > start && n > 0 && n <= most;
}

static bool take_base64(reader_t *r, uint8_t out[MAX_PART], size_t *len) {
    const char *end = memchr(r->at, '$', (size_t)(r->end - r->at));
    end = end != nullptr ? end : r->end;
    size_t n = (size_t)(end - r->at);
    size_t bad = 0;
    if (n > MAX_PART * 4 / 3) {
        return false;
    }
    *len = axon_base64_read(out, r->at, n, &bad);
    r->at = end;
    return bad == SIZE_MAX;
}

/* Whether `stored` was made from this password, here or by any other program that writes
 * Argon2id this way. What is not of this form fits no password. The limits keep one from
 * making the program wait for hours or run out of memory. */
int64_t axon_hash_check_password(const char *ptr, int64_t len, const char *stored,
                                 int64_t stored_len) {
    reader_t r = {stored, stored + stored_len};
    argon2_t cost;
    uint8_t salt[MAX_PART];
    uint8_t tag[MAX_PART];
    uint8_t mine[MAX_PART];
    size_t salt_len = 0;
    size_t tag_len = 0;
    if (stored_len == 0 || !take(&r, "$argon2id$v=19$m=") ||
        !take_number(&r, 1 << 21, &cost.memory) || !take(&r, ",t=") ||
        !take_number(&r, 1000, &cost.passes) || !take(&r, ",p=") ||
        !take_number(&r, 255, &cost.lanes) || !take(&r, "$") ||
        !take_base64(&r, salt, &salt_len) || !take(&r, "$") || !take_base64(&r, tag, &tag_len) ||
        r.at != r.end || salt_len < 8 || tag_len < 16 || cost.memory < 8 * cost.lanes ||
        len > UINT32_MAX) {
        return 0;
    }
    if (!argon2id(cost, ptr, (size_t)len, salt, salt_len, mine, (uint32_t)tag_len)) {
        axon_rt_fatal("out of memory");
    }
    return same(mine, tag, tag_len);
}
