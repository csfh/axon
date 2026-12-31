/*
 * runtime/json/read.c - Reading JSON, for std/json.
 *
 * Nothing here calls itself, so however deeply a text is nested, it needs no stack.
 */

#include "json/json.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/random.h>

/* Offsets have to fit in 31 bits, so that no word is negative because of one. */
static constexpr size_t TEXT_MAX = INT32_MAX;
/* An object or list with more than this has an index. */
static constexpr uint32_t INDEX_FROM = 16;

typedef struct {
    const uint8_t *text;
    size_t len;
    size_t at;       /* the next byte */
    axon_list_t *tape;
    int64_t *words;  /* of `tape` */
    size_t nwords;
    size_t cap;
    axon_str_t *error; /* what to say, once something is wrong */
} reader_t;

/* Text */

size_t json_utf8(const uint8_t *at, const uint8_t *end) {
    static const struct {
        uint8_t from, to;   /* the first byte */
        uint8_t low, high;  /* the second, which rules out what is not a character */
        uint8_t len;
    } forms[] = {
        {0xC2, 0xDF, 0x80, 0xBF, 2}, {0xE0, 0xE0, 0xA0, 0xBF, 3}, {0xE1, 0xEC, 0x80, 0xBF, 3},
        {0xED, 0xED, 0x80, 0x9F, 3}, {0xEE, 0xEF, 0x80, 0xBF, 3}, {0xF0, 0xF0, 0x90, 0xBF, 4},
        {0xF1, 0xF3, 0x80, 0xBF, 4}, {0xF4, 0xF4, 0x80, 0x8F, 4},
    };
    for (size_t i = 0; i < sizeof forms / sizeof forms[0]; i++) {
        if (at[0] < forms[i].from || at[0] > forms[i].to) {
            continue;
        }
        size_t len = forms[i].len;
        if ((size_t)(end - at) < len || at[1] < forms[i].low || at[1] > forms[i].high) {
            return 0;
        }
        for (size_t k = 2; k < len; k++) {
            if ((at[k] & 0xC0) != 0x80) {
                return 0;
            }
        }
        return len;
    }
    return 0;
}

/* The value of the four hex digits at `at`, or -1. */
static int32_t hex4(const uint8_t *at, const uint8_t *end) {
    if (end - at < 4) {
        return -1;
    }
    int32_t value = 0;
    for (int i = 0; i < 4; i++) {
        uint8_t c = at[i];
        int32_t digit = c >= '0' && c <= '9'                   ? c - '0'
                        : (c | 0x20) >= 'a' && (c | 0x20) <= 'f' ? (c | 0x20) - 'a' + 10
                                                                 : -1;
        if (digit < 0) {
            return -1;
        }
        value = value * 16 + digit;
    }
    return value;
}

/* Writes a character as UTF-8 and returns its length. */
static size_t put_char(uint8_t *out, uint32_t c) {
    if (c < 0x80) {
        out[0] = (uint8_t)c;
        return 1;
    }
    size_t len = c < 0x800 ? 2 : c < 0x10000 ? 3 : 4;
    for (size_t i = len - 1; i > 0; i--) {
        out[i] = (uint8_t)(0x80 | (c & 0x3F));
        c >>= 6;
    }
    out[0] = (uint8_t)((0xF00u >> len) | c);
    return len;
}

/* What the escape at `*at` stands for, a valid one, and moves on to what follows it. Half
 * of a surrogate pair is no character, and gives the one that says so. */
static uint32_t escaped_char(const uint8_t **at, const uint8_t *end) {
    uint8_t c = (*at)[1];
    *at += 2;
    switch (c) {
    case 'b': return '\b';
    case 'f': return '\f';
    case 'n': return '\n';
    case 'r': return '\r';
    case 't': return '\t';
    case 'u': break;
    default: return c;
    }
    uint32_t first = (uint32_t)hex4(*at, end);
    *at += 4;
    if (first < 0xD800 || first > 0xDFFF) {
        return first;
    }
    if (first < 0xDC00 && end - *at >= 6 && (*at)[0] == '\\' && (*at)[1] == 'u') {
        int32_t second = hex4(*at + 2, end);
        if (second >= 0xDC00 && second <= 0xDFFF) {
            *at += 6;
            return 0x10000 + ((first - 0xD800) << 10) + ((uint32_t)second - 0xDC00);
        }
    }
    return 0xFFFD;
}

/* Writes at..end without escapes to `out`, which is never longer, and returns the length. */
static size_t unescape(uint8_t *out, const uint8_t *at, const uint8_t *end) {
    uint8_t *to = out;
    while (at < end) {
        const uint8_t *next = memchr(at, '\\', (size_t)(end - at));
        size_t plain = (size_t)((next != nullptr ? next : end) - at);
        memcpy(to, at, plain);
        to += plain;
        at += plain;
        if (next != nullptr) {
            to += put_char(to, escaped_char(&at, end));
        }
    }
    return (size_t)(to - out);
}

size_t json_end(const char *text, size_t len, int64_t word) {
    size_t at = json_start(word);
    size_t n = ((uint64_t)word >> JSON_SHIFT) & JSON_LEN_MAX;
    if (n < JSON_LEN_MAX) {
        return at + n;
    }
    /* Only strings are this long. */
    while (at < len && text[at] != '"') {
        at += text[at] == '\\' ? 2 : 1;
    }
    return at;
}

/* Says what is wrong at `at`, with the line and the column in characters. Always false. */
static bool fail(reader_t *r, size_t at, const char *before, const char *what, const char *after) {
    size_t line = 1;
    size_t from = 0;
    for (const uint8_t *nl; (nl = memchr(r->text + from, '\n', at - from)) != nullptr; line++) {
        from = (size_t)(nl - r->text) + 1;
    }
    size_t column = 1;
    for (size_t i = from; i < at; i++) {
        column += (r->text[i] & 0xC0) != 0x80;
    }
    char msg[256];
    int n = snprintf(msg, sizeof msg, "line %zu, column %zu: %s%s%s", line, column, before, what,
                     after);
    *r->error = axon_rc_str(msg, (size_t)n);
    return false;
}

static bool wrong(reader_t *r, size_t at, const char *what) {
    return fail(r, at, "", what, "");
}

static bool at_comment(const reader_t *r) {
    const uint8_t *at = r->text + r->at;
    return r->len - r->at >= 2 && at[0] == '/' && (at[1] == '/' || at[1] == '*');
}

static bool expected(reader_t *r, const char *what) {
    return at_comment(r) ? wrong(r, r->at, "JSON has no comments")
                         : fail(r, r->at, "expected ", what,
                                r->at == r->len ? ", but the text ends" : "");
}

/* The tape */

static void make_room(reader_t *r, size_t more) {
    if (more <= r->cap - r->nwords) {
        return;
    }
    r->tape->len = (int64_t)r->nwords;
    axon_list_reserve(r->tape, (int64_t)(r->nwords + more), sizeof *r->words, alignof(int64_t));
    r->words = r->tape->data;
    r->cap = (size_t)r->tape->cap;
}

static inline void add_word(reader_t *r, uint64_t word) {
    if (r->nwords == r->cap) {
        make_room(r, 1);
    }
    r->words[r->nwords++] = (int64_t)word;
}

static inline void add_part(reader_t *r, uint64_t kind, size_t start, size_t end) {
    uint64_t n = end - start < JSON_LEN_MAX ? end - start : JSON_LEN_MAX;
    add_word(r, (uint64_t)start << 32 | n << JSON_SHIFT | kind);
}

/* Names of fields */

typedef struct {
    const uint8_t *ptr;
    size_t len;
    uint8_t *own; /* from malloc(), if there were escapes in it */
} name_t;

static name_t name_of(const uint8_t *text, size_t len, int64_t word) {
    const uint8_t *from = text + json_start(word);
    size_t n = json_end((const char *)text, len, word) - json_start(word);
    if (json_kind(word) != JSON_NAME_ESCAPED) {
        return (name_t){.ptr = from, .len = n};
    }
    uint8_t *own = malloc(n);
    if (own == nullptr) {
        axon_rt_fatal("out of memory");
    }
    return (name_t){.ptr = own, .len = unescape(own, from, from + n), .own = own};
}

static bool same_text(const uint8_t *a, size_t alen, const uint8_t *b, size_t blen) {
    return alen == blen && (alen == 0 || memcmp(a, b, alen) == 0);
}

static bool same_name(const uint8_t *text, size_t len, int64_t a, int64_t b) {
    if (json_kind(a) == JSON_NAME && json_kind(b) == JSON_NAME && (uint32_t)a != (uint32_t)b) {
        return false; /* of another length */
    }
    name_t x = name_of(text, len, a);
    name_t y = name_of(text, len, b);
    bool same = same_text(x.ptr, x.len, y.ptr, y.len);
    free(x.own);
    free(y.own);
    return same;
}

/* Where names go in an index depends on random numbers, so that nobody can write a text
 * whose names all go to one place, which would make reading it slow. */
static uint64_t hash_keys[2];

static void make_hash_keys(void) {
    if (getrandom(hash_keys, sizeof hash_keys, GRND_NONBLOCK) != sizeof hash_keys) {
        hash_keys[0] = (uint64_t)axon_time_ns();
        hash_keys[1] = (uint64_t)(uintptr_t)&hash_keys;
    }
}

static uint32_t hash_name(const uint8_t *ptr, size_t len) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    (void)pthread_once(&once, make_hash_keys);
    return (uint32_t)axon_map_siphash24(hash_keys[0], hash_keys[1], 0, ptr, len);
}

/* Marks the names in the object at `top` that come again, and returns how many are left. */
static uint32_t drop_repeated(reader_t *r, size_t top, uint32_t count) {
    size_t names[INDEX_FROM];
    uint32_t left = count;
    uint64_t seen = 0; /* bits for lengths and letters, to see that most names are new */
    size_t at = top + 2;
    for (uint32_t i = 0; i < count; i++) {
        int64_t word = r->words[at];
        if (json_kind(word) == JSON_NAME_ESCAPED) {
            seen = UINT64_MAX;
        }
        const uint8_t *ptr = r->text + json_start(word);
        size_t len = ((uint64_t)word >> JSON_SHIFT) & JSON_LEN_MAX;
        uint64_t bit = UINT64_C(1) << ((len * 11 ^ ptr[0] ^ (uint32_t)ptr[len / 2] << 2) & 63);
        for (uint32_t k = 0; (seen & bit) != 0 && k < i; k++) {
            int64_t *before = &r->words[names[k]];
            if (json_kind(*before) != JSON_NAME_DEAD && same_name(r->text, r->len, *before, word)) {
                *before = (int64_t)(((uint64_t)*before & ~JSON_KIND) | JSON_NAME_DEAD);
                left--;
                break;
            }
        }
        seen |= bit;
        names[i] = at;
        at += 1 + json_span(r->words, at + 1);
    }
    return left;
}

/*
 * Adds the index of the list or object at `top`, and returns how many fields are left when
 * those that come again are dropped. Its numbers have 32 bits and count words from `top`:
 *
 *   of a list    one for each element, where that is
 *   of an object a hash table of where the names are, 0 where there is none; and then its
 *                size, a power of two, in a word of its own
 */
static uint32_t add_index(reader_t *r, size_t top, uint32_t count) {
    bool object = json_kind(r->words[top]) == JSON_OBJECT;
    uint32_t size = object ? 1u << (33 - __builtin_clz(count - 1)) : (count + 1) & ~1u;
    size_t end = r->nwords;
    make_room(r, size / 2 + 1);
    uint32_t *index = (uint32_t *)(r->words + end);
    memset(index, 0, size * sizeof *index);
    r->nwords += size / 2;
    r->words[top] |= (int64_t)JSON_INDEXED;

    uint32_t left = count;
    size_t at = top + 2;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t here = (uint32_t)(at - top);
        if (!object) {
            index[i] = here;
            at += json_span(r->words, at);
            continue;
        }
        name_t name = name_of(r->text, r->len, r->words[at]);
        uint32_t slot = hash_name(name.ptr, name.len) & (size - 1);
        while (index[slot] != 0) {
            int64_t *before = &r->words[top + index[slot]];
            if (same_name(r->text, r->len, *before, r->words[at])) {
                *before = (int64_t)(((uint64_t)*before & ~JSON_KIND) | JSON_NAME_DEAD);
                left--;
                break;
            }
            slot = (slot + 1) & (size - 1);
        }
        index[slot] = here;
        free(name.own);
        at += 1 + json_span(r->words, at + 1);
    }
    if (object) {
        r->words[r->nwords++] = size;
    }
    return left;
}

/* Reading */

/* The next byte that is not a blank, or 0 at the end. */
static inline uint8_t next_byte(reader_t *r) {
    size_t at = r->at;
    uint8_t c = 0;
    while (at < r->len) {
        c = r->text[at];
        if (c != ' ' && c != '\n' && c != '\r' && c != '\t') {
            break;
        }
        c = 0;
        at++;
    }
    r->at = at;
    return c;
}

/* Reads the string or name at the quote at r->at. `kind` is the one without escapes. */
static bool read_string(reader_t *r, uint64_t kind) {
    const uint8_t *text = r->text;
    const uint8_t *end = text + r->len;
    size_t start = r->at + 1;
    const uint8_t *at = text + start;
    uint64_t escaped = 0;
    for (;;) {
        at += json_plain(at, end);
        if (at == end) {
            return wrong(r, r->at, "this string does not end");
        }
        if (*at == '"') {
            break;
        }
        if (*at >= 0x80) {
            size_t n = json_utf8(at, end);
            if (n == 0) {
                return wrong(r, (size_t)(at - text), "this is not UTF-8");
            }
            at += n;
            continue;
        }
        if (*at < 0x20) {
            return wrong(r, (size_t)(at - text),
                         *at == '\n' || *at == '\r'
                             ? "a string cannot go over the end of a line: write \\n"
                             : "a control character in a string needs an escape, as \\t");
        }
        uint8_t c = at + 1 < end ? at[1] : 0;
        if (c == 'u' ? hex4(at + 2, end) < 0 : c == 0 || strchr("\"\\/bfnrt", c) == nullptr) {
            return at + 1 == end ? wrong(r, r->at, "this string does not end")
                   : c == 'u'    ? wrong(r, (size_t)(at - text), "\\u needs four hex digits")
                                 : wrong(r, (size_t)(at - text), "JSON has no such escape");
        }
        at += c == 'u' ? 6 : 2;
        escaped = 1;
    }
    static_assert(JSON_STR + 1 == JSON_STR_ESCAPED && JSON_NAME + 1 == JSON_NAME_ESCAPED);
    r->at = (size_t)(at - text) + 1;
    add_part(r, kind + escaped, start, r->at - 1);
    return true;
}

static inline bool is_digit(const reader_t *r, size_t at) {
    return at < r->len && r->text[at] >= '0' && r->text[at] <= '9';
}

static bool read_number(reader_t *r, uint64_t field) {
    size_t start = r->at;
    bool minus = r->text[start] == '-';
    size_t digits = start + minus;
    size_t at = digits;
    uint64_t value = 0;
    while (is_digit(r, at)) {
        value = value * 10 + (r->text[at] - '0'); /* only used if there are few */
        at++;
    }
    if (at == digits) {
        r->at = at;
        return expected(r, "a digit");
    }
    if (r->text[digits] == '0' && at > digits + 1) {
        return wrong(r, start, "a number cannot start with 0");
    }
    bool integer = at - digits <= 17 && !(minus && value == 0);
    if (at < r->len && r->text[at] == '.') {
        integer = false;
        r->at = ++at;
        if (!is_digit(r, at)) {
            return expected(r, "a digit after '.'");
        }
        while (is_digit(r, at)) {
            at++;
        }
    }
    if (at < r->len && (r->text[at] | 0x20) == 'e') {
        integer = false;
        at++;
        at += at < r->len && (r->text[at] == '+' || r->text[at] == '-');
        r->at = at;
        if (!is_digit(r, at)) {
            return expected(r, "a digit in the exponent");
        }
        while (is_digit(r, at)) {
            at++;
        }
    }
    r->at = at;
    if (integer) {
        add_word(r, (minus ? -value : value) << JSON_SHIFT | field | JSON_INT);
        return true;
    }
    if (at - start >= JSON_LEN_MAX) {
        return wrong(r, start, "this number is too long");
    }
    add_part(r, field | JSON_NUMBER, start, at);
    return true;
}

/* Reads `word`, whose first letter is at r->at already. */
static bool read_word(reader_t *r, const char *word, uint64_t value) {
    size_t n = strlen(word);
    if (r->len - r->at < n || memcmp(r->text + r->at, word, n) != 0) {
        return expected(r, "a value");
    }
    r->at += n;
    add_word(r, value);
    return true;
}

static bool read_text(reader_t *r) {
    static constexpr uint32_t none = UINT32_MAX;
    /* The list or object that the next value is in. Until it is closed, its second word has
     * the one around it in the place of its size. */
    uint32_t top = none;
    uint64_t field = 0; /* JSON_FIELD in an object */
    uint8_t c;

value:
    c = next_byte(r);
    switch (c) {
    case '{':
    case '[': {
        uint64_t kind = c == '{' ? JSON_OBJECT : JSON_LIST;
        uint32_t here = (uint32_t)r->nwords;
        add_word(r, (uint64_t)r->at << 32 | field | kind);
        add_word(r, top);
        top = here;
        field = kind == JSON_OBJECT ? JSON_FIELD : 0;
        r->at++;
        c = next_byte(r);
        if (c == (field != 0 ? '}' : ']')) {
            goto close;
        }
        if (field != 0) {
            goto name;
        }
        goto value;
    }
    case '"':
        if (!read_string(r, field | JSON_STR)) {
            return false;
        }
        break;
    case '-':
    case '0': case '1': case '2': case '3': case '4':
    case '5': case '6': case '7': case '8': case '9':
        if (!read_number(r, field)) {
            return false;
        }
        break;
    case 't':
        if (!read_word(r, "true", 1u << JSON_SHIFT | field | JSON_BOOL)) {
            return false;
        }
        break;
    case 'f':
        if (!read_word(r, "false", field | JSON_BOOL)) {
            return false;
        }
        break;
    case 'n':
        if (!read_word(r, "null", field | JSON_NULL)) {
            return false;
        }
        break;
    case '\'':
        return wrong(r, r->at, "a string needs double quotes");
    default:
        return expected(r, "a value");
    }

after:
    if (top == none) {
        (void)next_byte(r);
        return r->at == r->len ||
               wrong(r, r->at, at_comment(r) ? "JSON has no comments"
                                             : "there is something after the value");
    }
    r->words[top + 1] += INT64_C(1) << 32;
    c = next_byte(r);
    if (c == ',') {
        size_t comma = r->at++;
        c = next_byte(r);
        if (c == (field != 0 ? '}' : ']')) {
            return wrong(r, comma, field != 0 ? "there cannot be a ',' before '}'"
                                              : "there cannot be a ',' before ']'");
        }
        if (field != 0) {
            goto name;
        }
        goto value;
    }
    if (c != (field != 0 ? '}' : ']')) {
        return expected(r, field != 0 ? "',' or '}'" : "',' or ']'");
    }

close: {
    r->at++;
    size_t here = top;
    uint32_t count = (uint32_t)((uint64_t)r->words[here + 1] >> 32);
    top = (uint32_t)r->words[here + 1];
    if (field != 0 && count > 1 && count <= INDEX_FROM) {
        count = drop_repeated(r, here, count);
    } else if (count > INDEX_FROM && (field != 0 || r->nwords - here - 2 != count)) {
        /* In a list where each value takes one word it is clear where they are. */
        count = add_index(r, here, count);
    }
    r->words[here + 1] = (int64_t)((uint64_t)count << 32 | (r->nwords - here));
    field = top != none && json_kind(r->words[top]) == JSON_OBJECT ? JSON_FIELD : 0;
    goto after;
}

name:
    if (c != '"') {
        return c == '\'' ? wrong(r, r->at, "a name needs double quotes")
                         : expected(r, "the name of a field in double quotes");
    }
    if (!read_string(r, JSON_NAME)) {
        return false;
    }
    if (next_byte(r) != ':') {
        return expected(r, "':' after the name");
    }
    r->at++;
    goto value;
}

/* What std/json.axon calls, in the convention of src/types/rtcall.h */

/* The tape of `text`, or what is wrong with it. */
uint8_t axon_json_parse(const char *text, int64_t len, void (*drop_fn)(void *payload),
                        axon_list_t **out, axon_str_t *err_out) {
    reader_t r = {.text = (const uint8_t *)(len > 0 ? text : ""),
                  .len = (size_t)len,
                  .error = err_out};
    if (r.len > TEXT_MAX) {
        static const char msg[] = "the text is longer than 2 GB";
        *err_out = axon_rc_str(msg, sizeof msg - 1);
        return 0;
    }
    if (r.len >= 3 && memcmp(text, "\xEF\xBB\xBF", 3) == 0) {
        r.at = 3; /* a byte order mark, which some editors write */
    }
    r.tape = axon_list_new_rc(len / 8 + 4, sizeof *r.words, alignof(int64_t), drop_fn);
    r.words = r.tape->data;
    r.cap = (size_t)r.tape->cap;
    if (!read_text(&r)) {
        axon_rc_release(r.tape);
        return 0;
    }
    r.tape->len = (int64_t)r.nwords;
    *out = r.tape;
    return 1;
}

/* Where the text of the string, name, or number of `word` ends. */
int64_t axon_json_end(const char *text, int64_t len, int64_t word) {
    return (int64_t)json_end(text, (size_t)len, word);
}

/* text[from..end), the inside of a string, without its escapes. */
uint8_t axon_json_unescape(const char *text, int64_t len, int64_t from, int64_t end,
                           axon_str_t *out) {
    (void)len;
    uint8_t *own = axon_rc_alloc((uint64_t)(end - from), 1, nullptr);
    size_t n = unescape(own, (const uint8_t *)text + from, (const uint8_t *)text + end);
    *out = (axon_str_t){.ptr = (const char *)own, .len = (int64_t)n, .owner = own};
    return 1;
}

/* Where the value of the field `name` of the value at `at` is: -1 if there is no such
 * field, -2 if that is no object. */
int64_t axon_json_find(const char *text, int64_t len, const axon_list_t *tape, int64_t at,
                       const char *name, int64_t name_len) {
    const int64_t *words = (const int64_t *)tape->data + at;
    const uint8_t *utext = (const uint8_t *)text;
    const uint8_t *uname = (const uint8_t *)name;
    size_t n = (size_t)name_len;
    if (json_kind(words[0]) != JSON_OBJECT) {
        return -2;
    }
    size_t end = (uint32_t)words[1];
    if (((uint64_t)words[0] & JSON_INDEXED) != 0) {
        uint32_t size = (uint32_t)words[end - 1];
        const uint32_t *index = (const uint32_t *)(words + end - 1 - size / 2);
        uint32_t slot = hash_name(uname, n) & (size - 1);
        for (; index[slot] != 0; slot = (slot + 1) & (size - 1)) {
            name_t here = name_of(utext, (size_t)len, words[index[slot]]);
            bool same = same_text(here.ptr, here.len, uname, n);
            free(here.own);
            if (same) {
                return at + index[slot] + 1;
            }
        }
        return -1;
    }
    uint32_t plain = (uint32_t)(n << JSON_SHIFT) | JSON_NAME;
    for (size_t k = 2; k < end; k += 1 + json_span(words, k + 1)) {
        bool same = false;
        if ((uint32_t)words[k] == plain && n < JSON_LEN_MAX) {
            same = n == 0 || memcmp(utext + json_start(words[k]), uname, n) == 0;
        } else if (json_kind(words[k]) == JSON_NAME_ESCAPED || n >= JSON_LEN_MAX) {
            name_t here = name_of(utext, (size_t)len, words[k]);
            same = json_kind(words[k]) != JSON_NAME_DEAD &&
                   same_text(here.ptr, here.len, uname, n);
            free(here.own);
        }
        if (same) {
            return at + (int64_t)k + 1;
        }
    }
    return -1;
}

/* Where element `i` of the value at `at` is: -1 if there is none, -2 if that is no list. */
int64_t axon_json_element(const axon_list_t *tape, int64_t at, int64_t i) {
    const int64_t *words = (const int64_t *)tape->data + at;
    if (json_kind(words[0]) != JSON_LIST) {
        return -2;
    }
    int64_t count = words[1] >> 32;
    int64_t span = (uint32_t)words[1];
    if (i < 0 || i >= count) {
        return -1;
    }
    if (span == count + 2) {
        return at + 2 + i;
    }
    if (((uint64_t)words[0] & JSON_INDEXED) != 0) {
        return at + ((const uint32_t *)(words + span - (count + 1) / 2))[i];
    }
    size_t k = 2;
    for (; i > 0; i--) {
        k += json_span(words, k);
    }
    return at + (int64_t)k;
}

/* v = v * by + add, or false if that is more than `max`. */
static bool grow(uint64_t *v, uint64_t by, uint64_t add, uint64_t max) {
    return !__builtin_mul_overflow(*v, by, v) && !__builtin_add_overflow(*v, add, v) && *v <= max;
}

/* The number text[from..end) and 1, or two zeros if it does not fit in an i64, or nothing if
 * it is no integer. With a point or an exponent it may be one, as 1.0 and 25e2 are. */
axon_list_t *axon_json_whole(const char *text, int64_t len, int64_t from, int64_t end,
                             void (*drop_fn)(void *payload)) {
    (void)len;
    axon_list_t *list = axon_list_new_rc(2, sizeof(int64_t), alignof(int64_t), drop_fn);
    int64_t *out = list->data;
    out[0] = out[1] = 0;
    int64_t at = from;
    bool minus = text[at] == '-';
    at += minus;
    uint64_t max = (uint64_t)INT64_MAX + minus;
    uint64_t value = 0;
    bool fits = true;
    int64_t zeros = 0; /* at the end, which may be all that is behind the point */
    int64_t behind = 0;
    bool point = false;
    for (; at < end && (text[at] | 0x20) != 'e'; at++) {
        if (text[at] == '.') {
            point = true;
            continue;
        }
        behind += point;
        if (text[at] == '0') {
            zeros++;
            continue;
        }
        for (; fits && value > 0 && zeros > 0; zeros--) {
            fits = grow(&value, 10, 0, max);
        }
        zeros = 0;
        fits = fits && grow(&value, 10, (uint64_t)(text[at] - '0'), max);
    }
    int64_t power = 0;
    if (at < end) {
        at++;
        bool less = text[at] == '-';
        at += less || text[at] == '+';
        for (; at < end && power < INT64_C(1) << 40; at++) {
            power = power * 10 + (text[at] - '0');
        }
        power = less ? -power : power;
    }
    power += zeros - behind;
    if ((value > 0 || !fits) && power < 0) {
        return list;
    }
    for (; fits && value > 0 && power > 0; power--) {
        fits = grow(&value, 10, 0, max);
    }
    if (fits) {
        out[0] = (int64_t)(minus ? -value : value);
        out[1] = 1;
    }
    list->len = 2;
    return list;
}
