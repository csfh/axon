/*
 * tests/unit/runtime/heap.c - Unit tests for runtime/axon_heap.c.
 *
 * The runtime these tests link to uses plain malloc() for the sanitizers, so the
 * real allocator is compiled in here under other names.
 */

#define AXON_HEAP_TEST
#define axon_heap_alloc test_alloc
#define axon_heap_free test_free
#define axon_heap_resize test_resize
#define axon_heap_leave test_leave
#include "../../../runtime/axon_heap.c"

#include "test.h"

static void test_kinds(void) {
    size_t last_size = 0;
    uint32_t last_kind = 0;
    for (size_t want = 0; want <= LARGEST; want++) {
        size_t size = want;
        uint32_t kind = kind_of(&size);
        bool grows = kind == last_kind ? size == last_size || want == 0
                                       : kind == last_kind + 1 && size > last_size;
        bool fits = size >= want && size % STEP == 0 && size - want <= STEP + want / 4;
        if (!grows || !fits || kind >= KINDS) {
            CHECK(grows);
            CHECK(fits);
            CHECK(kind < KINDS);
            return;
        }
        last_size = size;
        last_kind = kind;
    }
    CHECK(last_kind == KINDS - 1 && last_size == LARGEST);
}

static void test_reuse_and_resize(void) {
    void *a = test_alloc(100);
    test_free(a, 100);
    CHECK(test_alloc(120) == a); /* of the same kind */
    CHECK(test_resize(a, 120, 128) == a);
    memset(a, 7, 128);
    uint8_t *b = test_resize(a, 128, 4000);
    REQUIRE(b != nullptr && b != a);
    CHECK(b[0] == 7 && b[127] == 7);
    b[3999] = 9;
    b = test_resize(b, 4000, LARGEST + 1); /* now one of malloc() */
    REQUIRE(b != nullptr);
    CHECK(b[127] == 7 && b[3999] == 9);
    b = test_resize(b, LARGEST + 1, LARGEST * 2);
    CHECK(b != nullptr && b[3999] == 9);
    b = test_resize(b, LARGEST * 2, 10);
    CHECK(b != nullptr && b[9] == 7);
    test_free(b, 10);
    test_free(nullptr, 10);
}

static bool on_line(const uint8_t *block) {
    return ((uintptr_t)block + AXON_LIST_HEADER) % LINE == 0;
}

static void test_lines(void) {
    /* Small blocks in between move the place where the next one is cut. */
    for (size_t size = SMALL + 1; size <= LARGEST; size += size / 7) {
        CHECK(test_alloc(STEP) != nullptr);
        CHECK(on_line(test_alloc(size)));
    }
}

/* A block goes to a new chunk if only what is left out in front of it is missing. */
static void test_end_of_chunk(void) {
    static alignas(4096) uint8_t chunk[8 * LINE];
    static constexpr size_t SIZE = 6 * LINE;
    tls_has_chunk = true;
    for (size_t skip = 0; skip < LINE; skip += alignof(max_align_t)) {
        tls_chunk = chunk + skip;
        tls_chunk_left = SIZE;
        bool fits = on_line(chunk + skip);
        uint8_t *block = cut(SIZE);
        REQUIRE(block != nullptr);
        CHECK((block == chunk + skip) == fits);
        CHECK(on_line(block) && tls_chunk == block + SIZE);
        CHECK(fits ? tls_chunk_left == 0 : tls_chunk_left > SIZE && tls_chunk_left < HUGE);
        if (!fits) {
            free((void *)((uintptr_t)block / HUGE * HUGE));
        }
    }
    tls_chunk_left = 0;
}

/* The smallest rest of a chunk that a thread leaves has room for the largest block. */
static void test_smallest_rest(void) {
    static alignas(4096) uint8_t chunk[LARGEST + 2 * LINE];
    for (size_t skip = 0; skip < LINE; skip += alignof(max_align_t)) {
        tls_chunk = chunk + skip;
        tls_chunk_left = LARGEST + LINE;
        test_leave();
        CHECK(rests == (block_t *)(chunk + skip));
        uint8_t *block = cut(LARGEST);
        CHECK(on_line(block));
        CHECK(block >= chunk + skip && block + LARGEST <= chunk + skip + LARGEST + LINE);
        CHECK(tls_chunk + tls_chunk_left == chunk + skip + LARGEST + LINE);
        tls_chunk = chunk;
        tls_chunk_left = LARGEST + LINE - 1;
        test_leave();
        CHECK(rests == nullptr && tls_chunk_left == 0);
    }
}

/* Threads trade blocks through a table: each block has to hold what the thread
 * that filled it wrote, wherever it is freed. */
static constexpr size_t PLACES = 512;
static _Atomic(uint32_t *) places[PLACES];
static _Atomic(uint32_t) broken;

static size_t bytes_of(uint32_t seed) {
    return 8 + (seed % 97 == 0 ? seed % 90000 : seed % 700);
}

static void drop(uint32_t *block) {
    if (block == nullptr) {
        return;
    }
    size_t words = bytes_of(block[0]) / sizeof *block;
    for (size_t i = 1; i < words; i++) {
        if (block[i] != block[0] + i) {
            atomic_fetch_add(&broken, 1);
            break;
        }
    }
    test_free(block, bytes_of(block[0]));
}

static void *trade(void *arg) {
    uint32_t seed = (uint32_t)(uintptr_t)arg * 7919;
    for (int n = 0; n < 40000; n++) {
        seed = seed * 1664525 + 1013904223;
        uint32_t id = seed >> 8;
        uint32_t *block = test_alloc(bytes_of(id));
        for (size_t i = 0; i < bytes_of(id) / sizeof *block; i++) {
            block[i] = id + (uint32_t)i;
        }
        drop(atomic_exchange(&places[seed % PLACES], block));
    }
    test_leave();
    return nullptr;
}

static void test_threads(void) {
    pthread_t threads[8];
    for (uintptr_t round = 0; round < 2; round++) {
        for (uintptr_t i = 0; i < 8; i++) {
            REQUIRE(pthread_create(&threads[i], nullptr, trade, (void *)(i + 1)) == 0);
        }
        for (size_t i = 0; i < 8; i++) {
            CHECK(pthread_join(threads[i], nullptr) == 0);
        }
    }
    for (size_t i = 0; i < PLACES; i++) {
        drop(atomic_exchange(&places[i], nullptr));
    }
    CHECK(atomic_load(&broken) == 0);
}

int main(void) {
    RUN(test_kinds);
    RUN(test_reuse_and_resize);
    RUN(test_lines);
    RUN(test_end_of_chunk);
    RUN(test_smallest_rest);
    RUN(test_threads);
    return test_failures != 0;
}
