/*
 * tests/unit/cli/pipeline.c - Unit tests for src/cli/pipeline.c.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "base/arena.h"
#include "cli/internal.h"
#include "test.h"

static void test_pipeline_salt_and_hashes(void) {
    arena_t *arena = arena_create(128 * 1024);
    REQUIRE(arena != nullptr);
    ir_hash_salt_t salt = {0};
    CHECK(llvmgen_hash_salt(arena, &salt));
    CHECK(salt.llvm_version != nullptr);
    CHECK(salt.target_triple != nullptr);

    char path[] = "/tmp/axon_unit_pipe_XXXXXX";
    int fd = mkstemp(path);
    REQUIRE(fd >= 0);
    /* `add` is inlined, and `larger` has a branch and stays a function. */
    const char *src = "$ add = (a, b) {\n  ^ a + b\n}\n"
                      "$ larger = (a, b) {\n  ? a > b {\n    ^ a\n  }\n  ^ b\n}\n"
                      "^ larger(add(2, 3), 4)\n";
    REQUIRE(write(fd, src, strlen(src)) == (ssize_t)strlen(src));
    close(fd);

    ir_module_t ir = {0};
    CHECK(axon_cli_compile_to_ir(arena, "hash", path, &ir, nullptr) == 0);
    CHECK(ir.fns.len >= 3);
    uint8_t (*hashes)[AXON_BLAKE3_OUT_LEN] = nullptr;
    CHECK(axon_cli_compute_fn_hashes(arena, &ir, &hashes));
    REQUIRE(hashes != nullptr);
    uint32_t *reach = nullptr; size_t n_reach = 0;
    CHECK(axon_cli_collect_reachable_fns(arena, &ir, &reach, &n_reach));
    CHECK(n_reach == 2);
    CHECK(reach[0] == 0);
    unlink(path);
    arena_destroy(arena);
}

int main(void) {
    RUN(test_pipeline_salt_and_hashes);
    return test_failures != 0;
}
