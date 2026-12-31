/*
 * tests/unit/types/mathfn.c - Unit tests for src/types/mathfn.c.
 */

#include "types/mathfn.h"

#include <math.h>
#include <string.h>

#include "test.h"

static void test_rows(void) {
    CHECK(mathfn_get(MATH_FN_COUNT) == nullptr);
    CHECK(mathfn_find(STR("math_")) == MATH_FN_COUNT);
    CHECK(mathfn_find(STR("math_nothing")) == MATH_FN_COUNT);
    CHECK(mathfn_find(STR("sqrt")) == MATH_FN_COUNT);
    CHECK(mathfn_find(STR("math_atan")) == MATH_ATAN);
    CHECK(mathfn_find(STR("math_atan2")) == MATH_ATAN2);
    for (uint8_t i = 0; i < MATH_FN_COUNT; i++) {
        math_fn_t fn = (math_fn_t)i;
        const mathfn_t *row = mathfn_get(fn);
        REQUIRE(row != nullptr && row->name != nullptr);
        char name[32];
        int len = snprintf(name, sizeof name, "math_%s", row->name);
        CHECK(mathfn_find((str_t){.ptr = name, .len = (size_t)len}) == fn);
        CHECK(row->nargs == 1 || row->nargs == 2);
        CHECK(row->intrinsic == nullptr || row->libm == nullptr);
        CHECK(mathfn_takes(row, TYPE_F32) && mathfn_takes(row, TYPE_F64));
        CHECK(mathfn_takes(row, TYPE_I8) == row->ints);
        CHECK(!mathfn_takes(row, TYPE_STR) && !mathfn_takes(row, TYPE_BOOL));
        CHECK(mathfn_result(fn, TYPE_F32) == (fn == MATH_IS_NAN ? TYPE_BOOL : TYPE_F32));
    }
}

/* Exactly `want`: the same zero, and NaN is NaN. */
static bool gives(math_fn_t fn, double a, double b, double want) {
    double got = 0;
    if (!mathfn_eval_float(fn, a, b, &got)) {
        return false;
    }
    return isnan(want) ? isnan(got) : got == want && signbit(got) == signbit(want);
}

/* These have to agree with tests/golden/run/std_math.axon, where compiled code does it. */
static void test_eval(void) {
    CHECK(gives(MATH_MIN, 1.5, 2.5, 1.5) && gives(MATH_MAX, 1.5, 2.5, 2.5));
    CHECK(gives(MATH_MIN, 0.0, -0.0, -0.0) && gives(MATH_MIN, -0.0, 0.0, -0.0));
    CHECK(gives(MATH_MAX, 0.0, -0.0, 0.0) && gives(MATH_MAX, -0.0, 0.0, 0.0));
    CHECK(gives(MATH_MIN, NAN, 1.0, NAN) && gives(MATH_MIN, 1.0, NAN, NAN));
    CHECK(gives(MATH_MAX, NAN, 1.0, NAN) && gives(MATH_MAX, 1.0, NAN, NAN));
    CHECK(gives(MATH_ABS, -2.5, 0, 2.5) && gives(MATH_ABS, -0.0, 0, 0.0));
    CHECK(gives(MATH_SIGN, -2.5, 0, -1.0) && gives(MATH_SIGN, 0.1, 0, 1.0));
    CHECK(gives(MATH_SIGN, -0.0, 0, -0.0) && gives(MATH_SIGN, NAN, 0, NAN));
    CHECK(gives(MATH_FLOOR, -2.5, 0, -3.0) && gives(MATH_CEIL, -2.5, 0, -2.0));
    CHECK(gives(MATH_ROUND, -2.5, 0, -3.0) && gives(MATH_ROUND, 2.5, 0, 3.0));
    CHECK(gives(MATH_ROUND, 0.49999999999999994, 0, 0.0));
    CHECK(gives(MATH_TRUNC, -2.5, 0, -2.0) && gives(MATH_TRUNC, -0.5, 0, -0.0));
    CHECK(gives(MATH_SQRT, 9.0, 0, 3.0) && gives(MATH_SQRT, -1.0, 0, NAN));
    CHECK(gives(MATH_REM, -7.5, 2.0, -1.5) && gives(MATH_REM, 7.5, -2.0, 1.5));
    double out = 0;
    CHECK(!mathfn_eval_float(MATH_SIN, 1.0, 0, &out));
    CHECK(!mathfn_eval_float(MATH_POW, 2.0, 2.0, &out));
}

int main(void) {
    RUN(test_rows);
    RUN(test_eval);
    return test_failures != 0;
}
