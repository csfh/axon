/*
 * tests/unit/runtime/json/write.c - Unit tests for runtime/json/write.c.
 */

#include "json/json.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "test.h"
#include "axon_rt.h"

/* Whether `sb` holds `want`; empties it. */
static bool wrote(axon_strbuf_t *sb, const char *want) {
    bool same = sb->len == strlen(want) && memcmp(sb->data, want, sb->len) == 0;
    if (!same) {
        (void)fprintf(stderr, "%.*s, not %s\n", (int)sb->len, sb->data, want);
    }
    axon_strbuf_destroy(sb);
    axon_strbuf_init(sb);
    return same;
}

static void test_strings(void) {
    axon_strbuf_t sb;
    axon_strbuf_init(&sb);
    axon_strbuf_json_str(&sb, nullptr, 0);
    CHECK(wrote(&sb, "\"\""));
    axon_strbuf_json_str(&sb, "plain, and longer than sixteen", 30);
    CHECK(wrote(&sb, "\"plain, and longer than sixteen\""));
    axon_strbuf_json_str(&sb, "a\"b\\c\n\t\x01\0/\x7f", 11);
    CHECK(wrote(&sb, "\"a\\\"b\\\\c\\n\\t\\u0001\\u0000/\x7f\""));
    axon_strbuf_json_str(&sb, "\u00e9\xff\xc3", 4);
    CHECK(wrote(&sb, "\"\u00e9\ufffd\ufffd\""));
}

static void test_numbers(void) {
    static const struct {
        double x;
        const char *want;
    } cases[] = {
        {0.0, "0"},
        {-0.0, "-0"},
        {1.0, "1"},
        {0.1, "0.1"},
        {-1.5, "-1.5"},
        {1e20, "100000000000000000000"},
        {1e21, "1e+21"},
        {1.25e-6, "0.00000125"},
        {1e-7, "1e-7"},
        {123456789012345680.0, "123456789012345680"},
        {5e-324, "5e-324"},
        {1.7976931348623157e308, "1.7976931348623157e+308"},
        {NAN, "null"},
        {-INFINITY, "null"},
    };
    axon_strbuf_t sb;
    axon_strbuf_init(&sb);
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        axon_strbuf_json_f64(&sb, cases[i].x);
        CHECK(wrote(&sb, cases[i].want));
    }
    axon_strbuf_json_f32(&sb, 0.1f);
    CHECK(wrote(&sb, "0.1"));
    axon_strbuf_json_bool(&sb, 1);
    CHECK(wrote(&sb, "true"));
    axon_strbuf_json_duration(&sb, 5000000000);
    CHECK(wrote(&sb, "\"5s\""));
}

/* Values are written as they were read, without the blanks. */
static void test_values(void) {
    const char *text = " { \"a\" : [ 1.50 , \"x\\u0041 y\" , { } ] , \"b\" : 1 , \"b\" : null } ";
    int64_t len = (int64_t)strlen(text);
    axon_list_t *tape = nullptr;
    axon_str_t error = {0};
    REQUIRE(axon_json_parse(text, len, axon_list_drop_plain, &tape, &error));
    axon_strbuf_t sb;
    axon_strbuf_init(&sb);
    axon_strbuf_json_value(&sb, text, len, tape, 0, 0);
    CHECK(wrote(&sb, "{\"a\":[1.50,\"x\\u0041 y\",{}],\"b\":null}"));
    int64_t list = axon_json_find(text, len, tape, 0, "a", 1);
    axon_strbuf_json_value(&sb, text, len, tape, axon_json_element(tape, list, 1), 0);
    CHECK(wrote(&sb, "\"x\\u0041 y\""));
    /* One that is missing has a problem. */
    axon_strbuf_json_value(&sb, text, len, tape, 0, 12);
    CHECK(wrote(&sb, "null"));
    axon_rc_release(tape->owner);
}

static void test_indent(void) {
    const char *text = "{\"a\":[1,\"[,]\"],\"b\":{},\"c\":[]}";
    const char *want = "{\n  \"a\": [\n    1,\n    \"[,]\"\n  ],\n  \"b\": {},\n  \"c\": []\n}";
    axon_str_t out = {0};
    REQUIRE(axon_json_indent(text, (int64_t)strlen(text), &out));
    CHECK((size_t)out.len == strlen(want) && memcmp(out.ptr, want, strlen(want)) == 0);
    axon_rc_release(out.owner);
}

int main(void) {
    RUN(test_strings);
    RUN(test_numbers);
    RUN(test_values);
    RUN(test_indent);
    return test_failures != 0;
}
