/*
 * tests/unit/cache/cache.c - Unit tests for src/cache/cache.c.
 */

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "base/arena.h"
#include "base/blake3.h"
#include "cache/cache.h"
#include "test.h"

static void test_cache_put_get_stats_clear(void) {
    char tmpl[] = "/tmp/axon_unit_cache_XXXXXX";
    char *dir = mkdtemp(tmpl);
    REQUIRE(dir != nullptr);
    REQUIRE(setenv("AXON_CACHE_DIR", dir, 1) == 0);
    unsetenv("AXON_NO_CACHE");

    arena_t *arena = arena_create(64 * 1024);
    REQUIRE(arena != nullptr);

    uint8_t key[AXON_BLAKE3_OUT_LEN];
    axon_blake3_hash((const uint8_t *)"fn-a", 4, key);

    const char payload[] = "FAKE_OBJ_BYTES";
    CHECK(axon_cache_put_fn(arena, key, (const uint8_t *)payload, sizeof(payload)));

    const char *got_path = nullptr;
    const uint8_t *got = nullptr;
    size_t got_len = 0;
    CHECK(axon_cache_get_fn(arena, key, &got_path, &got, &got_len));
    REQUIRE(got != nullptr && got_path != nullptr);
    CHECK(got_len == sizeof(payload));
    CHECK(memcmp(got, payload, sizeof(payload)) == 0);

    uint8_t hs_key[AXON_BLAKE3_OUT_LEN];
    axon_blake3_hash((const uint8_t *)"hs-a", 4, hs_key);
    CHECK(axon_cache_put_hs(arena, hs_key, (const uint8_t *)payload, sizeof(payload)));

    axon_cache_stats_t st = axon_cache_stats(arena);
    CHECK(st.available);
    CHECK(st.entries == 2); /* 1 fn + 1 hs */

    CHECK(axon_cache_clear(arena) >= 2);
    st = axon_cache_stats(arena);
    CHECK(st.entries == 0);

    arena_destroy(arena);
    unsetenv("AXON_CACHE_DIR");
    (void)rmdir(dir);
}

static void test_cache_disabled_via_env(void) {
    REQUIRE(setenv("AXON_NO_CACHE", "1", 1) == 0);
    arena_t *arena = arena_create(4096);
    REQUIRE(arena != nullptr);
    CHECK(axon_cache_dir(arena) == nullptr);
    arena_destroy(arena);
    unsetenv("AXON_NO_CACHE");
}

/* A proof is an entry that says only that it is there. */
static void test_cache_proofs(void) {
    char tmpl[] = "/tmp/axon_unit_proof_XXXXXX";
    char *dir = mkdtemp(tmpl);
    REQUIRE(dir != nullptr);
    REQUIRE(setenv("AXON_CACHE_DIR", dir, 1) == 0);
    unsetenv("AXON_NO_CACHE");
    arena_t *arena = arena_create(64 * 1024);
    REQUIRE(arena != nullptr);

    uint8_t key[AXON_BLAKE3_OUT_LEN];
    axon_blake3_hash((const uint8_t *)"proof-a", 7, key);
    CHECK(!axon_cache_has_proof(arena, key));
    CHECK(axon_cache_put_proof(arena, key));
    CHECK(axon_cache_has_proof(arena, key));
    /* It is not an object, and the object namespaces do not see it. */
    CHECK(!axon_cache_get_fn(arena, key, nullptr, nullptr, nullptr));
    axon_cache_stats_t st = axon_cache_stats(arena);
    CHECK(st.entries == 1);
    CHECK(axon_cache_clear(arena) == 1);
    CHECK(!axon_cache_has_proof(arena, key));

    unsetenv("AXON_CACHE_DIR");
    (void)rmdir(dir);
    arena_destroy(arena);
}

int main(void) {
    RUN(test_cache_proofs);
    RUN(test_cache_put_get_stats_clear);
    RUN(test_cache_disabled_via_env);
    return test_failures != 0;
}
