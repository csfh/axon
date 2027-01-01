/*
 * runtime/http/site.c - What a website needs besides answers: routes, cookies, and files.
 *
 * A route is a path such as "/users/:id", in which ":id" stands for any one part, and a last
 * part "*" for all that follows.
 */

#if defined(__APPLE__)
#define _DARWIN_C_SOURCE
#else
#define _GNU_SOURCE
#endif

#include "http/http.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "net/net.h"

/* --- Routes --- */

/* The part that starts at *at with a slash, without it. Moves *at behind the part. */
static http_text_t next_part(http_text_t path, size_t *at) {
    size_t from = *at + 1;
    const char *slash = from < path.len ? memchr(path.ptr + from, '/', path.len - from) : nullptr;
    *at = slash != nullptr ? (size_t)(slash - path.ptr) : path.len;
    return (http_text_t){path.ptr + from, *at - from};
}

static bool is_rest(http_text_t route, http_text_t part) {
    return part.len == 1 && part.ptr[0] == '*' && part.ptr + 1 == route.ptr + route.len;
}

/* Whether `path` is one of `route`. If so, `value` is what the part `name` stands for there. */
static bool fits(http_text_t route, http_text_t path, http_text_t name, http_text_t *value) {
    size_t r = 0;
    size_t p = 0;
    while (r < route.len) {
        http_text_t want = next_part(route, &r);
        if (is_rest(route, want)) {
            if (name.len == 1 && name.ptr[0] == '*') {
                size_t from = p < path.len ? p + 1 : p;
                *value = (http_text_t){path.ptr + from, path.len - from};
            }
            return true;
        }
        if (p >= path.len) {
            return false;
        }
        http_text_t got = next_part(path, &p);
        if (want.len > 1 && want.ptr[0] == ':') {
            if (got.len == 0) {
                return false;
            }
            if (want.len - 1 == name.len && memcmp(want.ptr + 1, name.ptr, name.len) == 0) {
                *value = got;
            }
        } else if (want.len != got.len || memcmp(want.ptr, got.ptr, want.len) != 0) {
            return false;
        }
    }
    return p >= path.len;
}

/* Whether a part of `r` before `end` is the same as `part`. */
static bool has_part(http_text_t r, size_t end, http_text_t part) {
    for (size_t at = 0; at < end;) {
        http_text_t other = next_part(r, &at);
        if (at < end && other.len == part.len && memcmp(other.ptr, part.ptr, part.len) == 0) {
            return true;
        }
    }
    return false;
}

/* Which routes are tried first, from low to high: 0 for a plain path, 1 with a ":name" in it, and
 * more with a "*" at the end, the less the more parts come before it. -1 is no route, such as one
 * with a "*" elsewhere or with the same name twice. */
int64_t axon_http_route_rank(const char *route, int64_t len) {
    http_text_t r = http_text(route, len);
    if (r.len == 0 || r.ptr[0] != '/') {
        return -1;
    }
    int64_t rank = 0;
    int64_t parts = 0;
    for (size_t at = 0; at < r.len; parts++) {
        http_text_t part = next_part(r, &at);
        if (is_rest(r, part)) {
            rank = INT64_MAX - parts;
        } else if (part.len > 0 && memchr(part.ptr, '*', part.len) != nullptr) {
            return -1;
        } else if (part.len > 0 && part.ptr[0] == ':') {
            if (part.len == 1 || has_part(r, at, part)) {
                return -1;
            }
            rank = 1;
        }
    }
    return rank;
}

int64_t axon_http_route_fits(const char *route, int64_t len, const char *path, int64_t path_len) {
    http_text_t none = {0};
    return fits(http_text(route, len), http_text(path, path_len), (http_text_t){"", 0}, &none);
}

/* What the part `name` of `route` is in `path`, or an error when the route has none. */
uint8_t axon_http_route_part(const char *route, int64_t len, const char *path, int64_t path_len,
                             const char *name, int64_t name_len, axon_str_t *out) {
    http_text_t value = {0};
    *out = (axon_str_t){0};
    if (len == 0 || !fits(http_text(route, len), http_text(path, path_len),
                          http_text(name, name_len), &value) ||
        value.ptr == nullptr) {
        return 0;
    }
    *out = axon_rc_str(value.ptr, value.len);
    return 1;
}

/* --- Cookies --- */

/* The value of a cookie in the headers of a request, or an error when it is not there. */
uint8_t axon_http_cookie(const char *headers, int64_t len, const char *name, int64_t name_len,
                         axon_str_t *out) {
    http_text_t want = http_text(name, name_len);
    http_text_t line = {0};
    *out = (axon_str_t){0};
    for (size_t at = 0; http_find(http_text(headers, len), "Cookie", 6, &at, &line);) {
        while (line.len > 0) {
            const char *semi = memchr(line.ptr, ';', line.len);
            http_text_t one = {line.ptr, semi != nullptr ? (size_t)(semi - line.ptr) : line.len};
            size_t used = one.len + (semi != nullptr ? 1 : 0);
            line = (http_text_t){line.ptr + used, line.len - used};
            while (one.len > 0 && (one.ptr[0] == ' ' || one.ptr[0] == '\t')) {
                one = (http_text_t){one.ptr + 1, one.len - 1};
            }
            while (one.len > 0 && (one.ptr[one.len - 1] == ' ' || one.ptr[one.len - 1] == '\t')) {
                one.len--;
            }
            if (one.len <= want.len || one.ptr[want.len] != '=' ||
                (want.len > 0 && memcmp(one.ptr, want.ptr, want.len) != 0)) {
                continue;
            }
            http_text_t value = {one.ptr + want.len + 1, one.len - want.len - 1};
            if (value.len >= 2 && value.ptr[0] == '"' && value.ptr[value.len - 1] == '"') {
                value = (http_text_t){value.ptr + 1, value.len - 2};
            }
            axon_strbuf_t sb;
            axon_strbuf_init(&sb);
            (void)http_unescape(&sb, value, false);
            *out = axon_rc_str(sb.data, sb.len);
            axon_strbuf_destroy(&sb);
            return 1;
        }
    }
    return 0;
}

/* The value of a Set-Cookie header. Without `time`, which is negative then, the browser forgets
 * the cookie when it is closed. Scripts do not see it, and other sites do not send it with what
 * they post. */
uint8_t axon_http_set_cookie(const char *name, int64_t name_len, const char *value,
                             int64_t value_len, int64_t time, axon_str_t *out) {
    if (!http_is_token(http_text(name, name_len))) {
        return net_fail(name, (size_t)name_len, "this is no name for a cookie", out);
    }
    axon_strbuf_t sb;
    axon_strbuf_init(&sb);
    axon_strbuf_bytes(&sb, name, name_len);
    axon_strbuf_str(&sb, "=");
    http_escape(&sb, http_text(value, value_len));
    axon_strbuf_str(&sb, "; Path=/; HttpOnly; SameSite=Lax");
    if (time >= 0) {
        axon_strbuf_str(&sb, "; Max-Age=");
        axon_strbuf_i64(&sb, time / 1'000'000'000);
    }
    *out = axon_rc_str(sb.data, sb.len);
    axon_strbuf_destroy(&sb);
    return 1;
}

/* --- Files --- */

/* By the end of the name, in order. What is not here is given as bytes to save. */
static const struct {
    const char *end;
    const char *type;
} TYPES[] = {
    {"avif", "image/avif"},
    {"css", "text/css; charset=utf-8"},
    {"csv", "text/csv; charset=utf-8"},
    {"gif", "image/gif"},
    {"htm", "text/html; charset=utf-8"},
    {"html", "text/html; charset=utf-8"},
    {"ico", "image/x-icon"},
    {"jpeg", "image/jpeg"},
    {"jpg", "image/jpeg"},
    {"js", "text/javascript; charset=utf-8"},
    {"json", "application/json"},
    {"map", "application/json"},
    {"md", "text/markdown; charset=utf-8"},
    {"mjs", "text/javascript; charset=utf-8"},
    {"mp3", "audio/mpeg"},
    {"mp4", "video/mp4"},
    {"ogg", "audio/ogg"},
    {"otf", "font/otf"},
    {"pdf", "application/pdf"},
    {"png", "image/png"},
    {"svg", "image/svg+xml"},
    {"ttf", "font/ttf"},
    {"txt", "text/plain; charset=utf-8"},
    {"wasm", "application/wasm"},
    {"wav", "audio/wav"},
    {"webm", "video/webm"},
    {"webmanifest", "application/manifest+json"},
    {"webp", "image/webp"},
    {"woff", "font/woff"},
    {"woff2", "font/woff2"},
    {"xml", "application/xml"},
    {"zip", "application/zip"},
};

static const char *type_of(const char *path) {
    const char *slash = strrchr(path, '/');
    const char *dot = strrchr(slash != nullptr ? slash : path, '.');
    for (size_t i = 0; dot != nullptr && i < sizeof TYPES / sizeof TYPES[0]; i++) {
        if (http_same(http_text(dot + 1, (int64_t)strlen(dot + 1)), TYPES[i].end,
                      strlen(TYPES[i].end))) {
            return TYPES[i].type;
        }
    }
    return "application/octet-stream";
}

/* Whether somebody may ask for it: no part is empty or starts with a dot, so neither ".." nor
 * ".git" and ".env" can be had. Only ".well-known" is there to be read. */
static bool may_ask(http_text_t rest) {
    static const char KNOWN[] = ".well-known";
    if (rest.len > 0 && memchr(rest.ptr, '\0', rest.len) != nullptr) {
        return false;
    }
    for (size_t from = 0; from < rest.len;) {
        const char *slash = memchr(rest.ptr + from, '/', rest.len - from);
        size_t end = slash != nullptr ? (size_t)(slash - rest.ptr) : rest.len;
        http_text_t part = {rest.ptr + from, end - from};
        bool known = from == 0 && part.len == sizeof KNOWN - 1 &&
                     memcmp(part.ptr, KNOWN, part.len) == 0;
        if (part.len == 0 || (part.ptr[0] == '.' && !known)) {
            return false;
        }
        from = end + 1;
    }
    return true;
}

/* The real path of `rest` in `folder`, from malloc(), or null when there is nothing. Links may
 * only lead to places in the folder. */
static char *find_in(http_text_t folder, http_text_t rest, bool is_folder) {
    char *name = axon_c_string(folder.ptr, (int64_t)folder.len);
    char *root = name != nullptr ? realpath(name, nullptr) : nullptr;
    free(name);
    if (root == nullptr) {
        return nullptr;
    }
    axon_strbuf_t sb;
    axon_strbuf_init(&sb);
    axon_strbuf_str(&sb, root);
    axon_strbuf_str(&sb, "/");
    axon_strbuf_bytes(&sb, rest.ptr, (int64_t)rest.len);
    axon_strbuf_bytes(&sb, is_folder ? "index.html" : "", is_folder ? 11 : 1); /* with its end */
    char *real = realpath(sb.data, nullptr);
    axon_strbuf_destroy(&sb);
    size_t len = strlen(root);
    bool inside = real != nullptr && strncmp(real, root, len) == 0 &&
                  (real[len] == '/' || real[len] == '\0' || len == 1);
    free(root);
    if (!inside) {
        free(real);
        return nullptr;
    }
    return real;
}

/* Whether the list `tags` of an If-None-Match header has `tag`. */
static bool has_tag(http_text_t tags, const char *tag) {
    size_t len = strlen(tag);
    if (tags.len == 1 && tags.ptr[0] == '*') {
        return true;
    }
    for (size_t i = 0; i + len <= tags.len; i++) {
        if (memcmp(tags.ptr + i, tag, len) == 0) {
            return true; /* a tag has its quotes, so this is a whole one */
        }
    }
    return false;
}

static int64_t mtime_of(const struct stat *st) {
#if defined(__APPLE__)
    return (int64_t)st->st_mtimespec.tv_sec * 1'000'000'000 + st->st_mtimespec.tv_nsec;
#else
    return (int64_t)st->st_mtim.tv_sec * 1'000'000'000 + st->st_mtim.tv_nsec;
#endif
}

/*
 * What to answer when `path` of `route`, which ends in "*", is asked of `folder`. It has the form
 * of a reply (see client.c): a status, its headers, and as the body the path of the file, which
 * axon_http_read_file() takes. `tags` is what the browser has of it already.
 */
void axon_http_find_file(const char *folder, int64_t folder_len, const char *route,
                         int64_t route_len, const char *path, int64_t path_len, const char *tags,
                         int64_t tags_len, axon_str_t *out) {
    http_text_t asked = http_text(path, path_len);
    http_text_t rest = {0};
    bool is_folder = asked.len > 0 && asked.ptr[asked.len - 1] == '/';
    char *file = nullptr;
    if (fits(http_text(route, route_len), asked, (http_text_t){"*", 1}, &rest) && may_ask(rest)) {
        file = find_in(http_text(folder, folder_len), rest, is_folder);
    }
    struct stat st;
    int status = 404;
    axon_strbuf_t sb;
    axon_strbuf_init(&sb);
    size_t body = 0;
    if (file != nullptr && stat(file, &st) == 0) {
        if (S_ISDIR(st.st_mode) && !is_folder) {
            /* With the slash, so that links on its page lead into it. */
            status = 301;
            axon_strbuf_str(&sb, "Location: ");
            for (size_t at = 0; at < asked.len;) {
                axon_strbuf_str(&sb, "/");
                http_escape(&sb, next_part(asked, &at));
            }
            axon_strbuf_str(&sb, "/\n");
        } else if (S_ISREG(st.st_mode)) {
            char tag[64];
            (void)snprintf(tag, sizeof tag, "\"%llx-%llx\"", (unsigned long long)mtime_of(&st),
                           (unsigned long long)st.st_size);
            status = has_tag(http_text(tags, tags_len), tag) ? 304 : 200;
            body = status == 200 ? strlen(file) : 0;
            axon_strbuf_bytes(&sb, file, (int64_t)body);
            axon_strbuf_str(&sb, "Content-Type: ");
            axon_strbuf_str(&sb, type_of(file));
            axon_strbuf_str(&sb, "\nETag: ");
            axon_strbuf_str(&sb, tag);
            axon_strbuf_str(&sb, "\nCache-Control: no-cache\nX-Content-Type-Options: nosniff\n");
        }
    }
    free(file);
    char tail[32];
    (void)snprintf(tail, sizeof tail, "%03d %020zu", status, body);
    axon_strbuf_str(&sb, tail);
    *out = axon_rc_str(sb.data, sb.len);
    axon_strbuf_destroy(&sb);
}

/* A large file is mapped and not copied: nothing here looks at it, and when it gets shorter in
 * the meantime only the system notices, which ends the connection. */
uint8_t axon_http_read_file(const char *path, int64_t len, axon_str_t *out) {
    static constexpr off_t MAPPED = 1024 * 1024;
    struct stat st;
    char *cpath = axon_c_string(path, len);
    bool large = cpath != nullptr && stat(cpath, &st) == 0 && st.st_size >= MAPPED;
    free(cpath);
    return large ? axon_fs_map(path, len, out) : axon_fs_read(path, len, -1, out);
}
