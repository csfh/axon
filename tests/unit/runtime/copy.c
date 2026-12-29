/*
 * tests/unit/runtime/copy.c - Unit tests for runtime/xo_copy.c, and for copies of lists and maps.
 */

#include <stdint.h>

#include "test.h"
#include "xo_rt.h"

static void *make(void) {
    return xo_rc_alloc(8, 8, nullptr);
}

static void test_find(void) {
    void *once = make();
    void *twice = make();
    void *to = make();
    xo_rc_retain(twice);
    CHECK(xo_copy_find(twice, twice) == nullptr);
    CHECK(xo_copy_is_shared(once) == 0 && xo_copy_is_shared(twice) == 1);
    /* Nothing else has it, so nothing can find it again. */
    xo_copy_note(once, once, to);
    CHECK(xo_copy_find(once, once) == nullptr);
    xo_copy_note(twice, twice, to);
    CHECK(xo_copy_find(twice, twice) == to);
    xo_copy_end();
    CHECK(xo_copy_find(twice, twice) == nullptr);
    xo_rc_release(to);
    xo_rc_release(to);
    xo_rc_release(twice);
    xo_rc_release(twice);
    xo_rc_release(once);
}

static void test_many(void) {
    enum { N = 1000 };
    static void *from[N];
    static void *to[N];
    for (int round = 0; round < 2; round++) {
        for (int i = 0; i < N; i++) {
            from[i] = make();
            to[i] = make();
            xo_rc_retain(from[i]);
            CHECK(xo_copy_find(from[i], from[i]) == nullptr);
            xo_copy_note(from[i], from[i], to[i]);
        }
        int found = 0;
        for (int i = 0; i < N; i++) {
            found += xo_copy_find(from[i], from[i]) == to[i];
        }
        CHECK(found == N);
        xo_copy_end();
        for (int i = 0; i < N; i++) {
            xo_rc_release(to[i]);
            xo_rc_release(to[i]);
            xo_rc_release(from[i]);
            xo_rc_release(from[i]);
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
        void *twice = xo_rc_alloc(8, 8, drop);
        xo_rc_retain(twice);
        xo_copy_release(twice);
        CHECK(xo_copy_is_shared(twice) == 1);
        xo_copy_release(twice);
    }
    xo_copy_release(nullptr);
    CHECK(dropped == 0);
    xo_copy_end();
    CHECK(dropped == N);
    xo_copy_end();
    CHECK(dropped == N);
}

static void test_list(void) {
    xo_list_t *list = xo_list_new_rc(3, sizeof(int64_t), alignof(int64_t), nullptr);
    int64_t *items = list->data;
    for (int64_t i = 0; i < 3; i++) {
        items[i] = i + 7;
    }
    list->len = 3;
    xo_list_t *copy = xo_list_copy(list, sizeof(int64_t), alignof(int64_t), nullptr);
    items[1] = 0;
    CHECK(copy->len == 3);
    CHECK(((int64_t *)copy->data)[1] == 8);
    CHECK(xo_list_copy(nullptr, sizeof(int64_t), alignof(int64_t), nullptr) == nullptr);
    xo_rc_release(list->owner);
    CHECK(((int64_t *)copy->data)[2] == 9);
    xo_rc_release(copy->owner);
}

int main(void) {
    RUN(test_find);
    RUN(test_many);
    RUN(test_release);
    RUN(test_list);
    return test_failures != 0;
}
