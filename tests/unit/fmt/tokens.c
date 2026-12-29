/*
 * tests/unit/fmt/tokens.c - Unit tests for src/fmt/tokens.c.
 */

#include <stdio.h>
#include <string.h>

#include "base/arena.h"
#include "fmt/internal.h"
#include "test.h"

/* Checks how the one line `text` is written. */
static void expect(const char *text, const char *want) {
    arena_t *arena = arena_create(16 * 1024);
    REQUIRE(arena != nullptr);
    diag_array_t diags = {};
    fmt_tokens_t f;
    REQUIRE(fmt_read(arena, str_from_cstr(text), &diags, &f) == FMT_OK);
    fmt_text_t out = {};
    for (uint32_t i = 0; f.ast.tokens[i].kind != TOK_EOF; i++) {
        CHECK(i == 0 || !fmt_needs_space(&f, i) || fmt_put(arena, &out, STR(" ")));
        CHECK(fmt_put_token(&f, i, &out));
    }
    str_t got = {.ptr = out.items, .len = out.len};
    if (!str_eq_cstr(got, want)) {
        fprintf(stderr, "'%s' gives '%.*s'\n", text, STR_ARG(got));
    }
    CHECK(str_eq_cstr(got, want));
    arena_destroy(arena);
}

static void test_spaces(void) {
    expect("$ x=a+b*c", "$ x = a + b * c");
    expect("$ x = f (a ,b) [ 0 ] . c", "$ x = f(a, b)[0].c");
    expect("$ x = [ 1,2 ]", "$ x = [1, 2]");
    expect("$ x = {a:1}", "$ x = { a: 1 }");
    expect("$ x = p {a:1}", "$ x = p{ a: 1 }");
    expect("$ x = p { }", "$ x = p{}");
    expect("~ x [ ] = 1", "~ x[] = 1");
    expect("~ . x = . y", "~ .x = .y");
    expect("/ .. / a / b", "/ ../a/b");
    expect("\\ a ,b", "\\ a, b");
}

static void test_signs(void) {
    expect("$ x = - 1 - 1", "$ x = -1 - 1");
    expect("$ x = ! a && ~ b == c", "$ x = !a && ~b == c");
    expect("$ x = - - 1", "$ x = - -1");
    expect("$ x = < i32 >1", "$ x = <i32> 1");
    expect("$ x = < i32 > - 1", "$ x = <i32> -1");
    expect("$ x = a<b", "$ x = a < b");
    expect("$ x = | | |", "$ x = | | |");
}

/* Without a space, these would be other tokens. */
static void test_dots(void) {
    expect("$ x = 0 .. n", "$ x = 0..n");
    expect("$ x = 0 .. .n", "$ x = 0.. .n");
    expect("$ x = . .. 1", "$ x = . ..1");
    expect("$ x = t . 0.1", "$ x = t.0.1");
    expect("$ x = t.0 .1", "$ x = t.0 .1");
}

static void test_strings(void) {
    expect("$ x = \"{ a+b } {f( 1,2 )}\"", "$ x = \"{a + b} {f(1, 2)}\"");
    expect("$ x = \"\\{a+b} {{a:1}} \\\"{a+'}'}\"", "$ x = \"\\{a+b} {{ a: 1 }} \\\"{a + '}'}\"");
    expect("$ x = b\"{a+b}\"", "$ x = b\"{a + b}\"");
    expect("$ x = p\"{a+b}/{c+d}\"", "$ x = p\"{a + b}/{c + d}\"");
    expect("$ x = '{a+b}'", "$ x = '{a+b}'");
    /* What is no expression stays, for the checker to report. */
    expect("$ x = \"{a+} {b+c}\"", "$ x = \"{a+} {b + c}\"");
    expect("$ x = \"{a+b ;c}\"", "$ x = \"{a+b ;c}\"");
    expect("$ x = \"{a+b\"", "$ x = \"{a+b\"");
}

int main(void) {
    RUN(test_spaces);
    RUN(test_signs);
    RUN(test_dots);
    RUN(test_strings);
    return test_failures != 0;
}
