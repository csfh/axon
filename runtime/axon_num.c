/*
 * runtime/axon_num.c - Numbers as text and back.
 *
 * A float is written with the fewest digits that are read as the same float again, and of those
 * with the ones nearest to it. Both ways take one or a few multiplications with the first 128
 * bits of a power of ten, which has been shown to be enough for every float: Giulietti, "The
 * Schubfach way to render doubles", and Lemire, "Number parsing at a gigabyte per second".
 */

#include "axon_internal.h"
#include "axon_num_powers.h"

#include <float.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

__extension__ typedef unsigned __int128 wide_t;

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
    10000000000000000000u,
};

/* ---- Whole numbers ---- */

static inline void put_pair(char *to, uint32_t pair) {
    static const char pairs[] = "00010203040506070809101112131415161718192021222324252627282930313233"
                                "34353637383940414243444546474849505152535455565758596061626364656667"
                                "6869707172737475767778798081828384858687888990919293949596979899";
    memcpy(to, pairs + 2 * (size_t)pair, 2);
}

size_t axon_num_digits(uint64_t val) {
    /* log10(2) is about 1233 / 4096: this is the number of digits, or one less. */
    size_t bits = 64 - (size_t)__builtin_clzll(val | 1);
    size_t less = bits * 1233 >> 12;
    return less + (val >= tens[less]) + (val == 0);
}

static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__, "eight_digits() needs little endian");

/* The digits of a number below 10^8, the first one in the lowest byte. */
static inline uint64_t eight_digits(uint32_t val) {
    /* Each part is split in two, all of them with one multiplication: by 10^4, 10^2, and 10. */
    uint64_t v = val / 10000 | (uint64_t)(val % 10000) << 32;
    uint64_t top = (v * 5243 >> 19) & UINT64_C(0x0000007F0000007F);
    v = top | (v - top * 100) << 16;
    top = (v * 103 >> 10) & UINT64_C(0x000F000F000F000F);
    return top | (v - top * 10) << 8;
}

static constexpr uint64_t ZEROS = UINT64_C(0x3030303030303030);

static inline void put_eight(char *to, uint32_t val) {
    uint64_t text = eight_digits(val) | ZEROS;
    memcpy(to, &text, sizeof text);
}

void axon_num_put(char *to, uint64_t val, size_t n) {
    static constexpr uint32_t EIGHT = 100000000;
    for (; n >= 8; val /= EIGHT) {
        n -= 8;
        put_eight(to + n, (uint32_t)(val % EIGHT));
    }
    for (; n > 1; val /= 100) {
        n -= 2;
        put_pair(to + n, (uint32_t)(val % 100));
    }
    if (n == 1) {
        to[0] = (char)('0' + val);
    }
}

/* Writes a number below 10^8, and then as many zeros as make it 8 characters. */
static inline size_t put_first(char *to, uint32_t val) {
    uint64_t digits = eight_digits(val);
    int zeros = __builtin_ctzll(digits | UINT64_C(1) << 56) / 8; /* one digit is left of 0 */
    uint64_t text = (digits | ZEROS) >> 8 * zeros;
    memcpy(to, &text, sizeof text);
    return 8 - (size_t)zeros;
}

size_t axon_num_ui64(char *to, uint64_t val) {
    static constexpr uint32_t EIGHT = 100000000;
    if (val < EIGHT) {
        return put_first(to, (uint32_t)val);
    }
    uint64_t top = val / EIGHT;
    size_t n = top < EIGHT ? put_first(to, (uint32_t)top) : axon_num_ui64(to, top);
    put_eight(to + n, (uint32_t)(val - top * EIGHT));
    return n + 8;
}

size_t axon_num_i64(char *to, int64_t val) {
    if (val >= 0) {
        return axon_num_ui64(to, (uint64_t)val);
    }
    to[0] = '-';
    return 1 + axon_num_ui64(to + 1, -(uint64_t)val);
}

/* ---- Digits of floats ---- */

/* floor(log2(10^k)), for all k in `powers`. */
static int log2_of_ten(int k) {
    return (int)(((int64_t)k * 1741647) >> 19);
}

/* The whole part of `x * 10^k / 2^r`, where 2^r makes the power a number of 128 bits, with its
 * lowest bit set if anything was cut off. */
static uint64_t scale(int k, uint64_t x) {
    const uint64_t *ten = powers[k - POWER_MIN];
    bool cut = k < 0 || k > POWER_EXACT_MAX;
    wide_t low = (wide_t)(ten[1] + cut) * x; /* its lower half is never all ones */
    wide_t high = (wide_t)ten[0] * x + (uint64_t)(low >> 64);
    return (uint64_t)(high >> 64) | ((uint64_t)high > 1);
}

/* `digits * 10^*power` is the shortest number that is read as `val`, which is above 0. */
static uint64_t shortest(double val, bool is_f32, int *power) {
    int bits = is_f32 ? FLT_MANT_DIG - 1 : DBL_MANT_DIG - 1;
    int bias = is_f32 ? FLT_MAX_EXP - 1 : DBL_MAX_EXP - 1;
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
    /* The next float below is only half as far away as the one above if `m` is the least that
     * one of this exponent has. */
    bool narrow = m == 0 && e > 1;
    if (e > 0) {
        m |= UINT64_C(1) << bits;
    } else {
        e = 1;
    }
    e -= bias + bits; /* val = m * 2^e */

    /* All in quarters of 10^k: `val` and how far to both sides a number is read as it. */
    int k = (int)(((int64_t)e * 1262611 - (narrow ? 524031 : 0)) >> 22);
    int up = e + log2_of_ten(-k) + 1;
    uint64_t odd = m & 1; /* a number right in the middle is read as the even neighbour */
    uint64_t here = scale(-k, (4 * m) << up);
    uint64_t least = scale(-k, (4 * m - 2 + narrow) << up) + odd;
    uint64_t most = scale(-k, (4 * m + 2) << up) - odd;

    uint64_t digits = here / 4;
    if (digits >= 10) {
        uint64_t fewer = digits / 10;
        bool below = least <= 40 * fewer;
        bool above = 40 * fewer + 40 <= most;
        if (below != above) {
            *power = k + 1;
            return fewer + above;
        }
    }
    *power = k;
    bool below = least <= 4 * digits;
    bool above = 4 * digits + 4 <= most;
    if (below != above) {
        return digits + above;
    }
    uint64_t middle = 4 * digits + 2;
    return digits + (here > middle || (here == middle && (digits & 1) != 0));
}

void axon_num_shortest(double val, bool is_f32, uint64_t *digits, int *power) {
    uint64_t d = shortest(val, is_f32, power);
    for (; d % 10000 == 0; *power += 4) {
        d /= 10000;
    }
    for (; d % 10 == 0; ++*power) {
        d /= 10;
    }
    *digits = d;
    *power += (int)axon_num_digits(d) - 1; /* that of the first digit */
}

size_t axon_num_float(char *to, double val, bool is_f32) {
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
        return (size_t)(at - to) + axon_num_ui64(at, (uint64_t)val);
    }
    uint64_t digits = 0;
    int power = 0;
    axon_num_shortest(val, is_f32, &digits, &power);
    int count = (int)axon_num_digits(digits);
    if (power < -4 || power >= limit) {
        /* d.ddde+dd */
        axon_num_put(at + 1, digits, (size_t)count);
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
        axon_num_put(at + 1 - power, digits, (size_t)count);
        return (size_t)(at - to) + (size_t)(1 - power + count);
    }
    /* It is not whole, so there are digits after the point. */
    axon_num_put(at + 1, digits, (size_t)count);
    memmove(at, at + 1, (size_t)power + 1);
    at[power + 1] = '.';
    return (size_t)(at - to) + (size_t)count + 1;
}

/* ---- Reading ---- */

bool axon_num_read(uint64_t digits, int power, double *out) {
    static const double exact[] = {1e0,  1e1,  1e2,  1e3,  1e4,  1e5,  1e6,  1e7,
                                   1e8,  1e9,  1e10, 1e11, 1e12, 1e13, 1e14, 1e15,
                                   1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22};
    int size = power < 0 ? -power : power;
    if (digits <= UINT64_C(1) << DBL_MANT_DIG && size < (int)(sizeof exact / sizeof exact[0])) {
        /* Both are exact, so the result is rounded once. */
        *out = power < 0 ? (double)digits / exact[size] : (double)digits * exact[size];
        return true;
    }
    if (digits == 0 || power < POWER_MIN || power > DBL_MAX_10_EXP) {
        return false;
    }
    /* The first bits of the product: 53 for the result, one to round it, and one more, since
     * the highest may not be set. The rest only counts where those below them are all ones. */
    static constexpr int BELOW = 64 - DBL_MANT_DIG - 2;
    const uint64_t *ten = powers[power - POWER_MIN];
    int up = __builtin_clzll(digits);
    wide_t product = (wide_t)(digits << up) * ten[0];
    if (((uint64_t)(product >> 64) & ((1u << BELOW) - 1)) == (1u << BELOW) - 1) {
        product += (uint64_t)(((wide_t)(digits << up) * ten[1]) >> 64);
        if ((uint64_t)product == UINT64_MAX && (power < 0 || power > POWER_EXACT_MAX)) {
            return false;
        }
    }
    uint64_t high = (uint64_t)(product >> 64);
    uint64_t low = (uint64_t)product;
    int top = (int)(high >> 63);
    int drop = top + BELOW;
    uint64_t m = high >> drop;
    int e = log2_of_ten(power) + 63 + top - up + DBL_MAX_EXP - 1;
    if (e <= 0 || e >= 2 * DBL_MAX_EXP - 2) {
        return false; /* tiny, or as large as it gets */
    }
    /* Exactly between two doubles, which only small powers can give, the even one is right. */
    if (low <= 1 && power >= -4 && power <= 23 && (m & 3) == 1 && m << drop == high) {
        m--;
    }
    m = (m + (m & 1)) >> 1;
    /* Adding the first bit of `m`, or the one above it, goes into the exponent. */
    uint64_t word = ((uint64_t)(e - 1) << (DBL_MANT_DIG - 1)) + m;
    memcpy(out, &word, sizeof word);
    return true;
}
