/*
 * cli/fmt.c - `axon fmt [--check] [<file or folder>...]`: lays out source files.
 */

#include "cli/internal.h"

#include <dirent.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "fmt/fmt.h"

typedef struct fmt_run_t {
    bool check;       /* only say which files would change */
    bool failed;      /* something could not be read, parsed, or written */
    size_t unchanged; /* files that were laid out already */
    size_t changed;
} fmt_run_t;

static void fail(fmt_run_t *run, const char *what, const char *path) {
    fprintf(stderr, "axon fmt: cannot %s '%s': %s\n", what, path, strerror(errno));
    run->failed = true;
}

/*
 * Replaces the file at `path` by `text` in one step, so that nobody sees half
 * of it, and keeps its permissions. A link stays one: what it names is replaced.
 */
static bool replace_file(const char *path, str_t text) {
    char *target = realpath(path, nullptr);
    size_t size = target != nullptr ? strlen(target) + sizeof ".XXXXXX" : 0;
    char *temp = target != nullptr ? malloc(size) : nullptr;
    struct stat info;
    int fd = -1;
    if (temp != nullptr && stat(target, &info) == 0) {
        snprintf(temp, size, "%s.XXXXXX", target);
        fd = mkstemp(temp);
    }
    bool ok = fd >= 0;
    if (ok) {
        FILE *file = fdopen(fd, "wb");
        ok = file != nullptr && fwrite(text.ptr, 1, text.len, file) == text.len &&
             fflush(file) == 0 && fchmod(fd, info.st_mode & 07777) == 0;
        int error = errno;
        if (file != nullptr ? fclose(file) != 0 && ok : close(fd) != 0 && ok) {
            error = errno;
            ok = false;
        }
        if (ok && rename(temp, target) != 0) {
            error = errno;
            ok = false;
        }
        if (!ok) {
            unlink(temp);
            errno = error;
        }
    }
    int error = errno;
    free(temp);
    free(target);
    errno = error;
    return ok;
}

static void format_file(fmt_run_t *run, const char *path) {
    arena_t *arena = arena_create(64 * 1024);
    str_t src = {};
    str_t out = {};
    diag_array_t diags = {};
    if (arena == nullptr) {
        fprintf(stderr, "axon fmt: out of memory\n");
        run->failed = true;
        return;
    }
    if (axon_cli_read_source(arena, "fmt", path, &src) != 0) {
        run->failed = true;
        arena_destroy(arena);
        return;
    }
    switch (fmt_source(arena, src, &diags, &out)) {
    case FMT_OK:
        if (str_eq(src, out)) {
            run->unchanged++;
        } else if (!run->check && !replace_file(path, out)) {
            fail(run, "write", path);
        } else {
            run->changed++;
            puts(path);
        }
        break;
    case FMT_REJECTED:
        run->failed = true;
        if (axon_cli_print_diags(arena, path, &diags, nullptr)) {
            break;
        }
        [[fallthrough]];
    case FMT_OOM:
        fprintf(stderr, "axon fmt: out of memory\n");
        run->failed = true;
        break;
    case FMT_UNSAFE:
        fprintf(stderr,
                "axon fmt: left '%s' as it is, since formatting would change what it does; "
                "this is a bug in Axon\n",
                path);
        run->failed = true;
        break;
    }
    arena_destroy(arena);
}

static bool is_source_name(const char *name) {
    size_t len = strlen(name);
    return len > 5 && strcmp(name + len - 5, ".axon") == 0;
}

/* Entries whose names start with "." are left out, as in .git, and so are links. */
static int is_visible(const struct dirent *entry) {
    return entry->d_name[0] != '.';
}

/* Formats every .axon file in the folder `path` and below, by name. */
static void format_folder(fmt_run_t *run, const char *path) {
    struct dirent **entries = nullptr;
    int n = scandir(path, &entries, is_visible, alphasort);
    if (n < 0) {
        fail(run, "open", path);
        return;
    }
    for (int i = 0; i < n; i++) {
        const char *name = entries[i]->d_name;
        size_t size = strlen(path) + strlen(name) + 2;
        char *child = malloc(size);
        struct stat info;
        if (child == nullptr) {
            fail(run, "open", path);
        } else {
            size_t len = strlen(path);
            bool here = strcmp(path, ".") == 0;
            snprintf(child, size, "%s%s%s", here ? "" : path,
                     here || (len > 0 && path[len - 1] == '/') ? "" : "/", name);
            if (lstat(child, &info) != 0) {
                fail(run, "open", child);
            } else if (S_ISDIR(info.st_mode)) {
                format_folder(run, child);
            } else if (S_ISREG(info.st_mode) && is_source_name(name)) {
                format_file(run, child);
            }
        }
        free(child);
        free(entries[i]);
    }
    free(entries);
}

/*
 * Exits with 1 when something could not be formatted, or, with --check, when
 * a file would change, and with 2 for wrong arguments.
 */
int axon_cli_cmd_fmt(int argc, char **argv) {
    fmt_run_t run = {};
    int npaths = 0;
    for (int i = 0; i < argc; i++) {
        if (strcmp(argv[i], "--check") == 0) {
            run.check = true;
        } else if (argv[i][0] == '-' && argv[i][1] != '\0') {
            fprintf(stderr, "axon fmt: unknown option '%s'\n\n", argv[i]);
            axon_cli_print_usage(stderr);
            return 2;
        } else {
            argv[npaths++] = argv[i];
        }
    }
    if (npaths == 0) {
        format_folder(&run, ".");
    }
    for (int i = 0; i < npaths; i++) {
        struct stat info;
        if (stat(argv[i], &info) == 0 && S_ISDIR(info.st_mode)) {
            format_folder(&run, argv[i]);
        } else {
            format_file(&run, argv[i]);
        }
    }
    if (fflush(stdout) != 0) {
        fprintf(stderr, "axon fmt: failed to write output\n");
        run.failed = true;
    }
    return run.failed || (run.check && run.changed > 0) ? 1 : 0;
}
