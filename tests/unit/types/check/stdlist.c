/*
 * tests/unit/types/check/stdlist.c - Unit tests for src/types/check/stdlist.c.
 */

#include <string.h>

#include "base/arena.h"
#include "modules/loader.h"
#include "test.h"
#include "types/check.h"

/* The one message that checking `src` gives, "" for none, or how many there are. */
static const char *message_of(arena_t *arena, str_t src) {
    module_graph_t mods = loader_load(arena, "test.axon", src, "check");
    if (!mods.ok) {
        return "not loaded";
    }
    diag_array_t diags = {0};
    check_t c = check_modules(arena, &mods, &diags);
    if (c.oom || c.has_errors != (diags.len > 0)) {
        return "inconsistent";
    }
    return diags.len == 0 ? "" : diags.len == 1 ? diags.items[0].message : "several";
}

/* The one that `text` uses. */
static const char *module_of(const char *text) {
    return strstr(text, "collection.") != nullptr ? "collection" : "list";
}

static void test_calls_that_fit(void) {
    arena_t *arena = arena_create(64 * 1024);
    REQUIRE(arena != nullptr);
    static const char *const calls[] = {
        "list.len([1])",
        "list.is_empty(['a'])",
        "list.get([1], 0)",
        "list.contains([(1, 'a')], (1, 'a'))",
        "list.sort([b'a'])",
        "list.sort([|])",
        "list.sort([(1, [{ a: 1.5 }])])",
        "collection.from([(1, 2)]).sort_by((a, b) {\n  ^ a.0 < b.0\n})",
        "collection.from([1]).map((x) {\n  ^ \"{x}\"\n})",
        "collection.from([1]).filter((x) {\n  ^ x > 0\n})",
        "collection.from([1]).reduce('', (acc, x) {\n  ^ \"{acc}{x}\"\n})",
    };
    for (size_t i = 0; i < sizeof calls / sizeof calls[0]; i++) {
        char src[256];
        int n = snprintf(src, sizeof src, "/ std/%s\n%s\n", module_of(calls[i]), calls[i]);
        REQUIRE(n > 0 && (size_t)n < sizeof src);
        CHECK(strcmp(message_of(arena, str_from_cstr(src)), "") == 0);
    }
    arena_destroy(arena);
}

static void test_calls_that_do_not_fit(void) {
    arena_t *arena = arena_create(64 * 1024);
    REQUIRE(arena != nullptr);
    static const char *const cases[][2] = {
        {"list.len(1)", "list.len needs a list, found i64"},
        {"list.get([1], <i32> 0)", "argument 2 to 'list.get' has type i32, expected i64"},
        {"$ fns = [(x) {\n  ^ x\n}]\nfns[0](1)\nlist.sort(fns)",
         "list.sort cannot order elements of type fn(i64) -> i64: functions and tasks have no "
         "order"},
        {"list.contains([1], 'a')", "argument 2 to 'list.contains' has type str, expected i64"},
        {"collection.from(1)", "collection.from needs a list, found i64"},
        {"collection.from(['a']).get(0.5)",
         "argument 1 to 'collection.get' has type f64, expected i64"},
        {"$ fns = [(x) {\n  ^ x\n}]\nfns[0](1)\ncollection.from(fns).sort()",
         "collection.sort cannot order elements of type fn(i64) -> i64: functions and tasks have "
         "no order"},
        {"collection.from([1]).map(2)",
         "argument 1 to 'collection.map' must be a function, found i64"},
        {"collection.from([1]).filter((x) {\n  ^ x\n})",
         "argument 1 to 'collection.filter' returns i64, expected bool"},
        {"collection.from([1]).reduce(0, (x) {\n  ^ x\n})",
         "argument 2 to 'collection.reduce' takes 1 argument, expected 2"},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        char src[256];
        int n = snprintf(src, sizeof src, "/ std/%s\n%s\n", module_of(cases[i][0]), cases[i][0]);
        REQUIRE(n > 0 && (size_t)n < sizeof src);
        CHECK(strcmp(message_of(arena, str_from_cstr(src)), cases[i][1]) == 0);
    }
    arena_destroy(arena);
}

/* Only the library's functions are held to this, not others of the same name. */
static void test_other_functions_of_the_name(void) {
    arena_t *arena = arena_create(64 * 1024);
    REQUIRE(arena != nullptr);
    CHECK(strcmp(message_of(arena, STR("$ sort = (s) {\n  ^ s\n}\nsort('a')\n")), "") == 0);
    CHECK(strcmp(message_of(arena, STR("/ std/str\nstr.len('a')\nstr.contains('a', 'b')\n")),
                 "") == 0);
    arena_destroy(arena);
}

int main(void) {
    RUN(test_calls_that_fit);
    RUN(test_calls_that_do_not_fit);
    RUN(test_other_functions_of_the_name);
    return test_failures != 0;
}
