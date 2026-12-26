/*
 * tests/unit/ir/presize.c - Unit tests for src/ir/presize.c.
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
    str_t src = STR("~ xs = [0]\n~ xs = []\n* i: 0..10 {\n  ~ xs[] = i\n}\n^ xs.len\n");
    diag_array_t diags = {0};
    token_array_t toks = lex_file(arena, src, &diags);
    ast_t ast = parse_tokens(arena, src, &toks, &diags);
    check_t chk = check_file(arena, &ast, &diags);
    REQUIRE(!chk.oom && diags.len == 0);
    ir_module_t ir = ir_lower(arena, &chk);
    REQUIRE(ir.ok);
    CHECK(ir_presize_lists(&ir));
    CHECK(ir_verify(&ir, &diags));

    arena_destroy(arena);
}

/* Checks how many lists get their room reserved in `text`, over all functions. */
static void check_reserves(str_t text, uint32_t want) {
    arena_t *arena = arena_create(128 * 1024);
    REQUIRE(arena != nullptr);
    diag_array_t diags = {0};
    token_array_t toks = lex_file(arena, text, &diags);
    ast_t ast = parse_tokens(arena, text, &toks, &diags);
    check_t chk = check_file(arena, &ast, &diags);
    REQUIRE(!chk.oom && diags.len == 0);
    ir_module_t ir = ir_lower(arena, &chk);
    REQUIRE(ir.ok);
    REQUIRE(ir_presize_lists(&ir));
    CHECK(ir_verify(&ir, &diags));

    uint32_t reserves = 0;
    for (size_t f = 0; f < ir.fns.len; f++) {
        const ir_fn_t *fn = &ir.fns.items[f];
        for (size_t i = 0; i < fn->insts.len; i++) {
            reserves += fn->insts.items[i].op == IR_LIST_RESERVE;
        }
    }
    CHECK(reserves == want);
    arena_destroy(arena);
}

static void test_list_loops(void) {
    /* One list, two lists, and a list in a loop over another. */
    check_reserves(STR("$ xs = [1, 2]\n~ a = [0]\n* x: xs {\n  ~ a[] = x + 1\n}\n"), 1);
    check_reserves(STR("$ xs = [1, 2]\n~ a = [0]\n~ b = [0]\n"
                       "* x: xs {\n  ~ a[] = x\n  ~ b[] = x\n  ~ a[] = x\n}\n"), 2);
    check_reserves(STR("$ xs = [[1], [2]]\n~ a = [0]\n"
                       "* row: xs {\n  * x: row {\n    ~ a[] = x\n  }\n}\n"), 1);
}

static void test_no_reserve(void) {
    /* Not every element is appended, the loop can end early, or the list is another each time. */
    check_reserves(STR("$ xs = [1, 2]\n~ a = [0]\n"
                       "* x: xs {\n  ? x > 1 {\n    ~ a[] = x\n  }\n}\n"), 0);
    check_reserves(STR("$ xs = [1, 2]\n~ a = [0]\n"
                       "* x: xs {\n  ? x > 1 {\n    <\n  }\n  ~ a[] = x\n}\n"), 0);
    check_reserves(STR("$ xs = [1, 2]\n~ a = [0]\n"
                       "* x: xs {\n  ~ a = [x]\n  ~ a[] = x\n}\n"), 0);
}

int main(void) {
    /* list presizing pass */
    RUN(run_case);
    RUN(test_list_loops);
    RUN(test_no_reserve);
    return test_failures != 0;
}
