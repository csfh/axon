/*
 * tests/unit/llvmgen/emit/map_table.c - Unit tests for src/llvmgen/emit/map_table.c.
 *
 * tests/golden/run/map_table.axon covers what the functions do.
 */

#include "base/arena.h"
#include "ir/ir.h"
#include "ir/lower.h"
#include "ir/region.h"
#include "llvmgen/llvmgen.h"
#include "modules/loader.h"
#include "test.h"
#include "types/check.h"

#include <string.h>

/* The functions of `mod` with a body whose name starts with `prefix`. */
static int count_fns(LLVMModuleRef mod, const char *prefix) {
    int n = 0;
    for (LLVMValueRef fn = LLVMGetFirstFunction(mod); fn != nullptr;
         fn = LLVMGetNextFunction(fn)) {
        size_t len = 0;
        const char *name = LLVMGetValueName2(fn, &len);
        n += LLVMCountBasicBlocks(fn) > 0 && strncmp(name, prefix, strlen(prefix)) == 0;
    }
    return n;
}

/* One function for each type of map and what is done with it, however often. */
static void test_one_fn_per_type(void) {
    arena_t *arena = arena_create(256 * 1024);
    REQUIRE(arena != nullptr);
    str_t src = STR(
        "/ std/io\n"
        "/ std/collections/map\n"
        "$ a = map.make()\n"
        "a.put(1, 'one').put(2, 'two')\n"
        "$ b = map.make()\n"
        "b.put(3, 'three')\n"
        "$ c = map.make()\n"
        "c.put('k', 1)\n"
        "io.print(\"{a.get(1)} {a.has(2)} {b.get(3)} {c.remove('k')}\")\n");
    module_graph_t graph = loader_load(arena, "unit_table.axon", src, "check");
    REQUIRE(graph.ok && !graph.oom && graph.diags.len == 0);
    diag_array_t diags = {0};
    check_t chk = check_modules(arena, &graph, &diags);
    REQUIRE(!chk.oom && !chk.has_errors && diags.len == 0);
    ir_module_t ir = ir_lower(arena, &chk);
    REQUIRE(ir.ok);
    CHECK(ir_infer_regions(&ir));
    CHECK(ir_verify(&ir, &diags));
    llvmgen_result_t res = llvmgen_emit(arena, &ir, "unit_map_table");
    REQUIRE(res.ok);
    CHECK(count_fns(res.mod, "axon.map.put.") == 2);
    CHECK(count_fns(res.mod, "axon.map.find.") == 1);
    CHECK(count_fns(res.mod, "axon.map.remove.") == 1);
    CHECK(LLVMGetNamedFunction(res.mod, "axon_map_find") == nullptr);
    llvmgen_dispose(&res);
    arena_destroy(arena);
}

int main(void) {
    RUN(test_one_fn_per_type);
    return test_failures != 0;
}
