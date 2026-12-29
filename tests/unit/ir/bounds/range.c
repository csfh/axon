/*
 * tests/unit/ir/bounds/range.c - Unit tests for src/ir/bounds/range.c.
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
    str_t src = STR("$ xs = [10, 20, 30, 40]\n~ s = 0\n* i: 0..4 {\n  ~ s = s + xs[i]\n}\n^ s\n");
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

typedef struct counts_t {
    uint32_t copies;  /* of the bodies of range loops */
    uint32_t guards;  /* comparisons before loops */
    uint32_t checked; /* reads and writes with a check, in all copies */
    uint32_t free;    /* and those without */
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
        if (!str_eq_cstr(fn->name, "f")) {
            continue;
        }
        for (size_t b = 0; b < fn->blocks.len; b++) {
            const ir_block_t *blk = &fn->blocks.items[b];
            const char *label = blk->label != nullptr ? blk->label : "";
            n.copies += strcmp(label, "ver.for.body") == 0;
            n.guards += strcmp(label, "ver.guard") == 0;
            for (uint32_t k = 0; k < blk->inst_count && strcmp(label, "ver.guard") != 0; k++) {
                const ir_inst_t *in = &fn->insts.items[blk->first_inst + k];
                if (in->op == IR_LIST_GET || in->op == IR_LIST_SET) {
                    bool free = (in->flags & IR_F_UNCHECKED) != 0;
                    n.free += free;
                    n.checked += !free;
                }
            }
        }
    }
    arena_destroy(arena);
    return n;
}

/* A function whose loop over `i` from 0 to `n - 1` does `line`. */
static counts_t count_loop(const char *line) {
    char text[512];
    snprintf(text, sizeof text,
             "$ f = (xs, a, k, n) {\n  ~ t = 0\n  * %s: 0..n - 1 {\n    %s\n  }\n  ^ t\n}\n"
             "^ f([1, 2], [[1], [2]], 0, 1)\n",
             strchr(line, 'i') != nullptr ? "i" : "_", line);
    return count(text);
}

static void test_offsets(void) {
    counts_t n = count_loop("~ t = t + xs[i]");
    CHECK(n.copies == 1 && n.guards == 2 && n.free == 1 && n.checked == 1);
    /* The same check is not made twice, but one for each offset is. */
    n = count_loop("~ t = t + xs[i - k] * xs[i - k]");
    CHECK(n.copies == 1 && n.guards == 2 && n.free == 2 && n.checked == 2);
    n = count_loop("~ t = t + xs[i + 1] - xs[k - i]");
    CHECK(n.copies == 1 && n.guards == 4 && n.free == 2 && n.checked == 2);
    n = count_loop("~ t = t + xs[i * 2]");
    CHECK(n.copies == 0 && n.guards == 0 && n.free == 0);
    /* LLVM moves such a check out of the loop. */
    n = count_loop("~ t = t + xs[k]");
    CHECK(n.copies == 0 && n.guards == 0 && n.free == 0);
}

static void test_rows(void) {
    /* `k < a.len`, and `i` against the length of the row in the first and last round. */
    counts_t n = count_loop("~ t = t + a[k][i]");
    CHECK(n.copies == 1 && n.guards == 3 && n.free == 2 && n.checked == 2);
    n = count_loop("~ a[k][i] = 5");
    CHECK(n.copies == 1 && n.guards == 3 && n.free == 2 && n.checked == 2);
    /* Only the row is known, not what is in it. */
    n = count_loop("~ t = t + a[i][k]");
    CHECK(n.copies == 1 && n.guards == 2 && n.free == 1 && n.checked == 3);
    /* Another row could take its place. */
    n = count_loop("~ t = t + a[k][i]\n    ~ a[0] = [1]");
    CHECK(n.copies == 0 && n.guards == 0 && n.free == 0);
}

static void test_not_every_round(void) {
    /* One copy for what each round reads, and one for the rest. */
    counts_t n = count_loop("~ t = t + xs[i]\n    ? i > 0 {\n      ~ t = t + xs[i - 1]\n    }");
    CHECK(n.copies == 2 && n.guards == 6 && n.free == 3 && n.checked == 3);
    /* A loop that stops early may not get to the read that would be out of bounds. */
    n = count_loop("? t > 9 {\n      <\n    }\n    ~ t = t + xs[i] + xs[i + 1]");
    CHECK(n.copies == 2 && n.guards == 6 && n.free == 3 && n.checked == 3);
}

static void test_loops_in_loops(void) {
    /*
     * The outer loop has one copy, for `a[i]`. The inner loop is in both, and has a copy
     * of its own in each.
     */
    counts_t n = count("$ f = (a, n) {\n  ~ t = 0\n  * i: 0..n - 1 {\n    * j: 0..n - 1 {\n"
                       "      ~ t = t + a[i][j]\n    }\n  }\n  ^ t\n}\n^ f([[1]], 1)\n");
    CHECK(n.copies == 4);
    /* In copies, the loop that a copy falls back to gets none: this would double each time. */
    n = count("$ f = (a, n) {\n  ~ t = 0\n  * i: 0..n - 1 {\n    * j: 0..n - 1 {\n"
              "      * k: 0..n - 1 {\n        ~ t = t + a[i] * a[j] * a[k]\n      }\n    }\n  }\n"
              "  ^ t\n}\n^ f([1], 1)\n");
    /* 1 + 2 + 3 of the innermost loop, 1 + 2 of the one around it, and 1 of the outer. */
    CHECK(n.copies == 10);
}

static void test_wrapped(void) {
    /* n > 0, 0 <= i + k in the first and the last round, and n - 1 < xs.len. */
    counts_t n = count_loop("~ t = t + xs[(i + k) % n]");
    CHECK(n.copies == 1 && n.guards == 4 && n.free == 1 && n.checked == 1);
    /* With something added, that must not be negative. */
    n = count_loop("~ t = t + xs[k + (i + k) % n]");
    CHECK(n.copies == 1 && n.guards == 5 && n.free == 1);
    /* Nothing is known about what a changing divisor leaves. */
    n = count_loop("~ t = t + xs[k % (i + 1)]");
    CHECK(n.copies == 0 && n.free == 0);
}

static void test_variables(void) {
    counts_t n = count_loop("$ j = i + 1\n    ~ t = t + xs[j]");
    CHECK(n.copies == 1 && n.free == 1);
    /* What was stored last counts, also if the loop does not say what it is. */
    n = count_loop("~ j = i\n    ~ j = t\n    ~ t = t + xs[j]");
    CHECK(n.copies == 0 && n.free == 0);
}

int main(void) {
    /* range for-in loop versioning */
    RUN(run_case);
    RUN(test_offsets);
    RUN(test_rows);
    RUN(test_not_every_round);
    RUN(test_loops_in_loops);
    RUN(test_wrapped);
    RUN(test_variables);
    return test_failures != 0;
}
