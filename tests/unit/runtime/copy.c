/*
 * tests/unit/runtime/copy.c - Unit tests for runtime/axon_copy.c, and for copies of lists and maps.
 */

#include <stdint.h>

#include "test.h"
#include "axon_rt.h"

static void *make(void) {
    return axon_rc_alloc(8, 8, nullptr);
}

static void test_find(void) {
    void *once = make();
    void *twice = make();
    void *to = make();
    axon_rc_retain(twice);
    CHECK(axon_copy_find(twice, twice) == nullptr);
    CHECK(axon_copy_is_shared(once) == 0 && axon_copy_is_shared(twice) == 1);
    /* Nothing else has it, so nothing can find it again. */
    axon_copy_note(once, once, to);
    CHECK(axon_copy_find(once, once) == nullptr);
    axon_copy_note(twice, twice, to);
    CHECK(axon_copy_find(twice, twice) == to);
    axon_copy_end();
    CHECK(axon_copy_find(twice, twice) == nullptr);
    axon_rc_release(to);
    axon_rc_release(to);
    axon_rc_release(twice);
    axon_rc_release(twice);
    axon_rc_release(once);
}

static void test_many(void) {
    enum { N = 1000 };
    static void *from[N];
    static void *to[N];
    for (int round = 0; round < 2; round++) {
        for (int i = 0; i < N; i++) {
            from[i] = make();
            to[i] = make();
            axon_rc_retain(from[i]);
            CHECK(axon_copy_find(from[i], from[i]) == nullptr);
            axon_copy_note(from[i], from[i], to[i]);
        }
        int found = 0;
        for (int i = 0; i < N; i++) {
            found += axon_copy_find(from[i], from[i]) == to[i];
        }
        CHECK(found == N);
        axon_copy_end();
        for (int i = 0; i < N; i++) {
            axon_rc_release(to[i]);
            axon_rc_release(to[i]);
            axon_rc_release(from[i]);
            axon_rc_release(from[i]);
        }
    }
}

static int dropped;

static void drop(void *) {
    dropped++;
}

/* What is in two places has to look like that until the end. */
static void test_release(void) {
    enum { N = 100 };
    for (int i = 0; i < N; i++) {
        void *twice = axon_rc_alloc(8, 8, drop);
        axon_rc_retain(twice);
        axon_copy_release(twice);
        CHECK(axon_copy_is_shared(twice) == 1);
        axon_copy_release(twice);
    }
    axon_copy_release(nullptr);
    CHECK(dropped == 0);
    axon_copy_end();
    CHECK(dropped == N);
    axon_copy_end();
    CHECK(dropped == N);
}

static void test_list(void) {
    axon_list_t *list = axon_list_new_rc(3, sizeof(int64_t), alignof(int64_t), nullptr);
    int64_t *items = list->data;
    for (int64_t i = 0; i < 3; i++) {
        items[i] = i + 7;
    }
    list->len = 3;
    axon_list_t *copy = axon_list_copy(list, sizeof(int64_t), alignof(int64_t), nullptr);
    items[1] = 0;
    CHECK(copy->len == 3);
    CHECK(((int64_t *)copy->data)[1] == 8);
    CHECK(axon_list_copy(nullptr, sizeof(int64_t), alignof(int64_t), nullptr) == nullptr);
    axon_rc_release(list->owner);
    CHECK(((int64_t *)copy->data)[2] == 9);
    axon_rc_release(copy->owner);
}

int main(void) {
    RUN(test_find);
    RUN(test_many);
    RUN(test_release);
    RUN(test_list);
    return test_failures != 0;
}
