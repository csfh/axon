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

#ifndef XO_RUNTIME_NET_NET_H
#define XO_RUNTIME_NET_NET_H

#include <netdb.h>
#include <poll.h>
#include <stddef.h>
#include <stdint.h>

#include "xo_internal.h"

static constexpr int64_t NET_SECOND = 1000000000;
static constexpr int64_t NET_NEVER = INT64_MAX;

/* When a wait of `timeout` that starts now ends; 0 is no limit. */
int64_t net_deadline(int64_t timeout);

/* Waits for one of `fds`, which has room for one more. */
int net_wait(struct pollfd *fds, size_t n, int64_t deadline);
int net_wait_one(int fd, short events, int64_t deadline);

/* The addresses of `host`, for freeaddrinfo(). When there are none it returns -1, and `why`
 * says what is wrong. */
int net_look_up(const char *host, const char *port, int64_t deadline, struct addrinfo **out,
                const char **why);

/* Connects to the first of `list` that answers. */
int net_connect_any(const struct addrinfo *list, int64_t deadline, int *out_fd);

/* Sends at once what is written, and notices in three minutes who vanished without a word. */
void net_tune(int fd);

/* The error "about: why", and the same for an errno. Both return 0. The second is where a
 * program that has to stop leaves: nothing may be locked or held then. */
uint8_t net_fail(const char *about, size_t len, const char *why, xo_str_t *out);
uint8_t net_fail_errno(const char *about, size_t len, int err, int64_t timeout, xo_str_t *out);

#endif
