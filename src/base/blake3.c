/*
 * base/blake3.c - Clean-room scalar C23 implementation of BLAKE3.
 *
 * Implements the official BLAKE3 specification (single-threaded, unkeyed,
 * 32-byte output) using the standard IV, message schedule, 7-round mixing
 * function, chunk chaining values, and Merkle parent stack.
 */

#include "base/blake3.h"

#include <string.h>

static constexpr uint32_t IV[8] = {
    0x6A09E667u, 0xBB67AE85u, 0x3C6EF372u, 0xA54FF53Au,
    0x510E527Fu, 0x9B05688Cu, 0x1F83D9ABu, 0x5BE0CD19u,
};

enum : uint32_t {
    CHUNK_START = 1u << 0,
    CHUNK_END   = 1u << 1,
    PARENT      = 1u << 2,
    ROOT        = 1u << 3,
};

static inline uint32_t load_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static inline void store_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static inline uint32_t rotate(uint32_t x, int n) {
    return x >> n | x << (32 - n);
}

/* Mixes one column or diagonal of the state with two words of the block. */
static inline void mix(uint32_t *a, uint32_t *b, uint32_t *c, uint32_t *d, uint32_t mx,
                       uint32_t my) {
    *a += *b + mx;
    *d = rotate(*d ^ *a, 16);
    *c += *d;
    *b = rotate(*b ^ *c, 12);
    *a += *b + my;
    *d = rotate(*d ^ *a, 8);
    *c += *d;
    *b = rotate(*b ^ *c, 7);
}

/* One round. The numbers say where the words of the block are after its permutations, so
 * that these take no time. */
#define ROUND(a, b, c, d, e, f, g, h, i, j, k, l, m, n, o, p) \
    do {                                                      \
        mix(&s0, &s4, &s8, &s12, w[a], w[b]);                 \
        mix(&s1, &s5, &s9, &s13, w[c], w[d]);                 \
        mix(&s2, &s6, &s10, &s14, w[e], w[f]);                \
        mix(&s3, &s7, &s11, &s15, w[g], w[h]);                \
        mix(&s0, &s5, &s10, &s15, w[i], w[j]);                \
        mix(&s1, &s6, &s11, &s12, w[k], w[l]);                \
        mix(&s2, &s7, &s8, &s13, w[m], w[n]);                 \
        mix(&s3, &s4, &s9, &s14, w[o], w[p]);                 \
    } while (false)

static void compress(const uint32_t cv[8], const uint8_t block[AXON_BLAKE3_BLOCK_LEN],
                     uint8_t block_len, uint64_t counter, uint32_t flags,
                     uint32_t out[16]) {
    uint32_t w[16];
    for (size_t i = 0; i < 16; i++) {
        w[i] = load_le32(block + i * 4);
    }
    uint32_t s0 = cv[0], s1 = cv[1], s2 = cv[2], s3 = cv[3];
    uint32_t s4 = cv[4], s5 = cv[5], s6 = cv[6], s7 = cv[7];
    uint32_t s8 = IV[0], s9 = IV[1], s10 = IV[2], s11 = IV[3];
    uint32_t s12 = (uint32_t)counter, s13 = (uint32_t)(counter >> 32);
    uint32_t s14 = block_len, s15 = flags;
    ROUND(0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15);
    ROUND(2, 6, 3, 10, 7, 0, 4, 13, 1, 11, 12, 5, 9, 14, 15, 8);
    ROUND(3, 4, 10, 12, 13, 2, 7, 14, 6, 5, 9, 0, 11, 15, 8, 1);
    ROUND(10, 7, 12, 9, 14, 3, 13, 15, 4, 0, 11, 2, 5, 8, 1, 6);
    ROUND(12, 13, 9, 11, 15, 10, 14, 8, 7, 2, 5, 3, 0, 1, 6, 4);
    ROUND(9, 14, 11, 5, 8, 12, 15, 1, 13, 3, 0, 10, 2, 6, 4, 7);
    ROUND(11, 15, 5, 0, 1, 9, 8, 6, 14, 10, 2, 12, 3, 4, 7, 13);
    out[0] = s0 ^ s8;
    out[1] = s1 ^ s9;
    out[2] = s2 ^ s10;
    out[3] = s3 ^ s11;
    out[4] = s4 ^ s12;
    out[5] = s5 ^ s13;
    out[6] = s6 ^ s14;
    out[7] = s7 ^ s15;
    out[8] = s8 ^ cv[0];
    out[9] = s9 ^ cv[1];
    out[10] = s10 ^ cv[2];
    out[11] = s11 ^ cv[3];
    out[12] = s12 ^ cv[4];
    out[13] = s13 ^ cv[5];
    out[14] = s14 ^ cv[6];
    out[15] = s15 ^ cv[7];
}

#undef ROUND

static void parent_cv(const uint32_t left[8], const uint32_t right[8], uint32_t out[8]) {
    uint8_t block[AXON_BLAKE3_BLOCK_LEN];
    for (size_t i = 0; i < 8; i++) {
        store_le32(block + i * 4, left[i]);
        store_le32(block + (i + 8) * 4, right[i]);
    }
    uint32_t words[16];
    compress(IV, block, AXON_BLAKE3_BLOCK_LEN, 0, PARENT, words);
    memcpy(out, words, 8 * sizeof(uint32_t));
}

static void push_cv(axon_blake3_t *h, const uint32_t new_cv[8], uint64_t total_chunks) {
    uint32_t cur[8];
    memcpy(cur, new_cv, sizeof cur);
    while ((total_chunks & 1u) == 0u && h->cv_stack_len > 0) {
        h->cv_stack_len--;
        uint32_t left[8];
        memcpy(left, &h->cv_stack[h->cv_stack_len * 8], sizeof left);
        parent_cv(left, cur, cur);
        total_chunks >>= 1;
    }
    memcpy(&h->cv_stack[h->cv_stack_len * 8], cur, sizeof cur);
    h->cv_stack_len++;
}

static uint32_t chunk_start_flag(const axon_blake3_t *h) {
    return h->blocks_compressed == 0 ? CHUNK_START : 0u;
}

void axon_blake3_init(axon_blake3_t *h) {
    /* The rest is written before it is read, and large. */
    memcpy(h->cv, IV, sizeof IV);
    h->buf_len = 0;
    h->blocks_compressed = 0;
    h->chunk_counter = 0;
    h->cv_stack_len = 0;
}

void axon_blake3_update(axon_blake3_t *h, const void *data, size_t len) {
    const uint8_t *in = (const uint8_t *)data;
    while (len > 0) {
        /* If the buffer holds a full block and more input arrives, compress it now:
         * the 16th block ends the chunk and pushes its CV onto the Merkle stack. */
        if (h->buf_len == AXON_BLAKE3_BLOCK_LEN) {
            uint32_t words[16];
            bool last_in_chunk =
                h->blocks_compressed == (AXON_BLAKE3_CHUNK_LEN / AXON_BLAKE3_BLOCK_LEN) - 1;
            uint32_t flags = chunk_start_flag(h) | (last_in_chunk ? CHUNK_END : 0u);
            compress(h->cv, h->buf, AXON_BLAKE3_BLOCK_LEN, h->chunk_counter, flags, words);
            h->buf_len = 0;
            if (last_in_chunk) {
                push_cv(h, words, h->chunk_counter + 1);
                h->chunk_counter++;
                memcpy(h->cv, IV, sizeof IV);
                h->blocks_compressed = 0;
            } else {
                memcpy(h->cv, words, sizeof h->cv);
                h->blocks_compressed++;
            }
        }
        size_t want = AXON_BLAKE3_BLOCK_LEN - h->buf_len;
        size_t take = len < want ? len : want;
        memcpy(h->buf + h->buf_len, in, take);
        h->buf_len = (uint8_t)(h->buf_len + take);
        in += take;
        len -= take;
    }
}

void axon_blake3_final(const axon_blake3_t *h, uint8_t out[AXON_BLAKE3_OUT_LEN]) {
    uint8_t last_block[AXON_BLAKE3_BLOCK_LEN] = {0};
    memcpy(last_block, h->buf, h->buf_len);
    uint32_t flags = chunk_start_flag(h) | CHUNK_END;
    uint32_t words[16];

    if (h->cv_stack_len == 0) {
        compress(h->cv, last_block, h->buf_len, h->chunk_counter, flags | ROOT, words);
    } else {
        compress(h->cv, last_block, h->buf_len, h->chunk_counter, flags, words);
        uint32_t cur[8];
        memcpy(cur, words, sizeof cur);
        uint32_t depth = h->cv_stack_len;
        while (depth > 0) {
            depth--;
            uint32_t left[8];
            memcpy(left, &h->cv_stack[depth * 8], sizeof left);
            uint8_t pblock[AXON_BLAKE3_BLOCK_LEN];
            for (size_t i = 0; i < 8; i++) {
                store_le32(pblock + i * 4, left[i]);
                store_le32(pblock + (i + 8) * 4, cur[i]);
            }
            uint32_t pflags = PARENT | (depth == 0 ? ROOT : 0u);
            compress(IV, pblock, AXON_BLAKE3_BLOCK_LEN, 0, pflags, words);
            memcpy(cur, words, sizeof cur);
        }
    }
    for (size_t i = 0; i < 8; i++) {
        store_le32(out + i * 4, words[i]);
    }
}

void axon_blake3_hash(const void *data, size_t len, uint8_t out[AXON_BLAKE3_OUT_LEN]) {
    axon_blake3_t h;
    axon_blake3_init(&h);
    axon_blake3_update(&h, data, len);
    axon_blake3_final(&h, out);
}

void axon_blake3_hex(const uint8_t digest[AXON_BLAKE3_OUT_LEN], char buf[65]) {
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < AXON_BLAKE3_OUT_LEN; i++) {
        buf[i * 2] = hex[(digest[i] >> 4) & 0xFu];
        buf[i * 2 + 1] = hex[digest[i] & 0xFu];
    }
    buf[64] = '\0';
}

/* Adds `n` bytes, a few that are known when this is compiled, which mostly fit in the block. */
static inline void add_few(axon_blake3_t *h, const uint8_t *bytes, size_t n) {
    if (AXON_BLAKE3_BLOCK_LEN - h->buf_len < n) {
        axon_blake3_update(h, bytes, n);
        return;
    }
    memcpy(h->buf + h->buf_len, bytes, n);
    h->buf_len = (uint8_t)(h->buf_len + n);
}

void axon_blake3_u8(axon_blake3_t *h, uint8_t v) {
    add_few(h, &v, 1);
}

void axon_blake3_u32(axon_blake3_t *h, uint32_t v) {
    uint8_t b[4];
    store_le32(b, v);
    add_few(h, b, 4);
}

void axon_blake3_u64(axon_blake3_t *h, uint64_t v) {
    uint8_t b[8];
    store_le32(b, (uint32_t)(v & 0xFFFFFFFFu));
    store_le32(b + 4, (uint32_t)(v >> 32));
    add_few(h, b, 8);
}

void axon_blake3_bytes(axon_blake3_t *h, const void *data, size_t len) {
    axon_blake3_u64(h, (uint64_t)len);
    if (len > 0 && data != nullptr) {
        axon_blake3_update(h, data, len);
    }
}
