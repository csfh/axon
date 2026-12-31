/*
 * tests/unit/lsp/program.c - Unit tests for src/lsp/program.c.
 */

#include "lsp/program.h"

#include <string.h>

#include "test.h"

static bool covers(const lsp_error_t *error, const char *what) {
    const lsp_place_t *at = &error->at;
    return str_eq_cstr(str_slice(at->text, at->start, at->end), what);
}

static void test_errors(void) {
    lsp_program_t *p = lsp_program_new("x.xo", STR("/ std/str\n$ n = str.len(5) + zz\n"),
                                       nullptr, 0);
    REQUIRE(p != nullptr && p->is_checked);
    REQUIRE(p->errors.len == 2);
    CHECK(covers(&p->errors.items[0], "zz"));
    /* This one is found in `std/str`, but the mistake is the call. */
    CHECK(covers(&p->errors.items[1], "str"));
    CHECK(strcmp(p->errors.items[1].at.path, "x.xo") == 0);
    REQUIRE(p->errors.items[1].nnotes == 1);
    CHECK(strcmp(p->errors.items[1].notes[0].at.path, "std/str.xo") == 0);
    CHECK(lsp_program_file(p, "std/str.xo") != nullptr);
    CHECK(lsp_program_file(p, "y.xo") == nullptr);
    lsp_program_free(p);
}

static void test_goes_on(void) {
    lsp_program_t *p = lsp_program_new("x.xo", STR("/ std/none\n$ n = (\n"), nullptr, 0);
    REQUIRE(p != nullptr);
    CHECK(p->is_checked && p->errors.len >= 2);
    CHECK(covers(&p->errors.items[0], "(") || covers(&p->errors.items[1], "/ std/none") ||
          covers(&p->errors.items[0], "/ std/none"));
    lsp_program_free(p);
}

static void test_module_alone(void) {
    lsp_program_t *p = lsp_program_new("x.xo", STR("\\ job\n% job {\n  $ size\n}\n"), nullptr, 0);
    REQUIRE(p != nullptr);
    CHECK(p->errors.len == 0);
    lsp_program_free(p);
}

static void test_std_path(void) {
    arena_t *arena = arena_create(4096);
    REQUIRE(arena != nullptr);
    CHECK(lsp_is_std_path(arena, "/a/std/b/std/str.xo"));
    CHECK(lsp_is_std_path(arena, "/a/std/http/as_json.xo"));
    CHECK(!lsp_is_std_path(arena, "/a/std/other.xo"));
    CHECK(!lsp_is_std_path(arena, "/a/str.xo"));
    arena_destroy(arena);
}

int main(void) {
    RUN(test_errors);
    RUN(test_goes_on);
    RUN(test_module_alone);
    RUN(test_std_path);
    return test_failures != 0;
}
