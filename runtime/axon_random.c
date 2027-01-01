/*
 * runtime/axon_random.c - Random numbers for `std/random`.
 *
 * A generator is SplitMix64: a counter that goes up by a fixed odd number, and a mix of its bits
 * as what comes out. So tasks may share one with no lock. Each thread has a generator of its own
 * for programs that make none, and what nobody may guess comes from the system instead.
 */

#define _GNU_SOURCE
#include "axon_internal.h"

#include <errno.h>
#include <stdatomic.h>
#include <string.h>
#include <sys/random.h>

static constexpr uint64_t STEP = 0x9E3779B97F4A7C15;

/* To an Axon program one that it made is a `str` of these bytes, so it is counted and freed like
 * any other. */
typedef struct generator_t {
    const struct generator_t *self; /* tells it from other strings */
    _Atomic(uint64_t) counter;
} generator_t;

void axon_random_fill(void *to, size_t len) {
    uint8_t *at = to;
    while (len > 0) {
        ssize_t n = getrandom(at, len, 0);
        if (n < 0 && errno != EINTR) {
            axon_rt_fatal("the system gives no random numbers");
        }
        if (n > 0) {
            at += n;
            len -= (size_t)n;
        }
    }
}

static uint64_t mix(uint64_t x) {
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EB;
    return x ^ (x >> 31);
}

/* 64 random bits of the generator the program passed, where an empty text is the thread's own. */
static uint64_t next(const char *ptr, int64_t len) {
    if (len == 0) {
        static _Thread_local bool started;
        static _Thread_local uint64_t counter;
        if (!started) {
            axon_random_fill(&counter, sizeof counter);
            started = true;
        }
        return mix(counter += STEP);
    }
    generator_t *g = (generator_t *)(uintptr_t)ptr;
    if (len != sizeof *g || g->self != g) {
        axon_rt_fatal("not a random generator");
    }
#ifdef __GLIBC__
    if (__libc_single_threaded) {
        uint64_t counter = atomic_load_explicit(&g->counter, memory_order_relaxed) + STEP;
        atomic_store_explicit(&g->counter, counter, memory_order_relaxed);
        return mix(counter);
    }
#endif
    return mix(atomic_fetch_add_explicit(&g->counter, STEP, memory_order_relaxed) + STEP);
}

void axon_random_from(int64_t seed, axon_str_t *out) {
    generator_t *g = axon_rc_alloc(sizeof *g, alignof(generator_t), nullptr);
    g->self = g;
    atomic_init(&g->counter, (uint64_t)seed);
    *out = (axon_str_t){.ptr = (const char *)g, .len = sizeof *g, .owner = g};
}

/*
 * A number from `low` to `high`, all equally likely. After Lemire, "Fast random integer generation
 * in an interval": the high half of a product with the number of choices, and another try for the
 * few low halves that would make some of them more likely.
 */
int64_t axon_random_int(const char *ptr, int64_t len, int64_t low, int64_t high) {
    uint64_t choices = (uint64_t)high - (uint64_t)low + 1;
    if (choices == 0) {
        return (int64_t)next(ptr, len); /* any i64 */
    }
    axon_u128_t product = (axon_u128_t)next(ptr, len) * choices;
    if ((uint64_t)product < choices) {
        uint64_t uneven = -choices % choices;
        while ((uint64_t)product < uneven) {
            product = (axon_u128_t)next(ptr, len) * choices;
        }
    }
    return (int64_t)((uint64_t)low + (uint64_t)(product >> 64));
}

/* `len` letters and digits that nobody can guess. */
void axon_random_token(int64_t len, axon_str_t *out) {
    static const char LETTERS[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
    static constexpr uint8_t NLETTERS = sizeof LETTERS - 1;
    char *text = axon_rc_alloc((size_t)len, 1, nullptr);
    for (int64_t at = 0; at < len;) {
        uint8_t bytes[256];
        size_t left = (size_t)(len - at);
        size_t n = left + left / 16 + 2; /* a few are dropped */
        n = n < sizeof bytes ? n : sizeof bytes;
        axon_random_fill(bytes, n);
        for (size_t i = 0; i < n && at < len; i++) {
            if (bytes[i] < 256 / NLETTERS * NLETTERS) { /* or some letters were more likely */
                text[at++] = LETTERS[bytes[i] % NLETTERS];
            }
        }
    }
    *out = (axon_str_t){.ptr = text, .len = len, .owner = text};
}

/* A UUID of version 4: 122 random bits, and 6 that say so. */
void axon_random_uuid(axon_str_t *out) {
    static const char HEX[] = "0123456789abcdef";
    uint8_t bytes[16];
    axon_random_fill(bytes, sizeof bytes);
    bytes[6] = (bytes[6] & 0x0F) | 0x40;
    bytes[8] = (bytes[8] & 0x3F) | 0x80;
    char text[36];
    size_t at = 0;
    for (size_t i = 0; i < sizeof bytes; i++) {
        if (i == 4 || i == 6 || i == 8 || i == 10) {
            text[at++] = '-';
        }
        text[at++] = HEX[bytes[i] >> 4];
        text[at++] = HEX[bytes[i] & 15];
    }
    *out = axon_rc_str(text, sizeof text);
}
