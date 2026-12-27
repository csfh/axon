/*
 * tests/unit/ir/bounds/while.c - Unit tests for src/ir/bounds/while.c.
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

/* How many `while` loops of the function `f` with `body` became range loops. */
static uint32_t turned(const char *body) {
    char text[640];
    snprintf(text, sizeof text,
             "$ f = (xs, ys, n) {\n  ~ t = 0\n  ~ m = n\n  ~ i = 0\n%s  ^ t + i + m\n}\n"
             "^ f([1], [1], 1)\n", body);
    uint32_t count = 0;
    arena_t *arena = arena_create(128 * 1024);
    str_t src = {.ptr = text, .len = strlen(text)};
    diag_array_t diags = {0};
    token_array_t toks = lex_file(arena, src, &diags);
    ast_t ast = parse_tokens(arena, src, &toks, &diags);
    check_t chk = check_file(arena, &ast, &diags);
    CHECK(!chk.oom && diags.len == 0);
    ir_module_t ir = ir_lower(arena, &chk);
    CHECK(ir.ok && ir_make_range_loops(&ir) && ir_verify(&ir, &diags));
    for (size_t f = 1; f < ir.fns.len; f++) {
        const ir_fn_t *fn = &ir.fns.items[f];
        for (size_t b = 0; str_eq_cstr(fn->name, "f") && b < fn->blocks.len; b++) {
            const char *label = fn->blocks.items[b].label;
            count += label != nullptr && strcmp(label, "for.done") == 0;
        }
    }
    arena_destroy(arena);
    return count;
}

#define LOOP(cond, body) "  * " cond " {\n" body "    ~ i = i + 1\n  }\n"

static void test_limits(void) {
    CHECK(turned(LOOP("i < n", "    ~ t = t + i\n")) == 1);
    CHECK(turned(LOOP("i <= n", "    ~ t = t + i\n")) == 1);
    CHECK(turned(LOOP("i < n / 2", "    ~ t = t + i\n")) == 1);
    /* A list never gets shorter, but another one may take its place. */
    CHECK(turned(LOOP("i < xs.len", "    ~ ys[] = i\n")) == 1);
    CHECK(turned(LOOP("i < xs.len - 1", "    ~ ys[] = i\n")) == 1);
    CHECK(turned("  ~ l = xs\n" LOOP("i < l.len", "    ~ l = ys\n")) == 0);
    /* A list of things to do would be asked for its length all the time. */
    CHECK(turned(LOOP("i < xs.len", "    ? i < 5 {\n      ~ xs[] = i\n    }\n")) == 0);
    CHECK(turned(LOOP("i < m", "    ~ m = m - 1\n")) == 0);
}

static void test_steps(void) {
    CHECK(turned("  * i < n {\n    ~ i = i + 2\n  }\n") == 0);
    CHECK(turned("  * i < n {\n    ~ i = i + 1\n    ~ t = t + i\n  }\n") == 0);
    CHECK(turned("  * i < n {\n    ~ i = i + 1\n    ~ i = i + 1\n  }\n") == 0);
    CHECK(turned("  * i < n {\n    ? t > 3 {\n      ~ i = i + 1\n    }\n    ~ t = t + 1\n  }\n") == 0);
}

static void test_bodies(void) {
    CHECK(turned(LOOP("i < n", "    ? t > 9 {\n      <\n    }\n    ~ t = t + 1\n")) == 1);
    CHECK(turned(LOOP("i < n", "    ? t > 9 {\n      ^ t\n    }\n    ~ t = t + 1\n")) == 1);
    CHECK(turned(LOOP("i < n", "    ~ j = 0\n    * j < n {\n      ~ t = t + j\n"
                               "      ~ j = j + 1\n    }\n")) == 2);
}

int main(void) {
    /* `while` loops that become range loops */
    RUN(test_limits);
    RUN(test_steps);
    RUN(test_bodies);
    return test_failures != 0;
}
