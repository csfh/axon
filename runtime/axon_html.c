/*
 * runtime/axon_html.c - `std/html`: text in HTML pages, and pages with places to fill.
 */

#include "axon_internal.h"

#include <string.h>

/* Adds `text` so that it is only text, also inside of quotes. */
static void put_escaped(axon_strbuf_t *sb, const char *text, size_t len) {
    size_t from = 0;
    for (size_t i = 0; i < len; i++) {
        const char *as = nullptr;
        switch (text[i]) {
        case '&':
            as = "&amp;";
            break;
        case '<':
            as = "&lt;";
            break;
        case '>':
            as = "&gt;";
            break;
        case '"':
            as = "&quot;";
            break;
        case '\'':
            as = "&#39;";
            break;
        default:
            continue;
        }
        axon_strbuf_bytes(sb, text + from, (int64_t)(i - from));
        axon_strbuf_str(sb, as);
        from = i + 1;
    }
    axon_strbuf_bytes(sb, text + from, (int64_t)(len - from));
}

static void finish(axon_strbuf_t *sb, axon_str_t *out) {
    *out = axon_rc_str(sb->data, sb->len);
    axon_strbuf_destroy(sb);
}

void axon_html_escape(const char *ptr, int64_t len, axon_str_t *out) {
    axon_strbuf_t sb;
    axon_strbuf_init(&sb);
    put_escaped(&sb, ptr, (size_t)len);
    finish(&sb, out);
}

/* --- The values, as std/json writes them: without blanks, and always right --- */

static size_t string_end(const char *json, size_t len, size_t at) {
    for (at++; at < len && json[at] != '"'; at++) {
        at += json[at] == '\\';
    }
    return at + 1;
}

static size_t value_end(const char *json, size_t len, size_t at) {
    size_t depth = 0;
    while (at < len) {
        char c = json[at];
        if (c == '"') {
            at = string_end(json, len, at);
            continue;
        }
        if (depth == 0 && (c == ',' || c == '}')) {
            return at;
        }
        depth += c == '{' || c == '[';
        depth -= c == '}' || c == ']';
        at++;
    }
    return at;
}

static uint32_t hex4(const char *at) {
    uint32_t v = 0;
    for (size_t i = 0; i < 4; i++) {
        char c = at[i];
        v = v << 4 | (uint32_t)(c <= '9' ? c - '0' : (c | 32) - 'a' + 10);
    }
    return v;
}

/* Sets `sb` to the text of the string json[at..end), which has its quotes. */
static void read_string(const char *json, size_t at, size_t end, axon_strbuf_t *sb) {
    sb->len = 0;
    for (size_t i = at + 1; i + 1 < end; i++) {
        if (json[i] != '\\') {
            size_t from = i;
            while (i + 1 < end && json[i] != '\\') {
                i++;
            }
            axon_strbuf_bytes(sb, json + from, (int64_t)(i - from));
            i--;
            continue;
        }
        i++;
        static const char FROM[] = "nrtbf";
        static const char TO[] = "\n\r\t\b\f";
        const char *known = strchr(FROM, json[i]);
        char c = known != nullptr ? TO[known - FROM] : json[i];
        if (json[i] == 'u' && i + 4 < end) { /* only control characters are written like this */
            c = (char)hex4(json + i + 1);
            i += 4;
        }
        axon_strbuf_bytes(sb, &c, 1);
    }
}

/* Sets `value` to what the object `json` has for `name`, or returns false. */
static bool look_up(const char *json, size_t len, const char *name, size_t name_len,
                    axon_strbuf_t *value) {
    if (len == 0 || json[0] != '{') {
        return false;
    }
    for (size_t at = 1; at < len && json[at] == '"';) {
        size_t colon = string_end(json, len, at);
        read_string(json, at, colon, value);
        size_t from = colon + 1;
        size_t end = value_end(json, len, from);
        if (value->len == name_len &&
            (name_len == 0 || memcmp(value->data, name, name_len) == 0)) {
            value->len = 0;
            if (json[from] == '"') {
                read_string(json, from, end, value);
            } else if (end - from != 4 || memcmp(json + from, "null", 4) != 0) {
                axon_strbuf_bytes(value, json + from, (int64_t)(end - from));
            }
            return true;
        }
        at = end + 1;
    }
    return false;
}

/*
 * Puts values into `page`: escaped for {{name}}, and as they are for {{{name}}}. A name that
 * has no value stays there, to be seen.
 */
void axon_html_fill(const char *page, int64_t page_len, const char *json, int64_t json_len,
                    axon_str_t *out) {
    size_t len = (size_t)page_len;
    axon_strbuf_t sb;
    axon_strbuf_t value;
    axon_strbuf_init(&sb);
    axon_strbuf_init(&value);
    size_t from = 0;
    for (size_t at = 0; at + 1 < len;) {
        const char *brace = memchr(page + at, '{', len - at - 1);
        if (brace == nullptr) {
            break;
        }
        at = (size_t)(brace - page);
        if (page[at + 1] != '{') {
            at++;
            continue;
        }
        size_t n = at + 2 < len && page[at + 2] == '{' ? 3 : 2;
        size_t start = at + n;
        size_t stop = start; /* a name has no braces in it */
        while (stop < len && page[stop] != '}' && page[stop] != '{') {
            stop++;
        }
        if (len - stop < n || memcmp(page + stop, "}}}", n) != 0) {
            at++;
            continue;
        }
        size_t end = stop + n;
        while (start < stop && page[start] == ' ') {
            start++;
        }
        while (start < stop && page[stop - 1] == ' ') {
            stop--;
        }
        if (!look_up(json, (size_t)json_len, page + start, stop - start, &value)) {
            at = end;
            continue;
        }
        axon_strbuf_bytes(&sb, page + from, (int64_t)(at - from));
        if (n == 3) {
            axon_strbuf_bytes(&sb, value.data, (int64_t)value.len);
        } else {
            put_escaped(&sb, value.data, value.len);
        }
        at = end;
        from = end;
    }
    axon_strbuf_bytes(&sb, page + from, (int64_t)(len - from));
    axon_strbuf_destroy(&value);
    finish(&sb, out);
}
