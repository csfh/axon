/*
 * tests/unit/runtime/http/message.c - Unit tests for runtime/http/url.c and message.c.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "http/http.h"
#include "test.h"

static http_text_t text(const char *s) {
    return (http_text_t){.ptr = s, .len = strlen(s)};
}

static bool same(axon_strbuf_t *sb, const char *want) {
    bool ok = sb->len == strlen(want) && (sb->len == 0 || memcmp(sb->data, want, sb->len) == 0);
    if (!ok) {
        fprintf(stderr, "got '%.*s', want '%s'\n", (int)sb->len, sb->data, want);
    }
    return ok;
}

static void test_urls(void) {
    static const struct {
        const char *url;
        const char *parts; /* or, after a "!", what the error has in it */
    } cases[] = {
        {"http://example.com", "- example.com 80 example.com /"},
        {"HTTPS://Example.COM/A?b=C#d", "s example.com 443 example.com /A?b=C"},
        {"http://example.com:80/", "- example.com 80 example.com /"},
        {"http://example.com:/", "- example.com 80 example.com /"},
        {"http://example.com:8080?q", "- example.com 8080 example.com:8080 /?q"},
        {"http://example.com#top", "- example.com 80 example.com /"},
        {"https://[::1]:8443/x", "s ::1 8443 [::1]:8443 /x"},
        {"https://[2001:DB8::1]", "s 2001:db8::1 443 [2001:db8::1] /"},
        {"http://a_b-c.d/\xc3\xa4 \"<>|%20", "- a_b-c.d 80 a_b-c.d /%C3%A4%20%22%3C%3E%7C%20"},
        {"http://x/a@b:c", "- x 80 x /a@b:c"},
        {"", "!starts with http"},
        {"example.com", "!starts with http"},
        {"ftp://example.com", "!starts with http"},
        {"http:/example.com", "!starts with http"},
        {"http://", "!no host"},
        {"http:///x", "!no host"},
        {"http://:80", "!no host"},
        {"http://me@example.com", "!Authorization"},
        {"http://me:pw@example.com/", "!Authorization"},
        {"http://example.com:0/", "!a port"},
        {"http://example.com:65536/", "!a port"},
        {"http://example.com:8x/", "!a port"},
        {"http://example.com:99999999999999999999/", "!a port"},
        {"http://exa mple.com/", "!valid host"},
        {"http://example.com\\@evil.com/", "!Authorization"},
        {"http://example.com\\x/", "!valid host"},
        {"http://m\xc3\xbcnchen.de/", "!xn--"},
        {"http://[::1/", "!valid host"},
        {"http://[::1]x/", "!a port"},
        {"http://[local]/", "!valid host"},
        {"http://x/\r\nEvil: 1", "!line breaks"},
        {"http://x/\n", "!line breaks"},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        http_url_t url = {0};
        const char *why = http_split_url(text(cases[i].url), &url);
        if (cases[i].parts[0] == '!') {
            CHECK(why != nullptr && strstr(why, cases[i].parts + 1) != nullptr);
        } else {
            CHECK(why == nullptr);
            axon_strbuf_t sb;
            axon_strbuf_init(&sb);
            axon_strbuf_str(&sb, url.tls ? "s " : "- ");
            axon_strbuf_str(&sb, url.host);
            axon_strbuf_str(&sb, " ");
            axon_strbuf_str(&sb, url.port);
            axon_strbuf_str(&sb, " ");
            axon_strbuf_str(&sb, url.authority);
            axon_strbuf_str(&sb, " ");
            axon_strbuf_str(&sb, url.target);
            CHECK(same(&sb, cases[i].parts));
            axon_strbuf_destroy(&sb);
        }
        http_free_url(&url);
    }
    /* A NUL ends nothing. */
    http_url_t url = {0};
    CHECK(http_split_url((http_text_t){"http://a\0b/", 11}, &url) != nullptr);
}

/* Most of these are examples of RFC 3986, section 5.4. */
static void test_follow(void) {
    static const char *const cases[][2] = {
        {"g", "http://a/b/c/g"},
        {"./g", "http://a/b/c/g"},
        {"g/", "http://a/b/c/g/"},
        {"/g", "http://a/g"},
        {"//g", "http://g"},
        {"?y", "http://a/b/c/d;p?y"},
        {"g?y", "http://a/b/c/g?y"},
        {"#s", "http://a/b/c/d;p?q#s"},
        {"g?y#s", "http://a/b/c/g?y#s"},
        {"", "http://a/b/c/d;p?q"},
        {".", "http://a/b/c/"},
        {"./", "http://a/b/c/"},
        {"..", "http://a/b/"},
        {"../g", "http://a/b/g"},
        {"../..", "http://a/"},
        {"../../../g", "http://a/g"},
        {"/./g", "http://a/g"},
        {"/../g", "http://a/g"},
        {"g..", "http://a/b/c/g.."},
        {"./g/.", "http://a/b/c/g/"},
        {"g/./h", "http://a/b/c/g/h"},
        {"g/../h", "http://a/b/c/h"},
        {"g?y/../x", "http://a/b/c/g?y/../x"},
        {"https://b/x", "https://b/x"},
        {"mailto:x", "mailto:x"},
        {"x/y:z", "http://a/b/c/x/y:z"},
    };
    http_url_t from = {0};
    CHECK(http_split_url(text("http://a/b/c/d;p?q"), &from) == nullptr);
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        char *url = http_follow(&from, text(cases[i][0]));
        if (strcmp(url, cases[i][1]) != 0) {
            fprintf(stderr, "'%s' leads to '%s', not '%s'\n", cases[i][0], url, cases[i][1]);
        }
        CHECK(strcmp(url, cases[i][1]) == 0);
        free(url);
    }
    http_free_url(&from);
}

static void test_escape(void) {
    axon_strbuf_t sb;
    axon_strbuf_init(&sb);
    http_escape(&sb, text("aZ09-._~ &=?/+%\xc3\xa4\n"));
    CHECK(same(&sb, "aZ09-._~%20%26%3D%3F%2F%2B%25%C3%A4%0A"));
    axon_strbuf_destroy(&sb);
}

/* However the text comes in pieces, the end is found as soon as it is there. */
static void test_head_end(void) {
    static const char *const heads[] = {"A\r\nB: c\r\n\r\n", "A\nB: c\n\n", "A\r\n\r\n", "A\n\r\n"};
    for (size_t i = 0; i < sizeof heads / sizeof heads[0]; i++) {
        size_t len = strlen(heads[i]);
        char whole[64];
        int n = snprintf(whole, sizeof whole, "%sbody\n\n", heads[i]);
        for (size_t step = 1; step <= 3; step++) {
            size_t seen = 0;
            size_t have = 0;
            size_t end = 0;
            while (end == 0 && have < (size_t)n) {
                have = have + step < (size_t)n ? have + step : (size_t)n;
                end = http_head_end((http_text_t){whole, have}, &seen);
                CHECK(end != 0 || have < len);
            }
            CHECK(end == len);
        }
    }
}

static void test_headers(void) {
    static const struct {
        const char *in;
        const char *out; /* or null when it has to be refused */
    } cases[] = {
        {"\r\n", ""},
        {"A: b\r\n\r\n", "A: b\n"},
        {"A:b\r\nC: \t d e \t\r\nE:\r\n\r\n", "A: b\nC: d e\nE: \n"},
        {"A: b\n\n", "A: b\n"},
        {"A: b:c\r\n\r\n", "A: b:c\n"},
        {"A: b\r\n  c\r\n\r\n", "A: b c\n"},
        {"A: b\r\n \r\n c\r\n\t\r\n\r\n", "A: b c\n"},
        {"A:\r\n b\r\n\r\n", "A: b\n"},
        {"A: \xc3\xa4\r\n\r\n", "A: \xc3\xa4\n"},
        {" A: b\r\n\r\n", nullptr},
        {"A : b\r\n\r\n", nullptr},
        {": b\r\n\r\n", nullptr},
        {"no colon\r\n\r\n", nullptr},
        {"A: b\rC: d\r\n\r\n", nullptr},
        {"A: b\x01\r\n\r\n", nullptr},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        axon_strbuf_t sb;
        axon_strbuf_init(&sb);
        const char *why = http_read_headers(text(cases[i].in), &sb);
        CHECK((why == nullptr) == (cases[i].out != nullptr));
        CHECK(cases[i].out == nullptr || same(&sb, cases[i].out));
        axon_strbuf_destroy(&sb);
    }

    http_text_t headers = text("Host: a\nX-Host: b\nhOST: c\nConnection: x, Close ,y\nEmpty: \n");
    http_text_t value = {0};
    size_t at = 0;
    CHECK(http_find(headers, "host", 4, &at, &value) && http_same(value, "a", 1));
    CHECK(http_find(headers, "host", 4, &at, &value) && http_same(value, "c", 1));
    CHECK(!http_find(headers, "host", 4, &at, &value));
    at = 0;
    CHECK(http_find(headers, "Empty", 5, &at, &value) && value.len == 0);
    at = 0;
    CHECK(!http_find(headers, "", 0, &at, &value));
    CHECK(http_has_word(headers, "connection", "close"));
    CHECK(!http_has_word(headers, "connection", "clos"));
}

static void test_framing(void) {
    static const struct {
        const char *headers;
        bool ok_in_reply;
        bool ok_in_request;
        http_framing_t framing;
        uint64_t length;
    } cases[] = {
        {"", true, true, HTTP_NONE, 0},
        {"Content-Length: 0\n", true, true, HTTP_LENGTH, 0},
        {"Content-Length: 12\n", true, true, HTTP_LENGTH, 12},
        {"Content-Length: 5, 5\ncontent-length: 5\n", true, true, HTTP_LENGTH, 5},
        {"Transfer-Encoding: Chunked\n", true, true, HTTP_CHUNKED, 0},
        {"Content-Length: 5\nTransfer-Encoding: chunked\n", true, false, HTTP_CHUNKED, 0},
        {"Content-Length: 5\nContent-Length: 6\n", false, false, HTTP_NONE, 0},
        {"Content-Length: \n", false, false, HTTP_NONE, 0},
        {"Content-Length: -1\n", false, false, HTTP_NONE, 0},
        {"Content-Length: +1\n", false, false, HTTP_NONE, 0},
        {"Content-Length: 1 1\n", false, false, HTTP_NONE, 0},
        {"Content-Length: 0x1\n", false, false, HTTP_NONE, 0},
        {"Content-Length: 99999999999999999999\n", false, false, HTTP_NONE, 0},
        {"Transfer-Encoding: gzip, chunked\n", false, false, HTTP_NONE, 0},
        {"Transfer-Encoding: chunked, chunked\n", false, false, HTTP_NONE, 0},
        {"Transfer-Encoding: xchunked\n", false, false, HTTP_NONE, 0},
        {"Transfer-Encoding: \n", false, false, HTTP_NONE, 0},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        for (int request = 0; request < 2; request++) {
            http_framing_t framing = HTTP_NONE;
            uint64_t length = 0;
            bool ok = http_framing(text(cases[i].headers), request, &framing, &length) == nullptr;
            CHECK(ok == (request ? cases[i].ok_in_request : cases[i].ok_in_reply));
            CHECK(!ok || (framing == cases[i].framing && length == cases[i].length));
        }
    }
}

/* Reads it in pieces of `step`. Returns how much of it was used, or SIZE_MAX. */
static size_t unchunk(const char *in, size_t len, size_t step, axon_strbuf_t *out, bool *done) {
    http_chunks_t c = {0};
    size_t at = 0;
    while (at < len && c.state != CHUNK_DONE) {
        char piece[256];
        size_t n = len - at < step ? len - at : step;
        memcpy(piece, in + at, n);
        size_t used = 0;
        size_t got = http_unchunk(&c, piece, n, &used);
        if (got == SIZE_MAX) {
            return SIZE_MAX;
        }
        axon_strbuf_bytes(out, piece, (int64_t)got);
        at += used;
    }
    *done = c.state == CHUNK_DONE;
    return at;
}

static void test_chunks(void) {
    static const struct {
        const char *in;
        const char *out; /* or null when it has to be refused */
        size_t rest;     /* that is not a part of it */
    } cases[] = {
        {"0\r\n\r\n", "", 0},
        {"3\r\nabc\r\n0\r\n\r\n", "abc", 0},
        {"3\r\nabc\r\nA\r\n0123456789\r\n0\r\n\r\n", "abc0123456789", 0},
        {"3;name=value\r\nabc\r\n0;x\r\n\r\n", "abc", 0},
        {"003 \r\nabc\r\n000\r\n\r\n", "abc", 0},
        {"3\nabc\n0\n\n", "abc", 0},
        {"3\r\n\r\n0\r\n0\r\n\r\n", "\r\n0", 0},
        {"1\r\na\r\n0\r\nTrailer: x\r\nOther: y\r\n\r\nrest", "a", 4},
        {"0\r\n\r\nHTTP/1.1", "", 8},
        {"\r\n", nullptr, 0},
        {"x\r\n", nullptr, 0},
        {"-1\r\n", nullptr, 0},
        {"3\r\nabcd\r\n", nullptr, 0},
        {"3\r\nabc0\r\n", nullptr, 0},
        {"1000000000000000\r\n", nullptr, 0},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        size_t len = strlen(cases[i].in);
        for (size_t step = 1; step <= len; step++) {
            axon_strbuf_t out;
            axon_strbuf_init(&out);
            bool done = false;
            size_t used = unchunk(cases[i].in, len, step, &out, &done);
            if (cases[i].out == nullptr) {
                CHECK(used == SIZE_MAX);
            } else {
                CHECK(done && used == len - cases[i].rest && same(&out, cases[i].out));
            }
            axon_strbuf_destroy(&out);
        }
    }

    /* Lines without data come to an end, but any number of chunks is fine. */
    char ones[256];
    memset(ones, '1', sizeof ones);
    http_chunks_t c = {0};
    size_t used = 0;
    char start[] = "1;";
    CHECK(http_unchunk(&c, start, 2, &used) == 0);
    size_t got = 0;
    int rounds = 0;
    while (got != SIZE_MAX && rounds < 1000) {
        got = http_unchunk(&c, ones, sizeof ones, &used);
        rounds++;
    }
    CHECK(got == SIZE_MAX);
    c = (http_chunks_t){0};
    size_t total = 0;
    for (int i = 0; i < 100000; i++) {
        char one[] = "1\r\nx\r\n";
        total += http_unchunk(&c, one, 6, &used);
    }
    CHECK(total == 100000);
}

int main(void) {
    RUN(test_urls);
    RUN(test_follow);
    RUN(test_escape);
    RUN(test_head_end);
    RUN(test_headers);
    RUN(test_framing);
    RUN(test_chunks);
    return test_failures != 0;
}
