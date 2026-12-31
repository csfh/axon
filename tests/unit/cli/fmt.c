/*
 * tests/unit/cli/fmt.c - Unit tests for src/cli/fmt.c. What it does with files
 * and folders is in tests/golden/fmt.sh.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "cli/internal.h"
#include "test.h"

static void test_arguments(void) {
    char *bad_option[] = {"--bogus"};
    CHECK(axon_cli_cmd_fmt(1, bad_option) == 2);
    char *no_file[] = {"/nonexistent/a.axon"};
    CHECK(axon_cli_cmd_fmt(1, no_file) == 1);
}

static void test_check_then_write(void) {
    char path[] = "/tmp/axon_unit_fmt_XXXXXX";
    int fd = mkstemp(path);
    REQUIRE(fd >= 0);
    REQUIRE(write(fd, "$ _=1\n", 6) == 6);
    close(fd);

    char *check[] = {path, "--check"};
    CHECK(axon_cli_cmd_fmt(2, check) == 1);
    char *change[] = {path};
    CHECK(axon_cli_cmd_fmt(1, change) == 0);
    char *again[] = {"--check", path};
    CHECK(axon_cli_cmd_fmt(2, again) == 0);

    char text[16] = {};
    FILE *file = fopen(path, "rb");
    REQUIRE(file != nullptr);
    CHECK(fread(text, 1, sizeof text - 1, file) == 8);
    CHECK(strcmp(text, "$ _ = 1\n") == 0);
    fclose(file);
    unlink(path);
}

int main(void) {
    RUN(test_arguments);
    RUN(test_check_then_write);
    return test_failures != 0;
}
