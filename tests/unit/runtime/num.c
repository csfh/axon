/*
 * tests/unit/runtime/num.c - Unit tests for runtime/axon_num.c.
 *
 * Numbers of all sizes are written and read, and the C library has to agree.
 */

#include <float.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "test.h"
#include "axon_internal.h"

static constexpr uint32_t ROUNDS = 40000;

static uint64_t state = 1;

static uint64_t next_random(void) {
    state = state * 6364136223846793005u + 1442695040888963407u;
    return state ^ (state >> 29);
}

/* Any double above 0, or one of the kind that programs have. */
static double next_float(uint32_t kind) {
    uint64_t r = next_random();
    double val = 0;
    switch (kind % 6) {
    case 0:
        r &= INT64_MAX;
        memcpy(&val, &r, sizeof val);
        return isfinite(val) ? val : 1;
    case 1:
        return (double)(r % 100000000) * 0.01;
    case 2:
        return (double)(r >> 11) / (double)(UINT64_C(1) << next_random() % 60);
    case 3:
        return (double)(r >> next_random() % 64);
    case 4: /* 2^n, which is closer to the number below it than to the one above */
        return ldexp(1, (int)(r % 300) - 150);
    default:
        return pow(10, (double)(int)(r % 60) - 30) * (double)(1 + next_random() % 9);
    }
}

static bool same(const char *text, double val, bool is_f32) {
    return is_f32 ? strtof(text, nullptr) == (float)val : strtod(text, nullptr) == val;
}

/* `val` is above 0: the text is read as it, and none with a digit less is. */
static bool writes(double val, bool is_f32) {
    char text[AXON_NUM_ROOM + 1];
    char less[64];
    size_t n = axon_num_float(text, val, is_f32);
    text[n] = '\0';
    if (n > AXON_NUM_ROOM || !same(text, val, is_f32)) {
        return false;
    }
    /* Whole numbers are written in full. */
    int most = is_f32 ? FLT_DECIMAL_DIG : DBL_DECIMAL_DIG;
    if (val < (is_f32 ? 1e9 : 1e17) && val == floor(val)) {
        return n == (size_t)snprintf(less, sizeof less, "%.0f", val) && strcmp(text, less) == 0;
    }
    uint64_t digits = 0;
    int power = 0;
    axon_num_shortest(val, is_f32, &digits, &power);
    int count = (int)axon_num_digits(digits);
    if (digits % 10 == 0 || count > most) {
        return false;
    }
    /* Of those with as many digits it is the nearest, if that one is read as `val`. */
    snprintf(less, sizeof less, "%.*e", count - 1, val);
    if (same(less, val, is_f32) &&
        strtod(less, nullptr) != (snprintf(text, sizeof text, "%llue%d", (unsigned long long)digits,
                                           power - count + 1),
                                  strtod(text, nullptr))) {
        return false;
    }
    if (count == 1) {
        return true;
    }
    /* The two that are next to it. */
    snprintf(less, sizeof less, "%llue%d", (unsigned long long)(digits / 10), power - count + 2);
    if (same(less, val, is_f32)) {
        return false;
    }
    snprintf(less, sizeof less, "%llue%d", (unsigned long long)(digits / 10 + 1),
             power - count + 2);
    return !same(less, val, is_f32);
}

static bool gives(double val, bool is_f32, const char *want) {
    char text[AXON_NUM_ROOM];
    size_t n = axon_num_float(text, val, is_f32);
    return n == strlen(want) && memcmp(text, want, n) == 0;
}

static void test_integers(void) {
    char text[AXON_NUM_ROOM];
    char want[64];
    bool ok = true;
    for (uint32_t i = 0; i < ROUNDS; i++) {
        uint64_t val = next_random() >> next_random() % 64;
        size_t n = axon_num_ui64(text, val);
        ok &= n == (size_t)snprintf(want, sizeof want, "%llu", (unsigned long long)val) &&
              memcmp(text, want, n) == 0 && axon_num_digits(val) == n;
        n = axon_num_i64(text, -(int64_t)(val >> 1));
        ok &= n == (size_t)snprintf(want, sizeof want, "%lld", -(long long)(val >> 1)) &&
              memcmp(text, want, n) == 0;
    }
    CHECK(ok);
    CHECK(axon_num_i64(text, INT64_MIN) == 20 && memcmp(text, "-9223372036854775808", 20) == 0);
    CHECK(axon_num_ui64(text, UINT64_MAX) == 20 && memcmp(text, "18446744073709551615", 20) == 0);
    CHECK(axon_num_ui64(text, 0) == 1 && text[0] == '0');
}

static void test_floats(void) {
    bool ok = true;
    for (uint32_t i = 0; i < ROUNDS; i++) {
        double val = next_float(i);
        ok &= val == 0 || writes(val, false);
        float less = (float)val;
        ok &= less == 0 || isinf(less) || writes((double)less, true);
    }
    CHECK(ok);
    /* 2^n, which is closer to the number below it than to the one above */
    for (int e = -1074; e < 1024; e++) {
        ok &= writes(ldexp(1, e), false) && (e < -149 || e > 127 || writes(ldexp(1, e), true));
    }
    CHECK(ok);
    static const struct {
        double val;
        const char *f64;
        const char *f32;
    } special[] = {
        {0.0, "0", "0"},
        {-0.0, "-0", "-0"},
        {(double)INFINITY, "inf", "inf"},
        {-(double)INFINITY, "-inf", "-inf"},
        {(double)NAN, "nan", "nan"},
        {-(double)NAN, "nan", "nan"},
        {0.1, "0.1", "0.1"},
        {-9.5, "-9.5", "-9.5"},
        {1.0 / 3.0, "0.3333333333333333", "0.33333334"},
        {0.1 + 0.2, "0.30000000000000004", "0.3"},
        {1e-4, "0.0001", "0.0001"},
        {1e-5, "1e-05", "1e-05"},
        {1.25e-7, "1.25e-07", "1.25e-07"},
        {123456789, "123456789", "123456792"},
        {999999999.5, "999999999.5", "1e+09"},
        {16777216, "16777216", "16777216"},
        {72057594037927936, "72057594037927936", "7.2057594e+16"},
        {1e16, "10000000000000000", "1e+16"},
        {1e17, "1e+17", "1e+17"},
        {1e23, "1e+23", "1e+23"},
        {5.684341886080802e-14, "5.684341886080802e-14", "5.684342e-14"},
        {5e-324, "5e-324", "0"},
        {DBL_MIN, "2.2250738585072014e-308", "0"},
        {DBL_MAX, "1.7976931348623157e+308", "inf"},
        {(double)FLT_MAX, "3.4028234663852886e+38", "3.4028235e+38"},
        {(double)FLT_MIN, "1.1754943508222875e-38", "1.1754944e-38"},
    };
    for (size_t i = 0; i < sizeof special / sizeof special[0]; i++) {
        CHECK(gives(special[i].val, false, special[i].f64));
        CHECK(gives((double)(float)special[i].val, true, special[i].f32));
    }
}

static bool reads(const char *text) {
    double got = 0;
    double want = strtod(text, nullptr);
    bool ok = axon_str_parse_float(text, (int64_t)strlen(text), &got);
    return isfinite(want) ? ok && memcmp(&got, &want, sizeof got) == 0 : !ok;
}

static void test_reading(void) {
    bool ok = true;
    char text[64];
    for (uint32_t i = 0; i < ROUNDS; i++) {
        double val = next_float(i);
        snprintf(text, sizeof text, "%.*g", 1 + (int)(next_random() % 19), i % 2 == 0 ? val : -val);
        ok &= reads(text);
        snprintf(text, sizeof text, "%llue%d", (unsigned long long)next_random(),
                 (int)(next_random() % 60) - 40);
        ok &= reads(text);
        snprintf(text, sizeof text, "%llue%d", (unsigned long long)next_random() >> i % 64,
                 (int)(next_random() % 700) - 370);
        ok &= reads(text);
        /* Halfway between two doubles, and just beside that. */
        unsigned long long half = (UINT64_C(1) << 53) + 2 * (next_random() % 1000) + 1;
        snprintf(text, sizeof text, "%llu.%s", half, i % 3 == 0 ? "0" : i % 3 == 1 ? "1" : "");
        ok &= reads(text);
    }
    CHECK(ok);
}

int main(void) {
    RUN(test_integers);
    RUN(test_floats);
    RUN(test_reading);
    return test_failures != 0;
}
