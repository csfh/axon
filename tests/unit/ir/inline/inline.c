/*
 * tests/unit/ir/inline/inline.c - Unit tests for src/ir/inline/inline.c.
 */

#include <stdio.h>
#include <string.h>

#include "base/arena.h"
#include "ir/borrow.h"
#include "ir/bounds.h"
#include "ir/hash.h"
#include "ir/inline.h"
#include "ir/ir.h"
#include "ir/lower.h"
#include "ir/presize.h"
#include "ir/rc.h"
#include "ir/region.h"
#include "syntax/lexer.h"
#include "syntax/parser.h"
#include "test.h"
#include "types/check.h"

static void run_case(void) {
    arena_t *arena = arena_create(128 * 1024);
    REQUIRE(arena != nullptr);
    str_t src = STR("$ at = (xs, i) {\n  ^ xs[i]\n}\n$ a = [5, 6, 7]\n^ at(a, 1)\n");
    diag_array_t diags = {0};
    token_array_t toks = lex_file(arena, src, &diags);
    ast_t ast = parse_tokens(arena, src, &toks, &diags);
    check_t chk = check_file(arena, &ast, &diags);
    REQUIRE(!chk.oom && diags.len == 0);
    ir_module_t ir = ir_lower(arena, &chk);
    REQUIRE(ir.ok);
    CHECK(ir_inline_leaves(&ir));
    CHECK(ir_verify(&ir, &diags));

    arena_destroy(arena);
}

/* Checks that the blocks of `<main>` in `text` make `want` calls after inlining. */
static void check_calls_left(str_t text, uint32_t want) {
    arena_t *arena = arena_create(128 * 1024);
    REQUIRE(arena != nullptr);
    diag_array_t diags = {0};
    token_array_t toks = lex_file(arena, text, &diags);
    ast_t ast = parse_tokens(arena, text, &toks, &diags);
    check_t chk = check_file(arena, &ast, &diags);
    REQUIRE(!chk.oom && diags.len == 0);
    ir_module_t ir = ir_lower(arena, &chk);
    REQUIRE(ir.ok);
    REQUIRE(ir_inline_leaves(&ir));
    CHECK(ir_verify(&ir, &diags));

    const ir_fn_t *main_fn = &ir.fns.items[0];
    uint32_t calls = 0;
    size_t in_blocks = 0;
    for (size_t b = 0; b < main_fn->blocks.len; b++) {
        in_blocks += main_fn->blocks.items[b].inst_count;
    }
    /* Nothing is left of what was replaced. */
    CHECK(main_fn->insts.len == in_blocks);
    for (size_t i = 0; i < main_fn->insts.len; i++) {
        calls += main_fn->insts.items[i].op == IR_CALL;
    }
    CHECK(calls == want);
    arena_destroy(arena);
}

static void test_without_lists(void) {
    check_calls_left(STR("$ key = (x) {\n  ^ x\n}\n^ key(3)\n"), 0);
    check_calls_left(STR("$ less = (a, b) {\n  ^ a < b\n}\n"
                         "$ r = less(1, 2) && less(2, 3)\n"), 0);
    /* In a loop, in more than one block of the caller. */
    check_calls_left(STR("$ twice = (x) {\n  ^ x * 2\n}\n~ n = twice(1)\n"
                         "* i: 1..3 {\n  ~ n = n + twice(i)\n}\n^ n\n"), 0);
}

static void test_not_inlined(void) {
    check_calls_left(STR("$ max = (a, b) {\n  ? a > b {\n    ^ a\n  }\n  ^ b\n}\n"
                         "^ max(1, 2)\n"), 1);
    check_calls_left(STR("$ down = (n) {\n  ? n == 0 {\n    ^ 0\n  }\n  ^ down(n - 1)\n}\n"
                         "^ down(3)\n"), 1);
}

int main(void) {
    /* leaf list-access function inlining */
    RUN(run_case);
    RUN(test_without_lists);
    RUN(test_not_inlined);
    return test_failures != 0;
}
