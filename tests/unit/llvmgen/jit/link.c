/*
 * tests/unit/llvmgen/jit/link.c - Unit tests for src/llvmgen/jit/link.c.
 */

#include <stdlib.h>
#include <string.h>

#include "base/arena.h"
#include "ir/hash.h"
#include "ir/ir.h"
#include "ir/lower.h"
#include "ir/region.h"
#include "llvmgen/jit/internal.h"
#include "syntax/lexer.h"
#include "syntax/parser.h"
#include "test.h"
#include "types/check.h"

static constexpr size_t MAX_FNS = 8;

typedef struct program_t {
    llvmgen_obj_t objs[MAX_FNS];
    size_t n;
    char main_symbol[72];
} program_t;

/* Compiles each function of a program to an object. */
static void compile(arena_t *arena, const char *text, program_t *out) {
    *out = (program_t){0};
    str_t src = {.ptr = text, .len = strlen(text)};
    diag_array_t diags = {0};
    token_array_t toks = lex_file(arena, src, &diags);
    ast_t ast = parse_tokens(arena, src, &toks, &diags);
    check_t chk = check_file(arena, &ast, &diags);
    REQUIRE(!chk.oom && diags.len == 0);
    ir_module_t ir = ir_lower(arena, &chk);
    REQUIRE(ir.ok && ir.fns.len <= MAX_FNS);
    REQUIRE(ir_infer_regions(&ir));
    ir_hash_salt_t salt = {.axon_version = "1", .llvm_version = "1", .target_triple = "", .cpu = "",
                           .features = "", .opt_pipeline = "default<O2>", .ptr_bits = 64};
    uint8_t hashes[MAX_FNS][AXON_BLAKE3_OUT_LEN];
    REQUIRE(ir_hash_functions(arena, &ir, &salt, hashes));
    for (uint32_t i = 0; i < ir.fns.len; i++) {
        const char *err = nullptr;
        llvmgen_obj_t *obj = &out->objs[out->n++];
        REQUIRE(llvmgen_emit_fn_object(arena, &ir, i, hashes, &obj->bytes, &obj->size, &err,
                                       nullptr));
    }
    llvmgen_fn_symbol(hashes[0], out->main_symbol);
}

/* Calls another object, loads numbers from its constants, and calls the C library. */
static const char SOURCE[] =
    "$ count = (r, a, b) {\n"
    "  ? r > 1.0 {\n"
    "    ^ count(r - 1.0, a, b) + count(r - 2.0, b, a)\n"
    "  }\n"
    "  ? a == b {\n"
    "    ^ 0.0\n"
    "  }\n"
    "  ^ 3.5\n"
    "}\n"
    "^ <i64> (count(3.0, \"a text\", \"b text\") * 100.0)\n";

static void test_runs(void) {
    arena_t *arena = arena_create(256 * 1024);
    REQUIRE(arena != nullptr);
    program_t p;
    compile(arena, SOURCE, &p);
    lg_linked_t linked = {0};
#if defined(__x86_64__) && defined(__linux__)
    REQUIRE(lg_link(arena, p.objs, p.n, nullptr, 0, p.main_symbol, &linked));
    int64_t (*entry)(void) = (int64_t (*)(void))(uintptr_t)linked.entry;
    CHECK(entry() == 1050);
    lg_unlink(&linked);
    CHECK(linked.mem == nullptr);

    /* A known function comes before one of the C library. */
    lg_symbol_t known = {.name = "bcmp", .address = (void *)(uintptr_t)&strncmp};
    REQUIRE(lg_link(arena, p.objs, p.n, &known, 1, p.main_symbol, &linked));
    lg_unlink(&linked);

    /* Without an object that is called, with one twice, and without the entry. */
    CHECK(!lg_link(arena, p.objs, 1, nullptr, 0, p.main_symbol, &linked));
    llvmgen_obj_t twice[3] = {p.objs[0], p.objs[1], p.objs[1]};
    CHECK(!lg_link(arena, twice, 3, nullptr, 0, p.main_symbol, &linked));
    CHECK(!lg_link(arena, p.objs, p.n, nullptr, 0, "nothing", &linked));
#else
    CHECK(!lg_link(arena, p.objs, p.n, nullptr, 0, p.main_symbol, &linked));
#endif
    arena_destroy(arena);
}

/* An object that is damaged is refused or linked into something, but does no harm on the way. */
static void test_damaged(void) {
    arena_t *arena = arena_create(256 * 1024);
    REQUIRE(arena != nullptr);
    program_t p;
    compile(arena, SOURCE, &p);
    srand(1);
    for (size_t i = 0; i < p.n; i++) {
        const uint8_t *whole = p.objs[i].bytes;
        size_t size = p.objs[i].size;
        for (size_t round = 0; round < 3000; round++) {
            arena_t *scratch = arena_create(64 * 1024);
            REQUIRE(scratch != nullptr);
            size_t kept = round % 4 == 0 ? (size_t)rand() % size : size;
            uint8_t *bytes = malloc(kept + 1);
            REQUIRE(bytes != nullptr);
            uint8_t *exact = realloc(bytes, kept > 0 ? kept : 1); /* so that reading on is seen */
            memcpy(exact, whole, kept);
            for (int k = rand() % 4; k > 0 && kept > 0; k--) {
                exact[(size_t)rand() % kept] = (uint8_t)(rand() % 3 == 0 ? 0xFF : rand());
            }
            llvmgen_obj_t objs[MAX_FNS];
            memcpy(objs, p.objs, sizeof objs);
            objs[i] = (llvmgen_obj_t){.bytes = exact, .size = kept};
            lg_linked_t linked = {0};
            if (lg_link(scratch, objs, p.n, nullptr, 0, p.main_symbol, &linked)) {
                CHECK(lg_can_link(exact, kept));
                lg_unlink(&linked);
            }
            free(exact);
            arena_destroy(scratch);
        }
    }
    CHECK(!lg_can_link(nullptr, 0));
    arena_destroy(arena);
}

int main(void) {
    RUN(test_runs);
    RUN(test_damaged);
    return test_failures != 0;
}
