/*
 * tests/unit/ir/bounds/push.c - Unit tests for src/ir/bounds/push.c.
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

typedef struct counts_t {
    uint32_t pushes;    /* `list.push` that check for room */
    uint32_t unchecked; /* and those that do not */
    uint32_t guards;    /* comparisons of lists by address */
    uint32_t reads;     /* `list.get` without a bounds check */
} counts_t;

/* Counts in the function `f` of `text`, after all passes. */
static counts_t count(const char *text) {
    counts_t n = {0};
    arena_t *arena = arena_create(128 * 1024);
    str_t src = {.ptr = text, .len = strlen(text)};
    diag_array_t diags = {0};
    token_array_t toks = lex_file(arena, src, &diags);
    ast_t ast = parse_tokens(arena, src, &toks, &diags);
    check_t chk = check_file(arena, &ast, &diags);
    CHECK(!chk.oom && diags.len == 0);
    ir_module_t ir = ir_lower(arena, &chk);
    CHECK(ir.ok && ir_infer_regions(&ir) && ir_verify(&ir, &diags));
    for (size_t f = 1; f < ir.fns.len; f++) {
        const ir_fn_t *fn = &ir.fns.items[f];
        for (size_t i = 0; str_eq_cstr(fn->name, "f") && i < fn->insts.len; i++) {
            const ir_inst_t *in = &fn->insts.items[i];
            bool unchecked = (in->flags & IR_F_UNCHECKED) != 0;
            n.pushes += in->op == IR_LIST_PUSH && !unchecked;
            n.unchecked += in->op == IR_LIST_PUSH && unchecked;
            n.guards += in->op == IR_BINOP && (in->flags & IR_F_BY_ADDRESS) != 0;
            n.reads += in->op == IR_LIST_GET && unchecked;
        }
    }
    arena_destroy(arena);
    return n;
}

static void test_range_loops(void) {
    /* The loop as it was is for ranges too long to reserve room for. */
    counts_t n = count("$ f = (a) {\n  * i: 1..9 {\n    ~ a[] = i\n  }\n}\nf([1])\n");
    CHECK(n.pushes == 1 && n.unchecked == 1 && n.guards == 0);
    /* Two lists of one type can be the same list, and two of different types cannot. */
    n = count("$ f = (a, b) {\n  * i: 1..9 {\n    ~ a[] = i\n    ~ b[] = i\n  }\n}\nf([1], [2])\n");
    CHECK(n.pushes == 2 && n.unchecked == 2 && n.guards == 1);
    n = count("$ f = (a, b) {\n  * i: 1..9 {\n    ~ a[] = i\n    ~ b[] = 1.5\n  }\n}\nf([1], [2.5])\n");
    CHECK(n.pushes == 2 && n.unchecked == 2 && n.guards == 0);
    /* The copy gets its reads without a check as well: one more copy, and that only. */
    n = count("$ f = (a, b) {\n  * i: 0..2 {\n    ~ a[] = b[i]\n  }\n}\nf([1.5], [1.5, 2.5, 3.5])\n");
    CHECK(n.unchecked == 2 && n.reads == 1);
}

static void test_list_loops(void) {
    /* There is one way into the loop, so it needs a copy only if there is a guard. */
    counts_t n = count("$ f = (a, xs) {\n  * x: xs {\n    ~ a[] = 1.5\n  }\n}\nf([2.5], [1])\n");
    CHECK(n.pushes == 0 && n.unchecked == 1 && n.guards == 0);
    n = count("$ f = (a, xs) {\n  * x: xs {\n    ~ a[] = x\n  }\n}\nf([2], [1])\n");
    CHECK(n.pushes == 1 && n.unchecked == 1 && n.guards == 1);
}

static void test_kept_checks(void) {
    /* Two appends to one list, or a call that may append to it, can use more room. */
    counts_t n = count("$ f = (a) {\n  * i: 1..9 {\n    ~ a[] = i\n    ~ a[] = i\n  }\n}\nf([1])\n");
    CHECK(n.pushes == 2 && n.unchecked == 0);
    n = count("$ g = (a) {\n  * i: 1..9 {\n    ~ a[] = i\n  }\n  ^ 1\n}\n"
              "$ f = (a) {\n  * i: 1..9 {\n    ~ a[] = g(a)\n  }\n}\nf([1])\n");
    CHECK(n.pushes == 1 && n.unchecked == 0);
    /* One that only appends to lists of another type cannot. */
    n = count("$ g = (b) {\n  * i: 1..9 {\n    ~ b[] = 1.5\n  }\n  ^ 1\n}\n"
              "$ f = (a, b) {\n  * i: 1..9 {\n    ~ a[] = g(b)\n  }\n}\nf([1], [2.5])\n");
    CHECK(n.pushes == 1 && n.unchecked == 1);
}

int main(void) {
    /* appends without a capacity check */
    RUN(test_range_loops);
    RUN(test_list_loops);
    RUN(test_kept_checks);
    return test_failures != 0;
}
