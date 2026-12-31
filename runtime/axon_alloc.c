/*
 * runtime/axon_alloc.c - Per-scope bump regions, RC fallback heap, and stats.
 */

#include "axon_internal.h"

#include <stdatomic.h>
#include <stdlib.h>

/* First default region chunk size (including chunk header): 4 KiB. */
static constexpr size_t AXON_REGION_INITIAL_CHUNK = 4096;
/* Maximum geometric growth cap for default region chunks: 1 MiB. */
static constexpr size_t AXON_REGION_MAX_CHUNK = 1024 * 1024;

struct axon_region_chunk_t {
    axon_region_chunk_t *next;
    size_t alloc_size;
};

static _Atomic(size_t) rt_mem_live = 0;
static _Atomic(size_t) rt_mem_peak = 0;
static _Atomic(size_t) rt_mem_limit = 0;

[[noreturn]]
void axon_rt_mem_exceeded(size_t used, size_t requested, size_t limit) {
    fflush(stdout);
    fprintf(stderr,
            "axon runtime: memory limit exceeded (used %zu B, requested %zu B, limit %zu B)\n",
            used, requested, limit);
    fflush(stderr);
    _Exit(1);
}

/*
 * Once tasks run, each thread takes memory from the count in slabs, so that they
 * do not all wait for the same few bytes at every allocation. What a thread has
 * taken and not used is its credit. Without tasks a slab is empty and the count
 * exact.
 */
static constexpr size_t AXON_MEM_SLAB = 256 * 1024;
static _Atomic(size_t) rt_mem_slab = 0;
static thread_local size_t tls_mem_credit = 0;

/*
 * Whether threads of tasks run. Until then counts need no atomic updates, which take
 * several times as long as plain ones. The first task sets this before it has a thread,
 * and it is cleared once the last thread has ended, so no thread sees it change.
 */
static bool rt_shared = false;
static bool axon_rt_stats_enabled = false;
uint8_t axon_rt_rc_mode = AXON_RC_PLAIN;

void axon_rt_share(bool on) {
    rt_shared = on;
    axon_rt_rc_mode = axon_rt_stats_enabled ? AXON_RC_STATS
                      : rt_shared           ? AXON_RC_ATOMIC
                                            : AXON_RC_PLAIN;
}

/* Sets `*at` from `*cur` to `next`. If another thread was first, `*cur` gets what it set. */
static bool set_from(_Atomic(size_t) *at, size_t *cur, size_t next) {
    if (!rt_shared) {
        atomic_store_explicit(at, next, memory_order_relaxed);
        return true;
    }
    return atomic_compare_exchange_weak_explicit(at, cur, next, memory_order_relaxed,
                                                 memory_order_relaxed);
}

bool axon_rt_mem_try_reserve(size_t bytes) {
    if (bytes <= tls_mem_credit) {
        tls_mem_credit -= bytes;
        return true;
    }
    size_t need = bytes - tls_mem_credit;
    size_t slab = atomic_load_explicit(&rt_mem_slab, memory_order_relaxed);
    size_t limit = atomic_load_explicit(&rt_mem_limit, memory_order_relaxed);
    slab = limit > 0 && slab > limit / 64 ? limit / 64 : slab;
    size_t cur = atomic_load_explicit(&rt_mem_live, memory_order_relaxed);
    size_t next = 0;
    do {
        if (limit > 0 && (need > limit || cur > limit - need)) {
            return false;
        }
        if (need > SIZE_MAX - slab - cur) {
            return false;
        }
        slab = limit > 0 && cur + need + slab > limit ? 0 : slab;
        next = cur + need + slab;
    } while (!set_from(&rt_mem_live, &cur, next));
    tls_mem_credit = slab;
    size_t peak = atomic_load_explicit(&rt_mem_peak, memory_order_relaxed);
    while (next > peak && !set_from(&rt_mem_peak, &peak, next)) {
    }
    return true;
}

void axon_rt_mem_reserve(size_t bytes) {
    if (axon_rt_mem_try_reserve(bytes)) {
        return;
    }
    size_t limit = atomic_load_explicit(&rt_mem_limit, memory_order_relaxed);
    if (limit == 0) {
        axon_rt_fatal("allocation size overflow");
    }
    size_t cur = atomic_load_explicit(&rt_mem_live, memory_order_relaxed);
    axon_rt_mem_exceeded(cur - tls_mem_credit, bytes, limit);
}

/* Gives back credit beyond `keep` bytes. */
static void return_credit(size_t keep) {
    if (tls_mem_credit > keep) {
        size_t bytes = tls_mem_credit - keep;
        tls_mem_credit = keep;
        size_t cur = atomic_load_explicit(&rt_mem_live, memory_order_relaxed);
        while (!set_from(&rt_mem_live, &cur, bytes <= cur ? cur - bytes : 0)) {
        }
    }
}

void axon_rt_mem_release(size_t bytes) {
    tls_mem_credit += bytes;
    size_t slab = atomic_load_explicit(&rt_mem_slab, memory_order_relaxed);
    if (tls_mem_credit > slab * 2) {
        return_credit(slab);
    }
}

void axon_rt_mem_share(bool on) {
    atomic_store_explicit(&rt_mem_slab, on ? AXON_MEM_SLAB : 0, memory_order_relaxed);
    return_credit(0);
}

void axon_rt_mem_resize(size_t old_bytes, size_t new_bytes) {
    if (new_bytes > old_bytes) {
        axon_rt_mem_reserve(new_bytes - old_bytes);
    } else if (old_bytes > new_bytes) {
        axon_rt_mem_release(old_bytes - new_bytes);
    }
}

void axon_rt_mem_set_limit(size_t bytes) {
    atomic_store_explicit(&rt_mem_limit, bytes, memory_order_relaxed);
}

size_t axon_rt_mem_limit(void) {
    return atomic_load_explicit(&rt_mem_limit, memory_order_relaxed);
}

size_t axon_rt_mem_live(void) {
    return atomic_load_explicit(&rt_mem_live, memory_order_relaxed) - tls_mem_credit;
}

size_t axon_rt_mem_peak(void) {
    return atomic_load_explicit(&rt_mem_peak, memory_order_relaxed);
}

void axon_rt_mem_reset(void) {
    tls_mem_credit = 0;
    atomic_store_explicit(&rt_mem_live, 0, memory_order_relaxed);
    atomic_store_explicit(&rt_mem_peak, 0, memory_order_relaxed);
}

[[noreturn]]
void axon_rt_fatal(const char *msg) {
    fflush(stdout);
    fprintf(stderr, "axon runtime: %s\n", msg);
    fflush(stderr);
    _Exit(1);
}

void axon_os_exit(int64_t code, const char *msg, int64_t len) {
    fflush(stdout);
    if (len > 0) {
        (void)fwrite(msg, 1, (size_t)len, stderr);
    }
    fflush(stderr);
    _Exit((int)code);
}

void axon_rt_contract_fail(const char *msg, int64_t len) {
    fflush(stdout);
    fputs("axon runtime: ", stderr);
    if (len > 0) {
        (void)fwrite(msg, 1, (size_t)len, stderr);
    }
    fputc('\n', stderr);
    /*
     * The program ends where it stands, as at a trap, without unwinding what
     * it holds. _Exit() runs no exit handlers, so a leak checker does not
     * report those values as lost.
     */
    fflush(stderr);
    _Exit(1);
}

size_t axon_normalize_align(uint64_t align) {
    if (align == 0) {
        return 1;
    }
    if ((align & (align - 1)) != 0 || align > SIZE_MAX) {
        axon_rt_fatal("allocation alignment must be a power of two");
    }
    return (size_t)align;
}

uintptr_t axon_align_up(uintptr_t val, size_t align) {
    size_t mask = align - 1;
    if (val > UINTPTR_MAX - mask) {
        axon_rt_fatal("allocation address overflow");
    }
    return (val + mask) & ~mask;
}

size_t axon_mul_size(size_t a, size_t b) {
    if (a != 0 && b > SIZE_MAX / a) {
        axon_rt_fatal("allocation size overflow");
    }
    return a * b;
}

static size_t axon_next_chunk_size(size_t current) {
    if (current < AXON_REGION_INITIAL_CHUNK) {
        return AXON_REGION_INITIAL_CHUNK;
    }
    if (current >= AXON_REGION_MAX_CHUNK || current > AXON_REGION_MAX_CHUNK / 2) {
        return AXON_REGION_MAX_CHUNK;
    }
    return current * 2;
}

typedef struct axon_rt_atomic_stats_t {
    _Atomic(uint64_t) region_inits;
    _Atomic(uint64_t) region_allocs;
    _Atomic(uint64_t) region_bytes;
    _Atomic(uint64_t) region_chunks;
    _Atomic(uint64_t) rc_allocs;
    _Atomic(uint64_t) rc_bytes;
    _Atomic(uint64_t) rc_retains;
    _Atomic(uint64_t) rc_releases;
    _Atomic(uint64_t) rc_frees;
} axon_rt_atomic_stats_t;

static axon_rt_atomic_stats_t axon_rt_stats = {0};

void axon_rt_stats_reset(bool enable) {
    atomic_store_explicit(&axon_rt_stats.region_inits, 0, memory_order_relaxed);
    atomic_store_explicit(&axon_rt_stats.region_allocs, 0, memory_order_relaxed);
    atomic_store_explicit(&axon_rt_stats.region_bytes, 0, memory_order_relaxed);
    atomic_store_explicit(&axon_rt_stats.region_chunks, 0, memory_order_relaxed);
    atomic_store_explicit(&axon_rt_stats.rc_allocs, 0, memory_order_relaxed);
    atomic_store_explicit(&axon_rt_stats.rc_bytes, 0, memory_order_relaxed);
    atomic_store_explicit(&axon_rt_stats.rc_retains, 0, memory_order_relaxed);
    atomic_store_explicit(&axon_rt_stats.rc_releases, 0, memory_order_relaxed);
    atomic_store_explicit(&axon_rt_stats.rc_frees, 0, memory_order_relaxed);
    axon_rt_stats_enabled = enable;
    axon_rt_share(rt_shared);
    if (enable) {
        axon_rt_mem_reset();
    }
}

axon_rt_stats_t axon_rt_stats_get(void) {
    axon_rt_stats_t st = {
        .region_inits = atomic_load_explicit(&axon_rt_stats.region_inits, memory_order_relaxed),
        .region_allocs = atomic_load_explicit(&axon_rt_stats.region_allocs, memory_order_relaxed),
        .region_bytes = atomic_load_explicit(&axon_rt_stats.region_bytes, memory_order_relaxed),
        .region_chunks = atomic_load_explicit(&axon_rt_stats.region_chunks, memory_order_relaxed),
        .rc_allocs = atomic_load_explicit(&axon_rt_stats.rc_allocs, memory_order_relaxed),
        .rc_bytes = atomic_load_explicit(&axon_rt_stats.rc_bytes, memory_order_relaxed),
        .rc_retains = atomic_load_explicit(&axon_rt_stats.rc_retains, memory_order_relaxed),
        .rc_releases = atomic_load_explicit(&axon_rt_stats.rc_releases, memory_order_relaxed),
        .rc_frees = atomic_load_explicit(&axon_rt_stats.rc_frees, memory_order_relaxed),
        .peak_bytes = (uint64_t)axon_rt_mem_peak(),
    };
    return st;
}

void axon_region_init(axon_region_t *r) {
    if (r == nullptr) {
        axon_rt_fatal("axon_region_init called with NULL region");
    }
    if (axon_rt_stats_enabled) {
        atomic_fetch_add_explicit(&axon_rt_stats.region_inits, 1, memory_order_relaxed);
    }
    r->head = nullptr;
    r->cur = r->inline_buf;
    r->end = r->inline_buf + sizeof r->inline_buf;
    r->next_size = AXON_REGION_INITIAL_CHUNK;
}

void *axon_region_alloc(axon_region_t *r, uint64_t size, uint64_t align) {
    if (r == nullptr) {
        axon_rt_fatal("axon_region_alloc called with NULL region");
    }
    size_t a = axon_normalize_align(align);
    if (size == 0) {
        return nullptr;
    }
    if (size > SIZE_MAX) {
        axon_rt_fatal("region allocation size overflow");
    }
    size_t sz = (size_t)size;
    if (axon_rt_stats_enabled) {
        atomic_fetch_add_explicit(&axon_rt_stats.region_allocs, 1, memory_order_relaxed);
        atomic_fetch_add_explicit(&axon_rt_stats.region_bytes, size, memory_order_relaxed);
    }

    /* Fast path: bump inside the active chunk. */
    if (r->cur != nullptr) {
        uintptr_t p = axon_align_up((uintptr_t)r->cur, a);
        uintptr_t end = (uintptr_t)r->end;
        if (p <= end && sz <= end - p) {
            r->cur = (uint8_t *)(p + sz);
            return (void *)p;
        }
    }

    size_t hdr_size = sizeof(axon_region_chunk_t);
    size_t next_sz = r->next_size >= AXON_REGION_INITIAL_CHUNK ? r->next_size
                                                             : AXON_REGION_INITIAL_CHUNK;

    /*
     * Check whether the allocation fits in a fresh default chunk even in the
     * worst-case alignment padding scenario.
     */
    size_t usable_default = next_sz > hdr_size ? next_sz - hdr_size : 0;
    bool needs_dedicated = (sz > usable_default) || ((a - 1) > usable_default - sz);

    if (needs_dedicated) {
        if (sz > SIZE_MAX - hdr_size || (a - 1) > SIZE_MAX - hdr_size - sz) {
            axon_rt_fatal("region allocation size overflow");
        }
        size_t total = hdr_size + (a - 1) + sz;
        axon_rt_mem_reserve(total);
        axon_region_chunk_t *chunk = axon_heap_alloc(total);
        if (chunk == nullptr) {
            axon_rt_mem_release(total);
            axon_rt_fatal("out of memory in region allocation");
        }
        chunk->alloc_size = total;
        if (axon_rt_stats_enabled) {
            atomic_fetch_add_explicit(&axon_rt_stats.region_chunks, 1, memory_order_relaxed);
        }
        /*
         * Insert dedicated chunks behind the active chunk so bumping keeps
         * using any free space remaining in `r->head`.
         */
        if (r->head != nullptr) {
            chunk->next = r->head->next;
            r->head->next = chunk;
        } else {
            chunk->next = nullptr;
            r->head = chunk;
        }
        uintptr_t base = (uintptr_t)chunk + hdr_size;
        uintptr_t aligned = axon_align_up(base, a);
        return (void *)aligned;
    }

    axon_rt_mem_reserve(next_sz);
    axon_region_chunk_t *chunk = axon_heap_alloc(next_sz);
    if (chunk == nullptr) {
        axon_rt_mem_release(next_sz);
        axon_rt_fatal("out of memory in region allocation");
    }
    chunk->alloc_size = next_sz;
    if (axon_rt_stats_enabled) {
        atomic_fetch_add_explicit(&axon_rt_stats.region_chunks, 1, memory_order_relaxed);
    }
    chunk->next = r->head;
    r->head = chunk;
    r->next_size = axon_next_chunk_size(next_sz);

    uint8_t *raw_start = (uint8_t *)chunk + hdr_size;
    uint8_t *raw_end = (uint8_t *)chunk + next_sz;
    uintptr_t aligned = axon_align_up((uintptr_t)raw_start, a);
    r->cur = (uint8_t *)(aligned + sz);
    r->end = raw_end;
    return (void *)aligned;
}

void axon_region_destroy(axon_region_t *r) {
    if (r == nullptr) {
        return;
    }
    axon_region_chunk_t *chunk = r->head;
    while (chunk != nullptr) {
        axon_region_chunk_t *next = chunk->next;
        size_t alloc_size = chunk->alloc_size;
        axon_heap_free(chunk, alloc_size);
        axon_rt_mem_release(alloc_size);
        chunk = next;
    }
    r->head = nullptr;
    r->cur = nullptr;
    r->end = nullptr;
    r->next_size = 0;
}

void *axon_rc_alloc(uint64_t size, uint64_t align, void (*drop_fn)(void *payload)) {
    size_t req_align = axon_normalize_align(align);
    size_t hdr_align = alignof(axon_rc_header_t);
    size_t eff_align = req_align > hdr_align ? req_align : hdr_align;
    if (size > SIZE_MAX) {
        axon_rt_fatal("refcount allocation size overflow");
    }
    size_t sz = (size_t)size;
    size_t hdr_size = sizeof(axon_rc_header_t);
    if (sz > SIZE_MAX - hdr_size || (eff_align - 1) > SIZE_MAX - hdr_size - sz) {
        axon_rt_fatal("refcount allocation size overflow");
    }
    size_t total = hdr_size + (eff_align - 1) + sz;
    axon_rt_mem_reserve(total);
    void *raw = axon_heap_alloc(total);
    if (raw == nullptr) {
        axon_rt_mem_release(total);
        axon_rt_fatal("out of memory in refcount allocation");
    }
    if (axon_rt_stats_enabled) {
        atomic_fetch_add_explicit(&axon_rt_stats.rc_allocs, 1, memory_order_relaxed);
        atomic_fetch_add_explicit(&axon_rt_stats.rc_bytes, size, memory_order_relaxed);
    }
    uintptr_t base = (uintptr_t)raw + hdr_size;
    uintptr_t payload = axon_align_up(base, eff_align);
    axon_rc_header_t *hdr = ((axon_rc_header_t *)payload) - 1;
    atomic_init(&hdr->count, 1);
    hdr->drop_fn = drop_fn;
    hdr->raw_alloc = raw;
    hdr->alloc_size = total;
    return (void *)payload;
}

/* Changes the size of a block of bytes that has one owner; it may move. */
void *axon_rc_resize(void *payload, size_t size) {
    axon_rc_header_t *hdr = ((axon_rc_header_t *)payload) - 1;
    size_t before = (size_t)((uint8_t *)payload - (uint8_t *)hdr->raw_alloc);
    size_t old = hdr->alloc_size;
    if (size > SIZE_MAX - before) {
        axon_rt_fatal("refcount allocation size overflow");
    }
    axon_rt_mem_resize(old, before + size);
    uint8_t *raw = axon_heap_resize(hdr->raw_alloc, old, before + size);
    if (raw == nullptr) {
        axon_rt_fatal("out of memory in refcount allocation");
    }
    hdr = ((axon_rc_header_t *)(raw + before)) - 1;
    hdr->raw_alloc = raw;
    hdr->alloc_size = before + size;
    return raw + before;
}

/* Adds `by` to the count and returns what it was. */
static size_t add_to_count(axon_rc_header_t *hdr, size_t by, memory_order order) {
    if (rt_shared) {
        return atomic_fetch_add_explicit(&hdr->count, by, order);
    }
    size_t prev = atomic_load_explicit(&hdr->count, memory_order_relaxed);
    atomic_store_explicit(&hdr->count, prev + by, memory_order_relaxed);
    return prev;
}

void axon_rc_bad_retain(size_t prev) {
    axon_rt_fatal(prev == 0 ? "axon_rc_retain on released object" : "refcount overflow");
}

void axon_rc_release_last(void *payload, size_t prev) {
    if (prev != 1) {
        axon_rt_fatal("axon_rc_release on already-released object");
    }
    if (axon_rt_stats_enabled) {
        atomic_fetch_add_explicit(&axon_rt_stats.rc_frees, 1, memory_order_relaxed);
    }
    axon_rc_header_t *hdr = ((axon_rc_header_t *)payload) - 1;
    void (*drop_fn)(void *) = hdr->drop_fn;
    void *raw = hdr->raw_alloc;
    size_t alloc_size = hdr->alloc_size;
    if (drop_fn != nullptr) {
        drop_fn(payload);
    }
    axon_heap_free(raw, alloc_size);
    axon_rt_mem_release(alloc_size);
}

void axon_rc_retain(void *payload) {
    if (payload == nullptr) {
        return;
    }
    axon_rc_header_t *hdr = ((axon_rc_header_t *)payload) - 1;
    size_t prev = add_to_count(hdr, 1, memory_order_relaxed);
    if (prev + 1 <= 1) {
        axon_rc_bad_retain(prev);
    }
    if (axon_rt_stats_enabled) {
        atomic_fetch_add_explicit(&axon_rt_stats.rc_retains, 1, memory_order_relaxed);
    }
}

void axon_rc_retain_many(void *payload, size_t n) {
    size_t prev = add_to_count(((axon_rc_header_t *)payload) - 1, n, memory_order_relaxed);
    if (prev == 0 || prev > SIZE_MAX - n) {
        axon_rc_bad_retain(prev);
    }
    if (axon_rt_stats_enabled) {
        atomic_fetch_add_explicit(&axon_rt_stats.rc_retains, n, memory_order_relaxed);
    }
}

void axon_rc_release(void *payload) {
    if (payload == nullptr) {
        return;
    }
    axon_rc_header_t *hdr = ((axon_rc_header_t *)payload) - 1;
    if (axon_rt_stats_enabled) {
        atomic_fetch_add_explicit(&axon_rt_stats.rc_releases, 1, memory_order_relaxed);
    }
    size_t prev = add_to_count(hdr, (size_t)-1, memory_order_acq_rel);
    if (prev <= 1) {
        axon_rc_release_last(payload, prev);
    }
}

/*
 * A block for a string that grows has room at its end, and the very last word tells how many
 * bytes are in use. A string that ends right there can be continued even if others have it too:
 * they do not look behind their own end. The first one to do so gets the place, and a string
 * that ends before it has to be copied. Such a block is known by its drop function.
 */
static void drop_growing(void *) {}

static _Atomic size_t *used_of(const axon_rc_header_t *hdr) {
    uintptr_t end = (uintptr_t)hdr->raw_alloc + hdr->alloc_size - sizeof(size_t);
    return (_Atomic size_t *)(end & ~(uintptr_t)(alignof(size_t) - 1));
}

/* What a growing block needs for `room` bytes. */
static size_t with_used(size_t room) {
    return room <= SIZE_MAX - 2 * sizeof(size_t) ? room + 2 * sizeof(size_t) : SIZE_MAX;
}

char *axon_rc_alloc_growing(size_t used, size_t room) {
    char *payload = axon_rc_alloc(with_used(room), 1, drop_growing);
    atomic_init(used_of((const axon_rc_header_t *)(const void *)payload - 1), used);
    return payload;
}

char *axon_rc_grow(void *payload, size_t len, size_t total, bool takes) {
    axon_rc_header_t *hdr = (axon_rc_header_t *)payload - 1;
    bool growing = hdr->drop_fn == drop_growing;
    if (!growing && (!takes || hdr->drop_fn != nullptr)) {
        return nullptr;
    }
    const char *end = growing ? (const char *)used_of(hdr)
                              : (const char *)hdr->raw_alloc + hdr->alloc_size;
    size_t room = (size_t)(end - (const char *)payload);
    /* The one who gave up the last other count is done with it: acquire what was done. */
    if (takes && atomic_load_explicit(&hdr->count, memory_order_acquire) == 1) {
        if (total > room) {
            size_t size = total / 2 < room ? 2 * room : total;
            payload = axon_rc_resize(payload, growing ? with_used(size) : size);
        }
        if (growing) {
            hdr = (axon_rc_header_t *)payload - 1;
            atomic_store_explicit(used_of(hdr), total, memory_order_relaxed);
        }
        return payload;
    }
    if (!growing || total > room ||
        !atomic_compare_exchange_strong_explicit(used_of(hdr), &len, total, memory_order_relaxed,
                                                 memory_order_relaxed)) {
        return nullptr;
    }
    if (!takes) {
        axon_rc_retain(payload);
    }
    return payload;
}

