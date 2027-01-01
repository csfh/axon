/*
 * types/rtcall.h - Table of plain `runtime.<name>(...)` calls.
 *
 * Every entry is one call from an embedded `std/` module into a C function in
 * `runtime/`, and all of them share one IR instruction (`IR_RTCALL`). Adding
 * a call takes a row here, the C function, and its address in the JIT's
 * symbol table; the checker, IR passes, and codegen read the row.
 *
 * C ABI. Arguments are passed in order: `str` as `(const char *ptr, int64_t
 * len)`, `i64` as `int64_t`, `duration` as `int64_t` nanoseconds, `[i64]` as
 * `const axon_list_t *`, and a pointer of a C library as `const void *`. The result
 * shape decides the rest:
 *
 *   RTCALL_UNIT      void f(args...)
 *   RTCALL_I64       int64_t f(args...)
 *   RTCALL_DURATION  int64_t f(args...)
 *   RTCALL_LIST      axon_list_t *f(args..., drop_fn)
 *   RTCALL_INTS      axon_list_t *f(args..., drop_fn)
 *   RTCALL_RES_STR   uint8_t f(args..., axon_str_t *out)
 *   RTCALL_RES_UNIT  uint8_t f(args..., axon_str_t *out)
 *   RTCALL_RES_LIST  uint8_t f(args..., drop_fn, axon_list_t **out, axon_str_t *err)
 *   RTCALL_RES_INTS  uint8_t f(args..., drop_fn, axon_list_t **out, axon_str_t *err)
 *   RTCALL_OPT_STR   uint8_t f(args..., axon_str_t *out)
 *   RTCALL_BYTES     void f(args..., axon_str_t *out)
 *   RTCALL_TEXT      void f(args..., axon_str_t *out)
 *   RTCALL_TEXTS     axon_list_t *f(args..., drop_fn)
 *
 * The `RES` forms return 1 with the `ok` value (an empty string for unit) or 0
 * with an `str` error, and the `OPT` form returns 0 for `none`.
 * A function that returns nothing also gets `void *owner` after each `len`, and one that
 * returns texts after the first: what it has to retain to keep the string, or null when it
 * has to copy it.
 * Arguments are borrowed. Returned strings and lists are RC-owned by the
 * caller, or have a null owner when static.
 */

#ifndef AXON_TYPES_RTCALL_H
#define AXON_TYPES_RTCALL_H

#include <stdint.h>

#include "base/str.h"
#include "types/types.h"

static constexpr uint32_t RTCALL_MAX_ARGS = 6;

typedef enum : uint8_t {
    RTCALL_UNIT,     /* unit */
    RTCALL_I64,      /* i64 */
    RTCALL_DURATION, /* duration */
    RTCALL_LIST,     /* [str] */
    RTCALL_INTS,     /* [i64] */
    RTCALL_RES_STR,  /* result(str, str) */
    RTCALL_RES_LIST, /* result([str], str) */
    RTCALL_RES_UNIT, /* result(unit, str) */
    RTCALL_RES_INTS, /* result([i64], str) */
    RTCALL_OPT_STR,  /* option(str) */
    RTCALL_BYTES,    /* bytes */
    RTCALL_TEXT,     /* the type of the first RTCALL_ARG_TEXT, or str without one */
    RTCALL_TEXTS,    /* a list of that type */
} rtcall_ret_t;

/* Stands for `[i64]` in `rtcall_t.args`: the ids of lists differ from program to program. */
static constexpr type_id_t RTCALL_ARG_INTS = TYPE_NONE;

/* Stands for any pointer of a C library there. */
static constexpr type_id_t RTCALL_ARG_PTR = TYPE_UNIT;

/* Stands for `str` or `bytes` there. All of these in one call have the same type. */
static constexpr type_id_t RTCALL_ARG_TEXT = TYPE_BYTES;

/* Stands for `str` or `bytes` too, but whatever the others are, and the result is never bytes. */
static constexpr type_id_t RTCALL_ARG_DATA = TYPE_BOOL;

/* The types that all runtime calls take: `str`, `i64`, `duration`, and `ui8`, which C gets as an
 * `int64_t`, and the ones above. */
typedef struct rtcall_t {
    const char *name;   /* `runtime.<name>` */
    const char *symbol; /* C function in runtime/ */
    rtcall_ret_t ret;
    uint8_t nargs;
    type_id_t args[RTCALL_MAX_ARGS]; /* str, i64, duration, or RTCALL_ARG_* */
} rtcall_t;

/* Not a valid index in the table. */
static constexpr uint32_t RTCALL_NONE = UINT32_MAX;

/* Index of `runtime.<name>`, or RTCALL_NONE. */
uint32_t rtcall_find(str_t name);

/* The row at `id`, or nullptr when out of range. */
const rtcall_t *rtcall_get(uint32_t id);

/* Whether what the call opens has to be open in other threads too. A program with such a call
 * starts with `net_share`: otherwise the threads of tasks have a table of files of their own. */
bool rtcall_shares_files(const rtcall_t *call);

/* Whether it gives the same for the same arguments, and does nothing else: contracts may call it. */
bool rtcall_is_pure(const rtcall_t *call);

/* The Axon type of argument `i`, or TYPE_NONE when out of memory. */
type_id_t rtcall_arg_type(type_table_t *types, const rtcall_t *call, uint32_t i);

/* The Axon type a call returns, or TYPE_NONE when out of memory. */
type_id_t rtcall_type(type_table_t *types, const rtcall_t *call);

/* Whether `type` is the one rtcall_type() gives, without interning anything. */
bool rtcall_returns(const type_table_t *types, const rtcall_t *call, type_id_t type);

#endif
