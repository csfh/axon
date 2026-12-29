/*
 * About the least that a server can do, to see what the system itself takes. It has the
 * threads of http.serve: all wait for the same connections, and who gets a request answers it.
 * But it expects each request to arrive at once, and knows no other than two.
 */
#define _GNU_SOURCE

#include <arpa/inet.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

enum { THREADS = 16 };

static int listener;
static int events;

static void arm(int fd, int how) {
    struct epoll_event e = {.events = EPOLLIN | EPOLLONESHOT, .data.fd = fd};
    (void)epoll_ctl(events, how, fd, &e);
}

static void accept_all(void) {
    for (;;) {
        int fd = accept4(listener, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (fd < 0) {
            break;
        }
        (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &(int){1}, sizeof(int));
        arm(fd, EPOLL_CTL_ADD);
    }
    arm(listener, EPOLL_CTL_MOD);
}

/* The header Date, which is the same for a whole second. */
static const char *date(void) {
    static _Thread_local time_t second = 0;
    static _Thread_local char text[64];
    struct timespec now;
    (void)clock_gettime(CLOCK_REALTIME_COARSE, &now);
    if (now.tv_sec != second) {
        struct tm t;
        (void)gmtime_r(&now.tv_sec, &t);
        (void)strftime(text, sizeof text, "Date: %a, %d %b %Y %H:%M:%S GMT\r\n", &t);
        second = now.tv_sec;
    }
    return text;
}

static void answer(int fd) {
    static const char HELLO[] = "GET /hello ";
    char asked[4096];
    ssize_t n = recv(fd, asked, sizeof asked, 0);
    if (n <= 0) {
        (void)close(fd);
        return;
    }
    bool found = (size_t)n > sizeof HELLO && memcmp(asked, HELLO, sizeof HELLO - 1) == 0;
    const char *body = found ? "{\"hello\":\"world\"}" : "not found";
    char out[512];
    int len = snprintf(out, sizeof out, "HTTP/1.1 %s\r\nContent-Type: %s\r\n"
                       "Content-Length: %zu\r\n%s\r\n%s",
                       found ? "200 OK" : "404 Not Found",
                       found ? "application/json" : "text/plain", strlen(body), date(), body);
    if (send(fd, out, (size_t)len, MSG_NOSIGNAL) != len) {
        (void)close(fd);
        return;
    }
    arm(fd, EPOLL_CTL_MOD);
}

static void *serve(void *arg) {
    for (;;) {
        struct epoll_event e;
        if (epoll_wait(events, &e, 1, -1) != 1) {
            continue;
        }
        if (e.data.fd == listener) {
            accept_all();
        } else {
            answer(e.data.fd);
        }
    }
    return arg;
}

int main(int argc, char **argv) {
    struct sockaddr_in at = {.sin_family = AF_INET,
                             .sin_port = htons((uint16_t)atoi(argc > 1 ? argv[1] : "0")),
                             .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    listener = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    (void)setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &(int){1}, sizeof(int));
    if (bind(listener, (struct sockaddr *)&at, sizeof at) != 0 || listen(listener, 4096) != 0) {
        perror("cannot listen");
        return 1;
    }
    events = epoll_create1(EPOLL_CLOEXEC);
    arm(listener, EPOLL_CTL_ADD);
    for (int i = 1; i < THREADS; i++) {
        pthread_t thread;
        if (pthread_create(&thread, NULL, serve, NULL) != 0) {
            perror("cannot start a thread");
            return 1;
        }
    }
    (void)serve(NULL);
}
