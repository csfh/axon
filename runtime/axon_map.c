/*
 * runtime/axon_map.c - Reference-semantic open-addressed hash map with
 * compact insertion-ordered entries. Keys are hashed with a few multiplications, or
 * with SipHash-2-4 in a map that `axon_map_seed` gave numbers of its own.
 */

#include "axon_internal.h"

#include <stdlib.h>
#include <string.h>

static constexpr int64_t MAP_INITIAL_BUCKETS = 16;
static constexpr int64_t MAP_INITIAL_ENTRIES = 8;

static constexpr int32_t BUCKET_EMPTY = -1;
[[maybe_unused]] static constexpr int32_t BUCKET_TOMBSTONE = -2;

/* ---- SipHash-2-4 ---- */

static inline uint64_t rotl64(uint64_t x, int b) {
    return (x << b) | (x >> (64 - b));
}

static inline void sipround(uint64_t *v0, uint64_t *v1, uint64_t *v2, uint64_t *v3) {
    *v0 += *v1;
    *v1 = rotl64(*v1, 13);
    *v1 ^= *v0;
    *v0 = rotl64(*v0, 32);
    *v2 += *v3;
    *v3 = rotl64(*v3, 16);
    *v3 ^= *v2;
    *v0 += *v3;
    *v3 = rotl64(*v3, 21);
    *v3 ^= *v0;
    *v2 += *v1;
    *v1 = rotl64(*v1, 17);
    *v1 ^= *v2;
    *v2 = rotl64(*v2, 32);
}

static inline uint64_t load_le64(const uint8_t *p) {
    uint64_t v = 0;
    memcpy(&v, p, sizeof v);
    return v;
}

/* The `n` bytes at `p`, 1 to 7 of them, as the low bytes of a word. */
static inline uint64_t load_le_tail(const uint8_t *p, size_t n) {
    uint64_t v = 0;
    for (size_t i = 0; i < n; i++) {
        v |= (uint64_t)p[i] << (8 * i);
    }
    return v;
}

/*
 * What is hashed is the byte `tag` and then `data`. So each word that goes in has the
 * last byte of the word before it, or the tag, below the first 7 bytes of its own.
 */
uint64_t axon_map_siphash24(uint64_t k0, uint64_t k1, uint8_t tag, const void *data,
                            uint64_t len) {
    uint64_t v0 = UINT64_C(0x736f6d6570736575) ^ k0;
    uint64_t v1 = UINT64_C(0x646f72616e646f6d) ^ k1;
    uint64_t v2 = UINT64_C(0x6c7967656e657261) ^ k0;
    uint64_t v3 = UINT64_C(0x7465646279746573) ^ k1;

    const uint8_t *bytes = data;
    uint64_t left = len;
    uint64_t low = tag;
    for (; left >= 8; left -= 8, bytes += 8) {
        uint64_t word = load_le64(bytes);
        uint64_t m = low | word << 8;
        low = word >> 56;
        v3 ^= m;
        sipround(&v0, &v1, &v2, &v3);
        sipround(&v0, &v1, &v2, &v3);
        v0 ^= m;
    }
    uint64_t b = (len + 1) << 56;
    if (left > 0) {
        low |= load_le_tail(bytes, (size_t)left) << 8;
    }
    if (left == 7) {
        v3 ^= low;
        sipround(&v0, &v1, &v2, &v3);
        sipround(&v0, &v1, &v2, &v3);
        v0 ^= low;
    } else {
        b |= low;
    }
    v3 ^= b;
    sipround(&v0, &v1, &v2, &v3);
    sipround(&v0, &v1, &v2, &v3);
    v0 ^= b;
    v2 ^= 0xff;
    sipround(&v0, &v1, &v2, &v3);
    sipround(&v0, &v1, &v2, &v3);
    sipround(&v0, &v1, &v2, &v3);
    sipround(&v0, &v1, &v2, &v3);
    return v0 ^ v1 ^ v2 ^ v3;
}

/* ---- The hash of maps that were not seeded, after wyhash ---- */

/* Both halves of the product, so that every bit of `x` and `y` counts in the low bits too. */
static inline uint64_t fold_mul(uint64_t x, uint64_t y) {
    axon_u128_t p = (axon_u128_t)x * y;
    return (uint64_t)p ^ (uint64_t)(p >> 64);
}

static inline uint64_t load_le32(const uint8_t *p) {
    uint32_t v = 0;
    memcpy(&v, p, sizeof v);
    return v;
}

uint64_t axon_map_mix(uint8_t tag, const void *data, uint64_t len) {
    const uint8_t *p = data;
    uint64_t left = len;
    uint64_t h = AXON_MIX_START * (tag + 1u);
    for (; left > 16; left -= 16, p += 16) {
        h = fold_mul(h ^ load_le64(p), AXON_MIX_STEP ^ load_le64(p + 8));
    }
    /* The rest as two words, which share bytes if there are fewer than 16. */
    uint64_t a = 0;
    uint64_t b = 0;
    if (left >= 8) {
        a = load_le64(p);
        b = load_le64(p + left - 8);
    } else if (left >= 4) {
        a = load_le32(p);
        b = load_le32(p + left - 4);
    } else if (left > 0) {
        a = (uint64_t)p[0] << 16 | (uint64_t)p[left >> 1] << 8 | p[left - 1];
    }
    return fold_mul(fold_mul(h ^ a, AXON_MIX_STEP ^ b) ^ len, AXON_MIX_END);
}

/* ---- Buffer helpers (with axon_rt_mem_* accounting) ---- */

typedef struct axon_map_buf_hdr_t {
    size_t alloc_size;
    void *raw_alloc;
} axon_map_buf_hdr_t;

static constexpr size_t MAP_HDR_SPAN =
    ((sizeof(axon_map_buf_hdr_t) + alignof(max_align_t) - 1) / alignof(max_align_t)) *
    alignof(max_align_t);

static void *map_buf_alloc(size_t bytes, size_t align) {
    size_t a = axon_normalize_align(align);
    if (a <= alignof(max_align_t)) {
        if (bytes > SIZE_MAX - MAP_HDR_SPAN) {
            axon_rt_fatal("allocation size overflow");
        }
        size_t total = MAP_HDR_SPAN + bytes;
        axon_rt_mem_reserve(total);
        void *raw = axon_heap_alloc(total);
        if (raw == nullptr) {
            axon_rt_mem_release(total);
            axon_rt_fatal("out of memory allocating map buffer");
        }
        uint8_t *payload = (uint8_t *)raw + MAP_HDR_SPAN;
        axon_map_buf_hdr_t *hdr = ((axon_map_buf_hdr_t *)payload) - 1;
        hdr->alloc_size = total;
        hdr->raw_alloc = raw;
        return payload;
    }
    size_t hdr_size = sizeof(axon_map_buf_hdr_t);
    if (bytes > SIZE_MAX - hdr_size || (a - 1) > SIZE_MAX - hdr_size - bytes) {
        axon_rt_fatal("allocation size overflow");
    }
    size_t total = hdr_size + (a - 1) + bytes;
    axon_rt_mem_reserve(total);
    void *raw = axon_heap_alloc(total);
    if (raw == nullptr) {
        axon_rt_mem_release(total);
        axon_rt_fatal("out of memory allocating map buffer");
    }
    uintptr_t payload = axon_align_up((uintptr_t)raw + hdr_size, a);
    axon_map_buf_hdr_t *hdr = ((axon_map_buf_hdr_t *)payload) - 1;
    hdr->alloc_size = total;
    hdr->raw_alloc = raw;
    return (void *)payload;
}

static void map_buf_free(void *data) {
    if (data == nullptr) {
        return;
    }
    axon_map_buf_hdr_t *hdr = ((axon_map_buf_hdr_t *)data) - 1;
    size_t alloc_size = hdr->alloc_size;
    void *raw = hdr->raw_alloc;
    axon_heap_free(raw, alloc_size);
    axon_rt_mem_release(alloc_size);
}

static void *map_buf_realloc(void *old_data, size_t old_copy_bytes, size_t new_bytes,
                             size_t align) {
    if (old_data == nullptr) {
        return map_buf_alloc(new_bytes, align);
    }
    size_t a = axon_normalize_align(align);
    if (a > alignof(max_align_t)) {
        void *new_data = map_buf_alloc(new_bytes, a);
        if (old_copy_bytes > 0) {
            memcpy(new_data, old_data, old_copy_bytes);
        }
        map_buf_free(old_data);
        return new_data;
    }
    if (new_bytes > SIZE_MAX - MAP_HDR_SPAN) {
        axon_rt_fatal("allocation size overflow");
    }
    size_t new_total = MAP_HDR_SPAN + new_bytes;
    axon_map_buf_hdr_t *old_hdr = ((axon_map_buf_hdr_t *)old_data) - 1;
    size_t old_total = old_hdr->alloc_size;
    void *old_raw = old_hdr->raw_alloc;
    axon_rt_mem_resize(old_total, new_total);
    void *new_raw = axon_heap_resize(old_raw, old_total, new_total);
    if (new_raw == nullptr) {
        axon_rt_mem_resize(new_total, old_total);
        axon_rt_fatal("out of memory growing map buffer");
    }
    uint8_t *new_data = (uint8_t *)new_raw + MAP_HDR_SPAN;
    axon_map_buf_hdr_t *new_hdr = ((axon_map_buf_hdr_t *)new_data) - 1;
    new_hdr->alloc_size = new_total;
    new_hdr->raw_alloc = new_raw;
    return new_data;
}

/* The bits of a bucket that are of the hash, in a map with `mask` + 1 buckets. */
static inline uint32_t hash_bits(uint64_t mask) {
    return ~(uint32_t)mask & INT32_MAX;
}

static void init_buckets(int32_t *buckets, int64_t cap) {
    for (int64_t i = 0; i < cap; i++) {
        buckets[i] = BUCKET_EMPTY;
    }
}

/* ---- Public API ---- */

axon_map_t *axon_map_new_region(axon_region_t *r, uint64_t entry_size, uint64_t entry_align) {
    if (r == nullptr) {
        axon_rt_fatal("invalid arguments to axon_map_new_region");
    }
    axon_map_t *m = axon_region_alloc(r, sizeof(axon_map_t), alignof(axon_map_t));
    m->entries = nullptr;
    m->buckets = nullptr;
    m->len = 0;
    m->used = 0;
    m->entry_cap = 0;
    m->bucket_cap = MAP_INITIAL_BUCKETS;
    m->k0 = 0;
    m->k1 = 0;
    m->seeded = false;
    m->owner = nullptr;
    m->region = r;
    if (entry_size > 0) {
        size_t ebytes = axon_mul_size((size_t)MAP_INITIAL_ENTRIES, (size_t)entry_size);
        m->entries = axon_region_alloc(r, ebytes, entry_align);
        m->entry_cap = MAP_INITIAL_ENTRIES;
    }
    size_t bbytes = axon_mul_size((size_t)m->bucket_cap, sizeof(int32_t));
    m->buckets = axon_region_alloc(r, bbytes, alignof(int32_t));
    init_buckets(m->buckets, m->bucket_cap);
    return m;
}

axon_map_t *axon_map_new_rc(uint64_t entry_size, uint64_t entry_align,
                            void (*drop_fn)(void *payload)) {
    axon_map_t *m = axon_rc_alloc(sizeof(axon_map_t), alignof(axon_map_t),
                                  drop_fn != nullptr ? drop_fn : axon_map_drop_plain);
    m->entries = nullptr;
    m->buckets = nullptr;
    m->len = 0;
    m->used = 0;
    m->entry_cap = 0;
    m->bucket_cap = MAP_INITIAL_BUCKETS;
    m->k0 = 0;
    m->k1 = 0;
    m->seeded = false;
    m->owner = m;
    m->region = nullptr;
    if (entry_size > 0) {
        size_t ebytes = axon_mul_size((size_t)MAP_INITIAL_ENTRIES, (size_t)entry_size);
        m->entries = map_buf_alloc(ebytes, entry_align);
        m->entry_cap = MAP_INITIAL_ENTRIES;
    }
    size_t bbytes = axon_mul_size((size_t)m->bucket_cap, sizeof(int32_t));
    m->buckets = map_buf_alloc(bbytes, alignof(int32_t));
    init_buckets(m->buckets, m->bucket_cap);
    return m;
}

axon_map_t *axon_map_copy(const axon_map_t *from, uint64_t entry_size, uint64_t entry_align,
                          void (*drop_fn)(void *payload)) {
    if (from == nullptr) {
        return nullptr;
    }
    axon_map_t *m = axon_rc_alloc(sizeof(axon_map_t), alignof(axon_map_t),
                                  drop_fn != nullptr ? drop_fn : axon_map_drop_plain);
    *m = *from;
    m->owner = m;
    m->region = nullptr;
    if (from->entries != nullptr) {
        m->entries = map_buf_alloc(axon_mul_size((size_t)from->entry_cap, (size_t)entry_size),
                                   entry_align);
        memcpy(m->entries, from->entries, (size_t)from->used * (size_t)entry_size);
    }
    if (from->buckets != nullptr) {
        size_t bytes = axon_mul_size((size_t)from->bucket_cap, sizeof(int32_t));
        m->buckets = map_buf_alloc(bytes, alignof(int32_t));
        memcpy(m->buckets, from->buckets, bytes);
    }
    return m;
}

void axon_map_rehash(axon_map_t *m, int64_t new_bucket_cap, uint64_t entry_size) {
    if (m == nullptr || new_bucket_cap <= 0) {
        return;
    }
    /* As many as before go in the same place: the entries tell all that is in them. */
    int32_t *new_buckets = m->buckets;
    bool moves = new_buckets == nullptr || new_bucket_cap != m->bucket_cap;
    if (moves) {
        size_t bbytes = axon_mul_size((size_t)new_bucket_cap, sizeof(int32_t));
        new_buckets = m->region != nullptr
                          ? axon_region_alloc(m->region, bbytes, alignof(int32_t))
                          : map_buf_alloc(bbytes, alignof(int32_t));
    }
    init_buckets(new_buckets, new_bucket_cap);
    uint64_t mask = (uint64_t)(new_bucket_cap - 1);
    uint32_t tag_bits = hash_bits(mask);
    uint8_t *base = m->entries;
    int64_t write_idx = 0;
    for (int64_t idx = 0; idx < m->used; idx++) {
        uint8_t *ep = base + (size_t)idx * (size_t)entry_size;
        uint8_t alive = ep[sizeof(uint64_t)];
        if (alive == 0) {
            continue;
        }
        if (write_idx != idx) {
            uint8_t *dst = base + (size_t)write_idx * (size_t)entry_size;
            memmove(dst, ep, (size_t)entry_size);
            ep = dst;
        }
        uint64_t h = 0;
        memcpy(&h, ep, sizeof h);
        for (uint64_t slot = h & mask;; slot = (slot + 1) & mask) {
            if (new_buckets[slot] == BUCKET_EMPTY) {
                new_buckets[slot] = (int32_t)((uint32_t)write_idx | ((uint32_t)h & tag_bits));
                break;
            }
        }
        write_idx++;
    }
    m->used = write_idx;
    if (moves && m->region == nullptr) {
        map_buf_free(m->buckets);
    }
    m->buckets = new_buckets;
    m->bucket_cap = new_bucket_cap;
}

void axon_map_make_room(axon_map_t *m, uint64_t entry_size) {
    bool full = (m->len + 1) * 10 >= m->bucket_cap * 5;
    axon_map_rehash(m, full ? m->bucket_cap * 2 : m->bucket_cap, entry_size);
}

void axon_map_grow_entries(axon_map_t *m, uint64_t entry_size, uint64_t entry_align) {
    if (m == nullptr || m->used < m->entry_cap) {
        return;
    }
    int64_t new_cap = m->entry_cap > 0 ? m->entry_cap * 2 : MAP_INITIAL_ENTRIES;
    size_t old_bytes = m->used > 0 ? axon_mul_size((size_t)m->used, (size_t)entry_size) : 0;
    size_t new_bytes = axon_mul_size((size_t)new_cap, (size_t)entry_size);
    if (m->region != nullptr) {
        void *new_entries = axon_region_alloc(m->region, new_bytes, entry_align);
        if (old_bytes > 0 && m->entries != nullptr) {
            memcpy(new_entries, m->entries, old_bytes);
        }
        m->entries = new_entries;
    } else {
        m->entries = map_buf_realloc(m->entries, old_bytes, new_bytes, entry_align);
    }
    m->entry_cap = new_cap;
}

void axon_map_free_buffers(axon_map_t *m) {
    if (m == nullptr) {
        return;
    }
    map_buf_free(m->entries);
    map_buf_free(m->buckets);
    m->entries = nullptr;
    m->buckets = nullptr;
}

void axon_map_drop_plain(void *payload) {
    axon_map_free_buffers(payload);
}

int64_t axon_map_len(const axon_map_t *m) {
    return m != nullptr ? m->len : 0;
}

int64_t axon_map_bucket_index(const axon_map_t *m, uint64_t hash) {
    if (m == nullptr || m->bucket_cap <= 0) {
        return 0;
    }
    return (int64_t)(hash & (uint64_t)(m->bucket_cap - 1));
}

uint8_t axon_map_seed(axon_map_t *m, uint64_t k0, uint64_t k1) {
    if (m == nullptr || m->len != 0) {
        return 0;
    }
    m->k0 = k0;
    m->k1 = k1;
    m->seeded = true;
    m->used = 0;
    if (m->buckets != nullptr && m->bucket_cap > 0) {
        init_buckets(m->buckets, m->bucket_cap);
    }
    return 1;
}

int32_t axon_map_find(const axon_map_t *m, uint64_t hash, uint64_t entry_size,
                      uint64_t key_off, const void *key_ptr,
                      bool (*eq_fn)(const void *a, const void *b)) {
    if (m == nullptr || m->bucket_cap <= 0 || m->buckets == nullptr || m->entries == nullptr) {
        return BUCKET_EMPTY;
    }
    uint64_t mask = (uint64_t)(m->bucket_cap - 1);
    uint32_t tag_bits = hash_bits(mask);
    const uint8_t *base = m->entries;
    for (uint64_t slot = hash & mask;; slot = (slot + 1) & mask) {
        int32_t bucket = m->buckets[slot];
        if (bucket == BUCKET_EMPTY) {
            return BUCKET_EMPTY;
        }
        /* Without the bits of the hash, only the index is left, or more if it is another entry. */
        uint32_t left = (uint32_t)bucket ^ ((uint32_t)hash & tag_bits);
        if (left > (uint32_t)mask) {
            continue;
        }
        int32_t idx = (int32_t)left;
        const uint8_t *ep = base + (size_t)idx * (size_t)entry_size;
        uint64_t eh = 0;
        memcpy(&eh, ep, sizeof eh);
        if (eh == hash && ep[sizeof(uint64_t)] != 0 && eq_fn(ep + key_off, key_ptr)) {
            return idx;
        }
    }
}

int32_t axon_map_cmp(const axon_map_t *a, const axon_map_t *b, uint64_t entry_size,
                     uint64_t key_off,
                     uint64_t val_off, uint64_t (*hash_fn)(const axon_map_t *m, const void *key),
                     bool (*eq_fn)(const void *a, const void *b),
                     int32_t (*key_cmp)(const void *a, const void *b),
                     int32_t (*val_cmp)(const void *a, const void *b)) {
    if (a == b) {
        return 0;
    }
    if (a->len != b->len) {
        return a->len < b->len ? -1 : 1;
    }
    /* The least key so far for which the maps differ, and how they compare by it. */
    const uint8_t *least = nullptr;
    int32_t order = 0;
    for (int side = 0; side < 2; side++) {
        const axon_map_t *m = side == 0 ? a : b;
        const axon_map_t *other = side == 0 ? b : a;
        for (int64_t i = 0; i < m->used; i++) {
            const uint8_t *ep = (const uint8_t *)m->entries + (size_t)i * (size_t)entry_size;
            const uint8_t *key = ep + key_off;
            if (ep[sizeof(uint64_t)] == 0 || (least != nullptr && key_cmp(key, least) >= 0)) {
                continue;
            }
            int32_t at = axon_map_find(other, hash_fn(other, key), entry_size, key_off,
                                       key, eq_fn);
            /* Of as many entries, the map without this key has a greater one in its place. */
            int32_t c = -1;
            if (at >= 0) {
                const uint8_t *found =
                    (const uint8_t *)other->entries + (size_t)at * (size_t)entry_size;
                c = val_cmp(ep + val_off, found + val_off);
            }
            if (c != 0) {
                least = key;
                order = (side == 0) == (c < 0) ? -1 : 1;
            }
        }
    }
    return order;
}

/* Copies one key or value. Most have one of these sizes, and a call for each costs more. */
static inline void copy_field(uint8_t *to, const uint8_t *from, uint64_t size) {
    switch (size) {
    case 0: break;
    case 1: *to = *from; break;
    case 4: memcpy(to, from, 4); break;
    case 8: memcpy(to, from, 8); break;
    case 24: memcpy(to, from, 24); break;
    default: memcpy(to, from, (size_t)size); break;
    }
}

static axon_list_t *snapshot_single_field(const axon_map_t *m, uint64_t entry_size,
                                          uint64_t field_off,
                                          uint64_t field_size, uint64_t field_align,
                                          void (*elem_retain_fn)(void *p),
                                          void (*drop_fn)(void *payload)) {
    int64_t n = m != nullptr ? m->len : 0;
    axon_list_t *list = axon_list_new_rc(n, field_size, field_align, drop_fn);
    if (m == nullptr || n == 0 || m->entries == nullptr) {
        return list;
    }
    const uint8_t *base = m->entries;
    uint8_t *dst = list->data;
    int64_t out_i = 0;
    for (int64_t i = 0; i < m->used && out_i < n; i++) {
        const uint8_t *ep = base + (size_t)i * (size_t)entry_size;
        if (ep[sizeof(uint64_t)] == 0) {
            continue;
        }
        uint8_t *elem = dst + (size_t)out_i * (size_t)field_size;
        copy_field(elem, ep + field_off, field_size);
        if (elem_retain_fn != nullptr) {
            elem_retain_fn(elem);
        }
        out_i++;
    }
    list->len = out_i;
    return list;
}

axon_list_t *axon_map_keys(const axon_map_t *m, uint64_t entry_size, uint64_t key_off,
                           uint64_t key_size, uint64_t key_align,
                           void (*elem_retain_fn)(void *p),
                           void (*drop_fn)(void *payload)) {
    return snapshot_single_field(m, entry_size, key_off, key_size, key_align,
                                 elem_retain_fn, drop_fn);
}

axon_list_t *axon_map_values(const axon_map_t *m, uint64_t entry_size, uint64_t val_off,
                             uint64_t val_size, uint64_t val_align,
                             void (*elem_retain_fn)(void *p),
                             void (*drop_fn)(void *payload)) {
    return snapshot_single_field(m, entry_size, val_off, val_size, val_align,
                                 elem_retain_fn, drop_fn);
}

axon_list_t *axon_map_entries(const axon_map_t *m, uint64_t entry_size, uint64_t key_off,
                              uint64_t key_size, uint64_t val_off, uint64_t val_size,
                              uint64_t pair_val_off, uint64_t pair_size, uint64_t pair_align,
                              void (*key_retain_fn)(void *p),
                              void (*val_retain_fn)(void *p),
                              void (*drop_fn)(void *payload)) {
    int64_t n = m != nullptr ? m->len : 0;
    axon_list_t *list = axon_list_new_rc(n, pair_size, pair_align, drop_fn);
    if (m == nullptr || n == 0 || m->entries == nullptr) {
        return list;
    }
    const uint8_t *base = m->entries;
    uint8_t *dst = list->data;
    int64_t out_i = 0;
    for (int64_t i = 0; i < m->used && out_i < n; i++) {
        const uint8_t *ep = base + (size_t)i * (size_t)entry_size;
        if (ep[sizeof(uint64_t)] == 0) {
            continue;
        }
        uint8_t *pair = dst + (size_t)out_i * (size_t)pair_size;
        if (pair_size > 0) {
            memset(pair, 0, (size_t)pair_size);
        }
        copy_field(pair, ep + key_off, key_size);
        copy_field(pair + pair_val_off, ep + val_off, val_size);
        if (key_retain_fn != nullptr) {
            key_retain_fn(pair);
        }
        if (val_retain_fn != nullptr) {
            val_retain_fn(pair + pair_val_off);
        }
        out_i++;
    }
    list->len = out_i;
    return list;
}
