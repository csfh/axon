/*
 * runtime/axon_internal.h - Private helpers shared across runtime modules.
 */

#ifndef AXON_RUNTIME_INTERNAL_H
#define AXON_RUNTIME_INTERNAL_H

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#ifdef __GLIBC__
#include <sys/single_threaded.h>
#endif

#include "axon_rt.h"

[[noreturn]] void axon_rt_fatal(const char *msg);
[[noreturn]] void axon_rt_mem_exceeded(size_t used, size_t requested, size_t limit);
size_t axon_normalize_align(uint64_t align);
uintptr_t axon_align_up(uintptr_t val, size_t align);
size_t axon_mul_size(size_t a, size_t b);

void axon_rt_mem_reserve(size_t bytes);
/* Returns false where axon_rt_mem_reserve() ends the program. */
bool axon_rt_mem_try_reserve(size_t bytes);
void axon_rt_mem_release(size_t bytes);
void axon_rt_mem_resize(size_t old_bytes, size_t new_bytes);
/* What a list has in front of its elements. */
static constexpr size_t AXON_LIST_HEADER = 16;

/* Memory of which the caller keeps the size; null when there is none. */
void *axon_heap_alloc(size_t size);
void axon_heap_free(void *at, size_t size);
void *axon_heap_resize(void *at, size_t old_size, size_t size);
/* A thread that ends leaves its free memory to the others. */
void axon_heap_leave(void);

void *axon_rc_resize(void *payload, size_t size);
/* A block for a string of `used` bytes that is likely to grow, with room for `room`. */
char *axon_rc_alloc_growing(size_t used, size_t room);
/*
 * Lets the string of `len` bytes at `payload`, the start of its block, grow to `total`. Returns
 * where it is then, with one count for the longer string, or nullptr if it has to be copied. If
 * this `takes` the count of the shorter one and there is no other, the block may move.
 */
char *axon_rc_grow(void *payload, size_t len, size_t total, bool takes);

/* Says that threads of tasks are about to start, or that all of them have ended. */
void axon_rt_share(bool on);
/* Lets threads count memory in slabs of their own, or no longer. A thread that
 * ends calls this too, to give back what it has not used. */
void axon_rt_mem_share(bool on);

/*
 * Numbers as text (runtime/axon_num.c). `axon_num_i64`, `_ui64` and `_float` write up to
 * AXON_NUM_ROOM characters to `to`, without a NUL, and return the length.
 * - `axon_num_digits` tells how many digits `val` has, and `axon_num_put` writes just these `n`.
 * - `axon_num_float` writes the shortest text that is read as the same f64, or f32 with `is_f32`,
 *   but whole numbers in full up to 17 digits, or 9. Larger ones, and those below 0.0001, have an
 *   exponent, as printf("%g") writes it. NaN never has a sign.
 * - `axon_num_shortest` finds just the digits, for a `val` above 0 and not infinite, without zeros at
 *   the end, and the power of ten of the first.
 * - `axon_num_read` gives the double nearest to `digits * 10^power`, or false if it cannot.
 */
static constexpr size_t AXON_NUM_ROOM = 32;
size_t axon_num_digits(uint64_t val);
void axon_num_put(char *to, uint64_t val, size_t n);
size_t axon_num_i64(char *to, int64_t val);
size_t axon_num_ui64(char *to, uint64_t val);
size_t axon_num_float(char *to, double val, bool is_f32);
void axon_num_shortest(double val, bool is_f32, uint64_t *digits, int *power);
bool axon_num_read(uint64_t digits, int power, double *out);

/* Where in `ptr[i..len)` the next `"` or `\` is, or `len`. */
int64_t axon_find_escape(const char *ptr, int64_t i, int64_t len);

__extension__ typedef unsigned __int128 axon_u128_t;

/* Most texts are short, and copied by two parts that may overlap. */
static inline void axon_copy_text(char *to, const char *from, size_t n) {
    if (n > 32) {
        memcpy(to, from, n);
    } else if (n > 16) {
        axon_u128_t head;
        axon_u128_t tail;
        memcpy(&head, from, sizeof head);
        memcpy(&tail, from + n - sizeof tail, sizeof tail);
        memcpy(to, &head, sizeof head);
        memcpy(to + n - sizeof tail, &tail, sizeof tail);
    } else if (n >= 8) {
        uint64_t head;
        uint64_t tail;
        memcpy(&head, from, sizeof head);
        memcpy(&tail, from + n - sizeof tail, sizeof tail);
        memcpy(to, &head, sizeof head);
        memcpy(to + n - sizeof tail, &tail, sizeof tail);
    } else if (n >= 4) {
        uint32_t head;
        uint32_t tail;
        memcpy(&head, from, sizeof head);
        memcpy(&tail, from + n - sizeof tail, sizeof tail);
        memcpy(to, &head, sizeof head);
        memcpy(to + n - sizeof tail, &tail, sizeof tail);
    } else if (n > 0) {
        char middle = from[n / 2];
        char last = from[n - 1];
        to[0] = from[0];
        to[n / 2] = middle;
        to[n - 1] = last;
    }
}

/* Room for `extra` more bytes at the end of `sb`, which the caller fills and counts. */
void axon_strbuf_grow(axon_strbuf_t *sb, size_t extra);
static inline char *axon_strbuf_room(axon_strbuf_t *sb, size_t extra) {
    if (extra > sb->cap - sb->len) {
        axon_strbuf_grow(sb, extra);
    }
    return sb->data + sb->len;
}

/* A counted copy of a string. Here, so that it is written to where it goes: the processor waits
 * when what was just written in parts is read as a whole to be copied. */
static inline axon_str_t axon_rc_str(const char *ptr, size_t len) {
    if (len == 0) {
        return (axon_str_t){0};
    }
    char *copy = axon_rc_alloc(len, 1, nullptr);
    memcpy(copy, ptr, len);
    return (axon_str_t){.ptr = copy, .len = (int64_t)len, .owner = copy};
}

/* For calls into the system (runtime/axon_sys.c): the text of an errno as an error (always returns
 * 0), and a C string from malloc(), or null with errno when there is a NUL in it. */
uint8_t axon_fail_errno(int err, axon_str_t *out);

/* Random bytes from the system, for secrets. */
void axon_random_fill(void *to, size_t len);

/* Writes 2 hex digits for each byte. */
void axon_hex_put(char *to, const uint8_t *from, size_t len);

/* Writes base64, at most 4 characters for each 3 bytes that are started, and returns how many. */
size_t axon_base64_put(char *to, const uint8_t *from, size_t len, bool url, bool pad);
size_t axon_base64_read(uint8_t *to, const char *from, size_t len, size_t *bad);
char *axon_c_string(const char *ptr, int64_t len);

/* Lets the threads of tasks use the files of all others. Returns false if it is too late,
 * because they have started without that. */
bool axon_task_share_files(void);

/* Whether this thread runs tasks. */
bool axon_task_is_worker(void);

/* Gives as many of the next tasks that this thread starts as it returns each a thread of its
 * own, for tasks that run as long as the program. There are always some. */
int64_t axon_task_own_threads(void);

/* Lets this thread run the next task that it starts itself, before it goes on. No join block
 * waits for that one, and if it fails, the program says so at its end. */
void axon_task_run_next(void);

/* Where this task's output goes: stdout, or what axon_io_hold() opened. The other
 * sets that, null for stdout, and returns what it was. */
typedef struct axon_held_t axon_held_t;
FILE *axon_out(void);
axon_held_t *axon_out_switch(axon_held_t *held);

/* What this task has open with axon_io_hold(), or NULL. */
extern _Thread_local axon_held_t *axon_held;

/*
 * Printing takes axon_out_lock() first, which locks stdout if the process has more threads than
 * this one, and gives what axon_out_unlock() needs.
 *
 * In between, axon_out_room() is room for `n` bytes right in the buffer of stdout, which
 * axon_out_add() then counts, or NULL if it takes the long way: axon_out() and fwrite(). C
 * functions that print use the same buffer and lock, so all stays in order.
 */
static inline bool axon_out_lock(void) {
#ifdef __GLIBC__
    if (__libc_single_threaded) {
        return false;
    }
#endif
    axon_print_lock();
    return true;
}
static inline void axon_out_unlock(bool locked) {
    if (locked) {
        axon_print_unlock();
    }
}
static inline char *axon_out_room(size_t n) {
#if defined(__GLIBC__) && !defined(__SANITIZE_THREAD__) /* which does not know that lock */
    if (axon_held == nullptr && (size_t)(stdout->_IO_write_end - stdout->_IO_write_ptr) >= n) {
        return stdout->_IO_write_ptr;
    }
#endif
    (void)n;
    return nullptr;
}
static inline void axon_out_add(size_t n) {
#ifdef __GLIBC__
    stdout->_IO_write_ptr += n;
#endif
    (void)n;
}

/* The length of `path` without slashes at its end, or 0 if axon_fs_remove_all() has to
 * refuse it: it is empty, the root, or ends in `.` or `..`, which cannot be removed
 * after they have been emptied. Only looks at the text. */
size_t axon_fs_removable(const char *path);

/* Pure parsing/clamping helpers exposed for unit testing. */
bool axon_rt_parse_meminfo_total(const char *text, uint64_t *out_bytes);
bool axon_rt_parse_cgroup_max(const char *text, bool *out_unlimited, uint64_t *out_bytes);
bool axon_rt_parse_cgroup_v2_path(const char *text, char *out_path, size_t out_cap);
size_t axon_rt_clamp_default_mem_limit(uint64_t avail_bytes);

/* Can be read (poll) while a stop is requested, or -1. Who waits asks for it first, and then
 * whether a stop is requested already. */
int axon_rt_stop_fd(void);

/* Invokes the thread-local stop hook if shutdown has been requested. */
void axon_rt_check_stop(void);

/* Per-worker alternate signal stack and TLS stack-bounds registration. */
void *axon_rt_worker_stack_guard_init(void);
void axon_rt_worker_stack_guard_destroy(void *alt_mem);

#endif
