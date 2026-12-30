/*
 * runtime/xo_print.c - Value printing helpers and byte-wise string equality.
 */

#include "xo_internal.h"

#include <pthread.h>
#include <string.h>

/* Serializes concurrent `print` lines across tasks so output lines never interleave. */
static pthread_mutex_t xo_print_mu = PTHREAD_MUTEX_INITIALIZER;

void xo_print_lock(void) {
    pthread_mutex_lock(&xo_print_mu);
}

void xo_print_unlock(void) {
    pthread_mutex_unlock(&xo_print_mu);
}

/* Writes the `n` characters of `text`, and with `line` a newline after them. */
static void write_num(FILE *out, char text[XO_NUM_ROOM + 1], size_t n, bool line) {
    text[n] = '\n';
    (void)fwrite(text, 1, n + line, out);
}

static void write_i64(FILE *out, int64_t val, bool line) {
    char text[XO_NUM_ROOM + 1];
    write_num(out, text, xo_num_i64(text, val), line);
}

static void write_ui64(FILE *out, uint64_t val, bool line) {
    char text[XO_NUM_ROOM + 1];
    write_num(out, text, xo_num_ui64(text, val), line);
}

static void write_float(FILE *out, double val, bool is_f32, bool line) {
    char text[XO_NUM_ROOM + 1];
    write_num(out, text, xo_num_float(text, val, is_f32), line);
}

void xo_fprint_i64(FILE *out, int64_t val) {
    write_i64(out, val, true);
}

void xo_fprint_ui64(FILE *out, uint64_t val) {
    write_ui64(out, val, true);
}

void xo_fprint_f32(FILE *out, float val) {
    write_float(out, (double)val, true, true);
}

void xo_fprint_f64(FILE *out, double val) {
    write_float(out, val, false, true);
}

void xo_fprint_bool(FILE *out, uint8_t val) {
    (void)fwrite((val & 1u) != 0 ? "|\n" : "_\n", 1, 2, out);
}

void xo_write_str(const char *s) {
    if (s != nullptr) {
        fputs(s, xo_out());
    }
}

void xo_write_bytes(const char *ptr, int64_t len) {
    if (ptr != nullptr && len > 0) {
        fwrite(ptr, 1, (size_t)len, xo_out());
    }
}

void xo_write_str_quoted(const char *ptr, int64_t len) {
    FILE *out = xo_out();
    (void)fputc('"', out);
    if (ptr != nullptr && len > 0) {
        /* Up to each character that needs a backslash, and that one with what follows it. */
        int64_t from = 0;
        for (int64_t i = xo_find_escape(ptr, 0, len); i < len; i = xo_find_escape(ptr, i + 1, len)) {
            (void)fwrite(ptr + from, 1, (size_t)(i - from), out);
            (void)fputc('\\', out);
            from = i;
        }
        (void)fwrite(ptr + from, 1, (size_t)(len - from), out);
    }
    (void)fputc('"', out);
}

/* What is rare or short is written to a buffer first. */
static void write_buffer(xo_strbuf_t *sb) {
    (void)fwrite(sb->data, 1, sb->len, xo_out());
    xo_strbuf_destroy(sb);
}

void xo_write_bytes_lit(const char *ptr, int64_t len) {
    xo_strbuf_t sb = {0};
    xo_strbuf_bytes_lit(&sb, ptr, len);
    write_buffer(&sb);
}

void xo_write_locator_lit(const char *ptr, int64_t len) {
    xo_strbuf_t sb = {0};
    xo_strbuf_locator_lit(&sb, ptr, len);
    write_buffer(&sb);
}

void xo_write_duration(int64_t ns) {
    xo_strbuf_t sb = {0};
    xo_strbuf_duration(&sb, ns);
    write_buffer(&sb);
}

void xo_write_i64(int64_t val) {
    write_i64(xo_out(), val, false);
}

void xo_write_ui64(uint64_t val) {
    write_ui64(xo_out(), val, false);
}

void xo_write_f32(float val) {
    write_float(xo_out(), (double)val, true, false);
}

void xo_write_f64(double val) {
    write_float(xo_out(), val, false, false);
}

void xo_write_bool(uint8_t val) {
    fputs((val & 1u) != 0 ? "|" : "_", xo_out());
}

void xo_write_nl(void) {
    fputc('\n', xo_out());
}

void xo_print_i64(int64_t val) {
    xo_print_lock();
    xo_fprint_i64(xo_out(), val);
    xo_print_unlock();
}

void xo_print_ui64(uint64_t val) {
    xo_print_lock();
    xo_fprint_ui64(xo_out(), val);
    xo_print_unlock();
}

void xo_print_f32(float val) {
    xo_print_lock();
    xo_fprint_f32(xo_out(), val);
    xo_print_unlock();
}

void xo_print_f64(double val) {
    xo_print_lock();
    xo_fprint_f64(xo_out(), val);
    xo_print_unlock();
}

void xo_print_bool(uint8_t val) {
    xo_print_lock();
    xo_fprint_bool(xo_out(), val);
    xo_print_unlock();
}

void xo_print_bytes(const char *ptr, int64_t len) {
    xo_print_lock();
    xo_write_bytes(ptr, len);
    xo_write_nl();
    xo_print_unlock();
}

void xo_print_bytes_lit(const char *ptr, int64_t len) {
    xo_print_lock();
    xo_write_bytes_lit(ptr, len);
    xo_write_nl();
    xo_print_unlock();
}

void xo_print_locator_lit(const char *ptr, int64_t len) {
    xo_print_lock();
    xo_write_locator_lit(ptr, len);
    xo_write_nl();
    xo_print_unlock();
}

void xo_print_duration(int64_t ns) {
    xo_print_lock();
    xo_write_duration(ns);
    xo_write_nl();
    xo_print_unlock();
}

bool xo_str_eq(const char *a, int64_t alen, const char *b, int64_t blen) {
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

