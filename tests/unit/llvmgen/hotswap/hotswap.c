/*
 * tests/unit/llvmgen/hotswap/hotswap.c - Deterministic tests for the runtime dispatch table,
 * hot-swap per-function hashing, v9/hs cache, error recovery, and concurrent
 * live swaps across generations.
 */

#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "base/arena.h"
#include "base/str.h"
#include "cache/cache.h"
#include "llvmgen/hotswap.h"
#include "axon_rt.h"
#include "test.h"

typedef int64_t (*i64_fn1_t)(int64_t);

static char g_cache_dir[128];

static void setup_cache_env(void) {
    snprintf(g_cache_dir, sizeof g_cache_dir, "/tmp/axon_hs_test_%ld", (long)getpid());
    (void)setenv("AXON_CACHE_DIR", g_cache_dir, 1);
    (void)unsetenv("AXON_NO_CACHE");
}

static void cleanup_cache_env(void) {
    arena_t *a = arena_create(16 * 1024);
    if (a != nullptr) {
        (void)axon_cache_clear(a);
        arena_destroy(a);
    }
    char cmd[256];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", g_cache_dir);
    (void)system(cmd);
}

static void test_dispatch_table_address_stability(void) {
    axon_fn_table_reset();
    int dummy_a = 1, dummy_b = 2;
    uint32_t s0 = axon_fn_slot_alloc(&dummy_a);
    _Atomic(void *) *addr0 = axon_fn_slot_addr(s0);
    REQUIRE(addr0 != nullptr);
    CHECK(axon_fn_slot_load(s0) == &dummy_a);

    /* Allocate across chunk boundary (1024 -> > 2048 slots) and verify addr0 never moves. */
    for (uint32_t i = 0; i < AXON_FN_SLOT_CHUNK * 2 + 5; i++) {
        (void)axon_fn_slot_alloc(&dummy_b);
    }
    CHECK(axon_fn_slot_addr(s0) == addr0);
    axon_fn_slot_store(s0, &dummy_b);
    CHECK(axon_fn_slot_load(s0) == &dummy_b);
    axon_fn_table_reset();
}

static void test_hotswap_lifecycle_and_cache(void) {
    setup_cache_env();
    axon_fn_table_reset();

    const char *v1 =
        "$ compute = (x) {\n"
        "  ^ x + 1\n"
        "}\n"
        "$ caller = (x) {\n"
        "  ^ compute(x) * 2\n"
        "}\n"
        "^ caller(5)\n";

    axon_hotswap_stats_t st = {0};
    char err[512] = {0};
    axon_hotswap_t *hs = axon_hotswap_create("hs_test.axon", str_from_cstr(v1), true,
                                             &st, err, sizeof err);
    REQUIRE(hs != nullptr);
    CHECK(st.gen == 0);
    CHECK(st.added >= 3);

    uint32_t compute_slot = axon_hotswap_find_slot(hs, "compute");
    uint32_t caller_slot = axon_hotswap_find_slot(hs, "caller");
    REQUIRE(compute_slot != AXON_FN_SLOT_NONE);
    REQUIRE(caller_slot != AXON_FN_SLOT_NONE);
    i64_fn1_t compute_fn = (i64_fn1_t)(uintptr_t)axon_fn_slot_load(compute_slot);
    i64_fn1_t caller_fn = (i64_fn1_t)(uintptr_t)axon_fn_slot_load(caller_slot);
    REQUIRE(compute_fn != nullptr && caller_fn != nullptr);
    CHECK(compute_fn(5) == 6);
    CHECK(caller_fn(5) == 12);

    /* v2: edit compute only -> caller MUST stay unchanged (not swapped/recompiled). */
    const char *v2 =
        "$ compute = (x) {\n"
        "  ^ x + 10\n"
        "}\n"
        "$ caller = (x) {\n"
        "  ^ compute(x) * 2\n"
        "}\n"
        "^ caller(5)\n";
    CHECK(axon_hotswap_reload(hs, str_from_cstr(v2), &st));
    CHECK(st.gen == 1);
    CHECK(st.swapped == 1);
    CHECK(st.added == 0);
    CHECK(st.unchanged >= 2);
    CHECK(strstr(st.swapped_names, "compute") != nullptr);
    /* Caller slot pointer is identical, yet calling it returns v2's result via compute's slot. */
    CHECK((i64_fn1_t)(uintptr_t)axon_fn_slot_load(caller_slot) == caller_fn);
    CHECK(caller_fn(5) == 30);

    /* v3: add a new helper called by compute -> new slot allocated and works. */
    const char *v3 =
        "$ bonus = (x) {\n"
        "  ^ x + 100\n"
        "}\n"
        "$ compute = (x) {\n"
        "  ^ bonus(x) + 1\n"
        "}\n"
        "$ caller = (x) {\n"
        "  ^ compute(x) * 2\n"
        "}\n"
        "^ caller(5)\n";
    CHECK(axon_hotswap_reload(hs, str_from_cstr(v3), &st));
    CHECK(st.added == 1);
    CHECK(st.swapped == 1);
    CHECK(axon_hotswap_find_slot(hs, "bonus") != AXON_FN_SLOT_NONE);
    CHECK(caller_fn(5) == 212);

    /* Syntax error leaves running v3 untouched. */
    const char *bad_syn = "$ compute = (x) { ^ x + }\n^ 0\n";
    CHECK(!axon_hotswap_reload(hs, str_from_cstr(bad_syn), &st));
    CHECK(st.error != nullptr && st.error[0] != '\0');
    CHECK(caller_fn(5) == 212);

    /* Type error leaves running v3 untouched. */
    const char *bad_ty =
        "$ compute = (x) {\n"
        "  ^ x + 1.5\n"
        "}\n"
        "$ caller = (x) {\n"
        "  ^ compute(x) * 2\n"
        "}\n"
        "^ caller(5)\n";
    CHECK(!axon_hotswap_reload(hs, str_from_cstr(bad_ty), &st));
    CHECK(st.error != nullptr && st.error[0] != '\0');
    CHECK(caller_fn(5) == 212);

    /* Reload back to v1 -> hits v9/hs/ cache (0 misses). */
    CHECK(axon_hotswap_reload(hs, str_from_cstr(v1), &st));
    CHECK(st.swapped == 1);
    CHECK(st.cache_hits >= 1);
    CHECK(st.cache_misses == 0);
    CHECK(caller_fn(5) == 12);

    /* Cache stats must account for v9/hs/. */
    arena_t *a = arena_create(16 * 1024);
    REQUIRE(a != nullptr);
    axon_cache_stats_t cst = axon_cache_stats(a);
    CHECK(cst.entries >= 3);
    arena_destroy(a);

    axon_hotswap_destroy(hs);
    axon_fn_table_reset();
    cleanup_cache_env();
}

typedef struct worker_ctx_t {
    uint32_t slot_id;
    _Atomic(int) stop;
    _Atomic(int) saw_v1;
    _Atomic(int) saw_v2;
    _Atomic(int) saw_v3;
    _Atomic(int) bad_value;
    _Atomic(int) regressed;
} worker_ctx_t;

static void *concurrent_worker(void *arg) {
    worker_ctx_t *w = arg;
    int last_phase = 0;
    while (!atomic_load_explicit(&w->stop, memory_order_acquire)) {
        i64_fn1_t fn = (i64_fn1_t)(uintptr_t)axon_fn_slot_load(w->slot_id);
        int64_t val = fn(10);
        int phase = 0;
        if (val == 11) {
            atomic_store_explicit(&w->saw_v1, 1, memory_order_relaxed);
            phase = 1;
        } else if (val == 22) {
            atomic_store_explicit(&w->saw_v2, 1, memory_order_relaxed);
            phase = 2;
        } else if (val == 33) {
            atomic_store_explicit(&w->saw_v3, 1, memory_order_relaxed);
            phase = 3;
        } else {
            atomic_store_explicit(&w->bad_value, 1, memory_order_relaxed);
            break;
        }
        if (phase < last_phase) {
            atomic_store_explicit(&w->regressed, 1, memory_order_relaxed);
        }
        last_phase = phase;
    }
    return nullptr;
}

static void test_hotswap_concurrent_monotonic(void) {
    setup_cache_env();
    axon_fn_table_reset();

    const char *v1 = "$ step = (x) {\n  ^ x + 1\n}\n^ step(10)\n";
    const char *v2 = "$ step = (x) {\n  ^ x + 12\n}\n^ step(10)\n";
    const char *v3 = "$ step = (x) {\n  ^ x + 23\n}\n^ step(10)\n";

    axon_hotswap_stats_t st = {0};
    char err[512] = {0};
    axon_hotswap_t *hs = axon_hotswap_create("conc.axon", str_from_cstr(v1), true,
                                             &st, err, sizeof err);
    REQUIRE(hs != nullptr);
    uint32_t slot = axon_hotswap_find_slot(hs, "step");
    REQUIRE(slot != AXON_FN_SLOT_NONE);

    worker_ctx_t w = {.slot_id = slot};
    pthread_t th;
    REQUIRE(pthread_create(&th, nullptr, concurrent_worker, &w) == 0);

    for (int i = 0; i < 500 && !atomic_load(&w.saw_v1); i++) {
        axon_sleep_ms(1);
    }
    CHECK(axon_hotswap_reload(hs, str_from_cstr(v2), &st));
    for (int i = 0; i < 500 && !atomic_load(&w.saw_v2); i++) {
        axon_sleep_ms(1);
    }
    CHECK(axon_hotswap_reload(hs, str_from_cstr(v3), &st));
    for (int i = 0; i < 500 && !atomic_load(&w.saw_v3); i++) {
        axon_sleep_ms(1);
    }

    atomic_store_explicit(&w.stop, 1, memory_order_release);
    (void)pthread_join(th, nullptr);

    CHECK(atomic_load(&w.saw_v1) == 1);
    CHECK(atomic_load(&w.saw_v2) == 1);
    CHECK(atomic_load(&w.saw_v3) == 1);
    CHECK(atomic_load(&w.bad_value) == 0);
    CHECK(atomic_load(&w.regressed) == 0);

    /* Reload back to v1 and confirm cache hit. */
    CHECK(axon_hotswap_reload(hs, str_from_cstr(v1), &st));
    CHECK(st.cache_hits >= 1);
    CHECK(st.cache_misses == 0);

    axon_hotswap_destroy(hs);
    axon_fn_table_reset();
    cleanup_cache_env();
}

static void test_hotswap_stored_closure_dispatches_new_code(void) {
    setup_cache_env();
    const char *v1 =
        "$ step = (x) {\n"
        "  ^ x + 1\n"
        "}\n"
        "$ make_cb = () {\n"
        "  ^ [step]\n"
        "}\n"
        "$ cbs = make_cb()\n"
        "^ cbs[0](41)\n";
    const char *v2 =
        "$ step = (x) {\n"
        "  ^ x + 100\n"
        "}\n"
        "$ make_cb = () {\n"
        "  ^ [step]\n"
        "}\n"
        "$ cbs = make_cb()\n"
        "^ cbs[0](41)\n";

    axon_hotswap_stats_t st = {0};
    char err[512] = {0};
    axon_hotswap_t *hs = axon_hotswap_create("closure_hs.axon", str_from_cstr(v1), true,
                                             &st, err, sizeof err);
    REQUIRE(hs != nullptr);
    /* Save closure list returned by make_cb() BEFORE reloading step. */
    uint32_t mk_slot = axon_hotswap_find_slot(hs, "make_cb");
    REQUIRE(mk_slot != AXON_FN_SLOT_NONE);
    typedef struct axon_closure_val_t {
        int64_t (*fn)(void *env, int64_t x);
        void *env;
    } axon_closure_val_t;
    typedef struct axon_list_hdr_t {
        axon_closure_val_t *data;
        int64_t len;
        int64_t cap;
        void *owner;
        void *region;
    } axon_list_hdr_t;
    typedef axon_list_hdr_t *(*mk_fn_t)(void);
    void *mk_raw = axon_fn_slot_load(mk_slot);
    REQUIRE(mk_raw != nullptr);
    mk_fn_t mk = nullptr;
    memcpy(&mk, &mk_raw, sizeof mk);
    axon_list_hdr_t *list = mk();
    REQUIRE(list != nullptr && list->len == 1);
    axon_closure_val_t saved = list->data[0];
    CHECK(saved.fn(saved.env, 41) == 42);

    /* Reload step: the previously saved closure MUST dispatch to v2! */
    REQUIRE(axon_hotswap_reload(hs, str_from_cstr(v2), &st));
    CHECK(st.swapped == 1);
    CHECK(saved.fn(saved.env, 41) == 141);

    axon_rc_release(list->owner);
    axon_hotswap_destroy(hs);
    axon_fn_table_reset();
    cleanup_cache_env();
}

static void test_hotswap_result_and_union(void) {
    setup_cache_env();
    const char *v1 =
        "% ok_box {\n  ~ v = 0\n}\n"
        "% err_box {\n  ~ code = 0\n}\n"
        "$ safe_div = (a, b) {\n"
        "  ? b == 0 {\n"
        "    ! 1\n"
        "  }\n"
        "  ^ a / b\n"
        "}\n"
        "$ wrap = (flag) {\n"
        "  ? flag {\n"
        "    ^ ok_box{ v: 10 }\n"
        "  }\n"
        "  ^ err_box{ code: 7 }\n"
        "}\n"
        "$ _ = safe_div(10, 2)\n"
        "$ _ = wrap(|)\n"
        "^ 0\n";
    const char *v2 =
        "% ok_box {\n  ~ v = 0\n}\n"
        "% err_box {\n  ~ code = 0\n}\n"
        "$ safe_div = (a, b) {\n"
        "  ? b == 0 {\n"
        "    ! 9\n"
        "  }\n"
        "  ^ a / b + 1\n"
        "}\n"
        "$ wrap = (flag) {\n"
        "  ? flag {\n"
        "    ^ ok_box{ v: 20 }\n"
        "  }\n"
        "  ^ err_box{ code: 7 }\n"
        "}\n"
        "$ _ = safe_div(10, 2)\n"
        "$ _ = wrap(|)\n"
        "^ 0\n";

    axon_hotswap_stats_t st = {0};
    char err[512] = {0};
    axon_hotswap_t *hs = axon_hotswap_create("sum_hs.axon", str_from_cstr(v1), true,
                                             &st, err, sizeof err);
    REQUIRE(hs != nullptr);
    uint32_t div_slot = axon_hotswap_find_slot(hs, "safe_div");
    uint32_t wrap_slot = axon_hotswap_find_slot(hs, "wrap");
    REQUIRE(div_slot != AXON_FN_SLOT_NONE);
    REQUIRE(wrap_slot != AXON_FN_SLOT_NONE);

    typedef struct axon_res_i64_t {
        uint8_t tag;
        int64_t pay[1];
    } axon_res_i64_t;
    typedef axon_res_i64_t (*div_fn_t)(int64_t a, int64_t b);
    div_fn_t dfn = nullptr;
    void *draw = axon_fn_slot_load(div_slot);
    REQUIRE(draw != nullptr);
    memcpy(&dfn, &draw, sizeof dfn);
    axon_res_i64_t r1 = dfn(10, 2);
    CHECK(r1.tag == 0 && r1.pay[0] == 5);
    axon_res_i64_t r1e = dfn(10, 0);
    CHECK(r1e.tag == 1 && r1e.pay[0] == 1);

    REQUIRE(axon_hotswap_reload(hs, str_from_cstr(v2), &st));
    CHECK(st.swapped == 2);
    draw = axon_fn_slot_load(div_slot);
    memcpy(&dfn, &draw, sizeof dfn);
    axon_res_i64_t r2 = dfn(10, 2);
    CHECK(r2.tag == 0 && r2.pay[0] == 6);
    axon_res_i64_t r2e = dfn(10, 0);
    CHECK(r2e.tag == 1 && r2e.pay[0] == 9);

    axon_hotswap_destroy(hs);
    axon_fn_table_reset();
    cleanup_cache_env();
}

static void put_text(const char *path, const char *text) {
    FILE *f = fopen(path, "w");
    REQUIRE(f != nullptr);
    fputs(text, f);
    fclose(f);
}

/* An edit that comes while the last one is compiled is not taken for what was compiled. */
static void test_hotswap_is_stale(void) {
    setup_cache_env();
    axon_fn_table_reset();
    char path[] = "/tmp/axon_hs_stale_XXXXXX";
    int fd = mkstemp(path);
    REQUIRE(fd >= 0);
    close(fd);
    put_text(path, "$ f = (x) {\n  ^ x + 1\n}\n^ f(5)\n");

    axon_hotswap_stats_t st = {0};
    char err[512] = {0};
    axon_hotswap_t *hs = axon_hotswap_create(path, (str_t){0}, true, &st, err, sizeof err);
    REQUIRE(hs != nullptr);
    CHECK(!axon_hotswap_is_stale(hs));
    put_text(path, "$ f = (x) {\n  ^ x + 2\n}\n^ f(5)\n");
    CHECK(axon_hotswap_is_stale(hs));
    CHECK(axon_hotswap_reload(hs, (str_t){0}, &st) && st.swapped == 1);
    CHECK(!axon_hotswap_is_stale(hs));
    unlink(path);
    CHECK(!axon_hotswap_is_stale(hs));

    axon_hotswap_destroy(hs);
    axon_fn_table_reset();
    cleanup_cache_env();
}

int main(void) {
    RUN(test_dispatch_table_address_stability);
    RUN(test_hotswap_lifecycle_and_cache);
    RUN(test_hotswap_concurrent_monotonic);
    RUN(test_hotswap_stored_closure_dispatches_new_code);
    RUN(test_hotswap_result_and_union);
    RUN(test_hotswap_is_stale);
    return test_failures == 0 ? 0 : 1;
}
