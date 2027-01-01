/*
 * runtime/hash/argon2.c - Argon2id (RFC 9106), and the BLAKE2b (RFC 7693) in it.
 *
 * It fills a lot of memory, where each block of 1 KiB depends on the one before it and on
 * another one somewhere. The lanes are filled one after the other, which gives the same.
 */

#include "hash/hash.h"

#include <stdlib.h>
#include <string.h>

#if defined(__x86_64__)
#include <immintrin.h>
#endif

static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__, "words are read as they are here");

/* ---- BLAKE2b ---- */

static const uint64_t BLAKE_START[8] = {
    0x6a09e667f3bcc908, 0xbb67ae8584caa73b, 0x3c6ef372fe94f82b, 0xa54ff53a5f1d36f1,
    0x510e527fade682d1, 0x9b05688c2b3e6c1f, 0x1f83d9abfb41bd6b, 0x5be0cd19137e2179,
};

static const uint8_t BLAKE_ORDER[10][16] = {
    {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15},
    {14, 10, 4, 8, 9, 15, 13, 6, 1, 12, 0, 2, 11, 7, 5, 3},
    {11, 8, 12, 0, 5, 2, 15, 13, 10, 14, 3, 6, 7, 1, 9, 4},
    {7, 9, 3, 1, 13, 12, 11, 14, 2, 6, 5, 10, 4, 0, 15, 8},
    {9, 0, 5, 7, 2, 4, 10, 15, 14, 1, 11, 12, 6, 8, 3, 13},
    {2, 12, 6, 10, 0, 11, 8, 3, 4, 13, 7, 5, 15, 14, 1, 9},
    {12, 5, 1, 15, 14, 13, 4, 10, 0, 7, 6, 3, 9, 2, 8, 11},
    {13, 11, 7, 14, 12, 1, 3, 9, 5, 0, 15, 4, 8, 6, 2, 10},
    {6, 15, 14, 9, 11, 3, 0, 8, 12, 2, 13, 7, 1, 4, 10, 5},
    {10, 2, 8, 4, 7, 6, 1, 5, 15, 11, 9, 14, 3, 12, 13, 0},
};

typedef struct blake_t {
    uint64_t state[8];
    uint64_t total;
    size_t have;
    uint8_t block[128];
} blake_t;

static inline uint64_t turn(uint64_t x, unsigned n) {
    return x >> n | x << (64 - n);
}

static void blake_block(blake_t *b, bool last) {
    uint64_t m[16];
    uint64_t v[16];
    memcpy(m, b->block, sizeof m);
    memcpy(v, b->state, sizeof b->state);
    memcpy(v + 8, BLAKE_START, sizeof BLAKE_START);
    v[12] ^= b->total;
    v[14] ^= last ? UINT64_MAX : 0;
    for (size_t round = 0; round < 12; round++) {
        const uint8_t *order = BLAKE_ORDER[round % 10];
        for (size_t i = 0; i < 8; i++) {
            /* The four columns, and then the four diagonals. */
            size_t skew = i / 4;
            uint64_t *x = &v[i % 4];
            uint64_t *y = &v[4 + (i + skew) % 4];
            uint64_t *z = &v[8 + (i + 2 * skew) % 4];
            uint64_t *w = &v[12 + (i + 3 * skew) % 4];
            *x += *y + m[order[2 * i]];
            *w = turn(*w ^ *x, 32);
            *z += *w;
            *y = turn(*y ^ *z, 24);
            *x += *y + m[order[2 * i + 1]];
            *w = turn(*w ^ *x, 16);
            *z += *w;
            *y = turn(*y ^ *z, 63);
        }
    }
    for (size_t i = 0; i < 8; i++) {
        b->state[i] ^= v[i] ^ v[i + 8];
    }
}

static void blake_start(blake_t *b, size_t out_len) {
    *b = (blake_t){0};
    memcpy(b->state, BLAKE_START, sizeof b->state);
    b->state[0] ^= 0x01010000 ^ out_len;
}

static void blake_add(blake_t *b, const void *data, size_t len) {
    const uint8_t *from = data;
    while (len > 0) {
        if (b->have == sizeof b->block) { /* only when more follows: the last one is special */
            b->total += b->have;
            blake_block(b, false);
            b->have = 0;
        }
        size_t n = len < sizeof b->block - b->have ? len : sizeof b->block - b->have;
        memcpy(b->block + b->have, from, n);
        b->have += n;
        from += n;
        len -= n;
    }
}

static void blake_add_number(blake_t *b, uint32_t n) {
    blake_add(b, &n, sizeof n);
}

static void blake_end(blake_t *b, void *out, size_t out_len) {
    memset(b->block + b->have, 0, sizeof b->block - b->have);
    b->total += b->have;
    blake_block(b, true);
    memcpy(out, b->state, out_len);
}

/* A hash of any length: H' of the RFC. */
static void long_hash(const void *data, size_t len, const uint32_t *more, uint8_t *out,
                      uint32_t out_len) {
    blake_t b;
    blake_start(&b, out_len < 64 ? out_len : 64);
    blake_add_number(&b, out_len);
    blake_add(&b, data, len);
    if (more != nullptr) {
        blake_add(&b, more, 2 * sizeof more[0]);
    }
    while (out_len > 64) {
        uint8_t part[64];
        blake_end(&b, part, sizeof part);
        memcpy(out, part, 32);
        out += 32;
        out_len -= 32;
        blake_start(&b, out_len < 64 ? out_len : 64);
        blake_add(&b, part, sizeof part);
    }
    blake_end(&b, out, out_len);
}

/* ---- Blocks ---- */

typedef struct block_t {
    alignas(64) uint64_t words[128];
} block_t;

static inline uint64_t add_and_multiply(uint64_t x, uint64_t y) {
    return x + y + 2 * (x & UINT32_MAX) * (y & UINT32_MAX);
}

/* The round of BLAKE2b with multiplications, over 16 words that are pairs `step` apart. */
static void mix_words(uint64_t *words, size_t step) {
    uint64_t v[16];
    for (size_t i = 0; i < 16; i++) {
        v[i] = words[i / 2 * step + i % 2];
    }
    for (size_t i = 0; i < 8; i++) {
        size_t skew = i / 4;
        uint64_t *x = &v[i % 4];
        uint64_t *y = &v[4 + (i + skew) % 4];
        uint64_t *z = &v[8 + (i + 2 * skew) % 4];
        uint64_t *w = &v[12 + (i + 3 * skew) % 4];
        *x = add_and_multiply(*x, *y);
        *w = turn(*w ^ *x, 32);
        *z = add_and_multiply(*z, *w);
        *y = turn(*y ^ *z, 24);
        *x = add_and_multiply(*x, *y);
        *w = turn(*w ^ *x, 16);
        *z = add_and_multiply(*z, *w);
        *y = turn(*y ^ *z, 63);
    }
    for (size_t i = 0; i < 16; i++) {
        words[i / 2 * step + i % 2] = v[i];
    }
}

/* What comes after `last`, with `other` in it: G of the RFC. From the second pass on, what is
 * there already stays in it too. */
static void mix_blocks(const block_t *last, const block_t *other, block_t *to, bool keep) {
    block_t both;
    block_t mixed;
    for (size_t i = 0; i < 128; i++) {
        mixed.words[i] = last->words[i] ^ other->words[i];
        both.words[i] = mixed.words[i] ^ (keep ? to->words[i] : 0);
    }
    for (size_t i = 0; i < 8; i++) {
        mix_words(&mixed.words[16 * i], 2);
    }
    for (size_t i = 0; i < 8; i++) {
        mix_words(&mixed.words[2 * i], 16);
    }
    for (size_t i = 0; i < 128; i++) {
        to->words[i] = mixed.words[i] ^ both.words[i];
    }
}

#if defined(__x86_64__)
/* The same, with four words at a time. `v[0]` to `v[7]` are two rounds next to each other. */
__attribute__((target("avx2"), always_inline)) static inline __m256i wide_add(__m256i x,
                                                                              __m256i y) {
    __m256i product = _mm256_mul_epu32(x, y);
    return _mm256_add_epi64(_mm256_add_epi64(x, y), _mm256_add_epi64(product, product));
}

__attribute__((target("avx2"), always_inline)) static inline void wide_quarter(__m256i v[4]) {
    const __m256i by24 = _mm256_setr_epi8(3, 4, 5, 6, 7, 0, 1, 2, 11, 12, 13, 14, 15, 8, 9, 10, 3,
                                          4, 5, 6, 7, 0, 1, 2, 11, 12, 13, 14, 15, 8, 9, 10);
    const __m256i by16 = _mm256_setr_epi8(2, 3, 4, 5, 6, 7, 0, 1, 10, 11, 12, 13, 14, 15, 8, 9, 2,
                                          3, 4, 5, 6, 7, 0, 1, 10, 11, 12, 13, 14, 15, 8, 9);
    v[0] = wide_add(v[0], v[1]);
    v[3] = _mm256_shuffle_epi32(_mm256_xor_si256(v[3], v[0]), 0xB1);
    v[2] = wide_add(v[2], v[3]);
    v[1] = _mm256_shuffle_epi8(_mm256_xor_si256(v[1], v[2]), by24);
    v[0] = wide_add(v[0], v[1]);
    v[3] = _mm256_shuffle_epi8(_mm256_xor_si256(v[3], v[0]), by16);
    v[2] = wide_add(v[2], v[3]);
    v[1] = _mm256_xor_si256(v[1], v[2]);
    v[1] = _mm256_xor_si256(_mm256_srli_epi64(v[1], 63), _mm256_add_epi64(v[1], v[1]));
}

__attribute__((target("avx2"), always_inline)) static inline void wide_round(__m256i v[4]) {
    wide_quarter(v);
    v[1] = _mm256_permute4x64_epi64(v[1], 0x39);
    v[2] = _mm256_permute4x64_epi64(v[2], 0x4E);
    v[3] = _mm256_permute4x64_epi64(v[3], 0x93);
    wide_quarter(v);
    v[1] = _mm256_permute4x64_epi64(v[1], 0x93);
    v[2] = _mm256_permute4x64_epi64(v[2], 0x4E);
    v[3] = _mm256_permute4x64_epi64(v[3], 0x39);
}

__attribute__((target("avx2"))) static void mix_blocks_wide(const block_t *last,
                                                            const block_t *other, block_t *to,
                                                            bool keep) {
    __m256i both[32];
    __m256i mixed[32];
    const __m256i *a = (const __m256i *)last->words;
    const __m256i *b = (const __m256i *)other->words;
    __m256i *out = (__m256i *)to->words;
    for (size_t i = 0; i < 32; i++) {
        mixed[i] = _mm256_xor_si256(a[i], b[i]);
        both[i] = keep ? _mm256_xor_si256(mixed[i], out[i]) : mixed[i];
    }
    for (size_t i = 0; i < 32; i += 4) {
        wide_round(&mixed[i]);
    }
    for (size_t i = 0; i < 4; i++) {
        /* Two columns of pairs, which are the halves of the same vectors. */
        __m256i left[4];
        __m256i right[4];
        for (size_t j = 0; j < 4; j++) {
            __m256i up = mixed[i + 8 * j];
            __m256i down = mixed[i + 8 * j + 4];
            left[j] = _mm256_permute2x128_si256(up, down, 0x20);
            right[j] = _mm256_permute2x128_si256(up, down, 0x31);
        }
        wide_round(left);
        wide_round(right);
        for (size_t j = 0; j < 4; j++) {
            mixed[i + 8 * j] = _mm256_permute2x128_si256(left[j], right[j], 0x20);
            mixed[i + 8 * j + 4] = _mm256_permute2x128_si256(left[j], right[j], 0x31);
        }
    }
    for (size_t i = 0; i < 32; i++) {
        out[i] = _mm256_xor_si256(mixed[i], both[i]);
    }
}
#endif

typedef void mix_fn_t(const block_t *last, const block_t *other, block_t *to, bool keep);

static mix_fn_t *choose_mix(void) {
#if defined(__x86_64__)
    if (__builtin_cpu_supports("avx2")) {
        return mix_blocks_wide;
    }
#endif
    return mix_blocks;
}

/* ---- Argon2id ---- */

typedef struct memory_t {
    block_t *blocks;
    mix_fn_t *mix;
    argon2_t cost;
    uint32_t count;    /* of blocks */
    uint32_t lane_len; /* of blocks in a lane */
    uint32_t quarter;  /* of that */
} memory_t;

/* Which block the one at `at` of a quarter takes, for a random number. */
static const block_t *pick(const memory_t *m, uint64_t random, uint32_t pass, uint32_t part,
                           uint32_t lane, uint32_t at) {
    bool first = pass == 0 && part == 0;
    uint32_t from_lane = first ? lane : (uint32_t)(random >> 32) % m->cost.lanes;
    /* All that is there, but not of the quarters being filled in other lanes. */
    uint32_t there = pass == 0 ? part * m->quarter : m->lane_len - m->quarter;
    if (from_lane == lane) {
        there += at - 1;
    } else if (at == 0) {
        there--;
    }
    uint64_t x = random & UINT32_MAX;
    x = x * x >> 32;
    x = there - 1 - (there * x >> 32);
    uint32_t start = pass == 0 || part == 3 ? 0 : (part + 1) * m->quarter;
    return &m->blocks[(size_t)from_lane * m->lane_len + (start + x) % m->lane_len];
}

static void fill_quarter(const memory_t *m, uint32_t pass, uint32_t part, uint32_t lane) {
    static const block_t ZERO = {0};
    /* First the choice does not depend on the password, so that its time gives nothing away. */
    bool blind = pass == 0 && part < 2;
    block_t input = {.words = {pass, lane, part, m->count, m->cost.passes, 2}};
    block_t choices;
    block_t *blocks = &m->blocks[(size_t)lane * m->lane_len];
    for (uint32_t i = 0; i < m->quarter; i++) {
        if (blind && i % 128 == 0) {
            input.words[6]++;
            m->mix(&ZERO, &input, &choices, false);
            m->mix(&ZERO, &choices, &choices, false);
        }
        uint32_t at = part * m->quarter + i;
        if (pass == 0 && at < 2) {
            continue; /* these are there from the start */
        }
        const block_t *last = &blocks[at > 0 ? at - 1 : m->lane_len - 1];
        uint64_t random = blind ? choices.words[i % 128] : last->words[0];
        m->mix(last, pick(m, random, pass, part, lane, i), &blocks[at], pass > 0);
    }
}

bool argon2id(argon2_t cost, const void *password, size_t password_len, const void *salt,
              size_t salt_len, uint8_t *out, uint32_t out_len) {
    memory_t m = {.mix = choose_mix(), .cost = cost};
    m.quarter = cost.memory / (4 * cost.lanes);
    m.lane_len = 4 * m.quarter;
    m.count = m.lane_len * cost.lanes;
    m.blocks = aligned_alloc(alignof(block_t), (size_t)m.count * sizeof(block_t));
    if (m.blocks == nullptr) {
        return false;
    }

    uint8_t start[64];
    blake_t b;
    blake_start(&b, sizeof start);
    blake_add_number(&b, cost.lanes);
    blake_add_number(&b, out_len);
    blake_add_number(&b, cost.memory);
    blake_add_number(&b, cost.passes);
    blake_add_number(&b, 19); /* the version */
    blake_add_number(&b, 2);  /* Argon2id */
    blake_add_number(&b, (uint32_t)password_len);
    blake_add(&b, password, password_len);
    blake_add_number(&b, (uint32_t)salt_len);
    blake_add(&b, salt, salt_len);
    blake_add_number(&b, 0); /* no key */
    blake_add_number(&b, 0); /* no associated data */
    blake_end(&b, start, sizeof start);
    for (uint32_t lane = 0; lane < cost.lanes; lane++) {
        for (uint32_t i = 0; i < 2; i++) {
            block_t *to = &m.blocks[(size_t)lane * m.lane_len + i];
            long_hash(start, sizeof start, (uint32_t[]){i, lane}, (uint8_t *)to->words,
                      sizeof *to);
        }
    }

    for (uint32_t pass = 0; pass < cost.passes; pass++) {
        for (uint32_t part = 0; part < 4; part++) {
            for (uint32_t lane = 0; lane < cost.lanes; lane++) {
                fill_quarter(&m, pass, part, lane);
            }
        }
    }

    block_t last = m.blocks[m.lane_len - 1];
    for (uint32_t lane = 1; lane < cost.lanes; lane++) {
        const block_t *other = &m.blocks[(size_t)lane * m.lane_len + m.lane_len - 1];
        for (size_t i = 0; i < 128; i++) {
            last.words[i] ^= other->words[i];
        }
    }
    long_hash(last.words, sizeof last.words, nullptr, out, out_len);
    free(m.blocks);
    return true;
}
