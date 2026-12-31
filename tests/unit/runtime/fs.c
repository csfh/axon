/*
 * tests/unit/runtime/fs.c - Unit tests for runtime/axon_fs.c.
 *
 * All of it happens in a directory of its own in /tmp.
 */

#include <fcntl.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>

#include "test.h"
#include "axon_internal.h"

static char top[] = "/tmp/axon_fs_XXXXXX";

/* `top`/`name`, in one of a few buffers that are used in turn. */
static const char *at(const char *name) {
    static char bufs[4][256];
    static unsigned next;
    char *buf = bufs[next++ % 4];
    snprintf(buf, sizeof bufs[0], "%s/%s", top, name);
    return buf;
}

typedef uint8_t (*one_path_t)(const char *, int64_t, axon_str_t *);
typedef uint8_t (*two_strs_t)(const char *, int64_t, const char *, int64_t, axon_str_t *);

/* True if the result is `want`: null for no error, and else the error without `top`/. */
static bool gives(uint8_t ok, axon_str_t err, const char *want) {
    size_t skip = strlen(top) + 1;
    bool same = want == nullptr ? ok == 1 && err.len == 0 && err.owner == nullptr
                                : ok == 0 && err.len == (int64_t)(skip + strlen(want)) &&
                                      memcmp(err.ptr + skip, want, strlen(want)) == 0;
    if (!same) {
        fprintf(stderr, "  got %d '%.*s'\n", ok, (int)err.len, err.ptr != nullptr ? err.ptr : "");
    }
    axon_rc_release(err.owner);
    return same;
}

static bool one(one_path_t f, const char *path, const char *want) {
    axon_str_t err = {0};
    uint8_t ok = f(path, (int64_t)strlen(path), &err);
    return gives(ok, err, want);
}

static bool two(two_strs_t f, const char *a, const char *b, const char *want) {
    axon_str_t err = {0};
    uint8_t ok = f(a, (int64_t)strlen(a), b, (int64_t)strlen(b), &err);
    return gives(ok, err, want);
}

static bool holds(const char *path, const char *want) {
    axon_str_t s = {0};
    bool same = axon_fs_read(path, (int64_t)strlen(path), -1, &s) == 1 &&
                s.len == (int64_t)strlen(want) &&
                (s.len == 0 || memcmp(s.ptr, want, strlen(want)) == 0);
    axon_rc_release(s.owner);
    return same;
}

static bool there(const char *path) {
    struct stat st;
    return lstat(path, &st) == 0;
}

static mode_t mode_of(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 ? st.st_mode & 07777 : 0;
}

static void test_write_and_append(void) {
    CHECK(two(axon_fs_write, at("f"), "a longer text", nullptr));
    CHECK(two(axon_fs_write, at("f"), "short", nullptr));
    CHECK(two(axon_fs_append, at("f"), "er", nullptr));
    CHECK(holds(at("f"), "shorter"));
    CHECK(two(axon_fs_write, at("f"), "", nullptr));
    CHECK(holds(at("f"), ""));
    CHECK(two(axon_fs_write, at("no/f"), "x", "no/f: No such file or directory (os error 2)"));

    /* More than one write() takes, with bytes of all kinds. */
    static constexpr size_t SIZE = 3'000'000;
    char *big = malloc(SIZE);
    REQUIRE(big != nullptr);
    for (size_t i = 0; i < SIZE; i++) {
        big[i] = (char)(i * 7 % 256);
    }
    axon_str_t s = {0};
    CHECK(axon_fs_write(at("big"), (int64_t)strlen(at("big")), big, SIZE, &s) == 1);
    CHECK(two(axon_fs_copy, at("big"), at("big2"), nullptr));
    CHECK(axon_fs_read(at("big2"), (int64_t)strlen(at("big2")), -1, &s) == 1);
    CHECK(s.len == (int64_t)SIZE && memcmp(s.ptr, big, SIZE) == 0);
    axon_rc_release(s.owner);
    free(big);

    /* The disk being full is an error, and so is a path with a NUL in it. */
    axon_str_t err = {0};
    CHECK(axon_fs_write("/dev/full", 9, "x", 1, &err) == 0);
    CHECK(err.len > 0 && memcmp(err.ptr, "/dev/full: No space", 19) == 0);
    axon_rc_release(err.owner);
    CHECK(axon_fs_write("/tmp\0x", 6, "x", 1, &err) == 0);
    axon_rc_release(err.owner);
}

static void test_make_dir(void) {
    CHECK(one(axon_fs_make_dir, at("d1/d2//d3/"), nullptr));
    CHECK(one(axon_fs_make_dir, at("d1/d2/d3"), nullptr));
    CHECK(axon_fs_kind(at("d1/d2/d3"), (int64_t)strlen(at("d1/d2/d3"))) == 2);
    CHECK(one(axon_fs_make_dir, "/", nullptr));
    CHECK(two(axon_fs_write, at("d1/f"), "", nullptr));
    CHECK(one(axon_fs_make_dir, at("d1/f"), "d1/f: File exists (os error 17)"));
    CHECK(one(axon_fs_make_dir, at("d1/f/x/y"), "d1/f/x/y: Not a directory (os error 20)"));
    /* The error is about the one that could not be made. */
    REQUIRE(symlink("nowhere", at("d1/dangling")) == 0);
    CHECK(one(axon_fs_make_dir, at("d1/dangling/x"), "d1/dangling: File exists (os error 17)"));
    axon_str_t err = {0};
    CHECK(axon_fs_make_dir("", 0, &err) == 0);
    axon_rc_release(err.owner);
}

static void test_copy(void) {
    CHECK(two(axon_fs_write, at("from"), "text", nullptr));
    REQUIRE(chmod(at("from"), 0751) == 0);
    CHECK(two(axon_fs_copy, at("from"), at("to"), nullptr));
    CHECK(holds(at("to"), "text"));
    CHECK(mode_of(at("to")) == 0751);
    /* Over a longer one, that has other permissions. */
    CHECK(two(axon_fs_write, at("to"), "a longer text", nullptr));
    REQUIRE(chmod(at("to"), 0600) == 0);
    CHECK(two(axon_fs_copy, at("from"), at("to"), nullptr));
    CHECK(holds(at("to"), "text"));
    CHECK(mode_of(at("to")) == 0751);
    /* One that may only be read. */
    REQUIRE(chmod(at("from"), 0444) == 0);
    CHECK(two(axon_fs_copy, at("from"), at("read_only"), nullptr));
    CHECK(holds(at("read_only"), "text"));
    REQUIRE(chmod(at("from"), 0644) == 0);

    /* To itself, by three names. */
    REQUIRE(symlink("from", at("soft")) == 0);
    REQUIRE(link(at("from"), at("hard")) == 0);
    CHECK(two(axon_fs_copy, at("from"), at("from"), nullptr));
    CHECK(two(axon_fs_copy, at("from"), at("soft"), nullptr));
    CHECK(two(axon_fs_copy, at("hard"), at("from"), nullptr));
    CHECK(holds(at("from"), "text"));

    /* Files of /proc say that they are empty. */
    CHECK(two(axon_fs_copy, "/proc/self/status", at("status"), nullptr));
    CHECK(axon_fs_kind(at("status"), (int64_t)strlen(at("status"))) == 1);
    CHECK(!holds(at("status"), ""));
    axon_str_t err = {0};
    CHECK(axon_fs_copy(at("from"), (int64_t)strlen(at("from")), "/dev/full", 9, &err) == 0);
    CHECK(err.len > 0 && memcmp(err.ptr, "/dev/full: No space", 19) == 0);
    axon_rc_release(err.owner);
}

static void test_rename_and_remove(void) {
    CHECK(two(axon_fs_write, at("r1"), "1", nullptr));
    CHECK(two(axon_fs_write, at("r2"), "2", nullptr));
    CHECK(two(axon_fs_rename, at("r1"), at("r2"), nullptr));
    CHECK(!there(at("r1")) && holds(at("r2"), "1"));
    char want[512];
    snprintf(want, sizeof want, "r1 -> %s/r3: No such file or directory (os error 2)", top);
    CHECK(two(axon_fs_rename, at("r1"), at("r3"), want));

    /* A link goes, and what it points to stays. */
    REQUIRE(symlink("r2", at("r_link")) == 0);
    CHECK(one(axon_fs_remove, at("r_link"), nullptr));
    CHECK(!there(at("r_link")) && holds(at("r2"), "1"));
    CHECK(one(axon_fs_make_dir, at("r_dir/in"), nullptr));
    CHECK(one(axon_fs_remove, at("r_dir"), "r_dir: Directory not empty (os error 39)"));
    CHECK(one(axon_fs_remove, at("r_dir/in"), nullptr));
    CHECK(one(axon_fs_remove, at("r_dir"), nullptr));
    CHECK(one(axon_fs_remove, at("r_dir"), "r_dir: No such file or directory (os error 2)"));
}

/* Only the text is looked at here: what is refused is never tried. */
static void test_what_may_be_removed(void) {
    static const char *const refused[] = {"",    "/",    "//",   ".",    "..",     "./",
                                          "../", "a/.",  "a/..", "a/./", "a/..//", "/.",
                                          "/..", "../.", "../.."};
    for (size_t i = 0; i < sizeof refused / sizeof refused[0]; i++) {
        CHECK(axon_fs_removable(refused[i]) == 0);
    }
    CHECK(axon_fs_removable("a") == 1);
    CHECK(axon_fs_removable("/a") == 2);
    CHECK(axon_fs_removable("a/b//") == 3);
    CHECK(axon_fs_removable("../a") == 4);
    CHECK(axon_fs_removable(".a") == 2);
    CHECK(axon_fs_removable("a.") == 2);
    CHECK(axon_fs_removable("a/..b") == 5);
    CHECK(axon_fs_removable("...") == 3);
}

static void test_remove_all(void) {
    /* Links in the tree go, and what they point to stays. */
    CHECK(one(axon_fs_make_dir, at("keep/sub"), nullptr));
    CHECK(two(axon_fs_write, at("keep/sub/f"), "kept", nullptr));
    CHECK(one(axon_fs_make_dir, at("tree/x/y"), nullptr));
    CHECK(one(axon_fs_make_dir, at("tree/z"), nullptr));
    REQUIRE(symlink("../keep", at("tree/to_dir")) == 0);
    REQUIRE(symlink("../../keep/sub/f", at("tree/x/to_file")) == 0);
    REQUIRE(symlink("nowhere", at("tree/x/y/dangling")) == 0);
    REQUIRE(mkfifo(at("tree/pipe"), 0600) == 0);
    for (int i = 0; i < 500; i++) {
        char name[64];
        snprintf(name, sizeof name, "tree/z/%d", i);
        REQUIRE(two(axon_fs_write, at(name), "x", nullptr));
        snprintf(name, sizeof name, "tree/x/%d", i);
        REQUIRE(mkdir(at(name), 0700) == 0);
    }
    CHECK(one(axon_fs_remove_all, at("tree/"), nullptr));
    CHECK(!there(at("tree")));
    CHECK(holds(at("keep/sub/f"), "kept"));

    /* The path itself being a link, a file, or nothing. */
    REQUIRE(symlink("keep", at("link")) == 0);
    CHECK(one(axon_fs_remove_all, at("link"), nullptr));
    REQUIRE(symlink("keep", at("link")) == 0);
    CHECK(one(axon_fs_remove_all, at("link/"), nullptr));
    CHECK(!there(at("link")) && holds(at("keep/sub/f"), "kept"));
    CHECK(one(axon_fs_remove_all, at("keep/sub/f"), nullptr));
    CHECK(!there(at("keep/sub/f")) && there(at("keep/sub")));
    CHECK(one(axon_fs_remove_all, at("no/such"), nullptr));
    CHECK(one(axon_fs_remove_all, at("keep/."), "keep/.: Invalid argument (os error 22)"));
    CHECK(there(at("keep/sub")));

    /* The error names what could not go. A directory that may not be changed keeps
     * its files, except from root. */
    CHECK(one(axon_fs_make_dir, at("tree/in/locked"), nullptr));
    CHECK(two(axon_fs_write, at("tree/in/locked/f"), "x", nullptr));
    REQUIRE(chmod(at("tree/in/locked"), 0500) == 0);
    if (geteuid() != 0) {
        CHECK(one(axon_fs_remove_all, at("tree"),
                  "tree/in/locked/f: Permission denied (os error 13)"));
        REQUIRE(chmod(at("tree/in/locked"), 0) == 0);
        CHECK(one(axon_fs_remove_all, at("tree"),
                  "tree/in/locked: Permission denied (os error 13)"));
    }
    REQUIRE(chmod(at("tree/in/locked"), 0700) == 0);
    CHECK(one(axon_fs_remove_all, at("tree"), nullptr));
}

/* Deeper than a path can name, with fewer files open than there are levels. */
static void test_remove_deep(void) {
    static constexpr int DEPTH = 3000;
    REQUIRE(mkdir(at("deep"), 0700) == 0);
    int fd = open(at("deep"), O_RDONLY | O_DIRECTORY);
    REQUIRE(fd >= 0);
    for (int i = 0; i < DEPTH; i++) {
        REQUIRE(mkdirat(fd, "level", 0700) == 0);
        int in = openat(fd, "level", O_RDONLY | O_DIRECTORY);
        REQUIRE(in >= 0);
        (void)close(fd);
        fd = in;
    }
    (void)close(fd);
    struct rlimit old;
    REQUIRE(getrlimit(RLIMIT_NOFILE, &old) == 0);
    const struct rlimit few = {.rlim_cur = 20, .rlim_max = old.rlim_max};
    REQUIRE(setrlimit(RLIMIT_NOFILE, &few) == 0);
    CHECK(one(axon_fs_remove_all, at("deep"), nullptr));
    REQUIRE(setrlimit(RLIMIT_NOFILE, &old) == 0);
    CHECK(!there(at("deep")));
}

int main(void) {
    (void)umask(022);
    if (mkdtemp(top) == nullptr) {
        return 1;
    }
    int free_before = dup(STDIN_FILENO);
    (void)close(free_before);
    RUN(test_write_and_append);
    RUN(test_make_dir);
    RUN(test_copy);
    RUN(test_rename_and_remove);
    RUN(test_what_may_be_removed);
    RUN(test_remove_all);
    RUN(test_remove_deep);
    CHECK(one(axon_fs_remove_all, top, nullptr) && !there(top));
    int free_after = dup(STDIN_FILENO);
    (void)close(free_after);
    CHECK(free_after == free_before); /* every file is closed again, after errors too */
    return test_failures != 0;
}
