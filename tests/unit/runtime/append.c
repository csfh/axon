/*
 * tests/unit/runtime/append.c - Unit tests for strings that grow in place (runtime/axon_str.c).
 */

#include <pthread.h>
#include <stdint.h>
#include <string.h>

#include "test.h"
#include "axon_internal.h"

typedef struct text_t {
    char *ptr;
    int64_t len;
} text_t;

/* `a` with `b` behind it. It has a count of its own, or that of `a` if it `takes` that. */
static text_t append(text_t a, const char *b, bool takes) {
    text_t out;
    out.ptr = axon_str_append(a.ptr, a.len, a.ptr, takes, b, (int64_t)strlen(b), &out.len);
    return out;
}

static text_t repeat(char c, int64_t n) {
    text_t out = {.ptr = axon_rc_alloc((uint64_t)n, 1, nullptr), .len = n};
    memset(out.ptr, c, (size_t)n);
    return out;
}

static bool ends_with(text_t t, const char *end) {
    size_t n = strlen(end);
    return (size_t)t.len >= n && memcmp(t.ptr + (size_t)t.len - n, end, n) == 0;
}

static void test_takes_the_only_count(void) {
    text_t s = {0};
    for (int i = 0; i < 1000; i++) {
        s = append(s, i % 2 == 0 ? "ab" : "c", true);
    }
    CHECK(s.len == 1500);
    CHECK(ends_with(s, "abcabc"));
    axon_rc_release(s.ptr);
}

static void test_copies_a_short_one_that_is_kept(void) {
    text_t s = repeat('s', 10);
    text_t t = append(s, "t", false);
    CHECK(t.ptr != s.ptr);
    CHECK(ends_with(t, "sst"));
    axon_rc_release(t.ptr);
    axon_rc_release(s.ptr);
}

static void test_continues_one_that_others_have(void) {
    text_t s = repeat('s', 1000);
    text_t t = append(s, "t", false);
    CHECK(t.ptr != s.ptr); /* the first time it has no room */
    text_t u = append(t, "u", false);
    CHECK(u.ptr == t.ptr);
    text_t v = append(u, "v", true);
    CHECK(v.ptr == t.ptr);
    CHECK(ends_with(t, "sst"));
    CHECK(ends_with(v, "stuv"));

    /* The place behind `t` is taken, so this has to be copied. */
    text_t w = append(t, "w", false);
    CHECK(w.ptr != t.ptr);
    CHECK(ends_with(w, "stw"));
    CHECK(ends_with(v, "stuv"));
    axon_rc_release(t.ptr);
    axon_rc_release(v.ptr);
    axon_rc_release(w.ptr);
    axon_rc_release(s.ptr);
}

static void test_gets_more_room(void) {
    text_t s = repeat('s', 1000);
    int moved = 0;
    for (int i = 0; i < 10000; i++) {
        text_t next = append(s, "xyz", false);
        moved += next.ptr != s.ptr;
        axon_rc_release(s.ptr);
        s = next;
    }
    CHECK(s.len == 31000);
    CHECK(ends_with(s, "xyzxyz"));
    CHECK(moved < 25);

    /* The last one that has it may move it, and write over what others left. */
    text_t shorter = {.ptr = s.ptr, .len = 1000};
    shorter = append(shorter, "end", true);
    CHECK(shorter.len == 1003);
    CHECK(ends_with(shorter, "ssend"));
    text_t again = append(shorter, "!", false);
    CHECK(again.ptr == shorter.ptr);
    axon_rc_release(again.ptr);
    axon_rc_release(shorter.ptr);
}

static void test_finds_the_first_part_again(void) {
    text_t s = repeat('s', 400);
    s = append(s, "t", true);
    for (int i = 0; i < 5; i++) {
        const axon_text_t parts[4] = {
            {.ptr = s.ptr, .len = s.len}, {.ptr = ",", .len = 1}, {.ptr = s.ptr, .len = s.len},
            {.ptr = ";", .len = 1}};
        int64_t len = s.len;
        s.ptr = axon_str_append_parts(s.ptr, true, parts, 4, &s.len);
        CHECK(s.len == 2 * len + 2);
        CHECK(memcmp(s.ptr, s.ptr + len + 1, (size_t)len) == 0);
        CHECK(s.ptr[len] == ',' && s.ptr[s.len - 1] == ';');
    }
    axon_rc_release(s.ptr);
}

typedef struct job_t {
    pthread_t thread;
    text_t base;
    char mark[2];
    bool ok;
} job_t;

/* Adds to the string that all of them have. */
static void *run_job(void *arg) {
    job_t *job = arg;
    text_t s = append(job->base, job->mark, false);
    for (int i = 0; i < 200; i++) {
        text_t next = append(s, job->mark, i % 3 == 0);
        if (i % 3 != 0) {
            axon_rc_release(s.ptr);
        }
        s = next;
    }
    job->ok = s.len == job->base.len + 201;
    for (int64_t i = 0; i < s.len; i++) {
        job->ok = job->ok && s.ptr[i] == (i < job->base.len ? job->base.ptr[i] : job->mark[0]);
    }
    axon_rc_release(s.ptr);
    return nullptr;
}

static void test_on_many_threads(void) {
    axon_rt_share(true);
    for (int round = 0; round < 200; round++) {
        text_t first = repeat('s', 500);
        text_t base = append(first, "t", false); /* has room */
        job_t jobs[4];
        for (int i = 0; i < 4; i++) {
            jobs[i] = (job_t){.base = base, .mark = {(char)('a' + i)}};
            CHECK(pthread_create(&jobs[i].thread, nullptr, run_job, &jobs[i]) == 0);
        }
        for (int i = 0; i < 4; i++) {
            pthread_join(jobs[i].thread, nullptr);
            CHECK(jobs[i].ok);
        }
        axon_rc_release(base.ptr);
        axon_rc_release(first.ptr);
    }
    axon_rt_share(false);
}

int main(void) {
    RUN(test_takes_the_only_count);
    RUN(test_copies_a_short_one_that_is_kept);
    RUN(test_continues_one_that_others_have);
    RUN(test_gets_more_room);
    RUN(test_finds_the_first_part_again);
    RUN(test_on_many_threads);
    return test_failures != 0;
}
