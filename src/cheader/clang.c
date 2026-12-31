/*
 * cheader/clang.c - Loads libclang (see clang.h).
 */

#include "cheader/clang.h"

#include <dlfcn.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include <llvm-c/Core.h>

static clang_t clang;
static pthread_once_t clang_once = PTHREAD_ONCE_INIT;

/*
 * Opens the libclang of the LLVM that Axon has, or else any. AXON_LIBCLANG names one; then no other
 * will do.
 */
static void *open_library(void) {
    const char *named = getenv("AXON_LIBCLANG");
    if (named != nullptr && named[0] != '\0') {
        return dlopen(named, RTLD_NOW | RTLD_LOCAL);
    }
    unsigned major = 0;
    unsigned minor = 0;
    unsigned patch = 0;
    LLVMGetVersion(&major, &minor, &patch);
    char names[5][64];
    snprintf(names[0], sizeof names[0], "libclang.so.%u.%u", major, minor);
    snprintf(names[1], sizeof names[1], "libclang-%u.so.%u", major, major);
    snprintf(names[2], sizeof names[2], "libclang-%u.so.1", major);
    snprintf(names[3], sizeof names[3], "libclang.so.%u", major);
    snprintf(names[4], sizeof names[4], "libclang.so");
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
        void *lib = dlopen(names[i], RTLD_NOW | RTLD_LOCAL);
        if (lib != nullptr) {
            return lib;
        }
    }
    return nullptr;
}

/* clang looks for its own headers next to the program that it is in, which is Axon here. */
static void find_resources(void) {
    static char dir[PATH_MAX + 64];
    char path[PATH_MAX];
    Dl_info info;
    if (dladdr((void *)(uintptr_t)clang.createIndex, &info) == 0 ||
        realpath(info.dli_fname, path) == nullptr) {
        return;
    }
    cx_string_t version = clang.getClangVersion();
    const char *number = strstr(clang.getCString(version), "version ");
    int major = number != nullptr ? atoi(number + strlen("version ")) : 0;
    clang.disposeString(version);
    char *slash = strrchr(path, '/');
    if (major <= 0 || slash == nullptr) {
        return;
    }
    *slash = '\0';
    snprintf(dir, sizeof dir, "%s/clang/%d", path, major);
    struct stat sb;
    if (stat(dir, &sb) == 0 && S_ISDIR(sb.st_mode)) {
        clang.resources = dir;
    }
}

static void load(void) {
    void *lib = open_library();
    if (lib == nullptr) {
        clang.why_not = "C headers are read by libclang, which is not here: install clang";
        return;
    }
#define FIND(ret, name, args)                                                                    \
    clang.name = (ret(*) args)(uintptr_t)dlsym(lib, "clang_" #name);                             \
    if (clang.name == nullptr) {                                                                 \
        clang.why_not = "this libclang is too old to read C headers: it has no clang_" #name;    \
        return;                                                                                  \
    }
    CLANG_FUNCTIONS(FIND)
#undef FIND
    find_resources();
}

const clang_t *clang_load(void) {
    (void)pthread_once(&clang_once, load);
    return &clang;
}
