/*
 * runtime/json/write.c - Writing JSON, for std/json.
 *
 * The code that writes a shape, a list, and so on is made by the compiler for each type
 * (src/llvmgen/print/fmt.c), and calls the functions here for what is in them.
 */

#include "json/json.h"

#include <math.h>
#include <stdio.h>

/* Text of which something is not UTF-8 gets this character in the place of it. */
static const char NO_CHAR[] = "\xEF\xBF\xBD";

void xo_strbuf_json_str(xo_strbuf_t *sb, const char *ptr, int64_t len) {
    static const char hex[] = "0123456789abcdef";
    const uint8_t *at = (const uint8_t *)ptr;
    const uint8_t *end = at + len;
    const uint8_t *from = at; /* what is not written yet */
    size_t plain = json_plain(at, end);
    if (at + plain == end) {
        char *to = xo_strbuf_room(sb, plain + 2);
        to[0] = '"';
        if (plain > 0) {
            memcpy(to + 1, ptr, plain);
        }
        to[plain + 1] = '"';
        sb->len += plain + 2;
        return;
    }
    xo_strbuf_bytes(sb, "\"", 1);
    while (at < end) {
        at += json_plain(at, end);
        if (at == end) {
            break;
        }
        size_t n = *at >= 0x80 ? json_utf8(at, end) : 0;
        if (n > 0) {
            at += n;
            continue;
        }
        xo_strbuf_bytes(sb, (const char *)from, at - from);
        uint8_t c = *at++;
        from = at;
        char escape[6] = {'\\', (char)c, '0', '0'};
        int64_t length = 2;
        switch (c) {
        case '"':
        case '\\': break;
        case '\b': escape[1] = 'b'; break;
        case '\f': escape[1] = 'f'; break;
        case '\n': escape[1] = 'n'; break;
        case '\r': escape[1] = 'r'; break;
        case '\t': escape[1] = 't'; break;
        default:
            if (c >= 0x80) {
                memcpy(escape, NO_CHAR, sizeof NO_CHAR - 1);
                length = sizeof NO_CHAR - 1;
                break;
            }
            escape[1] = 'u';
            escape[4] = hex[c >> 4];
            escape[5] = hex[c & 15];
            length = 6;
        }
        xo_strbuf_bytes(sb, escape, length);
    }
    xo_strbuf_bytes(sb, (const char *)from, end - from);
    xo_strbuf_bytes(sb, "\"", 1);
}

void xo_strbuf_json_bool(xo_strbuf_t *sb, uint8_t val) {
    xo_strbuf_str(sb, (val & 1u) != 0 ? "true" : "false");
}

void xo_strbuf_json_duration(xo_strbuf_t *sb, int64_t ns) {
    xo_strbuf_bytes(sb, "\"", 1);
    xo_strbuf_duration(sb, ns);
    xo_strbuf_bytes(sb, "\"", 1);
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
        power = (int)xo_num_digits(found) - 1;
    } else {
        xo_num_shortest(val, is_f32, &found, &power);
    }
    size_t n = xo_num_ui64(digits, found);
    while (digits[n - 1] == '0') {
        n--;
    }
    digits[n] = '\0';
    return power + 1;
}

/* Writes a number as JavaScript does. */
static void write_float(xo_strbuf_t *sb, double val, bool is_f32) {
    if (!isfinite(val)) {
        xo_strbuf_str(sb, "null");
        return;
    }
    if (signbit(val)) {
        xo_strbuf_bytes(sb, "-", 1);
        val = -val;
    }
    if (val == 0) {
        xo_strbuf_bytes(sb, "0", 1);
        return;
    }
    static const char zeros[] = "00000000000000000000";
    char digits[24];
    int point = shortest(val, is_f32, digits);
    int n = (int)strlen(digits);
    if (point > 21 || point <= -6) {
        char power[16];
        xo_strbuf_bytes(sb, digits, 1);
        xo_strbuf_bytes(sb, ".", n > 1);
        xo_strbuf_bytes(sb, digits + 1, n - 1);
        snprintf(power, sizeof power, "e%+d", point - 1);
        xo_strbuf_str(sb, power);
    } else if (point <= 0) {
        xo_strbuf_bytes(sb, "0.", 2);
        xo_strbuf_bytes(sb, zeros, -point);
        xo_strbuf_bytes(sb, digits, n);
    } else {
        int before = point < n ? point : n;
        xo_strbuf_bytes(sb, digits, before);
        xo_strbuf_bytes(sb, zeros, point - before);
        xo_strbuf_bytes(sb, ".", point < n);
        xo_strbuf_bytes(sb, digits + before, n - before);
    }
}

void xo_strbuf_json_f32(xo_strbuf_t *sb, float val) {
    write_float(sb, (double)val, true);
}

void xo_strbuf_json_f64(xo_strbuf_t *sb, double val) {
    write_float(sb, val, false);
}

/* Writes what json.parse() read, the value at `at` of a tape, with strings and numbers just
 * as they were. The lists and objects that are open are kept in a buffer and not on the
 * stack, so that they can be nested however deeply. `problem` is the length of what went
 * wrong if get() did not find a value, which makes it null. */
void xo_strbuf_json_value(xo_strbuf_t *sb, const char *text, int64_t len, const xo_list_t *tape,
                          int64_t at, int64_t problem) {
    typedef struct {
        size_t end;    /* on the tape */
        uint32_t left; /* elements or fields */
        bool object;
        bool first;
    } open_t;
    if (problem > 0) {
        xo_strbuf_str(sb, "null");
        return;
    }
    const int64_t *words = tape->data;
    size_t k = (size_t)at;
    xo_strbuf_t opened;
    xo_strbuf_init(&opened);
    for (;;) {
        int64_t word = words[k];
        json_kind_t kind = json_kind(word);
        if (kind == JSON_LIST || kind == JSON_OBJECT) {
            open_t list = {.end = k + json_span(words, k),
                           .left = (uint32_t)((uint64_t)words[k + 1] >> 32),
                           .object = kind == JSON_OBJECT,
                           .first = true};
            xo_strbuf_bytes(sb, list.object ? "{" : "[", 1);
            xo_strbuf_bytes(&opened, (const char *)&list, sizeof list);
            k += 2;
        } else {
            if (kind == JSON_INT) {
                xo_strbuf_i64(sb, word >> JSON_SHIFT);
            } else if (kind == JSON_BOOL) {
                xo_strbuf_json_bool(sb, (uint8_t)(word >> JSON_SHIFT));
            } else if (kind == JSON_NULL) {
                xo_strbuf_str(sb, "null");
            } else {
                size_t quote = kind != JSON_NUMBER;
                size_t start = json_start(word) - quote;
                size_t end = json_end(text, (size_t)len, word) + quote;
                xo_strbuf_bytes(sb, text + start, (int64_t)(end - start));
            }
            k++;
        }
        open_t *in = nullptr;
        for (;;) {
            if (opened.len == 0) {
                xo_strbuf_destroy(&opened);
                return;
            }
            in = (open_t *)(opened.data + opened.len) - 1;
            if (in->left > 0) {
                break;
            }
            xo_strbuf_bytes(sb, in->object ? "}" : "]", 1);
            k = in->end;
            opened.len -= sizeof *in;
        }
        xo_strbuf_bytes(sb, ",", in->first ? 0 : 1);
        in->first = false;
        in->left--;
        if (in->object) {
            while (json_kind(words[k]) == JSON_NAME_DEAD) {
                k += 1 + json_span(words, k + 1);
            }
            size_t start = json_start(words[k]) - 1;
            size_t end = json_end(text, (size_t)len, words[k]) + 1;
            xo_strbuf_bytes(sb, text + start, (int64_t)(end - start));
            xo_strbuf_bytes(sb, ":", 1);
            k++;
        }
    }
}

static void new_line(xo_strbuf_t *sb, size_t depth) {
    static const char blanks[] = "                                ";
    xo_strbuf_bytes(sb, "\n", 1);
    for (size_t left = depth * 2; left > 0;) {
        size_t n = left < sizeof blanks - 1 ? left : sizeof blanks - 1;
        xo_strbuf_bytes(sb, blanks, (int64_t)n);
        left -= n;
    }
}

/* `text`, JSON without blanks, with each element and field on a line of its own. */
uint8_t xo_json_indent(const char *text, int64_t len, xo_str_t *out) {
    xo_strbuf_t sb;
    xo_strbuf_init(&sb);
    size_t depth = 0;
    for (const char *at = text, *end = text + len; at < end;) {
        char c = *at;
        if (c == '"') {
            const char *from = at++;
            while (*at != '"') {
                at += *at == '\\' ? 2 : 1;
            }
            at++;
            xo_strbuf_bytes(&sb, from, at - from);
            continue;
        }
        at++;
        if ((c == '[' || c == '{') && at < end && *at == c + 2) {
            xo_strbuf_bytes(&sb, at - 1, 2); /* an empty one */
            at++;
            continue;
        }
        if (c == ']' || c == '}') {
            new_line(&sb, --depth);
        }
        xo_strbuf_bytes(&sb, &c, 1);
        if (c == '[' || c == '{') {
            new_line(&sb, ++depth);
        } else if (c == ',') {
            new_line(&sb, depth);
        } else if (c == ':') {
            xo_strbuf_bytes(&sb, " ", 1);
        }
    }
    int64_t n = 0;
    char *own = xo_strbuf_finish_rc(&sb, &n);
    *out = (xo_str_t){.ptr = own, .len = n, .owner = own};
    return 1;
}
