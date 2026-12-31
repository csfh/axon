/*
 * llvmgen/lazy/load.c - Loads the LLVM library when it is first called.
 *
 * Loading it takes much longer than most of what `axon` does without it, such as `check` and `fmt`.
 * So the release build is not linked with it, but with the stubs that stubs.sh makes. The first
 * one that is called comes here.
 */

#include "llvmgen/lazy/load.h"

#include <dlfcn.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

void axon_llvm_load(const char *library, const char *names, _Atomic(void *) *at) {
    static bool loaded;
    pthread_mutex_lock(&lock);
    void *lib = loaded ? nullptr : dlopen(library, RTLD_LAZY | RTLD_LOCAL);
    if (!loaded && lib == nullptr) {
        fprintf(stderr, "axon: cannot load LLVM: %s\n", dlerror());
        exit(1);
    }
    for (; !loaded && *names != '\0'; names += strlen(names) + 1) {
        void *fn = dlsym(lib, names);
        if (fn == nullptr) {
            fprintf(stderr, "axon: cannot load LLVM: %s\n", dlerror());
            exit(1);
        }
        atomic_store_explicit(at++, fn, memory_order_release);
    }
    loaded = true;
    pthread_mutex_unlock(&lock);
}
