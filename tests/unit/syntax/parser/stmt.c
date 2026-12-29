/*
 * tests/unit/syntax/parser/stmt.c - Unit tests for
 * src/syntax/parser/stmt.c.
 */

#include <string.h>

#include "base/arena.h"
#include "syntax/lexer.h"
#include "syntax/parser.h"
#include "test.h"

static void test_parse_control_flow_stmts(void) {
    arena_t *arena = arena_create(16 * 1024);
    REQUIRE(arena != nullptr);
    diag_array_t diags = {0};
    str_t src = STR("~ i = 0\n* i < 3 {\n  ? i == 1 {\n    >\n  }\n  ~ i = i + 1\n}\n");
    token_array_t toks = lex_file(arena, src, &diags);
    ast_t ast = parse_tokens(arena, src, &toks, &diags);
    CHECK(diags.len == 0);
    bool saw_loop = false, saw_if = false;
    for (size_t i = 0; i < ast.nodes.len; i++) {
        if (ast.nodes.items[i].kind == AST_LOOP) saw_loop = true;
        if (ast.nodes.items[i].kind == AST_IF) saw_if = true;
    }
    CHECK(saw_loop);
    CHECK(saw_if);
    arena_destroy(arena);
}

/* The first message for `text`, or "" without one. */
static void check_first(const char *text, const char *want) {
    arena_t *arena = arena_create(16 * 1024);
    REQUIRE(arena != nullptr);
    diag_array_t diags = {0};
    str_t src = {.ptr = text, .len = strlen(text)};
    token_array_t toks = lex_file(arena, src, &diags);
    ast_t ast = parse_tokens(arena, src, &toks, &diags);
    CHECK(!ast.oom);
    const char *got = diags.len != 0 ? diags.items[0].message : "";
    if (strcmp(got, want) != 0) {
        fprintf(stderr, "'%s': got '%s', want '%s'\n", text, got, want);
    }
    CHECK(strcmp(got, want) == 0);
    arena_destroy(arena);
}

static void test_ignored_values(void) {
    check_first("$ _ = 1\n", "");
    check_first("$ _ =\n  1\n", "");
    check_first("$ a = 1, _ = 2, (b, _) = c, _ = 3\n", "");
    check_first("$ _\n", "ignoring a value with '_' requires '='");
    check_first("$ _, a = 1\n", "ignoring a value with '_' requires '='");
    check_first("* _: 1..3 {\n}\n* _ {\n}\n", "");
    check_first("| x {\n  $ _ {\n  }\n  ! _ {\n  }\n}\n| y {\n  | {\n  }\n  _ {\n  }\n}\n", "");
    check_first("& _ = {\n}\n- _ = {\n}\n- _ = t\n", "");
    check_first("+ _ = f()\n", "spawn expression must be a call");
    static const char *const others[] = {
        "~ _ = 1\n", "# _ = 1\n", "~ a = 1, _ = 2\n", "# A = 1, _ = 2\n", "~ (a, b) = c, _ = 2\n",
        "| x {\n  % _ {\n  }\n}\n",
    };
    for (size_t i = 0; i < sizeof others / sizeof others[0]; i++) {
        check_first(others[i], "expected identifier");
    }
}

int main(void) {
    RUN(test_parse_control_flow_stmts);
    RUN(test_ignored_values);
    return test_failures != 0;
}
