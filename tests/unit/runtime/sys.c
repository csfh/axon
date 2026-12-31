/*
 * tests/unit/runtime/sys.c - Unit tests for runtime/axon_sys.c.
 */

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "test.h"
#include "axon_rt.h"

static bool is_str(axon_str_t s, const char *want) {
    return s.len == (int64_t)strlen(want) && memcmp(s.ptr, want, strlen(want)) == 0;
}

static uint8_t read_file(const char *path, int64_t max, axon_str_t *out) {
    return axon_fs_read(path, (int64_t)strlen(path), max, out);
}

static void test_args(void) {
    char *argv[] = {"prog", "a", "b c", nullptr};
    axon_rt_set_main_args(3, argv);
    axon_list_t *args = axon_os_args(nullptr);
    REQUIRE(args != nullptr);
    REQUIRE(args->len == 2);
    const axon_str_t *items = args->data;
    CHECK(is_str(items[0], "a"));
    CHECK(is_str(items[1], "b c"));
    for (int64_t i = 0; i < args->len; i++) {
        axon_rc_release(items[i].owner);
    }
    axon_rc_release(args->owner);
    axon_rt_set_args(0, nullptr);
    args = axon_os_args(nullptr);
    REQUIRE(args != nullptr);
    CHECK(args->len == 0);
    axon_rc_release(args->owner);
}

static void test_read_limits_and_errors(void) {
    char path[] = "/tmp/axon_sys_XXXXXX";
    int fd = mkstemp(path);
    REQUIRE(fd >= 0);
    REQUIRE(write(fd, "ab\0cd", 5) == 5);
    close(fd);

    axon_str_t s = {0};
    CHECK(read_file(path, -1, &s) == 1);
    CHECK(s.len == 5 && memcmp(s.ptr, "ab\0cd", 5) == 0);
    axon_rc_release(s.owner);
    CHECK(read_file(path, 2, &s) == 1);
    CHECK(is_str(s, "ab"));
    axon_rc_release(s.owner);
    CHECK(read_file(path, 0, &s) == 1);
    CHECK(s.len == 0);
    axon_rc_release(s.owner);
    CHECK(axon_fs_kind(path, (int64_t)strlen(path)) == 1);

    unlink(path);
    CHECK(read_file(path, -1, &s) == 0);
    CHECK(is_str(s, "No such file or directory (os error 2)"));
    axon_rc_release(s.owner);
    /* A path holding NUL names nothing: it is not cut short. */
    CHECK(axon_fs_read("/tmp\0x", 6, -1, &s) == 0);
    axon_rc_release(s.owner);
    CHECK(axon_fs_kind("/tmp\0x", 6) == 0);
    CHECK(axon_fs_kind("/tmp", 4) == 2);
}

static void test_kinds(void) {
    char dir[] = "/tmp/axon_sys_XXXXXX";
    REQUIRE(mkdtemp(dir) != nullptr);
    char path[64];
    snprintf(path, sizeof path, "%s/pipe", dir);
    REQUIRE(mkfifo(path, 0600) == 0);
    CHECK(axon_fs_kind(path, (int64_t)strlen(path)) == 4);
    CHECK(axon_fs_kind("/dev/null", 9) == 5);

    axon_list_t *list = nullptr;
    axon_str_t err = {0};
    REQUIRE(axon_fs_list(dir, (int64_t)strlen(dir), nullptr, &list, &err) == 1);
    REQUIRE(list->len == 1);
    const axon_str_t *items = list->data;
    CHECK(is_str(items[0], "pipe4"));
    axon_rc_release(items[0].owner);
    axon_rc_release(list->owner);
    unlink(path);
    rmdir(dir);
}

/* What comes from stdin or a program has no size to go by. */
static void test_long_input(void) {
    static constexpr int64_t SIZE = 200000;
    static char bytes[SIZE];
    FILE *f = tmpfile();
    REQUIRE(f != nullptr && fwrite(bytes, 1, sizeof bytes, f) == sizeof bytes && fflush(f) == 0);
    int old = dup(STDIN_FILENO);
    REQUIRE(lseek(fileno(f), 0, SEEK_SET) == 0 && dup2(fileno(f), STDIN_FILENO) >= 0);
    axon_str_t text = {0};
    CHECK(axon_io_read(&text) == 1 && text.len == SIZE);
    axon_rc_release(text.owner);
    if (old >= 0) {
        (void)dup2(old, STDIN_FILENO);
        (void)close(old);
    }
    (void)fclose(f);
    static const char command[] = "head\0-c\000200000\0/dev/zero";
    CHECK(axon_os_run(command, sizeof command - 1, "", 0, &text) == 1 && text.len == SIZE);
    axon_rc_release(text.owner);
}

/* Texts of all sizes come whole, from the place that a redirected file is at, and hold no more
 * memory than they need. */
static void test_input_sizes(void) {
    static char bytes[200000];
    for (size_t i = 0; i < sizeof bytes; i++) {
        bytes[i] = (char)('a' + i % 23);
    }
    int saved = dup(STDIN_FILENO);
    REQUIRE(saved >= 0);
    const size_t sizes[] = {0, 1, 4095, 4096, 4097, 65535, 65536, 65537, 69632, 131072, 200000};
    for (size_t k = 0; k < sizeof sizes / sizeof *sizes; k++) {
        for (size_t skip = 0; skip <= sizes[k]; skip += sizes[k] / 2 + 1) {
            char path[] = "/tmp/axon_sys_XXXXXX";
            int fd = mkstemp(path);
            REQUIRE(fd >= 0);
            unlink(path);
            REQUIRE(write(fd, bytes, sizes[k]) == (ssize_t)sizes[k]);
            REQUIRE(lseek(fd, (off_t)skip, SEEK_SET) == (off_t)skip);
            REQUIRE(dup2(fd, STDIN_FILENO) == STDIN_FILENO);
            close(fd);
            size_t before = axon_rt_mem_live();
            axon_str_t text = {0};
            size_t len = sizes[k] - skip;
            CHECK(axon_io_read(&text) == 1 && text.len == (int64_t)len);
            CHECK(len == 0 || memcmp(text.ptr, bytes + skip, len) == 0);
            CHECK(axon_rt_mem_live() - before <= len + len / 4 + 128);
            axon_rc_release(text.owner);
            CHECK(axon_rt_mem_live() == before);
        }
    }
    REQUIRE(dup2(saved, STDIN_FILENO) == STDIN_FILENO);
    close(saved);
}

static void test_find_and_count(void) {
    const char *t = "abcabc";
    CHECK(axon_str_find(t, 6, "ca", 2, 0) == 2);
    CHECK(axon_str_find(t, 6, "abc", 3, 1) == 3);
    CHECK(axon_str_find(t, 6, "abc", 3, 4) == -1);
    CHECK(axon_str_find(t, 6, "", 0, 6) == 6);
    CHECK(axon_str_find(t, 6, "a", 1, 7) == -1);
    CHECK(axon_str_at(t, 6, "ca", 2, 2) == 1 && axon_str_at(t, 6, "ca", 2, 3) == 0);
    CHECK(axon_str_at(t, 6, "abcabc", 6, 0) == 1 && axon_str_at(t, 6, "abcabcd", 7, 0) == 0);
    CHECK(axon_str_at(t, 6, "abcabcd", 7, -1) == 0 && axon_str_at(t, 6, "bcd", 3, 4) == 0);
    CHECK(axon_str_at(t, 6, "", 0, 6) == 1 && axon_str_at(t, 6, "", 0, 7) == 0);
    CHECK(axon_str_at("", 0, "", 0, 0) == 1);
    CHECK(axon_str_find_byte(t, 6, 'c', 3) == 5);
    CHECK(axon_str_find_byte(t, 6, 'c', 6) == -1);
    CHECK(axon_str_find_byte(t, 6, 'a', -4) == 0);
    CHECK(axon_str_find_last_byte(t, 6, 'a', 3) == 0);
    CHECK(axon_str_find_last_byte(t, 6, 'a', 100) == 3);
    CHECK(axon_str_find_last_byte(t, 6, 'c', 2) == -1);
    CHECK(axon_str_find_last_byte(t, 6, 'a', -1) == -1);
    CHECK(axon_str_count_byte(t, 6, 'b', 0, 6) == 2);
    CHECK(axon_str_count_byte(t, 6, 'b', 2, 100) == 1);
    CHECK(axon_str_count_byte(t, 6, 'b', 5, 2) == 0);
}

int main(void) {
    RUN(test_args);
    RUN(test_read_limits_and_errors);
    RUN(test_kinds);
    RUN(test_long_input);
    RUN(test_input_sizes);
    RUN(test_find_and_count);
    return test_failures != 0;
}
