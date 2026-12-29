/*
 * tests/unit/types/scope/interp.c - Unit tests for src/types/scope/interp.c.
 */

#include <string.h>

#include "base/arena.h"
#include "syntax/lexer.h"
#include "syntax/parser.h"
#include "test.h"
#include "types/check.h"
#include "types/scope.h"
#include "types/types.h"

static void run_case(void) {
    arena_t *arena = arena_create(64 * 1024);
    REQUIRE(arena != nullptr);
    str_t src = STR("$ x = 7\n$ _ = \"val={x}\"\n");
    diag_array_t diags = {0};
    token_array_t toks = lex_file(arena, src, &diags);
    ast_t ast = parse_tokens(arena, src, &toks, &diags);
    REQUIRE(!ast.oom);
    resolve_t names = resolve_file(arena, &ast, &diags);
    CHECK(diags.len == 0);
    CHECK(names.interp_of != nullptr);

    arena_destroy(arena);
}

/* An error is where the name is, also after the prefix of a `b"..."` or `p"..."`. */
static void test_positions(void) {
    static const char *const sources[] = {
        "$ _ = \"a {no}\"\n",
        "$ _ = b\"a{no}\"\n",
        "$ _ = p\"a{no}\"\n",
        "$ _ = b\"a{ no }\"\n",
    };
    static const uint32_t columns[] = {11, 11, 11, 12};
    for (size_t i = 0; i < sizeof sources / sizeof sources[0]; i++) {
        arena_t *arena = arena_create(16 * 1024);
        REQUIRE(arena != nullptr);
        str_t src = str_from_cstr(sources[i]);
        diag_array_t diags = {0};
        token_array_t toks = lex_file(arena, src, &diags);
        ast_t ast = parse_tokens(arena, src, &toks, &diags);
        resolve_t names = resolve_file(arena, &ast, &diags);
        CHECK(names.has_errors);
        REQUIRE(diags.len == 1);
        CHECK(diags.items[0].col == columns[i]);
        CHECK(diags.items[0].offset == columns[i] - 1);
        arena_destroy(arena);
    }
}

int main(void) {
    /* interpolation piece resolution */
    RUN(run_case);
    RUN(test_positions);
    return test_failures != 0;
}
