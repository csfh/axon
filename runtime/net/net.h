/*
 * runtime/net/net.h - What std/net and std/http share: waiting, names, and connecting.
 *
 * Nothing here blocks in the system for longer than it should: sockets are non-blocking, and
 * what has to wait does so in net_wait(), until a deadline or until the program has to stop.
 *
 * Functions that return an int give 0 or an errno: ETIMEDOUT at the deadline, and ECANCELED
 * when the program has to stop. Then they still return, so that the caller can let go of what
 * it holds, and net_fail_errno() leaves.
 */

#ifndef AXON_RUNTIME_NET_NET_H
#define AXON_RUNTIME_NET_NET_H

#include <netdb.h>
#include <poll.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/socket.h>

#include "axon_internal.h"

static constexpr int64_t NET_SECOND = 1000000000;
static constexpr int64_t NET_NEVER = INT64_MAX;

/* When a wait of `timeout` that starts now ends; 0 is no limit. */
int64_t net_deadline(int64_t timeout);

/* Waits for one of `fds`, which has room for one more. */
int net_wait(struct pollfd *fds, size_t n, int64_t deadline);
int net_wait_one(int fd, short events, int64_t deadline);

typedef struct {
    char *text; /* from malloc(); the host is a part of it */
    const char *host;
    const char *port;
} net_address_t;

/* Takes "host:port" or "[::1]:port" apart. Returns null, or what is wrong with it. */
const char *net_split_address(const char *ptr, size_t len, net_address_t *out);

/* Adds "127.0.0.1:80" or "[::1]:80". The second takes the address that `fd` has here. */
void net_write_address(axon_strbuf_t *sb, const struct sockaddr_storage *at);
void net_put_address(axon_strbuf_t *sb, int fd);

/* The error of a program that std/net came to while it runs, as `axon run --watch` allows. It
 * may have started its tasks without a table of files for all of them. */
extern const char NET_LATE[];

/* The addresses of `host`, for freeaddrinfo(). When there are none it returns -1, and `why`
 * says what is wrong. */
int net_look_up(const char *host, const char *port, int64_t deadline, struct addrinfo **out,
                const char **why);

/* Connects to the first of `list` that answers. */
int net_connect_any(const struct addrinfo *list, int64_t deadline, int *out_fd);

/* Lets others connect to "host:port". Returns a socket, or -1 with an error in `out`. */
int net_listen_at(const char *address, size_t len, axon_str_t *out);

/* Sends at once what is written, and notices in three minutes who vanished without a word. */
void net_tune(int fd);

/* The error "about: why", and the same for an errno. Both return 0. The second is where a
 * program that has to stop leaves: nothing may be locked or held then. */
uint8_t net_fail(const char *about, size_t len, const char *why, axon_str_t *out);
uint8_t net_fail_errno(const char *about, size_t len, int err, int64_t timeout, axon_str_t *out);

#endif
