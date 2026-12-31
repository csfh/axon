/*
 * runtime/http/client.c - Making requests: the C side of `runtime.http_*`.
 *
 * A reply is one string: the body, the headers in the form of http.h, and in the last 24
 * bytes the status and how long the body is. std/http.axon cuts it up, without copying. The
 * body comes first because a string cannot be cut in the middle of a character, and nobody
 * knows what a body starts with.
 *
 * A connection is kept after a reply, for the next request to that server, unless a request
 * has the header "Connection: close".
 */

#define _GNU_SOURCE

#include "http/http.h"

#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "net/net.h"

static constexpr size_t MAX_HEAD = 256 * 1024;
static constexpr size_t READ_SIZE = 16 * 1024; /* at least, of one read */
static constexpr size_t FIRST_BODY = 1024 * 1024; /* at most, before any of it has come */
static constexpr size_t JOINED_BODY = 16 * 1024; /* goes out together with the headers */
static constexpr size_t TAIL = 24;               /* "200 " and 20 digits */
static constexpr int MAX_REDIRECTS = 10;

/* --- Connections that are kept --- */

static constexpr size_t MAX_IDLE = 32;
static constexpr int64_t KEEP = 60 * NET_SECOND;
/* A server may hang up at any time. When it does so while a request is on its way, nobody
 * knows whether that was carried out. One that must not be sent twice therefore only gets a
 * connection on which something happened just now. */
static constexpr int64_t KEEP_FOR_ONCE = 2 * NET_SECOND;

typedef struct {
    http_line_t line;
    int64_t quiet_since;
    char server[]; /* as key_of() has it */
} conn_t;

static pthread_mutex_t idle_mu = PTHREAD_MUTEX_INITIALIZER;
static conn_t *idle[MAX_IDLE]; /* the longest quiet one first */
static size_t nidle;

static void drop_conn(conn_t *c) {
    if (c != nullptr) {
        http_line_close(&c->line);
        free(c);
    }
}

static conn_t *new_conn(const char *server) {
    size_t size = strlen(server) + 1;
    conn_t *c = malloc(sizeof *c + size);
    if (c == nullptr) {
        axon_rt_fatal("out of memory");
    }
    *c = (conn_t){.line = {.fd = -1}};
    memcpy(c->server, server, size);
    return c;
}

/* Whether the other side has neither hung up nor said something nobody asked for. */
static bool is_quiet(conn_t *c) {
    char byte = 0;
    size_t n = 0;
    short events = 0;
    return http_line_read(&c->line, &byte, 1, &n, &events) == EAGAIN;
}

static conn_t *take_idle(const char *server, int64_t keep) {
    for (;;) {
        conn_t *c = nullptr;
        conn_t *old = nullptr;
        int64_t now = axon_time_ns();
        (void)pthread_mutex_lock(&idle_mu);
        if (nidle > 0 && now - idle[0]->quiet_since > KEEP) {
            old = idle[0];
            memmove(&idle[0], &idle[1], --nidle * sizeof idle[0]);
        }
        for (size_t i = nidle; i-- > 0 && old == nullptr && c == nullptr;) {
            if (now - idle[i]->quiet_since <= keep && strcmp(idle[i]->server, server) == 0) {
                c = idle[i];
                memmove(&idle[i], &idle[i + 1], (--nidle - i) * sizeof idle[0]);
            }
        }
        (void)pthread_mutex_unlock(&idle_mu);
        if (old == nullptr && (c == nullptr || is_quiet(c))) {
            return c;
        }
        drop_conn(old);
        drop_conn(c);
    }
}

static void keep_idle(conn_t *c) {
    conn_t *old = nullptr;
    c->quiet_since = axon_time_ns();
    (void)pthread_mutex_lock(&idle_mu);
    if (nidle == MAX_IDLE) {
        old = idle[0];
        memmove(&idle[0], &idle[1], --nidle * sizeof idle[0]);
    }
    idle[nidle++] = c;
    (void)pthread_mutex_unlock(&idle_mu);
    drop_conn(old);
}

/* --- One request and its reply --- */

/* What went wrong is an errno, or -1 and a text, which starts with `what`. */
typedef struct {
    int err;
    const char *what;
    const char *why;
} problem_t;

static int says(problem_t *p, const char *what, const char *why) {
    *p = (problem_t){.err = -1, .what = what, .why = why};
    return -1;
}

typedef struct {
    http_text_t method;
    http_text_t headers;
    http_text_t body;
    int64_t deadline;
    conn_t *conn;
    axon_strbuf_t in; /* what has arrived and is not in `text` */
    size_t from;    /* in.data[from..] was not read yet */
    bool ended;     /* nothing more will arrive */
    bool started;   /* something of the reply has arrived */
    char *text;     /* the reply, a counted string */
    size_t len;
    size_t cap;
    axon_strbuf_t reply_headers;
    int status;
    problem_t problem;
} exchange_t;

static bool is_method(const exchange_t *x, const char *name) {
    return http_same(x->method, name, strlen(name));
}

/* Whether sending it twice does what sending it once does. */
static bool is_repeatable(const exchange_t *x) {
    return is_method(x, "GET") || is_method(x, "HEAD") || is_method(x, "PUT") ||
           is_method(x, "DELETE") || is_method(x, "OPTIONS");
}

static char *body_room(exchange_t *x, size_t extra) {
    if (extra > SIZE_MAX / 4 - x->len) {
        axon_rt_fatal("out of memory");
    }
    if (x->text == nullptr) {
        x->cap = extra;
        x->text = axon_rc_alloc(x->cap, 1, nullptr);
    } else if (extra > x->cap - x->len) {
        x->cap = x->len + extra;
        x->text = axon_rc_resize(x->text, x->cap);
    }
    return x->text + x->len;
}

static int line_problem(exchange_t *x, int err) {
    if (err == HTTP_BAD_CERTIFICATE) {
        return says(&x->problem, "its certificate is not valid: ", x->conn->line.why);
    }
    if (err == -1) {
        return says(&x->problem, "", x->conn->line.why);
    }
    x->problem = (problem_t){.err = err};
    return -1;
}

/* Reads up to `cap` bytes to `buf`, waiting for the first. Without any, `ended` is set. */
static int receive(exchange_t *x, char *buf, size_t cap, size_t *n) {
    int err = EAGAIN;
    *n = 0;
    while (err == EAGAIN && !x->ended) {
        short events = 0;
        err = http_line_read(&x->conn->line, buf, cap, n, &events);
        if (err == EAGAIN) {
            int waited = net_wait_one(x->conn->line.fd, events, x->deadline);
            err = waited != 0 ? waited : EAGAIN;
        } else if (err == 0 && *n == 0) {
            x->ended = true;
        }
    }
    x->started = x->started || *n > 0;
    return x->ended || err == 0 ? 0 : err;
}

/*
 * Sends all of it. A server may answer, or hang up, before it has read everything, and one
 * that cannot get rid of its answer may stop reading. So what arrives meanwhile is taken in.
 */
static int send_all(exchange_t *x, const char *ptr, size_t len) {
    http_line_t *line = &x->conn->line;
    while (len > 0) {
        size_t n = 0;
        short events = 0;
        int err = http_line_send(line, ptr, len, &n, &events);
        ptr += n;
        len -= n;
        if (err == 0) {
            continue;
        }
        if (err != EAGAIN) {
            return err;
        }
        short read_events = 0;
        err = http_line_read(line, axon_strbuf_room(&x->in, READ_SIZE), READ_SIZE, &n,
                             &read_events);
        x->in.len += n;
        x->started = x->started || n > 0;
        if (err == 0 && n == 0) {
            x->ended = true;
            return EPIPE;
        }
        if (err == EAGAIN) {
            err = net_wait_one(line->fd, (short)(events | read_events), x->deadline);
        }
        if (err != 0) {
            return err;
        }
    }
    return 0;
}

static int send_request(exchange_t *x, const http_url_t *url) {
    axon_strbuf_t sb;
    axon_strbuf_init(&sb);
    char *method = axon_strbuf_room(&sb, x->method.len);
    for (size_t i = 0; i < x->method.len; i++) {
        char c = x->method.ptr[i];
        method[i] = c >= 'a' && c <= 'z' ? (char)(c - ('a' - 'A')) : c;
    }
    sb.len = x->method.len;
    axon_strbuf_str(&sb, " ");
    axon_strbuf_str(&sb, url->target);
    axon_strbuf_str(&sb, " HTTP/1.1\r\n");
    size_t at = 0;
    http_text_t value = {0};
    if (!http_find(x->headers, "Host", 4, &at, &value)) {
        axon_strbuf_str(&sb, "Host: ");
        axon_strbuf_str(&sb, url->authority);
        axon_strbuf_str(&sb, "\r\n");
    }
    at = 0;
    if (!http_find(x->headers, "User-Agent", 10, &at, &value)) {
        axon_strbuf_str(&sb, "User-Agent: axon\r\n");
    }
    at = 0;
    if (!http_find(x->headers, "Accept", 6, &at, &value)) {
        axon_strbuf_str(&sb, "Accept: */*\r\n");
    }
    for (at = 0; at < x->headers.len;) {
        const char *line = x->headers.ptr + at;
        const char *nl = memchr(line, '\n', x->headers.len - at);
        size_t len = nl != nullptr ? (size_t)(nl - line) : x->headers.len - at;
        axon_strbuf_bytes(&sb, line, (int64_t)len);
        axon_strbuf_str(&sb, "\r\n");
        at += len + 1;
    }
    if (x->body.len > 0 || is_method(x, "POST") || is_method(x, "PUT") || is_method(x, "PATCH")) {
        axon_strbuf_str(&sb, "Content-Length: ");
        axon_strbuf_ui64(&sb, x->body.len);
        axon_strbuf_str(&sb, "\r\n");
    }
    axon_strbuf_str(&sb, "\r\n");
    bool joined = x->body.len <= JOINED_BODY;
    if (joined) {
        axon_strbuf_bytes(&sb, x->body.ptr, (int64_t)x->body.len);
    }
    int err = send_all(x, sb.data, sb.len);
    axon_strbuf_destroy(&sb);
    return err != 0 || joined ? err : send_all(x, x->body.ptr, x->body.len);
}

/* Reads "HTTP/1.1 200 OK". Returns the status, or 0. */
static int parse_status(http_text_t line, bool *old) {
    if (line.len < 12 || memcmp(line.ptr, "HTTP/1.", 7) != 0 || line.ptr[8] != ' ') {
        return 0;
    }
    int status = 0;
    for (size_t i = 9; i < 12; i++) {
        if (line.ptr[i] < '0' || line.ptr[i] > '9') {
            return 0;
        }
        status = status * 10 + (line.ptr[i] - '0');
    }
    *old = line.ptr[7] == '0';
    return status >= 100 && memchr(" \r\n", line.ptr[12], 3) != nullptr ? status : 0;
}

/* Reads the lines before the body. */
static int read_head(exchange_t *x, bool *old) {
    static const char CANNOT[] = "cannot read its reply: ";
    static const char NO_HTTP[] = "it does not speak HTTP";
    size_t seen = 0;
    size_t len = 0;
    for (;;) {
        http_text_t in = {x->in.data + x->from, x->in.len - x->from};
        if (in.len >= 5 && memcmp(in.ptr, "HTTP/", 5) != 0) {
            return says(&x->problem, CANNOT, NO_HTTP);
        }
        len = in.len > 0 ? http_head_end(in, &seen) : 0;
        if (len > 0) {
            break;
        }
        if (in.len > MAX_HEAD) {
            return says(&x->problem, CANNOT, "its headers are longer than 256 KB");
        }
        if (x->ended) {
            return says(&x->problem, "",
                        in.len > 0 ? "it hung up in the middle of its reply"
                                   : "it hung up without a reply");
        }
        size_t n = 0;
        int err = receive(x, axon_strbuf_room(&x->in, READ_SIZE), READ_SIZE, &n);
        x->in.len += n;
        if (err != 0) {
            return line_problem(x, err);
        }
    }
    http_text_t head = {x->in.data + x->from, len};
    x->from += len;
    x->status = parse_status(head, old);
    if (x->status == 0) {
        return says(&x->problem, CANNOT, NO_HTTP);
    }
    size_t line = (size_t)((const char *)memchr(head.ptr, '\n', len) - head.ptr) + 1;
    x->reply_headers.len = 0;
    const char *why =
        http_read_headers((http_text_t){head.ptr + line, len - line}, &x->reply_headers);
    return why == nullptr ? 0 : says(&x->problem, CANNOT, why);
}

static http_text_t reply_headers(const exchange_t *x) {
    return (http_text_t){x->reply_headers.data, x->reply_headers.len};
}

/* Reads the body to the end of `text`. Sets `clean` if nothing came after it. */
static int read_body(exchange_t *x, http_framing_t framing, uint64_t left, bool *clean) {
    http_chunks_t chunks = {0};
    *clean = false;
    while (framing != HTTP_LENGTH || left > 0) {
        size_t n = x->in.len - x->from;
        size_t cap = x->len > READ_SIZE * 4 ? x->len : READ_SIZE * 4;
        if (framing == HTTP_LENGTH) {
            /* All of it at once, unless it is so long that this may not be true. */
            cap = cap > FIRST_BODY ? cap : FIRST_BODY;
            cap = cap < left ? cap : (size_t)left;
        }
        if (n > 0) {
            n = framing == HTTP_LENGTH && n > left ? (size_t)left : n;
            memcpy(body_room(x, n > cap ? n : cap), x->in.data + x->from, n);
            x->from += n;
        } else {
            /* What there is room for, if that is not too little for a read. */
            size_t free_now = x->cap - x->len;
            if (framing == HTTP_LENGTH ? free_now == 0 : free_now < READ_SIZE) {
                (void)body_room(x, cap);
                free_now = x->cap - x->len;
            }
            free_now = framing == HTTP_LENGTH && free_now > left ? (size_t)left : free_now;
            int err = receive(x, x->text + x->len, free_now, &n);
            if (err != 0) {
                return line_problem(x, err);
            }
        }
        if (n == 0) {
            return framing == HTTP_NONE
                       ? 0
                       : says(&x->problem, "", "it hung up in the middle of its reply");
        }
        if (framing != HTTP_CHUNKED) {
            x->len += n;
            left -= framing == HTTP_LENGTH ? n : 0;
            continue;
        }
        size_t used = 0;
        size_t data = http_unchunk(&chunks, x->text + x->len, n, &used);
        if (data == SIZE_MAX) {
            return says(&x->problem, "cannot read its reply: ", "a chunk of it has no length");
        }
        x->len += data;
        if (chunks.state == CHUNK_DONE) {
            *clean = used == n && x->from == x->in.len;
            return 0;
        }
    }
    *clean = x->from == x->in.len;
    return 0;
}

/* Reads the reply. Sets `keep` if the connection can be used again. */
static int read_reply(exchange_t *x, bool *keep) {
    bool old = false;
    *keep = false;
    do {
        if (read_head(x, &old) != 0) {
            return -1;
        }
        if (x->status == 101) {
            return says(&x->problem, "", "it wants to speak something other than HTTP");
        }
        /* Below 200 it only says that it is still there. */
    } while (x->status < 200);
    http_text_t headers = reply_headers(x);
    http_framing_t framing = HTTP_NONE;
    uint64_t length = 0;
    bool clean = true;
    if (!is_method(x, "HEAD") && x->status != 204 && x->status != 304) {
        const char *why = http_framing(headers, false, &framing, &length);
        if (why != nullptr) {
            return says(&x->problem, "cannot read its reply: ", why);
        }
        if (read_body(x, framing, length, &clean) != 0) {
            return -1;
        }
    }
    *keep = clean && x->from == x->in.len && !x->ended &&
            !http_has_word(x->headers, "Connection", "close") &&
            (old ? http_has_word(headers, "Connection", "keep-alive")
                 : !http_has_word(headers, "Connection", "close"));
    return 0;
}

static int connect_to(exchange_t *x, const http_url_t *url, const char *server) {
    struct addrinfo *list = nullptr;
    const char *why = nullptr;
    int err = net_look_up(url->host, url->port, x->deadline, &list, &why);
    if (why != nullptr) {
        return says(&x->problem, "", why);
    }
    x->conn = new_conn(server);
    if (err == 0) {
        err = net_connect_any(list, x->deadline, &x->conn->line.fd);
        freeaddrinfo(list);
    }
    if (err == 0) {
        net_tune(x->conn->line.fd);
        err = url->tls ? http_line_encrypt(&x->conn->line, url->host, x->deadline) : 0;
    }
    return err == 0 ? 0 : line_problem(x, err);
}

/* Asks `url`, on a connection that was kept if there is one. */
static int exchange(exchange_t *x, const http_url_t *url) {
    char server[300];
    (void)snprintf(server, sizeof server, "%s %s %s", url->tls ? "https" : "http", url->host,
                   url->port);
    /* What one task connected has to exist in the others too. */
    bool may_keep = axon_task_share_files();
    if (may_keep) {
        x->conn = take_idle(server, is_repeatable(x) ? KEEP : KEEP_FOR_ONCE);
    }
    for (;;) {
        bool kept = x->conn != nullptr;
        bool keep = false;
        if (!kept && connect_to(x, url, server) != 0) {
            return -1;
        }
        int sent = send_request(x, url);
        int err = 0;
        if (sent == 0 || sent == EPIPE || sent == ECONNRESET) {
            /* Also when it hung up: often it has said why. */
            err = read_reply(x, &keep);
        }
        if (sent != 0 && (err != 0 || x->status == 0)) {
            err = line_problem(x, sent);
        }
        if (err == 0 && keep && sent == 0 && may_keep) {
            keep_idle(x->conn);
            x->conn = nullptr;
            return 0;
        }
        bool gone = x->ended || x->problem.err == EPIPE || x->problem.err == ECONNRESET;
        bool again = err != 0 && kept && gone && !x->started && is_repeatable(x);
        drop_conn(x->conn);
        x->conn = nullptr;
        if (!again) {
            return err;
        }
        x->ended = false;
        x->problem = (problem_t){0};
    }
}

/* --- Requests of a program --- */

static bool same_server(const http_url_t *a, const http_url_t *b) {
    return a->tls == b->tls && strcmp(a->host, b->host) == 0 && strcmp(a->port, b->port) == 0;
}

/* Copies the headers without those that only the server they were meant for may see. */
static void keep_public(http_text_t headers, axon_strbuf_t *out) {
    static const char *const PRIVATE[] = {"Authorization", "Cookie", "Proxy-Authorization",
                                          "Host"};
    axon_strbuf_t kept;
    axon_strbuf_init(&kept);
    size_t at = 0;
    while (at < headers.len) {
        const char *line = headers.ptr + at;
        const char *nl = memchr(line, '\n', headers.len - at);
        size_t len = nl != nullptr ? (size_t)(nl - line) + 1 : headers.len - at;
        bool is_private = false;
        for (size_t i = 0; i < sizeof PRIVATE / sizeof PRIVATE[0]; i++) {
            size_t from = 0;
            http_text_t value = {0};
            is_private = is_private || http_find((http_text_t){line, len}, PRIVATE[i],
                                                 strlen(PRIVATE[i]), &from, &value);
        }
        if (!is_private) {
            axon_strbuf_bytes(&kept, line, (int64_t)len);
        }
        at += len;
    }
    axon_strbuf_destroy(out);
    *out = kept;
}

/* Where the reply sends a reader on to, from malloc(), or null. */
static char *redirect_of(const exchange_t *x, const http_url_t *from) {
    bool moved = x->status == 301 || x->status == 302 || x->status == 303 || x->status == 307 ||
                 x->status == 308;
    size_t at = 0;
    http_text_t to = {0};
    if (!moved || !(is_method(x, "GET") || is_method(x, "HEAD")) ||
        !http_find(reply_headers(x), "Location", 8, &at, &to)) {
        return nullptr;
    }
    return http_follow(from, to);
}

/* Lets go of everything but the reply. */
static void end_exchange(exchange_t *x) {
    drop_conn(x->conn);
    axon_strbuf_destroy(&x->in);
    axon_strbuf_destroy(&x->reply_headers);
    x->conn = nullptr;
}

static void finish_reply(exchange_t *x, axon_str_t *out) {
    size_t body = x->len;
    size_t size = body + x->reply_headers.len + TAIL;
    char *end = body_room(x, x->reply_headers.len + TAIL + 1);
    if (x->reply_headers.len > 0) {
        memcpy(end, x->reply_headers.data, x->reply_headers.len);
    }
    (void)snprintf(end + x->reply_headers.len, TAIL + 1, "%03d %020zu", x->status, body);
    if (x->cap - size > size / 8) {
        x->text = axon_rc_resize(x->text, size);
    }
    *out = (axon_str_t){.ptr = x->text, .len = (int64_t)size, .owner = x->text};
}

static uint8_t fail_problem(const char *url, size_t len, problem_t p, int64_t timeout,
                            axon_str_t *out) {
    if (p.err != -1) {
        return net_fail_errno(url, len, p.err, timeout, out);
    }
    char why[256];
    (void)snprintf(why, sizeof why, "%s%s", p.what, p.why);
    return net_fail(url, len, why, out);
}

uint8_t axon_http_send(const char *method, int64_t method_len, const char *url, int64_t url_len,
                       const char *headers, int64_t headers_len, const char *body,
                       int64_t body_len, int64_t timeout, axon_str_t *out) {
    http_text_t verb = http_text(method, method_len);
    if (!http_is_token(verb) || http_same(verb, "CONNECT", 7)) {
        return net_fail(method, verb.len, "this is no method: it is a word such as GET", out);
    }
    int64_t deadline = net_deadline(timeout);
    http_text_t here = http_text(url, url_len);
    char *owned = nullptr; /* the memory of `here` after a redirect */
    axon_strbuf_t kept;      /* the headers */
    axon_strbuf_init(&kept);
    axon_strbuf_bytes(&kept, headers, headers_len);
    http_url_t at = {0};
    problem_t problem = {0};
    const char *why = http_split_url(here, &at);
    if (why != nullptr) {
        problem = (problem_t){.err = -1, .what = "", .why = why};
    }
    for (int hops = 0; problem.err == 0; hops++) {
        exchange_t x = {
            .method = verb,
            .headers = {kept.data, kept.len},
            .body = http_text(body, body_len),
            .deadline = deadline,
        };
        axon_strbuf_init(&x.in);
        axon_strbuf_init(&x.reply_headers);
        int err = exchange(&x, &at);
        problem = x.problem;
        char *next = err == 0 ? redirect_of(&x, &at) : nullptr;
        if (err == 0 && next == nullptr) {
            finish_reply(&x, out);
            end_exchange(&x);
            break;
        }
        end_exchange(&x);
        axon_rc_release(x.text);
        if (next == nullptr) {
            break;
        }
        http_url_t to = {0};
        why = hops == MAX_REDIRECTS ? "it was redirected more than 10 times"
                                    : http_split_url(http_text(next, (int64_t)strlen(next)), &to);
        if (why != nullptr) {
            problem = (problem_t){.err = -1, .what = "a redirect led here: ", .why = why};
            problem.what = hops == MAX_REDIRECTS ? "" : problem.what;
        } else if (!same_server(&at, &to)) {
            keep_public((http_text_t){kept.data, kept.len}, &kept);
        }
        http_free_url(&at);
        free(owned);
        at = to;
        owned = next;
        here = http_text(next, (int64_t)strlen(next));
    }
    http_free_url(&at);
    axon_strbuf_destroy(&kept);
    uint8_t ok = 1;
    if (problem.err != 0) {
        /* A program that has to stop leaves inside of this, and then nothing may be left. */
        char *about = owned != nullptr && problem.err != ECANCELED ? owned : nullptr;
        if (about == nullptr) {
            free(owned);
            owned = nullptr;
            here = http_text(url, url_len);
        }
        ok = fail_problem(here.ptr, here.len, problem, timeout, out);
    }
    free(owned);
    return ok;
}

/* --- Parts of requests and replies --- */

uint8_t axon_http_add_header(const char *headers, int64_t len, const char *name, int64_t name_len,
                             const char *value, int64_t value_len, axon_str_t *out) {
    static const char *const OURS[] = {"Content-Length", "Transfer-Encoding"};
    http_text_t n = http_text(name, name_len);
    http_text_t v = http_text(value, value_len);
    if (!http_is_token(n)) {
        return net_fail(name, n.len, "this is no name for a header", out);
    }
    for (size_t i = 0; i < sizeof OURS / sizeof OURS[0]; i++) {
        if (http_same(n, OURS[i], strlen(OURS[i]))) {
            return net_fail(name, n.len, "this header is set by std/http", out);
        }
    }
    if (!http_is_value(v)) {
        return net_fail(name, n.len, "a header cannot have line breaks in it", out);
    }
    axon_strbuf_t sb;
    axon_strbuf_init(&sb);
    axon_strbuf_bytes(&sb, headers, len);
    axon_strbuf_bytes(&sb, name, name_len);
    axon_strbuf_str(&sb, ": ");
    axon_strbuf_bytes(&sb, value, value_len);
    axon_strbuf_str(&sb, "\n");
    *out = axon_rc_str(sb.data, sb.len);
    axon_strbuf_destroy(&sb);
    return 1;
}

uint8_t axon_http_add_query(const char *url, int64_t len, const char *name, int64_t name_len,
                            const char *value, int64_t value_len, axon_str_t *out) {
    size_t n = (size_t)len;
    const char *hash = n > 0 ? memchr(url, '#', n) : nullptr;
    n = hash != nullptr ? (size_t)(hash - url) : n;
    const char *query = n > 0 ? memchr(url, '?', n) : nullptr;
    bool fresh = n > 0 && (url[n - 1] == '?' || url[n - 1] == '&');
    axon_strbuf_t sb;
    axon_strbuf_init(&sb);
    axon_strbuf_bytes(&sb, url, (int64_t)n);
    axon_strbuf_str(&sb, query == nullptr ? "?" : fresh ? "" : "&");
    http_escape(&sb, http_text(name, name_len));
    axon_strbuf_str(&sb, "=");
    http_escape(&sb, http_text(value, value_len));
    *out = axon_rc_str(sb.data, sb.len);
    axon_strbuf_destroy(&sb);
    return 1;
}

/* All headers of that name, with ", " between their values. */
uint8_t axon_http_header(const char *headers, int64_t len, const char *name, int64_t name_len,
                         axon_str_t *out) {
    axon_strbuf_t sb;
    axon_strbuf_init(&sb);
    size_t at = 0;
    size_t found = 0;
    http_text_t value = {0};
    while (http_find(http_text(headers, len), name, (size_t)name_len, &at, &value)) {
        axon_strbuf_str(&sb, found++ > 0 ? ", " : "");
        axon_strbuf_bytes(&sb, value.ptr, (int64_t)value.len);
    }
    *out = found > 0 ? axon_rc_str(sb.data, sb.len) : (axon_str_t){0};
    axon_strbuf_destroy(&sb);
    return found > 0;
}

static int64_t number_at(const char *digits, size_t n) {
    int64_t val = 0;
    for (size_t i = 0; i < n; i++) {
        val = val * 10 + (digits[i] - '0');
    }
    return val;
}

int64_t axon_http_status(const char *reply, int64_t len) {
    return len < (int64_t)TAIL ? 0 : number_at(reply + len - TAIL, 3);
}

int64_t axon_http_body_end(const char *reply, int64_t len) {
    return len < (int64_t)TAIL ? 0 : number_at(reply + len - TAIL + 4, TAIL - 4);
}
