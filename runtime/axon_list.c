/*
 * runtime/axon_list.c - Heap list creation, growth, and plain drop helper.
 */

#include "axon_internal.h"

#include <stdlib.h>
#include <string.h>

typedef struct axon_list_buf_hdr_t {
    size_t alloc_size;
    void *raw_alloc;
} axon_list_buf_hdr_t;

static constexpr size_t LIST_HDR_SPAN =
    ((sizeof(axon_list_buf_hdr_t) + alignof(max_align_t) - 1) / alignof(max_align_t)) *
    alignof(max_align_t);
static_assert(LIST_HDR_SPAN == AXON_LIST_HEADER);

static void *list_buf_alloc(size_t bytes, size_t align) {
    if (align <= alignof(max_align_t)) {
        if (bytes > SIZE_MAX - LIST_HDR_SPAN) {
            axon_rt_fatal("allocation size overflow");
        }
        size_t total = LIST_HDR_SPAN + bytes;
        axon_rt_mem_reserve(total);
        void *raw = axon_heap_alloc(total);
        if (raw == nullptr) {
            axon_rt_mem_release(total);
            axon_rt_fatal("out of memory allocating list buffer");
        }
        uint8_t *payload = (uint8_t *)raw + LIST_HDR_SPAN;
        axon_list_buf_hdr_t *hdr = ((axon_list_buf_hdr_t *)payload) - 1;
        hdr->alloc_size = total;
        hdr->raw_alloc = raw;
        return payload;
    }

    size_t hdr_size = sizeof(axon_list_buf_hdr_t);
    if (bytes > SIZE_MAX - hdr_size || (align - 1) > SIZE_MAX - hdr_size - bytes) {
        axon_rt_fatal("allocation size overflow");
    }
    size_t total = hdr_size + (align - 1) + bytes;
    axon_rt_mem_reserve(total);
    void *raw = axon_heap_alloc(total);
    if (raw == nullptr) {
        axon_rt_mem_release(total);
        axon_rt_fatal("out of memory allocating list buffer");
    }
    uintptr_t payload = axon_align_up((uintptr_t)raw + hdr_size, align);
    axon_list_buf_hdr_t *hdr = ((axon_list_buf_hdr_t *)payload) - 1;
    hdr->alloc_size = total;
    hdr->raw_alloc = raw;
    return (void *)payload;
}

static void list_buf_free(void *data) {
    if (data == nullptr) {
        return;
    }
    axon_list_buf_hdr_t *hdr = ((axon_list_buf_hdr_t *)data) - 1;
    size_t alloc_size = hdr->alloc_size;
    void *raw = hdr->raw_alloc;
    axon_heap_free(raw, alloc_size);
    axon_rt_mem_release(alloc_size);
}

static void *list_buf_realloc(void *old_data, size_t old_copy_bytes, size_t new_bytes,
                              size_t align) {
    if (old_data == nullptr) {
        return list_buf_alloc(new_bytes, align);
    }
    if (align > alignof(max_align_t)) {
        void *new_data = list_buf_alloc(new_bytes, align);
        if (old_copy_bytes > 0) {
            memcpy(new_data, old_data, old_copy_bytes);
        }
        list_buf_free(old_data);
        return new_data;
    }
    if (new_bytes > SIZE_MAX - LIST_HDR_SPAN) {
        axon_rt_fatal("allocation size overflow");
    }
    size_t new_total = LIST_HDR_SPAN + new_bytes;
    axon_list_buf_hdr_t *old_hdr = ((axon_list_buf_hdr_t *)old_data) - 1;
    size_t old_total = old_hdr->alloc_size;
    void *old_raw = old_hdr->raw_alloc;
    axon_rt_mem_resize(old_total, new_total);
    void *new_raw = axon_heap_resize(old_raw, old_total, new_total);
    if (new_raw == nullptr) {
        axon_rt_mem_resize(new_total, old_total);
        axon_rt_fatal("out of memory growing list buffer");
    }
    uint8_t *new_data = (uint8_t *)new_raw + LIST_HDR_SPAN;
    axon_list_buf_hdr_t *new_hdr = ((axon_list_buf_hdr_t *)new_data) - 1;
    new_hdr->alloc_size = new_total;
    new_hdr->raw_alloc = new_raw;
    return new_data;
}

axon_list_t *axon_list_new_region(axon_region_t *r, int64_t cap, uint64_t elem_size,
                                  uint64_t elem_align) {
    if (r == nullptr || cap < 0) {
        axon_rt_fatal("invalid arguments to axon_list_new_region");
    }
    axon_list_t *list = axon_region_alloc(r, sizeof(axon_list_t), alignof(axon_list_t));
    list->data = nullptr;
    list->len = 0;
    list->cap = 0;
    list->owner = nullptr;
    list->region = r;
    if (cap > 0 && elem_size > 0) {
        size_t bytes = axon_mul_size((size_t)cap, (size_t)elem_size);
        list->data = axon_region_alloc(r, bytes, elem_align);
        list->cap = cap;
    }
    return list;
}

axon_list_t *axon_list_new_rc(int64_t cap, uint64_t elem_size, uint64_t elem_align,
                              void (*drop_fn)(void *payload)) {
    if (cap < 0) {
        axon_rt_fatal("invalid capacity in axon_list_new_rc");
    }
    axon_list_t *list = axon_rc_alloc(sizeof(axon_list_t), alignof(axon_list_t),
                                      drop_fn != nullptr ? drop_fn : axon_list_drop_plain);
    list->data = nullptr;
    list->len = 0;
    list->cap = 0;
    list->owner = list;
    list->region = nullptr;
    if (cap > 0 && elem_size > 0) {
        size_t a = axon_normalize_align(elem_align);
        size_t bytes = axon_mul_size((size_t)cap, (size_t)elem_size);
        list->data = list_buf_alloc(bytes, a);
        list->cap = cap;
    }
    return list;
}

void axon_list_reserve(axon_list_t *list, int64_t need, uint64_t elem_size, uint64_t elem_align) {
    if (list == nullptr || need <= list->cap) {
        return;
    }
    if (elem_size == 0) {
        list->cap = need;
        return;
    }
    /* At least twice as much as before, so that appending one by one copies little. What is
     * reserved beyond that is all that a loop will add, and gets no more room than that. */
    int64_t new_cap = 4;
    if (list->cap > 0) {
        new_cap = list->cap <= INT64_MAX / 2 ? list->cap * 2 : need;
    }
    if (new_cap < need) {
        new_cap = need;
    }
    size_t old_bytes = list->len > 0 ? axon_mul_size((size_t)list->len, (size_t)elem_size) : 0;
    size_t new_bytes = axon_mul_size((size_t)new_cap, (size_t)elem_size);

    if (list->region != nullptr) {
        void *new_data = axon_region_alloc(list->region, new_bytes, elem_align);
        if (old_bytes > 0 && list->data != nullptr) {
            memcpy(new_data, list->data, old_bytes);
        }
        list->data = new_data;
        list->cap = new_cap;
        return;
    }

    size_t a = axon_normalize_align(elem_align);
    list->data = list_buf_realloc(list->data, old_bytes, new_bytes, a);
    list->cap = new_cap;
}

axon_list_t *axon_list_copy(const axon_list_t *from, uint64_t elem_size, uint64_t elem_align,
                            void (*drop_fn)(void *payload)) {
    if (from == nullptr) {
        return nullptr;
    }
    axon_list_t *list = axon_list_new_rc(from->len, elem_size, elem_align, drop_fn);
    if (list->data != nullptr) {
        memcpy(list->data, from->data, (size_t)from->len * (size_t)elem_size);
    }
    list->len = from->len;
    return list;
}

void axon_list_drop_plain(void *payload) {
    if (payload == nullptr) {
        return;
    }
    axon_list_t *list = payload;
    list_buf_free(list->data);
    list->data = nullptr;
}

void axon_list_free_data(void *data) {
    list_buf_free(data);
}

int32_t axon_list_cmp(const axon_list_t *a, const axon_list_t *b, uint64_t elem_size,
                      int32_t (*elem_cmp)(const void *a, const void *b)) {
    if (a == b) {
        return 0;
    }
    int64_t n = a->len < b->len ? a->len : b->len;
    for (int64_t i = 0; i < n; i++) {
        size_t off = (size_t)i * (size_t)elem_size;
        int32_t c = elem_cmp((const uint8_t *)a->data + off, (const uint8_t *)b->data + off);
        if (c != 0) {
            return c;
        }
    }
    return (a->len > b->len) - (a->len < b->len);
}
