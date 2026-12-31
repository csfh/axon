/*
 * tests/unit/lsp/describe.c - Unit tests for src/lsp/describe.c. More are in tests/lsp.py.
 */

#include <stdlib.h>
#include <string.h>

#include "lsp/program.h"
#include "test.h"

static const char source[] =
    "; Twice\n$ twice = (n) {\n  ^ n + n\n}\n$ a = twice(2)\n~ b = (a, 'x')\n$ _ = b.0\n"
    "~ m = \"{twice(1.5)}\"\n~ m = m\n";

/* What is said about the byte at `mark` in the source, plus `after`. */
static char *said(const lsp_program_t *p, const char *mark, uint32_t after) {
    char *text = nullptr;
    size_t len = 0;
    FILE *out = open_memstream(&text, &len);
    lsp_place_t where;
    uint32_t at = (uint32_t)(strstr(source, mark) - source) + after;
    bool found = out != nullptr &&
                 lsp_describe(p, &p->files.items[0], at, false, out, &where);
    if (out != nullptr) {
        fclose(out);
    }
    if (!found) {
        free(text);
        return nullptr;
    }
    return text;
}

static bool says(const lsp_program_t *p, const char *mark, uint32_t after, const char *want) {
    char *text = said(p, mark, after);
    bool same = text != nullptr && strcmp(text, want) == 0;
    free(text);
    return same;
}

static void test_describe(void) {
    lsp_program_t *p = lsp_program_new("x.axon", str_from_cstr(source), nullptr, 0);
    REQUIRE(p != nullptr && p->is_checked);
    CHECK(says(p, "twice = ", 0, "twice(n: i64) -> i64\ntwice(n: f64) -> f64\n\nTwice\n"));
    CHECK(says(p, "twice(2)", 5, "twice(n: i64) -> i64\n\nTwice\n"));
    CHECK(says(p, "twice(1.5)", 0, "twice(n: f64) -> f64\n\nTwice\n"));
    CHECK(says(p, "n + n", 0, "n: i64 or f64\n"));
    CHECK(says(p, "b = (", 0, "~ b: (i64, str)\n"));
    CHECK(said(p, "; Twice", 3) == nullptr);
    CHECK(said(p, "= (a", 0) == nullptr);

    lsp_place_t place;
    uint32_t at = (uint32_t)(strstr(source, "twice(1.5)") - source);
    REQUIRE(lsp_definition(p, &p->files.items[0], at, &place));
    CHECK(place.start == strlen("; Twice\n$ ") && place.end == place.start + 5);
    CHECK(!lsp_definition(p, &p->files.items[0], 0, &place));
    lsp_program_free(p);
}

int main(void) {
    RUN(test_describe);
    return test_failures != 0;
}
