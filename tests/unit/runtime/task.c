/*
 * tests/unit/runtime/task.c - Unit tests for runtime/axon_task.c and atomic RC.
 *
 * Exercises:
 *   1. Atomic retain/release across concurrent worker tasks sharing one RC object.
 *   2. Bounded-queue overflow (>1024 queued tasks) inline helping without deadlock.
 *   3. Steal-on-join and nested join frames (spawn order, first error wins).
 *   4. Detached task cleanup and clean pool reset across multiple shutdown cycles.
 *   5. How counts are updated: atomically from the first task until all threads ended.
 *   6. Tasks with threads of their own, and those that run at once.
 */

#define _POSIX_C_SOURCE 200809L

#include <pthread.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "test.h"
#include "axon_internal.h"

typedef struct shared_box_t {
    _Atomic(int64_t) touches;
} shared_box_t;

static _Atomic(int) g_drop_count = 0;

static void drop_shared_box(void *p) {
    (void)p;
    atomic_fetch_add_explicit(&g_drop_count, 1, memory_order_relaxed);
}

typedef struct rc_env_t {
    shared_box_t *box;
    int64_t delta;
} rc_env_t;

static void drop_rc_env(void *p) {
    rc_env_t *env = (rc_env_t *)p;
    if (env->box != nullptr) {
        axon_rc_release(env->box);
    }
}

static void run_rc_touch(axon_task_t *task, void *env_ptr) {
    rc_env_t *env = (rc_env_t *)env_ptr;
    for (int i = 0; i < 64; i++) {
        axon_rc_retain(env->box);
        atomic_fetch_add_explicit(&env->box->touches, env->delta, memory_order_relaxed);
        axon_rc_release(env->box);
    }
    int64_t out = env->delta * 64;
    axon_task_complete_ok(task, &out, sizeof out, nullptr);
}

static void test_atomic_rc_and_overflow_helping(void) {
    atomic_store(&g_drop_count, 0);
    shared_box_t *box =
        (shared_box_t *)axon_rc_alloc(sizeof *box, alignof(shared_box_t), drop_shared_box);
    REQUIRE(box != nullptr);
    atomic_init(&box->touches, 0);

    /* Spawn 1200 tasks (> 1024 queue bound) sharing the same RC object. */
    enum { N = 1200 };
    void *handles[N];
    for (int i = 0; i < N; i++) {
        rc_env_t *env =
            (rc_env_t *)axon_rc_alloc(sizeof *env, alignof(rc_env_t), drop_rc_env);
        axon_rc_retain(box);
        env->box = box;
        env->delta = i + 1;
        handles[i] = axon_task_spawn(run_rc_touch, env);
    }

    int64_t sum = 0;
    for (int i = 0; i < N; i++) {
        int64_t val = 0;
        uint8_t is_err = axon_task_join(handles[i], &val, sizeof val, nullptr);
        CHECK(is_err == 0);
        sum += val;
        axon_rc_release(handles[i]);
    }

    int64_t expected = (int64_t)N * (N + 1) / 2 * 64;
    CHECK(sum == expected);
    CHECK(atomic_load(&box->touches) == expected);

    CHECK(axon_task_shutdown(0) == 0);
    CHECK(atomic_load(&g_drop_count) == 0);
    axon_rc_release(box);
    CHECK(atomic_load(&g_drop_count) == 1);
}

typedef struct err_env_t {
    int64_t code;
} err_env_t;

static void run_fail_code(axon_task_t *task, void *env_ptr) {
    err_env_t *env = (err_env_t *)env_ptr;
    axon_strbuf_t sb;
    axon_strbuf_init(&sb);
    axon_strbuf_i64(&sb, env->code);
    axon_task_complete_err(task, &env->code, sizeof env->code, 12345ULL, nullptr, &sb, 0);
}

static void run_check_mode(axon_task_t *task, void *env_ptr) {
    (void)env_ptr;
    int64_t out = axon_rt_rc_mode;
    axon_task_complete_ok(task, &out, sizeof out, nullptr);
}

static void test_count_mode(void) {
    CHECK(axon_rt_rc_mode == AXON_RC_PLAIN);
    axon_rc_release(axon_task_spawn(run_check_mode, axon_rc_alloc(8, 8, nullptr)));
    CHECK(axon_rt_rc_mode == AXON_RC_ATOMIC);

    /* Counting the updates goes first, and what tasks need is back after it. */
    axon_rt_stats_reset(true);
    CHECK(axon_rt_rc_mode == AXON_RC_STATS);
    axon_rt_stats_reset(false);
    CHECK(axon_rt_rc_mode == AXON_RC_ATOMIC);

    CHECK(axon_task_shutdown(0) == 0);
    CHECK(axon_rt_rc_mode == AXON_RC_PLAIN);
}

static void test_join_frame_first_error_order(void) {
    axon_join_frame_t frame;
    axon_task_frame_enter(&frame);

    for (int i = 1; i <= 5; i++) {
        err_env_t *env =
            (err_env_t *)axon_rc_alloc(sizeof *env, alignof(err_env_t), nullptr);
        env->code = i * 10;
        void *h = axon_task_spawn(run_fail_code, env);
        axon_rc_release(h); /* owned by frame */
    }

    int64_t err_val = 0;
    uint64_t err_hash = 0;
    uint8_t is_err = axon_task_frame_exit(&frame, &err_val, sizeof err_val, &err_hash);
    CHECK(is_err == 1);
    CHECK(err_val == 10); /* first spawned failing task wins */
    CHECK(err_hash == 12345ULL);

    CHECK(axon_task_shutdown(0) == 0);
}

/* A block that starts tasks forever only remembers those that run and those that failed. */
static void test_join_frame_forgets(void) {
    axon_join_frame_t frame;
    axon_task_frame_enter(&frame);
    for (int i = 0; i < 20000; i++) {
        bool fails = i == 3 || i == 15000;
        err_env_t *env =
            (err_env_t *)axon_rc_alloc(sizeof *env, alignof(err_env_t), nullptr);
        env->code = i;
        axon_rc_release(axon_task_spawn(fails ? run_fail_code : run_check_mode, env));
    }
    /* No more than 1024 can wait, and 16 run. */
    CHECK(frame.cap <= 4096);

    int64_t err_val = 0;
    uint64_t err_hash = 0;
    CHECK(axon_task_frame_exit(&frame, &err_val, sizeof err_val, &err_hash) == 1);
    CHECK(err_val == 3);
    CHECK(axon_task_shutdown(0) == 0);
}

static _Atomic(int64_t) g_waiting = 0;
static _Atomic(bool) g_go = false;

/* Ends once somebody else says so. */
static void run_wait(axon_task_t *task, void *env_ptr) {
    (void)env_ptr;
    atomic_fetch_add(&g_waiting, 1);
    while (!atomic_load(&g_go)) {
        axon_sleep_ms(1);
    }
    axon_task_complete_ok(task, nullptr, 0, nullptr);
}

static void run_go(axon_task_t *task, void *env_ptr) {
    (void)env_ptr;
    atomic_store(&g_go, true);
    axon_task_complete_ok(task, nullptr, 0, nullptr);
}

/* Tasks with threads of their own leave the workers to the others, however few there are. */
static void test_own_threads(void) {
    axon_os_limit_threads(2);
    int64_t n = axon_task_own_threads();
    CHECK(n >= 1 && n <= 2);
    axon_join_frame_t frame;
    axon_task_frame_enter(&frame);
    for (int64_t i = 0; i < n; i++) {
        axon_rc_release(axon_task_spawn(run_wait, nullptr));
    }
    while (atomic_load(&g_waiting) < n) {
        axon_sleep_ms(1);
    }
    axon_rc_release(axon_task_spawn(run_go, nullptr));
    uint8_t out[8];
    uint64_t hash = 0;
    CHECK(axon_task_frame_exit(&frame, out, sizeof out, &hash) == AXON_TASK_OK);
    CHECK(axon_task_shutdown(0) == 0);
    axon_os_limit_threads(16);
}

typedef struct here_t {
    pthread_t thread;
    int64_t code; /* it fails with, if that is not 0 */
    bool *ran;
} here_t;

static void run_here_check(axon_task_t *task, void *env_ptr) {
    here_t *env = env_ptr;
    *env->ran = pthread_equal(env->thread, pthread_self()) != 0;
    if (env->code != 0) {
        axon_task_complete_err(task, &env->code, sizeof env->code, 7, nullptr, nullptr, 0);
    } else {
        axon_task_complete_ok(task, nullptr, 0, nullptr);
    }
}

static void spawn_here(int64_t code) {
    bool ran = false;
    here_t *env = axon_rc_alloc(sizeof *env, alignof(here_t), nullptr);
    *env = (here_t){.thread = pthread_self(), .code = code, .ran = &ran};
    axon_task_run_next();
    void *handle = axon_task_spawn(run_here_check, env);
    CHECK(ran);
    axon_rc_release(handle);
}

/* No join block has to do with them, but an error is reported at the end. */
static void test_run_next(void) {
    axon_join_frame_t frame;
    axon_task_frame_enter(&frame);
    spawn_here(0);
    uint8_t out[8];
    uint64_t hash = 0;
    CHECK(frame.len == 0);
    CHECK(axon_task_shutdown(0) == 0);
    spawn_here(5);
    CHECK(frame.len == 0);
    CHECK(axon_task_frame_exit(&frame, out, sizeof out, &hash) == AXON_TASK_OK);
    CHECK(axon_task_shutdown(0) == 1);
}

int main(void) {
    RUN(test_atomic_rc_and_overflow_helping);
    RUN(test_join_frame_first_error_order);
    RUN(test_join_frame_forgets);
    RUN(test_count_mode);
    RUN(test_own_threads);
    RUN(test_run_next);
    return test_failures != 0;
}
