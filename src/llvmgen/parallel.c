/*
 * llvmgen/parallel.c - Objects of many functions, compiled on all processors.
 */

#include "llvmgen/llvmgen.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The most threads that compile at once, and the memory each takes at a time. */
static constexpr size_t COMPILE_MAX_THREADS = 16;
static constexpr size_t COMPILE_ARENA_BLOCK = (size_t)256 << 10;
static constexpr size_t COMPILE_STACK = (size_t)8 << 20;

/* The functions to compile, which the threads take one by one. */
typedef struct compile_jobs_t {
    const ir_module_t *ir;
    const uint8_t (*hashes)[AXON_BLAKE3_OUT_LEN];
    const uint32_t *fn_slots; /* for a hot swap, or else nullptr */
    const uint32_t *fns; /* function of each job */
    const uint32_t *order; /* the jobs, with the largest first */
    size_t njobs;
    llvmgen_obj_t *objs; /* object of each job, in the arena of its thread */
    const char **errs;   /* why a job failed, or nullptr */
    atomic_size_t next;
    atomic_bool failed;
} compile_jobs_t;

typedef struct compile_thread_t {
    compile_jobs_t *jobs;
    arena_t *arena;
    pthread_t thread;
    bool started;
    bool timed;
    axon_profile_t prof;
} compile_thread_t;

static void *compile_thread_main(void *arg) {
    compile_thread_t *self = arg;
    compile_jobs_t *jobs = self->jobs;
    while (!atomic_load(&jobs->failed)) {
        size_t taken = atomic_fetch_add(&jobs->next, 1);
        if (taken >= jobs->njobs) {
            break;
        }
        size_t i = jobs->order[taken];
        const char *err = nullptr;
        llvmgen_obj_t *obj = &jobs->objs[i];
        axon_profile_t *prof = self->timed ? &self->prof : nullptr;
        bool ok = jobs->fn_slots == nullptr
                      ? llvmgen_emit_fn_object(self->arena, jobs->ir, jobs->fns[i], jobs->hashes,
                                               &obj->bytes, &obj->size, &err, prof)
                      : llvmgen_emit_fn_object_hotswap(self->arena, jobs->ir, jobs->fns[i],
                                                       jobs->hashes, jobs->fn_slots, &obj->bytes,
                                                       &obj->size, &err, prof);
        if (!ok) {
            jobs->errs[i] = err != nullptr ? err : "LLVM codegen error";
            atomic_store(&jobs->failed, true);
        }
    }
    return nullptr;
}

/* Adds the time that passed to `prof`, split the way the threads spent theirs. */
static void add_thread_times(axon_profile_t *prof, const compile_thread_t *threads,
                             size_t nthreads, uint64_t passed) {
    uint64_t emit = 0;
    uint64_t opt = 0;
    uint64_t codegen = 0;
    for (size_t t = 0; t < nthreads; t++) {
        emit += threads[t].prof.llvm_emit_ns;
        opt += threads[t].prof.llvm_opt_ns;
        codegen += threads[t].prof.llvm_codegen_ns;
    }
    double all = (double)(emit + opt + codegen);
    if (all > 0.0) {
        prof->llvm_emit_ns += (uint64_t)((double)passed * ((double)emit / all));
        prof->llvm_opt_ns += (uint64_t)((double)passed * ((double)opt / all));
        prof->llvm_codegen_ns += (uint64_t)((double)passed * ((double)codegen / all));
    }
}

/* A job, by how much there is to compile. */
typedef struct job_size_t {
    size_t insts;
    uint32_t job;
} job_size_t;

static int compare_jobs(const void *a, const void *b) {
    const job_size_t *x = a;
    const job_size_t *y = b;
    return x->insts != y->insts ? (x->insts < y->insts ? 1 : -1) : (x->job > y->job) - (x->job < y->job);
}

/* The jobs with the largest first: one that starts last keeps all other threads waiting. */
static uint32_t *order_jobs(arena_t *arena, const ir_module_t *ir, const uint32_t *fns,
                            size_t njobs) {
    job_size_t *sizes = arena_alloc(arena, njobs * sizeof *sizes);
    uint32_t *order = arena_alloc(arena, njobs * sizeof *order);
    if (sizes == nullptr || order == nullptr) {
        return nullptr;
    }
    for (size_t i = 0; i < njobs; i++) {
        sizes[i] = (job_size_t){.insts = ir->fns.items[fns[i]].insts.len, .job = (uint32_t)i};
    }
    qsort(sizes, njobs, sizeof *sizes, compare_jobs);
    for (size_t i = 0; i < njobs; i++) {
        order[i] = sizes[i].job;
    }
    return order;
}

bool llvmgen_emit_fn_objects(arena_t *arena, const ir_module_t *ir,
                             const uint8_t (*hashes)[AXON_BLAKE3_OUT_LEN], const uint32_t *fn_slots,
                             const uint32_t *fns, size_t njobs, llvmgen_obj_t *objs,
                             const char **err_out, axon_profile_t *prof) {
    if (njobs == 0) {
        return true;
    }
    long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
    size_t nthreads = ncpu > 0 ? (size_t)ncpu : 1;
    if (nthreads > COMPILE_MAX_THREADS) nthreads = COMPILE_MAX_THREADS;
    if (nthreads > njobs) nthreads = njobs;

    *err_out = "out of memory";
    compile_thread_t *threads = arena_alloc_zeroed(arena, nthreads * sizeof *threads);
    const char **errs = arena_alloc_zeroed(arena, njobs * sizeof *errs);
    const uint32_t *order = order_jobs(arena, ir, fns, njobs);
    if (threads == nullptr || errs == nullptr || order == nullptr) {
        return false;
    }
    uint64_t t0 = prof != nullptr ? axon_now_ns() : 0;
    compile_jobs_t jobs = {
        .ir = ir, .hashes = hashes, .fn_slots = fn_slots, .fns = fns, .order = order,
        .njobs = njobs, .objs = objs, .errs = errs,
    };
    pthread_attr_t attr;
    bool have_attr = pthread_attr_init(&attr) == 0;
    if (have_attr) {
        (void)pthread_attr_setstacksize(&attr, COMPILE_STACK);
    }
    for (size_t t = 0; t < nthreads; t++) {
        threads[t].jobs = &jobs;
        threads[t].timed = prof != nullptr;
        threads[t].arena = arena_create(COMPILE_ARENA_BLOCK);
        /* A thread that cannot start leaves its share to the others. */
        threads[t].started =
            t > 0 && threads[t].arena != nullptr &&
            pthread_create(&threads[t].thread, have_attr ? &attr : nullptr, compile_thread_main,
                           &threads[t]) == 0;
    }
    if (have_attr) {
        (void)pthread_attr_destroy(&attr);
    }
    bool ok = threads[0].arena != nullptr;
    if (ok) {
        (void)compile_thread_main(&threads[0]);
    } else {
        atomic_store(&jobs.failed, true);
    }
    for (size_t t = 1; t < nthreads; t++) {
        if (threads[t].started) {
            (void)pthread_join(threads[t].thread, nullptr);
        }
    }
    if (prof != nullptr) {
        add_thread_times(prof, threads, nthreads, axon_now_ns() - t0);
    }
    for (size_t i = 0; i < njobs && ok; i++) {
        if (errs[i] != nullptr) {
            const char *err = arena_strdup(arena, errs[i]);
            *err_out = err != nullptr ? err : "out of memory";
            ok = false;
        }
    }
    for (size_t i = 0; i < njobs && ok; i++) {
        uint8_t *copy = arena_alloc(arena, objs[i].size);
        if (copy == nullptr) {
            ok = false;
            break;
        }
        memcpy(copy, objs[i].bytes, objs[i].size);
        objs[i].bytes = copy;
    }
    for (size_t t = 0; t < nthreads; t++) {
        arena_destroy(threads[t].arena);
    }
    return ok;
}
