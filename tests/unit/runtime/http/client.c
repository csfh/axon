/*
 * tests/unit/runtime/http/client.c - Unit tests for runtime/http/client.c.
 *
 * The other side is a thread that follows a script: for each connection the steps to take on
 * it, in order. Encryption is tested in tests/https.sh.
 */

#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include "test.h"
#include "axon_internal.h"
#include "axon_rt.h"

static const int64_t MS = 1000000;

typedef struct {
    enum {
        END,   /* of this connection; two of them are the end of the script */
        ASKED, /* read a request with `text` in it */
        NOT,   /* the last request does not have `text` in it */
        SAY,
        DRIP,  /* say it one byte at a time */
        PAUSE, /* for as long as `text` says, in ms */
        FLOOD, /* say `text` over and over until nobody listens, or 64 MB */
        ECHO,  /* read a body of `text` bytes, and send every part of it back at once */
        GONE,  /* the other side has hung up */
    } what;
    const char *text;
} step_t;

typedef struct {
    const step_t *steps;
    int fd;
    int port;
    pthread_t thread;
    _Atomic(int) failures;
    _Atomic(int) ended; /* connections */
} server_t;

static bool send_whole(int fd, const char *ptr, size_t len) {
    while (len > 0) {
        ssize_t n = send(fd, ptr, len, MSG_NOSIGNAL);
        if (n <= 0) {
            return false;
        }
        ptr += n;
        len -= (size_t)n;
    }
    return true;
}

/* Reads up to the end of the headers, byte by byte so that nothing after them is lost. */
static void read_request(int fd, char *buf, size_t cap) {
    size_t len = 0;
    while (len + 1 < cap && recv(fd, buf + len, 1, 0) == 1) {
        len++;
        if (len >= 4 && memcmp(buf + len - 4, "\r\n\r\n", 4) == 0) {
            break;
        }
    }
    buf[len] = '\0';
}

static void echo(int fd, size_t left) {
    static char part[65536];
    while (left > 0) {
        ssize_t n = recv(fd, part, left < sizeof part ? left : sizeof part, 0);
        if (n <= 0 || !send_whole(fd, part, (size_t)n)) {
            return;
        }
        left -= (size_t)n;
    }
}

static bool take(server_t *s, int fd, const step_t *step, char *asked, size_t cap) {
    char byte = 0;
    switch (step->what) {
    case ASKED:
        read_request(fd, asked, cap);
        return strstr(asked, step->text) != nullptr;
    case NOT:
        return strstr(asked, step->text) == nullptr;
    case SAY:
        (void)send_whole(fd, step->text, strlen(step->text));
        return true;
    case DRIP:
        for (const char *c = step->text; *c != '\0'; c++) {
            (void)send_whole(fd, c, 1);
            (void)usleep(100);
        }
        return true;
    case PAUSE:
        (void)usleep((useconds_t)atoi(step->text) * 1000);
        return true;
    case FLOOD:
        for (size_t n = 0; n < 64 * 1024 * 1024; n += strlen(step->text)) {
            if (!send_whole(fd, step->text, strlen(step->text))) {
                return true;
            }
        }
        return false;
    case ECHO:
        echo(fd, (size_t)atol(step->text));
        return true;
    case GONE:
        return recv(fd, &byte, 1, 0) <= 0;
    case END:
        break;
    }
    (void)s;
    return false;
}

/* So that a test that goes wrong fails instead of waiting forever. */
static void limit_waits(int fd) {
    struct timeval five = {.tv_sec = 5};
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &five, sizeof five);
}

static void *serve(void *arg) {
    server_t *s = arg;
    char asked[8192] = "";
    const step_t *step = s->steps;
    while (step->what != END) {
        int fd = accept(s->fd, nullptr, nullptr);
        limit_waits(fd);
        for (; step->what != END; step++) {
            if (!take(s, fd, step, asked, sizeof asked)) {
                fprintf(stderr, "step %d '%s' failed after: %s\n", (int)(step - s->steps),
                        step->text, asked);
                atomic_fetch_add(&s->failures, 1);
            }
        }
        step++;
        (void)close(fd);
        atomic_fetch_add(&s->ended, 1);
    }
    return nullptr;
}

static void start(server_t *s, const step_t *steps) {
    *s = (server_t){.steps = steps, .fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0)};
    struct sockaddr_in at = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    socklen_t len = sizeof at;
    CHECK(bind(s->fd, (struct sockaddr *)&at, sizeof at) == 0 && listen(s->fd, 64) == 0);
    CHECK(getsockname(s->fd, (struct sockaddr *)&at, &len) == 0);
    s->port = ntohs(at.sin_port);
    limit_waits(s->fd);
    CHECK(pthread_create(&s->thread, nullptr, serve, s) == 0);
}

/* Waits until the server has hung up on `n` connections. */
static void wait_ended(server_t *s, int n) {
    for (int i = 0; i < 10000 && atomic_load(&s->ended) < n; i++) {
        (void)usleep(1000);
    }
    CHECK(atomic_load(&s->ended) == n);
}

static void stop(server_t *s) {
    CHECK(pthread_join(s->thread, nullptr) == 0);
    (void)close(s->fd);
    CHECK(atomic_load(&s->failures) == 0);
}

/* Sends a request to `path` and compares what comes with "200 body", or the error without the
 * URL in front. */
typedef struct {
    const char *method;
    const char *path;
    const char *headers;
    const char *body;
    int64_t timeout;
} ask_t;

static axon_str_t ask(const server_t *s, ask_t a, bool *ok) {
    char url[128];
    (void)snprintf(url, sizeof url, "http://127.0.0.1:%d%s", s->port, a.path);
    const char *headers = a.headers != nullptr ? a.headers : "";
    const char *body = a.body != nullptr ? a.body : "";
    axon_str_t out = {0};
    *ok = axon_http_send(a.method, (int64_t)strlen(a.method), url, (int64_t)strlen(url), headers,
                         (int64_t)strlen(headers), body, (int64_t)strlen(body),
                         a.timeout != 0 ? a.timeout : 10000 * MS, &out) == 1;
    return out;
}

static bool gives(const server_t *s, ask_t a, const char *want) {
    bool ok = false;
    axon_str_t out = ask(s, a, &ok);
    char got[512];
    if (ok) {
        (void)snprintf(got, sizeof got, "%d %.*s", (int)axon_http_status(out.ptr, out.len),
                       (int)axon_http_body_end(out.ptr, out.len), out.ptr);
    } else {
        const char *space = memmem(out.ptr, (size_t)out.len, ": ", 2);
        size_t from = space != nullptr ? (size_t)(space - out.ptr) + 2 : 0;
        (void)snprintf(got, sizeof got, "%.*s", (int)((size_t)out.len - from), out.ptr + from);
    }
    axon_rc_release(out.owner);
    if (strcmp(got, want) != 0) {
        fprintf(stderr, "got '%s', want '%s'\n", got, want);
    }
    return strcmp(got, want) == 0;
}

static bool get(const server_t *s, const char *want) {
    return gives(s, (ask_t){.method = "GET", .path = "/"}, want);
}

static void test_request(void) {
    server_t s;
    static const step_t steps[] = {
        {ASKED, "GET /a%20b?c HTTP/1.1\r\nHost: 127.0.0.1:"},
        {NOT, "Content-Length"},
        {SAY, "HTTP/1.1 200 OK\r\nContent-Length: 2\r\nA: b\r\n\r\nhi"},
        {ASKED, "POST / HTTP/1.1"},
        {NOT, "Expect"},
        {ECHO, "0"},
        {SAY, "HTTP/1.1 201 Created\r\nContent-Length: 0\r\n\r\n"},
        {END, ""},
        {ASKED, "\r\nX-A: 1\r\nUser-Agent: me\r\nHost: you\r\nContent-Length: 3\r\n\r\n"},
        {NOT, "User-Agent: axon"},
        {NOT, "Host: 127"},
        {SAY, "HTTP/1.1 404 Not Found\r\nConnection: close\r\nContent-Length: 4\r\n\r\ngone"},
        {END, ""},
        {END, ""},
    };
    start(&s, steps);
    CHECK(gives(&s, (ask_t){.method = "get", .path = "/a b?c#d"}, "200 hi"));
    CHECK(gives(&s, (ask_t){.method = "POST", .path = ""}, "201 "));
    /* The server hangs up after that, which the next request has to notice. */
    wait_ended(&s, 1);
    CHECK(gives(&s,
                (ask_t){.method = "DELETE",
                        .path = "/",
                        .headers = "X-A: 1\nUser-Agent: me\nHost: you\n",
                        .body = "abc"},
                "404 gone"));
    stop(&s);

    axon_str_t out = {0};
    CHECK(axon_http_send("A B", 3, "http://x/", 9, "", 0, "", 0, 0, &out) == 0);
    axon_rc_release(out.owner);
}

static void test_bodies(void) {
    server_t s;
    static const step_t steps[] = {
        {ASKED, "GET"},
        {SAY, "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n3\r\nabc\r\n2;x\r\nde\r\n"},
        {SAY, "0\r\nTrailer: x\r\n\r\n"},
        {ASKED, "GET"},
        {DRIP, "HTTP/1.1 200\r\ntransfer-encoding: chunked\r\n\r\n3\r\nabc\r\n0\r\n\r\n"},
        {ASKED, "GET"},
        {DRIP, "HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nabcde"},
        {ASKED, "GET"},
        {SAY, "HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 103 Early Hints\r\nLink: x\r\n\r\n"},
        {SAY, "HTTP/1.1 200 OK\r\nContent-Length: 1\r\n\r\na"},
        {ASKED, "HEAD"},
        {SAY, "HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\n"},
        {ASKED, "GET"},
        {SAY, "HTTP/1.1 304 Not Modified\r\nContent-Length: 5\r\n\r\n"},
        {ASKED, "GET"},
        {SAY, "HTTP/1.1 204 No Content\r\n\r\n"},
        {ASKED, "GET"},
        {SAY, "HTTP/1.0 200 OK\r\n\r\nuntil"},
        {PAUSE, "5"},
        {SAY, " the end"},
        {END, ""},
        {ASKED, "GET"},
        {SAY, "HTTP/1.1 200 OK\r\nContent-Length: 1\r\n\r\nabc"},
        {GONE, ""},
        {END, ""},
        {ASKED, "GET"},
        {SAY, "HTTP/1.0 200 OK\r\nContent-Length: 1\r\n\r\na"},
        {GONE, ""},
        {END, ""},
        {ASKED, "Connection: close"},
        {SAY, "HTTP/1.1 200 OK\r\nContent-Length: 1\r\n\r\na"},
        {GONE, ""},
        {END, ""},
        {END, ""},
    };
    start(&s, steps);
    CHECK(get(&s, "200 abcde"));
    CHECK(get(&s, "200 abc"));
    CHECK(get(&s, "200 abcde"));
    CHECK(get(&s, "200 a"));
    CHECK(gives(&s, (ask_t){.method = "HEAD", .path = "/"}, "200 "));
    CHECK(get(&s, "304 "));
    CHECK(get(&s, "204 "));
    CHECK(get(&s, "200 until the end"));
    /* None of these may be used again: one server says too much, the next hangs up by its
     * rules, and the last has to because we said so. */
    CHECK(get(&s, "200 a"));
    CHECK(get(&s, "200 a"));
    CHECK(gives(&s, (ask_t){.method = "GET", .path = "/", .headers = "Connection: close\n"},
                "200 a"));
    stop(&s);
}

static void test_wrong_replies(void) {
    server_t s;
    static const struct {
        const char *say;
        const char *want;
    } cases[] = {
        {"", "it hung up without a reply"},
        {"HTTP/1.1 200 OK\r\nContent-", "it hung up in the middle of its reply"},
        {"HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nabc", "it hung up in the middle of its reply"},
        {"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n3\r\nab",
         "it hung up in the middle of its reply"},
        {"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n3\r\nabc\r\n",
         "it hung up in the middle of its reply"},
        {"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\nx\r\n",
         "cannot read its reply: a chunk of it has no length"},
        {"HTTP/1.1 200 OK\r\nTransfer-Encoding: gzip\r\n\r\n",
         "cannot read its reply: its Transfer-Encoding is not chunked"},
        {"HTTP/1.1 200 OK\r\nContent-Length: x\r\n\r\n",
         "cannot read its reply: its Content-Length is not one number"},
        {"HTTP/1.1 200 OK\r\nwhat\r\n\r\n",
         "cannot read its reply: a line among its headers is no header"},
        {"SSH-2.0-OpenSSH\r\n", "cannot read its reply: it does not speak HTTP"},
        {"HTTP/2 200\r\n\r\n", "cannot read its reply: it does not speak HTTP"},
        {"HTTP/1.1 2000 OK\r\n\r\n", "cannot read its reply: it does not speak HTTP"},
        {"HTTP/1.1 099 OK\r\n\r\n", "cannot read its reply: it does not speak HTTP"},
        {"HTTP/1.1 101 Switching\r\n\r\n", "it wants to speak something other than HTTP"},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        step_t steps[] = {{ASKED, "GET"}, {SAY, cases[i].say}, {END, ""}, {END, ""}};
        start(&s, steps);
        CHECK(get(&s, cases[i].want));
        stop(&s);
    }
    static const step_t endless[] = {
        {ASKED, "GET"}, {SAY, "HTTP/1.1 200 OK\r\n"}, {FLOOD, "A: b\r\n"}, {END, ""}, {END, ""},
    };
    start(&s, endless);
    CHECK(get(&s, "cannot read its reply: its headers are longer than 256 KB"));
    stop(&s);
    /* So long that it cannot be true. Memory is only taken for what comes. */
    static const step_t boast[] = {
        {ASKED, "GET"},
        {SAY, "HTTP/1.1 200 OK\r\nContent-Length: 900000000000000000\r\n\r\nabc"},
        {END, ""},
        {END, ""},
    };
    start(&s, boast);
    CHECK(get(&s, "it hung up in the middle of its reply"));
    stop(&s);
}

static void test_timeouts(void) {
    server_t s;
    static const step_t steps[] = {
        {ASKED, "GET"},
        {GONE, ""},
        {END, ""},
        {ASKED, "GET"},
        {SAY, "HTTP/1.1 200 OK\r\nContent-Length: 3\r\n\r\n"},
        {PAUSE, "30"},
        {SAY, "a"},
        {PAUSE, "30"},
        {SAY, "b"},
        {PAUSE, "30"},
        {SAY, "c"},
        {END, ""},
        {END, ""},
    };
    start(&s, steps);
    int64_t begin = axon_time_ns();
    CHECK(gives(&s, (ask_t){.method = "GET", .path = "/", .timeout = 50 * MS},
                "timed out after 50ms"));
    /* It is for all of it, not for each wait. */
    CHECK(gives(&s, (ask_t){.method = "GET", .path = "/", .timeout = 50 * MS},
                "timed out after 50ms"));
    int64_t took = axon_time_ns() - begin;
    CHECK(took >= 100 * MS && took < 9000 * MS);
    stop(&s);
}

static void test_redirects(void) {
    server_t s;
    server_t other;
    static const step_t others[] = {
        {ASKED, "GET /there HTTP/1.1"},
        {NOT, "secret"},
        {NOT, "Host: named"},
        {SAY, "HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nthere"},
        {END, ""},
        {END, ""},
    };
    start(&other, others);
    char away[128];
    (void)snprintf(away, sizeof away,
                   "HTTP/1.1 302 Found\r\nLocation: http://127.0.0.1:%d/there\r\n"
                   "Content-Length: 0\r\n\r\n",
                   other.port);
    const step_t steps[] = {
        {ASKED, "GET /a/b HTTP/1.1"},
        {SAY, "HTTP/1.1 301 Moved\r\nLocation: ../c?d\r\nContent-Length: 4\r\n\r\ngone"},
        {ASKED, "GET /c?d HTTP/1.1"},
        {SAY, "HTTP/1.1 200 OK\r\nContent-Length: 4\r\n\r\nhere"},
        /* Keys are for the server they were meant for. */
        {ASKED, "Authorization: secret\r\nX-Other: public\r\nCookie: secret\r\n"},
        {SAY, away},
        {ASKED, "POST"},
        {SAY, "HTTP/1.1 303 See Other\r\nLocation: /c\r\nContent-Length: 0\r\n\r\n"},
        {ASKED, "GET"},
        {SAY, "HTTP/1.1 302 Found\r\nLocation: mailto:x\r\nContent-Length: 0\r\n\r\n"},
        {ASKED, "GET"},
        {SAY, "HTTP/1.1 302 Found\r\nContent-Length: 2\r\n\r\nhm"},
        {END, ""},
        {END, ""},
    };
    start(&s, steps);
    CHECK(gives(&s, (ask_t){.method = "GET", .path = "/a/b"}, "200 here"));
    CHECK(gives(&s,
                (ask_t){.method = "GET",
                        .path = "/",
                        .headers = "Authorization: secret\nX-Other: public\nCookie: secret\n"
                                   "Host: named\n"},
                "200 there"));
    CHECK(gives(&s, (ask_t){.method = "POST", .path = "/", .body = ""}, "303 "));
    bool ok = true;
    axon_str_t out = ask(&s, (ask_t){.method = "GET", .path = "/"}, &ok);
    static const char WANT[] = "mailto:x: a redirect led here: a URL starts with http:// or "
                               "https://";
    CHECK(!ok && out.len == (int64_t)strlen(WANT) && memcmp(out.ptr, WANT, strlen(WANT)) == 0);
    axon_rc_release(out.owner);
    CHECK(get(&s, "302 hm"));
    stop(&s);
    stop(&other);

    step_t loop[2 * 11 + 2] = {0};
    for (int i = 0; i < 11; i++) {
        loop[2 * i] = (step_t){ASKED, "GET / "};
        loop[2 * i + 1] =
            (step_t){SAY, "HTTP/1.1 302 Found\r\nLocation: /\r\nContent-Length: 0\r\n\r\n"};
    }
    loop[22].text = loop[23].text = "";
    start(&s, loop);
    CHECK(get(&s, "it was redirected more than 10 times"));
    stop(&s);
}

/* A server that hangs up just when a request comes that it may have carried out. */
static void test_hang_up(void) {
    server_t s;
    static const step_t steps[] = {
        {ASKED, "GET"},
        {SAY, "HTTP/1.1 200 OK\r\nContent-Length: 1\r\n\r\n1"},
        {ASKED, "GET"},
        {END, ""},
        {ASKED, "GET"},
        {SAY, "HTTP/1.1 200 OK\r\nContent-Length: 1\r\n\r\n2"},
        {ASKED, "POST"},
        {END, ""},
        {ASKED, "GET"},
        {SAY, "HTTP/1.1 200 OK\r\nContent-Length: 1\r\n\r\n3"},
        {END, ""},
        {ASKED, "POST"},
        {SAY, "HTTP/1.1 200 OK\r\nContent-Length: 1\r\n\r\n4"},
        {END, ""},
        {END, ""},
    };
    start(&s, steps);
    CHECK(get(&s, "200 1"));
    CHECK(get(&s, "200 2")); /* asked again, on a new connection */
    CHECK(gives(&s, (ask_t){.method = "POST", .path = "/"}, "it hung up without a reply"));
    CHECK(get(&s, "200 3"));
    /* It has hung up by now, and that is seen before anything is sent. */
    wait_ended(&s, 3);
    CHECK(gives(&s, (ask_t){.method = "POST", .path = "/"}, "200 4"));
    stop(&s);
}

static void test_long_bodies(void) {
    server_t s;
    size_t len = 20000000;
    char *body = malloc(len + 1);
    REQUIRE(body != nullptr);
    for (size_t i = 0; i < len; i++) {
        body[i] = (char)('a' + i * 7 % 26);
    }
    body[len] = '\0';

    /* It refuses, and hangs up while the rest is still on its way. */
    static const step_t refuses[] = {
        {ASKED, "POST"},
        {SAY, "HTTP/1.1 413 Too Large\r\nContent-Length: 3\r\n\r\nno!"},
        {PAUSE, "1000"},
        {END, ""},
        {END, ""},
    };
    start(&s, refuses);
    CHECK(gives(&s, (ask_t){.method = "POST", .path = "/", .body = body}, "413 no!"));
    stop(&s);

    /* It sends back what it gets, and so only reads on when we read too. */
    static const step_t echoes[] = {
        {ASKED, "POST"},
        {SAY, "HTTP/1.1 200 OK\r\nContent-Length: 20000000\r\n\r\n"},
        {ECHO, "20000000"},
        {END, ""},
        {END, ""},
    };
    start(&s, echoes);
    bool ok = false;
    axon_str_t out = ask(&s, (ask_t){.method = "POST", .path = "/", .body = body}, &ok);
    CHECK(ok && axon_http_body_end(out.ptr, out.len) == (int64_t)len &&
          memcmp(out.ptr, body, len) == 0);
    axon_rc_release(out.owner);
    stop(&s);
    free(body);
}

/* --- Many threads at once --- */

typedef struct {
    int fd;
    _Atomic(int) connections;
} counter_t;

static void *count_one(void *arg) {
    int fd = (int)(intptr_t)arg;
    char asked[4096];
    for (;;) {
        read_request(fd, asked, sizeof asked);
        char *path = strstr(asked, "GET /");
        if (path == nullptr) {
            break;
        }
        int n = atoi(path + 5);
        char reply[128];
        int len = snprintf(reply, sizeof reply, "%d", n * 2);
        len = snprintf(reply, sizeof reply, "HTTP/1.1 200 OK\r\nContent-Length: %d\r\n\r\n%d", len,
                       n * 2);
        (void)send_whole(fd, reply, (size_t)len);
        if (n % 10 == 9) {
            break; /* hangs up without having said so */
        }
    }
    (void)close(fd);
    return nullptr;
}

static void *count(void *arg) {
    counter_t *c = arg;
    int fd = -1;
    while ((fd = accept(c->fd, nullptr, nullptr)) >= 0) {
        pthread_t thread;
        atomic_fetch_add(&c->connections, 1);
        if (pthread_create(&thread, nullptr, count_one, (void *)(intptr_t)fd) == 0) {
            (void)pthread_detach(thread);
        }
    }
    return nullptr;
}

static void *ask_many(void *arg) {
    server_t s = {.port = (int)(intptr_t)arg};
    size_t wrong = 0;
    for (int i = 0; i < 100; i++) {
        char path[16];
        char want[24];
        (void)snprintf(path, sizeof path, "/%d", i);
        (void)snprintf(want, sizeof want, "200 %d", i * 2);
        wrong += gives(&s, (ask_t){.method = "GET", .path = path}, want) ? 0 : 1;
    }
    return (void *)(uintptr_t)wrong;
}

static void test_threads(void) {
    counter_t c = {.fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0)};
    struct sockaddr_in at = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    socklen_t len = sizeof at;
    CHECK(bind(c.fd, (struct sockaddr *)&at, sizeof at) == 0 && listen(c.fd, 64) == 0);
    CHECK(getsockname(c.fd, (struct sockaddr *)&at, &len) == 0);
    pthread_t server;
    CHECK(pthread_create(&server, nullptr, count, &c) == 0);
    pthread_t threads[8];
    axon_rt_share(true);
    for (size_t i = 0; i < 8; i++) {
        CHECK(pthread_create(&threads[i], nullptr, ask_many,
                             (void *)(intptr_t)ntohs(at.sin_port)) == 0);
    }
    for (size_t i = 0; i < 8; i++) {
        void *wrong = nullptr;
        CHECK(pthread_join(threads[i], &wrong) == 0 && wrong == nullptr);
    }
    axon_rt_share(false);
    /* One for every ten requests, which is when it hangs up. */
    CHECK(atomic_load(&c.connections) >= 80 && atomic_load(&c.connections) < 160);
    (void)shutdown(c.fd, SHUT_RDWR);
    CHECK(pthread_join(server, nullptr) == 0);
    (void)close(c.fd);
}

/* --- Parts --- */

static bool is(uint8_t ok, axon_str_t *out, const char *want) {
    char got[256];
    (void)snprintf(got, sizeof got, "%s%.*s", ok == 1 ? "" : "!", (int)out->len,
                   out->len > 0 ? out->ptr : "");
    axon_rc_release(out->owner);
    *out = (axon_str_t){0};
    if (strcmp(got, want) != 0) {
        fprintf(stderr, "got '%s', want '%s'\n", got, want);
    }
    return strcmp(got, want) == 0;
}

static bool header_gives(const char *name, const char *value, const char *want) {
    axon_str_t out = {0};
    uint8_t ok = axon_http_add_header("A: b\n", 5, name, (int64_t)strlen(name), value,
                                      (int64_t)strlen(value), &out);
    return is(ok, &out, want);
}

static bool query_gives(const char *url, const char *want) {
    axon_str_t out = {0};
    uint8_t ok = axon_http_add_query(url, (int64_t)strlen(url), "a b", 3, "c&d", 3, &out);
    return is(ok, &out, want);
}

static bool finds(const char *name, const char *want) {
    static const char HEADERS[] = "A: 1\nEmpty: \nB: 2\na: 3\n";
    axon_str_t out = {0};
    uint8_t ok = axon_http_header(HEADERS, (int64_t)strlen(HEADERS), name, (int64_t)strlen(name),
                                  &out);
    return is(ok, &out, want);
}

static void test_parts(void) {
    CHECK(header_gives("C", "d e", "A: b\nC: d e\n"));
    CHECK(header_gives("C", "", "A: b\nC: \n"));
    CHECK(header_gives("C D", "e", "!C D: this is no name for a header"));
    CHECK(header_gives("", "e", "!: this is no name for a header"));
    CHECK(header_gives("C", "d\r\nEvil: e", "!C: a header cannot have line breaks in it"));
    CHECK(header_gives("C", "d\nEvil: e", "!C: a header cannot have line breaks in it"));
    CHECK(header_gives("content-length", "5", "!content-length: this header is set by std/http"));
    CHECK(query_gives("http://x/", "http://x/?a%20b=c%26d"));
    CHECK(query_gives("http://x/?y=1", "http://x/?y=1&a%20b=c%26d"));
    CHECK(query_gives("http://x/?", "http://x/?a%20b=c%26d"));
    CHECK(query_gives("http://x/?y&", "http://x/?y&a%20b=c%26d"));
    CHECK(query_gives("http://x/#?top", "http://x/?a%20b=c%26d"));
    CHECK(finds("A", "1, 3"));
    CHECK(finds("b", "2"));
    CHECK(finds("empty", ""));
    CHECK(finds("C", "!"));
}

int main(void) {
    (void)axon_task_share_files();
    RUN(test_request);
    RUN(test_bodies);
    RUN(test_wrong_replies);
    RUN(test_timeouts);
    RUN(test_redirects);
    RUN(test_hang_up);
    RUN(test_long_bodies);
    RUN(test_threads);
    RUN(test_parts);
    return test_failures != 0;
}
