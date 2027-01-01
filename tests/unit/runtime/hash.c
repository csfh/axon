/*
 * tests/unit/runtime/hash.c - Unit tests for runtime/hash/ and runtime/axon_encode.c.
 *
 * The files are included a second time as they are on a processor with less: with AVX2 but not
 * AVX-512, or with neither. So all ways are tested wherever this runs.
 */

#include "hash/hash.h"

#include <string.h>

#include "test.h"

#define sha256_start plain_sha256_start
#define sha256_add plain_sha256_add
#define sha256_end plain_sha256_end
#define sha512 plain_sha512
#define argon2id plain_argon2id
#define axon_base64_put plain_base64_put
#define axon_base64_read plain_base64_read
#define axon_hex_put plain_hex_put
#define axon_encode_base64 plain_encode_base64
#define axon_encode_from_base64 plain_encode_from_base64
#define axon_encode_hex plain_encode_hex
#define axon_encode_from_hex plain_encode_from_hex
#define axon_encode_url plain_encode_url
#define axon_encode_from_url plain_encode_from_url
static bool has_avx2;
/* No instructions for SHA-256 and no AVX-512, and AVX2 only if `has_avx2`. */
#define __builtin_cpu_supports(name)                                                              \
    (has_avx2 && (strcmp(name, "avx2") == 0 || strcmp(name, "bmi2") == 0) &&                      \
     __builtin_cpu_supports(name))
void sha256_start(sha256_t *h);
void sha256_add(sha256_t *h, const void *data, size_t len);
void sha256_end(sha256_t *h, uint8_t out[SHA256_SIZE]);
void sha512(const void *data, size_t len, uint8_t out[SHA512_SIZE]);
bool argon2id(argon2_t cost, const void *password, size_t password_len, const void *salt,
              size_t salt_len, uint8_t *out, uint32_t out_len);
#include "../../../runtime/axon_encode.c"
#include "../../../runtime/hash/argon2.c"
#include "../../../runtime/hash/sha2.c"
#undef sha256_start
#undef sha256_add
#undef sha256_end
#undef sha512
#undef argon2id
#undef axon_base64_put
#undef axon_base64_read
size_t axon_base64_put(char *to, const uint8_t *from, size_t len, bool url, bool pad);
size_t axon_base64_read(uint8_t *to, const char *from, size_t len, size_t *bad);
#undef __builtin_cpu_supports

static bool is_hex(const uint8_t *bytes, size_t len, const char *hex) {
    static const char DIGITS[] = "0123456789abcdef";
    for (size_t i = 0; i < len; i++) {
        if (hex[2 * i] != DIGITS[bytes[i] >> 4] || hex[2 * i + 1] != DIGITS[bytes[i] & 15]) {
            return false;
        }
    }
    return hex[2 * len] == '\0';
}

static void sum_256(const void *data, size_t len, uint8_t out[SHA256_SIZE]) {
    sha256_t h;
    sha256_start(&h);
    sha256_add(&h, data, len);
    sha256_end(&h, out);
}

/* The examples of FIPS 180-4. */
static void test_sha2(void) {
    uint8_t out[SHA512_SIZE];
    sum_256("abc", 3, out);
    CHECK(is_hex(out, SHA256_SIZE,
                 "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    sum_256("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 56, out);
    CHECK(is_hex(out, SHA256_SIZE,
                 "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"));
    sha512("abc", 3, out);
    CHECK(is_hex(out, SHA512_SIZE,
                 "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a"
                 "2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f"));
}

static void test_both_ways(void) {
    uint8_t data[3000];
    for (size_t i = 0; i < sizeof data; i++) {
        data[i] = (uint8_t)(i * 167 + i / 7);
    }
    for (size_t len = 0; len < sizeof data; len += len < 700 ? 1 : 37) {
        uint8_t a[SHA512_SIZE];
        uint8_t b[SHA512_SIZE];
        sum_256(data, len, a);
        sha256_t h; /* in two parts */
        plain_sha256_start(&h);
        plain_sha256_add(&h, data, len / 3);
        plain_sha256_add(&h, data + len / 3, len - len / 3);
        plain_sha256_end(&h, b);
        CHECK(memcmp(a, b, SHA256_SIZE) == 0);
        sha512(data, len, a);
        for (int i = 0; i < 2; i++) {
            has_avx2 = i == 1;
            plain_sha512(data, len, b);
            CHECK(memcmp(a, b, SHA512_SIZE) == 0);
        }
    }
}

/* Both directions in all ways, and a wrong character at each place. */
static void test_base64(void) {
    uint8_t data[200];
    for (size_t i = 0; i < sizeof data; i++) {
        data[i] = (uint8_t)(i * 167 + i / 7);
    }
    for (size_t len = 0; len < sizeof data; len++) {
        for (int i = 0; i < 4; i++) {
            has_avx2 = i % 2 == 1;
            bool url = i / 2 == 1;
            char a[300];
            char b[300];
            size_t n = axon_base64_put(a, data, len, url, !url);
            CHECK(plain_base64_put(b, data, len, url, !url) == n);
            CHECK(memcmp(a, b, n) == 0);
            uint8_t back[300];
            size_t bad;
            CHECK(axon_base64_read(back, a, n, &bad) == len && bad == SIZE_MAX);
            CHECK(memcmp(back, data, len) == 0);
            CHECK(plain_base64_read(back, a, n, &bad) == len && bad == SIZE_MAX);
            CHECK(memcmp(back, data, len) == 0);
        }
    }
    char text[264];
    for (size_t at = 0; at < sizeof text; at++) {
        for (int i = 0; i < 6; i++) {
            has_avx2 = i % 2 == 1;
            memset(text, 'Q', sizeof text);
            text[at] = "*@\xC1"[i / 2];
            uint8_t back[300];
            size_t bad;
            CHECK(axon_base64_read(back, text, sizeof text, &bad) == 0 && bad == at);
            CHECK(plain_base64_read(back, text, sizeof text, &bad) == 0 && bad == at);
        }
    }
}

/* What `openssl kdf ARGON2ID` gives for these. */
static void test_argon2(void) {
    static const struct {
        argon2_t cost;
        uint32_t len;
        const char *hex;
    } CASES[] = {
        {{8, 1, 1}, 32,
         "f137f8e186a403a679ccd0606e5ab5dcdafe43c1640855ac8c6e33e9bd63eeb3"},
        {{1000, 3, 1}, 32,
         "b81e3238a08759b67b969bbae75612576dd7b5f9e5cc44e6d57f84cf62536bbb"},
        {{533, 2, 3}, 65,
         "9c6ebd728b608b1541bfb04a280a805d88cd995a95d76f1691076ca6b4b8b795432f08"
         "7f760570e116b92fc1a18f028b56ec484cb3a48e3465aecc7262e87ff747"},
        {{64, 4, 2}, 16,
         "4f78838b3bec0eeff3b31ff8708df235"},
        {{600, 1, 4}, 97,
         "b3604f40c1165d67f28f9b72635e46026d80dfed1bdefb0fc53f724688e423f78e1691"
         "b143c2026366444106edcf44899907ba6a0cfb53aedbf510d1944d23232ae107da243b"
         "feb0bb6906513aedb56f957feeb2ebe189ca495534d05008314fe7"},
    };
    for (size_t i = 0; i < sizeof CASES / sizeof CASES[0]; i++) {
        uint8_t a[100];
        uint8_t b[100];
        CHECK(argon2id(CASES[i].cost, "password", 8, "somesalt", 8, a, CASES[i].len));
        CHECK(is_hex(a, CASES[i].len, CASES[i].hex));
        for (int j = 0; j < 2; j++) {
            has_avx2 = j == 1;
            CHECK(plain_argon2id(CASES[i].cost, "password", 8, "somesalt", 8, b, CASES[i].len));
            CHECK(memcmp(a, b, CASES[i].len) == 0);
        }
    }
}

int main(void) {
    RUN(test_sha2);
    RUN(test_both_ways);
    RUN(test_argon2);
    RUN(test_base64);
    return test_failures != 0;
}
