/*
 * tests/unit/ir/tasks.c - Unit tests for src/ir/tasks/: which changes of lists by tasks are
 * refused, and where.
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
    CHECK(ir_check_tasks(c.arena, &ir, &c.check, &c.diags));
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
    CHECK(ir_check_tasks(c.arena, &ir, &c.check, &c.diags));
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

int main(void) {
    RUN(arguments);
    RUN(own_lists);
    RUN(order);
    RUN(ways);
    RUN(kept_functions);
    RUN(notes);
    return test_failures != 0;
}
