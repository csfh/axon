/*
 * cheader/load.c - Opens the libraries of headers in this process, for `axon run`.
 */

#include "cheader/internal.h"

#include <dlfcn.h>
#include <stdio.h>
#include <string.h>

/* The libraries of one header. */
typedef struct opened_t {
    void **handles;
    uint32_t len;
    bool tried;
    const char *problem; /* why one of them could not be opened, or NULL */
} opened_t;

/* Opens `-lname`, first in the directories that `-L` options before or after it name. */
static void *open_named(const c_header_t *header, const char *name) {
    char path[4096];
    for (uint32_t i = 0; i < header->nlibs; i++) {
        if (strncmp(header->libs[i], "-L", 2) == 0) {
            int n = snprintf(path, sizeof path, "%s/lib%s.so", header->libs[i] + 2, name);
            void *handle = n > 0 && (size_t)n < sizeof path ? dlopen(path, RTLD_LAZY) : nullptr;
            if (handle != nullptr) {
                return handle;
            }
        }
    }
    snprintf(path, sizeof path, "lib%s.so", name);
    return dlopen(path, RTLD_LAZY);
}

static bool open_libs(arena_t *arena, const c_header_t *header, opened_t *out) {
    out->tried = true;
    out->handles = arena_alloc(arena, (header->nlibs + 1) * sizeof *out->handles);
    if (out->handles == nullptr) {
        return false;
    }
    for (uint32_t i = 0; i < header->nlibs; i++) {
        const char *lib = header->libs[i];
        if (lib[0] == '-' && strncmp(lib, "-l", 2) != 0) {
            continue;
        }
        void *handle = lib[0] == '-' ? open_named(header, lib + 2) : dlopen(lib, RTLD_LAZY);
        if (handle != nullptr) {
            out->handles[out->len++] = handle;
        } else if (out->problem == nullptr) {
            const char *why = dlerror();
            out->problem = arena_strndup(arena, why, strlen(why));
        }
    }
    return true;
}

bool c_load_fns(arena_t *arena, const c_table_t *table, const bool *used, void **addresses,
                const char **error) {
    opened_t *opened = arena_alloc_zeroed(arena, (table->headers.len + 1) * sizeof *opened);
    if (opened == nullptr) {
        *error = "out of memory";
        return false;
    }
    for (size_t i = 0; i < table->fns.len; i++) {
        if (!used[i]) {
            continue;
        }
        const c_fn_t *fn = &table->fns.items[i];
        const c_header_t *header = &table->headers.items[fn->header];
        opened_t *libs = &opened[fn->header];
        if (!libs->tried && !open_libs(arena, header, libs)) {
            *error = "out of memory";
            return false;
        }
        addresses[i] = nullptr;
        for (uint32_t k = 0; k < libs->len && addresses[i] == nullptr; k++) {
            addresses[i] = dlsym(libs->handles[k], fn->symbol);
        }
        if (addresses[i] == nullptr) {
            /* What every program has: the library of C itself. */
            addresses[i] = dlsym(RTLD_DEFAULT, fn->symbol);
        }
        if (addresses[i] == nullptr) {
            char text[512];
            if (libs->problem != nullptr) {
                snprintf(text, sizeof text, "cannot open the library of c/%s: %s", header->path,
                         libs->problem);
            } else {
                snprintf(text, sizeof text, "cannot call '%s' of c/%s: %s", fn->symbol,
                         header->path,
                         libs->len > 0 ? "its library does not have it"
                                       : "found no library for this header");
            }
            *error = arena_strndup(arena, text, strlen(text));
            return false;
        }
    }
    return true;
}
