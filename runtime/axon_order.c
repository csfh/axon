/*
 * runtime/axon_order.c - The order of texts, for sorting a list of them.
 *
 * Comparing two texts means reading both, which are anywhere in memory. So each gets a key, its
 * next 8 bytes as a number that is in the same order, and only the keys are sorted. Texts with
 * the same key are then sorted by the 8 bytes after those, and so on.
 *
 * A text that ends within the 8 bytes has zeros for the rest. It comes before those that go on,
 * and among texts that end there the length decides, since a zero can also be a byte of a text.
 */

#include "axon_internal.h"

#include <string.h>

typedef struct {
    uint64_t key;
    int64_t at; /* the index of the text */
} entry_t;

static constexpr size_t WIDTH = sizeof(uint64_t);
static constexpr int BYTES = 256;

/* Up to this length an insertion sort is faster. */
static constexpr size_t SHORT = 48;

static uint64_t key_at(const axon_str_t *text, size_t depth) {
    size_t len = (size_t)text->len;
    if (depth >= len) {
        return 0;
    }
    const char *from = text->ptr + depth;
    size_t left = len - depth;
    uint64_t key = 0;
    if (left >= WIDTH) {
        memcpy(&key, from, WIDTH);
    } else {
        memcpy(&key, from, left);
    }
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    key = __builtin_bswap64(key);
#endif
    return key;
}

/* Sorts by the keys, and leaves equal ones in the order they are in. `spare` is as long. */
static void sort_keys(entry_t *es, entry_t *spare, size_t n) {
    bool sorted = true;
    for (size_t i = 1; i < n && sorted; i++) {
        sorted = es[i - 1].key <= es[i].key;
    }
    if (sorted) {
        return;
    }
    if (n <= SHORT) {
        for (size_t i = 1; i < n; i++) {
            entry_t e = es[i];
            size_t to = i;
            for (; to > 0 && es[to - 1].key > e.key; to--) {
                es[to] = es[to - 1];
            }
            es[to] = e;
        }
        return;
    }
    size_t counts[WIDTH][BYTES] = {0};
    for (size_t i = 0; i < n; i++) {
        for (size_t b = 0; b < WIDTH; b++) {
            counts[b][es[i].key >> (8 * b) & 0xff]++;
        }
    }
    entry_t *from = es;
    entry_t *to = spare;
    for (size_t b = 0; b < WIDTH; b++) {
        size_t *next = counts[b];
        if (next[from[0].key >> (8 * b) & 0xff] == n) {
            continue;
        }
        size_t sum = 0;
        for (int v = 0; v < BYTES; v++) {
            size_t count = next[v];
            next[v] = sum;
            sum += count;
        }
        for (size_t i = 0; i < n; i++) {
            to[next[from[i].key >> (8 * b) & 0xff]++] = from[i];
        }
        entry_t *other = from;
        from = to;
        to = other;
    }
    if (from != es) {
        memcpy(es, from, n * sizeof *es);
    }
}

/* Sorts texts that have the same first `depth` bytes. */
static void sort_from(const axon_str_t *texts, entry_t *es, entry_t *spare, size_t n,
                      size_t depth) {
    while (n > 1) {
        for (size_t i = 0; i < n; i++) {
            es[i].key = key_at(&texts[es[i].at], depth);
        }
        sort_keys(es, spare, n);
        depth += WIDTH;
        /* The last run of equal keys is done by this loop, so that texts which begin with the
         * same thousands of bytes do not need a call for each 8 of them. */
        size_t start = 0;
        for (size_t end = 1; start < n; end++) {
            if (end < n && es[end].key == es[start].key) {
                continue;
            }
            size_t len = end - start;
            if (len > 1) {
                /* Those that ended, by their length, and then those that go on. */
                size_t ended = 0;
                size_t rest = 0;
                for (size_t i = start; i < end; i++) {
                    size_t size = (size_t)texts[es[i].at].len;
                    if (size <= depth) {
                        es[start + ended++] = (entry_t){.key = size, .at = es[i].at};
                    } else {
                        spare[rest++] = es[i];
                    }
                }
                memcpy(es + start + ended, spare, rest * sizeof *es);
                sort_keys(es + start, spare, ended);
                if (end == n) {
                    es += start + ended;
                    n = rest;
                    break;
                }
                sort_from(texts, es + start + ended, spare, rest, depth);
            } else if (end == n) {
                return;
            }
            start = end;
        }
    }
}

static bool in_order(const axon_str_t *texts, size_t n) {
    for (size_t i = 1; i < n; i++) {
        if (axon_str_cmp(texts[i - 1].ptr, texts[i - 1].len, texts[i].ptr, texts[i].len) > 0) {
            return false;
        }
    }
    return true;
}

void axon_text_order(axon_list_t *to, const axon_list_t *texts) {
    if (texts->len <= 0) {
        return;
    }
    size_t n = (size_t)texts->len;
    axon_list_reserve(to, texts->len, sizeof(int64_t), alignof(int64_t));
    int64_t *out = to->data;
    to->len = texts->len;
    if (in_order(texts->data, n)) {
        for (size_t i = 0; i < n; i++) {
            out[i] = (int64_t)i;
        }
        return;
    }
    size_t size = 2 * n * sizeof(entry_t);
    axon_rt_mem_reserve(size);
    entry_t *es = axon_heap_alloc(size);
    if (es == nullptr) {
        axon_rt_mem_release(size);
        axon_rt_fatal("out of memory sorting a list");
    }
    for (size_t i = 0; i < n; i++) {
        es[i].at = (int64_t)i;
    }
    sort_from(texts->data, es, es + n, n, 0);
    for (size_t i = 0; i < n; i++) {
        out[i] = es[i].at;
    }
    axon_heap_free(es, size);
    axon_rt_mem_release(size);
}
