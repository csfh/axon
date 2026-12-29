/*
 * tests/unit/ir/rc/analyze.c - Unit tests for src/ir/rc/analyze.c.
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
    str_t src = STR("$ mk = () {\n  ^ [1, 2, 3]\n}\n$ a = mk()\n^ a.len\n");
    diag_array_t diags = {0};
    token_array_t toks = lex_file(arena, src, &diags);
    ast_t ast = parse_tokens(arena, src, &toks, &diags);
    check_t chk = check_file(arena, &ast, &diags);
    REQUIRE(!chk.oom && diags.len == 0);
    ir_module_t ir = ir_lower(arena, &chk);
    REQUIRE(ir.ok);
    CHECK(ir_verify(&ir, &diags));
    bool **borrowed = nullptr;
    CHECK(ir_compute_borrowed_params(arena, &ir, &borrowed));
    CHECK(ir_insert_rc(arena, &ir, (const bool *const *)borrowed));

    arena_destroy(arena);
}

/*
 * `h` is made once and called with two types of argument, so one of its two
 * instances never made it. Both keep `f` in another function, and count that.
 */
static void run_shared_env(void) {
    arena_t *arena = arena_create(256 * 1024);
    REQUIRE(arena != nullptr);
    str_t src = STR("$ show = (h) {\n"
                    "  $ a = h(1)\n"
                    "  $ b = h(\"s\")\n"
                    "  ^ a + b\n"
                    "}\n"
                    "$ use = (f) {\n"
                    "  $ h = (x) {\n"
                    "    $ g = () {\n"
                    "      ^ f(\"{x}\")\n"
                    "    }\n"
                    "    $ gs = [g]\n"
                    "    $ again = gs[0]\n"
                    "    ^ again()\n"
                    "  }\n"
                    "  ^ show(h)\n"
                    "}\n"
                    "$ n = 1\n"
                    "$ fs = [(s) {\n"
                    "  ^ s.len + n\n"
                    "}]\n"
                    "^ use(fs[0])\n");
    diag_array_t diags = {0};
    token_array_t toks = lex_file(arena, src, &diags);
    ast_t ast = parse_tokens(arena, src, &toks, &diags);
    check_t chk = check_file(arena, &ast, &diags);
    REQUIRE(!chk.oom && diags.len == 0);
    ir_module_t ir = ir_lower(arena, &chk);
    REQUIRE(ir.ok);
    REQUIRE(ir_infer_regions(&ir));
    bool **borrowed = nullptr;
    REQUIRE(ir_compute_borrowed_params(arena, &ir, &borrowed));
    REQUIRE(ir_insert_rc(arena, &ir, (const bool *const *)borrowed));
    int instances = 0;
    for (size_t f = 0; f < ir.fns.len; f++) {
        const ir_fn_t *fn = &ir.fns.items[f];
        if (!str_eq_cstr(fn->name, "h")) {
            continue;
        }
        instances++;
        bool retains = false;
        for (size_t i = 0; i < fn->insts.len; i++) {
            const ir_inst_t *in = &fn->insts.items[i];
            retains = retains || (in->op == IR_RETAIN && type_is_closure(ir.types, in->aux_type));
        }
        CHECK(retains);
    }
    CHECK(instances >= 2);
    arena_destroy(arena);
}

int main(void) {
    /* may_be_rc analysis on escaping list */
    RUN(run_case);
    RUN(run_shared_env);
    return test_failures != 0;
}
