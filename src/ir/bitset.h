/*
 * ir/bitset.h - Sets of small numbers, as bits in an arena.
 *
 * To bitset_next(), BITSET_EACH() and bitset_or(), nullptr is a set that stays empty.
 */

#ifndef AXON_IR_BITSET_H
#define AXON_IR_BITSET_H

#include <stdbit.h>
#include <stddef.h>
#include <stdint.h>

#include "base/arena.h"

static inline size_t bitset_words(size_t nbits) {
    return (nbits + 63) / 64;
}

static inline uint64_t *bitset_alloc(arena_t *arena, size_t nbits) {
    size_t w = bitset_words(nbits);
    return w > 0 ? arena_alloc_zeroed(arena, w * sizeof(uint64_t)) : nullptr;
}

static inline bool bitset_test(const uint64_t *bs, size_t bit) {
    return (bs[bit / 64] & (UINT64_C(1) << (bit % 64))) != 0;
}

static inline bool bitset_set(uint64_t *bs, size_t bit) {
    uint64_t mask = UINT64_C(1) << (bit % 64);
    uint64_t *word = &bs[bit / 64];
    if ((*word & mask) != 0) {
        return false;
    }
    *word |= mask;
    return true;
}

/* The first bit from `from` on that is set, or `nbits`. */
static inline uint32_t bitset_next(const uint64_t *bs, uint32_t nbits, uint32_t from) {
    if (bs == nullptr || from >= nbits) {
        return nbits;
    }
    size_t w = from / 64;
    uint64_t word = bs[w] & (UINT64_MAX << (from % 64));
    while (word == 0) {
        if (++w >= bitset_words(nbits)) {
            return nbits;
        }
        word = bs[w];
    }
    return (uint32_t)(w * 64) + (uint32_t)stdc_trailing_zeros(word);
}

/* For each bit `i` that is set. */
#define BITSET_EACH(i, bs, nbits) \
    for (uint32_t i = 0; (i = bitset_next(bs, nbits, i)) < (nbits); i++)

static inline bool bitset_or(uint64_t *dst, const uint64_t *src, size_t nwords) {
    if (dst == nullptr || src == nullptr) {
        return false;
    }
    bool changed = false;
    for (size_t i = 0; i < nwords; i++) {
        uint64_t next = dst[i] | src[i];
        if (next != dst[i]) {
            dst[i] = next;
            changed = true;
        }
    }
    return changed;
}

static inline bool bitset_and(uint64_t *dst, const uint64_t *src, size_t nwords) {
    bool changed = false;
    for (size_t i = 0; i < nwords; i++) {
        uint64_t next = dst[i] & src[i];
        if (next != dst[i]) {
            dst[i] = next;
            changed = true;
        }
    }
    return changed;
}

#endif
