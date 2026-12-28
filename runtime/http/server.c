/*
 * runtime/http/server.c - Answering requests: the C side of `http.serve`.
 *
 * The loop of http.serve asks xo_http_next() for a request, starts a task for it, and asks for
 * the next one. The thread that does so, the waiter, watches all connections at once and only
 * ever gives a request that has arrived as a whole. So a task never waits for a client, and
 * any number of clients can be connected without saying anything.
 *
 * A connection belongs to one side at a time. While it waits for a client it is armed in the
 * epoll of the server, for one event, and belongs to the waiter. From when its request is
 * complete until it is answered it belongs to the task. The task sends the answer itself, and
 * what does not fit into the socket is left to the waiter. Handing it over happens under `mu`:
 * after that the one who had it must not touch it again.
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
#include <sys/eventfd.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>

#include "net/net.h"

static constexpr size_t MAX_HEAD = 64 * 1024;
static constexpr size_t MAX_BODY = 10 * 1024 * 1024;
/* Of all requests that have arrived, or are arriving, and are not answered. */
static constexpr size_t MAX_HELD = 256 * 1024 * 1024;
/* Requests that tasks may have at once, running or waiting for a thread. More wait here: if
 * the queue of tasks were full, the waiter would have to run them itself. */
static constexpr size_t MAX_RUNNING = 256;
static constexpr size_t READ_SIZE = 64 * 1024;
static constexpr int READS_AT_ONCE = 16; /* of one connection, before it is the turn of others */
static constexpr int EVENTS = 256;
static constexpr size_t COPIED_BODY = 4096; /* rather than counted */

http_times_t http_times = {
    .idle = 60 * NET_SECOND,
    .head = 30 * NET_SECOND,
    .step = 30 * NET_SECOND,
    .linger = 2 * NET_SECOND,
    .look = NET_SECOND,
};

typedef enum : uint8_t {
    READING,
    ASKED,    /* belongs to a task */
    ANSWERED, /* and has more requests that have arrived already */
    WRITING,
    LINGERING, /* only so that the client gets to see the last answer */
} state_t;

typedef struct server_t server_t;

typedef struct conn_t {
    struct conn_t *prev; /* of all of the server, under `mu` */
    struct conn_t *next;
    struct conn_t *next_answered;
    server_t *server;
    int fd;
    state_t state;
    bool last;   /* it closes after this request */
    bool lingers; /* and before that waits for the client to stop sending */
    bool old;    /* HTTP/1.0 */
    bool silent; /* the reply has no body, whatever its headers say: HEAD */
    int64_t deadline;

    /* The request that is arriving. */
    xo_strbuf_t in;   /* its bytes, as they came, unless all of it came at once */
    size_t seen;      /* see http_head_end() */
    size_t head_end;  /* 0 until all headers are there */
    size_t body_end;  /* of what was read of the body, without the lines between chunks */
    uint64_t length;
    http_framing_t framing;
    http_chunks_t chunks;
    xo_strbuf_t head; /* the string of the request but for its body */
    size_t method_end;
    size_t path_end;
    size_t query_end;

    /* The rest of the answer. */
    xo_strbuf_t out;
    size_t out_from;
    void *body_owner; /* of `body`, or null if that is in `out` as well */
    http_text_t body;
} conn_t;

/* Ends of the parts of a request, for std/http.xo. */
enum { PART_BODY, PART_METHOD, PART_PATH, PART_QUERY, PART_HEADERS, PARTS };

typedef struct asked_t {
    struct asked_t *next; /* that is ready */
    conn_t *conn;         /* null once it is answered */
    server_t *server;     /* counted, from when a task has it */
    size_t held;
    size_t ends[PARTS];
    char text[];
} asked_t;

struct server_t {
    int listen_fd;
    int epoll_fd;
    int wake_fd;
    bool full;   /* there are no files left for another connection */
    bool paused; /* so nobody is accepted for now */
    int64_t next_look;
    struct epoll_event events[EVENTS];
    int nevents;
    int event;
    asked_t *ready; /* requests that wait for others to be answered, the oldest first */
    asked_t *last_ready;
    char *scratch;
    _Atomic(size_t) held;

    pthread_mutex_t mu; /* over what follows, and handing over connections */
    conn_t *conns;
    conn_t *answered;
    size_t running;
    bool wants_room; /* the waiter wants to know when `running` falls */

    char text[]; /* where it listens, which is the string that stands for it */
};

static server_t *server_of(const char *text) {
    return (server_t *)(uintptr_t)(text - offsetof(server_t, text));
}

static asked_t *asked_of(const char *text) {
    return (asked_t *)(uintptr_t)(text - offsetof(asked_t, text));
}

/* --- Connections --- */

static void wake(server_t *s) {
    (void)eventfd_write(s->wake_fd, 1);
}

/* Lets the waiter have it when there is something to read or room to write. Under `mu`. */
static void arm(conn_t *c, state_t state, int64_t time) {
    struct epoll_event e = {.events = (state == WRITING ? EPOLLOUT : EPOLLIN) | EPOLLONESHOT,
                            .data.ptr = c};
    c->state = state;
    c->deadline = xo_time_ns() + time;
    (void)epoll_ctl(c->server->epoll_fd, EPOLL_CTL_MOD, c->fd, &e);
}

static void drop_answer(conn_t *c) {
    xo_rc_release(c->body_owner);
    xo_strbuf_destroy(&c->out);
    xo_strbuf_init(&c->out);
    c->out_from = 0;
    c->body_owner = nullptr;
    c->body = (http_text_t){0};
}

/* Under `mu`. */
static void close_conn(conn_t *c) {
    server_t *s = c->server;
    /* Closing alone is not enough while a program that os.run() starts has a copy of it. */
    (void)epoll_ctl(s->epoll_fd, EPOLL_CTL_DEL, c->fd, nullptr);
    (void)close(c->fd);
    if (c->prev != nullptr) {
        c->prev->next = c->next;
    } else {
        s->conns = c->next;
    }
    if (c->next != nullptr) {
        c->next->prev = c->prev;
    }
    atomic_fetch_sub(&s->held, c->in.cap);
    drop_answer(c);
    xo_strbuf_destroy(&c->in);
    xo_strbuf_destroy(&c->head);
    xo_strbuf_destroy(&c->out);
    free(c);
}

static void lock_and_close(conn_t *c) {
    server_t *s = c->server;
    (void)pthread_mutex_lock(&s->mu);
    close_conn(c);
    (void)pthread_mutex_unlock(&s->mu);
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
    c->state = READING;
    c->deadline = xo_time_ns() + http_times.idle;
    xo_strbuf_init(&c->in);
    xo_strbuf_init(&c->head);
    xo_strbuf_init(&c->out);
    struct epoll_event e = {.events = EPOLLIN | EPOLLONESHOT, .data.ptr = c};
    (void)pthread_mutex_lock(&s->mu);
    c->next = s->conns;
    if (s->conns != nullptr) {
        s->conns->prev = c;
    }
    s->conns = c;
    if (epoll_ctl(s->epoll_fd, EPOLL_CTL_ADD, fd, &e) != 0) {
        close_conn(c);
    }
    (void)pthread_mutex_unlock(&s->mu);
}

static void watch_listener(server_t *s, int how) {
    struct epoll_event e = {.events = EPOLLIN | EPOLLONESHOT, .data.ptr = &s->listen_fd};
    (void)epoll_ctl(s->epoll_fd, how, s->listen_fd, &e);
}

static void accept_all(server_t *s) {
    for (int i = 0; i < EVENTS; i++) {
        int fd = accept4(s->listen_fd, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (fd >= 0) {
            add_conn(s, fd);
        } else if (errno == EMFILE || errno == ENFILE || errno == ENOBUFS || errno == ENOMEM) {
            /* Whoever is quiet has to go, but maybe there is an event for them just now. */
            s->full = true;
            s->paused = true;
            s->next_look = 0;
            return;
        } else if (errno != EINTR && errno != ECONNABORTED) {
            break;
        }
    }
    watch_listener(s, EPOLL_CTL_MOD);
}

/* Closes connections that are out of time, and if there are no files left, also the one that
 * has been quiet for the longest time. Not between events that were not looked at. */
static void look_for_late(server_t *s) {
    int64_t now = xo_time_ns();
    conn_t *quiet = nullptr;
    (void)pthread_mutex_lock(&s->mu);
    for (conn_t *c = s->conns; c != nullptr;) {
        conn_t *next = c->next;
        bool ours = c->state == READING || c->state == WRITING || c->state == LINGERING;
        if (ours && c->deadline <= now) {
            close_conn(c);
            s->full = false;
        } else if (c->state == READING && c->in.len == 0 &&
                   (quiet == nullptr || c->deadline < quiet->deadline)) {
            quiet = c;
        }
        c = next;
    }
    if (s->full && quiet != nullptr) {
        close_conn(quiet);
    }
    (void)pthread_mutex_unlock(&s->mu);
    if (s->paused) {
        s->paused = false;
        watch_listener(s, EPOLL_CTL_MOD);
    }
    s->full = false;
    s->next_look = now + http_times.look;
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

/* Sends the answer as far as possible, and hands the connection to the waiter. */
static void send_answer(conn_t *c, bool is_waiter) {
    server_t *s = c->server;
    bool failed = false;
    bool sent = send_rest(c, &failed);
    if (sent) {
        drop_answer(c);
    }
    (void)pthread_mutex_lock(&s->mu);
    if (failed || (sent && c->last && !c->lingers)) {
        close_conn(c);
    } else if (!sent) {
        arm(c, WRITING, http_times.step);
    } else if (c->last) {
        (void)shutdown(c->fd, SHUT_WR);
        arm(c, LINGERING, http_times.linger);
    } else if (c->in.len == 0) {
        arm(c, READING, http_times.idle);
    } else {
        c->state = ANSWERED;
        c->next_answered = s->answered;
        s->answered = c;
        if (!is_waiter) {
            wake(s);
        }
    }
    (void)pthread_mutex_unlock(&s->mu);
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
static void put_date(xo_strbuf_t *sb) {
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
    xo_strbuf_str(sb, text);
}

static bool has_header(http_text_t headers, const char *name) {
    size_t at = 0;
    http_text_t value = {0};
    return http_find(headers, name, strlen(name), &at, &value);
}

/* Writes the lines before the body to `out`. */
static void put_head(conn_t *c, int64_t status, http_text_t headers, size_t body_len) {
    static const char *const OURS[] = {"Content-Length", "Transfer-Encoding", "Connection"};
    xo_strbuf_t *sb = &c->out;
    bool may_have_body = status != 204 && status != 304;
    xo_strbuf_str(sb, "HTTP/1.1 ");
    xo_strbuf_i64(sb, status);
    xo_strbuf_str(sb, " ");
    xo_strbuf_str(sb, reason_of(status));
    xo_strbuf_str(sb, "\r\n");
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
            xo_strbuf_bytes(sb, line, (int64_t)len);
            xo_strbuf_str(sb, "\r\n");
        }
        at += len + 1;
    }
    if (body_len > 0 && may_have_body && !has_header(headers, "Content-Type")) {
        xo_strbuf_str(sb, "Content-Type: text/plain; charset=utf-8\r\n");
    }
    if (may_have_body) {
        xo_strbuf_str(sb, "Content-Length: ");
        xo_strbuf_ui64(sb, body_len);
        xo_strbuf_str(sb, "\r\n");
    }
    if (!has_header(headers, "Date")) {
        put_date(sb);
    }
    if (c->last || c->old) {
        xo_strbuf_str(sb, c->last ? "Connection: close\r\n" : "Connection: keep-alive\r\n");
    }
    xo_strbuf_str(sb, "\r\n");
}

/* Answers a request that no program gets to see, and closes. */
static void refuse(conn_t *c, int64_t status, const char *why) {
    char text[160];
    int n = snprintf(text, sizeof text, "%s\n", why);
    c->last = true;
    put_head(c, status, (http_text_t){0}, (size_t)n);
    xo_strbuf_bytes(&c->out, text, n);
    /* It may still be sending. Without reading that, the system would tell it that the
     * connection broke, and it would not look at the answer. */
    c->lingers = true;
    send_answer(c, true);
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

    xo_strbuf_t *sb = &c->head;
    xo_strbuf_bytes(sb, line.ptr, (int64_t)method);
    c->method_end = sb->len;
    c->silent = method == 4 && memcmp(line.ptr, "HEAD", 4) == 0;
    if (star || path == 0) {
        xo_strbuf_str(sb, star ? "*" : "/");
    } else if (memchr(target.ptr, '%', path) == nullptr &&
               memmem(target.ptr, path, "/.", 2) == nullptr) {
        xo_strbuf_bytes(sb, target.ptr, (int64_t)path);
    } else {
        /* A program that makes the name of a file of it must not leave its directory. */
        xo_strbuf_t plain;
        xo_strbuf_init(&plain);
        bool ok = http_unescape(&plain, (http_text_t){target.ptr, path}, false) &&
                  memchr(plain.data, '\0', plain.len) == nullptr;
        if (ok) {
            http_put_path(sb, (http_text_t){plain.data, plain.len});
        }
        xo_strbuf_destroy(&plain);
        if (!ok) {
            return 400;
        }
    }
    c->path_end = sb->len;
    if (question != nullptr) {
        xo_strbuf_bytes(sb, question, (int64_t)(target.len - path));
    } else {
        xo_strbuf_str(sb, "?");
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

static void finish_asked(server_t *s, size_t held) {
    atomic_fetch_sub(&s->held, held);
    (void)pthread_mutex_lock(&s->mu);
    s->running--;
    if (s->wants_room) {
        s->wants_room = false;
        wake(s);
    }
    (void)pthread_mutex_unlock(&s->mu);
}

static void drop_asked(void *payload) {
    asked_t *a = payload;
    if (a->conn != nullptr) {
        /* Its task did not come to an end. */
        lock_and_close(a->conn);
    }
    if (a->server != nullptr) {
        finish_asked(a->server, a->held);
        xo_rc_release(a->server);
    }
}

/* Makes the string of a request that is complete, and puts it behind those that wait. */
static void add_ready(conn_t *c, const char *buf) {
    server_t *s = c->server;
    size_t body = c->body_end - c->head_end;
    size_t len = body + c->head.len;
    asked_t *a = xo_rc_alloc(sizeof *a + len, alignof(asked_t), drop_asked);
    *a = (asked_t){.conn = c, .held = len};
    a->ends[PART_BODY] = body;
    a->ends[PART_METHOD] = body + c->method_end;
    a->ends[PART_PATH] = body + c->path_end;
    a->ends[PART_QUERY] = body + c->query_end;
    a->ends[PART_HEADERS] = len;
    if (body > 0) {
        memcpy(a->text, buf + c->head_end, body);
    }
    memcpy(a->text + body, c->head.data, c->head.len);
    atomic_fetch_add(&s->held, len);
    c->state = ASKED;
    if (s->last_ready != nullptr) {
        s->last_ready->next = a;
    } else {
        s->ready = a;
    }
    s->last_ready = a;
}

/* Keeps buf[from..len) in `in`, which `buf` may be the memory of. */
static void keep(conn_t *c, char *buf, size_t from, size_t len) {
    size_t before = c->in.cap;
    if (from == len) {
        /* Most connections are quiet most of the time, and then have no memory for this. */
        xo_strbuf_destroy(&c->in);
        xo_strbuf_init(&c->in);
    } else if (buf == c->in.data) {
        memmove(buf, buf + from, len - from);
        c->in.len = len - from;
    } else {
        c->in.len = 0;
        xo_strbuf_bytes(&c->in, buf + from, (int64_t)(len - from));
    }
    atomic_fetch_add(&c->server->held, c->in.cap - before);
}

/* How many line ends are at the start: some clients send one too many after a body. */
static size_t blank_start(const char *buf, size_t len) {
    size_t n = 0;
    while (n < len && (buf[n] == '\r' || buf[n] == '\n')) {
        n++;
    }
    return n;
}

/* Reads on in `buf`, which is `in` or came at the start of a request. Returns whether the
 * connection still wants to read. */
static bool take_in(conn_t *c, char *buf, size_t len) {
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
        c->deadline = xo_time_ns() + http_times.head;
    }
    size_t end = 0;
    progress_t progress = read_on(c, buf, &len, &end);
    if (progress == NEEDS_MORE) {
        if (buf == c->in.data) {
            c->in.len = len;
        } else {
            keep(c, buf, 0, len);
        }
        c->deadline = c->head_end > 0 ? xo_time_ns() + http_times.step : c->deadline;
        return true;
    }
    if (progress == COMPLETE) {
        add_ready(c, buf);
        keep(c, buf, end, len);
        forget_request(c);
    }
    return false;
}

static void wait_for_more(conn_t *c) {
    server_t *s = c->server;
    int64_t left = c->deadline - xo_time_ns();
    (void)pthread_mutex_lock(&s->mu);
    arm(c, READING, left > 0 ? left : 0);
    (void)pthread_mutex_unlock(&s->mu);
}

static void read_conn(conn_t *c) {
    server_t *s = c->server;
    for (int i = 0; i < READS_AT_ONCE; i++) {
        /* What fits is read next to the rest, and a request that comes at once never gets
         * there. */
        bool first = c->in.len == 0;
        size_t before = c->in.cap;
        size_t more = c->in.len > READ_SIZE ? c->in.len : READ_SIZE;
        char *to = first ? s->scratch : xo_strbuf_room(&c->in, more);
        atomic_fetch_add(&s->held, c->in.cap - before);
        size_t cap = first ? READ_SIZE : c->in.cap - c->in.len;
        ssize_t n = recv(c->fd, to, cap, 0);
        if (n < 0 && (errno == EAGAIN || errno == EINTR)) {
            break;
        }
        if (n <= 0) {
            lock_and_close(c);
            return;
        }
        if (atomic_load(&s->held) > MAX_HELD) {
            refuse(c, 503, "too much is arriving at once");
            return;
        }
        c->in.len += first ? 0 : (size_t)n;
        if (!take_in(c, first ? to : c->in.data, first ? (size_t)n : c->in.len)) {
            return;
        }
        if ((size_t)n < cap) {
            break;
        }
    }
    wait_for_more(c);
}

/* Throws away what a client still sends to a connection that is over. */
static void read_linger(conn_t *c) {
    server_t *s = c->server;
    ssize_t n = 1;
    for (int i = 0; i < READS_AT_ONCE && n > 0; i++) {
        n = recv(c->fd, s->scratch, READ_SIZE, 0);
    }
    int64_t left = c->deadline - xo_time_ns();
    if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR) || left <= 0) {
        lock_and_close(c);
        return;
    }
    (void)pthread_mutex_lock(&s->mu);
    arm(c, LINGERING, left);
    (void)pthread_mutex_unlock(&s->mu);
}

/* --- The waiter --- */

static void handle_event(server_t *s, void *what) {
    if (what == &s->listen_fd) {
        accept_all(s);
    } else if (what == &s->wake_fd) {
        eventfd_t n = 0;
        (void)eventfd_read(s->wake_fd, &n);
    } else if (what != nullptr) {
        conn_t *c = what;
        if (c->state == READING) {
            read_conn(c);
        } else if (c->state == WRITING) {
            send_answer(c, true);
        } else {
            read_linger(c);
        }
    }
}

/* Goes on with connections that had sent more than one request. */
static void handle_answered(server_t *s) {
    (void)pthread_mutex_lock(&s->mu);
    conn_t *c = s->answered;
    s->answered = nullptr;
    (void)pthread_mutex_unlock(&s->mu);
    while (c != nullptr) {
        conn_t *next = c->next_answered;
        if (take_in(c, c->in.data, c->in.len)) {
            wait_for_more(c);
        }
        c = next;
    }
}

/* Takes the oldest request that is ready, if there may be one more. */
static asked_t *take_ready(server_t *s) {
    asked_t *a = s->ready;
    if (a == nullptr) {
        return nullptr;
    }
    (void)pthread_mutex_lock(&s->mu);
    bool room = s->running < MAX_RUNNING;
    s->running += room ? 1 : 0;
    s->wants_room = !room;
    (void)pthread_mutex_unlock(&s->mu);
    if (!room) {
        return nullptr;
    }
    s->ready = a->next;
    if (s->ready == nullptr) {
        s->last_ready = nullptr;
    }
    xo_rc_retain(s);
    a->server = s;
    return a;
}

uint8_t xo_http_next(const char *server, int64_t len, xo_str_t *out) {
    (void)len;
    server_t *s = server_of(server);
    for (;;) {
        if (xo_rt_stop_requested()) {
            return net_fail_errno("http.serve", 10, ECANCELED, 0, out);
        }
        asked_t *a = take_ready(s);
        if (a != nullptr) {
            *out = (xo_str_t){.ptr = a->text, .len = (int64_t)a->ends[PARTS - 1], .owner = a};
            return 1;
        }
        handle_answered(s);
        if (s->event < s->nevents) {
            handle_event(s, s->events[s->event++].data.ptr);
            continue;
        }
        if (xo_time_ns() >= s->next_look) {
            look_for_late(s);
        }
        (void)pthread_mutex_lock(&s->mu);
        bool alone = s->conns == nullptr;
        (void)pthread_mutex_unlock(&s->mu);
        s->event = 0;
        s->nevents = epoll_wait(s->epoll_fd, s->events, EVENTS,
                                alone ? -1 : (int)(http_times.look / 1000000));
    }
}

/* --- Starting --- */

static void drop_server(void *payload) {
    server_t *s = payload;
    for (asked_t *a = s->ready; a != nullptr;) {
        asked_t *next = a->next;
        xo_rc_release(a);
        a = next;
    }
    while (s->conns != nullptr) {
        close_conn(s->conns);
    }
    (void)close(s->listen_fd);
    (void)close(s->epoll_fd);
    (void)close(s->wake_fd);
    xo_heap_free(s->scratch, READ_SIZE);
    (void)pthread_mutex_destroy(&s->mu);
}

static void watch(server_t *s, int fd, void *what) {
    struct epoll_event e = {.events = EPOLLIN, .data.ptr = what};
    if (fd >= 0) {
        (void)epoll_ctl(s->epoll_fd, EPOLL_CTL_ADD, fd, &e);
    }
}

/* Gives a string that is the server, whose text is where it listens. */
uint8_t xo_http_listen(const char *address, int64_t len, xo_str_t *out) {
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
    xo_strbuf_t sb;
    xo_strbuf_init(&sb);
    net_put_address(&sb, fd);
    server_t *s = xo_rc_alloc(sizeof *s + sb.len, alignof(server_t), drop_server);
    memset(s, 0, sizeof *s);
    memcpy(s->text, sb.data, sb.len);
    s->listen_fd = fd;
    s->epoll_fd = epoll_create1(EPOLL_CLOEXEC);
    s->wake_fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    s->scratch = xo_heap_alloc(READ_SIZE);
    if (s->epoll_fd < 0 || s->wake_fd < 0 || s->scratch == nullptr ||
        pthread_mutex_init(&s->mu, nullptr) != 0) {
        xo_rt_fatal("cannot start a server");
    }
    watch_listener(s, EPOLL_CTL_ADD);
    watch(s, s->wake_fd, &s->wake_fd);
    watch(s, xo_rt_stop_fd(), nullptr);
    *out = (xo_str_t){.ptr = s->text, .len = (int64_t)sb.len, .owner = s};
    xo_strbuf_destroy(&sb);
    return 1;
}

/* --- What a task does with a request --- */

/* Where part `i` of a request ends. */
int64_t xo_http_part_end(const char *asked, int64_t len, int64_t i) {
    (void)len;
    return i < 0 || i >= PARTS ? 0 : (int64_t)asked_of(asked)->ends[i];
}

/* The value of `name` in "?name=value&other=value", or an error when it is not there. */
uint8_t xo_http_query(const char *query, int64_t len, const char *name, int64_t name_len,
                      xo_str_t *out) {
    http_text_t want = http_text(name, name_len);
    http_text_t left = http_text(query, len);
    xo_strbuf_t sb;
    xo_strbuf_init(&sb);
    uint8_t found = 0;
    *out = (xo_str_t){0};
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
            *out = xo_rc_str(sb.data, sb.len);
            found = 1;
        }
    }
    xo_strbuf_destroy(&sb);
    return found;
}

void xo_http_answer(const char *asked, int64_t len, void *owner, int64_t status,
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
            xo_strbuf_bytes(&c->out, text.ptr, (int64_t)text.len);
        } else {
            xo_rc_retain(body_owner);
            c->body_owner = body_owner;
            c->body = text;
        }
    }
    send_answer(c, false);
}
