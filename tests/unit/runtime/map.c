/*
 * tests/unit/runtime/map.c - Unit tests for runtime/axon_map.c.
 *
 * Exercises:
 *   1. SipHash-2-4 and the fast hash: values, tag differentiation, and seed sensitivity.
 *   2. RC map lookup and multi-rehash growth.
 *   3. Dead tombstone compaction in axon_map_rehash (m->used == m->len).
 *   4. Seeding rules (succeeds when empty, rejects when non-empty, switches to SipHash).
 *   5. RC key/value drop and retain callbacks across snapshot builders (keys,
 *      values, entries).
 *   6. Region-backed maps and exact live-byte heap accounting.
 *   7. The order of maps, whatever their seeds and the order of their entries.
 *
 * Compiled code puts and removes entries itself (llvmgen/emit/map_table.c), which
 * tests/golden/run/map_table.xo covers. Here `add_entry` and `take_entry` do.
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "test.h"
#include "axon_rt.h"

typedef struct i64_entry_t {
    uint64_t hash;
    uint8_t alive;
    int64_t key;
    int64_t val;
} i64_entry_t;

typedef struct i64_pair_t {
    int64_t key;
    int64_t val;
} i64_pair_t;

static bool i64_eq(const void *a, const void *b) {
    int64_t ka = 0;
    int64_t kb = 0;
    memcpy(&ka, a, sizeof ka);
    memcpy(&kb, b, sizeof kb);
    return ka == kb;
}

static uint64_t hash_i64(const axon_map_t *m, int64_t k) {
    return m->seeded ? axon_map_siphash24(m->k0, m->k1, 1, &k, sizeof k)
                     : axon_map_mix(1, &k, sizeof k);
}

/* Adds an entry with a key that `m` does not have. */
static void add_entry(axon_map_t *m, uint64_t hash, const void *entry, uint64_t size) {
    if ((m->used + 1) * 10 >= m->bucket_cap * 7) {
        axon_map_make_room(m, size);
    }
    axon_map_grow_entries(m, size, 8);
    memcpy((uint8_t *)m->entries + (size_t)m->used * size, entry, size);
    uint64_t slot = hash & (uint64_t)(m->bucket_cap - 1);
    while (m->buckets[slot] >= 0) {
        slot = (slot + 1) & (uint64_t)(m->bucket_cap - 1);
    }
    /* The index, and above it bits of the hash. */
    uint64_t above = hash & ~(uint64_t)(m->bucket_cap - 1) & INT32_MAX;
    m->buckets[slot] = (int32_t)((uint64_t)m->used | above);
    m->used++;
    m->len++;
}

static void add_i64(axon_map_t *m, int64_t key, int64_t val) {
    i64_entry_t e = {.hash = hash_i64(m, key), .alive = 1, .key = key, .val = val};
    add_entry(m, e.hash, &e, sizeof e);
}

/* Takes out entry `idx`, whose key and value are the caller's from then on. */
static void *take_entry(axon_map_t *m, int32_t idx, uint64_t size) {
    uint8_t *entry = (uint8_t *)m->entries + (size_t)idx * size;
    entry[sizeof(uint64_t)] = 0;
    for (int64_t slot = 0; slot < m->bucket_cap; slot++) {
        int32_t bucket = m->buckets[slot];
        if (bucket >= 0 && (bucket & (int32_t)(m->bucket_cap - 1)) == idx) {
            m->buckets[slot] = -2;
        }
    }
    m->len--;
    return entry;
}

/* The value of `key`, which is removed, or -1. */
static int64_t take_i64(axon_map_t *m, int64_t key) {
    int32_t idx = axon_map_find(m, hash_i64(m, key), sizeof(i64_entry_t),
                                offsetof(i64_entry_t, key), &key, i64_eq);
    return idx < 0 ? -1 : ((i64_entry_t *)take_entry(m, idx, sizeof(i64_entry_t)))->val;
}

/* Lengths around the ends of words, which the tag shifts by one byte. */
static void test_siphash_values(void) {
    static const struct {
        uint64_t len;
        uint64_t hash;
    } want[] = {
        {0, UINT64_C(0xa8048f752197f8cb)},
        {1, UINT64_C(0xa41a828442baa772)},
        {6, UINT64_C(0x2c3a8a6230ac4a1f)},
        {7, UINT64_C(0x167ae177f3833fe4)},
        {8, UINT64_C(0xb7f0d8d246f4a8b6)},
        {14, UINT64_C(0xa844d3fe648dad64)},
        {15, UINT64_C(0xbd1433d8a2ac4d2b)},
        {16, UINT64_C(0x886e5403605db91a)},
        {23, UINT64_C(0x3580dcdec7eecede)},
    };
    uint8_t data[24];
    for (size_t i = 0; i < sizeof data; i++) {
        data[i] = (uint8_t)(i * 37 + 200);
    }
    for (size_t i = 0; i < sizeof want / sizeof want[0]; i++) {
        CHECK(axon_map_siphash24(10, 20, 3, data + 1, want[i].len) == want[i].hash);
    }
}

/* Every length up to two rounds of 16 bytes, of zeros: only the length and the tag differ. */
static void test_mix_values(void) {
    static const uint8_t zeros[40];
    uint64_t seen[2 * sizeof zeros];
    size_t n = 0;
    for (uint8_t tag = 3; tag < 5; tag++) {
        for (uint64_t len = 0; len < sizeof zeros; len++) {
            uint64_t h = axon_map_mix(tag, zeros, len);
            for (size_t i = 0; i < n; i++) {
                CHECK(seen[i] != h);
            }
            seen[n++] = h;
        }
    }
    /* Each byte counts, at every length. */
    for (size_t len = 1; len < sizeof zeros; len++) {
        for (size_t at = 0; at < len; at++) {
            uint8_t data[sizeof zeros] = {0};
            data[at] = 1;
            CHECK(axon_map_mix(3, data, len) != axon_map_mix(3, zeros, len));
        }
    }
}

/*
 * Keys that differ only in bits that a weak hash would lose: searches take 2 steps or so in
 * a table with random hashes, and would take hundreds if many keys got the same bucket.
 */
static void test_mix_spreads(void) {
    constexpr int n = 700;
    constexpr uint64_t mask = 1023;
    for (int shift = 0; shift < 54; shift++) {
        bool used[mask + 1] = {0};
        int steps = 0;
        for (uint64_t i = 0; i < n; i++) {
            uint64_t key = i << shift;
            uint64_t slot = axon_map_mix(1, &key, sizeof key) & mask;
            for (steps++; used[slot]; steps++) {
                slot = (slot + 1) & mask;
            }
            used[slot] = true;
        }
        CHECK(steps < 4 * n);
    }
}

static void test_siphash_and_seed_rules(void) {
    int64_t k = 1;
    const char *s = "1";
    uint64_t h_int = axon_map_siphash24(10, 20, 1, &k, sizeof k);
    uint64_t h_int_again = axon_map_siphash24(10, 20, 1, &k, sizeof k);
    uint64_t h_str = axon_map_siphash24(10, 20, 3, s, 1);
    uint64_t h_reseeded = axon_map_siphash24(99, 100, 1, &k, sizeof k);

    CHECK(h_int == h_int_again);
    CHECK(h_int != h_str);
    CHECK(h_int != h_reseeded);

    size_t live0 = axon_rt_mem_live();
    axon_map_t *m = axon_map_new_rc(sizeof(i64_entry_t), alignof(i64_entry_t), axon_map_drop_plain);
    REQUIRE(m != nullptr);
    CHECK(axon_map_len(m) == 0);
    CHECK(!m->seeded);

    CHECK(axon_map_seed(m, 0x1111ULL, 0x2222ULL) == 1);
    CHECK(m->seeded && m->k0 == 0x1111ULL && m->k1 == 0x2222ULL);

    add_i64(m, 42, 100);
    CHECK(axon_map_len(m) == 1);

    /* Non-empty map cannot be reseeded. */
    CHECK(axon_map_seed(m, 0x3333ULL, 0x4444ULL) == 0);
    CHECK(m->k0 == 0x1111ULL && m->k1 == 0x2222ULL);
    axon_map_t *plain = axon_map_new_rc(sizeof(i64_entry_t), alignof(i64_entry_t),
                                        axon_map_drop_plain);
    add_i64(plain, 42, 100);
    CHECK(axon_map_seed(plain, 0, 0) == 0 && !plain->seeded);
    axon_rc_release(plain);

    CHECK(take_i64(m, 42) == 100);
    CHECK(axon_map_len(m) == 0);

    /* Once emptied again, reseeding succeeds. */
    CHECK(axon_map_seed(m, 0x3333ULL, 0x4444ULL) == 1);
    CHECK(m->k0 == 0x3333ULL && m->k1 == 0x4444ULL);

    axon_rc_release(m);
    CHECK(axon_rt_mem_live() == live0);
}

static void test_growth_and_tombstone_compaction(void) {
    size_t live0 = axon_rt_mem_live();
    axon_map_t *m = axon_map_new_rc(sizeof(i64_entry_t), alignof(i64_entry_t), axon_map_drop_plain);
    REQUIRE(m != nullptr);

    /* Insert 48 entries across multiple power-of-two table growths. */
    for (int64_t i = 0; i < 48; i++) {
        add_i64(m, i * 7, i + 1000);
    }
    CHECK(m->len == 48);
    CHECK(m->used == 48);

    /* Remove 40 of the 48 entries to leave dead tombstones in entries/buckets. */
    for (int64_t i = 0; i < 40; i++) {
        CHECK(take_i64(m, i * 7) == i + 1000);
    }
    CHECK(m->len == 8);
    CHECK(m->used == 48);

    /* Force a rehash and verify dead entries are compacted while order holds. */
    axon_map_rehash(m, m->bucket_cap * 2, sizeof(i64_entry_t));
    CHECK(m->len == 8);
    CHECK(m->used == 8);

    axon_list_t *keys = axon_map_keys(m, sizeof(i64_entry_t), offsetof(i64_entry_t, key),
                                      sizeof(int64_t), alignof(int64_t), nullptr,
                                      axon_list_drop_plain);
    axon_list_t *vals = axon_map_values(m, sizeof(i64_entry_t), offsetof(i64_entry_t, val),
                                        sizeof(int64_t), alignof(int64_t), nullptr,
                                        axon_list_drop_plain);
    axon_list_t *pairs =
        axon_map_entries(m, sizeof(i64_entry_t), offsetof(i64_entry_t, key), sizeof(int64_t),
                         offsetof(i64_entry_t, val), sizeof(int64_t), offsetof(i64_pair_t, val),
                         sizeof(i64_pair_t), alignof(i64_pair_t), nullptr, nullptr,
                         axon_list_drop_plain);
    REQUIRE(keys != nullptr && vals != nullptr && pairs != nullptr);
    CHECK(keys->len == 8 && vals->len == 8 && pairs->len == 8);

    const int64_t *kd = (const int64_t *)keys->data;
    const int64_t *vd = (const int64_t *)vals->data;
    const i64_pair_t *pd = (const i64_pair_t *)pairs->data;
    for (int64_t j = 0; j < 8; j++) {
        int64_t want_k = (40 + j) * 7;
        int64_t want_v = (40 + j) + 1000;
        CHECK(kd[j] == want_k);
        CHECK(vd[j] == want_v);
        CHECK(pd[j].key == want_k && pd[j].val == want_v);
        int32_t found = axon_map_find(m, hash_i64(m, want_k), sizeof(i64_entry_t),
                                      offsetof(i64_entry_t, key), &want_k, i64_eq);
        CHECK(found == (int32_t)j);
    }

    axon_rc_release(keys);
    axon_rc_release(vals);
    axon_rc_release(pairs);
    axon_rc_release(m);
    CHECK(axon_rt_mem_live() == live0);
}

typedef struct rc_box_entry_t {
    uint64_t hash;
    uint8_t alive;
    int64_t *key;
    int64_t *val;
} rc_box_entry_t;

typedef struct rc_box_pair_t {
    int64_t *key;
    int64_t *val;
} rc_box_pair_t;

static int g_box_drops = 0;

static void drop_box_payload(void *payload) {
    (void)payload;
    g_box_drops++;
}

static int64_t *make_box(int64_t v) {
    int64_t *p = (int64_t *)axon_rc_alloc(sizeof *p, alignof(int64_t), drop_box_payload);
    if (p != nullptr) {
        *p = v;
    }
    return p;
}

static bool box_ptr_val_eq(const void *a, const void *b) {
    int64_t *pa = nullptr;
    int64_t *pb = nullptr;
    memcpy(&pa, a, sizeof pa);
    memcpy(&pb, b, sizeof pb);
    return *pa == *pb;
}

static void retain_box_slot(void *slot) {
    void *p = nullptr;
    memcpy(&p, slot, sizeof p);
    axon_rc_retain(p);
}

static void drop_rc_box_map(void *payload) {
    axon_map_t *m = (axon_map_t *)payload;
    rc_box_entry_t *es = (rc_box_entry_t *)m->entries;
    for (int64_t i = 0; i < m->used; i++) {
        if (es[i].alive) {
            axon_rc_release(es[i].key);
            axon_rc_release(es[i].val);
        }
    }
    axon_map_free_buffers(m);
}

static void drop_rc_box_pair_list(void *payload) {
    axon_list_t *list = (axon_list_t *)payload;
    rc_box_pair_t *ps = (rc_box_pair_t *)list->data;
    for (int64_t i = 0; i < list->len; i++) {
        axon_rc_release(ps[i].key);
        axon_rc_release(ps[i].val);
    }
    axon_list_free_data(list->data);
}

static void add_boxes(axon_map_t *m, int64_t key, int64_t val) {
    rc_box_entry_t e = {
        .hash = hash_i64(m, key), .alive = 1, .key = make_box(key), .val = make_box(val)};
    add_entry(m, e.hash, &e, sizeof e);
}

static int32_t find_box(const axon_map_t *m, int64_t key) {
    const int64_t *box = &key;
    return axon_map_find(m, hash_i64(m, key), sizeof(rc_box_entry_t), offsetof(rc_box_entry_t, key),
                         &box, box_ptr_val_eq);
}

static void test_rc_element_callbacks_and_region_map(void) {
    size_t live0 = axon_rt_mem_live();
    g_box_drops = 0;

    axon_map_t *m = axon_map_new_rc(sizeof(rc_box_entry_t), alignof(rc_box_entry_t),
                                    drop_rc_box_map);
    REQUIRE(m != nullptr);

    add_boxes(m, 10, 100);
    add_boxes(m, 20, 300);
    int32_t at = find_box(m, 10);
    REQUIRE(at == 0 && find_box(m, 20) == 1 && find_box(m, 30) == -1);

    /* A snapshot retains keys and values. */
    axon_list_t *snap = axon_map_entries(
        m, sizeof(rc_box_entry_t), offsetof(rc_box_entry_t, key), sizeof(int64_t *),
        offsetof(rc_box_entry_t, val), sizeof(int64_t *), offsetof(rc_box_pair_t, val),
        sizeof(rc_box_pair_t), alignof(rc_box_pair_t), retain_box_slot, retain_box_slot,
        drop_rc_box_pair_list);
    REQUIRE(snap != nullptr && snap->len == 2);

    rc_box_entry_t *taken = take_entry(m, at, sizeof *taken);
    axon_rc_release(taken->key);
    axon_rc_release(taken->val);
    CHECK(g_box_drops == 0 && find_box(m, 10) == -1);

    axon_rc_release(m);
    /* Snapshot still keeps all 4 boxes alive until snap releases. */
    const rc_box_pair_t *ps = (const rc_box_pair_t *)snap->data;
    CHECK(*ps[0].key == 10 && *ps[0].val == 100);
    CHECK(*ps[1].key == 20 && *ps[1].val == 300);
    axon_rc_release(snap);
    CHECK(g_box_drops == 4);

    /* Region-backed map frees cleanly on axon_region_destroy. */
    axon_region_t reg;
    axon_region_init(&reg);
    axon_map_t *rm = axon_map_new_region(&reg, sizeof(i64_entry_t), alignof(i64_entry_t));
    REQUIRE(rm != nullptr && rm->owner == nullptr && rm->region == &reg);
    for (int64_t i = 0; i < 20; i++) {
        add_i64(rm, i, i * 2);
    }
    CHECK(rm->len == 20);
    axon_region_destroy(&reg);
    CHECK(axon_rt_mem_live() == live0);
}

static int32_t i64_cmp(const void *a, const void *b) {
    int64_t x = 0;
    int64_t y = 0;
    memcpy(&x, a, sizeof x);
    memcpy(&y, b, sizeof y);
    return (x > y) - (x < y);
}

static uint64_t hash_key(const axon_map_t *m, const void *key) {
    int64_t k = 0;
    memcpy(&k, key, sizeof k);
    return hash_i64(m, k);
}

/* A map of `n` pairs of key and value, with hashes of its own, or the fast ones for seed 0. */
static axon_map_t *map_of(uint64_t seed, const int64_t (*pairs)[2], int n) {
    axon_map_t *m = axon_map_new_rc(sizeof(i64_entry_t), alignof(i64_entry_t), axon_map_drop_plain);
    if (seed != 0) {
        axon_map_seed(m, seed, seed + 1);
    }
    for (int i = 0; i < n; i++) {
        add_i64(m, pairs[i][0], pairs[i][1]);
    }
    return m;
}

static int32_t map_cmp(const axon_map_t *a, const axon_map_t *b) {
    return axon_map_cmp(a, b, sizeof(i64_entry_t), offsetof(i64_entry_t, key),
                        offsetof(i64_entry_t, val), hash_key, i64_eq, i64_cmp, i64_cmp);
}

static void test_order(void) {
    size_t live0 = axon_rt_mem_live();
    /* In ascending order. */
    axon_map_t *maps[] = {
        map_of(1, nullptr, 0),
        map_of(2, (const int64_t[][2]){{9, 9}}, 1),
        map_of(3, (const int64_t[][2]){{2, 5}, {1, 5}}, 2),
        map_of(4, (const int64_t[][2]){{1, 5}, {2, 6}}, 2),
        map_of(5, (const int64_t[][2]){{3, 0}, {1, 5}}, 2),
        map_of(6, (const int64_t[][2]){{1, 6}, {2, 0}}, 2),
        map_of(7, (const int64_t[][2]){{4, 0}, {2, 0}}, 2),
    };
    constexpr int n = sizeof maps / sizeof maps[0];
    for (int i = 0; i < n; i++) {
        for (int j = 0; j < n; j++) {
            int32_t c = map_cmp(maps[i], maps[j]);
            CHECK((c > 0) - (c < 0) == (i > j) - (i < j));
        }
    }
    /* The same entries, put in another order, with one removed, and without a seed. */
    axon_map_t *same = map_of(0, (const int64_t[][2]){{0, 0}, {1, 5}, {2, 5}}, 3);
    CHECK(take_i64(same, 0) == 0);
    CHECK(map_cmp(same, maps[2]) == 0 && map_cmp(maps[2], same) == 0);
    CHECK(map_cmp(same, maps[3]) < 0 && map_cmp(maps[1], same) < 0);
    axon_rc_release(same);
    for (int i = 0; i < n; i++) {
        axon_rc_release(maps[i]);
    }
    CHECK(axon_rt_mem_live() == live0);
}

static void test_list_order(void) {
    int64_t one[] = {1, 2};
    int64_t two[] = {1, 2, 0};
    int64_t three[] = {1, 3};
    /* In ascending order. */
    const axon_list_t lists[] = {
        {.data = nullptr, .len = 0},
        {.data = one, .len = 2},
        {.data = two, .len = 3},
        {.data = three, .len = 2},
    };
    for (int i = 0; i < 4; i++) {
        for (int j = 0; j < 4; j++) {
            int32_t c = axon_list_cmp(&lists[i], &lists[j], sizeof(int64_t), i64_cmp);
            CHECK((c > 0) - (c < 0) == (i > j) - (i < j));
        }
    }
    const axon_list_t copy = lists[2];
    CHECK(axon_list_cmp(&lists[2], &copy, sizeof(int64_t), i64_cmp) == 0);
}

int main(void) {
    RUN(test_siphash_values);
    RUN(test_mix_values);
    RUN(test_mix_spreads);
    RUN(test_siphash_and_seed_rules);
    RUN(test_growth_and_tombstone_compaction);
    RUN(test_rc_element_callbacks_and_region_map);
    RUN(test_order);
    RUN(test_list_order);
    return test_failures != 0;
}
