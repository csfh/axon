/*
 * load PORT CONNECTIONS THREADS SECONDS: asks a server on this computer for /hello.
 *
 * Every connection stays open and asks again as soon as it has its answer, so this measures
 * how much a server gets done, and how long an answer takes when it is that busy. The first
 * half second does not count. Every answer has to be the right one.
 *
 * Prints requests per second, and the time in microseconds that half and 99% of them took.
 */
#define _GNU_SOURCE

#include <arpa/inet.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

enum { EVENTS = 256, MAX_THREADS = 256 };

static const char ASK[] = "GET /hello HTTP/1.1\r\nHost: localhost\r\nUser-Agent: load\r\n"
                          "Accept: */*\r\n\r\n";
static const char BODY[] = "{\"hello\":\"world\"}";
static const int64_t SECOND = 1000000000;

typedef struct conn_t {
    int fd;
    size_t len;
    int64_t asked;
    char buf[4096];
} conn_t;

typedef struct job_t {
    uint16_t port;
    int conns;
    int64_t begin; /* of what counts */
    int64_t end;
    uint32_t *took; /* nanoseconds, of each request */
    size_t len;
    size_t cap;
} job_t;

[[noreturn]] static void fail(const char *why) {
    fprintf(stderr, "load: %s\n", why);
    exit(1);
}

static int64_t now(void) {
    struct timespec t;
    (void)clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * SECOND + t.tv_nsec;
}

static void ask(conn_t *c) {
    c->len = 0;
    c->asked = now();
    if (send(c->fd, ASK, sizeof ASK - 1, MSG_NOSIGNAL) != (ssize_t)(sizeof ASK - 1)) {
        fail("cannot send");
    }
}

static int dial(uint16_t port) {
    struct sockaddr_in to = {.sin_family = AF_INET,
                             .sin_port = htons(port),
                             .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0 || connect(fd, (struct sockaddr *)&to, sizeof to) != 0) {
        fail("cannot connect");
    }
    (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &(int){1}, sizeof(int));
    return fd;
}

/* Reads on. Returns whether all of the answer is there. */
static bool hear(conn_t *c) {
    ssize_t n = recv(c->fd, c->buf + c->len, sizeof c->buf - 1 - c->len, 0);
    if (n <= 0) {
        fail("the server closed a connection");
    }
    c->len += (size_t)n;
    c->buf[c->len] = '\0';
    const char *end = strstr(c->buf, "\r\n\r\n");
    if (end == NULL) {
        return false;
    }
    const char *length = strcasestr(c->buf, "\r\ncontent-length:");
    if (length == NULL || length > end) {
        fail("an answer without its length");
    }
    size_t body = strtoul(length + strlen("\r\ncontent-length:"), NULL, 10);
    const char *start = end + 4;
    if (c->len < (size_t)(start - c->buf) + body) {
        return false;
    }
    if (strncmp(c->buf, "HTTP/1.1 200 ", 13) != 0 || strcmp(start, BODY) != 0) {
        fail("a wrong answer");
    }
    return true;
}

static void note(job_t *job, int64_t took) {
    if (job->len == job->cap) {
        job->cap = job->cap > 0 ? job->cap * 2 : 1 << 16;
        job->took = realloc(job->took, job->cap * sizeof *job->took);
        if (job->took == NULL) {
            fail("out of memory");
        }
    }
    job->took[job->len++] = took < UINT32_MAX ? (uint32_t)took : UINT32_MAX;
}

static void *run(void *arg) {
    job_t *job = arg;
    int events = epoll_create1(EPOLL_CLOEXEC);
    conn_t *conns = calloc((size_t)job->conns, sizeof *conns);
    if (events < 0 || conns == NULL) {
        fail("cannot start");
    }
    for (int i = 0; i < job->conns; i++) {
        conns[i].fd = dial(job->port);
        struct epoll_event e = {.events = EPOLLIN, .data.ptr = &conns[i]};
        (void)epoll_ctl(events, EPOLL_CTL_ADD, conns[i].fd, &e);
        ask(&conns[i]);
    }
    for (int64_t t = now(); t < job->end;) {
        struct epoll_event ready[EVENTS];
        int n = epoll_wait(events, ready, EVENTS, 100);
        t = now();
        for (int i = 0; i < n; i++) {
            conn_t *c = ready[i].data.ptr;
            if (hear(c)) {
                t = now();
                if (t >= job->begin && t < job->end) {
                    note(job, t - c->asked);
                }
                ask(c);
            }
        }
    }
    return NULL;
}

static int compare(const void *pa, const void *pb) {
    uint32_t a = *(const uint32_t *)pa;
    uint32_t b = *(const uint32_t *)pb;
    return (a > b) - (a < b);
}

int main(int argc, char **argv) {
    int conns = argc == 5 ? atoi(argv[2]) : 0;
    int threads = argc == 5 ? atoi(argv[3]) : 0;
    double seconds = argc == 5 ? atof(argv[4]) : 0;
    if (threads < 1 || threads > MAX_THREADS || conns < threads || seconds <= 0) {
        fail("needs PORT CONNECTIONS THREADS SECONDS, and a connection for each thread");
    }
    static job_t jobs[MAX_THREADS];
    pthread_t ids[MAX_THREADS];
    int64_t begin = now() + SECOND / 2;
    for (int i = 0; i < threads; i++) {
        jobs[i] = (job_t){.port = (uint16_t)atoi(argv[1]),
                          .conns = conns / threads + (i < conns % threads ? 1 : 0),
                          .begin = begin,
                          .end = begin + (int64_t)(seconds * (double)SECOND)};
        if (pthread_create(&ids[i], NULL, run, &jobs[i]) != 0) {
            fail("cannot start a thread");
        }
    }
    size_t total = 0;
    for (int i = 0; i < threads; i++) {
        (void)pthread_join(ids[i], NULL);
        total += jobs[i].len;
    }
    uint32_t *all = malloc((total + 1) * sizeof *all);
    if (total == 0 || all == NULL) {
        fail("no answers");
    }
    size_t len = 0;
    for (int i = 0; i < threads; i++) {
        if (jobs[i].len > 0) {
            memcpy(all + len, jobs[i].took, jobs[i].len * sizeof *all);
            len += jobs[i].len;
        }
    }
    qsort(all, total, sizeof *all, compare);
    printf("%.0f %.1f %.1f\n", (double)total / seconds, all[total / 2] / 1e3,
           all[total - 1 - total / 100] / 1e3);
}
