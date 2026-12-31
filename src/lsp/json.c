/*
 * lsp/json.c - Reads and writes the JSON that `xo lsp` and an editor send each other.
 */

#include "lsp/json.h"

#include <stdlib.h>
#include <string.h>

constexpr uint32_t MAX_DEPTH = 64;

typedef struct reader_t {
    arena_t *arena;
    const char *at;
    const char *end;
    uint32_t depth;
} reader_t;

static void skip_space(reader_t *r) {
    while (r->at < r->end &&
           (*r->at == ' ' || *r->at == '\t' || *r->at == '\n' || *r->at == '\r')) {
        r->at++;
    }
}

static bool take(reader_t *r, char c) {
    skip_space(r);
    if (r->at < r->end && *r->at == c) {
        r->at++;
        return true;
    }
    return false;
}

static bool take_word(reader_t *r, const char *word) {
    size_t len = strlen(word);
    if ((size_t)(r->end - r->at) < len || memcmp(r->at, word, len) != 0) {
        return false;
    }
    r->at += len;
    return true;
}

/* Reads the 4 digits after `\u`. */
static bool read_hex4(reader_t *r, uint32_t *out) {
    if (r->end - r->at < 4) {
        return false;
    }
    uint32_t value = 0;
    for (int i = 0; i < 4; i++) {
        char c = *r->at++;
        uint32_t digit = c >= '0' && c <= '9'   ? (uint32_t)(c - '0')
                         : c >= 'a' && c <= 'f' ? (uint32_t)(c - 'a') + 10
                         : c >= 'A' && c <= 'F' ? (uint32_t)(c - 'A') + 10
                                                : 16;
        if (digit == 16) {
            return false;
        }
        value = value * 16 + digit;
    }
    *out = value;
    return true;
}

static char *put_utf8(char *to, uint32_t c) {
    if (c < 0x80) {
        *to++ = (char)c;
    } else if (c < 0x800) {
        *to++ = (char)(0xC0 | c >> 6);
        *to++ = (char)(0x80 | (c & 0x3F));
    } else if (c < 0x10000) {
        *to++ = (char)(0xE0 | c >> 12);
        *to++ = (char)(0x80 | (c >> 6 & 0x3F));
        *to++ = (char)(0x80 | (c & 0x3F));
    } else {
        *to++ = (char)(0xF0 | c >> 18);
        *to++ = (char)(0x80 | (c >> 12 & 0x3F));
        *to++ = (char)(0x80 | (c >> 6 & 0x3F));
        *to++ = (char)(0x80 | (c & 0x3F));
    }
    return to;
}

/* Reads what is after `\u`, and the second half of a pair if this is the first. */
static bool read_escaped_char(reader_t *r, uint32_t *out) {
    uint32_t c = 0;
    if (!read_hex4(r, &c)) {
        return false;
    }
    if (c >= 0xD800 && c < 0xDC00) {
        const char *before = r->at;
        uint32_t low = 0;
        if (take_word(r, "\\u") && read_hex4(r, &low) && low >= 0xDC00 && low < 0xE000) {
            c = 0x10000 + ((c - 0xD800) << 10) + (low - 0xDC00);
        } else {
            r->at = before;
            c = 0xFFFD;
        }
    } else if (c >= 0xDC00 && c < 0xE000) {
        c = 0xFFFD;
    }
    *out = c;
    return true;
}

/* Reads a text whose first quote is taken already. */
static bool read_text(reader_t *r, str_t *out) {
    const char *start = r->at;
    bool escaped = false;
    while (r->at < r->end && *r->at != '"') {
        if ((unsigned char)*r->at < 0x20) {
            return false;
        }
        escaped = escaped || *r->at == '\\';
        r->at += *r->at == '\\' ? 2 : 1;
    }
    if (r->at >= r->end) {
        return false;
    }
    const char *close = r->at;
    if (!escaped) {
        *out = (str_t){.ptr = start, .len = (size_t)(close - start)};
        r->at = close + 1;
        return true;
    }
    /* What an escape stands for is never longer than the escape. */
    char *text = arena_alloc(r->arena, (size_t)(close - start));
    if (text == nullptr) {
        return false;
    }
    char *to = text;
    r->at = start;
    while (r->at < close) {
        if (*r->at != '\\') {
            *to++ = *r->at++;
            continue;
        }
        r->at++;
        uint32_t c = 0;
        switch (*r->at++) {
        case '"': *to++ = '"'; break;
        case '\\': *to++ = '\\'; break;
        case '/': *to++ = '/'; break;
        case 'b': *to++ = '\b'; break;
        case 'f': *to++ = '\f'; break;
        case 'n': *to++ = '\n'; break;
        case 'r': *to++ = '\r'; break;
        case 't': *to++ = '\t'; break;
        case 'u':
            if (!read_escaped_char(r, &c)) {
                return false;
            }
            to = put_utf8(to, c);
            break;
        default: return false;
        }
    }
    *out = (str_t){.ptr = text, .len = (size_t)(to - text)};
    r->at = close + 1;
    return true;
}

static bool read_number(reader_t *r, json_t *out) {
    const char *start = r->at;
    while (r->at < r->end && *r->at != '\0' && strchr("+-0123456789.eE", *r->at) != nullptr) {
        r->at++;
    }
    char digits[64];
    size_t len = (size_t)(r->at - start);
    if (len == 0 || len >= sizeof digits) {
        return false;
    }
    memcpy(digits, start, len);
    digits[len] = '\0';
    char *stop = nullptr;
    out->number = strtod(digits, &stop);
    out->text = (str_t){.ptr = start, .len = len};
    return stop == digits + len;
}

static json_t *read_value(reader_t *r);

/* Reads the rest of a list or an object, up to `close`. */
static bool read_items(reader_t *r, json_t *out, char close) {
    if (take(r, close)) {
        return true;
    }
    json_t **next = &out->first;
    do {
        str_t key = {};
        if (close == '}' && (!take(r, '"') || !read_text(r, &key) || !take(r, ':'))) {
            return false;
        }
        json_t *item = read_value(r);
        if (item == nullptr) {
            return false;
        }
        item->key = key;
        *next = item;
        next = &item->next;
    } while (take(r, ','));
    return take(r, close);
}

static json_t *read_value(reader_t *r) {
    json_t *out = arena_new(r->arena, json_t);
    if (out == nullptr || r->depth >= MAX_DEPTH) {
        return nullptr;
    }
    r->depth++;
    bool ok = true;
    if (take(r, '{')) {
        out->kind = JSON_OBJECT;
        ok = read_items(r, out, '}');
    } else if (take(r, '[')) {
        out->kind = JSON_LIST;
        ok = read_items(r, out, ']');
    } else if (take(r, '"')) {
        out->kind = JSON_TEXT;
        ok = read_text(r, &out->text);
    } else if (take_word(r, "true")) {
        out->kind = JSON_BOOL;
        out->is_true = true;
    } else if (take_word(r, "false")) {
        out->kind = JSON_BOOL;
    } else if (!take_word(r, "null")) {
        out->kind = JSON_NUMBER;
        ok = read_number(r, out);
    }
    r->depth--;
    return ok ? out : nullptr;
}

json_t *json_read(arena_t *arena, str_t src) {
    reader_t r = {.arena = arena, .at = src.ptr, .end = src.ptr + src.len};
    json_t *value = read_value(&r);
    skip_space(&r);
    return r.at == r.end ? value : nullptr;
}

const json_t *json_at(const json_t *value, const char *path) {
    static const json_t nothing = {};
    while (value != nullptr && *path != '\0') {
        size_t len = strcspn(path, ".");
        const json_t *item = value->kind == JSON_OBJECT ? value->first : nullptr;
        while (item != nullptr && !str_eq(item->key, (str_t){.ptr = path, .len = len})) {
            item = item->next;
        }
        value = item;
        path += path[len] == '.' ? len + 1 : len;
    }
    return value != nullptr ? value : &nothing;
}

str_t json_text_at(const json_t *value, const char *path) {
    const json_t *found = json_at(value, path);
    return found->kind == JSON_TEXT ? found->text : (str_t){.ptr = "", .len = 0};
}

uint32_t json_u32_at(const json_t *value, const char *path, uint32_t missing) {
    const json_t *found = json_at(value, path);
    return found->kind == JSON_NUMBER && found->number >= 0 && found->number <= UINT32_MAX
               ? (uint32_t)found->number
               : missing;
}

/* The length of the UTF-8 character at the start of `text`, or 0 if there is none. */
static size_t utf8_len(str_t text) {
    unsigned char c = (unsigned char)text.ptr[0];
    size_t len = c < 0x80 ? 1 : c >= 0xC2 && c < 0xE0 ? 2 : c >= 0xE0 && c < 0xF0 ? 3
                 : c >= 0xF0 && c < 0xF5              ? 4
                                                      : 0;
    if (len == 0 || len > text.len) {
        return 0;
    }
    for (size_t i = 1; i < len; i++) {
        if (((unsigned char)text.ptr[i] & 0xC0) != 0x80) {
            return 0;
        }
    }
    unsigned char second = len > 2 ? (unsigned char)text.ptr[1] : 0;
    bool bad = (c == 0xE0 && second < 0xA0) || (c == 0xED && second >= 0xA0) ||
               (c == 0xF0 && second < 0x90) || (c == 0xF4 && second >= 0x90);
    return bad ? 0 : len;
}

void json_write_text(FILE *out, str_t text) {
    fputc('"', out);
    for (size_t i = 0; i < text.len;) {
        unsigned char c = (unsigned char)text.ptr[i];
        size_t len = utf8_len(str_slice(text, i, text.len));
        if (c == '"' || c == '\\') {
            fputc('\\', out);
            fputc(c, out);
        } else if (c == '\n') {
            fputs("\\n", out);
        } else if (c < 0x20) {
            fprintf(out, "\\u%04x", c);
        } else if (len == 0) {
            fputs("\\ufffd", out);
        } else {
            fwrite(text.ptr + i, 1, len, out);
        }
        i += len > 0 ? len : 1;
    }
    fputc('"', out);
}

void json_write_id(FILE *out, const json_t *id) {
    if (id->kind == JSON_TEXT) {
        json_write_text(out, id->text);
    } else if (id->kind == JSON_NUMBER) {
        fprintf(out, "%.*s", STR_ARG(id->text));
    } else {
        fputs("null", out);
    }
}
