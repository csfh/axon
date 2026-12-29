/*
 * tests/unit/fmt/fmt.c - Unit tests for src/fmt/fmt.c.
 */

#include <stdio.h>
#include <string.h>

#include "base/arena.h"
#include "fmt/fmt.h"
#include "test.h"

/* Checks what `text` becomes, and that this stays as it is. */
static void expect(const char *text, const char *want) {
    arena_t *arena = arena_create(16 * 1024);
    REQUIRE(arena != nullptr);
    diag_array_t diags = {};
    str_t got = {};
    str_t again = {};
    REQUIRE(fmt_source(arena, str_from_cstr(text), &diags, &got) == FMT_OK);
    if (!str_eq_cstr(got, want)) {
        fprintf(stderr, "'%s' gives '%.*s'\n", text, STR_ARG(got));
    }
    CHECK(str_eq_cstr(got, want));
    CHECK(fmt_source(arena, got, &diags, &again) == FMT_OK && str_eq(got, again));
    arena_destroy(arena);
}

static void test_blank_lines(void) {
    expect("", "");
    expect("\n\n", "");
    expect("\n\n$ x = 1", "$ x = 1\n");
    expect("a\n\n\n\nb\n\n\n", "a\n\nb\n");
    expect("* {\n\n  a\n\n  b\n\n}\n", "* {\n  a\n\n  b\n}\n");
    expect("* { ; c\n\n  ; d\n\n}\n", "* { ; c\n  ; d\n}\n");
    expect("a\r\n\r\nb\r\n", "a\n\nb\n");
}

static void test_indentation(void) {
    expect("? a {\nb\n* {\nc\n}\n}\n", "? a {\n  b\n  * {\n    c\n  }\n}\n");
    /* What goes on moves in once, and brackets that end one line count once. */
    expect("$ x = a +\nb +\nc\n", "$ x = a +\n  b +\n  c\n");
    expect("f(g(\na\n))\n", "f(g(\n  a\n))\n");
    expect("f(a, (x) {\n^ x\n})\n", "f(a, (x) {\n  ^ x\n})\n");
    expect("f(\na +\nb,\nc\n)\n", "f(\n  a +\n    b,\n  c\n)\n");
    expect("$ x = (\na &&\nb\n)\n", "$ x = (\n  a &&\n  b\n)\n");
    /* A body belongs to where its statement or function starts. */
    expect("$ f = (x)\n[\n? x > 0\n]\n{\n^ x\n}\n", "$ f = (x)\n[\n  ? x > 0\n]\n{\n  ^ x\n}\n");
    expect("$ f =\n(x) {\n^ x\n}\n", "$ f =\n  (x) {\n    ^ x\n  }\n");
}

static void test_comments(void) {
    expect(";a  \n   ;b\n", ";a\n;b\n");
    expect("* {\n; a\n}\n; b", "* {\n  ; a\n}\n; b\n");
    /* They do not line up. */
    expect("a   ; x\nbcd ; y\n", "a ; x\nbcd ; y\n");
    expect("a;x\n   ; y\nbcd\n", "a ;x\n; y\nbcd\n");
    /* One above a bracket that closes belongs to what is in it. */
    expect("f(\na\n; b\n)\n", "f(\n  a\n  ; b\n)\n");
    expect("$ f = (x) []\n{ ; a\n  ; b\n  xyz ; c\n}\n",
           "$ f = (x) []\n{ ; a\n  ; b\n  xyz ; c\n}\n");
}

static void test_rejected(void) {
    arena_t *arena = arena_create(16 * 1024);
    REQUIRE(arena != nullptr);
    diag_array_t diags = {};
    str_t out = {};
    CHECK(fmt_source(arena, STR("$ x = (1\n"), &diags, &out) == FMT_REJECTED);
    CHECK(diags.len == 1 && out.len == 0);
    arena_destroy(arena);
}

static bool same(const char *a, const char *b) {
    arena_t *arena = arena_create(16 * 1024);
    bool is_same = fmt_same_program(arena, str_from_cstr(a), str_from_cstr(b));
    arena_destroy(arena);
    return is_same;
}

static void test_same_program(void) {
    CHECK(same("a  +b;c\n\n", "\n a + b  ;c  "));
    CHECK(same("\"{a+b}\"", "\"{ a + b }\""));
    CHECK(!same("a + b", "a - b"));
    CHECK(!same("a - 1", "a\n-1"));
    CHECK(!same("a", "a\nb"));
    CHECK(!same("a.0.1", "a.0 .1"));
    /* Line breaks, comments, and text in strings count too. */
    CHECK(!same("f(a, b)", "f(a,\nb)"));
    CHECK(!same("a ; c", "a"));
    CHECK(!same("a ; c", "a\n; c"));
    CHECK(!same("a ; c", "a ; d"));
    CHECK(!same("\"x {a}\"", "\"x  {a}\""));
    CHECK(!same("\"{a + b}\"", "\"{a - b}\""));
    CHECK(!same("'{a+b}'", "'{a + b}'"));
    CHECK(!same("(", "("));
}

int main(void) {
    RUN(test_blank_lines);
    RUN(test_indentation);
    RUN(test_comments);
    RUN(test_rejected);
    RUN(test_same_program);
    return test_failures != 0;
}
