/*
 * runtime/axon_print.c - Value printing helpers and byte-wise string equality.
 */

#define _GNU_SOURCE /* flockfile */
#include "axon_internal.h"

#include <string.h>

/* So that lines of tasks, on stdout and stderr, never end up in one another. */
void axon_print_lock(void) {
    flockfile(stdout);
}

void axon_print_unlock(void) {
    funlockfile(stdout);
}

/* Writes a text and a newline after it, and nothing of another task in between. */
static void print_line(const char *ptr, size_t len) {
    bool locked = axon_out_lock();
    char *room = axon_out_room(len + 1);
    if (room != nullptr) {
        axon_copy_text(room, ptr, len);
        room[len] = '\n';
        axon_out_add(len + 1);
    } else {
        axon_write_bytes(ptr, (int64_t)len);
        axon_write_nl();
    }
    axon_out_unlock(locked);
}

/* A number is made right where it is written from, if that has room, or else in `text`. */
typedef struct num_line_t {
    char *at;
    bool locked;
    char text[AXON_NUM_ROOM + 1];
} num_line_t;

static inline char *start_num(num_line_t *line) {
    line->locked = axon_out_lock();
    char *room = axon_out_room(sizeof line->text);
    line->at = room != nullptr ? room : line->text;
    return line->at;
}

/* Prints the `n` characters that are now where start_num() said. */
static inline void print_num(num_line_t *line, size_t n) {
    line->at[n] = '\n';
    if (line->at != line->text) {
        axon_out_add(n + 1);
    } else {
        (void)fwrite(line->text, 1, n + 1, axon_out());
    }
    axon_out_unlock(line->locked);
}

void axon_write_bytes(const char *ptr, int64_t len) {
    if (ptr != nullptr && len > 0) {
        fwrite(ptr, 1, (size_t)len, axon_out());
    }
}

/* What is rare or short is written to a buffer first. */
static void write_buffer(axon_strbuf_t *sb) {
    (void)fwrite(sb->data, 1, sb->len, axon_out());
    axon_strbuf_destroy(sb);
}

void axon_write_bytes_lit(const char *ptr, int64_t len) {
    axon_strbuf_t sb = {0};
    axon_strbuf_bytes_lit(&sb, ptr, len);
    write_buffer(&sb);
}

void axon_write_locator_lit(const char *ptr, int64_t len) {
    axon_strbuf_t sb = {0};
    axon_strbuf_locator_lit(&sb, ptr, len);
    write_buffer(&sb);
}

void axon_write_duration(int64_t ns) {
    axon_strbuf_t sb = {0};
    axon_strbuf_duration(&sb, ns);
    write_buffer(&sb);
}

void axon_write_nl(void) {
    fputc('\n', axon_out());
}

void axon_print_i64(int64_t val) {
    num_line_t line;
    print_num(&line, axon_num_i64(start_num(&line), val));
}

void axon_print_ui64(uint64_t val) {
    num_line_t line;
    print_num(&line, axon_num_ui64(start_num(&line), val));
}

void axon_print_f32(float val) {
    num_line_t line;
    print_num(&line, axon_num_float(start_num(&line), (double)val, true));
}

void axon_print_f64(double val) {
    num_line_t line;
    print_num(&line, axon_num_float(start_num(&line), val, false));
}

void axon_print_bool(uint8_t val) {
    print_line((val & 1u) != 0 ? "|" : "_", 1);
}

void axon_print_bytes(const char *ptr, int64_t len) {
    print_line(ptr, ptr != nullptr && len > 0 ? (size_t)len : 0);
}

void axon_print_bytes_lit(const char *ptr, int64_t len) {
    axon_print_lock();
    axon_write_bytes_lit(ptr, len);
    axon_write_nl();
    axon_print_unlock();
}

void axon_print_locator_lit(const char *ptr, int64_t len) {
    axon_print_lock();
    axon_write_locator_lit(ptr, len);
    axon_write_nl();
    axon_print_unlock();
}

void axon_print_duration(int64_t ns) {
    axon_print_lock();
    axon_write_duration(ns);
    axon_write_nl();
    axon_print_unlock();
}

bool axon_str_eq(const char *a, int64_t alen, const char *b, int64_t blen) {
    if (alen != blen) {
        return false;
    }
    if (alen <= 0) {
        return true;
    }
    if (a == nullptr || b == nullptr) {
        return false;
    }
    return memcmp(a, b, (size_t)alen) == 0;
}

