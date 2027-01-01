/*
 * runtime/http/url.c - Taking URLs apart (see http.h).
 */

#define _GNU_SOURCE

#include "http/http.h"

#include <stdlib.h>
#include <string.h>

static constexpr size_t MAX_URL = 1024 * 1024;

static bool is_plain(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
           c == '-' || c == '.' || c == '_' || c == '~';
}

static char lower(char c) {
    return c >= 'A' && c <= 'Z' ? (char)(c + ('a' - 'A')) : c;
}

static void put_escaped(axon_strbuf_t *sb, unsigned char c) {
    static const char HEX[] = "0123456789ABCDEF";
    char three[3] = {'%', HEX[c >> 4], HEX[c & 15]};
    axon_strbuf_bytes(sb, three, 3);
}

static int hex_digit(char c) {
    c = lower(c);
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

bool http_unescape(axon_strbuf_t *sb, http_text_t text, bool plus) {
    bool ok = true;
    char *to = axon_strbuf_room(sb, text.len);
    for (size_t i = 0; i < text.len; i++) {
        char c = text.ptr[i];
        int high = c == '%' && text.len - i > 2 ? hex_digit(text.ptr[i + 1]) : -1;
        int low = high >= 0 ? hex_digit(text.ptr[i + 2]) : -1;
        if (low >= 0) {
            c = (char)(high * 16 + low);
            i += 2;
        } else if (c == '%') {
            ok = false;
        } else if (c == '+' && plus) {
            c = ' ';
        }
        *to++ = c;
        sb->len++;
    }
    return ok;
}

void http_escape(axon_strbuf_t *sb, http_text_t text) {
    for (size_t i = 0; i < text.len;) {
        size_t start = i;
        while (i < text.len && is_plain((unsigned char)text.ptr[i])) {
            i++;
        }
        if (i > start) {
            axon_strbuf_bytes(sb, text.ptr + start, i - start);
        } else {
            put_escaped(sb, (unsigned char)text.ptr[i++]);
        }
    }
}

/* How long the scheme with its "://" is, or 0. */
static size_t scheme_of(http_text_t url, bool *tls) {
    size_t n = url.len >= 8 && http_same((http_text_t){url.ptr, 8}, "https://", 8)  ? 8
               : url.len >= 7 && http_same((http_text_t){url.ptr, 7}, "http://", 7) ? 7
                                                                                    : 0;
    *tls = n == 8;
    return n;
}

static size_t find_any(http_text_t text, size_t from, const char *any) {
    size_t i = from;
    while (i < text.len && (text.ptr[i] == '\0' || strchr(any, text.ptr[i]) == nullptr)) {
        i++;
    }
    return i;
}

/* Takes "host", "host:80", or "[::1]:80" apart. */
static const char *split_authority(http_text_t a, http_text_t *host, uint32_t *port, bool *six) {
    if (memchr(a.ptr, '@', a.len) != nullptr) {
        return "a URL cannot have a name or a password in it: send an Authorization header";
    }
    size_t end = 0;
    *six = a.len > 0 && a.ptr[0] == '[';
    if (*six) {
        end = find_any(a, 1, "]");
        *host = (http_text_t){a.ptr + 1, end - 1};
        for (size_t i = 0; i < host->len; i++) {
            if (memchr("0123456789abcdefABCDEF:.", host->ptr[i], 24) == nullptr) {
                return "this has no valid host";
            }
        }
        if (end == a.len) {
            return "this has no valid host";
        }
        end++;
    } else {
        end = find_any(a, 0, ":");
        *host = (http_text_t){a.ptr, end};
        for (size_t i = 0; i < end; i++) {
            if ((unsigned char)a.ptr[i] >= 0x80) {
                return "a host with letters other than a to z has to be written in its xn-- form";
            }
            if (!is_plain((unsigned char)a.ptr[i]) || a.ptr[i] == '~') {
                return "this has no valid host";
            }
        }
    }
    if (host->len == 0) {
        return "this has no host";
    }
    if (host->len > 255) {
        return "this has no valid host";
    }
    if (end == a.len) {
        return nullptr;
    }
    uint32_t n = 0;
    bool ok = a.ptr[end] == ':';
    for (size_t i = end + 1; i < a.len && ok; i++) {
        ok = a.ptr[i] >= '0' && a.ptr[i] <= '9';
        n = n * 10 + (uint32_t)(a.ptr[i] - '0');
        ok = ok && n <= 65535;
    }
    if (!ok || (end + 1 < a.len && n == 0)) {
        return "a port is a number from 1 to 65535";
    }
    *port = n != 0 ? n : *port;
    return nullptr;
}

const char *http_split_url(http_text_t url, http_url_t *out) {
    *out = (http_url_t){0};
    size_t at = scheme_of(url, &out->tls);
    if (at == 0) {
        return "a URL starts with http:// or https://";
    }
    if (url.len > MAX_URL) {
        return "this URL is longer than 1 MB";
    }
    for (size_t i = 0; i < url.len; i++) {
        if ((unsigned char)url.ptr[i] < 0x20 || url.ptr[i] == 0x7f) {
            return "a URL cannot have line breaks or other control characters in it";
        }
    }
    size_t path = find_any(url, at, "/?#");
    http_text_t host = {0};
    uint32_t usual = out->tls ? 443 : 80;
    uint32_t port = usual;
    bool six = false;
    const char *why =
        split_authority((http_text_t){url.ptr + at, path - at}, &host, &port, &six);
    if (why != nullptr) {
        return why;
    }

    /* The host, the port, the authority, and the target, each with a NUL at its end. */
    axon_strbuf_t sb;
    axon_strbuf_init(&sb);
    char *lowered = axon_strbuf_room(&sb, host.len + 1);
    for (size_t i = 0; i < host.len; i++) {
        lowered[i] = lower(host.ptr[i]);
    }
    lowered[host.len] = '\0';
    sb.len += host.len + 1;
    size_t port_at = sb.len;
    axon_strbuf_ui64(&sb, port);
    axon_strbuf_bytes(&sb, "\0", 1);
    size_t authority_at = sb.len;
    axon_strbuf_str(&sb, six ? "[" : "");
    (void)axon_strbuf_room(&sb, host.len);
    axon_strbuf_bytes(&sb, sb.data, (int64_t)host.len);
    axon_strbuf_str(&sb, six ? "]" : "");
    if (port != usual) {
        axon_strbuf_str(&sb, ":");
        axon_strbuf_ui64(&sb, port);
    }
    axon_strbuf_bytes(&sb, "\0", 1);
    size_t target_at = sb.len;
    size_t end = find_any(url, path, "#");
    if (path == end || url.ptr[path] != '/') {
        axon_strbuf_str(&sb, "/");
    }
    for (size_t i = path; i < end; i++) {
        unsigned char c = (unsigned char)url.ptr[i];
        if (c <= ' ' || c >= 0x7f || strchr("\"<>\\^`{|}", c) != nullptr) {
            put_escaped(&sb, c);
        } else {
            axon_strbuf_bytes(&sb, url.ptr + i, 1);
        }
    }
    axon_strbuf_bytes(&sb, "\0", 1);
    char *memory = malloc(sb.len);
    if (memory == nullptr) {
        axon_rt_fatal("out of memory");
    }
    memcpy(memory, sb.data, sb.len);
    axon_strbuf_destroy(&sb);
    out->memory = memory;
    out->host = memory;
    out->port = memory + port_at;
    out->authority = memory + authority_at;
    out->target = memory + target_at;
    return nullptr;
}

void http_free_url(http_url_t *url) {
    free(url->memory);
    *url = (http_url_t){0};
}

void http_put_path(axon_strbuf_t *sb, http_text_t path) {
    size_t root = sb->len;
    size_t i = 0;
    while (i < path.len) {
        /* From a slash to before the next one. */
        size_t end = i + 1;
        while (end < path.len && path.ptr[end] != '/') {
            end++;
        }
        http_text_t part = {path.ptr + i + 1, end - i - 1};
        bool here = part.len == 1 && part.ptr[0] == '.';
        bool up = part.len == 2 && part.ptr[0] == '.' && part.ptr[1] == '.';
        if (up) {
            while (sb->len > root && sb->data[--sb->len] != '/') {
            }
        }
        if (!here && !up) {
            axon_strbuf_bytes(sb, path.ptr + i, (int64_t)(end - i));
        } else if (end == path.len) {
            axon_strbuf_str(sb, "/");
        }
        i = end;
    }
}

char *http_follow(const http_url_t *from, http_text_t to) {
    axon_strbuf_t sb;
    axon_strbuf_init(&sb);
    /* Whether it has a scheme: "mailto:x" has one, and "a/b:c" does not. */
    size_t colon = find_any(to, 0, ":/?#");
    if (colon > 0 && colon < to.len && to.ptr[colon] == ':') {
        axon_strbuf_bytes(&sb, to.ptr, (int64_t)to.len);
    } else {
        axon_strbuf_str(&sb, from->tls ? "https:" : "http:");
        if (to.len >= 2 && to.ptr[0] == '/' && to.ptr[1] == '/') {
            axon_strbuf_bytes(&sb, to.ptr, (int64_t)to.len);
        } else {
            axon_strbuf_str(&sb, "//");
            axon_strbuf_str(&sb, from->authority);
            http_text_t old = {from->target, strlen(from->target)};
            size_t old_path = find_any(old, 0, "?");
            size_t path = find_any(to, 0, "?#");
            if (path == 0) {
                /* Only another query, or not even that. */
                bool query = to.len > 0 && to.ptr[0] == '?';
                axon_strbuf_bytes(&sb, old.ptr, (int64_t)(query ? old_path : old.len));
            } else if (to.ptr[0] == '/') {
                http_put_path(&sb, (http_text_t){to.ptr, path});
            } else {
                while (old_path > 0 && old.ptr[old_path - 1] != '/') {
                    old_path--;
                }
                axon_strbuf_t whole;
                axon_strbuf_init(&whole);
                axon_strbuf_bytes(&whole, old.ptr, (int64_t)old_path);
                axon_strbuf_bytes(&whole, to.ptr, (int64_t)path);
                http_put_path(&sb, (http_text_t){whole.data, whole.len});
                axon_strbuf_destroy(&whole);
            }
            axon_strbuf_bytes(&sb, to.ptr + path, (int64_t)(to.len - path));
        }
    }
    char *url = strndup(sb.data != nullptr ? sb.data : "", sb.len);
    if (url == nullptr) {
        axon_rt_fatal("out of memory");
    }
    axon_strbuf_destroy(&sb);
    return url;
}
