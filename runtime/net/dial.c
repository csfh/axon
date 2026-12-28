/*
 * runtime/net/dial.c - Waiting, looking up names, and connecting (see net.h).
 */

#define _GNU_SOURCE

#include "net/net.h"

#include <errno.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

static constexpr int64_t NEXT_TRY = NET_SECOND / 4; /* before another address is tried as well */
static constexpr size_t MAX_TRIES = 16;

/* --- Waiting --- */

int64_t net_deadline(int64_t timeout) {
    int64_t now = xo_time_ns();
    return timeout <= 0 || timeout > NET_NEVER - now ? NET_NEVER : now + timeout;
}

int net_wait(struct pollfd *fds, size_t n, int64_t deadline) {
    fds[n] = (struct pollfd){.fd = xo_rt_stop_fd(), .events = POLLIN};
    for (;;) {
        if (xo_rt_stop_requested()) {
            return ECANCELED;
        }
        struct timespec left = {0};
        if (deadline != NET_NEVER) {
            int64_t ns = deadline - xo_time_ns();
            if (ns > 0) {
                left = (struct timespec){.tv_sec = ns / NET_SECOND, .tv_nsec = ns % NET_SECOND};
            }
        }
        int ready = ppoll(fds, n + 1, deadline != NET_NEVER ? &left : nullptr, nullptr);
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

int net_wait_one(int fd, short events, int64_t deadline) {
    struct pollfd fds[2] = {{.fd = fd, .events = events}};
    return net_wait(fds, 1, deadline);
}

/* --- Errors --- */

uint8_t net_fail(const char *about, size_t len, const char *why, xo_str_t *out) {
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

uint8_t net_fail_errno(const char *about, size_t len, int err, int64_t timeout, xo_str_t *out) {
    xo_rt_check_stop();
    if (err == ETIMEDOUT && timeout > 0) {
        xo_strbuf_t sb;
        xo_strbuf_init(&sb);
        xo_strbuf_bytes(&sb, "timed out after ", 16);
        xo_strbuf_duration(&sb, timeout);
        xo_strbuf_bytes(&sb, "\0", 1);
        uint8_t failed = net_fail(about, len, sb.data, out);
        xo_strbuf_destroy(&sb);
        return failed;
    }
    char buf[128];
    char why[192];
    (void)snprintf(why, sizeof why, "%s (os error %d)", strerror_r(err, buf, sizeof buf), err);
    return net_fail(about, len, why, out);
}

/* --- Names --- */

/* The system can take much longer to look up a name than anybody wants to wait, and cannot
 * be told to stop. So a thread of its own does that, and whoever leaves last cleans up. */
typedef struct {
    _Atomic(int) users;
    _Atomic(bool) ready; /* `err` and `list` are what they will be */
    int done;            /* an eventfd that can be read from then on */
    int err;
    struct addrinfo *list;
    char port[8];
    char host[];
} lookup_t;

static void leave_lookup(lookup_t *l) {
    if (atomic_fetch_sub(&l->users, 1) == 1) {
        if (l->list != nullptr) {
            freeaddrinfo(l->list);
        }
        (void)close(l->done);
        free(l);
    }
}

static int ask_system(const char *host, const char *port, int flags, struct addrinfo **out) {
    struct addrinfo hints = {
        .ai_family = AF_UNSPEC,
        .ai_socktype = SOCK_STREAM,
        .ai_flags = AI_NUMERICSERV | flags,
    };
    return getaddrinfo(host, port, &hints, out);
}

static void *run_lookup(void *arg) {
    lookup_t *l = arg;
    l->err = ask_system(l->host, l->port, 0, &l->list);
    atomic_store(&l->ready, true);
    (void)eventfd_write(l->done, 1);
    leave_lookup(l);
    return nullptr;
}

static bool start_lookup(lookup_t *l) {
    /* Signals are for the threads that know the program. */
    sigset_t all;
    sigset_t before;
    (void)sigfillset(&all);
    (void)pthread_sigmask(SIG_SETMASK, &all, &before);
    pthread_t thread;
    bool ok = pthread_create(&thread, nullptr, run_lookup, l) == 0;
    (void)pthread_sigmask(SIG_SETMASK, &before, nullptr);
    if (ok) {
        (void)pthread_detach(thread);
    }
    return ok;
}

int net_look_up(const char *host, const char *port, int64_t deadline, struct addrinfo **out,
                const char **why) {
    *out = nullptr;
    int found = ask_system(host, port, AI_NUMERICHOST, out);
    int err = 0;
    size_t size = strlen(host) + 1;
    lookup_t *l = found == EAI_NONAME ? calloc(1, sizeof *l + size) : nullptr;
    if (l != nullptr) {
        atomic_init(&l->users, 2);
        memcpy(l->host, host, size);
        (void)snprintf(l->port, sizeof l->port, "%s", port);
        l->done = eventfd(0, EFD_CLOEXEC);
        if (l->done >= 0 && start_lookup(l)) {
            err = net_wait_one(l->done, POLLIN, deadline);
            if (err == 0 && atomic_load(&l->ready)) {
                found = l->err;
                *out = l->list;
                l->list = nullptr;
            }
        } else {
            found = ask_system(host, port, 0, out);
            leave_lookup(l);
        }
        leave_lookup(l);
    }
    if (err == 0 && found != 0) {
        *why = gai_strerror(found);
        err = -1;
    }
    return err;
}

/* --- Connecting --- */

/* The next address is tried when one fails, but also when it takes a while: often it is only
 * IPv6 that does not work. */
int net_connect_any(const struct addrinfo *list, int64_t deadline, int *out_fd) {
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
        err = net_wait(fds, n, more ? start_next : deadline);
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

void net_tune(int fd) {
    int on = 1;
    int idle = 60;
    int between = 15;
    (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof on);
    (void)setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &on, sizeof on);
    (void)setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof idle);
    (void)setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &between, sizeof between);
}
