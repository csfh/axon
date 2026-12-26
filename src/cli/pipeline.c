/*
 * cli/pipeline.c - Shared compile pipeline, per-function BLAKE3 hashing,
 * reachability analysis, and cached PIC object compilation.
 */

#include "cli/internal.h"

#include <errno.h>
#include <inttypes.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <llvm-c/Core.h>

#include "base/time.h"
#include "cache/cache.h"
#include "ir/hash.h"
#include "ir/ir.h"
#include "ir/lower.h"
#include "ir/region.h"
#include "llvmgen/hotswap.h"
#include "llvmgen/llvmgen.h"
#include "modules/loader.h"
#include "report.h"
#include "syntax/lexer.h"
#include "syntax/parser.h"
#include "types/check.h"
#include "xo_rt.h"

/*
 * Loads, checks and lowers `path`. `*out_check` (and the module graph it
 * points to) lives in `arena`. Returns 0, or 1 after printing why not.
 */
static int lower_program(arena_t *arena, const char *command, const char *path,
                         check_t **out_check, ir_module_t *out_ir, xo_profile_t *prof) {
    uint64_t t0 = prof != nullptr ? xo_now_ns() : 0;
    str_t src = {0};
    if (xo_cli_read_source(arena, command, path, &src) != 0) {
        return 1;
    }
    if (prof != nullptr) {
        prof->read_ns = xo_now_ns() - t0;
        t0 = xo_now_ns();
    }

    module_graph_t *graph = arena_new(arena, module_graph_t);
    check_t *checked = arena_new(arena, check_t);
    if (graph == nullptr || checked == nullptr) {
        fprintf(stderr, "xo %s: out of memory\n", command);
        return 1;
    }
    *graph = loader_load(arena, path, src, command);
    module_graph_t mods = *graph;
    if (mods.oom) {
        fprintf(stderr, "xo %s: out of memory\n", command);
        xo_cli_print_loader_diags(&mods, path);
        return 1;
    }
    if (mods.diags.len > 0 || !mods.ok) {
        xo_cli_print_loader_diags(&mods, path);
        return 1;
    }
    if (prof != nullptr) {
        uint64_t now = xo_now_ns();
        prof->parse_ns = now - t0;
        t0 = now;
    }

    diag_array_t diags = {};
    *checked = check_modules(arena, graph, &diags);
    check_t check = *checked;
    if (check.oom) {
        fprintf(stderr, "xo %s: out of memory\n", command);
        xo_cli_print_diags_mods(arena, path, &mods, &diags, nullptr);
        return 1;
    }
    if (!xo_cli_print_diags_mods(arena, path, &mods, &diags, &check.notes)) {
        fprintf(stderr, "xo %s: out of memory\n", command);
        return 1;
    }
    if (diags.len > 0 || check.has_errors) {
        return 1;
    }
    if (prof != nullptr) {
        prof->check_ns = xo_now_ns() - t0;
        t0 = xo_now_ns();
    }

    *out_ir = ir_lower(arena, checked);
    if (!out_ir->ok) {
        if (out_ir->oom) {
            fprintf(stderr, "xo %s: out of memory\n", command);
        } else {
            fprintf(stderr, "xo %s: %s\n", command,
                    out_ir->error != nullptr ? out_ir->error : "IR lowering error");
        }
        return 1;
    }
    if (prof != nullptr) {
        prof->ir_lower_ns = xo_now_ns() - t0;
        t0 = xo_now_ns();
    }

    *out_check = checked;
    return 0;
}

/* `ir_verify()`, with its complaints printed. */
static int verify_ir(const char *command, const char *path, ir_module_t *ir) {
    diag_array_t ir_diags = {};
    if (!ir_verify(ir, &ir_diags)) {
        for (size_t i = 0; i < ir_diags.len; i++) {
            fprintf(stderr, "%s: %s\n", path, ir_diags.items[i].message);
        }
        if (ir_diags.len == 0) {
            fprintf(stderr, "xo %s: IR verification failed\n", command);
        }
        return 1;
    }
    return 0;
}

int xo_cli_compile_to_checked_ir(arena_t *arena, const char *command, const char *path,
                                 check_t **out_check, ir_module_t *out_ir) {
    if (lower_program(arena, command, path, out_check, out_ir, nullptr) != 0) {
        return 1;
    }
    return verify_ir(command, path, out_ir);
}

int xo_cli_compile_to_ir(arena_t *arena, const char *command, const char *path,
                         ir_module_t *out_ir, xo_profile_t *prof) {
    check_t *check = nullptr;
    if (lower_program(arena, command, path, &check, out_ir, prof) != 0) {
        return 1;
    }
    uint64_t t0 = prof != nullptr ? xo_now_ns() : 0;
    if (!ir_infer_regions(out_ir)) {
        if (out_ir->oom) {
            fprintf(stderr, "xo %s: out of memory\n", command);
        } else {
            fprintf(stderr, "xo %s: %s\n", command,
                    out_ir->error != nullptr ? out_ir->error : "region inference error");
        }
        return 1;
    }
    if (prof != nullptr) {
        prof->ir_region_ns = xo_now_ns() - t0;
        t0 = xo_now_ns();
    }

    if (verify_ir(command, path, out_ir) != 0) {
        return 1;
    }
    if (prof != nullptr) {
        prof->ir_verify_ns = xo_now_ns() - t0;
    }
    return 0;
}

/*
 * Shared compile pipeline through `ir_verify()` and `llvmgen_emit()`.
 *
 * Returns 0 on success with `*out_gen` populated. On read failure, OOM,
 * diagnostics, IR verification failure, or LLVM error prints to stderr and
 * returns 1.
 */
int xo_cli_compile_to_llvm(arena_t *arena, const char *command, const char *path,
                           llvmgen_result_t *out_gen, xo_profile_t *prof) {
    ir_module_t ir = {0};
    if (xo_cli_compile_to_ir(arena, command, path, &ir, prof) != 0) {
        return 1;
    }

    uint64_t t0 = prof != nullptr ? xo_now_ns() : 0;
    *out_gen = llvmgen_emit(arena, &ir, path);
    if (!out_gen->ok) {
        if (out_gen->oom) {
            fprintf(stderr, "xo %s: out of memory\n", command);
        } else {
            fprintf(stderr, "xo %s: %s\n", command,
                    out_gen->error != nullptr ? out_gen->error : "LLVM error");
        }
        return 1;
    }
    if (prof != nullptr) {
        prof->llvm_emit_ns = xo_now_ns() - t0;
    }
    return 0;
}

/*
 * Lowers, verifies, and dumps typed xo IR for one source file.
 *
 * Exit codes: 0 clean, 1 on read/OOM/check/verify error, 2 on bad args.
 */

bool xo_cli_build_hash_salt(arena_t *arena, ir_hash_salt_t *out) {
    unsigned major = 0, minor = 0, patch = 0;
    LLVMGetVersion(&major, &minor, &patch);
    char llvm_ver[48];
    snprintf(llvm_ver, sizeof llvm_ver, "%u.%u.%u", major, minor, patch);
    const char *triple = nullptr, *cpu = nullptr, *features = nullptr;
    if (!llvmgen_host_info(arena, &triple, &cpu, &features)) {
        return false;
    }
    const char *llvm_copy = arena_strndup(arena, llvm_ver, strlen(llvm_ver));
    if (llvm_copy == nullptr) {
        return false;
    }
    uint16_t endian_probe = 1;
    uint8_t is_big = (*(const uint8_t *)&endian_probe == 0) ? 1u : 0u;
    *out = (ir_hash_salt_t){
        .xo_version = XO_VERSION,
        .llvm_version = llvm_copy,
        .target_triple = triple,
        .cpu = cpu,
        .features = features,
        .opt_pipeline = "default<O2>",
        .ptr_bits = (uint32_t)(sizeof(void *) * 8u),
        .endianness = is_big,
    };
    return true;
}

bool xo_cli_compute_fn_hashes(arena_t *arena, const ir_module_t *ir,
                              uint8_t (**out_hashes)[XO_BLAKE3_OUT_LEN]) {
    ir_hash_salt_t salt = {0};
    if (!xo_cli_build_hash_salt(arena, &salt)) {
        return false;
    }
    size_t nfns = ir->fns.len;
    uint8_t (*hashes)[XO_BLAKE3_OUT_LEN] = arena_alloc(arena, nfns * XO_BLAKE3_OUT_LEN);
    if (hashes == nullptr) {
        return false;
    }
    if (!ir_hash_functions(arena, ir, &salt, hashes)) {
        return false;
    }
    *out_hashes = hashes;
    return true;
}

/*
 * Discovers all function indices reachable from `<main>` (fn 0) via `IR_CALL`.
 */
bool xo_cli_collect_reachable_fns(arena_t *arena, const ir_module_t *ir,
                                  uint32_t **out_ids, size_t *out_n) {
    size_t nfns = ir->fns.len;
    bool *seen = arena_alloc_zeroed(arena, nfns * sizeof(bool));
    uint32_t *order = arena_alloc(arena, nfns * sizeof(uint32_t));
    if (seen == nullptr || order == nullptr) {
        return false;
    }
    size_t qlen = 0;
    seen[0] = true;
    order[qlen++] = 0;
    for (size_t qi = 0; qi < qlen; qi++) {
        const ir_fn_t *fn = &ir->fns.items[order[qi]];
        for (size_t i = 0; i < fn->insts.len; i++) {
            const ir_inst_t *in = &fn->insts.items[i];
            uint32_t tgt = UINT32_MAX;
            if (in->op == IR_CALL) {
                tgt = in->call.target;
            } else if (in->op == IR_CONST_FN && in->fn_ref.target != INSTANCE_NONE) {
                tgt = in->fn_ref.target;
            } else if (in->op == IR_CLOSURE_NEW) {
                tgt = in->closure_new.target;
            } else if (in->op == IR_SPAWN) {
                tgt = in->spawn.target;
            }
            if (tgt < nfns && !seen[tgt]) {
                seen[tgt] = true;
                order[qlen++] = tgt;
            }
        }
    }
    *out_ids = order;
    *out_n = qlen;
    return true;
}

/* The most threads that compile at once, and the memory each takes at a time. */
static constexpr size_t COMPILE_MAX_THREADS = 16;
static constexpr size_t COMPILE_ARENA_BLOCK = (size_t)256 << 10;
static constexpr size_t COMPILE_STACK = (size_t)8 << 20;

/* The functions to compile, which the threads take one by one. */
typedef struct compile_jobs_t {
    const ir_module_t *ir;
    const uint8_t (*hashes)[XO_BLAKE3_OUT_LEN];
    const uint32_t *fns; /* function of each job */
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
    xo_profile_t prof;
} compile_thread_t;

static void *compile_thread_main(void *arg) {
    compile_thread_t *self = arg;
    compile_jobs_t *jobs = self->jobs;
    while (!atomic_load(&jobs->failed)) {
        size_t i = atomic_fetch_add(&jobs->next, 1);
        if (i >= jobs->njobs) {
            break;
        }
        const char *err = nullptr;
        if (!llvmgen_emit_fn_object(self->arena, jobs->ir, jobs->fns[i], jobs->hashes,
                                    &jobs->objs[i].bytes, &jobs->objs[i].size, &err,
                                    self->timed ? &self->prof : nullptr)) {
            jobs->errs[i] = err != nullptr ? err : "LLVM codegen error";
            atomic_store(&jobs->failed, true);
        }
    }
    return nullptr;
}

/* Adds the time that passed to `prof`, split the way the threads spent theirs. */
static void add_thread_times(xo_profile_t *prof, const compile_thread_t *threads,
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

/*
 * Compiles `fns[0..njobs)` on as many threads as there are processors, this one
 * among them. Copies the objects to `arena`. Returns false and sets `*err_out` to
 * the first error, in the order of `fns`, if one cannot be compiled.
 */
static bool compile_functions(arena_t *arena, const ir_module_t *ir,
                              const uint8_t (*hashes)[XO_BLAKE3_OUT_LEN], const uint32_t *fns,
                              size_t njobs, llvmgen_obj_t *objs, const char **err_out,
                              xo_profile_t *prof) {
    long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
    size_t nthreads = ncpu > 0 ? (size_t)ncpu : 1;
    if (nthreads > COMPILE_MAX_THREADS) nthreads = COMPILE_MAX_THREADS;
    if (nthreads > njobs) nthreads = njobs;

    *err_out = "out of memory";
    compile_thread_t *threads = arena_alloc_zeroed(arena, nthreads * sizeof *threads);
    const char **errs = arena_alloc_zeroed(arena, njobs * sizeof *errs);
    if (threads == nullptr || errs == nullptr) {
        return false;
    }
    uint64_t t0 = prof != nullptr ? xo_now_ns() : 0;
    compile_jobs_t jobs = {
        .ir = ir, .hashes = hashes, .fns = fns, .njobs = njobs, .objs = objs, .errs = errs,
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
        add_thread_times(prof, threads, nthreads, xo_now_ns() - t0);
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

int xo_cli_compile_reachable_objects(arena_t *arena, const char *command,
                                     const ir_module_t *ir, bool use_cache,
                                     fn_obj_bundle_t *out, xo_profile_t *prof) {
    memset(out, 0, sizeof *out);
    bool cache_enabled = use_cache && xo_cache_dir(arena) != nullptr;

    uint64_t t_h0 = prof != nullptr ? xo_now_ns() : 0;
    if (!xo_cli_compute_fn_hashes(arena, ir, &out->all_hashes)) {
        fprintf(stderr, "xo %s: failed to compute per-function hashes\n", command);
        return 1;
    }
    if (prof != nullptr) {
        xo_blake3_hex(out->all_hashes[0], prof->main_hash);
    }

    uint32_t *reach = nullptr;
    size_t n_reach = 0;
    if (!xo_cli_collect_reachable_fns(arena, ir, &reach, &n_reach)) {
        fprintf(stderr, "xo %s: out of memory\n", command);
        return 1;
    }

    /* Deduplicate reachable functions by their 32-byte BLAKE3 hash. */
    uint32_t *uniq = arena_alloc(arena, n_reach * sizeof(uint32_t));
    out->objs = arena_alloc_zeroed(arena, (n_reach + 1) * sizeof(llvmgen_obj_t));
    out->fn_indices = arena_alloc_zeroed(arena, (n_reach + 1) * sizeof(uint32_t));
    out->was_hit = arena_alloc_zeroed(arena, (n_reach + 1) * sizeof(bool));
    if (uniq == nullptr || out->objs == nullptr || out->fn_indices == nullptr ||
        out->was_hit == nullptr) {
        fprintf(stderr, "xo %s: out of memory\n", command);
        return 1;
    }
    size_t n_uniq = 0;
    for (size_t i = 0; i < n_reach; i++) {
        uint32_t fi = reach[i];
        bool dup = false;
        for (size_t j = 0; j < n_uniq; j++) {
            if (memcmp(out->all_hashes[fi], out->all_hashes[uniq[j]], XO_BLAKE3_OUT_LEN) == 0) {
                dup = true;
                break;
            }
        }
        if (!dup) {
            uniq[n_uniq++] = fi;
        }
    }

    uint64_t hits = 0;
    uint64_t misses = 0;
    for (size_t i = 0; i < n_uniq; i++) {
        uint32_t fi = uniq[i];
        const uint8_t *hash = out->all_hashes[fi];
        out->fn_indices[i] = fi;
        if (cache_enabled) {
            const char *cpath = nullptr;
            const uint8_t *cbytes = nullptr;
            size_t csize = 0;
            if (xo_cache_get_fn(arena, hash, &cpath, &cbytes, &csize) &&
                llvmgen_validate_object(cbytes, csize)) {
                out->objs[i] = (llvmgen_obj_t){
                    .bytes = cbytes,
                    .size = csize,
                    .path = cpath,
                    .name = cpath,
                };
                out->was_hit[i] = true;
                hits++;
                continue;
            }
        }
        misses++;
    }
    if (prof != nullptr) {
        prof->hash_ns = xo_now_ns() - t_h0;
        prof->cache_used = cache_enabled;
        prof->cache_hits = hits;
        prof->cache_misses = misses;
        prof->cache_hit = cache_enabled && misses == 0;
    }

    uint32_t *fns = arena_alloc(arena, n_uniq * sizeof *fns);
    llvmgen_obj_t *objs = arena_alloc_zeroed(arena, n_uniq * sizeof *objs);
    if (fns == nullptr || objs == nullptr) {
        fprintf(stderr, "xo %s: out of memory\n", command);
        return 1;
    }
    size_t njobs = 0;
    for (size_t i = 0; i < n_uniq; i++) {
        if (!out->was_hit[i]) {
            fns[njobs++] = uniq[i];
        }
    }
    const char *err = nullptr;
    if (njobs > 0 &&
        !compile_functions(arena, ir, out->all_hashes, fns, njobs, objs, &err, prof)) {
        fprintf(stderr, "xo %s: %s\n", command, err);
        return 1;
    }
    size_t job = 0;
    for (size_t i = 0; i < n_uniq; i++) {
        if (out->was_hit[i]) {
            continue;
        }
        uint32_t fi = uniq[i];
        out->objs[i] = objs[job++];
        char *label = arena_alloc(arena, 70);
        if (label != nullptr) {
            llvmgen_fn_symbol(out->all_hashes[fi], label);
        }
        out->objs[i].name = label;
        if (cache_enabled) {
            (void)xo_cache_put_fn(arena, out->all_hashes[fi], out->objs[i].bytes,
                                  out->objs[i].size);
        }
    }
    out->n_objs = n_uniq;
    return 0;
}

/*
 * Prints one line per specialized function in `ir_fn_t` order:
 *   fn <id> <name> <64-hex>
 * using `<main>` for fn 0.
 */
