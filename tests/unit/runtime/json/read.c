/*
 * tests/unit/runtime/json/read.c - Unit tests for runtime/json/read.c.
 */

#include "json/json.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "test.h"
#include "axon_rt.h"

static axon_list_t *parse_n(const char *text, size_t len) {
    axon_list_t *tape = nullptr;
    axon_str_t error = {0};
    bool ok = axon_json_parse(text, (int64_t)len, axon_list_drop_plain, &tape, &error);
    axon_rc_release(error.owner);
    return ok ? tape : nullptr;
}

static axon_list_t *parse(const char *text) {
    return parse_n(text, strlen(text));
}

static int64_t word(const axon_list_t *tape, int64_t at) {
    return ((const int64_t *)tape->data)[at];
}

static bool fails(const char *text, const char *want) {
    axon_list_t *tape = nullptr;
    axon_str_t error = {0};
    if (axon_json_parse(text, (int64_t)strlen(text), axon_list_drop_plain, &tape, &error)) {
        axon_rc_release(tape->owner);
        return false;
    }
    bool same = (size_t)error.len == strlen(want) && memcmp(error.ptr, want, strlen(want)) == 0;
    if (!same) {
        (void)fprintf(stderr, "%s: %.*s\n", text, (int)error.len, error.ptr);
    }
    axon_rc_release(error.owner);
    return same;
}

static void test_tape(void) {
    const char *text = " {\"a\": [true, -12, 1.5], \"b\\n\": \"x\"} ";
    int64_t len = (int64_t)strlen(text);
    axon_list_t *tape = parse(text);
    REQUIRE(tape != nullptr);
    CHECK(json_kind(word(tape, 0)) == JSON_OBJECT);
    CHECK(((uint64_t)word(tape, 0) & JSON_FIELD) == 0);
    CHECK(word(tape, 1) >> 32 == 2);
    CHECK((word(tape, 1) & UINT32_MAX) == tape->len);

    int64_t a = axon_json_find(text, len, tape, 0, "a", 1);
    REQUIRE(a > 0);
    CHECK(json_kind(word(tape, a)) == JSON_LIST);
    CHECK(((uint64_t)word(tape, a) & JSON_FIELD) != 0);
    CHECK(json_kind(word(tape, a - 1)) == JSON_NAME);
    CHECK(word(tape, axon_json_element(tape, a, 0)) >> JSON_SHIFT == 1);
    CHECK(word(tape, axon_json_element(tape, a, 1)) >> JSON_SHIFT == -12);
    int64_t number = word(tape, axon_json_element(tape, a, 2));
    CHECK(json_kind(number) == JSON_NUMBER);
    CHECK(memcmp(text + json_start(number), "1.5", 3) == 0);
    CHECK(axon_json_end(text, len, number) == (int64_t)json_start(number) + 3);
    CHECK(axon_json_element(tape, a, 3) == -1);
    CHECK(axon_json_element(tape, a, -1) == -1);
    CHECK(axon_json_element(tape, 0, 0) == -2);

    CHECK(axon_json_find(text, len, tape, 0, "b\n", 2) > 0);
    CHECK(axon_json_find(text, len, tape, 0, "b\\n", 3) == -1);
    CHECK(axon_json_find(text, len, tape, a, "a", 1) == -2);
    axon_rc_release(tape->owner);
}

/* With and without an index, the last of the fields with one name is the one that counts. */
static void test_repeated_names(void) {
    static const int sizes[] = {3, 16, 17, 40, 500};
    for (size_t s = 0; s < sizeof sizes / sizeof *sizes; s++) {
        char text[16 * 1024] = "{\"k0\":-1";
        size_t len = strlen(text);
        for (int i = 0; i < sizes[s]; i++) {
            len += (size_t)snprintf(text + len, sizeof text - len, ",\"k%d\":%d", i, i);
        }
        text[len++] = '}';
        axon_list_t *tape = parse_n(text, len);
        REQUIRE(tape != nullptr);
        CHECK(word(tape, 1) >> 32 == sizes[s]);
        for (int i = 0; i <= sizes[s]; i++) {
            char name[16];
            int n = snprintf(name, sizeof name, "k%d", i);
            int64_t at = axon_json_find(text, (int64_t)len, tape, 0, name, n);
            CHECK(i == sizes[s] ? at == -1 : at > 0 && word(tape, at) >> JSON_SHIFT == i);
        }
        axon_rc_release(tape->owner);
    }
}

static void test_long_list(void) {
    char text[8 * 1024] = "[[]";
    size_t len = strlen(text);
    for (int i = 1; i < 1000; i++) {
        len += (size_t)snprintf(text + len, sizeof text - len, ",[%d]", i);
    }
    text[len++] = ']';
    axon_list_t *tape = parse_n(text, len);
    REQUIRE(tape != nullptr);
    for (int64_t i = 1; i < 1000; i++) {
        int64_t inner = axon_json_element(tape, 0, i);
        CHECK(word(tape, axon_json_element(tape, inner, 0)) >> JSON_SHIFT == i);
    }
    CHECK(axon_json_element(tape, 0, 1000) == -1);
    axon_rc_release(tape->owner);
}

static void test_errors(void) {
    CHECK(fails("", "line 1, column 1: expected a value, but the text ends"));
    CHECK(fails("[1,\n  x]", "line 2, column 3: expected a value"));
    CHECK(fails("[\"\u00e9\" x]", "line 1, column 6: expected ',' or ']'"));
    CHECK(fails("[1,]", "line 1, column 3: there cannot be a ',' before ']'"));
    CHECK(fails("{\"a\" 1}", "line 1, column 6: expected ':' after the name"));
    CHECK(fails("1 // one", "line 1, column 3: JSON has no comments"));
    CHECK(fails("1 1", "line 1, column 3: there is something after the value"));
    CHECK(fails("\"a", "line 1, column 1: this string does not end"));
    CHECK(fails("\"\\q\"", "line 1, column 2: JSON has no such escape"));
    CHECK(fails("\"\xc0\x80\"", "line 1, column 2: this is not UTF-8"));
    CHECK(fails("\"\xed\xa0\x80\"", "line 1, column 2: this is not UTF-8"));
    CHECK(fails("01", "line 1, column 1: a number cannot start with 0"));
    CHECK(parse_n("1\0", 2) == nullptr);
    /* A text may be a part of a longer one. */
    axon_list_t *tape = parse_n("12345", 2);
    REQUIRE(tape != nullptr);
    CHECK(word(tape, 0) >> JSON_SHIFT == 12);
    axon_rc_release(tape->owner);
}

static bool unescapes(const char *text, const char *want, size_t len) {
    axon_str_t out = {0};
    int64_t n = (int64_t)strlen(text);
    CHECK(axon_json_unescape(text, n, 0, n, &out) == 1);
    bool same = (size_t)out.len == len && memcmp(out.ptr, want, len) == 0;
    axon_rc_release(out.owner);
    return same;
}

static void test_unescape(void) {
    CHECK(unescapes("\\\"\\\\\\/\\b\\f\\n\\r\\t", "\"\\/\b\f\n\r\t", 8));
    CHECK(unescapes("a\\u0000b", "a\0b", 3));
    CHECK(unescapes("\\u00e9\\u20AC\\ud83d\\ude00", "\u00e9\u20ac\U0001f600", 9));
    /* Half of a pair is no character. */
    CHECK(unescapes("\\ud83d", "\ufffd", 3));
    CHECK(unescapes("\\ude00x", "\ufffdx", 4));
    CHECK(unescapes("\\ud83d\\u0041", "\ufffdA", 4));
}

/* The number, or -1 for one that is too big and -2 for one that is no integer. */
static int64_t whole(const char *text) {
    int64_t len = (int64_t)strlen(text);
    axon_list_t *list = axon_json_whole(text, len, 0, len, axon_list_drop_plain);
    int64_t value = list->len == 0 ? -2 : word(list, 1) == 0 ? -1 : word(list, 0);
    axon_rc_release(list->owner);
    return value;
}

static void test_whole(void) {
    CHECK(whole("9223372036854775807") == INT64_MAX);
    CHECK(whole("9223372036854775808") == -1);
    CHECK(whole("-9223372036854775808") == INT64_MIN);
    CHECK(whole("-9223372036854775809") == -1);
    CHECK(whole("1.0") == 1);
    CHECK(whole("1.5") == -2);
    CHECK(whole("12.50e1") == 125);
    CHECK(whole("2500e-2") == 25);
    CHECK(whole("25e-2") == -2);
    CHECK(whole("0e-9") == 0);
    CHECK(whole("0.00") == 0);
    CHECK(whole("1e19") == -1);
    CHECK(whole("1e99999999999999999999999") == -1);
    CHECK(whole("1e-99999999999999999999999") == -2);
    CHECK(whole("100000000000000000000000e-5") == 1000000000000000000);
}

int main(void) {
    RUN(test_tape);
    RUN(test_repeated_names);
    RUN(test_long_list);
    RUN(test_errors);
    RUN(test_unescape);
    RUN(test_whole);
    return test_failures != 0;
}
