/*
 * types/mathfn.h - Table of the math functions behind `std/math`.
 *
 * `runtime.math_<name>(...)` is one IR instruction (IR_MATH) with a row of this
 * table. The arguments are of one type, which is also that of the result, but
 * MATH_IS_NAN gives a bool.
 */

#ifndef AXON_TYPES_MATHFN_H
#define AXON_TYPES_MATHFN_H

#include <stdint.h>

#include "base/str.h"
#include "types/types.h"

/* Hashed into cached objects: append, never reorder. */
typedef enum : uint8_t {
    MATH_MIN, /* NaN if one of the two is, as MATH_MAX */
    MATH_MAX,
    MATH_ABS,  /* of the least integer: that integer, as for `-x` */
    MATH_SIGN, /* -1, 0, or 1; -0.0 and NaN stay what they are */
    MATH_FLOOR,
    MATH_CEIL,
    MATH_ROUND, /* halves away from zero */
    MATH_TRUNC,
    MATH_SQRT,
    MATH_CBRT,
    MATH_POW,
    MATH_EXP,
    MATH_LOG,
    MATH_LOG2,
    MATH_LOG10,
    MATH_HYPOT,
    MATH_SIN,
    MATH_COS,
    MATH_TAN,
    MATH_ASIN,
    MATH_ACOS,
    MATH_ATAN,
    MATH_ATAN2,
    MATH_REM, /* with the sign of the first, as `%` */
    MATH_IS_NAN,
    MATH_FN_COUNT,
} math_fn_t;

typedef struct mathfn_t {
    const char *name; /* `runtime.math_<name>`, and `math.<name>` in messages */
    uint8_t nargs;
    bool ints;             /* takes integers and durations too, not only floats */
    const char *intrinsic; /* of LLVM, for floats; null if it has none */
    const char *libm;      /* else the function of C for f64; for f32 with an `f` after it */
} mathfn_t;

/* The function that `runtime.<name>` is, or MATH_FN_COUNT. */
math_fn_t mathfn_find(str_t name);

/* The row of `fn`, or nullptr when out of range. */
const mathfn_t *mathfn_get(math_fn_t fn);

/* Whether arguments can be of `type`. */
bool mathfn_takes(const mathfn_t *row, type_id_t type);

/* The type of the result for arguments of `type`. */
type_id_t mathfn_result(math_fn_t fn, type_id_t type);

/*
 * Works out `fn` of floats into `out`, as compiled code would. False if it is not one
 * of those that are exact: others may differ in the last digit from machine to machine.
 */
bool mathfn_eval_float(math_fn_t fn, double a, double b, double *out);

#endif
