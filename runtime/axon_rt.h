/*
 * runtime/axon_rt.h - Standalone C23 runtime support for Axon (zero LLVM dependency).
 *
 * Overview
 * --------
 * Holds the value-formatting helpers shared between `xo run` (in-process ORC
 * LLJIT) and AOT executables produced by `xo build`, so both modes print
 * identical output for every scalar and shape type:
 *   - signed integers:   decimal (PRId64)
 *   - unsigned integers: decimal (PRIu64)
 *   - f32, f64:          the fewest digits that are read as the same float again
 *   - bool:              `|` for true (low bit 1), `_` for false (low bit 0)
 *   - str:               raw UTF-8 bytes (`axon_print_bytes`); double-quoted with
 *                        `\"` and `\\` escaped inside shapes and lists
 *                        (`axon_strbuf_str_quoted`). Represented in IR/LLVM as
 *                        `{ ptr, i64 len, ptr owner }` where `owner` is NULL
 *                        for static literals and region strings, or the RC
 *                        payload pointer (= `ptr`, no extra object or drop_fn)
 *                        for RC strings.
 *   - lists:             `[e1, e2, e3]` (or `[]` if empty). Heap header
 *                        `axon_list_t` holds `{ data, len, cap, owner, region }`.
 *   - shapes:            `name{ f1: v1, f2: v2 }` (or `name{}` if empty)
 *
 * The `axon_write_*` helpers emit without a trailing newline, and the `axon_print_*`
 * ones append one. A value that is made of others is written to an `axon_strbuf_t`
 * first, and printed from there.
 */

#ifndef AXON_RUNTIME_AXON_RT_H
#define AXON_RUNTIME_AXON_RT_H

#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* Stdout helpers without trailing newline. */
void axon_write_bytes(const char *ptr, int64_t len);
void axon_write_bytes_lit(const char *ptr, int64_t len);
void axon_write_locator_lit(const char *ptr, int64_t len);
void axon_write_duration(int64_t ns);
void axon_write_nl(void);

/* Stdout helpers with trailing newline linked into AOT executables. */
void axon_print_lock(void);
void axon_print_unlock(void);
void axon_print_i64(int64_t val);
void axon_print_ui64(uint64_t val);
void axon_print_f32(float val);
void axon_print_f64(double val);
void axon_print_bool(uint8_t val);
void axon_print_bytes(const char *ptr, int64_t len);
void axon_print_bytes_lit(const char *ptr, int64_t len);
void axon_print_locator_lit(const char *ptr, int64_t len);
void axon_print_duration(int64_t ns);

/* Fat string slice ABI matching LLVM `{ ptr, i64 len, ptr owner }`. */
typedef struct axon_str_t {
    const char *ptr;
    int64_t len;
    void *owner;
} axon_str_t;

static_assert(sizeof(axon_str_t) == 3 * sizeof(void *),
              "axon_str_t ABI layout changed; update llvmgen str type");

/* Byte-wise equality and ordering for `{ ptr, i64 }` string slices (no NUL requirement). */
bool axon_str_eq(const char *a, int64_t alen, const char *b, int64_t blen);
int32_t axon_str_cmp(const char *a, int64_t alen, const char *b, int64_t blen);
int32_t axon_str_slice_check(const char *ptr, int64_t len, int64_t start, int64_t end);
bool axon_str_parse_int(const char *ptr, int64_t len, int64_t *out);
bool axon_str_parse_float(const char *ptr, int64_t len, double *out);

/*
 * Per-scope bump arena (`axon_region_t`).
 *
 * ABI contract
 * ------------
 * The header is caller-owned storage (LLVM stack-allocates it in the function
 * entry block as an opaque byte array of `AXON_REGION_ABI_SIZE` bytes aligned to
 * `alignof(max_align_t)`), so a region header needs no heap allocation and has
 * a stable address.
 *
 *   offset  field       description
 *   0       head        linked list head of heap-allocated chunks (NULL if none)
 *   8       cur         current bump pointer inside the active chunk (or NULL)
 *   16      end         one-past-end pointer of the active chunk (or NULL)
 *   24      next_size   size (including header) of the next default chunk
 *
 * Chunk strategy
 * --------------
 * - First default chunk is 4 KiB including its `axon_region_chunk_t` header.
 * - Subsequent default chunks double geometrically up to 1 MiB.
 * - An allocation that does not fit in a fresh default chunk receives a
 *   dedicated chunk inserted behind `head` so bumping continues inside the
 *   current chunk (or as `head` with `cur == end == NULL` if no default chunk
 *   exists yet).
 *
 * Edge cases
 * ----------
 * - `align` must be a power of two (`0` is treated as `1`). Supports 1, 8, 16,
 *   32, and larger powers of two.
 * - Zero-size allocations (`size == 0`) return NULL without allocating a chunk.
 * - Out of memory, integer overflow, or invalid alignment prints a short
 *   message to stderr and aborts with exit status 1.
 * - `axon_region_destroy` frees every chunk and zeroes the header; it is safe on
 *   an initialized region that never allocated. Re-use requires `axon_region_init`.
 * - Nested regions are independent; each owns its own chunks.
 */
typedef struct axon_region_chunk_t axon_region_chunk_t;

/* Inline stack buffer size inside each axon_region_t (avoids malloc for small regions). */
static constexpr size_t AXON_REGION_INLINE_CAP = 256;

typedef struct axon_region_t {
    axon_region_chunk_t *head;
    uint8_t *cur;
    uint8_t *end;
    size_t next_size;
    alignas(max_align_t) uint8_t inline_buf[AXON_REGION_INLINE_CAP];
} axon_region_t;

static_assert(offsetof(axon_region_t, head) == 0 &&
                  offsetof(axon_region_t, cur) == sizeof(void *) &&
                  offsetof(axon_region_t, end) == 2 * sizeof(void *) &&
                  offsetof(axon_region_t, next_size) == 3 * sizeof(void *) &&
                  sizeof(axon_region_t) >= 4 * sizeof(void *) + AXON_REGION_INLINE_CAP,
              "axon_region_t ABI layout changed; update llvmgen region type");

void axon_region_init(axon_region_t *r);
void *axon_region_alloc(axon_region_t *r, uint64_t size, uint64_t align);
void axon_region_destroy(axon_region_t *r);

/*
 * Refcount fallback heap for values that escape their creating region.
 *
 * A header (`count`, `drop_fn`, `raw_alloc`) sits immediately before the
 * returned payload pointer so over-aligned payloads can still be freed cleanly.
 * - `count` starts at 1.
 * - `axon_rc_retain` and `axon_rc_release` are no-ops on NULL.
 * - When `axon_rc_release` decrements `count` to 0, it calls `drop_fn(payload)`
 *   (if non-NULL) and then frees the underlying block.
 * - Refcount overflow, double-release, invalid alignment, or out of memory
 *   prints a short message to stderr and aborts with exit status 1.
 */
typedef struct axon_rc_header_t {
    _Atomic(size_t) count;
    void (*drop_fn)(void *payload);
    void *raw_alloc;
    size_t alloc_size;
} axon_rc_header_t;

static_assert(offsetof(axon_rc_header_t, count) == 0 &&
                  sizeof(axon_rc_header_t) == 4 * sizeof(void *),
              "axon_rc_header_t ABI layout changed; update llvmgen inline_rc");
void *axon_rc_alloc(uint64_t size, uint64_t align, void (*drop_fn)(void *payload));
void axon_rc_retain(void *payload);
void axon_rc_retain_many(void *payload, size_t n);
void axon_rc_release(void *payload);
/*
 * How compiled code updates counts in place. It calls these two when the count was 0 or
 * the most there can be before a retain, and 0 or 1 before a release.
 */
enum {
    AXON_RC_PLAIN = 0,  /* no other thread runs Axon code */
    AXON_RC_ATOMIC = 1, /* threads of tasks do */
    AXON_RC_STATS = 2,  /* not in place: the two functions above count the updates */
};
extern uint8_t axon_rt_rc_mode;
[[noreturn]] void axon_rc_bad_retain(size_t prev);
void axon_rc_release_last(void *payload, size_t prev);

/*
 * Heap list header (`axon_list_t`).
 *
 * A list value is a pointer to `axon_list_t`. Element storage (`data`) is
 * allocated separately so growth can replace it without invalidating list
 * aliases.
 *   - `owner`:  NULL for region lists; `self` (the RC payload pointer) for RC
 *               lists. Retain/release operate on `owner`.
 *   - `region`: owning `axon_region_t *` for region lists (still alive whenever
 *               the list grows by region placement); NULL for RC lists.
 *
 * Region list growth allocates the new buffer from `list->region` and leaves
 * the old buffer to be freed with the region. RC list growth uses `realloc`
 * (or aligned alloc/copy/free for alignments > `alignof(max_align_t)`).
 */
typedef struct axon_list_t {
    void *data;
    int64_t len;
    int64_t cap;
    void *owner;
    axon_region_t *region;
} axon_list_t;

static_assert(sizeof(axon_list_t) == 5 * sizeof(void *),
              "axon_list_t ABI layout changed; update llvmgen list type");

axon_list_t *axon_list_new_region(axon_region_t *r, int64_t cap, uint64_t elem_size,
                                  uint64_t elem_align);
axon_list_t *axon_list_new_rc(int64_t cap, uint64_t elem_size, uint64_t elem_align,
                              void (*drop_fn)(void *payload));
void axon_list_reserve(axon_list_t *list, int64_t need, uint64_t elem_size, uint64_t elem_align);
/*
 * While a value is copied for a task (runtime/axon_copy.c). `from` and `to` are lists, maps or
 * what a function captured, and `owner` has the count of `from`.
 * - `axon_copy_is_shared` returns 1 if others may have what `owner` counts.
 * - `axon_copy_find` returns the copy that there already is, with one more count, or null.
 * - `axon_copy_note` keeps that `to` is the copy of `from`. It comes before what is within `from`
 *   is copied.
 * - `axon_copy_release` gives up one count of `owner` at the end. If it was given up right away, the
 *   next place in the value that has the same would look like the only one.
 * - `axon_copy_end` forgets all.
 */
uint8_t axon_copy_is_shared(const void *owner);
void *axon_copy_find(const void *from, const void *owner);
void axon_copy_note(const void *from, const void *owner, void *to);
void axon_copy_release(void *owner);
void axon_copy_end(void);

/*
 * Sync values (runtime/axon_sync.c). What one has inside is at AXON_SYNC_VALUE_AT.
 * - `axon_sync_new` returns one with room for `size` bytes inside, as an RC payload.
 * - `axon_sync_start` waits until no other thread has a turn with it, and `axon_sync_end` ends that
 *   of this thread.
 * - `axon_sync_in_turn` returns 1 if this thread has a turn with any.
 * - `axon_sync_copies` returns 1 if functions have to copy what they put somewhere: in a turn, if
 *   that is not paused. `axon_sync_pause` says if it is, and returns what was said before.
 * - `axon_sync_stop` ends a turn that this thread has, when it leaves the program in the middle.
 */
#define AXON_SYNC_VALUE_AT 48
void *axon_sync_new(uint64_t size, uint64_t align, void (*drop_fn)(void *payload));
void axon_sync_start(void *sync);
void axon_sync_end(void *sync);
uint8_t axon_sync_in_turn(void);
uint8_t axon_sync_copies(void);
uint8_t axon_sync_pause(uint8_t paused);
void axon_sync_stop(void);

/* A new list with the bytes of the elements of `from`, or null for null. */
axon_list_t *axon_list_copy(const axon_list_t *from, uint64_t elem_size, uint64_t elem_align,
                            void (*drop_fn)(void *payload));
void axon_list_drop_plain(void *payload);
void axon_list_free_data(void *data);
/*
 * Below, equal to, or above 0 when `a` comes before, with, or after `b`: by the
 * first element that differs, and a list before one that goes on after it.
 */
int32_t axon_list_cmp(const axon_list_t *a, const axon_list_t *b, uint64_t elem_size,
                      int32_t (*elem_cmp)(const void *a, const void *b));
/*
 * Puts where the elements of the rows `first` to `last` of `list`, a list of lists, are into
 * a table: those of row `i` at `(*table)[i]`. Returns the length of the shortest of these
 * rows. Returns 0, and the table is not to be used, if there are no such rows or there is no
 * memory for it. `*table` is null at first, and may get another place each time.
 */
uint64_t axon_rows_find(void ***table, const axon_list_t *list, uint64_t first, uint64_t last);
void axon_rows_free(void **table);
/* The types of number that axon_list_sort() takes. */
typedef enum axon_num_t : uint32_t {
    AXON_NUM_I8,
    AXON_NUM_I16,
    AXON_NUM_I32,
    AXON_NUM_I64,
    AXON_NUM_U8,
    AXON_NUM_U16,
    AXON_NUM_U32,
    AXON_NUM_U64,
    AXON_NUM_F32,
    AXON_NUM_F64,
} axon_num_t;

/*
 * Puts the elements of `from`, numbers of the axon_num_t `kind`, into the empty list
 * `to` in the order of `runtime.before`. Equal ones stay in order.
 */
void axon_list_sort(axon_list_t *to, const axon_list_t *from, uint32_t kind);

/*
 * Fills the empty list of i64 `to` with the indexes of `texts`, a list of str, bytes or
 * locators, in the order of these. The indexes of equal ones stay in order.
 */
void axon_text_order(axon_list_t *to, const axon_list_t *texts);

/*
 * Heap map header (`axon_map_t`).
 *
 * Reference-semantic hash map with compact insertion-ordered entries and a
 * power-of-two open-addressed index table (`-1` empty, `-2` tombstone, `>= 0`
 * an entry). Each entry begins with `{ uint64_t hash; uint8_t alive; ... }`.
 *
 * There are fewer entries than buckets, so an index is less than `bucket_cap`. The bits above
 * that, without the sign, are those of the entry's hash: most entries with another key are told
 * by them, and need not be read.
 */
typedef struct axon_map_t {
    void *entries;
    int32_t *buckets;
    int64_t len;
    int64_t used;
    int64_t entry_cap;
    int64_t bucket_cap;
    uint64_t k0; /* the numbers for SipHash, if `seeded` */
    uint64_t k1;
    void *owner;
    axon_region_t *region;
    bool seeded;
} axon_map_t;

static_assert(sizeof(axon_map_t) == 11 * sizeof(void *),
              "axon_map_t ABI layout changed; update llvmgen map type");

/* Hashes the kind of a key and its bytes, in a map that was seeded. */
uint64_t axon_map_siphash24(uint64_t k0, uint64_t k1, uint8_t tag, const void *data,
                            uint64_t len);
/*
 * The same in a map that was not: faster, but anyone can find keys with equal hashes.
 * Compiled code hashes numbers itself, with the same steps and constants.
 */
static constexpr uint64_t AXON_MIX_START = UINT64_C(0xa0761d6478bd642f);
static constexpr uint64_t AXON_MIX_STEP = UINT64_C(0xe7037ed1a0b428db);
static constexpr uint64_t AXON_MIX_END = UINT64_C(0x8ebc6af09c88c6e3);
uint64_t axon_map_mix(uint8_t tag, const void *data, uint64_t len);
axon_map_t *axon_map_new_region(axon_region_t *r, uint64_t entry_size, uint64_t entry_align);
axon_map_t *axon_map_new_rc(uint64_t entry_size, uint64_t entry_align,
                            void (*drop_fn)(void *payload));
void axon_map_rehash(axon_map_t *m, int64_t new_bucket_cap, uint64_t entry_size);
/* For a map with 7 in 10 buckets in use: more buckets, or the same without dead entries. */
void axon_map_make_room(axon_map_t *m, uint64_t entry_size);
void axon_map_grow_entries(axon_map_t *m, uint64_t entry_size, uint64_t entry_align);
void axon_map_free_buffers(axon_map_t *m);
/* A new map with the bytes of the entries of `from`, or null for null. */
axon_map_t *axon_map_copy(const axon_map_t *from, uint64_t entry_size, uint64_t entry_align,
                          void (*drop_fn)(void *payload));
void axon_map_drop_plain(void *payload);
int64_t axon_map_len(const axon_map_t *m);
int64_t axon_map_bucket_index(const axon_map_t *m, uint64_t hash);
/* From here on `m`, which must be empty, hashes with SipHash and these numbers. */
uint8_t axon_map_seed(axon_map_t *m, uint64_t k0, uint64_t k1);
int32_t axon_map_find(const axon_map_t *m, uint64_t hash, uint64_t entry_size,
                      uint64_t key_off, const void *key_ptr,
                      bool (*eq_fn)(const void *a, const void *b));
/*
 * Below, equal to, or above 0 when `a` comes before, with, or after `b`: fewer
 * entries first, then by the least key that is in one only, whose map comes
 * first, or has values that differ.
 */
int32_t axon_map_cmp(const axon_map_t *a, const axon_map_t *b, uint64_t entry_size, uint64_t key_off,
                     uint64_t val_off, uint64_t (*hash_fn)(const axon_map_t *m, const void *key),
                     bool (*eq_fn)(const void *a, const void *b),
                     int32_t (*key_cmp)(const void *a, const void *b),
                     int32_t (*val_cmp)(const void *a, const void *b));
axon_list_t *axon_map_keys(const axon_map_t *m, uint64_t entry_size, uint64_t key_off,
                           uint64_t key_size, uint64_t key_align,
                           void (*elem_retain_fn)(void *p),
                           void (*drop_fn)(void *payload));
axon_list_t *axon_map_values(const axon_map_t *m, uint64_t entry_size, uint64_t val_off,
                             uint64_t val_size, uint64_t val_align,
                             void (*elem_retain_fn)(void *p),
                             void (*drop_fn)(void *payload));
axon_list_t *axon_map_entries(const axon_map_t *m, uint64_t entry_size, uint64_t key_off,
                              uint64_t key_size, uint64_t val_off, uint64_t val_size,
                              uint64_t pair_val_off, uint64_t pair_size, uint64_t pair_align,
                              void (*key_retain_fn)(void *p),
                              void (*val_retain_fn)(void *p),
                              void (*drop_fn)(void *payload));

char *axon_str_cat_region(axon_region_t *r, const char *a, int64_t alen, const char *b, int64_t blen,
                          int64_t *out_len);
char *axon_str_cat_rc(const char *a, int64_t alen, const char *b, int64_t blen, int64_t *out_len);

/* A text that is only read. */
typedef struct axon_text_t {
    const char *ptr;
    int64_t len;
} axon_text_t;

/* The same for `parts[0..n)`, one after the other: in `r`, or with a count if that is nullptr. */
char *axon_str_cat_parts(axon_region_t *r, const axon_text_t *parts, int64_t n, int64_t *out_len);
/*
 * The same for `a`, or the first part, with the owner `owner`, or nullptr if it has none. The
 * rest is written behind it if there is room and nobody else did so, so that a string that grows
 * is not copied each time. If this `takes` the count of `a`, it can also make room.
 */
char *axon_str_append(const char *a, int64_t alen, void *owner, uint8_t takes, const char *b,
                      int64_t blen, int64_t *out_len);
char *axon_str_append_parts(void *owner, uint8_t takes, const axon_text_t *parts, int64_t n,
                            int64_t *out_len);
char *axon_str_case_region(axon_region_t *r, const char *ptr, int64_t len, uint8_t to_upper);
char *axon_str_case_rc(const char *ptr, int64_t len, uint8_t to_upper);
char *axon_str_repeat_region(axon_region_t *r, const char *ptr, int64_t len, int64_t n,
                             int64_t *out_len);
char *axon_str_repeat_rc(const char *ptr, int64_t len, int64_t n, int64_t *out_len);
char *axon_str_join_region(axon_region_t *r, const axon_list_t *parts, const char *sep, int64_t sep_len,
                           int64_t *out_len);
char *axon_str_join_rc(const axon_list_t *parts, const char *sep, int64_t sep_len, int64_t *out_len);

/*
 * Caller-owned growable scratch string builder used by interpolated strings
 * (`str.build`). Shares exact number/bool/quoted-str formatting with
 * `axon_write_*`.
 *
 * `finish_region` copies the finished bytes into `r` (owner = NULL);
 * `finish_rc` copies them into `axon_rc_alloc(len, 1, NULL)` (owner = ptr).
 * Both free the scratch buffer and return NULL with `*out_len = 0` for empty
 * strings. `finish_append` puts them behind `a`, as axon_str_append() does.
 */
typedef struct axon_strbuf_t {
    char *data;
    size_t len;
    size_t cap;
} axon_strbuf_t;

static_assert(sizeof(axon_strbuf_t) == 3 * sizeof(void *),
              "axon_strbuf_t ABI layout changed; update llvmgen strbuf type");

/*
 * One that has room for most texts right behind it, and gets memory only for longer ones. An odd
 * `cap` says that the room is not from the heap. axon_strbuf_open_region() lets the text start in
 * the free part of `r` instead, if that is no smaller, where axon_strbuf_finish_region() then
 * leaves it. Nothing else may allocate in `r` in between.
 */
static constexpr size_t AXON_STRBUF_ROOM = 103;
typedef struct axon_strbuf_room_t {
    axon_strbuf_t sb; /* `data` is `room`, and `cap` its size */
    char room[AXON_STRBUF_ROOM];
} axon_strbuf_room_t;

static_assert(offsetof(axon_strbuf_room_t, room) == sizeof(axon_strbuf_t),
              "axon_strbuf_room_t ABI layout changed; update axon_strbuf.c and llvmgen");

void axon_strbuf_init(axon_strbuf_t *sb);
void axon_strbuf_open_region(axon_strbuf_room_t *sb, axon_region_t *r);
void axon_strbuf_str(axon_strbuf_t *sb, const char *s);
void axon_strbuf_bytes(axon_strbuf_t *sb, const char *ptr, int64_t len);
void axon_strbuf_str_quoted(axon_strbuf_t *sb, const char *ptr, int64_t len);
void axon_strbuf_bytes_lit(axon_strbuf_t *sb, const char *ptr, int64_t len);
void axon_strbuf_locator_lit(axon_strbuf_t *sb, const char *ptr, int64_t len);
void axon_strbuf_duration(axon_strbuf_t *sb, int64_t ns);
void axon_strbuf_i64(axon_strbuf_t *sb, int64_t val);
void axon_strbuf_ui64(axon_strbuf_t *sb, uint64_t val);
void axon_strbuf_f32(axon_strbuf_t *sb, float val);
void axon_strbuf_f64(axon_strbuf_t *sb, double val);
void axon_strbuf_bool(axon_strbuf_t *sb, uint8_t val);
char *axon_strbuf_finish_region(axon_strbuf_t *sb, axon_region_t *r, int64_t *out_len);
char *axon_strbuf_finish_rc(axon_strbuf_t *sb, int64_t *out_len);
char *axon_strbuf_finish_append(const char *a, int64_t alen, void *owner, uint8_t takes,
                                axon_strbuf_t *sb, int64_t *out_len);
void axon_strbuf_eprint_destroy(axon_strbuf_t *sb);
/* Prints the text on a line of its own. */
void axon_strbuf_print_destroy(axon_strbuf_t *sb);
void axon_strbuf_destroy(axon_strbuf_t *sb);

/*
 * Disabled-by-default runtime allocation counters for `xo run -p` and
 * `xo bench`. Guarded by a single static flag in `axon_rt.c` so normal runs
 * pay only one predicted-not-taken branch per runtime allocation op.
 */
typedef struct axon_rt_stats_t {
    uint64_t region_inits;
    uint64_t region_allocs;
    uint64_t region_bytes;
    uint64_t region_chunks;
    uint64_t rc_allocs;
    uint64_t rc_bytes;
    uint64_t rc_retains;
    uint64_t rc_releases;
    uint64_t rc_frees;
    uint64_t peak_bytes;
} axon_rt_stats_t;

void axon_rt_stats_reset(bool enable);
axon_rt_stats_t axon_rt_stats_get(void);

/*
 * Live-byte heap accounting, memory-limit enforcement, and stack-overflow guard.
 * `limit == 0` disables enforcement while keeping live/peak tracking active.
 * `axon_rt_mem_reset()` zeroes live and peak counters while preserving `limit`.
 */
void axon_rt_mem_set_limit(size_t bytes);
size_t axon_rt_mem_limit(void);
size_t axon_rt_mem_live(void);
size_t axon_rt_mem_peak(void);
void axon_rt_mem_reset(void);

bool axon_rt_parse_mem_limit(const char *spec, uint64_t avail_bytes, size_t *out_bytes,
                             char *err_buf, size_t err_cap);
uint64_t axon_rt_detect_avail_mem(void);
size_t axon_rt_default_run_mem_limit(void);

void axon_rt_install_stack_guard(void);

/*
 * Keeps memory of large lists that are freed for the next ones: up to 256 MiB in
 * the main thread, and in the others what glibc makes a heap of theirs, 64 MiB.
 * By default glibc gives it back, and the kernel has to clear each page again.
 * The memory limit still counts only what is in use.
 */
void axon_rt_keep_freed_memory(void);

void axon_rt_aot_init(void);

/*
 * Thread-safe, address-stable indirect function-pointer dispatch table for
 * Erlang-style hot code swapping (`xo run --watch` and `axon_hotswap_t`).
 *
 * Slots are allocated in fixed-size heap chunks (`AXON_FN_SLOT_CHUNK` entries
 * per chunk) that never move or realloc, so `&slot` pointers returned by
 * `axon_fn_slot_addr()` remain valid for the lifetime of the table (until
 * `axon_fn_table_reset()`).
 *
 * Zero overhead on normal `xo run` / `xo bench` / `xo build`, which call
 * `axon.h.<hex>` directly and never reference the dispatch table.
 */
static constexpr uint32_t AXON_FN_SLOT_CHUNK = 1024;
static constexpr uint32_t AXON_FN_SLOT_NONE = UINT32_MAX;

uint32_t axon_fn_slot_alloc(void *initial_fn);
_Atomic(void *) *axon_fn_slot_addr(uint32_t slot_id);
void axon_fn_slot_store(uint32_t slot_id, void *fn);
void *axon_fn_slot_load(uint32_t slot_id);
void axon_fn_table_reset(void);

/*
 * Shutdown coordination and monotonic time helpers backing `std/time`.
 * `axon_sleep_ms()` sleeps up to `ms` milliseconds, returning early when a
 * shutdown signal requests stop (`axon_rt_request_stop()`).
 */
void axon_rt_request_stop(void);
void axon_rt_clear_stop(void);
int axon_rt_stop_requested(void);
void axon_rt_set_stop_hook(void (*hook)(void));
void axon_sleep_ms(int64_t ms);
int64_t axon_now_ms(void);

/*
 * Program arguments (without the program's name), environment, files,
 * standard streams, and byte search (runtime/axon_sys.c). The calling
 * convention of everything but `axon_rt_set_*` is in src/types/rtcall.h.
 */
void axon_rt_set_args(int argc, char **argv);
void axon_rt_set_main_args(int argc, char **argv);
axon_list_t *axon_os_args(void (*drop_fn)(void *payload));
uint8_t axon_os_env(const char *name, int64_t name_len, axon_str_t *out);
uint8_t axon_fs_read(const char *path, int64_t path_len, int64_t max, axon_str_t *out);
uint8_t axon_fs_map(const char *path, int64_t path_len, axon_str_t *out);
uint8_t axon_fs_list(const char *path, int64_t path_len, void (*drop_fn)(void *payload),
                     axon_list_t **out, axon_str_t *err_out);
int64_t axon_fs_kind(const char *path, int64_t path_len);
axon_list_t *axon_fs_stat(const char *path, int64_t path_len, void (*drop_fn)(void *payload));
uint8_t axon_os_run(const char *args, int64_t args_len, const char *input, int64_t input_len,
                    axon_str_t *out);
void axon_encode_base64(const char *ptr, int64_t len, int64_t url, axon_str_t *out);
uint8_t axon_encode_from_base64(const char *ptr, int64_t len, axon_str_t *out);
void axon_encode_hex(const char *ptr, int64_t len, axon_str_t *out);
uint8_t axon_encode_from_hex(const char *ptr, int64_t len, axon_str_t *out);
void axon_encode_url(const char *ptr, int64_t len, axon_str_t *out);
uint8_t axon_encode_from_url(const char *ptr, int64_t len, axon_str_t *out);
void axon_hash_sha256(const char *ptr, int64_t len, axon_str_t *out);
void axon_hash_sha512(const char *ptr, int64_t len, axon_str_t *out);
void axon_hash_hmac(const char *key, int64_t key_len, const char *ptr, int64_t len,
                    axon_str_t *out);
int64_t axon_hash_same(const char *a, int64_t a_len, const char *b, int64_t b_len);
void axon_hash_password(const char *ptr, int64_t len, axon_str_t *out);
int64_t axon_hash_check_password(const char *ptr, int64_t len, const char *stored,
                                 int64_t stored_len);
void axon_random_from(int64_t seed, axon_str_t *out);
int64_t axon_random_int(const char *ptr, int64_t len, int64_t low, int64_t high);
void axon_random_token(int64_t len, axon_str_t *out);
void axon_random_uuid(axon_str_t *out);
int64_t axon_time_ns(void);
int64_t axon_time_wall_ns(void);
int64_t axon_time_duration_ns(int64_t duration);
int64_t axon_time_duration(int64_t seconds, int64_t ns);
int64_t axon_time_days(int64_t year, int64_t month, int64_t day);
int64_t axon_time_civil(int64_t wall);
int64_t axon_time_offset(int64_t seconds);
int64_t axon_time_from_wall(int64_t wall);
void axon_time_format(const char *pattern, int64_t len, int64_t seconds, int64_t ns,
                      int64_t offset, axon_str_t *out);
uint8_t axon_time_parse(const char *ptr, int64_t len, void (*drop_fn)(void *payload),
                        axon_list_t **out, axon_str_t *err);
void axon_str_cut(const char *ptr, int64_t len, int64_t start, int64_t end, axon_str_t *out);
uint8_t axon_str_of_byte(int64_t byte, axon_str_t *out);
uint8_t axon_str_decode(const char *ptr, int64_t len, const char *from, int64_t from_len,
                        axon_str_t *out);
uint8_t axon_fs_real(const char *path, int64_t path_len, axon_str_t *out);
uint8_t axon_io_read(axon_str_t *out);
uint8_t axon_io_read_lines(axon_str_t *out);
void axon_io_hold(void);
void axon_os_limit_threads(int64_t n);
/* Ends the program where it stands, with `msg` on stderr after what it printed. */
void axon_os_exit(int64_t code, const char *msg, int64_t len);
axon_list_t *axon_io_held(void (*drop_fn)(void *payload));
void axon_io_write(int64_t fd, const char *ptr, int64_t len, void *owner, int64_t start, int64_t end);
int64_t axon_io_is_tty(int64_t fd);
int64_t axon_str_find(const char *ptr, int64_t len, const char *needle, int64_t needle_len,
                      int64_t from);
/* The parts between each `sep`, which share the text. An empty `sep` is nowhere. */
axon_list_t *axon_str_split(const char *ptr, int64_t len, void *owner, const char *sep,
                            int64_t sep_len, void (*drop_fn)(void *payload));
/* The text with `to` for each `from`. An empty `from` is nowhere. */
void axon_str_replace(const char *ptr, int64_t len, const char *from, int64_t from_len,
                      const char *to, int64_t to_len, axon_str_t *out);
int64_t axon_str_at(const char *ptr, int64_t len, const char *needle, int64_t needle_len,
                    int64_t at);
int64_t axon_str_find_byte(const char *ptr, int64_t len, int64_t byte, int64_t from);
int64_t axon_str_find_last_byte(const char *ptr, int64_t len, int64_t byte, int64_t end);
int64_t axon_str_count_byte(const char *ptr, int64_t len, int64_t byte, int64_t start,
                            int64_t end);

/* Changing files and directories (runtime/axon_fs.c), in the same calling convention. */
uint8_t axon_fs_write(const char *path, int64_t path_len, const char *text, int64_t text_len,
                      axon_str_t *out);
uint8_t axon_fs_append(const char *path, int64_t path_len, const char *text, int64_t text_len,
                       axon_str_t *out);
uint8_t axon_fs_make_dir(const char *path, int64_t path_len, axon_str_t *out);
uint8_t axon_fs_rename(const char *from, int64_t from_len, const char *to, int64_t to_len,
                       axon_str_t *out);
uint8_t axon_fs_copy(const char *from, int64_t from_len, const char *to, int64_t to_len,
                     axon_str_t *out);
uint8_t axon_fs_remove(const char *path, int64_t path_len, axon_str_t *out);
uint8_t axon_fs_remove_all(const char *path, int64_t path_len, axon_str_t *out);

/* TCP connections and servers (runtime/net/), in the same calling convention. A socket
 * is a string that only this module can use. */
uint8_t axon_net_connect(const char *address, int64_t len, int64_t timeout, axon_str_t *out);
uint8_t axon_net_listen(const char *address, int64_t len, axon_str_t *out);
uint8_t axon_net_accept(const char *socket, int64_t len, axon_str_t *out);
uint8_t axon_net_read(const char *socket, int64_t len, axon_str_t *out);
uint8_t axon_net_read_line(const char *socket, int64_t len, axon_str_t *out);
uint8_t axon_net_write(const char *socket, int64_t len, const char *text, int64_t text_len,
                       axon_str_t *out);
uint8_t axon_net_address(const char *socket, int64_t len, axon_str_t *out);
void axon_net_timeout(const char *socket, int64_t len, void *owner, int64_t timeout);
void axon_net_close(const char *socket, int64_t len, void *owner);
/* Comes before everything else in a program that connects or listens. */
void axon_net_share(void);

/* Making requests (runtime/http/client.c), in the same calling convention. */
uint8_t axon_http_send(const char *method, int64_t method_len, const char *url, int64_t url_len,
                       const char *headers, int64_t headers_len, const char *body,
                       int64_t body_len, int64_t timeout, axon_str_t *out);
uint8_t axon_http_add_header(const char *headers, int64_t len, const char *name, int64_t name_len,
                             const char *value, int64_t value_len, axon_str_t *out);
uint8_t axon_http_add_query(const char *url, int64_t len, const char *name, int64_t name_len,
                            const char *value, int64_t value_len, axon_str_t *out);
uint8_t axon_http_header(const char *headers, int64_t len, const char *name, int64_t name_len,
                         axon_str_t *out);
int64_t axon_http_status(const char *reply, int64_t len);
int64_t axon_http_body_end(const char *reply, int64_t len);
/* Answering requests (runtime/http/server.c). Both servers and the requests that
 * axon_http_next() waits for are strings that only this module can use. */
uint8_t axon_http_listen(const char *address, int64_t len, axon_str_t *out);
/* How many tasks are to ask for requests. The next ones that this thread starts, up to that
 * number, get threads of their own for that. */
int64_t axon_http_threads(void);
/* The next request. The next task that this thread starts is to answer it, and runs at once. */
uint8_t axon_http_next(const char *server, int64_t len, axon_str_t *out);
int64_t axon_http_part_end(const char *asked, int64_t len, int64_t i);
uint8_t axon_http_query(const char *query, int64_t len, const char *name, int64_t name_len,
                        axon_str_t *out);
void axon_http_answer(const char *asked, int64_t len, void *owner, int64_t status,
                      const char *headers, int64_t headers_len, void *headers_owner,
                      const char *body, int64_t body_len, void *body_owner);

/* Routes, cookies, and files (runtime/http/site.c). */
int64_t axon_http_route_rank(const char *route, int64_t len);
int64_t axon_http_route_fits(const char *route, int64_t len, const char *path, int64_t path_len);
uint8_t axon_http_route_part(const char *route, int64_t len, const char *path, int64_t path_len,
                             const char *name, int64_t name_len, axon_str_t *out);
uint8_t axon_http_cookie(const char *headers, int64_t len, const char *name, int64_t name_len,
                         axon_str_t *out);
uint8_t axon_http_set_cookie(const char *name, int64_t name_len, const char *value,
                             int64_t value_len, int64_t time, axon_str_t *out);
void axon_http_find_file(const char *folder, int64_t folder_len, const char *route,
                         int64_t route_len, const char *path, int64_t path_len, const char *tags,
                         int64_t tags_len, axon_str_t *out);
uint8_t axon_http_read_file(const char *path, int64_t len, axon_str_t *out);

/* Pages (runtime/axon_html.c). `json` is an object as std/json writes it. */
void axon_html_escape(const char *ptr, int64_t len, axon_str_t *out);
void axon_html_fill(const char *page, int64_t page_len, const char *json, int64_t json_len,
                    axon_str_t *out);

/*
 * Regular expressions (runtime/regex/), in the same calling convention. A
 * compiled regex is a string only this module can read.
 */
uint8_t axon_regex_compile(const char *pattern, int64_t len, const char *flags, int64_t nflags,
                           axon_str_t *out);
axon_list_t *axon_regex_names(const char *re, int64_t re_len, void (*drop_fn)(void *payload));
int64_t axon_regex_has(const char *re, int64_t re_len, const char *text, int64_t len, int64_t from);
axon_list_t *axon_regex_matches(const char *re, int64_t re_len, const char *text, int64_t len,
                                int64_t from, int64_t end, int64_t nslots, int64_t max,
                                void (*drop_fn)(void *payload));
axon_list_t *axon_regex_lines(const char *re, int64_t re_len, const char *text, int64_t len,
                              int64_t from, int64_t end, int64_t max, void (*drop_fn)(void *payload));

/*
 * JSON (runtime/json/), in the same calling convention: std/json.xo reads values from the
 * tape that axon_json_parse() makes (see runtime/json/json.h). Compiled code writes values
 * with axon_strbuf_json_*().
 */
uint8_t axon_json_parse(const char *text, int64_t len, void (*drop_fn)(void *payload),
                        axon_list_t **out, axon_str_t *err_out);
int64_t axon_json_end(const char *text, int64_t len, int64_t word);
uint8_t axon_json_unescape(const char *text, int64_t len, int64_t from, int64_t end,
                           axon_str_t *out);
int64_t axon_json_find(const char *text, int64_t len, const axon_list_t *tape, int64_t at,
                       const char *name, int64_t name_len);
int64_t axon_json_element(const axon_list_t *tape, int64_t at, int64_t i);
axon_list_t *axon_json_whole(const char *text, int64_t len, int64_t from, int64_t end,
                             void (*drop_fn)(void *payload));
uint8_t axon_json_indent(const char *text, int64_t len, axon_str_t *out);
void axon_strbuf_json_str(axon_strbuf_t *sb, const char *ptr, int64_t len);
void axon_strbuf_json_bool(axon_strbuf_t *sb, uint8_t val);
void axon_strbuf_json_f32(axon_strbuf_t *sb, float val);
void axon_strbuf_json_f64(axon_strbuf_t *sb, double val);
void axon_strbuf_json_duration(axon_strbuf_t *sb, int64_t ns);
void axon_strbuf_json_value(axon_strbuf_t *sb, const char *text, int64_t len, const axon_list_t *tape,
                            int64_t at, int64_t problem);

/*
 * Calls of C functions (runtime/axon_c.c). axon_c_give() returns a copy of a text or of bytes that
 * ends in a NUL: in `room`, which has AXON_C_TEXT_ROOM bytes, if it is short, else in memory that
 * axon_c_take() frees. The other two copy what a pointer of C points to: axon_c_text() returns 0 for
 * NULL.
 */
static constexpr size_t AXON_C_TEXT_ROOM = 256;
const char *axon_c_give(const char *ptr, int64_t len, char *room);
void axon_c_take(const char *copy);
/* Stops the program: it reads at a pointer of the C type `type`, which is NULL. */
[[noreturn]] void axon_c_null(const char *type);
uint8_t axon_c_text(const void *text, axon_str_t *out);
void axon_c_bytes(const void *at, int64_t len, axon_str_t *out);
/*
 * Returns a function that C can call. It goes to `entry` with the address of `fn` and `env`, a kept
 * function of Axon, in a register that C does not use for arguments. It works until the program
 * ends, and `env` stays as long. `skip` is where in `env` its size is, with the captured values
 * after that: the same function with the same values gives the same address again.
 */
void *axon_c_fn(void *entry, void *fn, void *env, int64_t skip);
/* Stops the program if C calls a function of Axon in a thread that it started itself. */
void axon_c_enter(void);

/*
 * A failed contract check: flushes stdout, writes `msg` (`len` bytes: file,
 * line and clause) to stderr and exits with status 1.
 */
[[noreturn]] void axon_rt_contract_fail(const char *msg, int64_t len);

/* Flags an unhandled `!` error return from `<main>` (exits with status 1). */
void axon_set_err_exit(void);
int axon_take_err_exit(void);

/*
 * Concurrent task pool, task handles, and per-thread join-block frames
 * (`+` spawn and `-` join).
 *
 * A spawned task allocates two objects:
 *   1. An internal refcounted `axon_task_t` holding the worker state, outcome,
 *      stored result/error bytes, and completion condition variable.
 *   2. A user-visible RC handle (`axon_task_handle_t`) whose drop function marks
 *      the task detached and drops the handle's reference to `axon_task_t`.
 *
 * `AXON_TYPE_HASH_STR` is the pinned 64-bit structural type hash for `str`,
 * shared between LLVM codegen and `axon_task_frame_exit_task()` when synthesizing
 * `"task failed: <child error>"`.
 */
static constexpr uint64_t AXON_TYPE_HASH_STR = 0x7374725f786f3031ULL;
static constexpr uint8_t AXON_TASK_OK = 0;
static constexpr uint8_t AXON_TASK_ERR = 1;

typedef struct axon_task_t axon_task_t;
typedef void (*axon_task_runner_fn)(axon_task_t *task, void *env);

/*
 * Caller-owned stack frame pushed for each running `- { ... }` join block and
 * for each task's own implicit child-ownership frame.
 */
typedef struct axon_join_frame_t {
    struct axon_join_frame_t *prev;
    axon_task_t **tasks;
    size_t len;
    size_t cap;
    axon_task_t *inline_tasks[8];
} axon_join_frame_t;

static_assert(sizeof(axon_join_frame_t) == 12 * sizeof(void *),
              "axon_join_frame_t ABI layout changed; update llvmgen join frame type");

void *axon_task_spawn(axon_task_runner_fn runner, void *env);
void axon_task_complete_ok(axon_task_t *task, const void *val, size_t val_size,
                           void (*drop_fn)(void *val_ptr));
void axon_task_complete_err(axon_task_t *task, const void *val, size_t val_size,
                            uint64_t err_hash, void (*drop_fn)(void *val_ptr),
                            axon_strbuf_t *fmt_sb, uint8_t is_str);
uint8_t axon_task_join(void *handle_payload, void *out_buf, size_t out_cap,
                       uint64_t *out_err_hash);
void axon_task_frame_enter(axon_join_frame_t *frame);
uint8_t axon_task_frame_exit(axon_join_frame_t *frame, void *out_buf, size_t out_cap,
                             uint64_t *out_err_hash);
void axon_task_frame_exit_discard(axon_join_frame_t *frame);
uint8_t axon_task_frame_exit_task(axon_join_frame_t *frame, axon_task_t *parent_task);
int axon_task_shutdown(int exit_code);

#endif
