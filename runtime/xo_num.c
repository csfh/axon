/*
 * runtime/xo_num.c - Numbers as text and back.
 *
 * A float is written with the fewest digits that are read as the same float again. A float is `m * 2^e` with a whole number `m`. Its first digits are the whole part of
 * `val * 10^k` for the right `k`, which is `m * 5^k * 2^(e + k)`. For most numbers that product
 * has less than 192 bits, so it can be computed exactly, and with it how to round. Those that
 * are too large or too small for this are left to the C library.
 */

#include "xo_internal.h"

#include <float.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

__extension__ typedef unsigned __int128 wide_t;

/* The powers of five that fit in 64 bits. */
static constexpr int FIVES = 28;
static const uint64_t fives[FIVES] = {
    1u,
    5u,
    25u,
    125u,
    625u,
    3125u,
    15625u,
    78125u,
    390625u,
    1953125u,
    9765625u,
    48828125u,
    244140625u,
    1220703125u,
    6103515625u,
    30517578125u,
    152587890625u,
    762939453125u,
    3814697265625u,
    19073486328125u,
    95367431640625u,
    476837158203125u,
    2384185791015625u,
    11920928955078125u,
    59604644775390625u,
    298023223876953125u,
    1490116119384765625u,
    7450580596923828125u,
};

static const uint64_t tens[] = {
    1u,
    10u,
    100u,
    1000u,
    10000u,
    100000u,
    1000000u,
    10000000u,
    100000000u,
    1000000000u,
    10000000000u,
    100000000000u,
    1000000000000u,
    10000000000000u,
    100000000000000u,
    1000000000000000u,
    10000000000000000u,
    100000000000000000u,
    1000000000000000000u,
};

/* ---- Whole numbers ---- */

static void put_pair(char *to, uint32_t pair) {
    static const char pairs[] = "00010203040506070809101112131415161718192021222324252627282930313233"
                                "34353637383940414243444546474849505152535455565758596061626364656667"
                                "6869707172737475767778798081828384858687888990919293949596979899";
    memcpy(to, pairs + 2 * (size_t)pair, 2);
}

size_t xo_num_digits(uint64_t val) {
    size_t n = 1;
    for (; val >= 10000; val /= 10000) {
        n += 4;
    }
    return n + (val >= 10) + (val >= 100) + (val >= 1000);
}

void xo_num_put(char *to, uint64_t val, size_t n) {
    while (n > 2) {
        n -= 2;
        put_pair(to + n, (uint32_t)(val % 100));
        val /= 100;
    }
    if (n == 2) {
        put_pair(to, (uint32_t)val);
    } else {
        to[0] = (char)('0' + val);
    }
}

size_t xo_num_ui64(char *to, uint64_t val) {
    size_t n = xo_num_digits(val);
    xo_num_put(to, val, n);
    return n;
}

size_t xo_num_i64(char *to, int64_t val) {
    if (val >= 0) {
        return xo_num_ui64(to, (uint64_t)val);
    }
    to[0] = '-';
    return 1 + xo_num_ui64(to + 1, -(uint64_t)val);
}

/* ---- Digits of floats ---- */

/* A float above 0, `m * 2^e`. The next one below it is only half as far away as the next one
 * above if `m` is the least that a float of this exponent has (`narrow`). */
typedef struct {
    uint64_t m;
    int e;
    bool narrow;
} parts_t;

static parts_t take_apart(double val, bool is_f32) {
    int bits = is_f32 ? FLT_MANT_DIG - 1 : DBL_MANT_DIG - 1;
    int bias = is_f32 ? 127 : 1023;
    uint64_t word = 0;
    if (is_f32) {
        float f = (float)val;
        uint32_t half = 0;
        memcpy(&half, &f, sizeof half);
        word = half;
    } else {
        memcpy(&word, &val, sizeof word);
    }
    uint64_t m = word & ((UINT64_C(1) << bits) - 1);
    int e = (int)(word >> bits);
    if (e == 0) {
        return (parts_t){.m = m, .e = 1 - bias - bits};
    }
    return (parts_t){
        .m = m | UINT64_C(1) << bits, .e = e - bias - bits, .narrow = m == 0 && e > 1};
}

/* The nearest whole number to `val * 10^k`, and whether it is closer to `val` than to any other
 * float. False if this takes numbers that are too large. */
static bool scale_up(parts_t val, int k, uint64_t *near, bool *reads_back) {
    if (k > 2 * (FIVES - 1)) {
        return false;
    }
    uint64_t f0 = fives[k < FIVES ? k : FIVES - 1];
    uint64_t f1 = fives[k < FIVES ? 0 : k - (FIVES - 1)];
    wide_t t = (wide_t)val.m * f0;
    wide_t low = (wide_t)(uint64_t)t * f1;
    wide_t high = (wide_t)(uint64_t)(t >> 64) * f1 + (uint64_t)(low >> 64);
    uint64_t p[4] = {(uint64_t)low, (uint64_t)high, (uint64_t)(high >> 64), 0};
    int shift = -(val.e + k);
    if (shift <= 0) {
        if (p[1] != 0 || p[2] != 0 || shift <= -64 || p[0] >> (63 + shift) > 1) {
            return false;
        }
        *near = p[0] << -shift;
        *reads_back = true;
        return true;
    }
    if (shift >= 192) {
        return false;
    }
    /* The bits from `shift` on are the whole part, and those below the rest. */
    int at = shift / 64;
    int bit = shift % 64;
    uint64_t whole = p[at] >> bit | (bit > 0 ? p[at + 1] << (64 - bit) : 0);
    p[at] &= (UINT64_C(1) << bit) - 1;
    for (int i = at + 1; i < 3; i++) {
        p[i] = 0;
    }
    int half_at = (shift - 1) / 64;
    uint64_t half = UINT64_C(1) << ((shift - 1) % 64);
    bool above = (p[half_at] & half) != 0;
    bool exact_half = above && p[half_at] == half && (half_at < 1 || p[0] == 0) &&
                      (half_at < 2 || p[1] == 0);
    bool up = above && (!exact_half || (whole & 1) != 0);
    *near = whole + up;
    if (up) {
        /* How far it is up to the next whole number: 2^shift less the rest. */
        uint64_t borrow = 0;
        for (int i = 0; i < 3; i++) {
            uint64_t from = i == at ? UINT64_C(1) << bit : 0;
            uint64_t less = from - p[i];
            uint64_t next = (from < p[i]) | (less < borrow);
            p[i] = less - borrow;
            borrow = next;
        }
    }
    /* Halfway to the next float is 5^k / 2 away in this scale. */
    wide_t far = (wide_t)p[1] << 64 | p[0];
    wide_t limit = (wide_t)f0 * f1;
    int times = val.narrow && !up ? 2 : 1;
    *reads_back = p[2] == 0 && far >> (127 - times) == 0 && far << times < limit;
    return true;
}

/* The same for `val / 10^k`, a number of less than 128 bits. */
static bool scale_down(parts_t val, int k, uint64_t *near, bool *reads_back) {
    int shift = val.e - k;
    if (k >= FIVES || val.e > 127 - DBL_MANT_DIG || shift < -64) {
        return false;
    }
    wide_t top = (wide_t)val.m << (shift > 0 ? shift : 0);
    wide_t by = (wide_t)fives[k] << (shift < 0 ? -shift : 0);
    wide_t whole = top / by;
    wide_t twice = (top - whole * by) * 2;
    if (whole >> 63 != 0) {
        return false;
    }
    *near = (uint64_t)whole + (twice > by || (twice == by && (whole & 1) != 0));
    if (val.e < 0) {
        *reads_back = twice == 0; /* the next float is less than 1 away */
        return true;
    }
    wide_t exact = (wide_t)val.m << val.e;
    wide_t back = (wide_t)*near * fives[k] << k;
    bool below = back < exact;
    wide_t far = (below ? exact - back : back - exact) * (val.narrow && below ? 4 : 2);
    wide_t step = (wide_t)1 << val.e;
    *reads_back = far < step || (far == step && (val.m & 1) == 0);
    return true;
}

/*
 * The first `n` digits of `val`, rounded to the nearest, and the power of ten of the first.
 * False if the C library has to do it.
 */
static bool round_to(parts_t val, int n, uint64_t *digits, int *power, bool *reads_back) {
    int log2 = 63 - __builtin_clzll(val.m) + val.e;
    /* That of 2^log2, or one less, but never more. */
    int log10 = log2 < 0 ? log2 * 78914 / (1 << 18) - 1 : log2 * 78913 / (1 << 18);
    for (;; log10++) {
        int k = n - 1 - log10;
        if (!(k >= 0 ? scale_up(val, k, digits, reads_back)
                     : scale_down(val, -k, digits, reads_back))) {
            return false;
        }
        if (*digits < tens[n]) {
            *power = log10;
            return true;
        }
    }
}

/* The same from the C library, which can do it for all numbers. */
static void round_slowly(double val, int n, uint64_t *digits, int *power) {
    char text[XO_NUM_ROOM];
    snprintf(text, sizeof text, "%.*e", n - 1, val);
    const char *at = text;
    *digits = 0;
    for (; *at != 'e'; at++) {
        if (*at >= '0' && *at <= '9') {
            *digits = *digits * 10 + (uint64_t)(*at - '0');
        }
    }
    *power = (int)strtol(at + 1, nullptr, 10);
}

/* Whether reading these `n` digits gives `val` again, which an f32 is rounded to from an f64. */
static bool gives(uint64_t digits, int n, int power, double val, bool is_f32) {
    char text[XO_NUM_ROOM];
    snprintf(text, sizeof text, "%" PRIu64 "e%d", digits, power - n + 1);
    double read = strtod(text, nullptr);
    return is_f32 ? (float)read == (float)val : read == val;
}

/* For the numbers that round_to() cannot do. */
static void shortest_slowly(double val, bool is_f32, bool narrow, uint64_t *digits, int *power) {
    bool tiny = val < (is_f32 ? (double)FLT_MIN : DBL_MIN);
    int few = tiny ? 1 : is_f32 ? FLT_DIG : DBL_DIG;
    int most = is_f32 ? FLT_DECIMAL_DIG : DBL_DECIMAL_DIG;
    int bits = is_f32 ? FLT_MANT_DIG : DBL_MANT_DIG;
    uint64_t all = 0;
    int all_power = 0;
    round_slowly(val, most, &all, &all_power);
    for (int n = few; n < most; n++) {
        /* What is read as `val` is at most val / 2^bits away, unless `val` is tiny. */
        uint64_t below = all % tens[most - n];
        uint64_t above = tens[most - n] - below;
        if (!tiny && (below < above ? below : above) > (all >> (bits - 1)) + 1) {
            continue;
        }
        round_slowly(val, n, digits, power);
        if (gives(*digits, n, *power, val, is_f32)) {
            return;
        }
        if (narrow && *digits + 1 < tens[n] && gives(*digits + 1, n, *power, val, is_f32)) {
            ++*digits;
            return;
        }
    }
    *digits = all;
    *power = all_power;
}

void xo_num_shortest(double val, bool is_f32, uint64_t *digits, int *power) {
    parts_t parts = take_apart(val, is_f32);
    /* All numbers of so few digits can be told apart, if they are not tiny. */
    int few = is_f32 ? FLT_DIG : DBL_DIG;
    int most = is_f32 ? FLT_DECIMAL_DIG : DBL_DECIMAL_DIG;
    for (int n = few; n <= most; n++) {
        bool reads_back = false;
        if (val < (is_f32 ? (double)FLT_MIN : DBL_MIN) ||
            !round_to(parts, n, digits, power, &reads_back)) {
            shortest_slowly(val, is_f32, parts.narrow, digits, power);
            break;
        }
        if (reads_back) {
            break;
        }
        /* There is more room above such a number, where the second nearest may be. */
        if (parts.narrow && n < most && *digits + 1 < tens[n] &&
            gives(*digits + 1, n, *power, val, is_f32)) {
            ++*digits;
            break;
        }
    }
    while (*digits % 10000 == 0) {
        *digits /= 10000;
    }
    while (*digits % 10 == 0) {
        *digits /= 10;
    }
}

size_t xo_num_float(char *to, double val, bool is_f32) {
    if (val != val) {
        memcpy(to, "nan", 3); /* its sign says nothing, and depends on how code was compiled */
        return 3;
    }
    char *at = to;
    if (signbit(val)) {
        *at++ = '-';
        val = -val;
    }
    if (val > DBL_MAX) {
        memcpy(at, "inf", 3);
        return (size_t)(at - to) + 3;
    }
    /* From here on there is an exponent. Whole numbers below are written in full. */
    int limit = is_f32 ? FLT_DECIMAL_DIG : DBL_DECIMAL_DIG;
    if (val < (double)tens[limit] && val == (double)(uint64_t)val) {
        return (size_t)(at - to) + xo_num_ui64(at, (uint64_t)val);
    }
    uint64_t digits = 0;
    int power = 0;
    xo_num_shortest(val, is_f32, &digits, &power);
    int count = (int)xo_num_digits(digits);
    if (power < -4 || power >= limit) {
        /* d.ddde+dd */
        xo_num_put(at + 1, digits, (size_t)count);
        at[0] = at[1];
        at[1] = '.';
        at += count > 1 ? count + 1 : 1;
        *at++ = 'e';
        *at++ = power < 0 ? '-' : '+';
        uint32_t size = (uint32_t)(power < 0 ? -power : power);
        if (size >= 100) {
            *at++ = (char)('0' + size / 100);
        }
        put_pair(at, size % 100);
        return (size_t)(at - to) + 2;
    }
    if (power < 0) {
        memcpy(at, "0.000", 5);
        xo_num_put(at + 1 - power, digits, (size_t)count);
        return (size_t)(at - to) + (size_t)(1 - power + count);
    }
    /* It is not whole, so there are digits after the point. */
    xo_num_put(at + 1, digits, (size_t)count);
    memmove(at, at + 1, (size_t)power + 1);
    at[power + 1] = '.';
    return (size_t)(at - to) + (size_t)count + 1;
}

/* ---- Reading ---- */

bool xo_num_read(uint64_t digits, int power, double *out) {
    static const double exact[] = {1e0,  1e1,  1e2,  1e3,  1e4,  1e5,  1e6,  1e7,
                                   1e8,  1e9,  1e10, 1e11, 1e12, 1e13, 1e14, 1e15,
                                   1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22};
    int size = power < 0 ? -power : power;
    if (digits <= UINT64_C(1) << DBL_MANT_DIG && size < (int)(sizeof exact / sizeof exact[0])) {
        /* Both are exact, so the result is rounded once. */
        *out = power < 0 ? (double)digits / exact[size] : (double)digits * exact[size];
        return true;
    }
    if (power >= 0 || size >= FIVES || digits == 0) {
        return false;
    }
    /* digits / 5^size with at least 64 bits, of which those after the first 53 round it. */
    int up = __builtin_clzll(digits);
    wide_t top = (wide_t)(digits << up) << 64;
    wide_t bits = top / fives[size];
    bool rest = bits * fives[size] != top;
    int drop = 128 - __builtin_clzll((uint64_t)(bits >> 64)) - DBL_MANT_DIG;
    uint64_t m = (uint64_t)(bits >> drop);
    wide_t below = bits & (((wide_t)1 << drop) - 1);
    wide_t half = (wide_t)1 << (drop - 1);
    m += below > half || (below == half && (rest || (m & 1) != 0));
    /* 2^(drop - 64 - up - size), which is far from the ends of what a double can be. */
    uint64_t scale = (uint64_t)(1023 + drop - 64 - up - size) << (DBL_MANT_DIG - 1);
    double by = 0;
    memcpy(&by, &scale, sizeof by);
    *out = (double)m * by;
    return true;
}
