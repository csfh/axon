/*
 * runtime/json/json.h - What reading and writing JSON share.
 *
 * axon_json_parse() checks a text and makes its tape: a list of i64 that holds the values in
 * the order of the text, and which std/json.axon reads as well. Each value starts with a word:
 *
 *   bits 0..3    its kind
 *   bit 4        whether it belongs to a field, whose name is then the word before
 *   bits 5..63   of JSON_BOOL: 1 for true; of JSON_INT: the number
 *
 * and for the other kinds, which are read from the text when somebody asks for them:
 *
 *   bits 5..31   how long it is, without quotes; JSON_LEN_MAX if it is that long or longer
 *   bits 32..62  where it starts
 *
 * A list or an object has a second word: how many words both and all inside them take, in
 * the lower half, and how many elements or fields there are, in the upper. The elements
 * follow, or a name and a value for each field. When there are many, an index comes last
 * and bit 5 of the first word is set (see add_index() in read.c).
 */

#ifndef AXON_RUNTIME_JSON_JSON_H
#define AXON_RUNTIME_JSON_JSON_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#if defined(__SSE2__)
#include <emmintrin.h>
#endif

#include "axon_internal.h"

/* std/json.axon has these numbers too. */
typedef enum : uint8_t {
    JSON_NULL = 0,
    JSON_BOOL = 1,
    JSON_INT = 2,         /* an integer of up to 17 digits */
    JSON_NUMBER = 3,      /* any other number, as text */
    JSON_STR = 4,
    JSON_STR_ESCAPED = 5, /* with a backslash in it */
    JSON_LIST = 6,
    JSON_OBJECT = 7,
    JSON_NAME = 8,         /* of a field */
    JSON_NAME_ESCAPED = 9, /* with a backslash in it */
    JSON_NAME_DEAD = 10,   /* of a field that a later one with that name replaced */
} json_kind_t;

static constexpr uint64_t JSON_KIND = 15;
static constexpr uint64_t JSON_FIELD = 1u << 4;
static constexpr uint64_t JSON_INDEXED = 1u << 5;
static constexpr uint32_t JSON_SHIFT = 5;
static constexpr uint64_t JSON_LEN_MAX = (1u << 27) - 1;

static inline json_kind_t json_kind(int64_t word) {
    return (json_kind_t)((uint64_t)word & JSON_KIND);
}

static inline size_t json_start(int64_t word) {
    return (size_t)((uint64_t)word >> 32);
}

/* How many words the value at `at` takes. */
static inline size_t json_span(const int64_t *tape, size_t at) {
    json_kind_t kind = json_kind(tape[at]);
    return kind == JSON_LIST || kind == JSON_OBJECT ? (uint32_t)tape[at + 1] : 1;
}

/* Where the text of a string, name, or number ends. */
size_t json_end(const char *text, size_t len, int64_t word);

/*
 * The high bit of each byte that a string cannot have as it is, or that needs a look: a
 * quote, a backslash, a control character, or one that is not ASCII. Bits above the lowest
 * may be wrong, so only that one counts.
 */
static inline uint64_t json_odd_bytes(uint64_t eight) {
    constexpr uint64_t ones = UINT64_C(0x0101010101010101);
    return ((eight - ones * 0x20) | ((eight ^ ones * '"') - ones) |
            ((eight ^ ones * '\\') - ones) | eight) &
           (ones * 0x80);
}

static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__, "json_plain() needs little endian");

#if defined(__SSE2__)
/* A bit for each of the 16 bytes at `at` that is one of those. */
static inline uint32_t json_odd_mask(const uint8_t *at) {
    __m128i block = _mm_loadu_si128((const __m128i *)(const void *)at);
    /* As signed numbers, those that are not ASCII are below 0. */
    __m128i odd = _mm_or_si128(
        _mm_cmplt_epi8(block, _mm_set1_epi8(0x20)),
        _mm_or_si128(_mm_cmpeq_epi8(block, _mm_set1_epi8('"')),
                     _mm_cmpeq_epi8(block, _mm_set1_epi8('\\'))));
    return (uint32_t)_mm_movemask_epi8(odd);
}
#endif

/* How many bytes from `at` on a string can have as they are. */
static inline size_t json_plain(const uint8_t *at, const uint8_t *end) {
    const uint8_t *from = at;
    while (end - at >= 8) {
        uint64_t eight;
        memcpy(&eight, at, sizeof eight);
        uint64_t odd = json_odd_bytes(eight);
        if (odd != 0) {
            return (size_t)(at - from) + (size_t)__builtin_ctzll(odd) / 8;
        }
        at += 8;
#if defined(__SSE2__)
        /* Most end before this. */
        for (; end - at >= 16; at += 16) {
            uint32_t mask = json_odd_mask(at);
            if (mask != 0) {
                return (size_t)(at - from) + (size_t)__builtin_ctz(mask);
            }
        }
#endif
    }
    while (at < end && *at >= 0x20 && *at < 0x80 && *at != '"' && *at != '\\') {
        at++;
    }
    return (size_t)(at - from);
}

/* The length of the UTF-8 character of two or more bytes at `at`, or 0 if it is none. */
size_t json_utf8(const uint8_t *at, const uint8_t *end);

#endif
