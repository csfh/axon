/*
 * tests/unit/types/scope/unused.c - Unit tests for src/types/scope/unused.c.
 */

#include "check_fixture.h"

/* Checks that `text` gives the message `want` and no other, or none if it is nullptr. */
static void expect(const char *text, const char *want) {
    checked_t c;
    checked_source(&c, text);
    REQUIRE(c.arena != nullptr);
    bool ok = want == nullptr ? c.diags.len == 0 : c.diags.len == 1 && reported(&c, want);
    if (!ok) {
        fprintf(stderr, "'%s': %zu errors, first '%s'\n", text, c.diags.len,
                c.diags.len != 0 ? c.diags.items[0].message : "");
    }
    CHECK(ok);
    arena_destroy(c.arena);
}

#define FAILS "$ f = () {\n  ? 1 > 0 {\n    ! 'no'\n  }\n  ^ 1\n}\n"

static void test_unused(void) {
    expect("$ x = 1\n", "'x' is never used");
    expect("~ x = 1\n", "'x' is never used");
    expect("~ x = 1\n~ x = 2\n", "'x' gets values, but nothing uses them");
    expect("# N = 1\n", "constant 'N' is never used");
    expect("$ f = () {\n  ^ 1\n}\n", "function 'f' is never used");
    expect("$ f = (n) {\n  ^ f(n)\n}\n", "function 'f' is never used");
    expect(FAILS "$ r = f()\n", "'r' is never used: write '$ _ = ...' to ignore the value");
    expect("* i: 1..2 {\n}\n", "'i' is never used: write '_' instead");
    expect("$ (a, b) = (1, 2)\n$ _ = a\n", "'b' is never used: write '_' instead");
    expect("* (a, b): [(1, 2)] {\n  $ _ = b\n}\n", "'a' is never used: write '_' instead");
    expect(FAILS "| f() {\n  $ v {\n  }\n  ! _ {\n  }\n}\n", "'v' is never used");
    expect(FAILS "| f() {\n  $ _ {\n  }\n  ! e {\n  }\n}\n", "'e' is never used");
    expect(FAILS "& r = {\n  f()\n}\n", "'r' is never used: write '& _ = { ... }'");
    expect(FAILS "- r = {\n  + f()\n}\n", "'r' is never used: write '- _ = ...'");
    expect(FAILS "+ t = f()\n", "'t' is never used: leave out 't ='");
    /* In a function, also one that nobody calls. */
    expect("$ f = (x) {\n  $ y = x\n}\nf(1)\n", "'y' is never used");
    /* Another name in another function is not the same one. */
    expect("$ f = () {\n  $ y = 1\n  ^ y\n}\n$ y = f()\n", "'y' is never used");
}

static void test_used(void) {
    expect("$ x = 1\n\"{x}\"\n", nullptr);
    expect("$ x = 1\n\"{[x, 2].len}\"\n", nullptr);
    expect("$ x = 1\n$ f = () {\n  ^ x\n}\nf()\n", nullptr);
    expect("$ x = 1\n$ f = () {\n  ^ () {\n    ^ x\n  }\n}\n$ g = f()\ng()\n", nullptr);
    expect("# N = 1\n# M = N\n$ f = (x) [? x > M] {\n  ^ x\n}\nf(2)\n", nullptr);
    expect("$ small = (x) {\n  ^ x < 9\n}\n$ f = (x) [? small(x)] {\n  ^ x\n}\nf(2)\n", nullptr);
    expect("$ a = () {\n  ^ b()\n}\n$ b = () {\n  ^ 1\n}\na()\n", nullptr);
    expect("~ xs = [1]\n~ xs[] = 2\n", nullptr);
    expect("~ n = 3\n* n > 0 [? n >= 0] {\n  ~ n = n - 1\n}\n", nullptr);
    expect("% p {\n  $ a = 1\n  $ get = (n) {\n    ^ .a\n  }\n}\n$ x = p{}\nx.get(1)\n", nullptr);
    expect("+ t = {\n  ^ 1\n}\n- t\n", nullptr);
    /* Parameters. */
    expect("$ f = (a, b) {\n  ^ a\n}\nf(1, 2)\n", nullptr);
    expect("$ f = (g) {\n  ^ g(1)\n}\nf((x) {\n  ^ 2\n})\n", nullptr);
    /* An unknown name may be a typo of one that looks unused. */
    expect("$ count = 1\n$ _ = cuont\n", "undefined name 'cuont'");
}

static void test_underscores(void) {
    expect(FAILS "* _: 1..2 {\n  * _: [1] {\n    | f() {\n      $ _ {\n      }\n      ! _ {\n"
                 "      }\n    }\n  }\n}\n",
           nullptr);
    expect(FAILS "& _ = {\n  f()\n}\n& _ = {\n  & _ = {\n    f()\n  }\n}\n", nullptr);
    expect(FAILS "- _ = {\n  + f()\n}\n+ t = f()\n- _ = t\n", nullptr);
    /* Nothing is there to ignore, but a function in there may differ from call to call. */
    expect("& _ = {\n}\n- _ = {\n}\n+ t = {\n}\n- _ = t\n", nullptr);
    /* It is no name. */
    expect("* _: 1..2 {\n  $ _ = _ + 1\n}\n", "'+'");
}

int main(void) {
    RUN(test_unused);
    RUN(test_used);
    RUN(test_underscores);
    return test_failures != 0;
}
