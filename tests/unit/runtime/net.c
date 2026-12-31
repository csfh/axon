/*
 * tests/unit/runtime/net.c - Unit tests for runtime/net/.
 */

#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "test.h"
#include "axon_internal.h"
#include "axon_rt.h"

static const int64_t MS = 1000000;

static bool holds(const axon_str_t *s, const char *want) {
    return (size_t)s->len == strlen(want) &&
           (s->len == 0 || memcmp(s->ptr, want, strlen(want)) == 0);
}

static bool contains(const axon_str_t *s, const char *want) {
    return s->len > 0 && memmem(s->ptr, (size_t)s->len, want, strlen(want)) != nullptr;
}

static void drop(axon_str_t *s) {
    axon_rc_release(s->owner);
    *s = (axon_str_t){0};
}

static axon_str_t listen_here(void) {
    axon_str_t server = {0};
    CHECK(axon_net_listen("127.0.0.1:0", 11, &server) == 1);
    return server;
}

/* Two ends of one connection. */
static void connect_to(const axon_str_t *server, axon_str_t *here, axon_str_t *there) {
    axon_str_t address = {0};
    CHECK(axon_net_address(server->ptr, server->len, &address) == 1);
    CHECK(axon_net_connect(address.ptr, address.len, 5000 * MS, here) == 1);
    CHECK(axon_net_accept(server->ptr, server->len, there) == 1);
    drop(&address);
}

static bool writes(const axon_str_t *to, const char *text) {
    axon_str_t out = {0};
    bool ok = axon_net_write(to->ptr, to->len, text, (int64_t)strlen(text), &out) == 1;
    drop(&out);
    return ok;
}

static bool reads_line(const axon_str_t *from, const char *want) {
    axon_str_t out = {0};
    bool ok = axon_net_read_line(from->ptr, from->len, &out) == 1 && holds(&out, want);
    drop(&out);
    return ok;
}

static bool refuses(const char *address, size_t len, const char *want) {
    axon_str_t out = {0};
    bool failed = axon_net_connect(address, (int64_t)len, 1000 * MS, &out) == 0 &&
                  contains(&out, want);
    drop(&out);
    axon_str_t server = {0};
    failed = failed && axon_net_listen(address, (int64_t)len, &server) == 0 &&
             contains(&server, want);
    drop(&server);
    return failed;
}

static void test_addresses(void) {
    static const struct {
        const char *address;
        const char *want;
    } cases[] = {
        {"", "no port"},
        {"localhost", "no port"},
        {"[::1]", "no port"},
        {"localhost:", "a port is a number"},
        {"localhost:x", "a port is a number"},
        {"localhost:-1", "a port is a number"},
        {"localhost:65536", "a port is a number"},
        {"localhost:000080", "a port is a number"},
        {":80", "no host"},
        {"::1:80", "needs brackets"},
        {"http://localhost:80", "no address"},
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        CHECK(refuses(cases[i].address, strlen(cases[i].address), cases[i].want));
    }
    CHECK(refuses("a\0b:80", 6, "no address"));
}

static void test_lines(void) {
    axon_str_t server = listen_here();
    axon_str_t a = {0};
    axon_str_t b = {0};
    connect_to(&server, &a, &b);
    CHECK(contains(&a, " -> 127.0.0.1:"));
    CHECK(writes(&a, "one\r\ntwo\n\n\r\nx\ry"));
    CHECK(reads_line(&b, "one\n"));
    CHECK(reads_line(&b, "two\n"));
    CHECK(reads_line(&b, "\n"));
    CHECK(reads_line(&b, "\n"));
    drop(&a);
    CHECK(reads_line(&b, "x\ry\n"));
    CHECK(reads_line(&b, ""));
    CHECK(reads_line(&b, ""));
    drop(&b);
    drop(&server);
}

/* A line may be longer than the buffer, but not than 1 MB. */
static void *write_long(void *arg) {
    const axon_str_t *to = arg;
    size_t len = 700000;
    char *text = malloc(len + 1);
    if (text == nullptr) {
        abort();
    }
    memset(text, 'x', len);
    text[len] = '\0';
    CHECK(writes(to, "short\n"));
    CHECK(writes(to, text));
    CHECK(writes(to, "\nnext\n"));
    CHECK(writes(to, text));
    (void)writes(to, text); /* the other side may have closed */
    free(text);
    return nullptr;
}

static void test_long_lines(void) {
    axon_str_t server = listen_here();
    axon_str_t a = {0};
    axon_str_t b = {0};
    connect_to(&server, &a, &b);
    pthread_t writer;
    REQUIRE(pthread_create(&writer, nullptr, write_long, &a) == 0);
    CHECK(reads_line(&b, "short\n"));
    axon_str_t out = {0};
    CHECK(axon_net_read_line(b.ptr, b.len, &out) == 1 && out.len == 700001);
    drop(&out);
    CHECK(reads_line(&b, "next\n"));
    CHECK(axon_net_read_line(b.ptr, b.len, &out) == 0 && contains(&out, "more than 1 MB"));
    drop(&out);
    drop(&b);
    CHECK(pthread_join(writer, nullptr) == 0);
    drop(&a);
    drop(&server);
}

static void test_timeouts(void) {
    axon_str_t server = listen_here();
    axon_str_t a = {0};
    axon_str_t b = {0};
    connect_to(&server, &a, &b);
    axon_net_timeout(a.ptr, a.len, a.owner, 30 * MS);
    axon_str_t out = {0};
    int64_t start = axon_time_ns();
    CHECK(axon_net_read(a.ptr, a.len, &out) == 0 && contains(&out, "timed out after 30ms"));
    drop(&out);
    int64_t took = axon_time_ns() - start;
    CHECK(took >= 30 * MS && took < 20000 * MS);
    /* What came of a line stays for the next try. */
    CHECK(writes(&b, "ab"));
    CHECK(axon_net_read_line(a.ptr, a.len, &out) == 0);
    drop(&out);
    CHECK(writes(&b, "cd\n"));
    CHECK(reads_line(&a, "abcd\n"));
    drop(&a);
    drop(&b);
    drop(&server);
}

typedef struct {
    const axon_str_t *socket;
    uint8_t (*call)(const char *, int64_t, axon_str_t *);
    const char *want;
} waiter_t;

static void *wait_for_failure(void *arg) {
    const waiter_t *w = arg;
    axon_str_t out = {0};
    CHECK(w->call(w->socket->ptr, w->socket->len, &out) == 0 && contains(&out, w->want));
    drop(&out);
    return nullptr;
}

/* Closing wakes those who wait, and so does a program that has to stop. */
static void test_wakes(void) {
    for (int stop = 0; stop < 2; stop++) {
        axon_str_t server = listen_here();
        axon_str_t a = {0};
        axon_str_t b = {0};
        connect_to(&server, &a, &b);
        const char *want = stop != 0 ? "canceled" : "this was closed";
        waiter_t waiters[] = {
            {&server, axon_net_accept, want}, {&server, axon_net_accept, want},
            {&a, axon_net_read, want},        {&a, axon_net_read_line, want},
        };
        pthread_t threads[4];
        for (size_t i = 0; i < 4; i++) {
            REQUIRE(pthread_create(&threads[i], nullptr, wait_for_failure, &waiters[i]) == 0);
        }
        (void)usleep(20000);
        if (stop != 0) {
            axon_rt_request_stop();
        } else {
            axon_net_close(server.ptr, server.len, server.owner);
            axon_net_close(a.ptr, a.len, a.owner);
            axon_net_close(a.ptr, a.len, a.owner);
        }
        for (size_t i = 0; i < 4; i++) {
            CHECK(pthread_join(threads[i], nullptr) == 0);
        }
        axon_rt_clear_stop();
        drop(&a);
        drop(&b);
        drop(&server);
    }
}

enum { WRITERS = 8, LINES = 300 };

static void *write_lines(void *arg) {
    static _Atomic(int) next = 0;
    char line[2050];
    memset(line, 'a' + atomic_fetch_add(&next, 1), sizeof line);
    line[2048] = '\n';
    line[2049] = '\0';
    for (int i = 0; i < LINES; i++) {
        CHECK(writes(arg, line));
    }
    return nullptr;
}

/* What one of several threads writes stays in one piece. */
static void test_writers(void) {
    axon_str_t server = listen_here();
    axon_str_t a = {0};
    axon_str_t b = {0};
    connect_to(&server, &a, &b);
    pthread_t threads[WRITERS];
    for (size_t i = 0; i < WRITERS; i++) {
        REQUIRE(pthread_create(&threads[i], nullptr, write_lines, &a) == 0);
    }
    for (int i = 0; i < WRITERS * LINES; i++) {
        axon_str_t out = {0};
        CHECK(axon_net_read_line(b.ptr, b.len, &out) == 1 && out.len == 2049);
        CHECK(out.len == 2049 && memcmp(out.ptr, out.ptr + 1, 2047) == 0);
        drop(&out);
    }
    for (size_t i = 0; i < WRITERS; i++) {
        CHECK(pthread_join(threads[i], nullptr) == 0);
    }
    drop(&a);
    drop(&b);
    drop(&server);
}

/* Nothing answers at a full server, so connecting has to give up by itself. */
static void test_connect_timeout(void) {
    axon_str_t out = {0};
    int64_t start = axon_time_ns();
    /* An address for documentation (RFC 5737): no network has it, or none leads there. */
    CHECK(axon_net_connect("192.0.2.1:80", 12, 50 * MS, &out) == 0);
    CHECK(contains(&out, "192.0.2.1:80: "));
    CHECK(axon_time_ns() - start < 20000 * MS);
    drop(&out);
}

int main(void) {
    RUN(test_addresses);
    RUN(test_lines);
    RUN(test_long_lines);
    RUN(test_timeouts);
    RUN(test_wakes);
    RUN(test_writers);
    RUN(test_connect_timeout);
    return test_failures != 0;
}
