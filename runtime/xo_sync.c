/*
 * runtime/xo_sync.c - Turns with a sync value (std/sync).
 *
 * A sync value is an RC payload that starts with an `xo_sync_t`, with what it has inside at
 * XO_SYNC_VALUE_AT. Generated code reads and writes that only in a turn of its thread.
 *
 * In a turn a thread cannot take another one, or start or wait for tasks: all of these can
 * wait for a thread that itself waits for this turn to end. So a turn always ends.
 */

#include "xo_internal.h"

#include <pthread.h>

typedef struct xo_sync_t {
    pthread_mutex_t turn;
} xo_sync_t;

static_assert(sizeof(xo_sync_t) <= XO_SYNC_VALUE_AT && XO_SYNC_VALUE_AT % 16 == 0,
              "xo_sync_t ABI layout changed; update XO_SYNC_VALUE_AT");

/* What this thread has its turn with, or null. */
static thread_local xo_sync_t *tls_turn = nullptr;

/* True in a call that puts nothing into it or out of it. */
static thread_local bool tls_paused = false;

void *xo_sync_new(uint64_t size, uint64_t align, void (*drop_fn)(void *payload)) {
    xo_sync_t *sync = xo_rc_alloc(XO_SYNC_VALUE_AT + size, align < 16 ? 16 : align, drop_fn);
    if (pthread_mutex_init(&sync->turn, nullptr) != 0) {
        xo_rt_fatal("failed to initialize a sync value");
    }
    return sync;
}

void xo_sync_start(void *sync) {
    xo_sync_t *s = sync;
    if (tls_turn != nullptr) {
        xo_rt_fatal("a function that 'use' or 'change' runs cannot use a sync value");
    }
    pthread_mutex_lock(&s->turn);
    tls_turn = s;
    tls_paused = false;
}

void xo_sync_end(void *sync) {
    xo_sync_t *s = sync;
    tls_turn = nullptr;
    pthread_mutex_unlock(&s->turn);
}

uint8_t xo_sync_in_turn(void) {
    return tls_turn != nullptr;
}

uint8_t xo_sync_copies(void) {
    return tls_turn != nullptr && !tls_paused;
}

uint8_t xo_sync_pause(uint8_t paused) {
    bool before = tls_paused;
    tls_paused = paused != 0;
    return before;
}

void xo_sync_stop(void) {
    if (tls_turn != nullptr) {
        xo_sync_end(tls_turn);
    }
}
