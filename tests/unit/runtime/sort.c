/*
 * tests/unit/runtime/sort.c - Unit tests for runtime/axon_sort.c.
 *
 * Every type of number is sorted at lengths around the limits of the kernel and
 * with values that lead it down each of its paths. The result has to be, bit for
 * bit, that of a merge sort by the order that `runtime.before` has.
 */

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "test.h"
#include "axon_rt.h"

static constexpr size_t MOST = 5000;
static constexpr uint32_t KINDS = AXON_NUM_F64 + 1;

static const size_t widths[KINDS] = {1, 2, 4, 8, 1, 2, 4, 8, 4, 8};

/* What the elements are like. */
typedef enum values_t {
    ANY_BITS,  /* for a float this includes NaN and infinity */
    SMALL,     /* near 0, on both sides if it has a sign */
    OUTLIERS,  /* close together, but for a few */
    SPECIAL,   /* only the lowest, the highest, 0, -0.0, NaN and the like */
    SORTED,    /* SMALL, in order */
    REVERSED,  /* SMALL, in the opposite order */
    ALL_EQUAL,
    VALUES,
} values_t;

static uint64_t state = 1;

static uint64_t next_random(void) {
    state = state * 6364136223846793005u + 1442695040888963407u;
    return state ^ (state >> 29);
}

static uint64_t from_f64(double x) {
    uint64_t bits = 0;
    memcpy(&bits, &x, sizeof bits);
    return bits;
}

static uint64_t from_f32(float x) {
    uint32_t bits = 0;
    memcpy(&bits, &x, sizeof bits);
    return bits;
}

/* `x` as the bits of a `kind`. */
static uint64_t number(uint32_t kind, int64_t x) {
    return kind == AXON_NUM_F64   ? from_f64((double)x / 8)
           : kind == AXON_NUM_F32 ? from_f32((float)x / 8)
                                : (uint64_t)x;
}

static uint64_t special(uint32_t kind, uint64_t r) {
    static const double floats[] = {0.0, -0.0, 1.0, -1.0, INFINITY, -INFINITY, NAN, -NAN, 5e-324};
    static const uint64_t ints[] = {0, 1, UINT64_MAX, INT64_MAX, 1ull << 63, INT32_MAX,
                                    1ull << 31, INT16_MAX, 1ull << 15, INT8_MAX, 1ull << 7};
    double f = floats[r % (sizeof floats / sizeof floats[0])];
    return kind == AXON_NUM_F64   ? from_f64(f)
           : kind == AXON_NUM_F32 ? from_f32((float)f)
                                : ints[r % (sizeof ints / sizeof ints[0])];
}

static uint64_t value(uint32_t kind, values_t values, size_t i, size_t n) {
    uint64_t r = next_random();
    switch (values) {
    case ANY_BITS:
        return r;
    case OUTLIERS:
        return i % 100 == 7 ? r : number(kind, (int64_t)(r % 5000));
    case SPECIAL:
        return special(kind, r);
    case SORTED:
        return number(kind, (int64_t)(i * 100 / n));
    case REVERSED:
        return number(kind, (int64_t)((n - i) * 100 / n));
    case ALL_EQUAL:
        return number(kind, 42);
    case SMALL:
    case VALUES:
        break;
    }
    return number(kind, (int64_t)(r % 200) - 100);
}

/* `runtime.before` of the two elements. */
static bool before(uint32_t kind, const uint8_t *pa, const uint8_t *pb) {
#define LESS(k, T)                                                                                 \
    case k: {                                                                                      \
        T a = 0;                                                                                   \
        T b = 0;                                                                                   \
        memcpy(&a, pa, sizeof a);                                                                  \
        memcpy(&b, pb, sizeof b);                                                                  \
        return a < b || (a == a && b != b);                                                        \
    }
    switch ((axon_num_t)kind) {
        LESS(AXON_NUM_I8, int8_t)
        LESS(AXON_NUM_I16, int16_t)
        LESS(AXON_NUM_I32, int32_t)
        LESS(AXON_NUM_I64, int64_t)
        LESS(AXON_NUM_U8, uint8_t)
        LESS(AXON_NUM_U16, uint16_t)
        LESS(AXON_NUM_U32, uint32_t)
        LESS(AXON_NUM_U64, uint64_t)
        LESS(AXON_NUM_F32, float)
        LESS(AXON_NUM_F64, double)
    }
#undef LESS
    return false;
}

/* A merge sort of `n` elements at `at`, with room for as many at `spare`. */
static void merge_sort(uint32_t kind, uint8_t *at, uint8_t *spare, size_t n) {
    if (n < 2) {
        return;
    }
    size_t w = widths[kind];
    size_t mid = n / 2;
    merge_sort(kind, at, spare, mid);
    merge_sort(kind, at + mid * w, spare, n - mid);
    size_t i = 0;
    size_t k = mid;
    for (size_t to = 0; to < n; to++) {
        bool right = i == mid || (k < n && before(kind, at + k * w, at + i * w));
        memcpy(spare + to * w, at + (right ? k++ : i++) * w, w);
    }
    memcpy(at, spare, n * w);
}

static void check_sort(uint32_t kind, values_t values, size_t n) {
    static uint8_t want[MOST * 8];
    static uint8_t spare[MOST * 8];
    size_t w = widths[kind];
    axon_list_t *from = axon_list_new_rc((int64_t)n, w, w, nullptr);
    uint8_t *data = from->data;
    for (size_t i = 0; i < n; i++) {
        uint64_t bits = value(kind, values, i, n);
        memcpy(data + i * w, &bits, w);
    }
    from->len = (int64_t)n;
    if (n > 0) {
        memcpy(want, data, n * w);
    }
    merge_sort(kind, want, spare, n);

    axon_list_t *to = axon_list_new_rc(0, w, w, nullptr);
    axon_list_sort(to, from, kind);
    CHECK(to->len == (int64_t)n);
    if (n > 0 && memcmp(to->data, want, n * w) != 0) {
        fprintf(stderr, "kind %u, values %d, length %zu\n", kind, (int)values, n);
        CHECK(false);
    }
    axon_rc_release(to);
    axon_rc_release(from);
}

static void test_all_kinds(void) {
    static const size_t lengths[] = {0,  1,  2,   3,   7,   31,  32,   33,
                                     34, 64, 255, 256, 257, 999, 1025, MOST};
    for (uint32_t kind = 0; kind < KINDS; kind++) {
        for (values_t values = 0; values < VALUES; values++) {
            for (size_t i = 0; i < sizeof lengths / sizeof lengths[0]; i++) {
                check_sort(kind, values, lengths[i]);
            }
        }
    }
}

/* The list that is sorted keeps its elements, and only the result stays in memory. */
static void test_input_and_memory(void) {
    size_t live = axon_rt_mem_live();
    axon_list_t *from = axon_list_new_rc(1000, 8, 8, nullptr);
    int64_t *data = from->data;
    for (int64_t i = 0; i < 1000; i++) {
        data[i] = i * 7919 % 1000;
    }
    from->len = 1000;
    axon_list_t *to = axon_list_new_rc(1000, 8, 8, nullptr);
    size_t with_lists = axon_rt_mem_live();
    axon_list_sort(to, from, AXON_NUM_I64);
    CHECK(axon_rt_mem_live() == with_lists);
    const int64_t *sorted = to->data;
    for (int64_t i = 0; i < 1000; i++) {
        CHECK(data[i] == i * 7919 % 1000);
        CHECK(sorted[i] == i);
    }
    axon_rc_release(to);
    axon_rc_release(from);
    CHECK(axon_rt_mem_live() == live);
}

int main(void) {
    RUN(test_all_kinds);
    RUN(test_input_and_memory);
    return test_failures != 0;
}
