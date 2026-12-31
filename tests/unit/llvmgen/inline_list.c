/*
 * tests/unit/llvmgen/inline_list.c - Unit tests for src/llvmgen/inline_list.c.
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

static void run_case(void) {
    arena_t *arena = arena_create(128 * 1024);
    REQUIRE(arena != nullptr);
    str_t src = STR("$ xs = [1, 2, 3]\n^ xs[1]\n");
    diag_array_t diags = {0};
    token_array_t toks = lex_file(arena, src, &diags);
    ast_t ast = parse_tokens(arena, src, &toks, &diags);
    check_t chk = check_file(arena, &ast, &diags);
    REQUIRE(!chk.oom && diags.len == 0);
    ir_module_t ir = ir_lower(arena, &chk);
    REQUIRE(ir.ok);
    CHECK(ir_infer_regions(&ir));
    CHECK(ir_verify(&ir, &diags));
    llvmgen_result_t res = llvmgen_emit(arena, &ir, "unit_list");
    REQUIRE(res.ok);
    char buf[16384];
    FILE *fp = fmemopen(buf, sizeof buf, "w");
    REQUIRE(fp != nullptr);
    CHECK(llvmgen_print_ir(&res, fp));
    fclose(fp);
    CHECK(strstr(buf, "axon.0") != nullptr);
    llvmgen_dispose(&res);

    arena_destroy(arena);
}

/* The kind that the first line of `ir` with `what` in it is tagged with. */
static char *tag_of(const char *ir, const char *what, char *out, size_t size) {
    const char *line = strstr(ir, what);
    const char *tag = line != nullptr ? strstr(line, "!tbaa !") : nullptr;
    out[0] = '\0';
    if (tag == nullptr) {
        return out;
    }
    /* `!5 = !{!6, !6, i64 0}`, and then `!6 = !{!"axon.list.elem.num", ..}` */
    char def[32];
    unsigned id = (unsigned)atoi(tag + strlen("!tbaa !"));
    for (int i = 0; i < 2; i++) {
        snprintf(def, sizeof def, "\n!%u = !{!", id);
        const char *at = strstr(ir, def);
        if (at == nullptr) {
            return out;
        }
        at += strlen(def);
        id = (unsigned)atoi(at);
        snprintf(out, size, "%.*s", (int)strcspn(at + 1, "\""), at + 1);
    }
    return out;
}

/* Numbers and rows are never the same memory, which spares LLVM loading rows again. */
static void test_kinds_of_elements(void) {
    arena_t *arena = arena_create(128 * 1024);
    REQUIRE(arena != nullptr);
    str_t src = STR("$ f = (a, s, i) {\n  ~ a[i][0] = 5\n  ^ a[i][1] + s[i].len\n}\n"
                    "^ f([[1, 2]], [\"a\"], 0)\n");
    diag_array_t diags = {0};
    token_array_t toks = lex_file(arena, src, &diags);
    ast_t ast = parse_tokens(arena, src, &toks, &diags);
    check_t chk = check_file(arena, &ast, &diags);
    REQUIRE(!chk.oom && diags.len == 0);
    ir_module_t ir = ir_lower(arena, &chk);
    REQUIRE(ir.ok && ir_infer_regions(&ir));
    llvmgen_result_t res = llvmgen_emit(arena, &ir, "unit_kinds");
    REQUIRE(res.ok);
    static char buf[128 * 1024];
    FILE *fp = fmemopen(buf, sizeof buf, "w");
    REQUIRE(fp != nullptr);
    CHECK(llvmgen_print_ir(&res, fp));
    fclose(fp);
    char kind[64];
    CHECK(strcmp(tag_of(buf, "%lelm = load ptr", kind, sizeof kind), "axon.list.elem.ref") == 0);
    CHECK(strcmp(tag_of(buf, "store i64 5, ptr %ep", kind, sizeof kind), "axon.list.elem.num") ==
          0);
    CHECK(strcmp(tag_of(buf, " = load { ptr, i64", kind, sizeof kind), "axon.list.elem") == 0);
    llvmgen_dispose(&res);
    arena_destroy(arena);
}

int main(void) {
    /* inline list helpers in emitted LLVM IR */
    RUN(run_case);
    RUN(test_kinds_of_elements);
    return test_failures != 0;
}
