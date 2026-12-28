/*
 * tests/unit/runtime/rows.c - Unit tests for runtime/xo_rows.c.
 */

#include <stdint.h>
#include <string.h>

#include "test.h"
#include "xo_rt.h"

static xo_list_t *make_list(int64_t len) {
    xo_list_t *list = xo_list_new_rc(len, 8, 8, nullptr);
    list->len = len;
    return list;
}

/* A list of `n` rows, of which row `i` has `10 + i` elements. */
static xo_list_t *make_rows(int64_t n) {
    xo_list_t *list = make_list(n);
    for (int64_t i = 0; i < n; i++) {
        ((xo_list_t **)list->data)[i] = make_list(10 + i);
    }
    return list;
}

static void drop_rows(xo_list_t *list) {
    for (int64_t i = 0; i < list->len; i++) {
        xo_rc_release(((xo_list_t **)list->data)[i]);
    }
    xo_rc_release(list);
}

static void test_find(void) {
    xo_list_t *list = make_rows(40);
    void **table = nullptr;
    CHECK(xo_rows_find(&table, list, 3, 20) == 13);
    for (int64_t i = 3; i <= 20 && table != nullptr; i++) {
        CHECK(table[i] == ((xo_list_t **)list->data)[i]->data);
    }
    /* The same one, and then a larger one. */
    void **before = table;
    CHECK(xo_rows_find(&table, list, 0, 9) == 10 && table == before);
    CHECK(xo_rows_find(&table, list, 39, 39) == 49);
    CHECK(table != nullptr && table[39] == ((xo_list_t **)list->data)[39]->data);
    xo_rows_free(table);
    drop_rows(list);
}

static void test_no_such_rows(void) {
    xo_list_t *list = make_rows(4);
    void **table = nullptr;
    CHECK(xo_rows_find(&table, list, 0, 4) == 0);
    CHECK(xo_rows_find(&table, list, 2, 1) == 0);
    CHECK(xo_rows_find(&table, list, UINT64_MAX, 1) == 0);
    CHECK(xo_rows_find(&table, list, 0, UINT64_MAX) == 0);
    CHECK(table == nullptr);
    xo_rows_free(table);
    drop_rows(list);
}

/* A program without memory for the table goes on without one. */
static void test_memory_limit(void) {
    xo_list_t *list = make_rows(4000);
    void **table = nullptr;
    xo_rt_mem_set_limit(1);
    CHECK(xo_rows_find(&table, list, 0, 3999) == 0 && table == nullptr);
    xo_rt_mem_set_limit(0);
    CHECK(xo_rows_find(&table, list, 0, 3999) == 10 && table != nullptr);
    xo_rows_free(table);
    drop_rows(list);
}

int main(void) {
    /* tables of where the elements of rows are */
    RUN(test_find);
    RUN(test_no_such_rows);
    RUN(test_memory_limit);
    return test_failures != 0;
}
