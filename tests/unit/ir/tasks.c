/*
 * tests/unit/ir/tasks.c - Unit tests for src/ir/tasks/: which changes of lists by tasks are
 * refused, and where, and which tasks get copies.
 */

#include <stdio.h>
#include <string.h>

#include "check_fixture.h"
#include "ir/lower.h"
#include "ir/tasks.h"

/*
 * Checks the program `src`. It must be refused at the lines `lines`, a string such as "3 7", or
 * be fine if that is empty.
 */
static void expect(const char *what, const char *src, const char *lines) {
    checked_t c;
    checked_source(&c, src);
    REQUIRE(c.arena != nullptr);
    if (c.diags.len > 0) {
        printf("%s: %u: %s\n", what, c.diags.items[0].line, c.diags.items[0].message);
    }
    REQUIRE(!c.check.oom && c.diags.len == 0);
    ir_module_t ir = ir_lower(c.arena, &c.check);
    REQUIRE(ir.ok);
    CHECK(ir_check_tasks(c.arena, &ir, &c.check, TASK_COPIES_NONE, &c.diags));
    char got[128] = "";
    for (size_t i = 0; i < c.diags.len; i++) {
        size_t len = strlen(got);
        snprintf(got + len, sizeof got - len, "%s%u", i > 0 ? " " : "", c.diags.items[i].line);
        CHECK(strstr(c.diags.items[i].message, "a task cannot change") != nullptr);
    }
    if (strcmp(got, lines) != 0) {
        printf("%s: refused at \"%s\", not at \"%s\"\n", what, got, lines);
    }
    CHECK(strcmp(got, lines) == 0);
    arena_destroy(c.arena);
}

#define PUSH "$ push = (xs) {\n  ~ xs[] = 1\n}\n"
#define JOIN "- n = t\n^ n\n"

static void arguments(void) {
    expect("argument", PUSH "$ xs = [5]\n+ t = push(xs)\n- t\n", "2");
    expect("captured", PUSH "$ xs = [5]\n+ t = {\n  push(xs)\n}\n- t\n", "2");
    expect("element", "$ f = (xs) {\n  ~ xs[0] = 1\n}\n$ xs = [5]\n+ t = f(xs)\n- t\n", "2");
    expect("only read", "$ f = (xs) {\n  ^ xs[0]\n}\n$ xs = [5]\n+ t = f(xs)\n" JOIN, "");
    expect("made in the call", PUSH "+ t = push([5])\n- t\n", "");
    expect("made before the call", PUSH "$ xs = [5]\n+ t = push(xs)\n+ u = push([5])\n- t\n- u\n",
           "2");
    expect("no task", PUSH "$ xs = [5]\npush(xs)\n", "");
    expect("recursive",
           "$ f = (xs, n) {\n  ? n > 0 {\n    f(xs, n - 1)\n  }\n  : {\n    ~ xs[0] = 1\n  }\n}\n"
           "$ xs = [5]\n+ t = f(xs, 3)\n- t\n",
           "6");
}

static void own_lists(void) {
    expect("made in the task", "+ t = {\n  ~ own = [0]\n  ~ own[] = 1\n  ^ own.len\n}\n" JOIN, "");
    expect("own list for an inner task",
           PUSH "+ t = {\n  ~ own = [0]\n  + u = push(own)\n  - u\n  ^ own.len\n}\n" JOIN, "2");
    expect("within a new list",
           "$ f = (xss) {\n  ~ xss[0][] = 9\n}\n$ xs = [1]\n+ t = f([xs])\n- t\n", "2");
    expect("the new list itself",
           "$ f = (xss) {\n  ~ xss[] = [9]\n}\n$ xs = [1]\n+ t = f([xs])\n- t\n", "");
    expect("all new", "$ f = (xss) {\n  ~ xss[0][] = 9\n}\n+ t = f([[1], [2]])\n- t\n", "");
}

/* A variable goes by what it has at that point. */
static void order(void) {
#define WALK "$ f = (outside, n) {\n  ~ xs = outside\n"
#define CALL "$ xs = [1, 2]\n+ t = f(xs, 1)\n- t\n"
    expect("replaced before", WALK "  ~ xs = [0]\n  ~ xs[] = n\n}\n" CALL, "");
    expect("replaced after", WALK "  ~ xs[] = n\n  ~ xs = [0]\n  ~ xs[] = n\n}\n" CALL, "3");
    expect("replaced in one case", WALK "  ? n > 0 {\n    ~ xs = [0]\n  }\n  ~ xs[] = n\n}\n" CALL,
           "6");
    expect("replaced in the last round",
           "$ f = (outside, n) {\n  ~ xs = [0]\n  * _: 1..n {\n    ~ xs[] = n\n"
           "    ~ xs = outside\n  }\n}\n" CALL,
           "4");
#undef WALK
#undef CALL
}

/* Lists that are found through something else. */
static void ways(void) {
    expect("a function's result",
           "$ pick = (a, b, n) {\n  ? n > 0 {\n    ^ a\n  }\n  ^ b\n}\n$ xs = [1]\n+ t = {\n"
           "  ~ got = pick(xs, [2], 1)\n  ~ got[] = 3\n  ^ got.len\n}\n" JOIN,
           "10");
    expect("a field",
           "% box(v) {\n  ~ v\n}\n$ wrap = (xs) {\n  ^ box{ v: xs }\n}\n$ xs = [1]\n+ t = {\n"
           "  ~ b = wrap(xs)\n  ~ b.v[] = 3\n  ^ b.v.len\n}\n" JOIN,
           "10");
    expect("put into another list",
           "$ keep = (xss, xs) {\n  ~ xss[] = xs\n}\n$ xs = [1]\n+ t = {\n  ~ own = [[0]]\n"
           "  keep(own, xs)\n  ~ own[1][] = 5\n  ^ own.len\n}\n" JOIN,
           "8");
    expect("a method",
           "% bag(xs) {\n  ~ xs\n}\n@ bag {\n  $ add = (v) {\n    ~ .xs[] = v\n  }\n}\n"
           "~ b = bag{ xs: [1] }\n+ t = {\n  $ _ = b.add(2)\n}\n- t\n",
           "6");
    expect("a function argument",
           "$ f = (xs, g) {\n  ~ xs[] = g(1)\n}\n$ xs = [1]\n+ t = f(xs, (x) {\n  ^ x + 1\n})\n"
           "- t\n",
           "2");
}

/* Of functions that are kept in a list it could be any. */
static void kept_functions(void) {
#define LEN "$ len = (xs) {\n  ^ xs.len\n}\n"
#define RUN_ONE                                                                                    \
    "~ fs = [len]\n~ fs[] = other\n$ xs = [1]\n+ t = {\n  $ f = fs[0]\n  ^ f(xs)\n}\n" JOIN
    expect("one of them changes it", LEN "$ other = (xs) {\n  ~ xs[] = 1\n  ^ 2\n}\n" RUN_ONE, "5");
    expect("none does", LEN "$ other = (xs) {\n  ^ xs[0]\n}\n" RUN_ONE, "");
#undef LEN
#undef RUN_ONE
}

/* The calls that lead from the change to the task, innermost first. */
static void notes(void) {
    checked_t c;
    checked_source(&c, PUSH "$ twice = (ys) {\n  push(ys)\n  push(ys)\n}\n$ xs = [5]\n"
                            "+ t = twice(xs)\n- t\n+ u = push(xs)\n- u\n");
    REQUIRE(c.arena != nullptr && c.diags.len == 0);
    ir_module_t ir = ir_lower(c.arena, &c.check);
    REQUIRE(ir.ok);
    CHECK(ir_check_tasks(c.arena, &ir, &c.check, TASK_COPIES_NONE, &c.diags));
    /* One place, so one error, for whatever task. */
    REQUIRE(c.diags.len == 1);
    CHECK(strcmp(c.diags.items[0].message,
                 "a task cannot change 'xs', because others may use it at the same time; "
                 "keep it in sync.from(..)") == 0);
    REQUIRE(c.check.notes.len == 2);
    CHECK(c.check.notes.items[0].note.line == 5);
    CHECK(strcmp(c.check.notes.items[0].note.message, "in push, called here") == 0);
    CHECK(c.check.notes.items[1].note.line == 9);
    CHECK(strcmp(c.check.notes.items[1].note.message, "in a task, started here") == 0);
    arena_destroy(c.arena);
}

/* How many copies there are in the program `src`, and in `owned` how many tasks own the result. */
static uint32_t count_copies(const char *what, const char *src, task_copies_t which,
                             uint32_t *owned) {
    checked_t c;
    checked_source(&c, src);
    if (c.arena == nullptr) {
        return UINT32_MAX;
    }
    if (c.diags.len > 0) {
        printf("%s: %u: %s\n", what, c.diags.items[0].line, c.diags.items[0].message);
    }
    CHECK(!c.check.oom && c.diags.len == 0);
    ir_module_t ir = ir_lower(c.arena, &c.check);
    CHECK(ir.ok);
    CHECK(ir_check_tasks(c.arena, &ir, &c.check, which, &c.diags) && c.diags.len == 0);
    uint32_t n = 0;
    *owned = 0;
    for (size_t f = 0; f < ir.fns.len; f++) {
        *owned += ir.fns.items[f].owns_result;
        for (size_t i = 0; i < ir.fns.items[f].insts.len; i++) {
            n += ir.fns.items[f].insts.items[i].op == IR_COPY;
        }
    }
    arena_destroy(c.arena);
    return n;
}

/* The program `src` must have `n` copies, and `n_owned` tasks that own the result. */
static void expect_both(const char *what, const char *src, uint32_t n, uint32_t n_owned) {
    uint32_t owned = 0;
    uint32_t got = count_copies(what, src, TASK_COPIES_NEEDED, &owned);
    if (got != n || owned != n_owned) {
        printf("%s: %u copies and %u own, not %u and %u\n", what, got, owned, n, n_owned);
    }
    CHECK(got == n && owned == n_owned);
}

static void expect_copies(const char *what, const char *src, uint32_t n) {
    expect_both(what, src, n, 0);
}

static void expect_own(const char *what, const char *src, uint32_t n_owned) {
    expect_both(what, src, 0, n_owned);
}

#define XS "~ xs = [5]\n"
#define READ "$ read = (l) {\n  ^ l[0]\n}\n"
#define CHANGE "~ xs[0] = 1\n"

static void copies_of_what_changes(void) {
    expect_copies("changed while it may run", READ XS "+ t = read(xs)\n" CHANGE JOIN, 1);
    expect_copies("changed after it", READ XS "+ t = read(xs)\n- n = t\n" CHANGE "^ n\n", 0);
    expect_copies("changed before it", READ XS CHANGE "+ t = read(xs)\n" JOIN, 0);
    expect_copies("another list changes", READ XS "~ ys = [5]\n+ t = read(ys)\n" CHANGE JOIN, 0);
    expect_copies("captured", XS "+ t = {\n  ^ xs[0]\n}\n" CHANGE JOIN, 1);
    expect_copies("a list within it changes",
                  "$ read = (l) {\n  ^ l[0][0]\n}\n" XS
                  "$ ls = [xs]\n+ t = read(ls)\n" CHANGE JOIN,
                  1);
    expect_copies("in a call", READ XS "$ set = (l) {\n  ~ l[0] = 1\n}\n"
                          "+ t = read(xs)\nset(xs)\n" JOIN,
                  1);
    expect_copies("changed after the join block",
                  READ XS "- {\n  + read(xs)\n}\n" CHANGE, 0);
    expect_copies("changed in the next round",
                  READ XS "* i: 1..3 {\n  + t = read(xs)\n  - n = t\n  ~ xs[0] = n + i\n}\n", 0);
    expect_copies("not waited for in the round",
                  READ XS "~ ts = [read]\n$ _ = ts\n- {\n  * i: 1..3 {\n    + read(xs)\n"
                          "    ~ xs[0] = i\n  }\n}\n",
                  1);
}

/* Two inputs of a function can be the same list, or one can be in the other. */
static void copies_of_the_same(void) {
#define TWO READ "$ f = (a, b) {\n  + t = read(a)\n  ~ b[0] = 1\n  - n = t\n  ^ n\n}\n" XS
    expect_copies("given twice", TWO "$ n = f(xs, xs)\n^ n\n", 1);
    expect_copies("given two", TWO "$ n = f(xs, [6])\n^ n\n", 0);
    expect_copies("given twice further out",
                  TWO "$ g = (a, b) {\n  ^ f(a, b)\n}\n$ n = g(xs, xs)\n^ n\n", 1);
    expect_copies("within the other",
                  "$ read = (l) {\n  ^ l[0][0]\n}\n"
                  "$ f = (ls, b) {\n  + t = read(ls)\n  ~ b[0] = 1\n  - n = t\n  ^ n\n}\n" XS
                  "$ n = f([xs], xs)\n^ n\n",
                  1);
    expect_copies("captured and given",
                  READ XS "$ f = (b) {\n  + t = read(xs)\n  ~ b[0] = 1\n  - n = t\n  ^ n\n}\n"
                          "$ n = f(xs)\n^ n\n",
                  1);
    expect_copies("a kept function captured it twice",
                  READ XS "$ ys = xs\n$ set = (l) {\n  ~ l[0] = 1\n}\n$ run = () {\n"
                          "  + t = read(xs)\n  set(ys)\n  - n = t\n  ^ n\n}\n"
                          "$ fs = [run]\n$ f = fs[0]\n$ n = f()\n^ n\n",
                  1);
#undef TWO
}

static void copies_by_type(void) {
#define BOTH                                                                                       \
    "% both(xs, ys) {\n  ~ xs\n  ~ ys\n}\n$ read = (l) {\n  ^ l[0]\n}\n@ both {\n  $ run = () {\n"
    expect_copies("another type changes",
                  BOTH "    + t = read(.xs)\n    ~ .ys[0] = 'b'\n    - n = t\n    ^ n\n  }\n}\n"
                       "$ b = both{ xs: [1], ys: ['a'] }\n^ b.run()\n",
                  0);
    expect_copies("the same type does",
                  BOTH "    + t = read(.xs)\n    ~ .ys[0] = 2\n    - n = t\n    ^ n\n  }\n}\n"
                       "$ b = both{ xs: [1], ys: [1] }\n^ b.run()\n",
                  1);
#undef BOTH
}

static void own_results(void) {
    expect_own("returned", XS "+ t = {\n  ^ xs\n}\n- ys = t\n^ ys[0]\n", 1);
    expect_own("returned in a list", XS "+ t = {\n  ^ [xs]\n}\n- ys = t\n^ ys[0][0]\n", 1);
    expect_own("its own", "+ t = {\n  ^ [5]\n}\n- ys = t\n^ ys[0]\n", 0);
    expect_own("made in the call", "$ same = (l) {\n  ^ l\n}\n+ t = same([5])\n- ys = t\n^ ys[0]\n",
               0);
    expect_own("put into what it returns",
               "$ join = (l, ls) {\n  ~ ls[] = l\n  ^ ls\n}\n" XS
               "+ t = join(xs, [[1]])\n- ys = t\n^ ys[0][0]\n",
               1);
    expect_own("only read", READ XS "+ t = read(xs)\n" JOIN, 0);
}

static void copies_for_those_left(void) {
#define START "$ read = (l) {\n  ^ l[0]\n}\n$ start = (l) {\n  + t = read(l)\n  ^ t\n}\n"
    expect_copies("the caller changes it", START XS "$ t = start(xs)\n" CHANGE JOIN, 1);
    expect_copies("no caller does", START XS "$ t = start(xs)\n" JOIN, 0);
    expect_copies("the function waits for it",
                  READ "$ run = (l) {\n  + t = read(l)\n  - n = t\n  ^ n\n}\n" XS
                  "$ n = run(xs)\n" CHANGE "^ n\n",
                  0);
#undef START
}

static void copies_of_functions(void) {
#define ADD XS "$ add = (x) {\n  ^ xs[0] + x\n}\n$ other = (x) {\n  ^ x\n}\n$ fs = [add, other]\n"
    expect_copies("a kept function captured it",
                  ADD "+ t = {\n  $ f = fs[0]\n  ^ f(1)\n}\n" CHANGE JOIN, 1);
    expect_copies("and it does not change", ADD "+ t = {\n  $ f = fs[0]\n  ^ f(1)\n}\n" JOIN, 0);
#undef ADD
}

static void copies_when_watched(void) {
    /* Other code can come in, so what looks fine now is copied too. */
    uint32_t owned = 0;
    CHECK(count_copies("watched", READ XS "+ t = read(xs)\n" JOIN, TASK_COPIES_ALWAYS,
                       &owned) == 1);
    CHECK(count_copies("a number", "$ inc = (n) {\n  ^ n + 1\n}\n+ t = inc(1)\n" JOIN,
                       TASK_COPIES_ALWAYS, &owned) == 0);
}

int main(void) {
    RUN(arguments);
    RUN(own_lists);
    RUN(order);
    RUN(ways);
    RUN(kept_functions);
    RUN(notes);
    RUN(copies_of_what_changes);
    RUN(copies_of_the_same);
    RUN(copies_by_type);
    RUN(own_results);
    RUN(copies_for_those_left);
    RUN(copies_of_functions);
    RUN(copies_when_watched);
    return test_failures != 0;
}
