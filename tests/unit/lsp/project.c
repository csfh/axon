/*
 * tests/unit/lsp/project.c - Unit tests for src/lsp/project.c.
 */

#include "lsp/project.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "test.h"

static const char *const files[][2] = {
    {"main.axon", "/ std/io\n/ ./lib/a ; the first\n/ ./parts\n"},
    {"other.axon", "/ ./lib/b\n"},
    {"lib/a.axon", "/ ./b\n"},
    {"lib/b.axon", "$ x = 1 / 2\n"},
    {"parts/one.axon", "$ y = 1\n"},
    {".hidden/c.axon", "/ ../lib/b\n"},
};

static bool ends_with(const char *path, const char *end) {
    size_t len = strlen(path);
    return len >= strlen(end) && strcmp(path + len - strlen(end), end) == 0;
}

/* Whether exactly the files in `want`, with spaces between them, use `path`. */
static bool used_by(project_t *project, const char *root, const char *path, const char *want) {
    char full[512];
    snprintf(full, sizeof full, "%s/%s", root, path);
    path_array_t users = {};
    if (!project_users(project, full, 8, &users)) {
        return false;
    }
    size_t count = *want == '\0' ? 0 : 1;
    for (const char *at = want; *at != '\0'; at++) {
        count += *at == ' ' ? 1 : 0;
    }
    bool ok = users.len == count;
    for (size_t i = 0; i < users.len; i++) {
        ok = ok && strstr(want, strrchr(users.items[i], '/') + 1) != nullptr;
    }
    return ok;
}

static void test_users(void) {
    char temp[] = "/tmp/axon-project-XXXXXX";
    REQUIRE(mkdtemp(temp) != nullptr);
    char *root = realpath(temp, nullptr);
    arena_t *arena = arena_create(16 * 1024);
    REQUIRE(root != nullptr && arena != nullptr);
    static const char *const folders[] = {"lib", "parts", ".hidden"};
    char path[512];
    for (size_t i = 0; i < 3; i++) {
        snprintf(path, sizeof path, "%s/%s", root, folders[i]);
        REQUIRE(mkdir(path, 0755) == 0);
    }
    for (size_t i = 0; i < sizeof files / sizeof files[0]; i++) {
        snprintf(path, sizeof path, "%s/%s", root, files[i][0]);
        FILE *file = fopen(path, "w");
        REQUIRE(file != nullptr);
        fputs(files[i][1], file);
        fclose(file);
    }

    project_t project = {.arena = arena};
    REQUIRE(project_add_folder(&project, root, nullptr, 0));
    CHECK(project.files.len == 5);
    CHECK(used_by(&project, root, "main.axon", ""));
    CHECK(used_by(&project, root, "lib/a.axon", "main.axon"));
    CHECK(used_by(&project, root, "lib/b.axon", "main.axon other.axon"));
    CHECK(used_by(&project, root, "parts/one.axon", "main.axon"));

    snprintf(path, sizeof path, "%s/other.axon", root);
    CHECK(project_add_file(&project, path, STR("$ x = 1\n")));
    CHECK(project.files.len == 5);
    CHECK(used_by(&project, root, "lib/b.axon", "main.axon"));
    CHECK(ends_with(project.files.items[0].path, ".axon"));

    for (size_t i = 0; i < sizeof files / sizeof files[0]; i++) {
        snprintf(path, sizeof path, "%s/%s", root, files[i][0]);
        unlink(path);
    }
    for (size_t i = 0; i < 3; i++) {
        snprintf(path, sizeof path, "%s/%s", root, folders[i]);
        rmdir(path);
    }
    CHECK(rmdir(root) == 0);
    free(root);
    arena_destroy(arena);
}

int main(void) {
    RUN(test_users);
    return test_failures != 0;
}
