/*
 * runtime/axon_print.c - Value printing helpers and byte-wise string equality.
 */

#include "axon_internal.h"

#include <pthread.h>
#include <string.h>

/* Serializes concurrent `print` lines across tasks so output lines never interleave. */
static pthread_mutex_t axon_print_mu = PTHREAD_MUTEX_INITIALIZER;

void axon_print_lock(void) {
    pthread_mutex_lock(&axon_print_mu);
}

void axon_print_unlock(void) {
    pthread_mutex_unlock(&axon_print_mu);
}

/* Writes the `n` characters of `text`, and a newline after them. */
static void print_num(FILE *out, char text[AXON_NUM_ROOM + 1], size_t n) {
    text[n] = '\n';
    (void)fwrite(text, 1, n + 1, out);
}

void axon_fprint_i64(FILE *out, int64_t val) {
    char text[AXON_NUM_ROOM + 1];
    print_num(out, text, axon_num_i64(text, val));
}

void axon_fprint_ui64(FILE *out, uint64_t val) {
    char text[AXON_NUM_ROOM + 1];
    print_num(out, text, axon_num_ui64(text, val));
}

void axon_fprint_f32(FILE *out, float val) {
    char text[AXON_NUM_ROOM + 1];
    print_num(out, text, axon_num_float(text, (double)val, true));
}

void axon_fprint_f64(FILE *out, double val) {
    char text[AXON_NUM_ROOM + 1];
    print_num(out, text, axon_num_float(text, val, false));
}

void axon_fprint_bool(FILE *out, uint8_t val) {
    (void)fwrite((val & 1u) != 0 ? "|\n" : "_\n", 1, 2, out);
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
    axon_print_lock();
    axon_fprint_i64(axon_out(), val);
    axon_print_unlock();
}

void axon_print_ui64(uint64_t val) {
    axon_print_lock();
    axon_fprint_ui64(axon_out(), val);
    axon_print_unlock();
}

void axon_print_f32(float val) {
    axon_print_lock();
    axon_fprint_f32(axon_out(), val);
    axon_print_unlock();
}

void axon_print_f64(double val) {
    axon_print_lock();
    axon_fprint_f64(axon_out(), val);
    axon_print_unlock();
}

void axon_print_bool(uint8_t val) {
    axon_print_lock();
    axon_fprint_bool(axon_out(), val);
    axon_print_unlock();
}

void axon_print_bytes(const char *ptr, int64_t len) {
    axon_print_lock();
    axon_write_bytes(ptr, len);
    axon_write_nl();
    axon_print_unlock();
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

