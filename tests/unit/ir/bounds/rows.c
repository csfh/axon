/*
 * tests/unit/ir/bounds/rows.c - Unit tests for src/ir/bounds/rows.c.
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
    uint32_t tables;
    uint32_t uses; /* reads and writes by way of a table */
} counts_t;

/* Counts in the function `f`, whose body starts with `body`, after all passes. */
static counts_t count(const char *body) {
    char text[1024];
    snprintf(text, sizeof text,
             "%% grid {\n  ~ rows\n}\n"
             "$ cut = (m) {\n  ~ m[0] = [1]\n}\n$ more = (m) {\n  ~ m[0][] = 1\n}\n"
             "$ look = (m) {\n  ^ m[0].len\n}\n"
             "$ f = (a0, b, xs, g, n) {\n  ~ a = a0\n  ~ t = 0\n%s  ^ t + a.len + xs.len\n}\n"
             "~ m = [[1], [2]]\ncut([[1]])\nmore([[1]])\n^ f(m, [[1]], [1], grid { rows: [[1]] }, 2) + look(m)\n",
             body);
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
            ir_op_t op = fn->insts.items[i].op;
            n.tables += op == IR_ROWS_FIND;
            n.uses += op == IR_ROWS_GET || op == IR_ROWS_SET;
        }
    }
    arena_destroy(arena);
    return n;
}

/* A nest whose inner loop, over `rows`, does `inner`. The outer one ends with `outer`. */
#define NEST(rows, inner, outer) \
    "  * j: 0..n - 1 {\n    * k: " rows " {\n      " inner "\n    }\n" outer "  }\n"

static bool made(const char *body, uint32_t tables, uint32_t uses) {
    counts_t n = count(body);
    return n.tables == tables && n.uses == uses;
}

static void test_walks(void) {
    CHECK(made(NEST("0..n - 1", "~ t = t + a[k][j]", ""), 1, 1));
    CHECK(made(NEST("0..n - 1", "~ a[k][j] = t", ""), 1, 1));
    CHECK(made(NEST("0..n - 1", "~ a[k][j] = a[k][j - 1] + a[k][0]", ""), 1, 3));
    CHECK(made(NEST("0..n - 1", "~ t = t + g.rows[k][j]", ""), 1, 1));
    CHECK(made(NEST("0..n - 1", "~ a[k][j] = b[k][j] + a[k + 1][j]", ""), 3, 3));
    /* The rows go up or down with the loops. */
    CHECK(made(NEST("0..n - 1", "~ t = t + a[n - 1 - k][n - j]", ""), 1, 1));
    CHECK(made(NEST("j..n - 1", "~ t = t + a[k][j]", ""), 1, 1));
    CHECK(made(NEST("0..n - j", "~ t = t + a[k][j]", ""), 1, 1));
    CHECK(made(NEST("0..n - 1", "$ row = a[k]\n      ~ t = t + row[j]", ""), 1, 1));
}

/* Along a row, there is nothing to look up again. */
static void test_other_ways(void) {
    CHECK(made(NEST("0..n - 1", "~ t = t + a[j][k]", ""), 0, 0));
    CHECK(made(NEST("0..n - 1", "~ t = t + a[k][k] + j", ""), 0, 0));
    CHECK(made(NEST("0..n - 1", "~ t = t + a[xs[k]][j]", ""), 0, 0));
    CHECK(made("  * k: 0..n - 1 {\n    ~ t = t + a[k][0]\n  }\n", 0, 0));
    CHECK(made(NEST("0..xs[j]", "~ t = t + a[k][j]", ""), 0, 0));
    CHECK(made(NEST("0..j * j", "~ t = t + a[k][j]", ""), 0, 0));
}

static void test_rows_change(void) {
    CHECK(made(NEST("0..n - 1", "~ t = t + a[k][j]", "    ~ a[j] = [1]\n"), 0, 0));
    CHECK(made(NEST("0..n - 1", "~ t = t + a[k][j]", "    ~ b[j] = [1]\n"), 0, 0));
    CHECK(made(NEST("0..n - 1", "~ t = t + a[k][j]", "    ~ a[j][] = 1\n"), 0, 0));
    CHECK(made(NEST("0..n - 1", "~ t = t + a[k][j]", "    ~ xs[] = 1\n"), 0, 0));
    CHECK(made(NEST("0..n - 1", "~ t = t + a[k][j]", "    ~ a = b\n"), 0, 0));
    CHECK(made(NEST("0..n - 1", "~ t = t + a[k][j]", "    cut(b)\n"), 0, 0));
    CHECK(made(NEST("0..n - 1", "~ t = t + a[k][j]", "    more(b)\n"), 0, 0));
    /* None of these does anything to a row. */
    CHECK(made(NEST("0..n - 1", "~ t = t + a[k][j]", "    ~ a[] = [1]\n"), 1, 1));
    CHECK(made(NEST("0..n - 1", "~ t = t + a[k][j]", "    ~ t = t + look(a)\n"), 1, 1));
    CHECK(made(NEST("0..n - 1", "~ t = t + a[k][j]", "    ~ xs[j] = 1\n"), 1, 1));
}

/* Without the inner loop in every round, the table may cost more than all the rest. */
static void test_not_every_round(void) {
    CHECK(made("  * j: 0..n - 1 {\n    ? j == 3 {\n      * k: 0..n - 1 {\n"
               "        ~ t = t + a[k][j]\n      }\n    }\n  }\n", 0, 0));
    CHECK(made(NEST("0..n - 1", "~ t = t + a[k][j]", "    ? t > 9 {\n      <\n    }\n"), 0, 0));
}

int main(void) {
    /* which loops find the elements of rows by way of a table */
    RUN(test_walks);
    RUN(test_other_ways);
    RUN(test_rows_change);
    RUN(test_not_every_round);
    return test_failures != 0;
}
