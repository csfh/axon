/*
 * runtime/http/tls.c - Connections, encrypted by the OpenSSL of the computer (see http.h).
 *
 * OpenSSL is loaded when a program first needs it. So Axon needs neither it nor its headers to
 * build, programs without https do not need it to run, and it gets the updates of the system.
 * What is declared here is the same in its versions 3 and 4.
 */

#define _GNU_SOURCE

#include "http/http.h"

#include <arpa/inet.h>
#include <dlfcn.h>
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "net/net.h"

typedef struct ssl_ctx_st SSL_CTX;
typedef struct ssl_st SSL;
typedef struct ssl_method_st SSL_METHOD;
typedef struct bio_st BIO;
typedef struct bio_method_st BIO_METHOD;

/* From its headers, where they are macros. */
static constexpr uint64_t INIT_NO_ATEXIT = 0x80000;
static constexpr int CTRL_MODE = 33;
static constexpr int CTRL_SET_HOST_NAME = 55;
static constexpr int CTRL_SET_MIN_VERSION = 123;
static constexpr long MODE_PARTIAL_WRITE = 1;
static constexpr long MODE_MOVING_BUFFER = 2;
static constexpr long VERSION_1_2 = 0x0303;
static constexpr int VERIFY_PEER = 1;
static constexpr unsigned int NO_PARTIAL_WILDCARDS = 4;
static constexpr int ERROR_SSL = 1;
static constexpr int ERROR_WANT_READ = 2;
static constexpr int ERROR_WANT_WRITE = 3;
static constexpr int ERROR_ZERO_RETURN = 6;
static constexpr int BIO_TYPE = 0x0400 | 100;
static constexpr int BIO_READ = 1;
static constexpr int BIO_WRITE = 2;
static constexpr int BIO_RETRY = 8;
static constexpr int BIO_CTRL_EOF = 2;
static constexpr int BIO_CTRL_FLUSH = 11;

#define SSL_FUNCTIONS(F)                                                                         \
    F(int, OPENSSL_init_ssl, (uint64_t, const void *))                                           \
    F(const SSL_METHOD *, TLS_client_method, (void))                                             \
    F(SSL_CTX *, SSL_CTX_new, (const SSL_METHOD *))                                              \
    F(long, SSL_CTX_ctrl, (SSL_CTX *, int, long, void *))                                        \
    F(int, SSL_CTX_set_default_verify_paths, (SSL_CTX *))                                        \
    F(void, SSL_CTX_set_verify, (SSL_CTX *, int, void *))                                        \
    F(SSL *, SSL_new, (SSL_CTX *))                                                               \
    F(void, SSL_free, (SSL *))                                                                   \
    F(long, SSL_ctrl, (SSL *, int, long, void *))                                                \
    F(int, SSL_set1_host, (SSL *, const char *))                                                 \
    F(void, SSL_set_hostflags, (SSL *, unsigned int))                                            \
    F(int, SSL_set_alpn_protos, (SSL *, const unsigned char *, unsigned int))                    \
    F(void, SSL_set_bio, (SSL *, BIO *, BIO *))                                                  \
    F(int, SSL_connect, (SSL *))                                                                 \
    F(int, SSL_read, (SSL *, void *, int))                                                       \
    F(int, SSL_write, (SSL *, const void *, int))                                                \
    F(int, SSL_shutdown, (SSL *))                                                                \
    F(int, SSL_get_error, (const SSL *, int))                                                    \
    F(long, SSL_get_verify_result, (const SSL *))                                                \
    F(const char *, X509_verify_cert_error_string, (long))                                       \
    F(void, ERR_clear_error, (void))                                                             \
    F(unsigned long, ERR_get_error, (void))                                                      \
    F(const char *, ERR_reason_error_string, (unsigned long))                                    \
    F(BIO_METHOD *, BIO_meth_new, (int, const char *))                                           \
    F(int, BIO_meth_set_read, (BIO_METHOD *, int (*)(BIO *, char *, int)))                       \
    F(int, BIO_meth_set_write, (BIO_METHOD *, int (*)(BIO *, const char *, int)))                \
    F(int, BIO_meth_set_ctrl, (BIO_METHOD *, long (*)(BIO *, int, long, void *)))                \
    F(BIO *, BIO_new, (const BIO_METHOD *))                                                      \
    F(void, BIO_set_data, (BIO *, void *))                                                       \
    F(void *, BIO_get_data, (BIO *))                                                             \
    F(void, BIO_set_init, (BIO *, int))                                                          \
    F(void, BIO_set_flags, (BIO *, int))                                                         \
    F(void, BIO_clear_flags, (BIO *, int))

/* The functions, which are set once and then only read. */
static struct {
#define DECLARE(ret, name, args) ret(*name) args;
    SSL_FUNCTIONS(DECLARE)
#undef DECLARE
    SSL_CTX *ctx;
    BIO_METHOD *socket;
    const char *why; /* it cannot be used */
} ssl;

static pthread_once_t ssl_once = PTHREAD_ONCE_INIT;

/* --- What OpenSSL calls to reach the socket --- */

/* Its own functions for that would end the program with a SIGPIPE when the other side is
 * gone. */
static int from_socket(BIO *bio, char *buf, int cap) {
    http_line_t *line = ssl.BIO_get_data(bio);
    ssl.BIO_clear_flags(bio, BIO_READ | BIO_WRITE | BIO_RETRY);
    ssize_t n = recv(line->fd, buf, (size_t)cap, 0);
    if (n == 0) {
        line->ended = true;
    } else if (n < 0 && (errno == EAGAIN || errno == EINTR)) {
        ssl.BIO_set_flags(bio, BIO_READ | BIO_RETRY);
    } else if (n < 0) {
        line->err = errno;
    }
    return (int)n;
}

static int to_socket(BIO *bio, const char *ptr, int len) {
    http_line_t *line = ssl.BIO_get_data(bio);
    ssl.BIO_clear_flags(bio, BIO_READ | BIO_WRITE | BIO_RETRY);
    ssize_t n = send(line->fd, ptr, (size_t)len, MSG_NOSIGNAL);
    if (n < 0 && (errno == EAGAIN || errno == EINTR)) {
        ssl.BIO_set_flags(bio, BIO_WRITE | BIO_RETRY);
    } else if (n < 0) {
        line->err = errno;
    }
    return (int)n;
}

static long about_socket(BIO *bio, int what, long arg, void *ptr) {
    (void)arg;
    (void)ptr;
    if (what == BIO_CTRL_EOF) {
        return ((http_line_t *)ssl.BIO_get_data(bio))->ended;
    }
    return what == BIO_CTRL_FLUSH;
}

/* --- Loading --- */

static void load(void) {
    void *lib = dlopen("libssl.so.4", RTLD_NOW | RTLD_LOCAL);
    if (lib == nullptr) {
        lib = dlopen("libssl.so.3", RTLD_NOW | RTLD_LOCAL);
    }
    if (lib == nullptr) {
        ssl.why = "https needs OpenSSL 3 or 4 (libssl.so.3 or libssl.so.4), which is not here";
        return;
    }
#define FIND(ret, name, args)                                                                    \
    ssl.name = (ret(*) args)(uintptr_t)dlsym(lib, #name);                                        \
    if (ssl.name == nullptr) {                                                                   \
        ssl.why = "https cannot use this OpenSSL: it has no " #name;                             \
        return;                                                                                  \
    }
    SSL_FUNCTIONS(FIND)
#undef FIND
    /* At the end of the program other threads may still use it. */
    ssl.why = "OpenSSL does not start";
    if (ssl.OPENSSL_init_ssl(INIT_NO_ATEXIT, nullptr) != 1) {
        return;
    }
    ssl.socket = ssl.BIO_meth_new(BIO_TYPE, "axon");
    ssl.ctx = ssl.SSL_CTX_new(ssl.TLS_client_method());
    if (ssl.socket == nullptr || ssl.ctx == nullptr) {
        return;
    }
    (void)ssl.BIO_meth_set_read(ssl.socket, from_socket);
    (void)ssl.BIO_meth_set_write(ssl.socket, to_socket);
    (void)ssl.BIO_meth_set_ctrl(ssl.socket, about_socket);
    ssl.SSL_CTX_set_verify(ssl.ctx, VERIFY_PEER, nullptr);
    (void)ssl.SSL_CTX_ctrl(ssl.ctx, CTRL_MODE, MODE_PARTIAL_WRITE | MODE_MOVING_BUFFER, nullptr);
    if (ssl.SSL_CTX_ctrl(ssl.ctx, CTRL_SET_MIN_VERSION, VERSION_1_2, nullptr) != 1 ||
        ssl.SSL_CTX_set_default_verify_paths(ssl.ctx) != 1) {
        return;
    }
    ssl.why = nullptr;
}

/* --- Connections --- */

/* What a function that returned `ret` means: 0 for the end, or as http_line_read(). */
static int outcome(http_line_t *line, int ret, short *events) {
    int what = ssl.SSL_get_error(line->tls, ret);
    if (what == ERROR_WANT_READ || what == ERROR_WANT_WRITE) {
        *events = what == ERROR_WANT_READ ? POLLIN : POLLOUT;
        return EAGAIN;
    }
    if (what == ERROR_ZERO_RETURN) {
        return 0;
    }
    if (line->err != 0) {
        return line->err;
    }
    if (line->ended) {
        return ECONNRESET;
    }
    const char *why = what == ERROR_SSL ? ssl.ERR_reason_error_string(ssl.ERR_get_error())
                                        : nullptr;
    line->why = why != nullptr ? why : "the encryption failed";
    return -1;
}

int http_line_encrypt(http_line_t *line, const char *host, int64_t deadline) {
    (void)pthread_once(&ssl_once, load);
    if (ssl.why != nullptr) {
        line->why = ssl.why;
        return -1;
    }
    line->why = "the encryption cannot start";
    ssl.ERR_clear_error();
    SSL *tls = ssl.SSL_new(ssl.ctx);
    BIO *bio = tls != nullptr ? ssl.BIO_new(ssl.socket) : nullptr;
    line->tls = tls;
    if (bio == nullptr) {
        return -1;
    }
    ssl.BIO_set_data(bio, line);
    ssl.BIO_set_init(bio, 1);
    ssl.SSL_set_bio(tls, bio, bio);
    /* It takes an IP address too, but only a name may be sent ahead. */
    struct in6_addr ip;
    bool is_ip = inet_pton(AF_INET, host, &ip) == 1 || inet_pton(AF_INET6, host, &ip) == 1;
    static const unsigned char HTTP_1_1[] = "\x08http/1.1";
    ssl.SSL_set_hostflags(tls, NO_PARTIAL_WILDCARDS);
    if (ssl.SSL_set1_host(tls, host) != 1 ||
        (!is_ip && ssl.SSL_ctrl(tls, CTRL_SET_HOST_NAME, 0, (void *)(uintptr_t)host) != 1) ||
        ssl.SSL_set_alpn_protos(tls, HTTP_1_1, sizeof HTTP_1_1 - 1) != 0) {
        return -1;
    }
    for (;;) {
        ssl.ERR_clear_error();
        int ret = ssl.SSL_connect(tls);
        if (ret == 1) {
            line->why = nullptr;
            return 0;
        }
        short events = 0;
        int err = outcome(line, ret, &events);
        if (err != EAGAIN) {
            long verdict = ssl.SSL_get_verify_result(tls);
            if (err == -1 && verdict != 0) {
                line->why = ssl.X509_verify_cert_error_string(verdict);
                return HTTP_BAD_CERTIFICATE;
            }
            return err == 0 ? ECONNRESET : err;
        }
        err = net_wait_one(line->fd, events, deadline);
        if (err != 0) {
            return err;
        }
    }
}

int http_line_read(http_line_t *line, char *buf, size_t cap, size_t *n, short *events) {
    *n = 0;
    if (line->tls == nullptr) {
        ssize_t got = recv(line->fd, buf, cap, 0);
        *n = got > 0 ? (size_t)got : 0;
        *events = POLLIN;
        return got >= 0 ? 0 : errno == EINTR ? EAGAIN : errno;
    }
    ssl.ERR_clear_error();
    int ret = ssl.SSL_read(line->tls, buf, cap < INT32_MAX ? (int)cap : INT32_MAX);
    if (ret > 0) {
        *n = (size_t)ret;
        return 0;
    }
    return outcome(line, ret, events);
}

int http_line_send(http_line_t *line, const char *ptr, size_t len, size_t *n, short *events) {
    *n = 0;
    if (line->tls == nullptr) {
        ssize_t sent = send(line->fd, ptr, len, MSG_NOSIGNAL);
        *n = sent > 0 ? (size_t)sent : 0;
        *events = POLLOUT;
        return sent >= 0 ? 0 : errno == EINTR ? EAGAIN : errno;
    }
    ssl.ERR_clear_error();
    int ret = ssl.SSL_write(line->tls, ptr, len < INT32_MAX ? (int)len : INT32_MAX);
    if (ret > 0) {
        *n = (size_t)ret;
        return 0;
    }
    int err = outcome(line, ret, events);
    return err == 0 ? EPIPE : err;
}

void http_line_close(http_line_t *line) {
    if (line->tls != nullptr) {
        /* Says goodbye if that is possible at once. */
        ssl.ERR_clear_error();
        (void)ssl.SSL_shutdown(line->tls);
        ssl.SSL_free(line->tls);
        ssl.ERR_clear_error();
    }
    if (line->fd >= 0) {
        (void)close(line->fd);
    }
    *line = (http_line_t){.fd = -1};
}
