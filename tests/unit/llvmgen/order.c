/*
 * tests/unit/llvmgen/order.c - Unit tests for src/llvmgen/order.c.
 */

#include <stdio.h>
#include <string.h>

#include "base/arena.h"
#include "ir/ir.h"
#include "ir/lower.h"
#include "ir/region.h"
#include "llvmgen/llvmgen.h"
#include "modules/loader.h"
#include "test.h"
#include "types/check.h"

/* What the LLVM IR of a program that sorts `list` is, before optimization. */
static void ir_of(const char *list, char *buf, size_t size) {
    buf[0] = '\0';
    arena_t *arena = arena_create(128 * 1024);
    REQUIRE(arena != nullptr);
    char src[256];
    int n = snprintf(src, sizeof src, "/ std/list\n$ _ = list.sort(%s)\n", list);
    REQUIRE(n > 0 && (size_t)n < sizeof src);
    module_graph_t mods = loader_load(arena, "test.axon", str_from_cstr(src), "check");
    REQUIRE(mods.ok);
    diag_array_t diags = {0};
    check_t chk = check_modules(arena, &mods, &diags);
    REQUIRE(!chk.oom && diags.len == 0);
    ir_module_t ir = ir_lower(arena, &chk);
    REQUIRE(ir.ok);
    CHECK(ir_infer_regions(&ir));
    CHECK(ir_verify(&ir, &diags));
    llvmgen_result_t res = llvmgen_emit(arena, &ir, "unit_order");
    REQUIRE(res.ok);
    FILE *fp = fmemopen(buf, size, "w");
    REQUIRE(fp != nullptr);
    CHECK(llvmgen_print_ir(&res, fp));
    fclose(fp);
    llvmgen_dispose(&res);
    arena_destroy(arena);
}

/* Scalars are compared in place, everything else by a function of its type. */
static void test_what_compares(void) {
    static char buf[256 * 1024];
    static const struct {
        const char *list;
        const char *has;
        bool calls;
    } cases[] = {
        {"[2, 1]", "icmp slt i64", false},
        {"[<ui8> 2, <ui8> 1]", "icmp ult i8", false},
        {"[|, _]", "icmp ult i1", false},
        {"[2.0, 1.0]", "fcmp ult double", false},
        {"['b', 'a']", "@axon_str_cmp(", false},
        {"[(2, 'b'), (1, 'a')]", "@axon_str_cmp(", true},
        {"[{ a: 1.5 }]", "fcmp ult double", true},
        {"[[2], [1]]", "@axon_list_cmp(", true},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        ir_of(cases[i].list, buf, sizeof buf);
        CHECK(strstr(buf, cases[i].has) != nullptr);
        CHECK((strstr(buf, "@axon.cmp.") != nullptr) == cases[i].calls);
    }
}

int main(void) {
    RUN(test_what_compares);
    return test_failures != 0;
}
