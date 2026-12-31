/*
 * tests/unit/runtime/order.c - Unit tests for runtime/axon_order.c.
 *
 * Lists of many lengths and kinds of text are put in order, and the result has to be that of a
 * plain stable sort by axon_str_cmp().
 */

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "test.h"
#include "axon_rt.h"

static uint64_t state = 1;

static uint64_t next_random(void) {
    state = state * 6364136223846793005u + 1442695040888963407u;
    return state >> 33;
}

typedef enum kind_t {
    ANY_BYTES,    /* short, with zeros in them */
    FEW_LETTERS,  /* many are equal, or the start of another */
    LONG_PREFIX,  /* the same for more than one key */
    ONLY_ZEROS,   /* only their lengths differ */
    NUMBERS,
    KINDS,
} kind_t;

static size_t fill(char *to, kind_t kind) {
    size_t n = 0;
    switch (kind) {
    case ANY_BYTES:
        n = next_random() % 12;
        for (size_t i = 0; i < n; i++) {
            to[i] = (char)(next_random() % 4 == 0 ? 0 : next_random());
        }
        return n;
    case FEW_LETTERS:
        n = next_random() % 20;
        for (size_t i = 0; i < n; i++) {
            to[i] = (char)('a' + next_random() % 2);
        }
        return n;
    case LONG_PREFIX:
        memset(to, 'x', 40);
        n = 30 + next_random() % 20;
        for (size_t i = 40; i < n; i++) {
            to[i] = (char)next_random();
        }
        return n;
    case ONLY_ZEROS:
        n = next_random() % 30;
        memset(to, 0, n);
        return n;
    default:
        return (size_t)snprintf(to, 50, "%d", (int)(next_random() % 5000));
    }
}

static const axon_str_t *sorted_texts;

static int compare(const void *a, const void *b) {
    int64_t i = *(const int64_t *)a;
    int64_t k = *(const int64_t *)b;
    int32_t c = axon_str_cmp(sorted_texts[i].ptr, sorted_texts[i].len, sorted_texts[k].ptr,
                             sorted_texts[k].len);
    return c != 0 ? c : (i > k) - (i < k);
}

static void order_is_that_of_a_plain_sort(void) {
    static const size_t lens[] = {0, 1, 2, 7, 47, 48, 49, 50, 300, 3000};
    for (kind_t kind = 0; kind < KINDS; kind++) {
        for (size_t l = 0; l < sizeof lens / sizeof lens[0]; l++) {
            size_t n = lens[l];
            char *bytes = malloc(n * 50 + 1);
            axon_str_t *texts = malloc((n + 1) * sizeof *texts);
            int64_t *want = malloc((n + 1) * sizeof *want);
            CHECK(bytes != nullptr && texts != nullptr && want != nullptr);
            for (size_t i = 0; i < n; i++) {
                char *at = bytes + i * 50;
                texts[i] = (axon_str_t){.ptr = at, .len = (int64_t)fill(at, kind)};
                want[i] = (int64_t)i;
            }
            sorted_texts = texts;
            qsort(want, n, sizeof *want, compare);
            axon_list_t from = {.data = texts, .len = (int64_t)n, .cap = (int64_t)n};
            axon_list_t *to = axon_list_new_rc(0, sizeof(int64_t), alignof(int64_t), nullptr);
            axon_text_order(to, &from);
            CHECK(to->len == (int64_t)n);
            CHECK(n == 0 || memcmp(to->data, want, n * sizeof *want) == 0);
            axon_rc_release(to);
            free(bytes);
            free(texts);
            free(want);
        }
    }
}

static void equal_starts_do_not_need_a_deep_stack(void) {
    static constexpr size_t LEN = 200000;
    char *bytes = malloc(LEN);
    CHECK(bytes != nullptr);
    memset(bytes, 'a', LEN);
    axon_str_t texts[3] = {
        {.ptr = bytes, .len = LEN}, {.ptr = bytes, .len = LEN - 1}, {.ptr = bytes, .len = LEN}};
    axon_list_t from = {.data = texts, .len = 3, .cap = 3};
    axon_list_t *to = axon_list_new_rc(0, sizeof(int64_t), alignof(int64_t), nullptr);
    axon_text_order(to, &from);
    const int64_t *order = to->data;
    CHECK(order[0] == 1 && order[1] == 0 && order[2] == 2);
    axon_rc_release(to);
    free(bytes);
}

int main(void) {
    RUN(order_is_that_of_a_plain_sort);
    RUN(equal_starts_do_not_need_a_deep_stack);
    return test_failures != 0;
}
