/*
 * runtime/axon_strbuf.c - Growable scratch string builder for interpolation.
 */

#include "axon_internal.h"

#include <stdlib.h>
#include <string.h>

/* Whether the text is still in the room of an axon_strbuf_room_t. */
static bool is_in_room(const axon_strbuf_t *sb) {
    return sb->data == (const char *)(sb + 1);
}

[[gnu::noinline]] void axon_strbuf_grow(axon_strbuf_t *sb, size_t extra) {
    if (extra > SIZE_MAX - sb->len) {
        axon_rt_fatal("string buffer size overflow");
    }
    size_t need = sb->len + extra;
    size_t new_cap = sb->cap > 0 ? sb->cap : 64;
    while (new_cap < need) {
        if (new_cap > SIZE_MAX / 2) {
            new_cap = need;
            break;
        }
        new_cap *= 2;
    }
    bool in_room = is_in_room(sb);
    size_t old_cap = in_room ? 0 : sb->cap;
    axon_rt_mem_resize(old_cap, new_cap);
    char *grown = axon_heap_resize(in_room ? nullptr : sb->data, old_cap, new_cap);
    if (grown == nullptr) {
        axon_rt_mem_resize(new_cap, old_cap);
        axon_rt_fatal("out of memory growing string buffer");
    }
    if (in_room) {
        memcpy(grown, sb->data, sb->len);
    }
    sb->data = grown;
    sb->cap = new_cap;
}

static void strbuf_release_buf(axon_strbuf_t *sb) {
    size_t old_cap = is_in_room(sb) ? 0 : sb->cap;
    if (old_cap > 0) {
        axon_heap_free(sb->data, old_cap);
        axon_rt_mem_release(old_cap);
    }
    sb->data = nullptr;
    sb->len = 0;
    sb->cap = 0;
}

void axon_strbuf_init(axon_strbuf_t *sb) {
    if (sb == nullptr) {
        axon_rt_fatal("axon_strbuf_init called with NULL buffer");
    }
    sb->data = nullptr;
    sb->len = 0;
    sb->cap = 0;
}

/* Most texts are short, and copied by two parts that may overlap. */
static inline void copy_text(char *to, const char *from, size_t n) {
    if (n > 16) {
        memcpy(to, from, n);
    } else if (n >= 8) {
        uint64_t head;
        uint64_t tail;
        memcpy(&head, from, sizeof head);
        memcpy(&tail, from + n - sizeof tail, sizeof tail);
        memcpy(to, &head, sizeof head);
        memcpy(to + n - sizeof tail, &tail, sizeof tail);
    } else if (n >= 4) {
        uint32_t head;
        uint32_t tail;
        memcpy(&head, from, sizeof head);
        memcpy(&tail, from + n - sizeof tail, sizeof tail);
        memcpy(to, &head, sizeof head);
        memcpy(to + n - sizeof tail, &tail, sizeof tail);
    } else if (n > 0) {
        char middle = from[n / 2];
        char last = from[n - 1];
        to[0] = from[0];
        to[n / 2] = middle;
        to[n - 1] = last;
    }
}

void axon_strbuf_bytes(axon_strbuf_t *sb, const char *ptr, int64_t len) {
    if (sb == nullptr || ptr == nullptr || len <= 0) {
        return;
    }
    size_t n = (size_t)len;
    copy_text(axon_strbuf_room(sb, n), ptr, n);
    sb->len += n;
}

void axon_strbuf_str(axon_strbuf_t *sb, const char *s) {
    if (sb == nullptr || s == nullptr) {
        return;
    }
    axon_strbuf_bytes(sb, s, (int64_t)strlen(s));
}

void axon_strbuf_str_quoted(axon_strbuf_t *sb, const char *ptr, int64_t len) {
    if (sb == nullptr) {
        return;
    }
    len = ptr != nullptr && len > 0 ? len : 0;
    int64_t first = axon_find_escape(ptr, 0, len);
    if (first == len) {
        size_t n = (size_t)len;
        char *to = axon_strbuf_room(sb, n + 2);
        to[0] = '"';
        copy_text(to + 1, ptr, n);
        to[n + 1] = '"';
        sb->len += n + 2;
        return;
    }
    axon_strbuf_bytes(sb, "\"", 1);
    /* Up to each character that needs a backslash, and that one with what follows it. */
    int64_t from = 0;
    for (int64_t i = first; i < len; i = axon_find_escape(ptr, i + 1, len)) {
        axon_strbuf_bytes(sb, ptr + from, i - from);
        axon_strbuf_bytes(sb, "\\", 1);
        from = i;
    }
    axon_strbuf_bytes(sb, ptr + from, len - from);
    axon_strbuf_bytes(sb, "\"", 1);
}

static void strbuf_prefixed_escaped(axon_strbuf_t *sb, char prefix, const char *ptr, int64_t len) {
    if (sb == nullptr) {
        return;
    }
    char head[2] = {prefix, '"'};
    axon_strbuf_bytes(sb, head, 2);
    if (ptr != nullptr && len > 0) {
        static const char hex[] = "0123456789abcdef";
        int64_t from = 0; /* what is not written yet */
        for (int64_t i = 0; i < len; i++) {
            unsigned char c = (unsigned char)ptr[i];
            if (c >= 0x20 && c <= 0x7e && c != '"' && c != '\\') {
                continue;
            }
            axon_strbuf_bytes(sb, ptr + from, i - from);
            from = i + 1;
            bool plain = c == '"' || c == '\\';
            char esc[4] = {'\\', plain ? (char)c : 'x', hex[c >> 4], hex[c & 15]};
            axon_strbuf_bytes(sb, esc, plain ? 2 : 4);
        }
        axon_strbuf_bytes(sb, ptr + from, len - from);
    }
    axon_strbuf_bytes(sb, "\"", 1);
}

void axon_strbuf_bytes_lit(axon_strbuf_t *sb, const char *ptr, int64_t len) {
    strbuf_prefixed_escaped(sb, 'b', ptr, len);
}

void axon_strbuf_locator_lit(axon_strbuf_t *sb, const char *ptr, int64_t len) {
    strbuf_prefixed_escaped(sb, 'p', ptr, len);
}

void axon_strbuf_duration(axon_strbuf_t *sb, int64_t ns) {
    if (sb == nullptr) {
        return;
    }
    if (ns == 0) {
        axon_strbuf_bytes(sb, "0s", 2);
        return;
    }
    static const struct {
        uint64_t ns;
        const char *name;
    } units[] = {
        {UINT64_C(3600000000000), "h"}, {UINT64_C(60000000000), "m"}, {UINT64_C(1000000000), "s"},
        {UINT64_C(1000000), "ms"},      {UINT64_C(1000), "us"},       {1, "ns"},
    };
    uint64_t mag = ns < 0 ? -(uint64_t)ns : (uint64_t)ns;
    size_t u = 0;
    while (mag % units[u].ns != 0) {
        u++;
    }
    axon_strbuf_bytes(sb, "-", ns < 0 ? 1 : 0);
    axon_strbuf_ui64(sb, mag / units[u].ns);
    axon_strbuf_str(sb, units[u].name);
}

/* Room for as much as a number may take would make short texts grow for nothing. */
void axon_strbuf_i64(axon_strbuf_t *sb, int64_t val) {
    sb->len += axon_num_i64(axon_strbuf_room(sb, AXON_NUM_ROOM), val);
}

void axon_strbuf_ui64(axon_strbuf_t *sb, uint64_t val) {
    sb->len += axon_num_ui64(axon_strbuf_room(sb, AXON_NUM_ROOM), val);
}

void axon_strbuf_f32(axon_strbuf_t *sb, float val) {
    sb->len += axon_num_float(axon_strbuf_room(sb, AXON_NUM_ROOM), (double)val, true);
}

void axon_strbuf_f64(axon_strbuf_t *sb, double val) {
    sb->len += axon_num_float(axon_strbuf_room(sb, AXON_NUM_ROOM), val, false);
}

void axon_strbuf_bool(axon_strbuf_t *sb, uint8_t val) {
    axon_strbuf_bytes(sb, (val & 1u) != 0 ? "|" : "_", 1);
}

char *axon_strbuf_finish_region(axon_strbuf_t *sb, axon_region_t *r, int64_t *out_len) {
    if (sb == nullptr || out_len == nullptr) {
        axon_rt_fatal("invalid arguments to axon_strbuf_finish_region");
    }
    if (sb->len == 0) {
        strbuf_release_buf(sb);
        *out_len = 0;
        return nullptr;
    }
    size_t len = sb->len;
    char *out = axon_region_alloc(r, len, 1);
    memcpy(out, sb->data, len);
    strbuf_release_buf(sb);
    *out_len = (int64_t)len;
    return out;
}

char *axon_strbuf_finish_rc(axon_strbuf_t *sb, int64_t *out_len) {
    if (sb == nullptr || out_len == nullptr) {
        axon_rt_fatal("invalid arguments to axon_strbuf_finish_rc");
    }
    if (sb->len == 0) {
        strbuf_release_buf(sb);
        *out_len = 0;
        return nullptr;
    }
    size_t len = sb->len;
    char *out = axon_rc_alloc(len, 1, nullptr);
    memcpy(out, sb->data, len);
    strbuf_release_buf(sb);
    *out_len = (int64_t)len;
    return out;
}

char *axon_strbuf_finish_append(const char *a, int64_t alen, void *owner, uint8_t takes,
                                axon_strbuf_t *sb, int64_t *out_len) {
    char *out = axon_str_append(a, alen, owner, takes, sb->data, (int64_t)sb->len, out_len);
    strbuf_release_buf(sb);
    return out;
}

void axon_strbuf_eprint_destroy(axon_strbuf_t *sb) {
    if (sb == nullptr) {
        return;
    }
    axon_print_lock();
    fflush(stdout);
    fputs("axon runtime: unhandled error: ", stderr);
    if (sb->data != nullptr && sb->len > 0) {
        (void)fwrite(sb->data, 1, sb->len, stderr);
    }
    fputc('\n', stderr);
    fflush(stderr);
    axon_print_unlock();
    strbuf_release_buf(sb);
}

void axon_strbuf_print_destroy(axon_strbuf_t *sb) {
    axon_print_bytes(sb->data, (int64_t)sb->len);
    strbuf_release_buf(sb);
}

void axon_strbuf_destroy(axon_strbuf_t *sb) {
    if (sb == nullptr) {
        return;
    }
    strbuf_release_buf(sb);
}
