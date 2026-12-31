/*
 * tests/unit/llvmgen/aot.c - Unit tests for src/llvmgen/aot.c.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <llvm-c/TargetMachine.h>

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
    str_t src = STR("^ 42\n");
    diag_array_t diags = {0};
    token_array_t toks = lex_file(arena, src, &diags);
    ast_t ast = parse_tokens(arena, src, &toks, &diags);
    check_t chk = check_file(arena, &ast, &diags);
    REQUIRE(!chk.oom && diags.len == 0);
    ir_module_t ir = ir_lower(arena, &chk);
    REQUIRE(ir.ok);
    CHECK(ir_infer_regions(&ir));
    CHECK(ir_verify(&ir, &diags));
    llvmgen_result_t res = llvmgen_emit(arena, &ir, "unit_aot");
    REQUIRE(res.ok);
    char path[] = "/tmp/axon_unit_aot_XXXXXX";
    int fd = mkstemp(path);
    REQUIRE(fd >= 0); close(fd);
    CHECK(llvmgen_emit_object(arena, &res, path));
    unlink(path);
    llvmgen_dispose(&res);

    arena_destroy(arena);
}

/* Scatters are avoided on AMD's CPUs only, and the cache key says so. */
static void test_cpu_features(void) {
    lg_init_native_target();
    char *has = LLVMGetHostCPUFeatures();
    char *intel = lg_cpu_features("sapphirerapids");
    char *amd = lg_cpu_features("znver5");
    CHECK(strcmp(intel, has) == 0);
    CHECK(strncmp(amd, has, strlen(has)) == 0);
    CHECK(strcmp(amd + strlen(has), ",+prefer-no-scatter") == 0);

    arena_t *arena = arena_create(16 * 1024);
    REQUIRE(arena != nullptr);
    const char *cpu = nullptr;
    const char *features = nullptr;
    REQUIRE(llvmgen_host_info(arena, nullptr, &cpu, &features));
    CHECK(strcmp(features, strncmp(cpu, "znver", 5) == 0 ? amd : has) == 0);
    arena_destroy(arena);
    LLVMDisposeMessage(amd);
    LLVMDisposeMessage(intel);
    LLVMDisposeMessage(has);
}

/* A loop that writes to a field of some elements, which LLVM likes to do with scatters. */
static void test_no_scatter_on_amd(void) {
    arena_t *arena = arena_create(256 * 1024);
    REQUIRE(arena != nullptr);
    str_t src = STR(
        "% body {\n  ~ x = 0.0\n  ~ y = 0.0\n  ~ vx = 0.0\n  ~ vy = 0.0\n}\n"
        "$ step = (bs, dt) {\n"
        "  * i: 0..bs.len - 1 {\n"
        "    ~ bs[i].x = bs[i].x + bs[i].vx * dt\n"
        "    ~ bs[i].y = bs[i].y + bs[i].vy * dt\n"
        "    ? bs[i].x > 100.0 {\n      ~ bs[i].vx = 0.0 - bs[i].vx\n    }\n"
        "    ? bs[i].y > 100.0 {\n      ~ bs[i].vy = 0.0 - bs[i].vy\n    }\n"
        "  }\n}\n"
        "~ bs = [body{}]\n"
        "* i: 0..999 {\n  ~ bs[] = body{ x: <f64> i }\n}\n"
        "step(bs, 0.01)\n"
        "^ <i64> bs[7].x\n");
    diag_array_t diags = {0};
    token_array_t toks = lex_file(arena, src, &diags);
    ast_t ast = parse_tokens(arena, src, &toks, &diags);
    check_t chk = check_file(arena, &ast, &diags);
    REQUIRE(!chk.oom && diags.len == 0);
    ir_module_t ir = ir_lower(arena, &chk);
    REQUIRE(ir.ok);
    CHECK(ir_infer_regions(&ir));
    llvmgen_result_t res = llvmgen_emit(arena, &ir, "unit_scatter");
    REQUIRE(res.ok);
    const uint8_t *bytes = nullptr;
    size_t size = 0;
    REQUIRE(lg_emit_module_to_bytes(arena, &res, "default<O2>", false, &bytes, &size, nullptr));
    int scatters = 0;
    for (LLVMValueRef fn = LLVMGetFirstFunction(res.mod); fn != nullptr;
         fn = LLVMGetNextFunction(fn)) {
        size_t len = 0;
        scatters += strstr(LLVMGetValueName2(fn, &len), "masked.scatter") != nullptr;
    }
    char *cpu = LLVMGetHostCPUName();
    CHECK(scatters == 0 || strncmp(cpu, "znver", 5) != 0);
    LLVMDisposeMessage(cpu);
    llvmgen_dispose(&res);
    arena_destroy(arena);
}

int main(void) {
    /* AOT object file emission */
    RUN(run_case);
    RUN(test_cpu_features);
    RUN(test_no_scatter_on_amd);
    return test_failures != 0;
}
