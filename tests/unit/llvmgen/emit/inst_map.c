/*
 * tests/unit/llvmgen/emit/inst_map.c - Unit tests for src/llvmgen/emit/inst_map.c.
 */

#include "base/arena.h"
#include "ir/ir.h"
#include "ir/lower.h"
#include "ir/region.h"
#include "llvmgen/llvmgen.h"
#include "modules/loader.h"
#include "test.h"
#include "types/check.h"

#include <stdio.h>
#include <string.h>

static int count_calls(LLVMValueRef fn, const char *callee) {
    int n = 0;
    for (LLVMBasicBlockRef bb = LLVMGetFirstBasicBlock(fn); bb != nullptr;
         bb = LLVMGetNextBasicBlock(bb)) {
        for (LLVMValueRef in = LLVMGetFirstInstruction(bb); in != nullptr;
             in = LLVMGetNextInstruction(in)) {
            size_t len = 0;
            n += LLVMIsACallInst(in) != nullptr &&
                 strcmp(LLVMGetValueName2(LLVMGetCalledValue(in), &len), callee) == 0;
        }
    }
    return n;
}

/* The function whose name starts with `prefix` and that calls `callee`. */
static LLVMValueRef fn_calling(LLVMModuleRef mod, const char *prefix, const char *callee) {
    for (LLVMValueRef fn = LLVMGetFirstFunction(mod); fn != nullptr; fn = LLVMGetNextFunction(fn)) {
        size_t len = 0;
        if (strncmp(LLVMGetValueName2(fn, &len), prefix, strlen(prefix)) == 0 &&
            count_calls(fn, callee) == 1) {
            return fn;
        }
    }
    return nullptr;
}

/* The functions that call one hash or the other for the same type of key. */
static int count_switches(LLVMModuleRef mod) {
    static const char prefix[] = "axon.map.hash.";
    int n = 0;
    for (LLVMValueRef fn = LLVMGetFirstFunction(mod); fn != nullptr; fn = LLVMGetNextFunction(fn)) {
        size_t len = 0;
        const char *name = LLVMGetValueName2(fn, &len);
        if (strncmp(name, prefix, sizeof prefix - 1) != 0) {
            continue;
        }
        char sip[64];
        char mix[64];
        snprintf(sip, sizeof sip, "axon.map.sip.%s", name + sizeof prefix - 1);
        snprintf(mix, sizeof mix, "axon.map.mix.%s", name + sizeof prefix - 1);
        n += count_calls(fn, sip) == 1 && count_calls(fn, mix) == 1;
    }
    return n;
}

static void test_emit_map_ops_and_keys(void) {
    arena_t *arena = arena_create(256 * 1024);
    REQUIRE(arena != nullptr);
    str_t src = STR(
        "/ std/io\n"
        "/ std/collections/map\n"
        "$ m = map.make()\n"
        "$ seeded = m.seed(11, 22)\n"
        "m.put(1, 'one').put('1', 'str_one')\n"
        "$ got = m.get(1)\n"
        "$ rem = m.remove('1')\n"
        "$ ks = m.keys()\n"
        "$ vs = m.values()\n"
        "$ es = m.entries()\n"
        "$ tm = map.make()\n"
        "tm.put((|, 'k'), 99)\n"
        "$ idx = map.from_indexed(['a', 'b'])\n"
        "io.print(\"{m} {tm} {idx} {got} {rem} {seeded} {ks.len} {vs.len} {es.len} {m == m}\")\n");
    module_graph_t graph = loader_load(arena, "unit_map.axon", src, "check");
    REQUIRE(graph.ok && !graph.oom && graph.diags.len == 0);
    diag_array_t diags = {0};
    check_t chk = check_modules(arena, &graph, &diags);
    REQUIRE(!chk.oom && !chk.has_errors && diags.len == 0);
    ir_module_t ir = ir_lower(arena, &chk);
    REQUIRE(ir.ok);
    CHECK(ir_infer_regions(&ir));
    CHECK(ir_verify(&ir, &diags));
    llvmgen_result_t res = llvmgen_emit(arena, &ir, "unit_inst_map");
    REQUIRE(res.ok);
    /* Text is hashed by the runtime: with SipHash for a map that was seeded, and if not, fast. */
    CHECK(fn_calling(res.mod, "axon.map.sip.", "axon_map_siphash24") != nullptr);
    CHECK(fn_calling(res.mod, "axon.map.mix.", "axon_map_mix") != nullptr);
    CHECK(count_switches(res.mod) == 3);
    llvmgen_dispose(&res);
    arena_destroy(arena);
}

int main(void) {
    RUN(test_emit_map_ops_and_keys);
    return test_failures != 0;
}
