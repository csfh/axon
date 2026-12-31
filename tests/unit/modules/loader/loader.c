/*
 * tests/unit/modules/loader/loader.c - Unit tests for
 * src/modules/loader/loader.c.
 */

#include <string.h>

#include "base/arena.h"
#include "modules/loader.h"
#include "test.h"

static void test_load_modules_with_std_import(void) {
    arena_t *arena = arena_create(64 * 1024);
    REQUIRE(arena != nullptr);
    module_graph_t g = loader_load(
        arena, "entry.axon",
        STR("/ std/time\n$ _ = time.now_ms()\n"), "check");
    CHECK(g.ok);
    CHECK(g.modules.len >= 2);
    CHECK(strcmp(module_path_for_node(&g, 0, "fallback.axon"), "entry.axon") == 0);
    arena_destroy(arena);
}

int main(void) {
    RUN(test_load_modules_with_std_import);
    return test_failures != 0;
}
