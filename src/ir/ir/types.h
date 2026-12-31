/*
 * ir/ir/types.h - Core Axon IR identifiers, allocation placement kinds,
 * instruction opcodes, terminator kinds, and instruction flags.
 */

#ifndef AXON_IR_IR_TYPES_H
#define AXON_IR_IR_TYPES_H

#include <stdint.h>

/* Function-local value id produced by a value-yielding instruction. */
typedef uint32_t ir_val_t;

/* No value. */
constexpr ir_val_t IR_VAL_NONE = UINT32_MAX;

/* Function-local basic block id. Block 0 is always entry. */
typedef uint32_t ir_block_id_t;

/* Function-local frame slot id. */
typedef uint32_t ir_slot_id_t;

/* Placement decision assigned by region inference (`ir_infer_regions`). */
typedef enum : uint8_t {
    IR_ALLOC_NONE,   /* unplaced (before inference, or non-heap slot/value) */
    IR_ALLOC_REGION, /* allocated in the bump arena for `alloc_scope` */
    IR_ALLOC_RC,     /* allocated on the refcount fallback heap */
} ir_alloc_kind_t;

/* Instruction opcodes. */
typedef enum : uint8_t {
    IR_CONST_INT,
    IR_CONST_FLOAT,
    IR_CONST_BOOL,
    IR_CONST_STR,
    IR_CONST_UNIT,
    IR_CONST_FN,
    /*
     * Single allocation hook for heap objects (`%v = alloc <type>`).
     * Returns a pointer-like value whose IR type is `<type>` (lowered to an
     * opaque `ptr` in LLVM). Lowering never emits `IR_ALLOC` in Step 3b; unit
     * tests build it directly. Step 3c will emit `IR_ALLOC` for list literals,
     * list growth, and computed (non-literal) strings.
     */
    IR_ALLOC,
    /*
     * List operations. `IR_LIST_NEW` allocates a list header and initial buffer
     * (`ir_inst_allocates()` returns true). `IR_LIST_GET` and `IR_LIST_SET`
     * trap on out-of-bounds or negative indices. `IR_LIST_PUSH` appends and
     * grows using the list's owning region (or `realloc` for RC lists).
     * `IR_LIST_SORT` fills an empty list with the numbers of another, in order, and
     * `IR_LIST_ORDER` an empty `[i64]` with the indexes of texts, in the order of these.
     */
    IR_LIST_NEW,
    IR_LIST_LEN,
    IR_LIST_GET,
    IR_LIST_SET,
    IR_LIST_PUSH,
    IR_LIST_RESERVE,
    IR_LIST_SORT,
    IR_LIST_ORDER,

    /*
     * Only made by ir/bounds/rows.c. `IR_ROWS_FIND` puts where the elements of the rows
     * `first` to `last` of a list of lists are into the table of a slot, and yields the
     * length of the shortest one, or 0 if the table is not to be used. `IR_ROWS_GET` and
     * `IR_ROWS_SET` read and write an element by way of that, without checks. The table
     * goes away when the function returns.
     */
    IR_ROWS_FIND,
    IR_ROWS_GET,
    IR_ROWS_SET,
    /*
     * Builds an interpolated (computed) `str` from literal string-pool pieces
     * and formatted hole expressions (`ir_inst_allocates()` returns true).
     */
    /*
     * String operations:
     *   - `IR_STR_BUILD`: allocates a new string from literal/hole parts (also `+`).
     *   - `IR_STR_LEN`: byte length of a `str` (`i64`).
     *   - `IR_STR_GET`: bounds-checked byte read `s[i]` (`ui8`).
     *   - `IR_STR_SLICE`: half-open slice `result(str, str)` sharing owner, UTF-8-validated; or of `bytes`.
     *   - `IR_STR_CASE`: ASCII `to_lower` (subop 0) / `to_upper` (subop 1), region/RC.
     *   - `IR_STR_REPEAT`: linear-time `repeat(s, n)`, region/RC.
     *   - `IR_STR_JOIN`: single-pass `join(parts, sep)`, region/RC, also of `bytes`.
     *   - `IR_STR_PARSE_INT` / `IR_STR_PARSE_FLOAT`: strict numeric parse to `result`.
     */
    IR_STR_BUILD,
    IR_STR_LEN,
    IR_STR_GET,
    IR_STR_SLICE,
    IR_STR_CASE,
    IR_STR_REPEAT,
    IR_STR_JOIN,
    IR_STR_PARSE_INT,
    IR_STR_PARSE_FLOAT,
    /*
     * Explicit RC ownership operations emitted after region inference.
     * `IR_RETAIN` / `IR_RELEASE` operate on a value; `IR_RELEASE_SLOT`
     * releases any RC value held in a frame slot and zeroes the slot so
     * loop re-entry never double-frees. All are no-ops for NULL owners
     * (static literal strings and region-allocated values).
     */
    IR_RETAIN,
    IR_RELEASE,
    IR_RELEASE_SLOT,
    /*
     * Low-level typed dereference helpers for `IR_ALLOC` pointers (used by
     * Step 3b end-to-end tests and available to Step 3c container lowering).
     */
    IR_PTR_LOAD,
    IR_PTR_STORE,
    IR_LOAD_SLOT,
    IR_STORE_SLOT,
    IR_STRUCT_INIT,
    IR_FIELD_GET,
    IR_FIELD_SET,
    IR_TUPLE_INIT,
    IR_TUPLE_GET,
    /*
     * Map operations (`map(K, V)` reference-semantic heap objects).
     */
    IR_MAP_NEW,
    IR_MAP_PUT,
    IR_MAP_GET,
    IR_MAP_REMOVE,
    IR_MAP_HAS,
    IR_MAP_LEN,
    IR_MAP_SEED,
    IR_MAP_HASH_KEY,
    IR_MAP_BUCKET_INDEX,
    IR_MAP_KEYS,
    IR_MAP_VALUES,
    IR_MAP_ENTRIES,
    /*
     * The value `unop.operand` with new lists and maps in it that have the same contents, however
     * deep they are. What is in two places of it is in the same places of the copy. Only made
     * by ir/tasks/copy.c, so that a task keeps the old values.
     */
    IR_COPY,
    /*
     * An operation of types/syncop.h on the sync value `sync.sync`, with the value `sync.val`.
     * `aux_type` is what the sync value has inside. The result is owned by who gets it, and so
     * is `val`, except that SYNC_FROM copies it.
     */
    IR_SYNC,
    IR_BINOP,
    IR_UNOP,
    IR_CAST,
    IR_MATH, /* a function of types/mathfn.h; `aux_type` is that of its arguments */
    IR_CALL,
    IR_CLOSURE_NEW,
    IR_CLOSURE_AS, /* the closure `closure_as.val`, with the code of another specialization */
    IR_CALL_INDIRECT,
    /*
     * Concurrent task operations.
     * - `IR_SPAWN` starts `spawn.target` with captured/argument values from
     *   `args[arg_start .. arg_start + arg_count)` and returns an RC-owned
     *   task handle (`task(Ok, Err)`).
     * - `IR_JOIN` waits on a task handle (borrowing the handle) and returns
     *   the task's raw outcome (`Ok`, `Err`, or `result(Ok, Err)`).
     * - `IR_JOIN_FRAME_ENTER` / `IR_JOIN_FRAME_EXIT` delimit a `- { ... }`
     *   join block's runtime ownership frame identified by `scope_id`.
     *   `IR_JOIN_FRAME_EXIT` waits for every unjoined task owned by the frame
     *   and yields `unit` (when no owned task can fail or `IR_F_JOIN_DISCARD`
     *   is set) or `result(unit, OwnedErr)`.
     */
    IR_SPAWN,
    IR_JOIN,
    IR_JOIN_FRAME_ENTER,
    IR_JOIN_FRAME_EXIT,
    IR_UNION_WRAP,
    IR_UNION_TAG,
    IR_UNION_UNWRAP,
    IR_PRINT,
    IR_SLEEP_MS,
    IR_NOW_MS,
    IR_SCOPE_ENTER,
    IR_SCOPE_EXIT,
    IR_REGION_ENTER,
    IR_REGION_EXIT,
    /*
     * A contract check: traps with the clause's message when the bool value
     * is false. `check.clause` indexes `ir_module_t.clauses`.
     */
    IR_CHECK,
    /*
     * A call from the table in types/rtcall.h (files, arguments, streams,
     * byte search). Borrows its operands; a returned `str` or list is a fresh
     * RC value.
     */
    IR_RTCALL,
    /*
     * A call of the C function `ccall.fn` in the table of the module (cheader/cheader.h). It
     * borrows its operands: `args[arg_start .. arg_start + arg_count)`.
     *
     * For an argument `&name` the operand is what the variable holds, and one of
     * `c_refs[ref_start .. ref_start + ref_count)` is about it: C gets the address of a copy.
     * The result has what C leaves there, so every change of a variable is still an
     * IR_STORE_SLOT. It is made of what the function returns, unless that is nothing, and of one
     * value for each ref with `is_out`: unit for none, the value itself for one, else a tuple.
     */
    IR_CCALL,
    /*
     * Reads a value at an address that a C library gave: `c_mem`. NULL stops the program. C may
     * change what is there in any call.
     */
    IR_C_LOAD,
    /* Writes `c_mem.val` there. No list or variable of Axon is at such an address. */
    IR_C_STORE,
    /* A member of the C union `unop.operand`: its first bytes, as a value of the type `type`. */
    IR_C_MEMBER,
    /*
     * The pointer that C can call for the kept function `unop.operand`, whose type is `aux_type`.
     * C may call it at any time from then on: during this instruction, for the passes that follow
     * calls, and in every later IR_CCALL (`calls_back` of the module). So it is never freed.
     */
    IR_C_FN,
} ir_op_t;

/* What a contract clause, and each IR_CHECK of it, states. */
typedef enum : uint8_t {
    IR_CLAUSE_REQUIRES,    /* a function's `?`, on entry */
    IR_CLAUSE_ENSURES,     /* a function's `^`, before a return */
    IR_CLAUSE_ENSURES_ERR, /* a function's `!`, before an error return */
    IR_CLAUSE_LOOP,        /* a loop's `?`, on entry and after each iteration */
    IR_CLAUSE_SHAPE,       /* a shape's `?`, after construction or a field write */
} ir_clause_kind_t;

/* Terminator opcodes. Every basic block ends with exactly one. */
typedef enum : uint8_t {
    IR_TERM_NONE,
    IR_TERM_BR,
    IR_TERM_COND_BR,
    IR_TERM_RET,
    IR_TERM_UNREACHABLE,
} ir_term_kind_t;

/* Instruction flags stored in `ir_inst_t.flags`. */
enum : uint8_t {
    IR_F_UNCHECKED = 1u << 0,    /* IR_LIST_{GET,SET}: index in bounds; IR_LIST_PUSH: has room */
    IR_F_STDERR = 1u << 1,       /* IR_PRINT: report unhandled error payload to stderr */
    IR_F_JOIN_DISCARD = 1u << 2, /* IR_JOIN_FRAME_EXIT: wait for children, discard child errors */
    IR_F_MOVED = 1u << 3,        /* IR_RELEASE_SLOT: a value took the count; only clear the slot */
                                 /* IR_STR_BUILD: takes the count of its first part */
                                 /* IR_{FIELD,LIST}_SET: the new value took the count of the old one */
    IR_F_BY_ADDRESS = 1u << 4,   /* IR_BINOP `==` on lists: the same list, not equal ones */
    IR_F_VIEW = 1u << 4,         /* IR_RTCALL `str_cut`: gives a part of the text, not a copy */
    IR_F_COPY_MORE = 1u << 5,    /* IR_COPY: the next in the block is for the same task */
    IR_F_COPY_IN_TURN = 1u << 6, /* IR_COPY: only copy in a turn with a sync value */
    IR_F_ONE_SIDE = 1u << 7,     /* IR_CALL, IR_CALL_INDIRECT: no such copies until it returns */
};

#endif
