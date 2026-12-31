/*
 * runtime/axon_c.c - Text and bytes on their way to C functions and back, and functions of Axon that
 * C can call.
 *
 * A text of C ends in a NUL, and one of Axon has a length, may be a part of a longer one, and has
 * no NUL. So a C function gets a copy, which lives until it returns.
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE /* gettid */
#endif

#include "axon_internal.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

const char *axon_c_give(const char *ptr, int64_t len, char *room) {
    size_t n = (size_t)len;
    char *copy = n < AXON_C_TEXT_ROOM ? room : malloc(n + 1);
    if (copy == nullptr) {
        axon_rt_fatal("out of memory");
    }
    if (n > 0) {
        memcpy(copy, ptr, n);
    }
    copy[n] = '\0';
    return copy;
}

void axon_c_take(const char *copy) {
    free((char *)copy);
}

void axon_c_null(const char *type) {
    char text[256];
    (void)snprintf(text, sizeof text, "cannot read at a C pointer that is NULL (%s)", type);
    axon_rt_fatal(text);
}

uint8_t axon_c_text(const void *text, axon_str_t *out) {
    if (text == nullptr) {
        *out = (axon_str_t){0};
        return 0;
    }
    *out = axon_rc_str(text, strlen(text));
    return 1;
}

void axon_c_bytes(const void *at, int64_t len, axon_str_t *out) {
    if (len < 0) {
        axon_rt_fatal("c.bytes cannot take a negative number of bytes");
    }
    if (at == nullptr && len > 0) {
        axon_rt_fatal("c.bytes got a pointer to nothing");
    }
    *out = axon_rc_str(at, (size_t)len);
}

/*
 * Functions for C
 * ---------------
 * C calls a function by its address alone, but one of Axon also has what it captured. So each gets
 * a piece of code of its own, which loads the address of its `held_t` and goes on to `entry`. The
 * code of a page is written once, for all of the data in the pages after it.
 */
typedef struct held_t {
    void *fn;
    void *env;
    void *entry;
    void *unused;
} held_t;

static constexpr size_t C_PAGE = 4096;
static constexpr size_t C_PIECE = 32; /* bytes of code, and the size of a held_t */
static constexpr size_t C_PIECES = C_PAGE / C_PIECE;
static_assert(sizeof(held_t) == C_PIECE);

/* What C has. This also shows the leak checker where the environments are. */
typedef struct given_t {
    struct given_t *next;
    void *env;
    held_t *held;
    void *code;
} given_t;

static constexpr size_t C_BUCKETS = 1024;
static given_t *g_given[C_BUCKETS];
static pthread_mutex_t g_given_mu = PTHREAD_MUTEX_INITIALIZER;
static uint8_t *g_code = nullptr; /* the page at hand, and the data after it */
static size_t g_code_used = C_PIECES;

static bool has_same_values(const char *a, const char *b, int64_t skip) {
    if (a == b || a == nullptr || b == nullptr) {
        return a == b;
    }
    int64_t size = 0;
    int64_t other = 0;
    memcpy(&size, a + skip, sizeof size);
    memcpy(&other, b + skip, sizeof other);
    return size == other && memcmp(a + skip, b + skip, (size_t)(size - skip)) == 0;
}

static size_t bucket_of(const void *fn, const char *env, int64_t skip) {
    uint64_t hash = (uint64_t)(uintptr_t)fn * 0x9e3779b97f4a7c15u;
    int64_t size = 0;
    if (env != nullptr) {
        memcpy(&size, env + skip, sizeof size);
    }
    for (int64_t at = skip; at + 8 <= size; at += 8) {
        uint64_t word = 0;
        memcpy(&word, env + at, sizeof word);
        hash = (hash ^ word ^ (hash >> 29)) * 0x9e3779b97f4a7c15u;
    }
    return (size_t)(hash >> 32) % C_BUCKETS;
}

static void new_page(void) {
#ifdef __x86_64__
    uint8_t *page = mmap(nullptr, 2 * C_PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS,
                         -1, 0);
    if (page == MAP_FAILED) {
        axon_rt_fatal("out of memory");
    }
    /* endbr64; lea r10, [rip + a page less these 11 bytes]; jmp [r10 + 16] */
    static const uint8_t code[] = {0xf3, 0x0f, 0x1e, 0xfa, 0x4c, 0x8d, 0x15, 0xf5,
                                   0x0f, 0x00, 0x00, 0x41, 0xff, 0x62, 0x10};
    static_assert(offsetof(held_t, entry) == 0x10 && C_PAGE - 11 == 0xff5);
    memset(page, 0xcc, C_PAGE);
    for (size_t i = 0; i < C_PIECES; i++) {
        memcpy(page + i * C_PIECE, code, sizeof code);
    }
    if (mprotect(page, C_PAGE, PROT_READ | PROT_EXEC) != 0) {
        axon_rt_fatal("this system does not let a program make functions for C");
    }
    g_code = page;
    g_code_used = 0;
#else
    axon_rt_fatal("C can call functions of Axon only on x86-64 so far");
#endif
}

void *axon_c_fn(void *entry, void *fn, void *env, int64_t skip) {
    size_t bucket = bucket_of(fn, env, skip);
    pthread_mutex_lock(&g_given_mu);
    for (const given_t *one = g_given[bucket]; one != nullptr; one = one->next) {
        if (one->held->fn == fn && has_same_values(one->env, env, skip)) {
            void *code = one->code;
            pthread_mutex_unlock(&g_given_mu);
            return code;
        }
    }
    given_t *made = malloc(sizeof *made);
    if (made == nullptr) {
        axon_rt_fatal("out of memory");
    }
    if (g_code_used == C_PIECES) {
        new_page();
    }
    uint8_t *code = g_code + g_code_used++ * C_PIECE;
    held_t *held = (held_t *)(void *)(code + C_PAGE);
    *held = (held_t){.fn = fn, .env = env, .entry = entry};
    if (env != nullptr) {
        axon_rc_retain(env);
    }
    *made = (given_t){.next = g_given[bucket], .env = env, .held = held, .code = code};
    g_given[bucket] = made;
    pthread_mutex_unlock(&g_given_mu);
    return code;
}

void axon_c_enter(void) {
    static thread_local bool is_known = false;
    if (is_known) {
        return;
    }
    if (!axon_task_is_worker() && gettid() != getpid()) {
        axon_rt_fatal("C called a function of Axon in a thread of its own, which cannot work yet");
    }
    is_known = true;
}
