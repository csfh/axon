/*
 * tests/unit/cli/syntax.c - Unit tests for src/cli/syntax.c.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "cli/internal.h"
#include "test.h"

static void test_cmd_syntax_arg_validation(void) {
    char *missing_out[] = {"-o"};
    CHECK(xo_cli_cmd_syntax(1, missing_out) == 2);

    char *empty_out[] = {"-o", ""};
    CHECK(xo_cli_cmd_syntax(2, empty_out) == 2);

    char *dup_out[] = {"-o", "a.json", "-o", "b.json"};
    CHECK(xo_cli_cmd_syntax(4, dup_out) == 2);

    char *bad_opt[] = {"--bogus"};
    CHECK(xo_cli_cmd_syntax(1, bad_opt) == 2);

    char *pos_arg[] = {"extra"};
    CHECK(xo_cli_cmd_syntax(1, pos_arg) == 2);
}

static void test_cmd_syntax_output_file(void) {
    char tmpl[] = "/tmp/xo_unit_syntax_XXXXXX";
    int fd = mkstemp(tmpl);
    REQUIRE(fd >= 0);
    close(fd);

    char *argv[] = {"-o", tmpl};
    CHECK(xo_cli_cmd_syntax(2, argv) == 0);

    FILE *fp = fopen(tmpl, "rb");
    REQUIRE(fp != nullptr);
    char buf[4096];
    size_t n = fread(buf, 1, sizeof buf - 1, fp);
    fclose(fp);
    buf[n] = '\0';
    CHECK(n > 0);
    CHECK(strstr(buf, "\"scopeName\": \"source.xo\"") != nullptr);

    (void)remove(tmpl);

    char *bad_path[] = {"-o", "/no/such/dir/xo.tmLanguage.json"};
    CHECK(xo_cli_cmd_syntax(2, bad_path) == 1);
}

int main(void) {
    RUN(test_cmd_syntax_arg_validation);
    RUN(test_cmd_syntax_output_file);
    return test_failures != 0;
}
