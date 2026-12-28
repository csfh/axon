/*
 * runtime/net/net.c - TCP connections and servers: the C side of `runtime.net_*`.
 *
 * A socket is a string whose owner is a socket_t, and whose text is its addresses. The
 * socket closes when the last reference to that string goes, or in xo_net_close().
 *
 * Several tasks may use a socket. One reads and one writes at a time, and the others wait for
 * them.
 *
 * Errors start with the address they are about, as those of runtime/xo_fs.c do with a path.
 */

#define _GNU_SOURCE

#include "net/net.h"

#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

static constexpr size_t MIN_BUFFER = 16 * 1024;
static constexpr size_t MAX_BUFFER = 256 * 1024; /* but for a long line */
static constexpr size_t MAX_LINE = 1024 * 1024;

/* Errors of our own, next to those of the system. */
static constexpr int ERR_CLOSED = -1;
static constexpr int ERR_LONG_LINE = -2;

typedef struct {
    pthread_mutex_t mu; /* over `fd`, `users`, and `closed` */
    int fd;
    int users;
    bool closed;
    pthread_mutex_t write_mu;
    pthread_mutex_t read_mu; /* over what follows, up to `end` */
    char *buf;
    size_t cap;
    size_t from; /* what has arrived and was not read yet is buf[from..end) */
    size_t end;
    _Atomic(int64_t) timeout; /* 0 for none */
    size_t len;               /* of `text` */
    size_t peer;              /* where the address starts that errors are about */
    char text[];
} socket_t;

static socket_t *socket_of(const char *text) {
    return (socket_t *)(uintptr_t)(text - offsetof(socket_t, text));
}

static uint8_t fail_socket(const socket_t *s, int err, int64_t timeout, xo_str_t *out) {
    const char *about = s->text + s->peer;
    size_t len = s->len - s->peer;
    if (err != ERR_CLOSED && err != ERR_LONG_LINE) {
        return net_fail_errno(about, len, err, timeout, out);
    }
    xo_rt_check_stop();
    return net_fail(about, len,
                    err == ERR_CLOSED ? "this was closed" : "a line of more than 1 MB", out);
}

/* --- Addresses --- */

typedef struct {
    char *text; /* from malloc(); the host is a part of it */
    const char *host;
    const char *port;
} address_t;

/* Takes "host:port" or "[::1]:port" apart. Returns null, or what is wrong with it. */
static const char *split_address(const char *ptr, int64_t len, address_t *out) {
    out->text = xo_c_string(ptr, len);
    if (out->text == nullptr || strchr(out->text, '/') != nullptr) {
        return "this is no address: write it as example.com:80";
    }
    char *host = out->text;
    char *colon = strrchr(host, ':');
    char *close = strchr(host, ']');
    if (colon == nullptr || (close != nullptr && close > colon)) {
        return "this has no port: write it as example.com:80";
    }
    if (host[0] == '[' && close != nullptr && close + 1 == colon) {
        host++;
        *close = '\0';
    } else if (memchr(host, ':', (size_t)(colon - host)) != nullptr) {
        return "an IPv6 address needs brackets: write it as [::1]:80";
    }
    *colon = '\0';
    const char *port = colon + 1;
    size_t digits = strspn(port, "0123456789");
    if (digits == 0 || digits > 5 || port[digits] != '\0' || strtol(port, nullptr, 10) > 65535) {
        return "a port is a number from 0 to 65535";
    }
    if (host[0] == '\0') {
        return "this has no host: write localhost for this computer, or 0.0.0.0 to let "
               "others connect too";
    }
    out->host = host;
    out->port = port;
    return nullptr;
}

/* Writes "127.0.0.1:80" or "[::1]:80". */
static void write_address(xo_strbuf_t *sb, const struct sockaddr_storage *at) {
    struct sockaddr_storage addr = *at;
    socklen_t len = sizeof(struct sockaddr_in6);
    if (addr.ss_family == AF_INET6) {
        struct sockaddr_in6 six;
        memcpy(&six, &addr, sizeof six);
        /* An IPv4 client of a server for both. */
        if (IN6_IS_ADDR_V4MAPPED(&six.sin6_addr)) {
            struct sockaddr_in four = {.sin_family = AF_INET, .sin_port = six.sin6_port};
            memcpy(&four.sin_addr, &six.sin6_addr.s6_addr[12], sizeof four.sin_addr);
            memcpy(&addr, &four, sizeof four);
        }
    }
    if (addr.ss_family == AF_INET) {
        len = sizeof(struct sockaddr_in);
    }
    char host[NI_MAXHOST];
    char port[NI_MAXSERV];
    if (getnameinfo((const struct sockaddr *)&addr, len, host, sizeof host, port, sizeof port,
                    NI_NUMERICHOST | NI_NUMERICSERV) != 0) {
        xo_strbuf_str(sb, "unknown");
        return;
    }
    bool six = addr.ss_family == AF_INET6;
    xo_strbuf_str(sb, six ? "[" : "");
    xo_strbuf_str(sb, host);
    xo_strbuf_str(sb, six ? "]:" : ":");
    xo_strbuf_str(sb, port);
}

/* --- Sockets as strings --- */

static void drop_socket(void *payload) {
    socket_t *s = payload;
    if (s->fd >= 0) {
        (void)close(s->fd);
    }
    xo_heap_free(s->buf, s->cap);
    (void)pthread_mutex_destroy(&s->mu);
    (void)pthread_mutex_destroy(&s->read_mu);
    (void)pthread_mutex_destroy(&s->write_mu);
}

static uint8_t make_socket(int fd, bool is_server, xo_str_t *out) {
    struct sockaddr_storage here = {0};
    struct sockaddr_storage there = {0};
    socklen_t here_len = sizeof here;
    socklen_t there_len = sizeof there;
    (void)getsockname(fd, (struct sockaddr *)&here, &here_len);
    xo_strbuf_t sb;
    xo_strbuf_init(&sb);
    write_address(&sb, &here);
    size_t peer = 0;
    if (!is_server) {
        (void)getpeername(fd, (struct sockaddr *)&there, &there_len);
        xo_strbuf_str(&sb, " -> ");
        peer = sb.len;
        write_address(&sb, &there);
        net_tune(fd);
    }
    socket_t *s = xo_rc_alloc(sizeof *s + sb.len, alignof(socket_t), drop_socket);
    *s = (socket_t){.fd = fd, .len = sb.len, .peer = peer};
    memcpy(s->text, sb.data, sb.len);
    xo_strbuf_destroy(&sb);
    if (pthread_mutex_init(&s->mu, nullptr) != 0 || pthread_mutex_init(&s->read_mu, nullptr) != 0 ||
        pthread_mutex_init(&s->write_mu, nullptr) != 0) {
        xo_rt_fatal("cannot make a lock for a connection");
    }
    *out = (xo_str_t){.ptr = s->text, .len = (int64_t)s->len, .owner = s};
    return 1;
}

/* Starts to use `s`, as the only one with `lock` if there is one. Returns 0 or an error. */
static int enter(socket_t *s, pthread_mutex_t *lock, int64_t deadline) {
    if (lock != nullptr && deadline == NET_NEVER) {
        (void)pthread_mutex_lock(lock);
    } else if (lock != nullptr) {
        struct timespec at = {.tv_sec = deadline / NET_SECOND, .tv_nsec = deadline % NET_SECOND};
        int err = pthread_mutex_clocklock(lock, CLOCK_MONOTONIC, &at);
        if (err != 0) {
            return err;
        }
    }
    (void)pthread_mutex_lock(&s->mu);
    bool closed = s->closed;
    s->users += closed ? 0 : 1;
    (void)pthread_mutex_unlock(&s->mu);
    if (closed && lock != nullptr) {
        (void)pthread_mutex_unlock(lock);
    }
    return closed ? ERR_CLOSED : 0;
}

/* Closes it if it has to be, once nobody uses it anymore: until then its number must not
 * become that of another file. */
static void close_unused(socket_t *s) {
    if (s->closed && s->users == 0 && s->fd >= 0) {
        (void)close(s->fd);
        s->fd = -1;
    }
}

/* Ends what enter() started. Returns `err`, or that `s` was closed meanwhile. */
static int leave(socket_t *s, pthread_mutex_t *lock, int err) {
    (void)pthread_mutex_lock(&s->mu);
    s->users--;
    bool closed = s->closed;
    close_unused(s);
    (void)pthread_mutex_unlock(&s->mu);
    if (lock != nullptr) {
        (void)pthread_mutex_unlock(lock);
    }
    return closed && err != 0 ? ERR_CLOSED : err;
}

/* A program that std/net came to while it runs, as `xo run --watch` allows, may have started
 * its tasks without a table of files for all of them. */
static const char LATE[] = "start the program again: it was not using std/net when it began";

void xo_net_share(void) {
    (void)xo_task_share_files();
}

/* --- Connecting --- */

uint8_t xo_net_connect(const char *address, int64_t len, int64_t timeout, xo_str_t *out) {
    address_t parts = {0};
    struct addrinfo *list = nullptr;
    int64_t deadline = net_deadline(timeout);
    int fd = -1;
    int err = 0;
    const char *why = xo_task_share_files() ? split_address(address, len, &parts) : LATE;
    if (why == nullptr) {
        err = net_look_up(parts.host, parts.port, deadline, &list, &why);
    }
    free(parts.text);
    if (why != nullptr) {
        return net_fail(address, (size_t)len, why, out);
    }
    if (err == 0) {
        err = net_connect_any(list, deadline, &fd);
        freeaddrinfo(list);
    }
    return err == 0 ? make_socket(fd, false, out)
                    : net_fail_errno(address, (size_t)len, err, timeout, out);
}

/* --- Servers --- */

static int listen_at(const struct addrinfo *at, int *out_fd) {
    int fd = socket(at->ai_family, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        return errno;
    }
    /* A server can start again while the system still remembers its last connections. */
    int on = 1;
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    if (bind(fd, at->ai_addr, at->ai_addrlen) != 0 || listen(fd, SOMAXCONN) != 0) {
        int err = errno;
        (void)close(fd);
        return err;
    }
    *out_fd = fd;
    return 0;
}

uint8_t xo_net_listen(const char *address, int64_t len, xo_str_t *out) {
    address_t parts = {0};
    struct addrinfo *list = nullptr;
    int fd = -1;
    int err = 0;
    const char *why = xo_task_share_files() ? split_address(address, len, &parts) : LATE;
    if (why == nullptr) {
        err = net_look_up(parts.host, parts.port, NET_NEVER, &list, &why);
    }
    free(parts.text);
    if (why != nullptr) {
        return net_fail(address, (size_t)len, why, out);
    }
    if (err == 0) {
        /* A name such as localhost has addresses of both kinds. Everybody tries IPv4. */
        const struct addrinfo *at = list;
        while (at != nullptr && at->ai_family != AF_INET) {
            at = at->ai_next;
        }
        err = listen_at(at != nullptr ? at : list, &fd);
        freeaddrinfo(list);
    }
    return err == 0 ? make_socket(fd, true, out)
                    : net_fail_errno(address, (size_t)len, err, 0, out);
}

uint8_t xo_net_accept(const char *socket, int64_t len, xo_str_t *out) {
    (void)len;
    socket_t *s = socket_of(socket);
    int fd = -1;
    int err = enter(s, nullptr, NET_NEVER);
    if (err != 0) {
        return fail_socket(s, err, 0, out);
    }
    while (fd < 0 && err == 0) {
        fd = accept4(s->fd, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
        err = fd < 0 ? errno : 0;
        if (err == EAGAIN) {
            err = net_wait_one(s->fd, POLLIN, NET_NEVER);
        } else if (err == EINTR || err == ECONNABORTED) {
            err = 0; /* the client left before it was its turn */
        }
    }
    err = leave(s, nullptr, err);
    return err == 0 ? make_socket(fd, false, out) : fail_socket(s, err, 0, out);
}

/* --- Reading and writing --- */

/* Makes room behind buf[from..end). */
static void make_room(socket_t *s) {
    if (s->from == s->end) {
        /* The last read filled all of it: more is coming than fits. */
        if (s->end == s->cap && s->cap < MAX_BUFFER) {
            size_t cap = s->cap == 0 ? MIN_BUFFER : s->cap * 4;
            xo_heap_free(s->buf, s->cap);
            s->buf = xo_heap_alloc(cap);
            s->cap = cap;
        }
        s->from = 0;
        s->end = 0;
    } else if (s->end == s->cap && s->from > 0) {
        memmove(s->buf, s->buf + s->from, s->end - s->from);
        s->end -= s->from;
        s->from = 0;
    } else if (s->end == s->cap) {
        s->buf = xo_heap_resize(s->buf, s->cap, s->cap * 2);
        s->cap *= 2;
    }
    if (s->buf == nullptr) {
        xo_rt_fatal("out of memory");
    }
}

static bool is_closed(socket_t *s) {
    (void)pthread_mutex_lock(&s->mu);
    bool closed = s->closed;
    (void)pthread_mutex_unlock(&s->mu);
    return closed;
}

/* Waits for more behind buf[from..end). Without any, the other side has finished. */
static int receive(socket_t *s, int64_t deadline) {
    make_room(s);
    for (;;) {
        ssize_t n = recv(s->fd, s->buf + s->end, s->cap - s->end, 0);
        if (n >= 0) {
            s->end += (size_t)n;
            return n == 0 && is_closed(s) ? ERR_CLOSED : 0;
        }
        int err = errno == EAGAIN ? net_wait_one(s->fd, POLLIN, deadline) : errno;
        if (err != 0 && err != EINTR) {
            return err;
        }
    }
}

/* What has arrived, or if nothing has yet, what comes first. */
static int read_some(socket_t *s, int64_t deadline, xo_str_t *out) {
    int err = s->from == s->end ? receive(s, deadline) : 0;
    if (err == 0) {
        *out = xo_rc_str(s->buf + s->from, s->end - s->from);
        /* `end` stays: where it is tells make_room() whether that was all that fits. */
        s->from = s->end;
    }
    return err;
}

/* The next line. It ends in one "\n", even if that was "\r\n", or the end of everything. */
static int read_line(socket_t *s, int64_t deadline, xo_str_t *out) {
    const char *nl = nullptr;
    size_t seen = 0; /* without a newline */
    while (nl == nullptr) {
        size_t have = s->end - s->from;
        if (have > seen) {
            nl = memchr(s->buf + s->from + seen, '\n', have - seen);
            seen = have;
        }
        if (nl == nullptr && have > MAX_LINE) {
            return ERR_LONG_LINE;
        }
        if (nl == nullptr) {
            int err = receive(s, deadline);
            if (err != 0) {
                return err;
            }
            if (s->end - s->from == have) {
                break;
            }
        }
    }
    const char *line = s->buf + s->from;
    size_t len = nl != nullptr ? (size_t)(nl - line) : s->end - s->from;
    if (nl == nullptr && len == 0) {
        *out = (xo_str_t){0};
        return 0;
    }
    s->from += len + (nl != nullptr ? 1 : 0);
    len -= nl != nullptr && len > 0 && line[len - 1] == '\r' ? 1 : 0;
    char *text = xo_rc_alloc(len + 1, 1, nullptr);
    if (len > 0) {
        memcpy(text, line, len);
    }
    text[len] = '\n';
    *out = (xo_str_t){.ptr = text, .len = (int64_t)len + 1, .owner = text};
    return 0;
}

/* Both give an empty string when the other side has finished. */
static uint8_t read_with(const char *socket, int (*how)(socket_t *, int64_t, xo_str_t *),
                         xo_str_t *out) {
    socket_t *s = socket_of(socket);
    int64_t timeout = atomic_load(&s->timeout);
    int64_t deadline = net_deadline(timeout);
    int err = enter(s, &s->read_mu, deadline);
    if (err == 0) {
        err = leave(s, &s->read_mu, how(s, deadline, out));
    }
    return err == 0 ? 1 : fail_socket(s, err, timeout, out);
}

uint8_t xo_net_read(const char *socket, int64_t len, xo_str_t *out) {
    (void)len;
    return read_with(socket, read_some, out);
}

uint8_t xo_net_read_line(const char *socket, int64_t len, xo_str_t *out) {
    (void)len;
    return read_with(socket, read_line, out);
}

/* Sends all of it. The time starts again whenever some of it was sent. */
static int send_all(socket_t *s, const char *ptr, size_t len, int64_t timeout) {
    while (len > 0) {
        ssize_t n = send(s->fd, ptr, len, MSG_NOSIGNAL);
        if (n >= 0) {
            ptr += n;
            len -= (size_t)n;
            continue;
        }
        int err = errno == EAGAIN ? net_wait_one(s->fd, POLLOUT, net_deadline(timeout)) : errno;
        if (err != 0 && err != EINTR) {
            return err;
        }
    }
    return 0;
}

uint8_t xo_net_write(const char *socket, int64_t len, const char *text, int64_t text_len,
                     xo_str_t *out) {
    (void)len;
    socket_t *s = socket_of(socket);
    int64_t timeout = atomic_load(&s->timeout);
    int err = enter(s, &s->write_mu, net_deadline(timeout));
    if (err == 0) {
        err = leave(s, &s->write_mu, send_all(s, text, (size_t)text_len, timeout));
    }
    if (err != 0) {
        return fail_socket(s, err, timeout, out);
    }
    *out = (xo_str_t){0};
    return 1;
}

/* For every read and write from now on; 0 for no limit. */
void xo_net_timeout(const char *socket, int64_t len, void *owner, int64_t timeout) {
    (void)len;
    (void)owner;
    atomic_store(&socket_of(socket)->timeout, timeout > 0 ? timeout : 0);
}

/* Who waits for this socket in another task gets an error. */
void xo_net_close(const char *socket, int64_t len, void *owner) {
    (void)len;
    (void)owner;
    socket_t *s = socket_of(socket);
    (void)pthread_mutex_lock(&s->mu);
    if (!s->closed) {
        s->closed = true;
        (void)shutdown(s->fd, SHUT_RDWR);
        close_unused(s);
    }
    (void)pthread_mutex_unlock(&s->mu);
}

/* A copy, which does not keep the socket open: that of the other side, or of the server. */
uint8_t xo_net_address(const char *socket, int64_t len, xo_str_t *out) {
    (void)len;
    const socket_t *s = socket_of(socket);
    *out = xo_rc_str(s->text + s->peer, s->len - s->peer);
    return 1;
}
