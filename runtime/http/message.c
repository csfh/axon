/*
 * runtime/http/message.c - Reading the text of requests and replies (see http.h).
 *
 * All of it comes from strangers. Where the rules (RFC 9112) let a reader guess what a sender
 * meant, two readers can guess differently, and then one takes for a request what the other
 * took for a body. So this one refuses.
 */

#define _GNU_SOURCE

#include "http/http.h"

#include <string.h>

/* How much may come between the data of two chunks, or after the last one. */
static constexpr size_t MAX_CHUNK_LINES = 64 * 1024;

static char lower(char c) {
    return c >= 'A' && c <= 'Z' ? (char)(c + ('a' - 'A')) : c;
}

bool http_same(http_text_t a, const char *b, size_t b_len) {
    if (a.len != b_len) {
        return false;
    }
    for (size_t i = 0; i < b_len; i++) {
        if (lower(a.ptr[i]) != lower(b[i])) {
            return false;
        }
    }
    return true;
}

static http_text_t trim(http_text_t text) {
    while (text.len > 0 && (text.ptr[0] == ' ' || text.ptr[0] == '\t')) {
        text.ptr++;
        text.len--;
    }
    while (text.len > 0 && (text.ptr[text.len - 1] == ' ' || text.ptr[text.len - 1] == '\t')) {
        text.len--;
    }
    return text;
}

size_t http_head_end(http_text_t text, size_t *seen) {
    /* A blank line ends in "\n\n" or "\n\r\n", which may have begun before. */
    size_t at = *seen > 2 ? *seen - 2 : 0;
    const char *end = text.ptr + text.len;
    const char *nl = text.len > at ? memchr(text.ptr + at, '\n', text.len - at) : nullptr;
    while (nl != nullptr) {
        if (end - nl >= 2 && nl[1] == '\n') {
            return (size_t)(nl + 2 - text.ptr);
        }
        if (end - nl >= 3 && nl[1] == '\r' && nl[2] == '\n') {
            return (size_t)(nl + 3 - text.ptr);
        }
        nl = end - nl > 1 ? memchr(nl + 1, '\n', (size_t)(end - nl - 1)) : nullptr;
    }
    *seen = text.len;
    return 0;
}

bool http_is_token(http_text_t name) {
    for (size_t i = 0; i < name.len; i++) {
        char c = lower(name.ptr[i]);
        bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                  (c != '\0' && strchr("!#$%&'*+-.^_`|~", c) != nullptr);
        if (!ok) {
            return false;
        }
    }
    return name.len > 0;
}

bool http_is_value(http_text_t value) {
    for (size_t i = 0; i < value.len; i++) {
        unsigned char c = (unsigned char)value.ptr[i];
        if ((c < 0x20 && c != '\t') || c == 0x7f) {
            return false;
        }
    }
    return true;
}

const char *http_read_headers(http_text_t text, axon_strbuf_t *sb) {
    static const char NO_HEADER[] = "a line among its headers is no header";
    size_t at = 0;
    size_t start = sb->len;
    while (at < text.len) {
        const char *nl = memchr(text.ptr + at, '\n', text.len - at);
        size_t end = nl != nullptr ? (size_t)(nl - text.ptr) : text.len;
        http_text_t line = {text.ptr + at, end - at};
        at = end + 1;
        if (line.len > 0 && line.ptr[line.len - 1] == '\r') {
            line.len--;
        }
        if (line.len == 0) {
            break;
        }
        if (line.ptr[0] == ' ' || line.ptr[0] == '\t') {
            /* Long ago a value could go on in the next line. */
            http_text_t more = trim(line);
            if (sb->len == start || !http_is_value(more)) {
                return NO_HEADER;
            }
            /* One blank between both parts, if there are both. */
            sb->len--;
            bool empty = sb->data[sb->len - 1] == ' ';
            axon_strbuf_str(sb, empty || more.len == 0 ? "" : " ");
            axon_strbuf_bytes(sb, more.ptr, (int64_t)more.len);
            axon_strbuf_str(sb, "\n");
            continue;
        }
        const char *colon = memchr(line.ptr, ':', line.len);
        size_t name_len = colon != nullptr ? (size_t)(colon - line.ptr) : 0;
        if (!http_is_token((http_text_t){line.ptr, name_len})) {
            return NO_HEADER;
        }
        http_text_t value = trim((http_text_t){colon + 1, line.len - name_len - 1});
        if (!http_is_value(value)) {
            return NO_HEADER;
        }
        axon_strbuf_bytes(sb, line.ptr, (int64_t)name_len);
        axon_strbuf_str(sb, ": ");
        axon_strbuf_bytes(sb, value.ptr, (int64_t)value.len);
        axon_strbuf_str(sb, "\n");
    }
    return nullptr;
}

bool http_find(http_text_t headers, const char *name, size_t name_len, size_t *at,
               http_text_t *value) {
    while (*at < headers.len) {
        const char *line = headers.ptr + *at;
        size_t left = headers.len - *at;
        const char *nl = memchr(line, '\n', left);
        size_t len = nl != nullptr ? (size_t)(nl - line) : left;
        *at += len + (nl != nullptr ? 1 : 0);
        if (len >= name_len + 2 && line[name_len] == ':' &&
            http_same((http_text_t){line, name_len}, name, name_len)) {
            *value = (http_text_t){line + name_len + 2, len - name_len - 2};
            return true;
        }
    }
    return false;
}

/* The part of a list before the next comma. */
static bool next_word(http_text_t *list, http_text_t *word) {
    if (list->ptr == nullptr) {
        return false;
    }
    const char *comma = list->len > 0 ? memchr(list->ptr, ',', list->len) : nullptr;
    size_t len = comma != nullptr ? (size_t)(comma - list->ptr) : list->len;
    *word = trim((http_text_t){list->ptr, len});
    *list = comma != nullptr ? (http_text_t){comma + 1, list->len - len - 1} : (http_text_t){0};
    return true;
}

bool http_has_word(http_text_t headers, const char *name, const char *word) {
    size_t at = 0;
    http_text_t list = {0};
    while (http_find(headers, name, strlen(name), &at, &list)) {
        http_text_t part = {0};
        while (next_word(&list, &part)) {
            if (http_same(part, word, strlen(word))) {
                return true;
            }
        }
    }
    return false;
}

const char *http_framing(http_text_t headers, bool of_request, http_framing_t *out,
                         uint64_t *length) {
    static const char WRONG_LENGTH[] = "its Content-Length is not one number";
    *out = HTTP_NONE;
    *length = 0;
    size_t at = 0;
    http_text_t list = {0};
    http_text_t word = {0};
    while (http_find(headers, "Transfer-Encoding", 17, &at, &list)) {
        while (next_word(&list, &word)) {
            /* Only this one has to be understood by everybody, and we asked for no other. */
            if (*out == HTTP_CHUNKED || !http_same(word, "chunked", 7)) {
                return "its Transfer-Encoding is not chunked";
            }
            *out = HTTP_CHUNKED;
        }
    }
    at = 0;
    while (http_find(headers, "Content-Length", 14, &at, &list)) {
        if (*out == HTTP_CHUNKED) {
            return of_request ? "it has both a Content-Length and a Transfer-Encoding" : nullptr;
        }
        while (next_word(&list, &word)) {
            uint64_t n = 0;
            for (size_t i = 0; i < word.len; i++) {
                if (word.ptr[i] < '0' || word.ptr[i] > '9' || n > INT64_MAX / 10 - 1) {
                    return WRONG_LENGTH;
                }
                n = n * 10 + (uint64_t)(word.ptr[i] - '0');
            }
            if (word.len == 0 || (*out == HTTP_LENGTH && n != *length)) {
                return WRONG_LENGTH;
            }
            *out = HTTP_LENGTH;
            *length = n;
        }
    }
    return nullptr;
}

static int hex_digit(char c) {
    c = lower(c);
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

/* Goes on by one character that is not data. */
static bool chunk_step(http_chunks_t *c, char ch) {
    c->line++;
    if (c->line > MAX_CHUNK_LINES) {
        return false;
    }
    int digit = 0;
    switch (c->state) {
    case CHUNK_SIZE:
        digit = hex_digit(ch);
        if (digit >= 0) {
            c->left = c->left * 16 + (uint64_t)digit;
            return ++c->digits <= 15;
        }
        c->state = CHUNK_EXTRA;
        if (c->digits == 0 || strchr("\r\n; \t", ch) == nullptr || ch == '\0') {
            return false;
        }
        [[fallthrough]];
    case CHUNK_EXTRA:
        if (ch == '\n') {
            c->state = c->left > 0 ? CHUNK_DATA : CHUNK_TRAILER;
            c->digits = 0; /* in the lines at the end, whether there is something in one */
            c->line = 0;
        }
        return true;
    case CHUNK_DATA_END:
        if (ch == '\n') {
            c->state = CHUNK_SIZE;
            c->digits = 0;
            return true;
        }
        return ch == '\r' && c->digits++ == 0;
    case CHUNK_TRAILER:
        /* Nobody needs these lines. The first empty one is the end. */
        if (ch == '\n') {
            c->state = c->digits == 0 ? CHUNK_DONE : CHUNK_TRAILER;
            c->digits = 0;
        } else if (ch != '\r') {
            c->digits = 1;
        }
        return true;
    case CHUNK_DATA:
    case CHUNK_DONE:
        break;
    }
    return false;
}

size_t http_unchunk(http_chunks_t *c, char *buf, size_t len, size_t *used) {
    size_t out = 0;
    size_t at = 0;
    while (at < len && c->state != CHUNK_DONE) {
        if (c->state != CHUNK_DATA) {
            if (!chunk_step(c, buf[at++])) {
                return SIZE_MAX;
            }
            continue;
        }
        size_t n = len - at < c->left ? len - at : (size_t)c->left;
        memmove(buf + out, buf + at, n);
        out += n;
        at += n;
        c->left -= n;
        if (c->left == 0) {
            c->state = CHUNK_DATA_END;
            c->digits = 0;
        }
    }
    *used = at;
    return out;
}
