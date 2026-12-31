/*
 * runtime/axon_sort.c - Sorts a list of numbers by their bytes (a radix sort).
 *
 * Every number gets an unsigned key that is in the same order. Moving all elements
 * by one byte of the key after the other, lowest first, sorts them, and equal ones
 * stay in order. Two things save most of that work:
 *
 *   - Only the bits below the highest that differs count, so `[3, 1, 2]` takes one
 *     byte whatever its type.
 *   - In a long list of n numbers that are spread out, the top log2(n) bits already
 *     tell nearly all of them apart. Only those are used, and an insertion sort does
 *     the rest. It stops when it takes too long, and all bytes are used after all.
 *
 * Another task may write to the list meanwhile. Its elements are therefore copied
 * as they are counted, and only the copy is moved.
 */

#include "axon_internal.h"

#include <stdbit.h>
#include <string.h>

/* The functions below are compiled once for each type of number. */
#define FOR_EACH_KIND [[gnu::always_inline]] static inline

static constexpr int BYTES = 256;

/* Up to this length an insertion sort is faster. */
static constexpr size_t SHORT = 32;

/* How many more bits than log2(n) to sort by. The top bits of a float are its sign
 * and exponent, which tell few of them apart. */
static constexpr int MORE_BITS = 2;
static constexpr int MORE_BITS_FLOAT = 12;

FOR_EACH_KIND int width_of(axon_num_t kind) {
    switch (kind) {
    case AXON_NUM_I8:
    case AXON_NUM_U8:
        return 1;
    case AXON_NUM_I16:
    case AXON_NUM_U16:
        return 2;
    case AXON_NUM_I32:
    case AXON_NUM_U32:
    case AXON_NUM_F32:
        return 4;
    case AXON_NUM_I64:
    case AXON_NUM_U64:
    case AXON_NUM_F64:
        break;
    }
    return 8;
}

FOR_EACH_KIND uint64_t load(const uint8_t *at, size_t i, axon_num_t kind) {
    uint8_t b = 0;
    uint16_t h = 0;
    uint32_t w = 0;
    uint64_t d = 0;
    switch (width_of(kind)) {
    case 1:
        memcpy(&b, at + i, sizeof b);
        return b;
    case 2:
        memcpy(&h, at + i * sizeof h, sizeof h);
        return h;
    case 4:
        memcpy(&w, at + i * sizeof w, sizeof w);
        return w;
    default:
        memcpy(&d, at + i * sizeof d, sizeof d);
        return d;
    }
}

FOR_EACH_KIND void store(uint8_t *at, size_t i, uint64_t bits, axon_num_t kind) {
    uint8_t b = (uint8_t)bits;
    uint16_t h = (uint16_t)bits;
    uint32_t w = (uint32_t)bits;
    switch (width_of(kind)) {
    case 1:
        memcpy(at + i, &b, sizeof b);
        break;
    case 2:
        memcpy(at + i * sizeof h, &h, sizeof h);
        break;
    case 4:
        memcpy(at + i * sizeof w, &w, sizeof w);
        break;
    default:
        memcpy(at + i * sizeof bits, &bits, sizeof bits);
        break;
    }
}

/*
 * The key of a float: its bits, with those of a negative one turned around. -0.0 is
 * equal to 0.0, and every NaN comes right after infinity.
 */
FOR_EACH_KIND uint64_t float_key(uint64_t bits, uint64_t sign, uint64_t infinity) {
    uint64_t size = bits & (sign - 1);
    if (size > infinity) {
        return sign + infinity + 1;
    }
    return (bits & sign) != 0 ? sign - size : sign + size;
}

FOR_EACH_KIND uint64_t key_of(uint64_t bits, axon_num_t kind) {
    switch (kind) {
    case AXON_NUM_I8:
        return bits ^ 0x80;
    case AXON_NUM_I16:
        return bits ^ 0x8000;
    case AXON_NUM_I32:
        return bits ^ 0x8000'0000;
    case AXON_NUM_I64:
        return bits ^ 0x8000'0000'0000'0000;
    case AXON_NUM_F32:
        return float_key(bits, 0x8000'0000, 0x7f80'0000);
    case AXON_NUM_F64:
        return float_key(bits, 0x8000'0000'0000'0000, 0x7ff0'0000'0000'0000);
    case AXON_NUM_U8:
    case AXON_NUM_U16:
    case AXON_NUM_U32:
    case AXON_NUM_U64:
        break;
    }
    return bits;
}

/* An insertion sort of `at`. False when it gave up after more than `most` moves. */
FOR_EACH_KIND bool insertion_sort(uint8_t *at, size_t n, size_t most, axon_num_t kind) {
    uint64_t before = n > 0 ? key_of(load(at, 0, kind), kind) : 0;
    for (size_t i = 1; i < n; i++) {
        uint64_t x = load(at, i, kind);
        uint64_t key = key_of(x, kind);
        if (before <= key) {
            before = key;
            continue;
        }
        size_t to = i;
        do {
            store(at, to, load(at, to - 1, kind), kind);
            to--;
        } while (to > 0 && key_of(load(at, to - 1, kind), kind) > key);
        store(at, to, x, kind);
        if (i - to > most) {
            return false;
        }
        most -= i - to;
    }
    return true;
}

/*
 * Sorts the elements of `from` into `to` by `bytes` bytes of (key - low), of which
 * the lowest starts at bit `shift`. `from` may be `to`. `spare` is as long as `to`.
 */
FOR_EACH_KIND void sort_by_bytes(uint8_t *to, const uint8_t *from, uint8_t *spare, size_t n,
                                 uint64_t low, int shift, int bytes, axon_num_t kind) {
    size_t counts[8][BYTES];
    memset(counts, 0, (size_t)bytes * sizeof counts[0]);
    /* Each byte moves everything to the other buffer, and the last has to end in `to`. */
    uint8_t *at = bytes % 2 == 0 ? to : spare;
    uint8_t *other = bytes % 2 == 0 ? spare : to;
    for (size_t i = 0; i < n; i++) {
        uint64_t x = load(from, i, kind);
        store(at, i, x, kind);
        uint64_t key = (key_of(x, kind) - low) >> shift;
        for (int b = 0; b < bytes; b++) {
            counts[b][key >> (8 * b) & 0xff]++;
        }
    }
    uint64_t first = (key_of(load(at, 0, kind), kind) - low) >> shift;
    for (int b = 0; b < bytes; b++) {
        size_t *next = counts[b];
        if (next[first >> (8 * b) & 0xff] == n) {
            continue;
        }
        size_t sum = 0;
        for (int v = 0; v < BYTES; v++) {
            size_t count = next[v];
            next[v] = sum;
            sum += count;
        }
        for (size_t i = 0; i < n; i++) {
            uint64_t x = load(at, i, kind);
            uint64_t key = (key_of(x, kind) - low) >> shift;
            store(other, next[key >> (8 * b) & 0xff]++, x, kind);
        }
        uint8_t *moved = other;
        other = at;
        at = moved;
    }
    if (at != to) {
        memcpy(to, at, n * (size_t)width_of(kind));
    }
}

FOR_EACH_KIND void sort(uint8_t *to, const uint8_t *from, size_t n, axon_num_t kind) {
    size_t size = n * (size_t)width_of(kind);
    if (n <= SHORT) {
        memcpy(to, from, size);
        (void)insertion_sort(to, n, SIZE_MAX, kind);
        return;
    }
    uint64_t low = UINT64_MAX;
    uint64_t high = 0;
    uint64_t before = 0;
    bool sorted = true;
    for (size_t i = 0; i < n; i++) {
        uint64_t key = key_of(load(from, i, kind), kind);
        low = key < low ? key : low;
        high = key > high ? key : high;
        sorted &= before <= key;
        before = key;
    }
    if (sorted) {
        memcpy(to, from, size);
        return;
    }
    int bits = (int)stdc_bit_width(high - low);
    int bytes = (bits + 7) / 8;
    int more = kind == AXON_NUM_F32 || kind == AXON_NUM_F64 ? MORE_BITS_FLOAT : MORE_BITS;
    int top = ((int)stdc_bit_width(n) + more + 7) / 8;

    axon_rt_mem_reserve(size);
    uint8_t *spare = axon_heap_alloc(size);
    if (spare == nullptr) {
        axon_rt_mem_release(size);
        axon_rt_fatal("out of memory sorting a list");
    }
    if (top < bytes) {
        sort_by_bytes(to, from, spare, n, low, bits - 8 * top, top, kind);
        from = to;
    }
    if (top >= bytes || !insertion_sort(to, n, n, kind)) {
        sort_by_bytes(to, from, spare, n, low, 0, bytes, kind);
    }
    axon_heap_free(spare, size);
    axon_rt_mem_release(size);
}

void axon_list_sort(axon_list_t *to, const axon_list_t *from, uint32_t kind) {
    const uint8_t *data = from->data;
    int64_t len = from->len;
    if (len <= 0) {
        return;
    }
    size_t n = (size_t)len;
    uint64_t width = (uint64_t)width_of((axon_num_t)kind);
    axon_list_reserve(to, len, width, width);
    switch ((axon_num_t)kind) {
#define KIND(k)                                                                                    \
    case k:                                                                                        \
        sort(to->data, data, n, k);                                                                \
        break;
        KIND(AXON_NUM_I8)
        KIND(AXON_NUM_I16)
        KIND(AXON_NUM_I32)
        KIND(AXON_NUM_I64)
        KIND(AXON_NUM_U8)
        KIND(AXON_NUM_U16)
        KIND(AXON_NUM_U32)
        KIND(AXON_NUM_U64)
        KIND(AXON_NUM_F32)
        KIND(AXON_NUM_F64)
#undef KIND
    }
    to->len = len;
}
