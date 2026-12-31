/*
 * runtime/json/write.c - Writing JSON, for std/json.
 *
 * The code that writes a shape, a list, and so on is made by the compiler for each type
 * (src/llvmgen/print/fmt.c), and calls the functions here for what is in them.
 */

#include "json/json.h"

#include <math.h>
#include <string.h>

/* Text of which something is not UTF-8 gets this character in the place of it. */
static const char NO_CHAR[] = "\xEF\xBF\xBD";

/* Writes what stands for the byte `c`, which cannot be in a string as it is. */
static size_t put_escape(char *to, uint8_t c) {
    static const char hex[] = "0123456789abcdef";
    if (c >= 0x80) {
        memcpy(to, NO_CHAR, sizeof NO_CHAR - 1);
        return sizeof NO_CHAR - 1;
    }
    const char *letter = strchr("\"\"\\\\\bb\ff\nn\rr\tt", c);
    to[0] = '\\';
    if (letter != nullptr && c != 0) {
        to[1] = letter[1];
        return 2;
    }
    memcpy(to + 1, "u00", 3);
    to[4] = hex[c >> 4];
    to[5] = hex[c & 15];
    return 6;
}

/* Copies the 4 to 15 bytes from `at` to `end` as two halves that may overlap, unless one of them
 * is not plain. */
static inline bool copy_short(char *to, const uint8_t *at, const uint8_t *end) {
    uint64_t first = 0;
    uint64_t last = 0;
    size_t half = end - at >= 8 ? 8 : 4;
    if (half == 8) {
        memcpy(&first, at, 8);
        memcpy(&last, end - 8, 8);
    } else {
        /* Twice the same four bytes, so that there are none that are not of the text. */
        memcpy(&first, at, 4);
        memcpy(&last, end - 4, 4);
        first |= first << 32;
        last |= last << 32;
    }
    if ((json_odd_bytes(first) | json_odd_bytes(last)) != 0) {
        return false;
    }
    memcpy(to, &first, half);
    memcpy(to + (end - at) - half, &last, half);
    return true;
}

void axon_strbuf_json_str(axon_strbuf_t *sb, const char *ptr, int64_t len) {
    /* Room for an escape, for a block that is copied as a whole, and for the last quote. */
    static constexpr size_t MORE = 32;
    const uint8_t *at = (const uint8_t *)ptr;
    const uint8_t *end = at + len;
    char *to = axon_strbuf_room(sb, (size_t)len + MORE);
    *to++ = '"';
    while (at < end) {
#if defined(__SSE2__)
        while (end - at >= 16) {
            memcpy(to, at, 16);
            uint32_t odd = json_odd_mask(at);
            size_t n = odd != 0 ? (size_t)__builtin_ctz(odd) : 16;
            at += n;
            to += n;
            if (odd != 0) {
                break;
            }
        }
#endif
        if (end - at >= 4 && end - at < 16 && copy_short(to, at, end)) {
            to += end - at;
            break;
        }
        for (; at < end && *at >= 0x20 && *at < 0x80 && *at != '"' && *at != '\\'; at++) {
            *to++ = (char)*at;
        }
        if (at == end) {
            break;
        }
        size_t n = *at >= 0x80 ? json_utf8(at, end) : 0;
        if (n > 0) {
            memcpy(to, at, n);
            to += n;
            at += n;
            continue;
        }
        to += put_escape(to, *at++);
        /* It is longer than what it stands for. */
        sb->len = (size_t)(to - sb->data);
        to = axon_strbuf_room(sb, (size_t)(end - at) + MORE);
    }
    *to++ = '"';
    sb->len = (size_t)(to - sb->data);
}

void axon_strbuf_json_bool(axon_strbuf_t *sb, uint8_t val) {
    axon_strbuf_str(sb, (val & 1u) != 0 ? "true" : "false");
}

void axon_strbuf_json_duration(axon_strbuf_t *sb, int64_t ns) {
    axon_strbuf_bytes(sb, "\"", 1);
    axon_strbuf_duration(sb, ns);
    axon_strbuf_bytes(sb, "\"", 1);
}

/*
 * The fewest digits that are read as `val`, which is more than 0: writes them to `digits`,
 * without zeros at either end, and returns where the point goes, counted from the first.
 */
static int shortest(double val, bool is_f32, char digits[24]) {
    uint64_t found = 0;
    int power = 0;
    if (val < 0x1p53 && val == (double)(uint64_t)val) {
        found = (uint64_t)val;
        power = (int)axon_num_digits(found) - 1;
    } else {
        axon_num_shortest(val, is_f32, &found, &power);
    }
    size_t n = axon_num_ui64(digits, found);
    while (digits[n - 1] == '0') {
        n--;
    }
    digits[n] = '\0';
    return power + 1;
}

/* Writes a number as JavaScript does. */
static void write_float(axon_strbuf_t *sb, double val, bool is_f32) {
    if (!isfinite(val)) {
        axon_strbuf_str(sb, "null");
        return;
    }
    static constexpr size_t ROOM = 48;
    char *start = axon_strbuf_room(sb, ROOM);
    char *to = start;
    if (signbit(val)) {
        *to++ = '-';
        val = -val;
    }
    if (val == 0) {
        *to++ = '0';
        sb->len += (size_t)(to - start);
        return;
    }
    char digits[24] = {0};
    int point = shortest(val, is_f32, digits);
    int n = (int)strlen(digits);
    if (point > 21 || point <= -6) {
        *to++ = digits[0];
        if (n > 1) {
            *to++ = '.';
            memcpy(to, digits + 1, (size_t)n - 1);
            to += n - 1;
        }
        *to++ = 'e';
        *to++ = point > 0 ? '+' : '-';
        to += axon_num_ui64(to, (uint64_t)(point > 0 ? point - 1 : 1 - point));
    } else if (point <= 0) {
        memcpy(to, "0.000000", 8);
        to += 2 - point;
        memcpy(to, digits, sizeof digits);
        to += n;
    } else if (point < n) {
        memcpy(to, digits, sizeof digits);
        to[point] = '.';
        memcpy(to + point + 1, digits + point, sizeof digits - (size_t)point);
        to += n + 1;
    } else {
        memset(to, '0', 24);
        memcpy(to, digits, (size_t)n);
        to += point;
    }
    sb->len += (size_t)(to - start);
}

void axon_strbuf_json_f32(axon_strbuf_t *sb, float val) {
    write_float(sb, (double)val, true);
}

void axon_strbuf_json_f64(axon_strbuf_t *sb, double val) {
    write_float(sb, val, false);
}

/* Writes what json.parse() read, the value at `at` of a tape, with strings and numbers just
 * as they were. The lists and objects that are open are kept in a buffer and not on the
 * stack, so that they can be nested however deeply. `problem` is the length of what went
 * wrong if get() did not find a value, which makes it null. */
void axon_strbuf_json_value(axon_strbuf_t *sb, const char *text, int64_t len,
                            const axon_list_t *tape, int64_t at, int64_t problem) {
    typedef struct {
        size_t end;    /* on the tape */
        uint32_t left; /* elements or fields */
        bool object;
        bool first;
    } open_t;
    if (problem > 0) {
        axon_strbuf_str(sb, "null");
        return;
    }
    const int64_t *words = tape->data;
    size_t k = (size_t)at;
    axon_strbuf_t opened;
    axon_strbuf_init(&opened);
    for (;;) {
        int64_t word = words[k];
        json_kind_t kind = json_kind(word);
        if (kind == JSON_LIST || kind == JSON_OBJECT) {
            open_t list = {.end = k + json_span(words, k),
                           .left = (uint32_t)((uint64_t)words[k + 1] >> 32),
                           .object = kind == JSON_OBJECT,
                           .first = true};
            axon_strbuf_bytes(sb, list.object ? "{" : "[", 1);
            axon_strbuf_bytes(&opened, (const char *)&list, sizeof list);
            k += 2;
        } else {
            if (kind == JSON_INT) {
                axon_strbuf_i64(sb, word >> JSON_SHIFT);
            } else if (kind == JSON_BOOL) {
                axon_strbuf_json_bool(sb, (uint8_t)(word >> JSON_SHIFT));
            } else if (kind == JSON_NULL) {
                axon_strbuf_str(sb, "null");
            } else {
                size_t quote = kind != JSON_NUMBER;
                size_t start = json_start(word) - quote;
                size_t end = json_end(text, (size_t)len, word) + quote;
                axon_strbuf_bytes(sb, text + start, (int64_t)(end - start));
            }
            k++;
        }
        open_t *in = nullptr;
        for (;;) {
            if (opened.len == 0) {
                axon_strbuf_destroy(&opened);
                return;
            }
            in = (open_t *)(opened.data + opened.len) - 1;
            if (in->left > 0) {
                break;
            }
            axon_strbuf_bytes(sb, in->object ? "}" : "]", 1);
            k = in->end;
            opened.len -= sizeof *in;
        }
        size_t comma = !in->first;
        in->first = false;
        in->left--;
        if (in->object) {
            while (json_kind(words[k]) == JSON_NAME_DEAD) {
                k += 1 + json_span(words, k + 1);
            }
            size_t start = json_start(words[k]) - 1;
            size_t n = json_end(text, (size_t)len, words[k]) + 1 - start;
            char *to = axon_strbuf_room(sb, n + 2);
            to[0] = ',';
            memcpy(to + comma, text + start, n);
            to[comma + n] = ':';
            sb->len += comma + n + 1;
            k++;
        } else {
            axon_strbuf_bytes(sb, ",", (int64_t)comma);
        }
    }
}

/* A new line and two blanks for each list or object that is open. */
static void new_line(axon_strbuf_t *sb, size_t depth) {
    char *to = axon_strbuf_room(sb, 1 + depth * 2);
    to[0] = '\n';
    memset(to + 1, ' ', depth * 2);
    sb->len += 1 + depth * 2;
}

/* `text`, JSON without blanks, with each element and field on a line of its own. */
uint8_t axon_json_indent(const char *text, int64_t len, axon_str_t *out) {
    axon_strbuf_t sb;
    axon_strbuf_init(&sb);
    (void)axon_strbuf_room(&sb, (size_t)len + (size_t)len / 2);
    size_t depth = 0;
    for (const char *at = text, *end = text + len; at < end;) {
        /* Up to the next mark, and with it. Those in strings are none. */
        const char *from = at;
        while (at < end && *at != ',' && *at != ':' && *at != '[' && *at != '{' && *at != ']' &&
               *at != '}') {
            if (*at++ != '"') {
                continue;
            }
            for (;;) {
                at += json_plain((const uint8_t *)at, (const uint8_t *)end);
                if (*at == '"') {
                    at++;
                    break;
                }
                at += *at == '\\' ? 2 : 1;
            }
        }
        char c = at < end ? *at++ : 0;
        bool opens = c == '[' || c == '{';
        if (opens && at < end && *at == c + 2) {
            at++; /* an empty one */
            opens = false;
            c = 0;
        }
        if (c == ']' || c == '}') {
            axon_strbuf_bytes(&sb, from, at - 1 - from);
            new_line(&sb, --depth);
            from = at - 1;
        }
        axon_strbuf_bytes(&sb, from, at - from);
        if (c == ':') {
            axon_strbuf_bytes(&sb, " ", 1);
        } else if (opens || c == ',') {
            depth += opens;
            new_line(&sb, depth);
        }
    }
    int64_t n = 0;
    char *own = axon_strbuf_finish_rc(&sb, &n);
    *out = (axon_str_t){.ptr = own, .len = n, .owner = own};
    return 1;
}
