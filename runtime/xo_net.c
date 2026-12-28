/*
 * runtime/xo_net.c - TCP connections and servers: the C side of `runtime.net_*`.
 *
 * A socket is a string whose owner is a socket_t, and whose text is its addresses. The
 * socket closes when the last reference to that string goes, or in xo_net_close().
 *
 * No call blocks in the system: sockets are non-blocking, and what has to wait does so in
 * wait_for(), which also ends at a deadline or when the program has to stop. Several tasks
 * may use a socket. One reads and one writes at a time, and the others wait for them.
 *
 * Errors start with the address they are about, as those of runtime/xo_fs.c do with a path.
 */

#define _GNU_SOURCE

#include "xo_internal.h"

#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

static constexpr int64_t SECOND = 1000000000;
static constexpr int64_t NEVER = INT64_MAX;
static constexpr int64_t NEXT_TRY = SECOND / 4; /* before another address is tried as well */
static constexpr size_t MAX_TRIES = 16;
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

static int64_t deadline_in(int64_t timeout) {
    int64_t now = xo_time_ns();
    return timeout <= 0 || timeout > NEVER - now ? NEVER : now + timeout;
}

/* Waits for one of `fds`, which has room for one more. Returns 0 or an errno: ETIMEDOUT at
 * the deadline, and ECANCELED when the program has to stop. */
static int wait_for(struct pollfd *fds, size_t n, int64_t deadline) {
    fds[n] = (struct pollfd){.fd = xo_rt_stop_fd(), .events = POLLIN};
    for (;;) {
        if (xo_rt_stop_requested()) {
            return ECANCELED;
        }
        struct timespec left = {0};
        if (deadline != NEVER) {
            int64_t ns = deadline - xo_time_ns();
            if (ns > 0) {
                left = (struct timespec){.tv_sec = ns / SECOND, .tv_nsec = ns % SECOND};
            }
        }
        int ready = ppoll(fds, n + 1, deadline != NEVER ? &left : nullptr, nullptr);
        if (ready == 0) {
            return ETIMEDOUT;
        }
        if (ready < 0 && errno != EINTR) {
            return errno;
        }
        if (ready > 0 && fds[n].revents == 0) {
            return 0;
        }
    }
}

static int wait_one(int fd, short events, int64_t deadline) {
    struct pollfd fds[2] = {{.fd = fd, .events = events}};
    return wait_for(fds, 1, deadline);
}

/* The error "about: why". */
static uint8_t fail(const char *about, size_t len, const char *why, xo_str_t *out) {
    size_t n = strlen(why);
    char *text = xo_rc_alloc(len + 2 + n, 1, nullptr);
    if (len > 0) {
        memcpy(text, about, len);
    }
    memcpy(text + len, ": ", 2);
    memcpy(text + len + 2, why, n);
    *out = (xo_str_t){.ptr = text, .len = (int64_t)(len + 2 + n), .owner = text};
    return 0;
}

static uint8_t fail_err(const char *about, size_t len, int err, int64_t timeout, xo_str_t *out) {
    /* Here a program that has to stop leaves, when nothing is locked anymore. */
    xo_rt_check_stop();
    if (err == ETIMEDOUT && timeout > 0) {
        xo_strbuf_t sb;
        xo_strbuf_init(&sb);
        xo_strbuf_bytes(&sb, "timed out after ", 16);
        xo_strbuf_duration(&sb, timeout);
        xo_strbuf_bytes(&sb, "\0", 1);
        uint8_t failed = fail(about, len, sb.data, out);
        xo_strbuf_destroy(&sb);
        return failed;
    }
    if (err == ERR_CLOSED) {
        return fail(about, len, "this was closed", out);
    }
    if (err == ERR_LONG_LINE) {
        return fail(about, len, "a line of more than 1 MB", out);
    }
    char buf[128];
    char why[192];
    (void)snprintf(why, sizeof why, "%s (os error %d)", strerror_r(err, buf, sizeof buf), err);
    return fail(about, len, why, out);
}

static uint8_t fail_socket(const socket_t *s, int err, int64_t timeout, xo_str_t *out) {
    return fail_err(s->text + s->peer, s->len - s->peer, err, timeout, out);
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

/* The addresses behind a name. Returns null, or why there are none. */
static const char *look_up(const address_t *address, bool to_listen, struct addrinfo **out) {
    struct addrinfo hints = {
        .ai_family = AF_UNSPEC,
        .ai_socktype = SOCK_STREAM,
        .ai_flags = AI_NUMERICSERV | (to_listen ? AI_PASSIVE : 0),
    };
    int err = getaddrinfo(address->host, address->port, &hints, out);
    return err == 0 ? nullptr : gai_strerror(err);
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
        int on = 1;
        int idle = 60;
        int between = 15;
        /* Answers go out at once, and who vanished without a word is noticed in 3 minutes. */
        (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof on);
        (void)setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &on, sizeof on);
        (void)setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof idle);
        (void)setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &between, sizeof between);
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
    if (lock != nullptr && deadline == NEVER) {
        (void)pthread_mutex_lock(lock);
    } else if (lock != nullptr) {
        struct timespec at = {.tv_sec = deadline / SECOND, .tv_nsec = deadline % SECOND};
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

/*
 * Connects to the first of `list` that answers. The next one is tried when one fails, but
 * also when it takes a while: often it is only IPv6 that does not work.
 */
static int connect_any(const struct addrinfo *list, int64_t deadline, int *out_fd) {
    struct pollfd fds[MAX_TRIES + 1];
    size_t n = 0;
    size_t open = 0;
    int first_err = 0;
    int err = 0;
    int64_t start_next = 0;
    *out_fd = -1;
    while (*out_fd < 0) {
        if (list != nullptr && n < MAX_TRIES && (open == 0 || xo_time_ns() >= start_next)) {
            int fd = socket(list->ai_family, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
            err = fd < 0 || connect(fd, list->ai_addr, list->ai_addrlen) != 0 ? errno : 0;
            if (err == 0) {
                *out_fd = fd;
            } else if (fd >= 0 && err == EINPROGRESS) {
                fds[n++] = (struct pollfd){.fd = fd, .events = POLLOUT};
                open++;
                start_next = xo_time_ns() + NEXT_TRY;
            } else {
                if (fd >= 0) {
                    (void)close(fd);
                }
                first_err = first_err != 0 ? first_err : err;
            }
            list = list->ai_next;
            continue;
        }
        if (open == 0) {
            break;
        }
        bool more = list != nullptr && n < MAX_TRIES && start_next < deadline;
        err = wait_for(fds, n, more ? start_next : deadline);
        if (err == ETIMEDOUT && more) {
            continue;
        }
        if (err != 0) {
            first_err = err;
            break;
        }
        for (size_t i = 0; i < n && *out_fd < 0; i++) {
            if (fds[i].fd < 0 || fds[i].revents == 0) {
                continue;
            }
            socklen_t len = sizeof err;
            if (getsockopt(fds[i].fd, SOL_SOCKET, SO_ERROR, &err, &len) != 0) {
                err = errno;
            }
            if (err == 0) {
                *out_fd = fds[i].fd;
            } else {
                (void)close(fds[i].fd);
                first_err = first_err != 0 ? first_err : err;
            }
            fds[i].fd = -1;
            open--;
        }
    }
    for (size_t i = 0; i < n; i++) {
        if (fds[i].fd >= 0) {
            (void)close(fds[i].fd);
        }
    }
    return *out_fd >= 0 ? 0 : first_err;
}

uint8_t xo_net_connect(const char *address, int64_t len, int64_t timeout, xo_str_t *out) {
    address_t parts = {0};
    struct addrinfo *list = nullptr;
    int64_t deadline = deadline_in(timeout);
    const char *why = xo_task_share_files() ? split_address(address, len, &parts) : LATE;
    why = why == nullptr ? look_up(&parts, false, &list) : why;
    free(parts.text);
    if (why != nullptr) {
        return fail(address, (size_t)len, why, out);
    }
    int fd = -1;
    int err = connect_any(list, deadline, &fd);
    freeaddrinfo(list);
    return err == 0 ? make_socket(fd, false, out)
                    : fail_err(address, (size_t)len, err, timeout, out);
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
    const char *why = xo_task_share_files() ? split_address(address, len, &parts) : LATE;
    why = why == nullptr ? look_up(&parts, true, &list) : why;
    free(parts.text);
    if (why != nullptr) {
        return fail(address, (size_t)len, why, out);
    }
    /* A name such as localhost has addresses of both kinds. Everybody tries IPv4. */
    const struct addrinfo *at = list;
    while (at != nullptr && at->ai_family != AF_INET) {
        at = at->ai_next;
    }
    int fd = -1;
    int err = listen_at(at != nullptr ? at : list, &fd);
    freeaddrinfo(list);
    return err == 0 ? make_socket(fd, true, out) : fail_err(address, (size_t)len, err, 0, out);
}

uint8_t xo_net_accept(const char *socket, int64_t len, xo_str_t *out) {
    (void)len;
    socket_t *s = socket_of(socket);
    int fd = -1;
    int err = enter(s, nullptr, NEVER);
    if (err != 0) {
        return fail_socket(s, err, 0, out);
    }
    while (fd < 0 && err == 0) {
        fd = accept4(s->fd, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
        err = fd < 0 ? errno : 0;
        if (err == EAGAIN) {
            err = wait_one(s->fd, POLLIN, NEVER);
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
        int err = errno == EAGAIN ? wait_one(s->fd, POLLIN, deadline) : errno;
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
    int64_t deadline = deadline_in(timeout);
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
        int err = errno == EAGAIN ? wait_one(s->fd, POLLOUT, deadline_in(timeout)) : errno;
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
    int err = enter(s, &s->write_mu, deadline_in(timeout));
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
