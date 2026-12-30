/*
 * tests/unit/llvmgen/print/fmt.c - Unit tests for src/llvmgen/print/fmt.c.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "base/arena.h"
#include "ir/hash.h"
#include "ir/ir.h"
#include "ir/lower.h"
#include "ir/region.h"
#include "llvmgen/hotswap.h"
#include "llvmgen/internal.h"
#include "llvmgen/llvmgen.h"
#include "syntax/lexer.h"
#include "syntax/parser.h"
#include "test.h"
#include "types/check.h"

static void emit(str_t src) {
    arena_t *arena = arena_create(128 * 1024);
    REQUIRE(arena != nullptr);
    diag_array_t diags = {0};
    token_array_t toks = lex_file(arena, src, &diags);
    ast_t ast = parse_tokens(arena, src, &toks, &diags);
    check_t chk = check_file(arena, &ast, &diags);
    REQUIRE(!chk.oom && diags.len == 0);
    ir_module_t ir = ir_lower(arena, &chk);
    REQUIRE(ir.ok);
    CHECK(ir_infer_regions(&ir));
    CHECK(ir_verify(&ir, &diags));
    llvmgen_result_t res = llvmgen_emit(arena, &ir, "unit_fmt");
    REQUIRE(res.ok);
    llvmgen_dispose(&res);

    arena_destroy(arena);
}

static void test_text(void) {
    emit(STR("$ b = |\n$ f = 1.5\n$ s = \"b={b} f={f}\"\n^ s\n"));
}

/* Printed at the end: a list of shapes, one of which has a function in it. */
static void test_print(void) {
    emit(STR("% pt {\n  ~ x = 0\n  ~ y = 0\n}\n$ xs = [pt{ x: 1, y: 2 }]\n^ xs\n"));
    emit(STR("% button(press) {\n  $ press\n}\n$ f = (x) {\n  ^ x\n}\n"
             "^ [button{ press: f }]\n"));
}

int main(void) {
    RUN(test_text);
    RUN(test_print);
    return test_failures != 0;
}
