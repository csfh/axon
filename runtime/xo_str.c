/*
 * runtime/xo_str.c - String ordering, concatenation, slicing, case conversion,
 * repetition, joining, and numeric parsing helpers.
 *
 * All string allocations flow through `xo_region_alloc` or `xo_rc_alloc`,
 * inheriting the runtime memory limit and sanitizer/stats tracking.
 */

#include "xo_internal.h"

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/*
 * Unsigned byte-wise lexicographic comparison, with the shorter string first
 * when one is a prefix of the other. Matches `xo_str_eq`.
 */
int32_t xo_str_cmp(const char *a, int64_t alen, const char *b, int64_t blen) {
    int64_t n = alen < blen ? alen : blen;
    if (n > 0) {
        int c = memcmp(a, b, (size_t)n);
        if (c != 0) {
            return c < 0 ? -1 : 1;
        }
    }
    if (alen < blen) {
        return -1;
    }
    if (alen > blen) {
        return 1;
    }
    return 0;
}

int64_t xo_find_escape(const char *ptr, int64_t i, int64_t len) {
    /* A byte is 0 in a word if taking 1 from it borrows from the bit above it. */
    static constexpr uint64_t ONES = UINT64_C(0x0101010101010101);
    for (; len - i >= 8; i += 8) {
        uint64_t word = 0;
        memcpy(&word, ptr + i, sizeof word);
        uint64_t quote = word ^ ONES * '"';
        uint64_t slash = word ^ ONES * '\\';
        if ((((quote - ONES) & ~quote) | ((slash - ONES) & ~slash)) & ONES << 7) {
            break;
        }
    }
    while (i < len && ptr[i] != '"' && ptr[i] != '\\') {
        i++;
    }
    return i;
}

static uint64_t checked_cat_len(int64_t alen, int64_t blen) {
    if (alen < 0 || blen < 0 || (uint64_t)alen > (uint64_t)INT64_MAX - (uint64_t)blen) {
        xo_rt_fatal("string concatenation length overflow");
    }
    return (uint64_t)alen + (uint64_t)blen;
}

char *xo_str_cat_region(xo_region_t *r, const char *a, int64_t alen, const char *b, int64_t blen,
                        int64_t *out_len) {
    if (out_len == nullptr) {
        xo_rt_fatal("xo_str_cat_region called with NULL out_len");
    }
    uint64_t total = checked_cat_len(alen, blen);
    *out_len = (int64_t)total;
    if (total == 0) {
        return nullptr;
    }
    char *out = xo_region_alloc(r, total, 1);
    if (alen > 0) {
        memcpy(out, a, (size_t)alen);
    }
    if (blen > 0) {
        memcpy(out + alen, b, (size_t)blen);
    }
    return out;
}

char *xo_str_cat_rc(const char *a, int64_t alen, const char *b, int64_t blen, int64_t *out_len) {
    if (out_len == nullptr) {
        xo_rt_fatal("xo_str_cat_rc called with NULL out_len");
    }
    uint64_t total = checked_cat_len(alen, blen);
    *out_len = (int64_t)total;
    if (total == 0) {
        return nullptr;
    }
    char *out = xo_rc_alloc(total, 1, nullptr);
    if (alen > 0) {
        memcpy(out, a, (size_t)alen);
    }
    if (blen > 0) {
        memcpy(out + alen, b, (size_t)blen);
    }
    return out;
}

static size_t total_len(const xo_text_t *parts, int64_t n) {
    int64_t total = 0;
    for (int64_t i = 0; i < n; i++) {
        total = (int64_t)checked_cat_len(total, parts[i].len);
    }
    return (size_t)total;
}

/* Writes the texts from `out` on. */
static void put_parts(char *out, const xo_text_t *parts, int64_t n) {
    for (int64_t i = 0; i < n; i++) {
        if (parts[i].len > 0) {
            memcpy(out, parts[i].ptr, (size_t)parts[i].len);
            out += parts[i].len;
        }
    }
}

char *xo_str_cat_parts(xo_region_t *r, const xo_text_t *parts, int64_t n, int64_t *out_len) {
    size_t total = total_len(parts, n);
    *out_len = (int64_t)total;
    if (total == 0) {
        return nullptr;
    }
    char *out = r != nullptr ? xo_region_alloc(r, total, 1) : xo_rc_alloc(total, 1, nullptr);
    put_parts(out, parts, n);
    return out;
}

/* From this length on, a string that is added to gets room for more. */
static constexpr int64_t GROWS_FROM = 256;

char *xo_str_append_parts(void *owner, uint8_t takes, const xo_text_t *parts, int64_t n,
                          int64_t *out_len) {
    size_t total = total_len(parts, n);
    size_t len = (size_t)parts[0].len;
    *out_len = (int64_t)total;
    bool grows = owner != nullptr && parts[0].len >= GROWS_FROM;
    if (owner == parts[0].ptr && owner != nullptr && (takes || grows)) {
        char *out = xo_rc_grow(owner, len, total, takes);
        char *end = out + len;
        for (int64_t i = 1; i < n && out != nullptr; i++) {
            /* In `x.f = x.f + x.f`, this is the first part again, which may have moved. */
            xo_text_t part = {.ptr = parts[i].ptr == parts[0].ptr ? out : parts[i].ptr,
                              .len = parts[i].len};
            put_parts(end, &part, 1);
            end += part.len;
        }
        if (out != nullptr) {
            return out;
        }
    }
    char *out = nullptr;
    if (grows && total - len <= len / 4) {
        /* What was added is small, so this is likely to happen again. */
        out = xo_rc_alloc_growing(total, total + total / 4);
        put_parts(out, parts, n);
    } else {
        out = xo_str_cat_parts(nullptr, parts, n, out_len);
    }
    if (takes) {
        xo_rc_release(owner);
    }
    return out;
}

char *xo_str_append(const char *a, int64_t alen, void *owner, uint8_t takes, const char *b,
                    int64_t blen, int64_t *out_len) {
    const xo_text_t parts[2] = {{.ptr = a, .len = alen}, {.ptr = b, .len = blen}};
    return xo_str_append_parts(owner, takes, parts, 2, out_len);
}

/*
 * Validates a half-open byte slice `[start, end)` on a UTF-8 string.
 * Returns:
 *   0 = ok
 *   1 = out of bounds (`start < 0 || end < start || end > len`)
 *   2 = not a utf-8 boundary (`start` or `end` lands on a 10xxxxxx continuation byte)
 */
int32_t xo_str_slice_check(const char *ptr, int64_t len, int64_t start, int64_t end) {
    if (start < 0 || end < start || end > len) {
        return 1;
    }
    if (start > 0 && start < len && (((uint8_t)ptr[start] & 0xC0u) == 0x80u)) {
        return 2;
    }
    if (end > 0 && end < len && (((uint8_t)ptr[end] & 0xC0u) == 0x80u)) {
        return 2;
    }
    return 0;
}

static void fill_case(char *dst, const char *src, int64_t len, uint8_t to_upper) {
    for (int64_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)src[i];
        if (to_upper != 0) {
            if (c >= 'a' && c <= 'z') {
                c = (unsigned char)(c - ('a' - 'A'));
            }
        } else {
            if (c >= 'A' && c <= 'Z') {
                c = (unsigned char)(c + ('a' - 'A'));
            }
        }
        dst[i] = (char)c;
    }
}

char *xo_str_case_region(xo_region_t *r, const char *ptr, int64_t len, uint8_t to_upper) {
    if (len <= 0) {
        return nullptr;
    }
    char *out = xo_region_alloc(r, (uint64_t)len, 1);
    fill_case(out, ptr, len, to_upper);
    return out;
}

char *xo_str_case_rc(const char *ptr, int64_t len, uint8_t to_upper) {
    if (len <= 0) {
        return nullptr;
    }
    char *out = xo_rc_alloc((uint64_t)len, 1, nullptr);
    fill_case(out, ptr, len, to_upper);
    return out;
}

static void fill_repeat(char *out, const char *ptr, uint64_t len, uint64_t total) {
    memcpy(out, ptr, (size_t)len);
    uint64_t filled = len;
    while (filled < total) {
        uint64_t chunk = total - filled;
        if (chunk > filled) {
            chunk = filled;
        }
        memcpy(out + filled, out, (size_t)chunk);
        filled += chunk;
    }
}

char *xo_str_repeat_region(xo_region_t *r, const char *ptr, int64_t len, int64_t n,
                           int64_t *out_len) {
    if (out_len == nullptr) {
        xo_rt_fatal("xo_str_repeat_region called with NULL out_len");
    }
    if (n <= 0 || len <= 0) {
        *out_len = 0;
        return nullptr;
    }
    if ((uint64_t)len > (uint64_t)INT64_MAX / (uint64_t)n) {
        xo_rt_fatal("string repeat length overflow");
    }
    uint64_t total = (uint64_t)len * (uint64_t)n;
    char *out = xo_region_alloc(r, total, 1);
    fill_repeat(out, ptr, (uint64_t)len, total);
    *out_len = (int64_t)total;
    return out;
}

char *xo_str_repeat_rc(const char *ptr, int64_t len, int64_t n, int64_t *out_len) {
    if (out_len == nullptr) {
        xo_rt_fatal("xo_str_repeat_rc called with NULL out_len");
    }
    if (n <= 0 || len <= 0) {
        *out_len = 0;
        return nullptr;
    }
    if ((uint64_t)len > (uint64_t)INT64_MAX / (uint64_t)n) {
        xo_rt_fatal("string repeat length overflow");
    }
    uint64_t total = (uint64_t)len * (uint64_t)n;
    char *out = xo_rc_alloc(total, 1, nullptr);
    fill_repeat(out, ptr, (uint64_t)len, total);
    *out_len = (int64_t)total;
    return out;
}

static uint64_t join_total_len(const xo_list_t *parts, int64_t sep_len) {
    if (parts == nullptr || parts->len <= 0) {
        return 0;
    }
    const xo_str_t *items = (const xo_str_t *)parts->data;
    uint64_t total = 0;
    for (int64_t i = 0; i < parts->len; i++) {
        int64_t plen = items[i].len;
        if (plen < 0 || (uint64_t)plen > (uint64_t)INT64_MAX - total) {
            xo_rt_fatal("string join length overflow");
        }
        total += (uint64_t)plen;
        if (i + 1 < parts->len && sep_len > 0) {
            if ((uint64_t)sep_len > (uint64_t)INT64_MAX - total) {
                xo_rt_fatal("string join length overflow");
            }
            total += (uint64_t)sep_len;
        }
    }
    return total;
}

static void fill_join(char *out, const xo_list_t *parts, const char *sep, int64_t sep_len) {
    const xo_str_t *items = (const xo_str_t *)parts->data;
    size_t pos = 0;
    for (int64_t i = 0; i < parts->len; i++) {
        if (items[i].len > 0) {
            memcpy(out + pos, items[i].ptr, (size_t)items[i].len);
            pos += (size_t)items[i].len;
        }
        if (i + 1 < parts->len && sep_len > 0) {
            memcpy(out + pos, sep, (size_t)sep_len);
            pos += (size_t)sep_len;
        }
    }
}

char *xo_str_join_region(xo_region_t *r, const xo_list_t *parts, const char *sep, int64_t sep_len,
                         int64_t *out_len) {
    if (out_len == nullptr) {
        xo_rt_fatal("xo_str_join_region called with NULL out_len");
    }
    uint64_t total = join_total_len(parts, sep_len);
    *out_len = (int64_t)total;
    if (total == 0) {
        return nullptr;
    }
    char *out = xo_region_alloc(r, total, 1);
    fill_join(out, parts, sep, sep_len);
    return out;
}

char *xo_str_join_rc(const xo_list_t *parts, const char *sep, int64_t sep_len, int64_t *out_len) {
    if (out_len == nullptr) {
        xo_rt_fatal("xo_str_join_rc called with NULL out_len");
    }
    uint64_t total = join_total_len(parts, sep_len);
    *out_len = (int64_t)total;
    if (total == 0) {
        return nullptr;
    }
    char *out = xo_rc_alloc(total, 1, nullptr);
    fill_join(out, parts, sep, sep_len);
    return out;
}

/*
 * Strict whole-string base-10 signed 64-bit integer parser.
 * Rejects empty strings, whitespace, non-digits, and signed 64-bit overflow.
 */
bool xo_str_parse_int(const char *ptr, int64_t len, int64_t *out) {
    if (out == nullptr || ptr == nullptr || len <= 0) {
        return false;
    }
    int64_t i = 0;
    bool neg = false;
    if (ptr[0] == '-') {
        neg = true;
        i = 1;
    } else if (ptr[0] == '+') {
        i = 1;
    }
    if (i >= len) {
        return false;
    }
    uint64_t limit = neg ? ((uint64_t)INT64_MAX + 1u) : (uint64_t)INT64_MAX;
    uint64_t acc = 0;
    /* As many digits as always fit. */
    for (int64_t safe = len - i < 18 ? len : i + 18; i < safe; i++) {
        uint32_t d = (uint32_t)(unsigned char)ptr[i] - '0';
        if (d > 9) {
            return false;
        }
        acc = acc * 10u + d;
    }
    for (; i < len; i++) {
        unsigned char c = (unsigned char)ptr[i];
        if (c < '0' || c > '9') {
            return false;
        }
        uint64_t d = (uint64_t)(c - '0');
        if (acc > (limit - d) / 10u) {
            return false;
        }
        acc = acc * 10u + d;
    }
    if (neg) {
        if (acc == (uint64_t)INT64_MAX + 1u) {
            *out = INT64_MIN;
        } else {
            *out = -(int64_t)acc;
        }
    } else {
        *out = (int64_t)acc;
    }
    return true;
}

/*
 * Strict whole-string decimal floating-point parser.
 * Rejects empty strings, leading/trailing whitespace, hex floats, and non-finite
 * literals ("inf", "nan") or overflow to infinity.
 */
bool xo_str_parse_float(const char *ptr, int64_t len, double *out) {
    if (out == nullptr || ptr == nullptr || len <= 0) {
        return false;
    }
    int64_t i = 0;
    if (ptr[i] == '+' || ptr[i] == '-') {
        i++;
    }
    /* The digits as one number, if they fit, and how many of them are behind the point. */
    uint64_t digits = 0;
    int64_t behind = 0;
    int64_t start = i;
    for (; i < len && ptr[i] >= '0' && ptr[i] <= '9'; i++) {
        digits = digits * 10 + (uint64_t)(ptr[i] - '0');
    }
    int64_t count = i - start;
    if (i < len && ptr[i] == '.') {
        start = ++i;
        for (; i < len && ptr[i] >= '0' && ptr[i] <= '9'; i++) {
            digits = digits * 10 + (uint64_t)(ptr[i] - '0');
        }
        behind = i - start;
        count += behind;
    }
    if (count == 0) {
        return false;
    }
    bool has_power = i < len && (ptr[i] == 'e' || ptr[i] == 'E');
    int64_t power = 0;
    if (has_power) {
        i++;
        bool down = i < len && ptr[i] == '-';
        if (i < len && (ptr[i] == '+' || ptr[i] == '-')) {
            i++;
        }
        start = i;
        for (; i < len && ptr[i] >= '0' && ptr[i] <= '9'; i++) {
            power = power < 100000 ? power * 10 + (ptr[i] - '0') : power;
        }
        if (i == start) {
            return false;
        }
        power = down ? -power : power;
    }
    if (i != len) {
        return false;
    }
    power -= behind;
    if (count <= 19 && power > -100 && power < 100 && xo_num_read(digits, (int)power, out)) {
        *out = ptr[0] == '-' ? -*out : *out;
        return true;
    }
    char stack_buf[128];
    char *buf = stack_buf;
    if ((size_t)len >= sizeof stack_buf) {
        buf = malloc((size_t)len + 1);
        if (buf == nullptr) {
            return false;
        }
    }
    memcpy(buf, ptr, (size_t)len);
    buf[len] = '\0';
    errno = 0;
    char *end = nullptr;
    double val = strtod(buf, &end);
    bool ok = (end == buf + len) && isfinite(val) && !(errno == ERANGE && fabs(val) >= HUGE_VAL);
    if (buf != stack_buf) {
        free(buf);
    }
    if (!ok) {
        return false;
    }
    *out = val;
    return true;
}
