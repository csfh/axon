/*
 * tests/unit/runtime/sync.c - Unit tests for runtime/axon_sync.c.
 */

#define _POSIX_C_SOURCE 200809L

#include <pthread.h>
#include <stdint.h>

#include "test.h"
#include "axon_rt.h"

enum { THREADS = 4, ROUNDS = 20000 };

static int64_t *inside(void *sync) {
    return (int64_t *)((char *)sync + AXON_SYNC_VALUE_AT);
}

static void *add(void *sync) {
    for (int i = 0; i < ROUNDS; i++) {
        axon_sync_start(sync);
        /* Only fine if no other thread gets in between. */
        volatile int64_t *n = inside(sync);
        int64_t old = *n;
        *n = old + 1;
        axon_sync_end(sync);
    }
    return nullptr;
}

static void test_turns(void) {
    void *sync = axon_sync_new(sizeof(int64_t), alignof(int64_t), nullptr);
    *inside(sync) = 5;
    pthread_t threads[THREADS];
    for (int i = 0; i < THREADS; i++) {
        REQUIRE(pthread_create(&threads[i], nullptr, add, sync) == 0);
    }
    for (int i = 0; i < THREADS; i++) {
        pthread_join(threads[i], nullptr);
    }
    CHECK(*inside(sync) == 5 + THREADS * ROUNDS);
    axon_rc_release(sync);
}

static int dropped;

static void drop(void *sync) {
    dropped += (int)*inside(sync);
}

static void test_new(void) {
    void *sync = axon_sync_new(sizeof(int64_t), 32, drop);
    CHECK((uintptr_t)inside(sync) % 16 == 0);
    *inside(sync) = 7;
    CHECK(dropped == 0);
    axon_rc_release(sync);
    CHECK(dropped == 7);
}

static void *in_turn(void *out) {
    *(uint8_t *)out = axon_sync_in_turn();
    return nullptr;
}

/* Copies are for the one who has the turn, until that is paused. */
static void test_copies(void) {
    void *sync = axon_sync_new(8, 8, nullptr);
    CHECK(axon_sync_in_turn() == 0 && axon_sync_copies() == 0);
    axon_sync_start(sync);
    CHECK(axon_sync_in_turn() == 1 && axon_sync_copies() == 1);
    uint8_t other = 1;
    pthread_t thread;
    REQUIRE(pthread_create(&thread, nullptr, in_turn, &other) == 0);
    pthread_join(thread, nullptr);
    CHECK(other == 0);
    CHECK(axon_sync_pause(1) == 0);
    CHECK(axon_sync_in_turn() == 1 && axon_sync_copies() == 0);
    CHECK(axon_sync_pause(1) == 1);
    CHECK(axon_sync_pause(0) == 1);
    CHECK(axon_sync_copies() == 1);
    axon_sync_end(sync);
    CHECK(axon_sync_in_turn() == 0 && axon_sync_copies() == 0);
    /* A pause from before the turn does not count in it. */
    (void)axon_sync_pause(1);
    axon_sync_start(sync);
    CHECK(axon_sync_copies() == 1);
    axon_sync_end(sync);
    axon_rc_release(sync);
}

/* When the program is left in the middle of a turn, others get theirs. */
static void test_stop(void) {
    void *sync = axon_sync_new(8, 8, nullptr);
    *inside(sync) = 0;
    axon_sync_stop();
    axon_sync_start(sync);
    axon_sync_stop();
    CHECK(axon_sync_in_turn() == 0);
    pthread_t thread;
    REQUIRE(pthread_create(&thread, nullptr, add, sync) == 0);
    pthread_join(thread, nullptr);
    CHECK(*inside(sync) == ROUNDS);
    axon_rc_release(sync);
}

int main(void) {
    RUN(test_turns);
    RUN(test_new);
    RUN(test_copies);
    RUN(test_stop);
    return test_failures != 0;
}
