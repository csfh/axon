/*
 * runtime/axon_copy.c - What IR_COPY already copied.
 *
 * Two places in a value may have the same list, and a function may even have captured a list
 * that it is in. In a copy they have to have the same copy. So while a thread copies, it keeps
 * a table from each old list, map or environment to its copy. Only those with a count over 1
 * can be found twice, so nearly all others stay out of it.
 */

#include "axon_internal.h"

#include <stdlib.h>
#include <string.h>

typedef struct copied_t {
    const void *from;
    void *to;
} copied_t;

/* Enough for nearly all, and quick to search. */
static constexpr size_t FEW = 16;

static thread_local copied_t tls_few[FEW];
static thread_local copied_t *tls_many = nullptr; /* a hash table, if there are more */
static thread_local size_t tls_cap = 0;           /* of that, a power of two */
static thread_local size_t tls_len = 0;

/* What axon_copy_end() has to release. */
static thread_local void **tls_done = nullptr;
static thread_local size_t tls_done_cap = 0;
static thread_local size_t tls_done_len = 0;

uint8_t axon_copy_is_shared(const void *owner) {
    const axon_rc_header_t *hdr = (const axon_rc_header_t *)owner - 1;
    /* The one who gave up the last other count is done with it: acquire what was done. */
    return owner == nullptr || atomic_load_explicit(&hdr->count, memory_order_acquire) > 1;
}

/* Where `from` is in the hash table, or has to go. */
static copied_t *find_place(copied_t *table, size_t cap, const void *from) {
    size_t i = (size_t)(((uintptr_t)from >> 4) * UINT64_C(0x9E3779B97F4A7C15) >> 32) & (cap - 1);
    while (table[i].from != nullptr && table[i].from != from) {
        i = (i + 1) & (cap - 1);
    }
    return &table[i];
}

static void grow(void) {
    size_t cap = tls_cap == 0 ? 8 * FEW : 2 * tls_cap;
    copied_t *table = calloc(cap, sizeof *table);
    if (table == nullptr) {
        axon_rt_fatal("out of memory copying for a task");
    }
    const copied_t *old = tls_cap == 0 ? tls_few : tls_many;
    for (size_t i = 0; i < (tls_cap == 0 ? tls_len : tls_cap); i++) {
        if (old[i].from != nullptr) {
            *find_place(table, cap, old[i].from) = old[i];
        }
    }
    free(tls_many);
    tls_many = table;
    tls_cap = cap;
}

void *axon_copy_find(const void *from, const void *owner) {
    if (tls_len == 0 || !axon_copy_is_shared(owner)) {
        return nullptr;
    }
    void *to = nullptr;
    if (tls_cap > 0) {
        to = find_place(tls_many, tls_cap, from)->to;
    }
    for (size_t i = 0; i < tls_len && tls_cap == 0 && to == nullptr; i++) {
        to = tls_few[i].from == from ? tls_few[i].to : nullptr;
    }
    axon_rc_retain(to);
    return to;
}

void axon_copy_note(const void *from, const void *owner, void *to) {
    if (!axon_copy_is_shared(owner)) {
        return;
    }
    if (tls_cap == 0 ? tls_len == FEW : 2 * tls_len >= tls_cap) {
        grow();
    }
    copied_t *at = tls_cap == 0 ? &tls_few[tls_len] : find_place(tls_many, tls_cap, from);
    *at = (copied_t){.from = from, .to = to};
    tls_len++;
}

void axon_copy_release(void *owner) {
    if (tls_done_len == tls_done_cap) {
        size_t cap = tls_done_cap == 0 ? FEW : 2 * tls_done_cap;
        void **done = realloc(tls_done, cap * sizeof *done);
        if (done == nullptr) {
            axon_rt_fatal("out of memory copying for a task");
        }
        tls_done = done;
        tls_done_cap = cap;
    }
    tls_done[tls_done_len++] = owner;
}

void axon_copy_end(void) {
    for (size_t i = 0; i < tls_done_len; i++) {
        axon_rc_release(tls_done[i]);
    }
    free(tls_done);
    tls_done = nullptr;
    tls_done_cap = 0;
    tls_done_len = 0;
    free(tls_many);
    tls_many = nullptr;
    tls_cap = 0;
    tls_len = 0;
}
