/*
 * tests/unit/runtime/http/server.c - Unit tests for runtime/http/server.c.
 *
 * Some threads take requests and answer them, as those of http.serve do. The tests are clients
 * that send exact bytes, and compare all that comes back.
 */

#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include "http/http.h"
#include "test.h"
#include "axon_rt.h"

static const int64_t MS = 1000000;
static constexpr size_t LONG_BODY = 20 * 1000 * 1000;
static constexpr size_t MANY = 8;

static axon_str_t server;
static struct sockaddr_in address;
static pthread_t loops[MANY];
static size_t nloops;
static axon_str_t long_body;

/* --- The program --- */

static http_text_t part(const axon_str_t *asked, int64_t i) {
    int64_t from = i > 0 ? axon_http_part_end(asked->ptr, asked->len, i - 1) : 0;
    int64_t end = axon_http_part_end(asked->ptr, asked->len, i);
    return http_text(asked->ptr + from, end - from);
}

static void answer(const axon_str_t *asked, int64_t status, const char *headers, axon_str_t body) {
    axon_http_answer(asked->ptr, asked->len, asked->owner, status, headers,
                     (int64_t)strlen(headers), nullptr, body.ptr, body.len, body.owner);
}

static bool is(http_text_t a, const char *b) {
    return a.len == strlen(b) && (a.len == 0 || memcmp(a.ptr, b, a.len) == 0);
}

/* Answers with what was asked: "GET /path ?query [body]". */
static void handle(axon_str_t asked) {
    http_text_t body = part(&asked, 0);
    http_text_t method = part(&asked, 1);
    http_text_t path = part(&asked, 2);
    http_text_t query = part(&asked, 3);
    if (is(path, "/leave")) {
        /* No answer at all, as when a task is stopped. */
    } else if (is(path, "/empty")) {
        answer(&asked, 204, "X-A: b\n", (axon_str_t){0});
    } else if (is(path, "/bye")) {
        answer(&asked, 200, "Connection: close\nContent-Length: 77\n", (axon_str_t){.ptr = "bye", .len = 3});
    } else if (is(path, "/wrong")) {
        answer(&asked, 7, "", (axon_str_t){.ptr = "bye", .len = 3});
    } else if (is(path, "/long")) {
        answer(&asked, 200, "", long_body);
    } else if (is(path, "/headers")) {
        http_text_t headers = part(&asked, 4);
        answer(&asked, 200, "", (axon_str_t){.ptr = headers.ptr, .len = (int64_t)headers.len});
    } else {
        axon_strbuf_t sb;
        axon_strbuf_init(&sb);
        axon_strbuf_bytes(&sb, method.ptr, (int64_t)method.len);
        axon_strbuf_str(&sb, " ");
        axon_strbuf_bytes(&sb, path.ptr, (int64_t)path.len);
        axon_strbuf_str(&sb, " ");
        axon_strbuf_bytes(&sb, query.ptr, (int64_t)query.len);
        axon_strbuf_str(&sb, " [");
        axon_strbuf_bytes(&sb, body.ptr, (int64_t)body.len);
        axon_strbuf_str(&sb, "]");
        answer(&asked, 200, "", (axon_str_t){.ptr = sb.data, .len = (int64_t)sb.len});
        axon_strbuf_destroy(&sb);
    }
    axon_rc_release(asked.owner);
}

static void *serve(void *arg) {
    (void)arg;
    for (;;) {
        axon_str_t asked = {0};
        if (axon_http_next(server.ptr, server.len, &asked) != 1) {
            axon_rc_release(asked.owner);
            return nullptr;
        }
        handle(asked);
    }
}

static void start(size_t n) {
    axon_rt_share(true);
    CHECK(axon_http_listen("127.0.0.1:0", 11, &server) == 1);
    const char *colon = memrchr(server.ptr, ':', (size_t)server.len);
    char port[8] = "";
    (void)snprintf(port, sizeof port, "%.*s", (int)(server.ptr + server.len - colon - 1), colon + 1);
    address = (struct sockaddr_in){.sin_family = AF_INET,
                                   .sin_port = htons((uint16_t)atoi(port)),
                                   .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    for (nloops = 0; nloops < n; nloops++) {
        CHECK(pthread_create(&loops[nloops], nullptr, serve, nullptr) == 0);
    }
}

/* --- Clients --- */

static int dial(void) {
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct timeval five = {.tv_sec = 5};
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &five, sizeof five);
    (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &five, sizeof five);
    CHECK(connect(fd, (struct sockaddr *)&address, sizeof address) == 0);
    return fd;
}

static bool say(int fd, const char *text, size_t len) {
    while (len > 0) {
        ssize_t n = send(fd, text, len, MSG_NOSIGNAL);
        if (n <= 0) {
            return false;
        }
        text += n;
        len -= (size_t)n;
    }
    return true;
}

/* Reads one answer to `buf`, without its Date. Of one to HEAD, `no_body` is set. */
static void hear(int fd, char *buf, size_t cap, bool no_body) {
    size_t len = 0;
    size_t seen = 0;
    size_t head = 0;
    while (head == 0 && len + 1 < cap && recv(fd, buf + len, 1, 0) == 1) {
        len++;
        head = http_head_end((http_text_t){buf, len}, &seen);
    }
    buf[len] = '\0';
    const char *length = strstr(buf, "Content-Length: ");
    size_t body = length != nullptr && !no_body ? strtoul(length + 16, nullptr, 10) : 0;
    while (body > 0 && len + 1 < cap) {
        ssize_t n = recv(fd, buf + len, body < cap - 1 - len ? body : cap - 1 - len, 0);
        if (n <= 0) {
            break;
        }
        len += (size_t)n;
        body -= (size_t)n;
    }
    buf[len] = '\0';
    char *date = strstr(buf, "Date: ");
    char *end = date != nullptr ? strstr(date, "\r\n") : nullptr;
    if (end != nullptr) {
        memmove(date, end + 2, strlen(end + 2) + 1);
    }
}

static bool hears(int fd, const char *want) {
    char got[4096];
    hear(fd, got, sizeof got, false);
    if (strcmp(got, want) != 0) {
        fprintf(stderr, "got '%s', want '%s'\n", got, want);
    }
    return strcmp(got, want) == 0;
}

/* The answer of handle() with this body. */
static bool hears_ok(int fd, const char *body) {
    char want[1024];
    (void)snprintf(want, sizeof want,
                   "HTTP/1.1 200 OK\r\nContent-Type: text/plain; charset=utf-8\r\n"
                   "Content-Length: %zu\r\n\r\n%s",
                   strlen(body), body);
    return hears(fd, want);
}

static bool is_closed(int fd) {
    char byte = 0;
    return recv(fd, &byte, 1, 0) == 0;
}

static void stop(void) {
    axon_rt_request_stop();
    for (size_t i = 0; i < nloops; i++) {
        CHECK(pthread_join(loops[i], nullptr) == 0);
    }
    axon_rt_clear_stop();
    axon_rc_release(server.owner);
    server = (axon_str_t){0};
    axon_rt_share(false);
}

/* --- Tests --- */

#define SAY(fd, text) (void)say(fd, text, sizeof text - 1)

static void test_requests(void) {
    int fd = dial();
    SAY(fd, "GET /a HTTP/1.1\r\nHost: x\r\n\r\n");
    CHECK(hears_ok(fd, "GET /a ? []"));
    SAY(fd, "POST /b?c=d&e HTTP/1.1\r\nHost: x\r\nContent-Length: 5\r\n\r\nhello");
    CHECK(hears_ok(fd, "POST /b ?c=d&e [hello]"));
    /* With a line end too many before it, as old clients do. */
    SAY(fd, "\r\n\r\nPUT / HTTP/1.1\r\nHost: x\r\nTransfer-Encoding: chunked\r\n\r\n"
            "3\r\nabc\r\n2\r\nde\r\n0\r\nTrailer: x\r\n\r\n");
    CHECK(hears_ok(fd, "PUT / ? [abcde]"));
    SAY(fd, "GET /headers HTTP/1.1\r\nHost:x\r\nA:  b  c \r\n\r\n");
    CHECK(hears_ok(fd, "Host: x\nA: b  c\n"));
    /* All at once. */
    SAY(fd, "GET /1 HTTP/1.1\r\nHost: x\r\n\r\n\r\n"
            "POST /2 HTTP/1.1\r\nHost: x\r\nContent-Length: 1\r\n\r\n2"
            "POST /3 HTTP/1.1\r\nHost: x\r\nTransfer-Encoding: chunked\r\n\r\n1\r\n3\r\n0\r\n\r\n"
            "GET /4 HTTP/1.1\r\nHo");
    CHECK(hears_ok(fd, "GET /1 ? []"));
    CHECK(hears_ok(fd, "POST /2 ? [2]"));
    CHECK(hears_ok(fd, "POST /3 ? [3]"));
    SAY(fd, "st: x\r\n\r\n");
    CHECK(hears_ok(fd, "GET /4 ? []"));
    /* One byte at a time. */
    static const char SLOW[] = "\r\nPOST /5 HTTP/1.1\r\nHost: x\r\nContent-Length: 3\r\n\r\nabc"
                               "PUT /6 HTTP/1.1\r\nHost: x\r\nTransfer-Encoding: chunked\r\n\r\n"
                               "2;x=y\r\nde\r\n1\r\nf\r\n0\r\n\r\n";
    for (size_t i = 0; i < sizeof SLOW - 1; i++) {
        (void)say(fd, SLOW + i, 1);
        (void)usleep(100);
    }
    CHECK(hears_ok(fd, "POST /5 ? [abc]"));
    CHECK(hears_ok(fd, "PUT /6 ? [def]"));
    (void)close(fd);
}

static void test_answers(void) {
    int fd = dial();
    char got[1024];
    SAY(fd, "HEAD /a HTTP/1.1\r\nHost: x\r\n\r\n");
    hear(fd, got, sizeof got, true);
    CHECK(strstr(got, "Content-Length: 12\r\n\r\n") != nullptr);
    SAY(fd, "GET /empty HTTP/1.1\r\nHost: x\r\n\r\n");
    CHECK(hears(fd, "HTTP/1.1 204 No Content\r\nX-A: b\r\n\r\n"));
    SAY(fd, "GET /wrong HTTP/1.1\r\nHost: x\r\n\r\n");
    CHECK(hears(fd, "HTTP/1.1 500 Internal Server Error\r\nContent-Length: 0\r\n\r\n"));
    SAY(fd, "GET /bye HTTP/1.1\r\nHost: x\r\n\r\n");
    CHECK(hears(fd, "HTTP/1.1 200 OK\r\nContent-Type: text/plain; charset=utf-8\r\n"
                    "Content-Length: 3\r\nConnection: close\r\n\r\nbye"));
    CHECK(is_closed(fd));
    (void)close(fd);

    /* Who asks for the end gets it, and so does HTTP/1.0 unless it asks to go on. */
    static const char *const LAST[] = {
        "GET / HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n",
        "GET / HTTP/1.0\r\n\r\n",
    };
    for (size_t i = 0; i < 2; i++) {
        fd = dial();
        (void)say(fd, LAST[i], strlen(LAST[i]));
        hear(fd, got, sizeof got, false);
        CHECK(strstr(got, "\r\nConnection: close\r\n") != nullptr && is_closed(fd));
        (void)close(fd);
    }
    fd = dial();
    SAY(fd, "GET / HTTP/1.0\r\nConnection: Keep-Alive\r\n\r\n");
    hear(fd, got, sizeof got, false);
    CHECK(strstr(got, "\r\nConnection: keep-alive\r\n") != nullptr);
    SAY(fd, "GET /leave HTTP/1.0\r\n\r\n");
    CHECK(is_closed(fd));
    (void)close(fd);

    fd = dial();
    SAY(fd, "POST / HTTP/1.1\r\nHost: x\r\nExpect: 100-continue\r\nContent-Length: 2\r\n\r\n");
    CHECK(hears(fd, "HTTP/1.1 100 Continue\r\n\r\n"));
    SAY(fd, "ab");
    CHECK(hears_ok(fd, "POST / ? [ab]"));
    /* A client may end its side and still read. */
    SAY(fd, "GET /last HTTP/1.1\r\nHost: x\r\n\r\n");
    (void)shutdown(fd, SHUT_WR);
    CHECK(hears_ok(fd, "GET /last ? []"));
    CHECK(is_closed(fd));
    (void)close(fd);
}

static void test_paths(void) {
    static const char *const cases[][2] = {
        {"/a%20b", "/a b ?"},
        {"/%C3%A4", "/\xc3\xa4 ?"},
        {"/\xc3\xa4", "/\xc3\xa4 ?"},
        {"/a%3Fb?c%3F", "/a?b ?c%3F"},
        {"/../../etc/passwd", "/etc/passwd ?"},
        {"/%2e%2e/%2E./x", "/x ?"},
        {"/a%2f..%2f..%2fetc", "/etc ?"},
        {"/a/./b/..", "/a/ ?"},
        {"/.hidden/...", "/.hidden/... ?"},
        {"/%252e%252e/", "/%2e%2e/ ?"},
        {"/a+b", "/a+b ?"},
        {"http://other/x?y", "/x ?y"},
        {"http://other", "/ ?"},
        {"http://other?y", "/ ?y"},
        {"*", "* ?"},
    };
    int fd = dial();
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        char asks[256];
        char want[256];
        int n = snprintf(asks, sizeof asks, "GET %s HTTP/1.1\r\nHost: x\r\n\r\n", cases[i][0]);
        (void)snprintf(want, sizeof want, "GET %s []", cases[i][1]);
        (void)say(fd, asks, (size_t)n);
        CHECK(hears_ok(fd, want));
    }
    (void)close(fd);
}

static void test_refused(void) {
    static const struct {
        const char *asks;
        int status;
    } cases[] = {
        {"GET /\r\n\r\n", 400},
        {"GET / HTTP/1.1 \r\nHost: x\r\n\r\n", 400},
        {"GET / x HTTP/1.1\r\nHost: x\r\n\r\n", 400},
        {"GET  / HTTP/1.1\r\nHost: x\r\n\r\n", 400},
        {"GET x HTTP/1.1\r\nHost: x\r\n\r\n", 400},
        {"GET ?x HTTP/1.1\r\nHost: x\r\n\r\n", 400},
        {"G(T / HTTP/1.1\r\nHost: x\r\n\r\n", 400},
        {"GET / HTTX/1.1\r\nHost: x\r\n\r\n", 400},
        {"GET / HTTP/2.0\r\nHost: x\r\n\r\n", 505},
        {"GET /%zz HTTP/1.1\r\nHost: x\r\n\r\n", 400},
        {"GET /%00 HTTP/1.1\r\nHost: x\r\n\r\n", 400},
        {"GET /\x01 HTTP/1.1\r\nHost: x\r\n\r\n", 400},
        {"GET / HTTP/1.1\r\n\r\n", 400},
        {"GET / HTTP/1.1\r\nHost: x\r\nHost: y\r\n\r\n", 400},
        {"GET / HTTP/1.1\r\nHost: x\r\nwhat\r\n\r\n", 400},
        {"GET / HTTP/1.1\r\nHost : x\r\n\r\n", 400},
        {"POST / HTTP/1.1\r\nHost: x\r\nContent-Length: -1\r\n\r\n", 400},
        {"POST / HTTP/1.1\r\nHost: x\r\nContent-Length: 1\r\nContent-Length: 2\r\n\r\n", 400},
        {"POST / HTTP/1.1\r\nHost: x\r\nContent-Length: 1\r\nTransfer-Encoding: chunked\r\n\r\n",
         400},
        {"POST / HTTP/1.1\r\nHost: x\r\nTransfer-Encoding: gzip\r\n\r\n", 400},
        {"POST / HTTP/1.0\r\nHost: x\r\nTransfer-Encoding: chunked\r\n\r\n", 400},
        {"POST / HTTP/1.1\r\nHost: x\r\nTransfer-Encoding: chunked\r\n\r\nx\r\n", 400},
        {"POST / HTTP/1.1\r\nHost: x\r\nContent-Length: 10485761\r\n\r\n", 413},
        {"POST / HTTP/1.1\r\nHost: x\r\nContent-Length: 99999999999999999999\r\n\r\n", 400},
        {"\x16\x03\x01\x02", 400}, /* the start of https */
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        int fd = dial();
        char got[1024];
        (void)say(fd, cases[i].asks, strlen(cases[i].asks));
        hear(fd, got, sizeof got, false);
        if (atoi(got + 9) != cases[i].status) {
            fprintf(stderr, "got '%s', want %d for '%s'\n", got, cases[i].status, cases[i].asks);
        }
        CHECK(atoi(got + 9) == cases[i].status);
        CHECK(strstr(got, "\r\nConnection: close\r\n") != nullptr && is_closed(fd));
        (void)close(fd);
    }
    /* Too long, by clients that send all of it before they listen. */
    char *lots = malloc(LONG_BODY);
    REQUIRE(lots != nullptr);
    memset(lots, 'a', LONG_BODY);
    for (int i = 0; i < 3; i++) {
        int fd = dial();
        char got[1024];
        if (i == 0) {
            SAY(fd, "GET / HTTP/1.1\r\nHost: x\r\nA: ");
        } else if (i == 1) {
            SAY(fd, "POST / HTTP/1.1\r\nHost: x\r\nContent-Length: 20000000\r\n\r\n");
        } else {
            SAY(fd, "POST / HTTP/1.1\r\nHost: x\r\nTransfer-Encoding: chunked\r\n\r\n1312d00\r\n");
        }
        /* All of it is taken, so that they get to see the answer. */
        CHECK(say(fd, lots, LONG_BODY));
        hear(fd, got, sizeof got, false);
        CHECK(atoi(got + 9) == (i == 0 ? 431 : 413));
        (void)close(fd);
    }
    free(lots);
}

/* Somebody who is slow to read a long answer keeps nobody waiting. */
static void test_long_answer(void) {
    int slow = dial();
    SAY(slow, "GET /long HTTP/1.1\r\nHost: x\r\n\r\nGET /next HTTP/1.1\r\nHost: x\r\n\r\n");
    int fd = dial();
    for (int i = 0; i < 100; i++) {
        SAY(fd, "GET /a HTTP/1.1\r\nHost: x\r\n\r\n");
        CHECK(hears_ok(fd, "GET /a ? []"));
    }
    char *got = malloc(LONG_BODY + 1024);
    REQUIRE(got != nullptr);
    hear(slow, got, LONG_BODY + 1024, false);
    const char *body = strstr(got, "\r\n\r\n");
    CHECK(body != nullptr && strlen(body + 4) == LONG_BODY &&
          memcmp(body + 4, long_body.ptr, LONG_BODY) == 0);
    CHECK(hears_ok(slow, "GET /next ? []"));
    free(got);
    /* And who leaves in the middle of it does no harm. */
    SAY(slow, "GET /long HTTP/1.1\r\nHost: x\r\n\r\n");
    (void)recv(slow, &(char){0}, 1, 0);
    (void)close(slow);
    SAY(fd, "GET /b HTTP/1.1\r\nHost: x\r\n\r\n");
    CHECK(hears_ok(fd, "GET /b ? []"));
    (void)close(fd);
}

static void test_times(void) {
    http_times_t usual = http_times;
    http_times = (http_times_t){
        .idle = 500 * MS, .head = 500 * MS, .step = 1000 * MS, .linger = 60 * MS, .look = 10 * MS};
    start(3);
    int64_t begin = axon_time_ns();
    int step = dial();
    SAY(step, "POST / HTTP/1.1\r\nHost: x\r\nContent-Length: 30\r\n\r\n");
    int idle = dial();
    int head = dial();
    int reads = dial();
    SAY(reads, "GET /long HTTP/1.1\r\nHost: x\r\n\r\n");
    /* A byte now and then is enough for a body, but not for headers. It takes longer than a
     * step may, and each wait is much shorter than that, as this thread may have to wait too. */
    for (int i = 0; i < 10; i++) {
        SAY(head, "A");
        SAY(step, "b");
        (void)usleep(120000);
    }
    CHECK(is_closed(idle));
    char byte = 0;
    CHECK(recv(head, &byte, 1, 0) <= 0);
    SAY(step, "12345678901234567890");
    CHECK(hears_ok(step, "POST / ? [bbbbbbbbbb12345678901234567890]"));
    CHECK(is_closed(step));
    /* It did not read, and so gets no more than what was on its way. */
    size_t total = 0;
    ssize_t n = 0;
    char part_of[65536];
    while ((n = recv(reads, part_of, sizeof part_of, 0)) > 0) {
        total += (size_t)n;
    }
    CHECK(total < LONG_BODY);
    CHECK(axon_time_ns() - begin < 20000 * MS);
    (void)close(idle);
    (void)close(head);
    (void)close(step);
    (void)close(reads);
    stop();
    http_times = usual;
}

/* When there are no files left, those who are quiet make room for new ones. */
static void test_full(void) {
    struct rlimit usual;
    REQUIRE(getrlimit(RLIMIT_NOFILE, &usual) == 0);
    int fds[40];
    /* This one never asks, and so is quiet since before the server had any other. After an
     * answer that is only so once the thread that sent it goes on, which may take a while. */
    fds[0] = dial();
    for (size_t i = 1; i < 40; i++) {
        fds[i] = dial();
        SAY(fds[i], "GET /a HTTP/1.1\r\nHost: x\r\n\r\n");
        CHECK(hears_ok(fds[i], "GET /a ? []"));
    }
    /* Room for new files is only below the limit, whatever numbers are in use. */
    int next = dup(fds[0]);
    (void)close(next);
    int late[3];
    for (size_t i = 0; i < 3; i++) {
        late[i] = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        struct timeval five = {.tv_sec = 5};
        (void)setsockopt(late[i], SOL_SOCKET, SO_RCVTIMEO, &five, sizeof five);
    }
    struct rlimit tight = {.rlim_cur = (rlim_t)next, .rlim_max = usual.rlim_max};
    CHECK(setrlimit(RLIMIT_NOFILE, &tight) == 0);
    for (size_t i = 0; i < 3; i++) {
        CHECK(connect(late[i], (struct sockaddr *)&address, sizeof address) == 0);
        SAY(late[i], "GET /late HTTP/1.1\r\nHost: x\r\n\r\n");
        CHECK(hears_ok(late[i], "GET /late ? []"));
    }
    CHECK(setrlimit(RLIMIT_NOFILE, &usual) == 0);
    /* The one that had been quiet for the longest time went first. */
    CHECK(is_closed(fds[0]));
    SAY(fds[39], "GET /a HTTP/1.1\r\nHost: x\r\n\r\n");
    CHECK(hears_ok(fds[39], "GET /a ? []"));
    for (size_t i = 0; i < 40; i++) {
        (void)close(fds[i]);
    }
    for (size_t i = 0; i < 3; i++) {
        (void)close(late[i]);
    }
}

static void *ask_many(void *arg) {
    (void)arg;
    uintptr_t wrong = 0;
    for (int i = 0; i < 10; i++) {
        int fd = dial();
        for (int j = 0; j < 20; j++) {
            SAY(fd, "GET /a HTTP/1.1\r\nHost: x\r\n\r\nPOST /b HTTP/1.1\r\nHost: x\r\n"
                    "Content-Length: 2\r\n\r\nhi");
            wrong += hears_ok(fd, "GET /a ? []") && hears_ok(fd, "POST /b ? [hi]") ? 0 : 1;
        }
        if (i % 3 == 0) {
            SAY(fd, "GET /long HTTP/1.1\r\nHost: x\r\n\r\n");
        }
        (void)close(fd);
    }
    return (void *)wrong;
}

static void run_clients(void *(*client)(void *)) {
    pthread_t threads[MANY];
    for (size_t i = 0; i < MANY; i++) {
        CHECK(pthread_create(&threads[i], nullptr, client, (void *)i) == 0);
    }
    for (size_t i = 0; i < MANY; i++) {
        void *wrong = nullptr;
        CHECK(pthread_join(threads[i], &wrong) == 0 && wrong == nullptr);
    }
}

static void test_many(void) {
    run_clients(ask_many);
}

/* Asks at about the time when the server gives up on it. Either all of the answer comes, or
 * nothing does. */
static void *ask_late(void *arg) {
    unsigned seed = (unsigned)(uintptr_t)arg;
    uintptr_t wrong = 0;
    uintptr_t answered = 0;
    int64_t begin = axon_time_ns();
    for (int64_t now = begin; now < begin + (answered > 0 ? 700 : 20000) * MS;
         now = axon_time_ns()) {
        int fd = dial();
        for (;;) {
            char got[256] = "";
            (void)usleep((useconds_t)rand_r(&seed) % 3000);
            SAY(fd, "GET /a HTTP/1.1\r\nHost: x\r\n");
            if (rand_r(&seed) % 4 == 0) {
                (void)usleep((useconds_t)rand_r(&seed) % 3000);
            }
            bool leaves = rand_r(&seed) % 16 == 0; /* in the middle of a long answer */
            if (leaves) {
                SAY(fd, "\r\nGET /long HTTP/1.1\r\nHost: x\r\n");
            }
            SAY(fd, "\r\n");
            hear(fd, got, sizeof got, false);
            const char *body = strstr(got, "\r\n\r\n");
            bool whole = body != nullptr && strcmp(body, "\r\n\r\nGET /a ? []") == 0;
            wrong += whole || got[0] == '\0' ? 0 : 1;
            answered += whole ? 1 : 0;
            if (!whole || leaves) {
                break;
            }
        }
        (void)close(fd);
    }
    return (void *)(answered > 0 ? wrong : 1);
}

static void test_late(void) {
    http_times_t usual = http_times;
    http_times = (http_times_t){
        .idle = 2 * MS, .head = 2 * MS, .step = 2 * MS, .linger = MS, .look = MS / 2};
    start(MANY);
    run_clients(ask_late);
    stop();
    http_times = usual;
}

static bool finds(const char *query, const char *name, const char *want) {
    axon_str_t out = {0};
    bool found = axon_http_query(query, (int64_t)strlen(query), name, (int64_t)strlen(name), &out);
    bool ok = found == (want != nullptr) &&
              (want == nullptr || is(http_text(out.ptr, out.len), want));
    axon_rc_release(out.owner);
    return ok;
}

static void test_query(void) {
    CHECK(finds("?a=1&b=2", "a", "1"));
    CHECK(finds("?a=1&b=2", "b", "2"));
    CHECK(finds("?a=1&b=2", "c", nullptr));
    CHECK(finds("?a=1&a=2", "a", "1"));
    CHECK(finds("?a%20b=c%26d+e", "a b", "c&d e"));
    CHECK(finds("?a=b=c", "a", "b=c"));
    CHECK(finds("?a", "a", ""));
    CHECK(finds("?a=", "a", ""));
    CHECK(finds("?=x", "", "x"));
    CHECK(finds("?", "", nullptr));
    CHECK(finds("?&&a=1&", "a", "1"));
    CHECK(finds("?&&", "", nullptr));
    CHECK(finds("?a=%zz%4", "a", "%zz%4"));
}

int main(void) {
    (void)axon_task_share_files();
    char *text = axon_rc_alloc(LONG_BODY, 1, nullptr);
    for (size_t i = 0; i < LONG_BODY; i++) {
        text[i] = (char)('a' + i * 7 % 26);
    }
    long_body = (axon_str_t){.ptr = text, .len = (int64_t)LONG_BODY, .owner = text};
    static const size_t LOOPS[] = {1, MANY};
    for (size_t i = 0; i < 2; i++) {
        start(LOOPS[i]);
        RUN(test_requests);
        RUN(test_answers);
        RUN(test_paths);
        RUN(test_refused);
        RUN(test_long_answer);
        RUN(test_full);
        RUN(test_many);
        stop();
    }
    RUN(test_times);
    RUN(test_late);
    RUN(test_query);
    axon_rc_release(text);
    return test_failures != 0;
}
