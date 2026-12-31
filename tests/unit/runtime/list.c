/*
 * tests/unit/runtime/list.c - Unit tests for runtime/axon_list.c.
 */

#include <stdint.h>

#include "test.h"
#include "axon_rt.h"

static void reserve(axon_list_t *list, int64_t need) {
    axon_list_reserve(list, need, sizeof(int64_t), alignof(int64_t));
}

static void test_reserve(void) {
    axon_list_t *list = axon_list_new_rc(0, sizeof(int64_t), alignof(int64_t), nullptr);
    /* One by one: room for 4, and then for twice as many each time. */
    reserve(list, 1);
    CHECK(list->cap == 4);
    reserve(list, 4);
    CHECK(list->cap == 4);
    reserve(list, 5);
    CHECK(list->cap == 8);
    /* All that a loop adds: no more than that. */
    reserve(list, 300);
    CHECK(list->cap == 300);
    /* But never a little more at a time, which would copy the list each time. */
    reserve(list, 310);
    CHECK(list->cap == 600);
    axon_rc_release(list->owner);
}

int main(void) {
    RUN(test_reserve);
    return test_failures != 0;
}
