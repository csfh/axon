/*
 * runtime/axon_rows.c - Tables of where the elements of the rows of a list of lists are, for
 * loops that walk down columns (src/ir/bounds/rows.c).
 */

#include "axon_internal.h"

/* In front of a table: how many bytes there are, this included. */
static constexpr size_t SIZE_SPAN = alignof(max_align_t);

void axon_rows_free(void **table) {
    if (table != nullptr) {
        size_t *raw = (size_t *)((uint8_t *)table - SIZE_SPAN);
        size_t size = *raw;
        axon_heap_free(raw, size);
        axon_rt_mem_release(size);
    }
}

/* Makes room for `n` rows. Returns false, without a table, if there is no memory. */
static bool make_room(void ***table, uint64_t n) {
    size_t size = SIZE_SPAN + (size_t)n * sizeof(void *);
    if (*table != nullptr && *(size_t *)((uint8_t *)*table - SIZE_SPAN) >= size) {
        return true;
    }
    axon_rows_free(*table);
    *table = nullptr;
    /* The loop can do without. */
    if (!axon_rt_mem_try_reserve(size)) {
        return false;
    }
    size_t *raw = axon_heap_alloc(size);
    if (raw == nullptr) {
        axon_rt_mem_release(size);
        return false;
    }
    *raw = size;
    *table = (void **)((uint8_t *)raw + SIZE_SPAN);
    return true;
}

uint64_t axon_rows_find(void ***table, const axon_list_t *list, uint64_t first, uint64_t last) {
    if (first > last || last >= (uint64_t)list->len || !make_room(table, last + 1)) {
        return 0;
    }
    axon_list_t *const *rows = list->data;
    void **to = *table;
    uint64_t shortest = UINT64_MAX;
    for (uint64_t i = first; i <= last; i++) {
        uint64_t len = (uint64_t)rows[i]->len;
        shortest = len < shortest ? len : shortest;
        to[i] = rows[i]->data;
    }
    return shortest;
}
