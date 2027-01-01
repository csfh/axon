/*
 * runtime/axon_encode.c - `std/encode`: base64 and hex (RFC 4648), and "%20" as in URLs.
 */

#include "axon_internal.h"
#include "http/http.h"

#include <stdio.h>
#include <string.h>

#if defined(__x86_64__)
#include <immintrin.h>
#endif

static const char BASE64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
static const char BASE64_URL[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

/* What a character stands for, those of both alphabets, or NOT_BASE64. */
static constexpr uint8_t NOT_BASE64 = 0xFF;
static const uint8_t BASE64_VALUES[128] = {
    255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
    255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,
    255, 255, 255, 255, 255, 255, 255, 255, 255, 255, 255,  62, 255,  62, 255,  63,
     52,  53,  54,  55,  56,  57,  58,  59,  60,  61, 255, 255, 255, 255, 255, 255,
    255,   0,   1,   2,   3,   4,   5,   6,   7,   8,   9,  10,  11,  12,  13,  14,
     15,  16,  17,  18,  19,  20,  21,  22,  23,  24,  25, 255, 255, 255, 255,  63,
    255,  26,  27,  28,  29,  30,  31,  32,  33,  34,  35,  36,  37,  38,  39,  40,
     41,  42,  43,  44,  45,  46,  47,  48,  49,  50,  51, 255, 255, 255, 255, 255,
};

static uint32_t base64_value(char c) {
    return (uint8_t)c < 128 ? BASE64_VALUES[(uint8_t)c] : NOT_BASE64;
}

#if defined(__x86_64__)
/* With AVX-512: the letters for 48 bytes, given in `data`. */
__attribute__((target("avx512vbmi,avx512bw"), always_inline)) static inline __m512i
letters_of_48(__m512i data, __m512i table) {
    /* Three bytes abc become the four babc of a part, in which each letter is a run of 6 bits. */
    const __m512i spread = _mm512_setr_epi32(
        0x01020001, 0x04050304, 0x07080607, 0x0A0B090A, 0x0D0E0C0D, 0x10110F10, 0x13141213,
        0x16171516, 0x191A1819, 0x1C1D1B1C, 0x1F201E1F, 0x22232122, 0x25262425, 0x28292728,
        0x2B2C2A2B, 0x2E2F2D2E);
    const __m512i runs = _mm512_set1_epi64(0x3036242A1016040A);
    data = _mm512_multishift_epi64_epi8(runs, _mm512_permutexvar_epi8(spread, data));
    return _mm512_permutexvar_epi8(data, table);
}

/* 48 bytes at a time, and then the threes that are left. Returns how many it did, like the
 * others here. */
__attribute__((target("avx512vbmi,avx512bw"))) static size_t
put_48(char *to, const uint8_t *from, size_t len, const char *letters) {
    const __m512i table = _mm512_loadu_si512(letters);
    size_t i = 0;
    for (; len - i >= 48; i += 48, to += 64) {
        __m512i data = _mm512_maskz_loadu_epi8(0xFFFFFFFFFFFF, from + i);
        _mm512_storeu_si512(to, letters_of_48(data, table));
    }
    size_t rest = (len - i) / 3 * 3;
    if (rest > 0) {
        __m512i data = _mm512_maskz_loadu_epi8(~0ull >> (64 - rest), from + i);
        _mm512_mask_storeu_epi8(to, ~0ull >> (64 - rest / 3 * 4), letters_of_48(data, table));
    }
    return i + rest;
}

/* With AVX2, 24 bytes at a time. */
__attribute__((target("avx2"))) static size_t put_24(char *to, const uint8_t *from, size_t len,
                                                     const char *letters) {
    const __m256i spread = _mm256_broadcastsi128_si256(
        _mm_setr_epi8(1, 0, 2, 1, 4, 3, 5, 4, 7, 6, 8, 7, 10, 9, 11, 10));
    /* What to add to 0 for "A", 26 for "a", 52 to 61 for the digits, 62, and 63. */
    const char d = '0' - 52;
    const __m256i add = _mm256_broadcastsi128_si256(
        _mm_setr_epi8('a' - 26, d, d, d, d, d, d, d, d, d, d, (char)(letters[62] - 62),
                      (char)(letters[63] - 63), 'A', 0, 0));
    size_t i = 0;
    for (; len - i >= 28; i += 24, to += 32) { /* the last 4 are read, but not used */
        __m128i low = _mm_loadu_si128((const __m128i *)(from + i));
        __m128i high = _mm_loadu_si128((const __m128i *)(from + i + 12));
        __m256i data = _mm256_shuffle_epi8(_mm256_set_m128i(high, low), spread);
        __m256i odd = _mm256_mulhi_epu16(_mm256_and_si256(data, _mm256_set1_epi32(0x0FC0FC00)),
                                         _mm256_set1_epi32(0x04000040));
        __m256i even = _mm256_mullo_epi16(_mm256_and_si256(data, _mm256_set1_epi32(0x003F03F0)),
                                          _mm256_set1_epi32(0x01000010));
        __m256i values = _mm256_or_si256(odd, even);
        /* 0 for the small letters, 1 to 12 for what follows, and 13 for the large ones. */
        __m256i kind = _mm256_subs_epu8(values, _mm256_set1_epi8(51));
        __m256i large = _mm256_cmpgt_epi8(_mm256_set1_epi8(26), values);
        kind = _mm256_or_si256(kind, _mm256_and_si256(large, _mm256_set1_epi8(13)));
        values = _mm256_add_epi8(values, _mm256_shuffle_epi8(add, kind));
        _mm256_storeu_si256((__m256i *)to, values);
    }
    return i;
}

/* The 48 bytes for 64 characters. False if one is of neither alphabet. */
__attribute__((target("avx512vbmi,avx512bw"), always_inline)) static inline bool
bytes_of_64(__m512i text, __m512i *bytes) {
    const __m512i low = _mm512_loadu_si512(BASE64_VALUES);
    const __m512i high = _mm512_loadu_si512(BASE64_VALUES + 64);
    const __m512i pack = _mm512_setr_epi32(
        0x06000102, 0x090A0405, 0x0C0D0E08, 0x16101112, 0x191A1415, 0x1C1D1E18, 0x26202122,
        0x292A2425, 0x2C2D2E28, 0x36303132, 0x393A3435, 0x3C3D3E38, 0, 0, 0, 0);
    __m512i values = _mm512_permutex2var_epi8(low, text, high);
    if (_mm512_movepi8_mask(_mm512_or_si512(text, values)) != 0) {
        return false; /* NOT_BASE64, or over 127 */
    }
    values = _mm512_maddubs_epi16(values, _mm512_set1_epi32(0x01400140));
    values = _mm512_madd_epi16(values, _mm512_set1_epi32(0x00011000));
    *bytes = _mm512_permutexvar_epi8(pack, values);
    return true;
}

/* Reads 64 characters at a time, as long as all are of one of the alphabets, and then the fours
 * that are left. Returns how many. */
__attribute__((target("avx512vbmi,avx512bw"))) static size_t read_64(uint8_t *to, const char *from,
                                                                     size_t len) {
    size_t i = 0;
    __m512i bytes;
    for (; len - i >= 64; i += 64, to += 48) {
        if (!bytes_of_64(_mm512_loadu_si512(from + i), &bytes)) {
            return i;
        }
        _mm512_mask_storeu_epi8(to, 0xFFFFFFFFFFFF, bytes);
    }
    size_t rest = (len - i) / 4 * 4;
    if (rest == 0) {
        return i;
    }
    __mmask64 in = ~0ull >> (64 - rest);
    __m512i text = _mm512_mask_loadu_epi8(_mm512_set1_epi8('A'), in, from + i);
    if (!bytes_of_64(text, &bytes)) {
        return i;
    }
    _mm512_mask_storeu_epi8(to, ~0ull >> (64 - rest / 4 * 3), bytes);
    return i + rest;
}

/* `add` where `text` is from `first` to `last`, and all bits in `known` there. */
__attribute__((target("avx2"), always_inline)) static inline __m256i
add_in_range(__m256i text, char first, char last, char add, __m256i *known) {
    __m256i in = _mm256_and_si256(_mm256_cmpgt_epi8(text, _mm256_set1_epi8((char)(first - 1))),
                                  _mm256_cmpgt_epi8(_mm256_set1_epi8((char)(last + 1)), text));
    *known = _mm256_or_si256(*known, in);
    return _mm256_and_si256(in, _mm256_set1_epi8(add));
}

/* The same with AVX2, 32 at a time. It writes up to 8 bytes more than it says. */
__attribute__((target("avx2"))) static size_t read_32(uint8_t *to, const char *from, size_t len) {
    const __m256i pack = _mm256_broadcastsi128_si256(
        _mm_setr_epi8(2, 1, 0, 6, 5, 4, 10, 9, 8, 14, 13, 12, -1, -1, -1, -1));
    size_t i = 0;
    for (; len - i >= 48; i += 32, to += 24) {
        __m256i text = _mm256_loadu_si256((const __m256i *)(from + i));
        __m256i known = _mm256_setzero_si256();
        __m256i add = add_in_range(text, 'A', 'Z', -'A', &known);
        add = _mm256_or_si256(add, add_in_range(text, 'a', 'z', 26 - 'a', &known));
        add = _mm256_or_si256(add, add_in_range(text, '0', '9', 52 - '0', &known));
        add = _mm256_or_si256(add, add_in_range(text, '+', '+', 62 - '+', &known));
        add = _mm256_or_si256(add, add_in_range(text, '-', '-', 62 - '-', &known));
        add = _mm256_or_si256(add, add_in_range(text, '/', '/', 63 - '/', &known));
        add = _mm256_or_si256(add, add_in_range(text, '_', '_', 63 - '_', &known));
        if (_mm256_movemask_epi8(known) != -1) {
            break;
        }
        __m256i values = _mm256_add_epi8(text, add);
        values = _mm256_maddubs_epi16(values, _mm256_set1_epi32(0x01400140));
        values = _mm256_madd_epi16(values, _mm256_set1_epi32(0x00011000));
        values = _mm256_permutevar8x32_epi32(_mm256_shuffle_epi8(values, pack),
                                             _mm256_setr_epi32(0, 1, 2, 4, 5, 6, 7, 7));
        _mm256_storeu_si256((__m256i *)to, values);
    }
    return i;
}
#endif

/* As much as goes many at a time: a multiple of 3 bytes, or of 4 characters. */
static size_t put_many(char *to, const uint8_t *from, size_t len, const char *letters) {
#if defined(__x86_64__)
    if (__builtin_cpu_supports("avx512vbmi")) {
        return put_48(to, from, len, letters);
    }
    if (__builtin_cpu_supports("avx2")) {
        return put_24(to, from, len, letters);
    }
#endif
    (void)to, (void)from, (void)len, (void)letters;
    return 0;
}

static size_t read_many(uint8_t *to, const char *from, size_t len) {
#if defined(__x86_64__)
    if (__builtin_cpu_supports("avx512vbmi")) {
        return read_64(to, from, len);
    }
    if (__builtin_cpu_supports("avx2")) {
        return read_32(to, from, len);
    }
#endif
    (void)to, (void)from, (void)len;
    return 0;
}

size_t axon_base64_put(char *to, const uint8_t *from, size_t len, bool url, bool pad) {
    const char *letters = url ? BASE64_URL : BASE64;
    char *start = to;
    size_t many = put_many(to, from, len, letters);
    to += many / 3 * 4;
    from += many;
    len -= many;
    for (; len >= 3; len -= 3, from += 3, to += 4) {
        uint32_t bits = (uint32_t)from[0] << 16 | (uint32_t)from[1] << 8 | from[2];
        to[0] = letters[bits >> 18];
        to[1] = letters[bits >> 12 & 63];
        to[2] = letters[bits >> 6 & 63];
        to[3] = letters[bits & 63];
    }
    if (len > 0) {
        uint32_t bits = (uint32_t)from[0] << 16 | (len > 1 ? (uint32_t)from[1] << 8 : 0);
        *to++ = letters[bits >> 18];
        *to++ = letters[bits >> 12 & 63];
        if (len > 1) {
            *to++ = letters[bits >> 6 & 63];
        }
        for (size_t i = len; i < 3 && pad; i++) {
            *to++ = '=';
        }
    }
    return (size_t)(to - start);
}

/* Reads both alphabets, with or without "=" at the end, and over line breaks. `to` has room for
 * three quarters of it. `bad` is where the first wrong character is, `len` if the text ends in
 * the middle, or SIZE_MAX. */
size_t axon_base64_read(uint8_t *to, const char *from, size_t len, size_t *bad) {
    uint8_t *start = to;
    uint32_t bits = 0;
    uint32_t have = 0; /* characters in `bits` */
    size_t pads = 0;
    *bad = SIZE_MAX;
    for (size_t i = 0; i < len; i++) {
        /* Most of it: many at a time, and then four, as long as nothing else comes. */
        if (have == 0 && pads == 0 && len - i > 4) {
            size_t many = read_many(to, from + i, len - i - 4);
            to += many / 4 * 3;
            i += many;
        }
        while (have == 0 && pads == 0 && len - i > 4) {
            uint32_t a = base64_value(from[i]);
            uint32_t b = base64_value(from[i + 1]);
            uint32_t c = base64_value(from[i + 2]);
            uint32_t d = base64_value(from[i + 3]);
            if ((a | b | c | d) > 63) {
                break;
            }
            uint32_t three = a << 18 | b << 12 | c << 6 | d;
            to[0] = (uint8_t)(three >> 16);
            to[1] = (uint8_t)(three >> 8);
            to[2] = (uint8_t)three;
            to += 3;
            i += 4;
        }
        char c = from[i];
        uint32_t value = base64_value(c);
        if (value == NOT_BASE64) {
            if (c == '\n' || c == '\r') {
                continue;
            }
            if (c == '=' && have >= 2 && have + pads < 4) {
                pads++;
                continue;
            }
            *bad = i;
            return 0;
        }
        if (pads > 0) {
            *bad = i;
            return 0;
        }
        bits = bits << 6 | value;
        if (++have == 4) {
            *to++ = (uint8_t)(bits >> 16);
            *to++ = (uint8_t)(bits >> 8);
            *to++ = (uint8_t)bits;
            have = 0;
        }
    }
    if (have == 1 || (pads > 0 && have + pads != 4)) {
        *bad = len;
        return 0;
    }
    if (have > 1) {
        bits <<= 6 * (4 - have);
        *to++ = (uint8_t)(bits >> 16);
        if (have > 2) {
            *to++ = (uint8_t)(bits >> 8);
        }
    }
    return (size_t)(to - start);
}

void axon_encode_base64(const char *ptr, int64_t len, int64_t url, axon_str_t *out) {
    char *text = axon_rc_alloc((size_t)len / 3 * 4 + 4, 1, nullptr);
    size_t n = axon_base64_put(text, (const uint8_t *)ptr, (size_t)len, url != 0, url == 0);
    *out = (axon_str_t){.ptr = text, .len = (int64_t)n, .owner = text};
}

static uint8_t fail_at(const char *what, size_t at, int64_t len, axon_str_t *out) {
    char text[96];
    int n = at < (size_t)len
                ? snprintf(text, sizeof text, "not %s: wrong character at %zu", what, at)
                : snprintf(text, sizeof text, "not %s: the end is missing", what);
    *out = axon_rc_str(text, (size_t)n);
    return 0;
}

uint8_t axon_encode_from_base64(const char *ptr, int64_t len, axon_str_t *out) {
    uint8_t *data = axon_rc_alloc((size_t)len / 4 * 3 + 3, 1, nullptr);
    size_t bad = 0;
    size_t n = axon_base64_read(data, ptr, (size_t)len, &bad);
    if (bad != SIZE_MAX) {
        axon_rc_release(data);
        return fail_at("base64", bad, len, out);
    }
    *out = (axon_str_t){.ptr = (const char *)data, .len = (int64_t)n, .owner = data};
    return 1;
}

/* Without a table or a branch, so that the compiler does many at a time. */
static inline void put_hex(char *restrict to, const uint8_t *restrict from, size_t len) {
    for (size_t i = 0; i < len; i++) {
        uint8_t high = from[i] >> 4;
        uint8_t low = from[i] & 15;
        to[2 * i] = (char)(high + '0' + (high > 9 ? 'a' - '0' - 10 : 0));
        to[2 * i + 1] = (char)(low + '0' + (low > 9 ? 'a' - '0' - 10 : 0));
    }
}

#if defined(__x86_64__)
__attribute__((target_clones("arch=x86-64-v3", "default")))
#endif
void axon_hex_put(char *to, const uint8_t *from, size_t len) {
    static constexpr size_t MANY = 32;
    size_t i = 0;
    for (; len - i >= MANY; i += MANY) {
        /* First each half into a byte of its own. */
        uint8_t halves[2 * MANY];
        for (size_t j = 0; j < MANY; j++) {
            uint16_t two = (uint16_t)(from[i + j] >> 4 | (from[i + j] & 15) << 8);
            memcpy(halves + 2 * j, &two, sizeof two);
        }
        for (size_t j = 0; j < 2 * MANY; j++) {
            halves[j] += '0' + (halves[j] > 9 ? 'a' - '0' - 10 : 0);
        }
        memcpy(to + 2 * i, halves, sizeof halves);
    }
    put_hex(to + 2 * i, from + i, len - i);
}

void axon_encode_hex(const char *ptr, int64_t len, axon_str_t *out) {
    char *text = axon_rc_alloc((size_t)len * 2, 1, nullptr);
    axon_hex_put(text, (const uint8_t *)ptr, (size_t)len);
    *out = (axon_str_t){.ptr = text, .len = 2 * len, .owner = text};
}

static uint8_t hex_value(uint8_t c) {
    uint8_t digit = c - '0';
    uint8_t letter = (c | 0x20) - 'a';
    return digit < 10 ? digit : letter < 6 ? letter + 10 : 0xFF;
}

/* Returns 0 if all were hex digits. */
static inline uint8_t read_hex(uint8_t *restrict to, const char *restrict from, size_t len) {
    uint8_t wrong = 0;
    for (size_t i = 0; i < len; i++) {
        uint8_t high = hex_value((uint8_t)from[2 * i]);
        uint8_t low = hex_value((uint8_t)from[2 * i + 1]);
        to[i] = (uint8_t)(high << 4 | low);
        wrong |= high | low;
    }
    return wrong & 0xF0;
}

#if defined(__x86_64__)
__attribute__((target_clones("arch=x86-64-v3", "default")))
#endif
static uint8_t read_all_hex(uint8_t *to, const char *from, size_t len) {
    static constexpr size_t MANY = 32;
    uint8_t wrong = 0;
    size_t i = 0;
    for (; len - i >= MANY; i += MANY) {
        /* First the value of each digit into a byte of its own. */
        uint8_t halves[2 * MANY];
        memcpy(halves, from + 2 * i, sizeof halves);
        for (size_t j = 0; j < 2 * MANY; j++) {
            halves[j] = hex_value(halves[j]);
        }
        uint8_t bytes[MANY];
        for (size_t j = 0; j < MANY; j++) {
            uint16_t two;
            memcpy(&two, halves + 2 * j, sizeof two);
            bytes[j] = (uint8_t)(two << 4 | two >> 8);
        }
        for (size_t j = 0; j < 2 * MANY; j++) {
            wrong |= halves[j] & 0xF0;
        }
        memcpy(to + i, bytes, sizeof bytes);
    }
    return wrong | read_hex(to + i, from + 2 * i, len - i);
}

uint8_t axon_encode_from_hex(const char *ptr, int64_t len, axon_str_t *out) {
    size_t n = (size_t)len / 2;
    uint8_t *data = axon_rc_alloc(n, 1, nullptr);
    if (read_all_hex(data, ptr, n) != 0 || len % 2 != 0) {
        size_t at = 0;
        while (at < (size_t)len && hex_value((uint8_t)ptr[at]) != 0xFF) {
            at++;
        }
        axon_rc_release(data);
        return fail_at("hex", at, len, out);
    }
    *out = (axon_str_t){.ptr = (const char *)data, .len = (int64_t)n, .owner = data};
    return 1;
}

void axon_encode_url(const char *ptr, int64_t len, axon_str_t *out) {
    axon_strbuf_t sb;
    axon_strbuf_init(&sb);
    http_escape(&sb, (http_text_t){ptr, (size_t)len});
    int64_t size = 0;
    char *text = axon_strbuf_finish_rc(&sb, &size);
    *out = (axon_str_t){.ptr = text, .len = size, .owner = text};
}

uint8_t axon_encode_from_url(const char *ptr, int64_t len, axon_str_t *out) {
    axon_strbuf_t sb;
    axon_strbuf_init(&sb);
    bool ok = http_unescape(&sb, (http_text_t){ptr, (size_t)len}, false);
    int64_t size = 0;
    char *text = axon_strbuf_finish_rc(&sb, &size);
    if (!ok) {
        axon_rc_release(text);
        *out = axon_rc_str("a % without two hex digits after it", 35);
        return 0;
    }
    *out = (axon_str_t){.ptr = text, .len = size, .owner = text};
    return 1;
}
