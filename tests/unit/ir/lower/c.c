/*
 * tests/unit/ir/lower/c.c - Unit tests for src/ir/lower/c.c: what a call of a C function becomes,
 * what of it the verifier refuses, and what of it the hash of a function depends on.
 */

#include <stddef.h>
#include <string.h>

#include "../../../c/things.h"
#include "base/arena.h"
#include "cheader/cheader.h"
#include "ir/hash.h"
#include "ir/ir.h"
#include "ir/lower.h"
#include "ir/region.h"
#include "modules/loader.h"
#include "test.h"
#include "types/check.h"

static const char SOURCE[] = "/ c/things\n"
                             "~ box\n"
                             "things.open('a', 5, &box)\n"
                             "~ w\n"
                             "things.size(&w, 0)\n"
                             "^ w\n";

static const char READS[] = "/ c/things\n"
                            "~ event\n"
                            "things.next_event(&event)\n"
                            "& {\n"
                            "  $ picture = things.picture_of(1)\n"
                            "  $ _ = <i64> event.type + <i64> picture.pixels[2] + <i64> picture.h\n"
                            "}\n";

/* The module for `source`. Its `ok` is false if anything goes wrong. */
static ir_module_t lower_text(arena_t *arena, const char *source) {
    str_t src = {.ptr = source, .len = strlen(source)};
    module_graph_t mods = loader_load(arena, "test.axon", src, "test");
    diag_array_t diags = {0};
    check_t check = check_modules(arena, &mods, &diags);
    if (!mods.ok || mods.diags.len > 0 || check.oom || diags.len > 0) {
        return (ir_module_t){0};
    }
    /* `check` has to last as long as the module, which points into it. */
    check_t *kept = arena_alloc(arena, sizeof *kept);
    if (kept == nullptr) {
        return (ir_module_t){0};
    }
    *kept = check;
    return ir_lower(arena, kept);
}

static ir_module_t lower(arena_t *arena) {
    return lower_text(arena, SOURCE);
}

/* The `nth` instruction `op` in `<main>`, or NULL. */
static ir_inst_t *find_op(ir_module_t *ir, ir_op_t op, int nth) {
    ir_fn_t *fn = &ir->fns.items[0];
    for (size_t i = 0; i < fn->insts.len; i++) {
        if (fn->insts.items[i].op == op && nth-- == 0) {
            return &fn->insts.items[i];
        }
    }
    return nullptr;
}

static ir_inst_t *find_call(ir_module_t *ir, int nth) {
    return find_op(ir, IR_CCALL, nth);
}

static void test_calls(void) {
    arena_t *arena = arena_create(256 * 1024);
    REQUIRE(arena != nullptr);
    ir_module_t ir = lower(arena);
    REQUIRE(ir.ok);
    const ir_fn_t *fn = &ir.fns.items[0];

    const ir_inst_t *open = find_call(&ir, 0);
    REQUIRE(open != nullptr);
    CHECK(strcmp(ir.c->fns.items[open->ccall.fn].symbol, "things_open") == 0);
    CHECK(open->ccall.arg_count == 3 && open->ccall.ref_count == 1);
    CHECK(fn->c_refs.items[open->ccall.ref_start].arg == 2);
    CHECK(fn->c_refs.items[open->ccall.ref_start].is_out);
    CHECK(!open->ccall.sets_lists);
    /* What it returns, and the pointer that it wrote. */
    const tuple_sig_t *parts = type_tuple_sig(ir.types, open->type);
    REQUIRE(parts != nullptr && parts->nelems == 2);
    CHECK(parts->elems[0] == TYPE_I32 && type_is_c_ptr(ir.types, parts->elems[1]));

    const ir_inst_t *size = find_call(&ir, 1);
    REQUIRE(size != nullptr);
    CHECK(size->ccall.ref_count == 1);
    CHECK(fn->c_refs.items[size->ccall.ref_start].arg == 0);
    CHECK(find_call(&ir, 2) == nullptr);
    arena_destroy(arena);
}

enum { WRONG_FN, FEW_ARGS, WRONG_SLOT, NO_OUT, NO_REF, WRONG_RESULT, OTHER_REF, NWRONG };

static void test_verify(void) {
    for (int wrong = -1; wrong < NWRONG; wrong++) {
        arena_t *arena = arena_create(256 * 1024);
        REQUIRE(arena != nullptr);
        ir_module_t ir = lower(arena);
        REQUIRE(ir.ok);
        ir_inst_t *open = find_call(&ir, 0);
        REQUIRE(open != nullptr);
        ir_c_ref_t *ref = &ir.fns.items[0].c_refs.items[open->ccall.ref_start];
        switch (wrong) {
        case WRONG_FN: open->ccall.fn = (uint32_t)ir.c->fns.len; break;
        case FEW_ARGS: open->ccall.arg_count--; break;
        case WRONG_SLOT: ref->slot = (ir_slot_id_t)ir.fns.items[0].slots.len; break;
        case NO_OUT: ref->is_out = false; break;
        case NO_REF: open->ccall.ref_count = 0; break;
        case WRONG_RESULT: open->type = TYPE_I32; break;
        case OTHER_REF: ref->arg = 1; break;
        default: break;
        }
        diag_array_t diags = {0};
        CHECK(ir_verify(&ir, &diags) == (wrong < 0));
        arena_destroy(arena);
    }
}

/* Puts the hash of `<main>` in `out`, for headers that `change` made different. */
static void hash_with(int change, uint8_t out[AXON_BLAKE3_OUT_LEN]) {
    arena_t *arena = arena_create(256 * 1024);
    REQUIRE(arena != nullptr);
    ir_module_t ir = lower(arena);
    REQUIRE(ir.ok && ir_infer_regions(&ir));
    const ir_inst_t *open = find_call(&ir, 0);
    REQUIRE(open != nullptr);
    c_fn_t *fn = &((c_table_t *)ir.c)->fns.items[open->ccall.fn];
    if (change == 1) {
        fn->symbol = "things_open_2";
    } else if (change == 2) {
        fn->params[0].is_text = false;
    } else if (change == 3) {
        fn->params[1].type = fn->params[0].type;
    }
    ir_hash_salt_t salt = {.axon_version = "1", .llvm_version = "1", .target_triple = "", .cpu = "",
                           .features = "", .opt_pipeline = "", .ptr_bits = 64};
    uint8_t(*hashes)[AXON_BLAKE3_OUT_LEN] =
        arena_alloc(arena, ir.fns.len * sizeof *hashes);
    REQUIRE(hashes != nullptr && ir_hash_functions(arena, &ir, &salt, hashes));
    memcpy(out, hashes[0], AXON_BLAKE3_OUT_LEN);
    arena_destroy(arena);
}

static void test_hash(void) {
    uint8_t first[AXON_BLAKE3_OUT_LEN];
    uint8_t other[AXON_BLAKE3_OUT_LEN];
    hash_with(0, first);
    hash_with(0, other);
    CHECK(memcmp(first, other, sizeof first) == 0);
    for (int change = 1; change <= 3; change++) {
        hash_with(change, other);
        CHECK(memcmp(first, other, sizeof first) != 0);
    }
}

enum { NO_ALIGN, FLOAT_INDEX, NOT_A_PTR, NOT_A_UNION, NREADS_WRONG };

/* What is behind a pointer, and a member of a union. */
static void test_reads(void) {
    for (int wrong = -1; wrong < NREADS_WRONG; wrong++) {
        arena_t *arena = arena_create(256 * 1024);
        REQUIRE(arena != nullptr);
        ir_module_t ir = lower_text(arena, READS);
        REQUIRE(ir.ok);
        ir_inst_t *member = find_op(&ir, IR_C_MEMBER, 0);
        ir_inst_t *pixels = find_op(&ir, IR_C_LOAD, 0);
        ir_inst_t *pixel = find_op(&ir, IR_C_LOAD, 1);
        ir_inst_t *height = find_op(&ir, IR_C_LOAD, 2);
        REQUIRE(member != nullptr && pixels != nullptr && pixel != nullptr && height != nullptr);
        CHECK(member->type == TYPE_UI32);
        CHECK(pixels->c_mem.offset == 8 && pixels->c_mem.index == IR_VAL_NONE);
        CHECK(pixel->type == TYPE_UI8 && pixel->c_mem.stride == 1);
        CHECK(pixel->c_mem.index != IR_VAL_NONE && pixel->c_mem.index_type == TYPE_I64);
        CHECK(height->type == TYPE_I32 && height->c_mem.offset == 4);
        switch (wrong) {
        case NO_ALIGN: height->c_mem.align = 0; break;
        case FLOAT_INDEX: pixel->c_mem.index_type = TYPE_F64; break;
        case NOT_A_PTR: height->aux_type = TYPE_I64; break;
        case NOT_A_UNION: member->aux_type = TYPE_UI32; break;
        default: break;
        }
        diag_array_t diags = {0};
        CHECK(ir_verify(&ir, &diags) == (wrong < 0));
        arena_destroy(arena);
    }
}

static const char WRITES[] = "/ c/things\n"
                             "& {\n"
                             "  ~ canvas = things.new_canvas(1)\n"
                             "  ~ canvas.next.center.y = 2\n"
                             "  ~ canvas.corners[3].x = 1\n"
                             "  ~ canvas.pixels[0] = 7\n"
                             "}\n";

enum { NOTHING, TO_CONST, NO_ADDRESS, NWRITES_WRONG };

/* The place is the last pointer on the way, and how far from there. */
static void test_writes(void) {
    for (int wrong = -1; wrong < NWRITES_WRONG; wrong++) {
        arena_t *arena = arena_create(256 * 1024);
        REQUIRE(arena != nullptr);
        ir_module_t ir = lower_text(arena, WRITES);
        REQUIRE(ir.ok);
        ir_inst_t *y = find_op(&ir, IR_C_STORE, 0);
        ir_inst_t *x = find_op(&ir, IR_C_STORE, 1);
        ir_inst_t *pixel = find_op(&ir, IR_C_STORE, 2);
        REQUIRE(y != nullptr && x != nullptr && pixel != nullptr);
        uint32_t center = offsetof(things_canvas, center);
        CHECK(y->c_mem.index == IR_VAL_NONE && y->c_mem.offset == center + sizeof(float));
        CHECK(x->c_mem.index != IR_VAL_NONE && x->c_mem.offset == 0);
        CHECK(x->c_mem.stride == sizeof(things_point) && x->c_mem.align == alignof(float));
        CHECK(pixel->c_mem.stride == 2 && pixel->type == TYPE_UNIT);
        CHECK(pixel->result == IR_VAL_NONE && !type_is_c_const(ir.types, pixel->aux_type));
        const c_table_t *table = ir.c;
        switch (wrong) {
        case NOTHING: pixel->c_mem.val = IR_VAL_NONE; break;
        case TO_CONST:
            ((c_table_t *)table)->types.items[type_get(ir.types, pixel->aux_type)->c_type]
                .is_const = true;
            break;
        case NO_ADDRESS: y->c_mem.ptr = ir.fns.items[0].nvalues; break;
        default: break;
        }
        diag_array_t diags = {0};
        CHECK(ir_verify(&ir, &diags) == (wrong < 0));
        arena_destroy(arena);
    }
}

int main(void) {
    RUN(test_calls);
    RUN(test_verify);
    RUN(test_hash);
    RUN(test_reads);
    RUN(test_writes);
    return test_failures != 0;
}
