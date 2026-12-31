/*
 * types/syncop.h - The `runtime.sync_<name>(...)` calls that std/sync is made of.
 *
 * A sync value `sync(T)` keeps a T for several tasks. Only one at a time can get to it, from
 * `sync_start` to `sync_end`:
 *
 *   sync_from(value)       a new sync value with a copy of `value` inside
 *   sync_start(s)          waits until nobody else has a turn, and gives what is inside
 *   sync_set(s, value)     puts `value` inside, and gives what is inside then
 *   sync_end(s, value)     ends the turn and gives `value`, which may also be unit
 *
 * Nothing outside has a list or map that is inside. `sync_end` and `sync_set` copy those that
 * others have too, and ir/tasks/sync.c has those copied that a function puts in or takes out
 * in between.
 */

#ifndef AXON_TYPES_SYNCOP_H
#define AXON_TYPES_SYNCOP_H

#include <stdint.h>

#include "base/str.h"

typedef enum : uint8_t {
    SYNC_FROM,
    SYNC_START,
    SYNC_SET,
    SYNC_END,
    SYNC_OP_COUNT,
} sync_op_t;

/* The operation `runtime.<name>`, or SYNC_OP_COUNT. */
static inline sync_op_t sync_op_find(str_t name) {
    static const char *const names[] = {
        [SYNC_FROM] = "sync_from",
        [SYNC_START] = "sync_start",
        [SYNC_SET] = "sync_set",
        [SYNC_END] = "sync_end",
    };
    uint8_t op = 0;
    while (op < SYNC_OP_COUNT && !str_eq_cstr(name, names[op])) {
        op++;
    }
    return (sync_op_t)op;
}

static inline uint32_t sync_op_nargs(sync_op_t op) {
    return op == SYNC_SET || op == SYNC_END ? 2 : 1;
}

#endif
