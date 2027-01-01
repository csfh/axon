/*
 * runtime/http/http.h - What the parts of std/http share.
 *
 *   url.c      taking a URL apart, and where a redirect leads
 *   message.c  the lines at the start of a request or reply, and bodies sent in chunks
 *   tls.c      encryption, by the OpenSSL of the computer
 *   client.c   making requests
 *   server.c   answering requests
 *   site.c     routes, cookies, and files
 *
 * Headers are kept as text in one form, lines "Name: value\n" without blanks around the
 * value, whoever wrote them.
 */

#ifndef AXON_RUNTIME_HTTP_HTTP_H
#define AXON_RUNTIME_HTTP_HTTP_H

#include <stddef.h>
#include <stdint.h>

#include "axon_internal.h"

typedef struct {
    const char *ptr;
    size_t len;
} http_text_t;

static inline http_text_t http_text(const char *ptr, int64_t len) {
    return (http_text_t){.ptr = ptr, .len = (size_t)len};
}

/* Whether they are the same but for the case of ASCII letters. */
bool http_same(http_text_t a, const char *b, size_t b_len);

/* --- URLs --- */

typedef struct {
    char *memory; /* of all that follows, from malloc() */
    bool tls;
    const char *host; /* in lower case, and of an IPv6 address without the brackets */
    const char *port;
    const char *authority; /* host and port as a Host header has them */
    const char *target;    /* path and query, without the fragment */
} http_url_t;

/* Returns null, or what is wrong with it. Characters that a URL cannot have as they are, such
 * as a blank, are escaped. */
const char *http_split_url(http_text_t url, http_url_t *out);
void http_free_url(http_url_t *url);

/* The URL that `to` means on the page `from`, from malloc(). It may still be a wrong one. */
char *http_follow(const http_url_t *from, http_text_t to);

/* Adds `text`, with "%20" and the like for all but letters, digits, and "-._~". */
void http_escape(axon_strbuf_t *sb, http_text_t text);

/* Adds `text` with what "%20" and the like stand for, and with `plus` a blank for each "+".
 * Returns whether every "%" was followed by two digits; one that is not stays as it is. */
bool http_unescape(axon_strbuf_t *sb, http_text_t text, bool plus);

/* Adds `path`, which starts with a slash, without its "." and ".." parts. */
void http_put_path(axon_strbuf_t *sb, http_text_t path);

/* --- Messages --- */

/* Where the blank line after the headers ends, or 0 if it is not in `text` yet. `seen` is how
 * much of it was searched before, for the next time. */
size_t http_head_end(http_text_t text, size_t *seen);

/* Adds the headers of `text`, which ends in a blank line, to `sb` in the form above. Returns
 * null, or what is wrong with them. */
const char *http_read_headers(http_text_t text, axon_strbuf_t *sb);

/* Whether `name` can be one of a header (or a method), and `value` its value. */
bool http_is_token(http_text_t name);
bool http_is_value(http_text_t value);

/* The next header of that name in `headers`, from `*at` on. */
bool http_find(http_text_t headers, const char *name, size_t name_len, size_t *at,
               http_text_t *value);

/* Whether a header that is a list, such as Connection, has `word` in it. */
bool http_has_word(http_text_t headers, const char *name, const char *word);

/* How the length of a body is given. */
typedef enum : uint8_t {
    HTTP_NONE,    /* not at all: a request then has none, and a reply ends with the line */
    HTTP_LENGTH,  /* by Content-Length */
    HTTP_CHUNKED, /* by its chunks */
} http_framing_t;

/* Returns null, or why the length cannot be trusted. Of a reply that has both, the chunks
 * count. */
const char *http_framing(http_text_t headers, bool of_request, http_framing_t *out,
                         uint64_t *length);

/* A body in chunks, as far as it was read. Starts as {0}. */
typedef struct {
    enum : uint8_t {
        CHUNK_SIZE,     /* in the digits of a size */
        CHUNK_EXTRA,    /* behind them, until the line ends */
        CHUNK_DATA,     /* `left` bytes of it are still to come */
        CHUNK_DATA_END, /* at the line end after it */
        CHUNK_TRAILER,  /* in the lines after the last chunk */
        CHUNK_DONE,
    } state;
    uint8_t digits;
    uint64_t left;
    size_t line; /* how much came since the last data */
} http_chunks_t;

/*
 * Reads on in buf[0..len) and moves what belongs to the body to its start. Returns how much
 * that is, and sets `used` to how much was read, which is all unless the body ends in it. For
 * something that is no chunk it returns SIZE_MAX.
 */
size_t http_unchunk(http_chunks_t *c, char *buf, size_t len, size_t *used);

/* --- Servers --- */

/* How long a server waits for a client, in ns. Only tests change this. */
typedef struct {
    int64_t idle;   /* without a request */
    int64_t head;   /* from the first byte of a request to the end of its headers */
    int64_t step;   /* for the next part of a body, or until some of an answer is taken */
    int64_t linger; /* for the end of what a client sends that was refused */
    int64_t look;   /* between looks for those who are late */
} http_times_t;

extern http_times_t http_times;

/* --- Encryption --- */

/* A connection, maybe an encrypted one. It stays where it is in memory. */
typedef struct {
    int fd;
    void *tls;       /* the SSL of an encrypted one */
    int err;         /* the errno of the last system call that failed under it */
    bool ended;      /* the other side has finished sending */
    const char *why; /* what else went wrong, when a function here returns -1 */
} http_line_t;

/*
 * Both return 0 or an errno, or -1 with a reason in `why`. When they would have to wait it is
 * EAGAIN, and `events` says for what. `n` is how much was read or sent; 0 bytes read means
 * that the other side has finished.
 */
int http_line_read(http_line_t *line, char *buf, size_t cap, size_t *n, short *events);
int http_line_send(http_line_t *line, const char *ptr, size_t len, size_t *n, short *events);
void http_line_close(http_line_t *line);

/* Starts to encrypt, and checks that it really is `host` who answers. If not, it returns
 * HTTP_BAD_CERTIFICATE with a reason in `why`. */
static constexpr int HTTP_BAD_CERTIFICATE = -2;
int http_line_encrypt(http_line_t *line, const char *host, int64_t deadline);

#endif
