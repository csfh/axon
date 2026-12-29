/*
 * tests/unit/ir/bounds/expr.c - Unit tests for src/ir/bounds/expr.c.
 */

#include <stdio.h>
#include <string.h>

#include "base/arena.h"
#include "ir/bounds/internal.h"
#include "ir/effects.h"
#include "ir/ir.h"
#include "ir/lower.h"
#include "syntax/lexer.h"
#include "syntax/parser.h"
#include "test.h"
#include "types/check.h"

typedef enum : uint8_t { CHANGES, FIXED, UP, DOWN } index_t;

/*
 * What the index `index` is in the loop over `i` of a function with lists `xs` and `rows`
 * and numbers `k` and `c`, where each round also does `more`.
 */
static index_t kind_of(const char *index, const char *more) {
    char text[512];
    snprintf(text, sizeof text,
             "$ g = (rows) {\n  ~ rows[0] = [1]\n  ^ 0\n}\n"
             "$ f = (xs, rows, k) {\n  ~ c = 0\n  ~ t = 0\n  * %s: 0..9 {\n"
             "    ~ t = t + xs[%s]\n    %s\n  }\n  ^ t + c\n}\n^ f([1], [[1]], 1) + g([[1]])\n",
             strchr(index, 'i') != nullptr || strchr(more, 'i') != nullptr ? "i" : "_", index,
             more);
    arena_t *arena = arena_create(128 * 1024);
    diag_array_t diags = {0};
    str_t src = {.ptr = text, .len = strlen(text)};
    token_array_t toks = lex_file(arena, src, &diags);
    ast_t ast = parse_tokens(arena, src, &toks, &diags);
    check_t chk = check_file(arena, &ast, &diags);
    CHECK(!chk.oom && diags.len == 0);
    ir_module_t ir = ir_lower(arena, &chk);
    CHECK(ir.ok && ir_find_call_effects(&ir));
    index_t kind = CHANGES;
    for (size_t f = 1; f < ir.fns.len; f++) {
        const ir_fn_t *fn = &ir.fns.items[f];
        if (!str_eq_cstr(fn->name, "f")) {
            continue;
        }
        /* The body is one block; the loop also has the latch and the step after it. */
        block_id_array_t blocks = {0};
        loop_var_t var = {0};
        for (size_t b = 0; b < fn->blocks.len; b++) {
            const ir_block_t *blk = &fn->blocks.items[b];
            if (bounds_is_label(blk, "for.body") || bounds_is_label(blk, "for.latch") ||
                bounds_is_label(blk, "for.inc")) {
                CHECK(array_push(arena, &blocks, (ir_block_id_t)b));
            }
            if (bounds_is_label(blk, "for.inc")) {
                var.cur = fn->insts.items[blk->first_inst].slot_op.slot;
            }
        }
        const ir_block_t *body = &fn->blocks.items[blocks.items[0]];
        bounds_expr_t at = {.first = body->first_inst};
        for (uint32_t k = 0; k < body->inst_count; k++) {
            const ir_inst_t *in = &fn->insts.items[body->first_inst + k];
            if (in->op == IR_STORE_SLOT && k < 3) {
                var.idx = in->slot_op.slot;
            }
            if (in->op == IR_BINOP && in->tok_op == TOK_PLUS && at.before != 0 &&
                fn->insts.items[at.before].result == in->binop.rhs) {
                break; /* `t + xs[..]`: the read before it is the one */
            }
            if (in->op == IR_LIST_GET) {
                at.before = body->first_inst + k;
                at.val = in->binop.rhs;
            }
        }
        loop_writes_t writes;
        bool oom = false;
        CHECK(bounds_find_writes(arena, &ir, fn, &blocks, &writes, &oom));
        int step = bounds_expr_step(fn, &writes, var, at);
        kind = bounds_expr_is_fixed(fn, &writes, at) ? FIXED
               : step > 0                            ? UP
               : step < 0                            ? DOWN
                                                     : CHANGES;
    }
    arena_destroy(arena);
    return kind;
}

static void test_steps(void) {
    CHECK(kind_of("i", "") == UP);
    CHECK(kind_of("i - 1", "") == UP);
    CHECK(kind_of("k * 3 + i + 1", "") == UP);
    CHECK(kind_of("k - i", "") == DOWN);
    CHECK(kind_of("k - (3 - i)", "") == UP);
    CHECK(kind_of("i * 2", "") == CHANGES);
    CHECK(kind_of("i + i", "") == CHANGES);
    CHECK(kind_of("i + c", "") == UP);
    CHECK(kind_of("i + c", "~ c = c + 1") == CHANGES);
}

static void test_fixed(void) {
    CHECK(kind_of("k", "") == FIXED);
    CHECK(kind_of("k * 2 - 1", "") == FIXED);
    CHECK(kind_of("c", "") == FIXED);
    CHECK(kind_of("c", "~ c = i") == CHANGES);
    /* A guard asks about the divisor first. */
    CHECK(kind_of("k / 2", "") == FIXED);
    CHECK(kind_of("i % 2", "") == CHANGES);
}

static void test_elements(void) {
    CHECK(kind_of("xs[k]", "") == FIXED);
    CHECK(kind_of("xs[k] + i", "") == UP);
    CHECK(kind_of("xs[k]", "~ xs[0] = 1") == CHANGES);
    CHECK(kind_of("rows[k][0]", "~ rows[0][0] = 1") == CHANGES);
    /* A list may get longer, which an append to one of another type does not do. */
    CHECK(kind_of("rows[k].len", "") == FIXED);
    CHECK(kind_of("rows[k].len", "~ xs[] = 1") == CHANGES);
    CHECK(kind_of("rows.len - i", "~ xs[] = 1") == DOWN);
    /* An append replaces nothing; other code may. */
    CHECK(kind_of("xs[k]", "~ xs[] = 1") == FIXED);
    CHECK(kind_of("rows[k][0]", "~ t = t + g(rows)") == CHANGES);
    CHECK(kind_of("xs[k]", "~ t = t + g(rows)") == FIXED);
}

int main(void) {
    RUN(test_steps);
    RUN(test_fixed);
    RUN(test_elements);
    return test_failures != 0;
}
