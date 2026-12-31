/*
 * tests/unit/lsp/json.c - Unit tests for src/lsp/json.c.
 */

#include "lsp/json.h"

#include <stdlib.h>
#include <string.h>

#include "test.h"

static bool writes(str_t text, const char *want) {
    char *got = nullptr;
    size_t len = 0;
    FILE *out = open_memstream(&got, &len);
    if (out == nullptr) {
        return false;
    }
    json_write_text(out, text);
    fclose(out);
    bool same = strcmp(got, want) == 0;
    free(got);
    return same;
}

static void test_reads(void) {
    arena_t *arena = arena_create(4096);
    REQUIRE(arena != nullptr);
    const json_t *v = json_read(
        arena, STR(" { \"a\" : { \"b\" : [ 1, -2.5e1, true, null ] }, "
                   "\"t\": \"x\\n\\u00e9\\ud83d\\ude00\\ud83d\" } "));
    REQUIRE(v != nullptr);
    const json_t *list = json_at(v, "a.b");
    REQUIRE(list->kind == JSON_LIST && list->first != nullptr);
    CHECK(json_u32_at(list->first, "", 7) == 1);
    CHECK(list->first->next->number == -25.0);
    CHECK(json_u32_at(list->first->next, "", 7) == 7);
    CHECK(list->first->next->next->is_true);
    CHECK(list->first->next->next->next->kind == JSON_NULL);
    CHECK(str_eq_cstr(json_text_at(v, "t"), "x\n\xC3\xA9\xF0\x9F\x98\x80\xEF\xBF\xBD"));
    CHECK(json_at(v, "a.c.d")->kind == JSON_NULL);
    CHECK(json_text_at(v, "a").len == 0);
    arena_destroy(arena);
}

static void test_refuses(void) {
    static const char *const bad[] = {
        "", "{", "[1,]", "{\"a\"}", "{a:1}", "\"a", "\"\\x\"", "\"\\u12\"", "\"\\",
        "1 2", "tru", "--1", "\"\n\"",
    };
    arena_t *arena = arena_create(4096);
    REQUIRE(arena != nullptr);
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        CHECK(json_read(arena, str_from_cstr(bad[i])) == nullptr);
    }
    char deep[200];
    memset(deep, '[', sizeof deep);
    CHECK(json_read(arena, (str_t){.ptr = deep, .len = sizeof deep}) == nullptr);
    arena_destroy(arena);
}

static void test_writes(void) {
    CHECK(writes(STR("a\"b\\c\n\x01"), "\"a\\\"b\\\\c\\n\\u0001\""));
    CHECK(writes(STR("\xC3\xA9 \xC3"), "\"\xC3\xA9 \\ufffd\""));
    CHECK(writes(STR("\xED\xA0\x80"), "\"\\ufffd\\ufffd\\ufffd\""));
}

int main(void) {
    RUN(test_reads);
    RUN(test_refuses);
    RUN(test_writes);
    return test_failures != 0;
}
