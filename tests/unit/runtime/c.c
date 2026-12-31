/*
 * tests/unit/runtime/c.c - Unit tests for runtime/axon_c.c.
 */

#include <stdint.h>
#include <string.h>

#include "test.h"
#include "axon_rt.h"

static void test_give(void) {
    char room[AXON_C_TEXT_ROOM];
    char text[2 * AXON_C_TEXT_ROOM];
    memset(text, 'x', sizeof text);
    /* The longest that fits has its NUL in the last place of the room. */
    int64_t most = AXON_C_TEXT_ROOM - 1;
    for (int64_t len = most - 1; len <= most + 1; len++) {
        const char *copy = axon_c_give(text, len, room);
        CHECK((copy == room) == (len <= most));
        CHECK(strlen(copy) == (size_t)len && memcmp(copy, text, (size_t)len) == 0);
        if (copy != room) {
            axon_c_take(copy);
        }
    }
    CHECK(axon_c_give(nullptr, 0, room) == room && room[0] == '\0');
    /* Bytes may have a NUL in them. */
    CHECK(axon_c_give("a\0b", 3, room) == room && memcmp(room, "a\0b", 4) == 0);
}

static void test_text(void) {
    axon_str_t out;
    CHECK(axon_c_text(nullptr, &out) == 0);
    char text[] = "abc";
    CHECK(axon_c_text(text, &out) == 1);
    /* A copy: what C does with its own text later does not matter. */
    text[0] = 'x';
    CHECK(out.len == 3 && memcmp(out.ptr, "abc", 3) == 0);
    axon_rc_release(out.owner);
    CHECK(axon_c_text("", &out) == 1 && out.len == 0);
    axon_rc_release(out.owner);
}

static void test_bytes(void) {
    axon_str_t out;
    axon_c_bytes("a\0b", 3, &out);
    CHECK(out.len == 3 && memcmp(out.ptr, "a\0b", 3) == 0);
    axon_rc_release(out.owner);
    axon_c_bytes(nullptr, 0, &out);
    CHECK(out.len == 0);
    axon_rc_release(out.owner);
}

int main(void) {
    RUN(test_give);
    RUN(test_text);
    RUN(test_bytes);
    return test_failures != 0;
}
