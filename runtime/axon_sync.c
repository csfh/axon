/*
 * runtime/axon_sync.c - Turns with a sync value (std/sync).
 *
 * A sync value is an RC payload that starts with an `axon_sync_t`, with what it has inside at
 * AXON_SYNC_VALUE_AT. Generated code reads and writes that only in a turn of its thread.
 *
 * In a turn a thread cannot take another one, or start or wait for tasks: all of these can
 * wait for a thread that itself waits for this turn to end. So a turn always ends.
 */

#include "axon_internal.h"

#include <pthread.h>

typedef struct axon_sync_t {
    pthread_mutex_t turn;
} axon_sync_t;

static_assert(sizeof(axon_sync_t) <= AXON_SYNC_VALUE_AT && AXON_SYNC_VALUE_AT % 16 == 0,
              "axon_sync_t ABI layout changed; update AXON_SYNC_VALUE_AT");

/* What this thread has its turn with, or null. */
static thread_local axon_sync_t *tls_turn = nullptr;

/* True in a call that puts nothing into it or out of it. */
static thread_local bool tls_paused = false;

void *axon_sync_new(uint64_t size, uint64_t align, void (*drop_fn)(void *payload)) {
    axon_sync_t *sync = axon_rc_alloc(AXON_SYNC_VALUE_AT + size, align < 16 ? 16 : align, drop_fn);
    if (pthread_mutex_init(&sync->turn, nullptr) != 0) {
        axon_rt_fatal("failed to initialize a sync value");
    }
    return sync;
}

void axon_sync_start(void *sync) {
    axon_sync_t *s = sync;
    if (tls_turn != nullptr) {
        axon_rt_fatal("a function that 'use' or 'change' runs cannot use a sync value");
    }
    pthread_mutex_lock(&s->turn);
    tls_turn = s;
    tls_paused = false;
}

void axon_sync_end(void *sync) {
    axon_sync_t *s = sync;
    tls_turn = nullptr;
    pthread_mutex_unlock(&s->turn);
}

uint8_t axon_sync_in_turn(void) {
    return tls_turn != nullptr;
}

uint8_t axon_sync_copies(void) {
    return tls_turn != nullptr && !tls_paused;
}

uint8_t axon_sync_pause(uint8_t paused) {
    bool before = tls_paused;
    tls_paused = paused != 0;
    return before;
}

void axon_sync_stop(void) {
    if (tls_turn != nullptr) {
        axon_sync_end(tls_turn);
    }
}
