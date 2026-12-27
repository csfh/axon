/*
 * tests/unit/ir/bounds/counter.c - Unit tests for src/ir/bounds/counter.c.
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
    str_t src = STR("$ xs = [1, 2, 3, 4]\n~ i = 0\n~ s = 0\n* i < xs.len {\n  ~ s = s + xs[i]\n  ~ i = i + 1\n}\n^ s\n");
    diag_array_t diags = {0};
    token_array_t toks = lex_file(arena, src, &diags);
    ast_t ast = parse_tokens(arena, src, &toks, &diags);
    check_t chk = check_file(arena, &ast, &diags);
    REQUIRE(!chk.oom && diags.len == 0);
    ir_module_t ir = ir_lower(arena, &chk);
    REQUIRE(ir.ok);
    CHECK(ir_elim_bounds_checks(&ir));
    CHECK(ir_verify(&ir, &diags));

    arena_destroy(arena);
}

/* A `while` loop in the copy of a range loop gets a copy of its own, too. */
static void test_in_range_loop(void) {
    arena_t *arena = arena_create(128 * 1024);
    REQUIRE(arena != nullptr);
    str_t src = STR("$ f = (xs, n) {\n  ~ t = 0\n  * i: 0..n - 1 {\n    ~ t = t + xs[i]\n"
                    "    ~ m = i\n    * m <= n {\n      ~ xs[m] = 0\n      ~ m = m + 2\n    }\n"
                    "  }\n  ^ t\n}\n^ f([1, 2], 1)\n");
    diag_array_t diags = {0};
    token_array_t toks = lex_file(arena, src, &diags);
    ast_t ast = parse_tokens(arena, src, &toks, &diags);
    check_t chk = check_file(arena, &ast, &diags);
    REQUIRE(!chk.oom && diags.len == 0);
    ir_module_t ir = ir_lower(arena, &chk);
    REQUIRE(ir.ok);
    CHECK(ir_elim_bounds_checks(&ir));
    CHECK(ir_verify(&ir, &diags));
    uint32_t checked = 0;
    uint32_t unchecked = 0;
    for (size_t f = 1; f < ir.fns.len; f++) {
        for (size_t i = 0; i < ir.fns.items[f].insts.len; i++) {
            const ir_inst_t *in = &ir.fns.items[f].insts.items[i];
            if (in->op == IR_LIST_SET) {
                checked += (in->flags & IR_F_UNCHECKED) == 0;
                unchecked += (in->flags & IR_F_UNCHECKED) != 0;
            }
        }
    }
    CHECK(checked == 2 && unchecked == 2);
    arena_destroy(arena);
}

int main(void) {
    /* single-block counter loop versioning */
    RUN(run_case);
    RUN(test_in_range_loop);
    return test_failures != 0;
}
