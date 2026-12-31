/*
 * runtime/http/server.c - Answering requests: the C side of `http.serve`.
 *
 * Several threads run the same loop: each asks axon_http_next() for a request, answers it, and
 * asks for the next one. All of them wait for events of one epoll, so whoever is free gets
 * what comes next, and no request goes from one thread to another. They only ever get a
 * request that has arrived as a whole. So no thread waits for a client, and any number of
 * clients can be connected without saying anything.
 *
 * A connection belongs to one thread at a time. While it waits for its client it is armed in
 * the epoll, for one event, and belongs to nobody. The thread that gets the event has it until
 * it arms it again, and must not touch it after that. What does not fit into the socket when
 * it is answered is left to whoever gets the event that there is room.
 *
 * Only the thread that has a connection closes it. When one has to go that belongs to nobody,
 * as its client is too slow, another thread ends it with shutdown(), which makes an event.
 *
 * A request is one string: the body, the method, the path, "?" with the query, and the headers
 * in the form of http.h. Its owner is an asked_t, which knows the connection.
 */

#define _GNU_SOURCE

#include "http/http.h"

#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/timerfd.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>

#include "net/net.h"

static constexpr size_t MAX_HEAD = 64 * 1024;
static constexpr size_t MAX_BODY = 10 * 1024 * 1024;
/* Of all requests that are arriving. */
static constexpr size_t MAX_HELD = 256 * 1024 * 1024;
static constexpr size_t READ_SIZE = 64 * 1024;
static constexpr int READS_AT_ONCE = 16; /* of one connection, before it is the turn of others */
static constexpr int ACCEPTS_AT_ONCE = 256;
static constexpr size_t COPIED_BODY = 4096; /* rather than counted */

http_times_t http_times = {
    .idle = 60 * NET_SECOND,
    .head = 30 * NET_SECOND,
    .step = 30 * NET_SECOND,
    .linger = 2 * NET_SECOND,
    .look = NET_SECOND,
};

typedef enum : uint8_t {
    BUSY,      /* a thread has it */
    QUIET,     /* waits for the start of a request */
    READING,   /* waits for the rest of it */
    WRITING,   /* waits for room for the rest of an answer */
    ANSWERED,  /* waits for its turn, as more requests have arrived already */
    LINGERING, /* only so that the client gets to see the last answer */
} state_t;

typedef struct server_t server_t;

typedef struct conn_t {
    struct conn_t *prev; /* of all of the server, under `mu` */
    struct conn_t *next;
    server_t *server;
    int fd;
    _Atomic(state_t) state;
    _Atomic(int64_t) deadline; /* of the state, if that is not BUSY */
    bool last;   /* it closes after this request */
    bool lingers; /* and before that waits for the client to stop sending */
    bool old;    /* HTTP/1.0 */
    bool silent; /* the reply has no body, whatever its headers say: HEAD */

    /* The request that is arriving. */
    axon_strbuf_t in;   /* its bytes, as they came, unless all of it came at once */
    size_t seen;      /* see http_head_end() */
    size_t head_end;  /* 0 until all headers are there */
    size_t body_end;  /* of what was read of the body, without the lines between chunks */
    uint64_t length;
    http_framing_t framing;
    http_chunks_t chunks;
    axon_strbuf_t head; /* the string of the request but for its body */
    size_t method_end;
    size_t path_end;
    size_t query_end;

    /* The rest of the answer. */
    axon_strbuf_t out;
    size_t out_from;
    void *body_owner; /* of `body`, or null if that is in `out` as well */
    http_text_t body;
} conn_t;

/* Ends of the parts of a request, for std/http.axon. */
enum { PART_BODY, PART_METHOD, PART_PATH, PART_QUERY, PART_HEADERS, PARTS };

typedef struct asked_t {
    conn_t *conn; /* null once it is answered */
    size_t ends[PARTS];
    char text[];
} asked_t;

struct server_t {
    int listen_fd;
    int epoll_fd;
    int timer_fd;
    _Atomic(size_t) held;

    pthread_mutex_t mu; /* over what follows */
    conn_t *conns;
    bool timed;  /* the timer runs, as there is something to look after */
    bool paused; /* nobody is accepted, as there are no files left for another connection */

    char text[]; /* where it listens, which is the string that stands for it */
};

static server_t *server_of(const char *text) {
    return (server_t *)(uintptr_t)(text - offsetof(server_t, text));
}

static asked_t *asked_of(const char *text) {
    return (asked_t *)(uintptr_t)(text - offsetof(asked_t, text));
}

/* --- Connections --- */

/* Gives it to whoever gets the event that there is something to read or room to write. */
static void arm(conn_t *c, state_t state, int64_t time) {
    bool writes = state == WRITING || state == ANSWERED;
    struct epoll_event e = {.events = (writes ? EPOLLOUT : EPOLLIN) | EPOLLONESHOT,
                            .data.ptr = c};
    int epoll_fd = c->server->epoll_fd;
    int fd = c->fd;
    /* In this order, look_for_late() never sees the new state with an old deadline. */
    atomic_store_explicit(&c->deadline, axon_time_ns() + time, memory_order_relaxed);
    atomic_store_explicit(&c->state, state, memory_order_release);
    (void)epoll_ctl(epoll_fd, EPOLL_CTL_MOD, fd, &e);
}

/* Counts what `in` takes, which is nothing for most requests: then the threads must not
 * wait for each other here. */
static void count_held(server_t *s, size_t before, size_t after) {
    if (after != before) {
        atomic_fetch_add_explicit(&s->held, after - before, memory_order_relaxed);
    }
}

static void watch_listener(server_t *s, int how) {
    struct epoll_event e = {.events = EPOLLIN | EPOLLONESHOT, .data.ptr = &s->listen_fd};
    (void)epoll_ctl(s->epoll_fd, how, s->listen_fd, &e);
}

/* Makes one event after a while. Under `mu`. */
static void start_timer(server_t *s) {
    struct itimerspec in = {.it_value = {.tv_sec = http_times.look / NET_SECOND,
                                         .tv_nsec = http_times.look % NET_SECOND}};
    s->timed = timerfd_settime(s->timer_fd, 0, &in, nullptr) == 0;
}

static void drop_answer(conn_t *c) {
    axon_rc_release(c->body_owner);
    axon_strbuf_destroy(&c->out);
    axon_strbuf_init(&c->out);
    c->out_from = 0;
    c->body_owner = nullptr;
    c->body = (http_text_t){0};
}

static void close_conn(conn_t *c) {
    server_t *s = c->server;
    (void)pthread_mutex_lock(&s->mu);
    if (c->prev != nullptr) {
        c->prev->next = c->next;
    } else {
        s->conns = c->next;
    }
    if (c->next != nullptr) {
        c->next->prev = c->prev;
    }
    bool resume = s->paused;
    s->paused = false;
    (void)pthread_mutex_unlock(&s->mu);
    /* Closing alone is not enough while a program that os.run() starts has a copy of it. */
    (void)epoll_ctl(s->epoll_fd, EPOLL_CTL_DEL, c->fd, nullptr);
    (void)close(c->fd);
    count_held(s, c->in.cap, 0);
    drop_answer(c);
    axon_strbuf_destroy(&c->in);
    axon_strbuf_destroy(&c->head);
    axon_strbuf_destroy(&c->out);
    free(c);
    if (resume) {
        watch_listener(s, EPOLL_CTL_MOD);
    }
}

static void add_conn(server_t *s, int fd) {
    conn_t *c = calloc(1, sizeof *c);
    if (c == nullptr) {
        (void)close(fd);
        return;
    }
    net_tune(fd);
    c->server = s;
    c->fd = fd;
    atomic_init(&c->state, QUIET);
    atomic_init(&c->deadline, axon_time_ns() + http_times.idle);
    axon_strbuf_init(&c->in);
    axon_strbuf_init(&c->head);
    axon_strbuf_init(&c->out);
    (void)pthread_mutex_lock(&s->mu);
    c->next = s->conns;
    if (s->conns != nullptr) {
        s->conns->prev = c;
    }
    s->conns = c;
    if (!s->timed) {
        start_timer(s);
    }
    (void)pthread_mutex_unlock(&s->mu);
    struct epoll_event e = {.events = EPOLLIN | EPOLLONESHOT, .data.ptr = c};
    if (epoll_ctl(s->epoll_fd, EPOLL_CTL_ADD, fd, &e) != 0) {
        close_conn(c);
    }
}

/* Ends the connection that has been quiet for the longest time, as there are no files left. As
 * soon as any is closed, or else after a while, it goes on with accepting. */
static void make_room(server_t *s) {
    conn_t *quiet = nullptr;
    int64_t since = INT64_MAX;
    (void)pthread_mutex_lock(&s->mu);
    for (conn_t *c = s->conns; c != nullptr; c = c->next) {
        int64_t deadline = atomic_load_explicit(&c->deadline, memory_order_relaxed);
        if (atomic_load_explicit(&c->state, memory_order_relaxed) == QUIET && deadline < since) {
            quiet = c;
            since = deadline;
        }
    }
    if (quiet != nullptr) {
        (void)shutdown(quiet->fd, SHUT_RDWR);
    }
    s->paused = true;
    if (!s->timed) {
        start_timer(s);
    }
    (void)pthread_mutex_unlock(&s->mu);
}

static void accept_all(server_t *s) {
    for (int i = 0; i < ACCEPTS_AT_ONCE; i++) {
        int fd = accept4(s->listen_fd, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (fd >= 0) {
            add_conn(s, fd);
        } else if (errno == EMFILE || errno == ENFILE || errno == ENOBUFS || errno == ENOMEM) {
            make_room(s);
            return;
        } else if (errno != EINTR && errno != ECONNABORTED) {
            break;
        }
    }
    watch_listener(s, EPOLL_CTL_MOD);
}

/* Ends connections that are out of time. One that a thread gets an event for just now may be
 * among them, which is as if that had come a moment later. */
static void look_for_late(server_t *s) {
    int64_t now = axon_time_ns();
    (void)pthread_mutex_lock(&s->mu);
    for (conn_t *c = s->conns; c != nullptr; c = c->next) {
        if (atomic_load_explicit(&c->state, memory_order_acquire) != BUSY &&
            atomic_load_explicit(&c->deadline, memory_order_relaxed) <= now) {
            (void)shutdown(c->fd, SHUT_RDWR);
        }
    }
    bool resume = s->paused;
    s->paused = false;
    s->timed = false;
    if (s->conns != nullptr) {
        start_timer(s);
    }
    (void)pthread_mutex_unlock(&s->mu);
    if (resume) {
        watch_listener(s, EPOLL_CTL_MOD);
    }
}

/* --- Sending --- */

/* Sends what is left. Returns whether that was all; if not, `failed` says whether it never
 * will be. */
static bool send_rest(conn_t *c, bool *failed) {
    *failed = false;
    while (c->out_from < c->out.len || c->body.len > 0) {
        struct iovec parts[2] = {
            {.iov_base = c->out.data + c->out_from, .iov_len = c->out.len - c->out_from},
            {.iov_base = (void *)(uintptr_t)c->body.ptr, .iov_len = c->body.len},
        };
        bool started = parts[0].iov_len == 0;
        struct msghdr m = {.msg_iov = &parts[started ? 1 : 0], .msg_iovlen = started ? 1 : 2};
        ssize_t n = sendmsg(c->fd, &m, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0) {
            *failed = errno != EAGAIN;
            return false;
        }
        size_t of_head = (size_t)n < parts[0].iov_len ? (size_t)n : parts[0].iov_len;
        c->out_from += of_head;
        c->body.ptr += (size_t)n - of_head;
        c->body.len -= (size_t)n - of_head;
    }
    return true;
}

/* Sends the answer as far as possible. The connection may be gone then. */
static void send_answer(conn_t *c) {
    bool failed = false;
    bool sent = send_rest(c, &failed);
    if (sent) {
        drop_answer(c);
    }
    if (failed || (sent && c->last && !c->lingers)) {
        close_conn(c);
    } else if (!sent) {
        arm(c, WRITING, http_times.step);
    } else if (c->last) {
        (void)shutdown(c->fd, SHUT_WR);
        arm(c, LINGERING, http_times.linger);
    } else if (c->in.len == 0) {
        arm(c, QUIET, http_times.idle);
    } else {
        arm(c, ANSWERED, http_times.step);
    }
}

static const char *reason_of(int64_t status) {
    static const struct {
        int64_t status;
        const char *reason;
    } REASONS[] = {
        {200, "OK"},
        {201, "Created"},
        {202, "Accepted"},
        {204, "No Content"},
        {206, "Partial Content"},
        {301, "Moved Permanently"},
        {302, "Found"},
        {303, "See Other"},
        {304, "Not Modified"},
        {307, "Temporary Redirect"},
        {308, "Permanent Redirect"},
        {400, "Bad Request"},
        {401, "Unauthorized"},
        {403, "Forbidden"},
        {404, "Not Found"},
        {405, "Method Not Allowed"},
        {409, "Conflict"},
        {410, "Gone"},
        {413, "Content Too Large"},
        {415, "Unsupported Media Type"},
        {422, "Unprocessable Content"},
        {429, "Too Many Requests"},
        {431, "Request Header Fields Too Large"},
        {500, "Internal Server Error"},
        {501, "Not Implemented"},
        {502, "Bad Gateway"},
        {503, "Service Unavailable"},
        {504, "Gateway Timeout"},
        {505, "HTTP Version Not Supported"},
    };
    for (size_t i = 0; i < sizeof REASONS / sizeof REASONS[0]; i++) {
        if (REASONS[i].status == status) {
            return REASONS[i].reason;
        }
    }
    return "";
}

/* Adds the header Date, whose text is the same for a whole second. */
static void put_date(axon_strbuf_t *sb) {
    static _Thread_local time_t second = 0;
    static _Thread_local char text[48];
    struct timespec now;
    (void)clock_gettime(CLOCK_REALTIME_COARSE, &now);
    if (now.tv_sec != second) {
        static const char DAYS[] = "SunMonTueWedThuFriSat";
        static const char MONTHS[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
        struct tm t;
        (void)gmtime_r(&now.tv_sec, &t);
        (void)snprintf(text, sizeof text, "Date: %.3s, %02u %.3s %04u %02u:%02u:%02u GMT\r\n",
                       DAYS + 3 * t.tm_wday, (unsigned)t.tm_mday % 100, MONTHS + 3 * t.tm_mon,
                       (unsigned)(t.tm_year + 1900) % 10000, (unsigned)t.tm_hour % 100,
                       (unsigned)t.tm_min % 100, (unsigned)t.tm_sec % 100);
        second = now.tv_sec;
    }
    axon_strbuf_str(sb, text);
}

static bool has_header(http_text_t headers, const char *name) {
    size_t at = 0;
    http_text_t value = {0};
    return http_find(headers, name, strlen(name), &at, &value);
}

/* Writes the lines before the body to `out`. */
static void put_head(conn_t *c, int64_t status, http_text_t headers, size_t body_len) {
    static const char *const OURS[] = {"Content-Length", "Transfer-Encoding", "Connection"};
    axon_strbuf_t *sb = &c->out;
    bool may_have_body = status != 204 && status != 304;
    axon_strbuf_str(sb, "HTTP/1.1 ");
    axon_strbuf_i64(sb, status);
    axon_strbuf_str(sb, " ");
    axon_strbuf_str(sb, reason_of(status));
    axon_strbuf_str(sb, "\r\n");
    for (size_t at = 0; at < headers.len;) {
        const char *line = headers.ptr + at;
        const char *nl = memchr(line, '\n', headers.len - at);
        size_t len = nl != nullptr ? (size_t)(nl - line) : headers.len - at;
        http_text_t one = {line, len};
        bool ours = false;
        for (size_t i = 0; i < sizeof OURS / sizeof OURS[0]; i++) {
            ours = ours || has_header(one, OURS[i]);
        }
        c->last = c->last || http_has_word(one, "Connection", "close");
        if (!ours) {
            axon_strbuf_bytes(sb, line, (int64_t)len);
            axon_strbuf_str(sb, "\r\n");
        }
        at += len + 1;
    }
    if (body_len > 0 && may_have_body && !has_header(headers, "Content-Type")) {
        axon_strbuf_str(sb, "Content-Type: text/plain; charset=utf-8\r\n");
    }
    if (may_have_body) {
        axon_strbuf_str(sb, "Content-Length: ");
        axon_strbuf_ui64(sb, body_len);
        axon_strbuf_str(sb, "\r\n");
    }
    if (!has_header(headers, "Date")) {
        put_date(sb);
    }
    if (c->last || c->old) {
        axon_strbuf_str(sb, c->last ? "Connection: close\r\n" : "Connection: keep-alive\r\n");
    }
    axon_strbuf_str(sb, "\r\n");
}

/* Answers a request that no program gets to see, and closes. */
static void refuse(conn_t *c, int64_t status, const char *why) {
    char text[160];
    int n = snprintf(text, sizeof text, "%s\n", why);
    c->last = true;
    put_head(c, status, (http_text_t){0}, (size_t)n);
    axon_strbuf_bytes(&c->out, text, n);
    /* It may still be sending. Without reading that, the system would tell it that the
     * connection broke, and it would not look at the answer. */
    c->lingers = true;
    send_answer(c);
}

/* --- Reading --- */

static void forget_request(conn_t *c) {
    c->seen = 0;
    c->head_end = 0;
    c->body_end = 0;
    c->length = 0;
    c->framing = HTTP_NONE;
    c->chunks = (http_chunks_t){0};
    c->head.len = 0;
}

/* Reads "GET /path?query HTTP/1.1" into `head`. Returns 0 or the status to refuse it with. */
static int read_first_line(conn_t *c, http_text_t line) {
    const char *space = memchr(line.ptr, ' ', line.len);
    size_t method = space != nullptr ? (size_t)(space - line.ptr) : 0;
    const char *second = method > 0 ? memrchr(line.ptr, ' ', line.len) : nullptr;
    if (second == nullptr || second == space || !http_is_token((http_text_t){line.ptr, method})) {
        return 400;
    }
    http_text_t target = {space + 1, (size_t)(second - space) - 1};
    http_text_t version = {second + 1, line.len - (size_t)(second + 1 - line.ptr)};
    if (version.len != 8 || memcmp(version.ptr, "HTTP/", 5) != 0 || version.ptr[6] != '.') {
        return 400;
    }
    if (version.ptr[5] != '1') {
        return 505;
    }
    c->old = version.ptr[7] == '0';
    for (size_t i = 0; i < target.len; i++) {
        if ((unsigned char)target.ptr[i] <= ' ' || target.ptr[i] == 0x7f) {
            return 400;
        }
    }
    /* It may be a whole URL, of which only the path matters here. */
    size_t scheme = target.len > 8 && http_same((http_text_t){target.ptr, 7}, "http://", 7) ? 7
                    : target.len > 8 && http_same((http_text_t){target.ptr, 8}, "https://", 8)
                        ? 8
                        : 0;
    if (scheme > 0) {
        while (scheme < target.len && target.ptr[scheme] != '/' && target.ptr[scheme] != '?') {
            scheme++;
        }
        target = (http_text_t){target.ptr + scheme, target.len - scheme};
    }
    const char *question = target.len > 0 ? memchr(target.ptr, '?', target.len) : nullptr;
    size_t path = question != nullptr ? (size_t)(question - target.ptr) : target.len;
    bool star = path == 1 && target.ptr[0] == '*';
    if (!star && (path > 0 ? target.ptr[0] != '/' : scheme == 0)) {
        return 400;
    }

    axon_strbuf_t *sb = &c->head;
    axon_strbuf_bytes(sb, line.ptr, (int64_t)method);
    c->method_end = sb->len;
    c->silent = method == 4 && memcmp(line.ptr, "HEAD", 4) == 0;
    if (star || path == 0) {
        axon_strbuf_str(sb, star ? "*" : "/");
    } else if (memchr(target.ptr, '%', path) == nullptr &&
               memmem(target.ptr, path, "/.", 2) == nullptr) {
        axon_strbuf_bytes(sb, target.ptr, (int64_t)path);
    } else {
        /* A program that makes the name of a file of it must not leave its directory. */
        axon_strbuf_t plain;
        axon_strbuf_init(&plain);
        bool ok = http_unescape(&plain, (http_text_t){target.ptr, path}, false) &&
                  memchr(plain.data, '\0', plain.len) == nullptr;
        if (ok) {
            http_put_path(sb, (http_text_t){plain.data, plain.len});
        }
        axon_strbuf_destroy(&plain);
        if (!ok) {
            return 400;
        }
    }
    c->path_end = sb->len;
    if (question != nullptr) {
        axon_strbuf_bytes(sb, question, (int64_t)(target.len - path));
    } else {
        axon_strbuf_str(sb, "?");
    }
    c->query_end = sb->len;
    return 0;
}

/* Reads the lines before the body. Returns 0 or the status to refuse it with. */
static int read_head(conn_t *c, http_text_t text, const char **why) {
    const char *nl = memchr(text.ptr, '\n', text.len);
    size_t len = (size_t)(nl - text.ptr);
    http_text_t line = {text.ptr, len - (len > 0 && nl[-1] == '\r' ? 1 : 0)};
    *why = "this is no request";
    int status = read_first_line(c, line);
    if (status != 0) {
        return status;
    }
    *why = http_read_headers((http_text_t){nl + 1, text.len - len - 1}, &c->head);
    http_text_t headers = {c->head.data + c->query_end, c->head.len - c->query_end};
    if (*why == nullptr) {
        *why = http_framing(headers, true, &c->framing, &c->length);
    }
    if (*why == nullptr && c->old && c->framing == HTTP_CHUNKED) {
        *why = "HTTP/1.0 has no chunks";
    }
    size_t at = 0;
    http_text_t host = {0};
    bool named = http_find(headers, "Host", 4, &at, &host);
    if (*why == nullptr && ((!named && !c->old) || http_find(headers, "Host", 4, &at, &host))) {
        *why = "it needs one Host";
    }
    if (*why != nullptr) {
        return 400;
    }
    c->last = c->old ? !http_has_word(headers, "Connection", "keep-alive")
                     : http_has_word(headers, "Connection", "close");
    if (c->length > MAX_BODY) {
        *why = "a body can have 10 MB";
        return 413;
    }
    return 0;
}

typedef enum : uint8_t { NEEDS_MORE, COMPLETE, REFUSED } progress_t;

/* Reads on in `buf`, which has all of the request that has come. When it is complete, `end` is
 * where it ends. Otherwise `len` is how much of `buf` has to be kept. */
static progress_t read_on(conn_t *c, char *buf, size_t *len, size_t *end) {
    const char *why = nullptr;
    int status = 0;
    if (c->head_end == 0) {
        c->head_end = http_head_end((http_text_t){buf, *len}, &c->seen);
        if (c->head_end == 0 && !http_is_token((http_text_t){buf, 1})) {
            /* It does not start like a request, as when somebody tries https here. */
            status = 400;
            why = "this is no request";
        } else if ((c->head_end == 0 ? *len : c->head_end) > MAX_HEAD) {
            status = 431;
            why = "all headers together can have 64 KB";
        } else if (c->head_end == 0) {
            return NEEDS_MORE;
        } else {
            status = read_head(c, (http_text_t){buf, c->head_end}, &why);
            c->body_end = c->head_end;
        }
        if (status != 0) {
            refuse(c, status, why);
            return REFUSED;
        }
        http_text_t headers = {c->head.data + c->query_end, c->head.len - c->query_end};
        if (c->framing != HTTP_NONE && *len == c->head_end && !c->old &&
            http_has_word(headers, "Expect", "100-continue")) {
            (void)send(c->fd, "HTTP/1.1 100 Continue\r\n\r\n", 25, MSG_NOSIGNAL);
        }
    }
    if (c->framing != HTTP_CHUNKED) {
        c->body_end = *len - c->head_end < c->length ? *len : c->head_end + (size_t)c->length;
        *end = c->body_end;
        return c->body_end == c->head_end + c->length ? COMPLETE : NEEDS_MORE;
    }
    size_t used = 0;
    size_t n = http_unchunk(&c->chunks, buf + c->body_end, *len - c->body_end, &used);
    if (n == SIZE_MAX || c->body_end - c->head_end + n > MAX_BODY) {
        refuse(c, n == SIZE_MAX ? 400 : 413,
               n == SIZE_MAX ? "a chunk has no length" : "a body can have 10 MB");
        return REFUSED;
    }
    *end = c->body_end + used;
    c->body_end += n;
    if (c->chunks.state != CHUNK_DONE) {
        *len = c->body_end;
        return NEEDS_MORE;
    }
    return COMPLETE;
}

static void drop_asked(void *payload) {
    asked_t *a = payload;
    if (a->conn != nullptr) {
        /* Its task did not come to an end. */
        close_conn(a->conn);
    }
}

/* Makes the string of a request that is complete. */
static asked_t *new_asked(conn_t *c, const char *buf) {
    size_t body = c->body_end - c->head_end;
    size_t len = body + c->head.len;
    asked_t *a = axon_rc_alloc(sizeof *a + len, alignof(asked_t), drop_asked);
    a->conn = c;
    a->ends[PART_BODY] = body;
    a->ends[PART_METHOD] = body + c->method_end;
    a->ends[PART_PATH] = body + c->path_end;
    a->ends[PART_QUERY] = body + c->query_end;
    a->ends[PART_HEADERS] = len;
    if (body > 0) {
        memcpy(a->text, buf + c->head_end, body);
    }
    memcpy(a->text + body, c->head.data, c->head.len);
    return a;
}

/* Keeps buf[from..len) in `in`, which `buf` may be the memory of. */
static void keep(conn_t *c, char *buf, size_t from, size_t len) {
    size_t before = c->in.cap;
    if (from == len) {
        /* Most connections are quiet most of the time, and then have no memory for this. */
        axon_strbuf_destroy(&c->in);
        axon_strbuf_init(&c->in);
    } else if (buf == c->in.data) {
        memmove(buf, buf + from, len - from);
        c->in.len = len - from;
    } else {
        c->in.len = 0;
        axon_strbuf_bytes(&c->in, buf + from, (int64_t)(len - from));
    }
    count_held(c->server, before, c->in.cap);
}

/* How many line ends are at the start: some clients send one too many after a body. */
static size_t blank_start(const char *buf, size_t len) {
    size_t n = 0;
    while (n < len && (buf[n] == '\r' || buf[n] == '\n')) {
        n++;
    }
    return n;
}

/* Waits for the rest of a request, or its start, until the deadline that there is. */
static void wait_for_more(conn_t *c) {
    int64_t left = atomic_load_explicit(&c->deadline, memory_order_relaxed) - axon_time_ns();
    arm(c, c->in.len == 0 ? QUIET : READING, left > 0 ? left : 0);
}

/* Reads on in `buf`, which is `in` or came at the start of a request. Returns whether the
 * connection still wants to read. If not, it is gone, or `out` is its request. */
static bool take_in(conn_t *c, char *buf, size_t len, asked_t **out) {
    if (c->head_end == 0 && c->seen == 0) {
        size_t blank = blank_start(buf, len);
        if (blank > 0 && buf == c->in.data) {
            keep(c, buf, blank, len);
            buf = c->in.data;
        } else {
            buf += blank;
        }
        len -= blank;
        if (len == 0) {
            return true;
        }
        atomic_store_explicit(&c->deadline, axon_time_ns() + http_times.head, memory_order_relaxed);
    }
    size_t end = 0;
    progress_t progress = read_on(c, buf, &len, &end);
    if (progress == NEEDS_MORE) {
        if (buf == c->in.data) {
            c->in.len = len;
        } else {
            keep(c, buf, 0, len);
        }
        if (c->head_end > 0) {
            atomic_store_explicit(&c->deadline, axon_time_ns() + http_times.step,
                                  memory_order_relaxed);
        }
        return true;
    }
    if (progress == COMPLETE) {
        *out = new_asked(c, buf);
        keep(c, buf, end, len);
        forget_request(c);
    }
    return false;
}

/* Reads what has arrived. Returns the request if it is complete with that. */
static asked_t *read_conn(conn_t *c, char *scratch) {
    server_t *s = c->server;
    asked_t *asked = nullptr;
    for (int i = 0; i < READS_AT_ONCE; i++) {
        /* What fits is read next to the rest, and a request that comes at once never gets
         * there. */
        bool first = c->in.len == 0;
        size_t before = c->in.cap;
        size_t more = c->in.len > READ_SIZE ? c->in.len : READ_SIZE;
        char *to = first ? scratch : axon_strbuf_room(&c->in, more);
        count_held(s, before, c->in.cap);
        size_t cap = first ? READ_SIZE : c->in.cap - c->in.len;
        ssize_t n = recv(c->fd, to, cap, 0);
        if (n < 0 && (errno == EAGAIN || errno == EINTR)) {
            break;
        }
        if (n <= 0) {
            close_conn(c);
            return nullptr;
        }
        if (atomic_load_explicit(&s->held, memory_order_relaxed) > MAX_HELD) {
            refuse(c, 503, "too much is arriving at once");
            return nullptr;
        }
        c->in.len += first ? 0 : (size_t)n;
        if (!take_in(c, first ? to : c->in.data, first ? (size_t)n : c->in.len, &asked)) {
            return asked;
        }
        if ((size_t)n < cap) {
            break;
        }
    }
    wait_for_more(c);
    return nullptr;
}

/* Goes on with a connection that had sent more than one request. */
static asked_t *read_answered(conn_t *c) {
    asked_t *asked = nullptr;
    if (take_in(c, c->in.data, c->in.len, &asked)) {
        wait_for_more(c);
    }
    return asked;
}

/* Throws away what a client still sends to a connection that is over. */
static void read_linger(conn_t *c, char *scratch) {
    ssize_t n = 1;
    for (int i = 0; i < READS_AT_ONCE && n > 0; i++) {
        n = recv(c->fd, scratch, READ_SIZE, 0);
    }
    int64_t left = atomic_load_explicit(&c->deadline, memory_order_relaxed) - axon_time_ns();
    if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR) || left <= 0) {
        close_conn(c);
        return;
    }
    arm(c, LINGERING, left);
}

/* --- The loops --- */

/* Does what an event is for. Returns the request if one is complete with that. */
static asked_t *handle_event(server_t *s, void *what, char *scratch) {
    if (what == &s->listen_fd) {
        accept_all(s);
    } else if (what == &s->timer_fd) {
        look_for_late(s);
    } else if (what != nullptr) {
        conn_t *c = what;
        switch (atomic_exchange_explicit(&c->state, BUSY, memory_order_acquire)) {
        case WRITING:
            send_answer(c);
            break;
        case ANSWERED:
            return read_answered(c);
        case LINGERING:
            read_linger(c, scratch);
            break;
        case BUSY:
        case QUIET:
        case READING:
            return read_conn(c, scratch);
        }
    }
    return nullptr;
}

int64_t axon_http_threads(void) {
    return axon_task_own_threads();
}

uint8_t axon_http_next(const char *server, int64_t len, axon_str_t *out) {
    (void)len;
    server_t *s = server_of(server);
    char scratch[READ_SIZE];
    while (!axon_rt_stop_requested()) {
        /* Only one event, as those behind it would have to wait for its answer. */
        struct epoll_event e;
        if (epoll_wait(s->epoll_fd, &e, 1, -1) != 1) {
            continue;
        }
        asked_t *a = handle_event(s, e.data.ptr, scratch);
        if (a != nullptr) {
            *out = (axon_str_t){.ptr = a->text, .len = (int64_t)a->ends[PARTS - 1], .owner = a};
            axon_task_run_next();
            return 1;
        }
    }
    return net_fail_errno("http.serve", 10, ECANCELED, 0, out);
}

/* --- Starting --- */

static void drop_server(void *payload) {
    server_t *s = payload;
    while (s->conns != nullptr) {
        close_conn(s->conns);
    }
    (void)close(s->listen_fd);
    (void)close(s->epoll_fd);
    (void)close(s->timer_fd);
    (void)pthread_mutex_destroy(&s->mu);
}

static void watch(server_t *s, int fd, void *what, uint32_t how) {
    struct epoll_event e = {.events = EPOLLIN | how, .data.ptr = what};
    if (fd >= 0) {
        (void)epoll_ctl(s->epoll_fd, EPOLL_CTL_ADD, fd, &e);
    }
}

/* Gives a string that is the server, whose text is where it listens. */
uint8_t axon_http_listen(const char *address, int64_t len, axon_str_t *out) {
    int fd = net_listen_at(address, (size_t)len, out);
    if (fd < 0) {
        return 0;
    }
    /* Most systems allow 1024 files, but more to those who ask. */
    struct rlimit files;
    if (getrlimit(RLIMIT_NOFILE, &files) == 0 && files.rlim_cur < files.rlim_max) {
        files.rlim_cur = files.rlim_max;
        (void)setrlimit(RLIMIT_NOFILE, &files);
    }
    axon_strbuf_t sb;
    axon_strbuf_init(&sb);
    net_put_address(&sb, fd);
    server_t *s = axon_rc_alloc(sizeof *s + sb.len, alignof(server_t), drop_server);
    memset(s, 0, sizeof *s);
    memcpy(s->text, sb.data, sb.len);
    s->listen_fd = fd;
    s->epoll_fd = epoll_create1(EPOLL_CLOEXEC);
    s->timer_fd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
    if (s->epoll_fd < 0 || s->timer_fd < 0 || pthread_mutex_init(&s->mu, nullptr) != 0) {
        axon_rt_fatal("cannot start a server");
    }
    watch_listener(s, EPOLL_CTL_ADD);
    watch(s, s->timer_fd, &s->timer_fd, EPOLLET); /* nobody reads it, so once for each time */
    watch(s, axon_rt_stop_fd(), nullptr, 0);
    *out = (axon_str_t){.ptr = s->text, .len = (int64_t)sb.len, .owner = s};
    axon_strbuf_destroy(&sb);
    return 1;
}

/* --- What a task does with a request --- */

/* Where part `i` of a request ends. */
int64_t axon_http_part_end(const char *asked, int64_t len, int64_t i) {
    (void)len;
    return i < 0 || i >= PARTS ? 0 : (int64_t)asked_of(asked)->ends[i];
}

/* The value of `name` in "?name=value&other=value", or an error when it is not there. */
uint8_t axon_http_query(const char *query, int64_t len, const char *name, int64_t name_len,
                        axon_str_t *out) {
    http_text_t want = http_text(name, name_len);
    http_text_t left = http_text(query, len);
    axon_strbuf_t sb;
    axon_strbuf_init(&sb);
    uint8_t found = 0;
    *out = (axon_str_t){0};
    while (left.len > 1 && found == 0) {
        left = (http_text_t){left.ptr + 1, left.len - 1};
        const char *and = memchr(left.ptr, '&', left.len);
        http_text_t pair = {left.ptr, and != nullptr ? (size_t)(and - left.ptr) : left.len};
        left = (http_text_t){left.ptr + pair.len, left.len - pair.len};
        const char *is = pair.len > 0 ? memchr(pair.ptr, '=', pair.len) : nullptr;
        size_t n = is != nullptr ? (size_t)(is - pair.ptr) : pair.len;
        sb.len = 0;
        (void)http_unescape(&sb, (http_text_t){pair.ptr, n}, true);
        if (pair.len > 0 && sb.len == want.len &&
            (want.len == 0 || memcmp(sb.data, want.ptr, want.len) == 0)) {
            sb.len = 0;
            if (is != nullptr) {
                (void)http_unescape(&sb, (http_text_t){is + 1, pair.len - n - 1}, true);
            }
            *out = axon_rc_str(sb.data, sb.len);
            found = 1;
        }
    }
    axon_strbuf_destroy(&sb);
    return found;
}

void axon_http_answer(const char *asked, int64_t len, void *owner, int64_t status,
                      const char *headers, int64_t headers_len, void *headers_owner,
                      const char *body, int64_t body_len, void *body_owner) {
    (void)len;
    (void)owner;
    (void)headers_owner;
    asked_t *a = asked_of(asked);
    conn_t *c = a->conn;
    if (c == nullptr) {
        return;
    }
    a->conn = nullptr;
    http_text_t lines = http_text(headers, headers_len);
    http_text_t text = http_text(body, body_len);
    if (status < 200 || status > 999) {
        if (status == -1) {
            fprintf(stderr, "http.serve: %.*s\n", (int)text.len, text.ptr);
        } else {
            fprintf(stderr, "http.serve: %lld is no status of a reply\n", (long long)status);
        }
        status = 500;
        lines.len = 0;
        text.len = 0;
    }
    put_head(c, status, lines, text.len);
    if (!c->silent && status != 204 && status != 304) {
        if (body_owner == nullptr || text.len <= COPIED_BODY) {
            axon_strbuf_bytes(&c->out, text.ptr, (int64_t)text.len);
        } else {
            axon_rc_retain(body_owner);
            c->body_owner = body_owner;
            c->body = text;
        }
    }
    send_answer(c);
}
