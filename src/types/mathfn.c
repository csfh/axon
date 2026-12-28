/*
 * types/mathfn.c - Table of the math functions (see types/mathfn.h).
 */

#include "types/mathfn.h"

#include <math.h>
#include <stddef.h>
#include <string.h>

static const mathfn_t rows[MATH_FN_COUNT] = {
    [MATH_MIN] = {"min", 2, true, "llvm.minimum", nullptr},
    [MATH_MAX] = {"max", 2, true, "llvm.maximum", nullptr},
    [MATH_ABS] = {"abs", 1, true, "llvm.fabs", nullptr},
    [MATH_SIGN] = {"sign", 1, true, nullptr, nullptr},
    [MATH_FLOOR] = {"floor", 1, false, "llvm.floor", nullptr},
    [MATH_CEIL] = {"ceil", 1, false, "llvm.ceil", nullptr},
    [MATH_ROUND] = {"round", 1, false, "llvm.round", nullptr},
    [MATH_TRUNC] = {"trunc", 1, false, "llvm.trunc", nullptr},
    [MATH_SQRT] = {"sqrt", 1, false, "llvm.sqrt", nullptr},
    [MATH_CBRT] = {"cbrt", 1, false, nullptr, "cbrt"},
    [MATH_POW] = {"pow", 2, false, "llvm.pow", nullptr},
    [MATH_EXP] = {"exp", 1, false, "llvm.exp", nullptr},
    [MATH_LOG] = {"log", 1, false, "llvm.log", nullptr},
    [MATH_LOG2] = {"log2", 1, false, "llvm.log2", nullptr},
    [MATH_LOG10] = {"log10", 1, false, "llvm.log10", nullptr},
    [MATH_HYPOT] = {"hypot", 2, false, nullptr, "hypot"},
    [MATH_SIN] = {"sin", 1, false, "llvm.sin", nullptr},
    [MATH_COS] = {"cos", 1, false, "llvm.cos", nullptr},
    [MATH_TAN] = {"tan", 1, false, "llvm.tan", nullptr},
    [MATH_ASIN] = {"asin", 1, false, "llvm.asin", nullptr},
    [MATH_ACOS] = {"acos", 1, false, "llvm.acos", nullptr},
    [MATH_ATAN] = {"atan", 1, false, "llvm.atan", nullptr},
    [MATH_ATAN2] = {"atan2", 2, false, "llvm.atan2", nullptr},
    [MATH_REM] = {"rem", 2, false, nullptr, nullptr},
    [MATH_IS_NAN] = {"is_nan", 1, false, nullptr, nullptr},
};

math_fn_t mathfn_find(str_t name) {
    static const char prefix[] = "math_";
    static constexpr size_t SKIP = sizeof prefix - 1;
    if (name.len <= SKIP || memcmp(name.ptr, prefix, SKIP) != 0) {
        return MATH_FN_COUNT;
    }
    str_t rest = {.ptr = name.ptr + SKIP, .len = name.len - SKIP};
    for (uint8_t i = 0; i < MATH_FN_COUNT; i++) {
        if (str_eq_cstr(rest, rows[i].name)) {
            return (math_fn_t)i;
        }
    }
    return MATH_FN_COUNT;
}

const mathfn_t *mathfn_get(math_fn_t fn) {
    return fn < MATH_FN_COUNT ? &rows[fn] : nullptr;
}

bool mathfn_takes(const mathfn_t *row, type_id_t type) {
    return type_is_float(type) || (row->ints && (type_is_int(type) || type == TYPE_DURATION));
}

type_id_t mathfn_result(math_fn_t fn, type_id_t type) {
    return fn == MATH_IS_NAN ? TYPE_BOOL : type;
}

bool mathfn_eval_float(math_fn_t fn, double a, double b, double *out) {
    switch (fn) {
    case MATH_MIN:
    case MATH_MAX:
        if (isnan(a) || isnan(b)) {
            *out = NAN;
        } else if (a == b) {
            /* The two zeros are equal, and -0.0 is the least of them. */
            *out = (signbit(a) != 0) == (fn == MATH_MIN) ? a : b;
        } else {
            *out = (a < b) == (fn == MATH_MIN) ? a : b;
        }
        return true;
    case MATH_ABS:
        *out = fabs(a);
        return true;
    case MATH_SIGN:
        *out = a > 0 ? 1.0 : a < 0 ? -1.0 : a;
        return true;
    case MATH_FLOOR:
        *out = floor(a);
        return true;
    case MATH_CEIL:
        *out = ceil(a);
        return true;
    case MATH_ROUND:
        *out = round(a);
        return true;
    case MATH_TRUNC:
        *out = trunc(a);
        return true;
    case MATH_SQRT:
        *out = sqrt(a);
        return true;
    case MATH_REM:
        *out = fmod(a, b);
        return true;
    default:
        return false;
    }
}
