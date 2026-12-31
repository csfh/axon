/*
 * llvmgen/emit/text.c - Comparing with texts that are known, and finding the arm of a match.
 *
 * A match, or a chain of `?`, compares one value with one constant after the other. As a `switch`
 * LLVM finds the right one in a few steps, and has much less to optimize. For texts there is one
 * for the length, and then one for up to 8 of their bytes as a number.
 */

#include "llvmgen/internal.h"

#include <stdlib.h>
#include <string.h>

static constexpr uint32_t WORD = 8;

/* The type of a number of `n` bytes, at most 8. */
static LLVMTypeRef bytes_type(gen_t *g, uint32_t n) {
    return LLVMIntTypeInContext(g->ctx, 8 * n);
}

/* What the `n` bytes at `text` are as such a number. */
static uint64_t word_of(const char *text, uint32_t n) {
    uint64_t word = 0;
    for (uint32_t i = 0; i < n; i++) {
        word |= (uint64_t)(uint8_t)text[i] << (8 * i);
    }
    return word;
}

/* The `n` bytes at `at` behind `ptr`, as a number. */
static LLVMValueRef load_word(gen_t *g, LLVMValueRef ptr, uint32_t at, uint32_t n) {
    LLVMValueRef offset = LLVMConstInt(LLVMInt64TypeInContext(g->ctx), at, 0);
    LLVMValueRef from =
        LLVMBuildGEP2(g->builder, LLVMInt8TypeInContext(g->ctx), ptr, &offset, 1, "wordp");
    LLVMValueRef word = LLVMBuildLoad2(g->builder, bytes_type(g, n), from, "word");
    LLVMSetAlignment(word, 1);
    return word;
}

/* Whether the bytes at `ptr`, as many as the constant `str_id` has, are the same. */
static LLVMValueRef same_bytes(gen_t *g, LLVMValueRef ptr, uint32_t str_id) {
    LLVMValueRef text = lg_get_str_const(g, str_id);
    return lg_emit_same_bytes(g->mod, g->builder, ptr,
                              LLVMBuildExtractValue(g->builder, text, 0, "textp"),
                              LLVMBuildExtractValue(g->builder, text, 1, "textn"));
}

LLVMValueRef lg_emit_text_is(gen_t *g, LLVMValueRef text, uint32_t str_id) {
    ir_str_t want = g->ir->strings.items[str_id];
    LLVMTypeRef i1_ty = LLVMInt1TypeInContext(g->ctx);
    LLVMValueRef len = LLVMBuildExtractValue(g->builder, text, 1, "len");
    LLVMValueRef fits = LLVMBuildICmp(g->builder, LLVMIntEQ, len,
                                      LLVMConstInt(LLVMTypeOf(len), want.len, 0), "fits");
    if (want.len == 0) {
        return fits;
    }
    LLVMBasicBlockRef from_bb = LLVMGetInsertBlock(g->builder);
    LLVMBasicBlockRef bytes_bb = LLVMAppendBasicBlockInContext(g->ctx, g->cur_fn, "text.bytes");
    LLVMBasicBlockRef done_bb = LLVMAppendBasicBlockInContext(g->ctx, g->cur_fn, "text.done");
    LLVMBuildCondBr(g->builder, fits, bytes_bb, done_bb);
    LLVMPositionBuilderAtEnd(g->builder, bytes_bb);
    LLVMValueRef same =
        same_bytes(g, LLVMBuildExtractValue(g->builder, text, 0, "ptr"), str_id);
    LLVMBuildBr(g->builder, done_bb);
    LLVMPositionBuilderAtEnd(g->builder, done_bb);
    LLVMValueRef is = LLVMBuildPhi(g->builder, i1_ty, "is");
    LLVMAddIncoming(is, (LLVMValueRef[]){LLVMConstInt(i1_ty, 0, 0), same},
                    (LLVMBasicBlockRef[]){from_bb, bytes_bb}, 2);
    return is;
}

/* ---- Chains of comparisons ---- */

typedef struct {
    uint64_t key;    /* what they are sorted by */
    uint32_t at;     /* which comparison it is */
    uint32_t str_id; /* of a text */
    LLVMBasicBlockRef arm;
} case_t;

static int by_key(const void *a, const void *b) {
    const case_t *x = a;
    const case_t *y = b;
    return x->key != y->key ? (x->key > y->key) - (x->key < y->key)
                            : (x->at > y->at) - (x->at < y->at);
}

/*
 * The constant that block `b` compares a slot with at its end, or null: a load, the constant, and
 * `==` are its last instructions. It has no others if it is `whole`.
 */
static const ir_inst_t *compared_with(const ir_fn_t *fn, size_t b, bool whole, ir_slot_id_t *slot) {
    const ir_block_t *blk = &fn->blocks.items[b];
    if (blk->term.kind != IR_TERM_COND_BR || blk->inst_count < 3 ||
        (whole && blk->inst_count != 3)) {
        return nullptr;
    }
    const ir_inst_t *in = &fn->insts.items[blk->first_inst + blk->inst_count - 3];
    bool is_text = type_is_str_like(in[0].type);
    if (in[0].op != IR_LOAD_SLOT || (!is_text && !type_is_int(in[0].type)) ||
        in[1].op != (is_text ? IR_CONST_STR : IR_CONST_INT) || in[2].op != IR_BINOP ||
        in[2].tok_op != TOK_EQ_EQ || in[2].aux_type != in[0].type || in[2].flags != 0 ||
        in[2].binop.lhs != in[0].result || in[2].binop.rhs != in[1].result ||
        blk->term.cond != in[2].result) {
        return nullptr;
    }
    *slot = in[0].slot_op.slot;
    return &in[1];
}

/* Goes on to the arm of the text among `cases`, all of length `len`, or to `other`. */
static void find_text(gen_t *g, LLVMValueRef ptr, case_t *cases, uint32_t n, uint32_t len,
                      LLVMBasicBlockRef other) {
    const ir_str_t *texts = g->ir->strings.items;
    if (len == 0) {
        LLVMBuildBr(g->builder, cases[0].arm);
        return;
    }
    /* The word that tells most of them apart. */
    uint32_t size = len < WORD ? len : WORD;
    uint32_t word_at = 0;
    uint32_t most = 0;
    static constexpr uint32_t PLACES = 64;
    for (uint32_t at = 0; at + size <= len && at < PLACES && most < n; at++) {
        for (uint32_t i = 0; i < n; i++) {
            cases[i].key = word_of(texts[cases[i].str_id].ptr + at, size);
        }
        qsort(cases, n, sizeof *cases, by_key);
        uint32_t kinds = 1;
        for (uint32_t i = 1; i < n; i++) {
            kinds += cases[i].key != cases[i - 1].key;
        }
        if (kinds > most) {
            most = kinds;
            word_at = at;
        }
    }
    for (uint32_t i = 0; i < n; i++) {
        cases[i].key = word_of(texts[cases[i].str_id].ptr + word_at, size);
    }
    qsort(cases, n, sizeof *cases, by_key);
    LLVMValueRef sw = LLVMBuildSwitch(g->builder, load_word(g, ptr, word_at, size), other, most);
    for (uint32_t i = 0; i < n;) {
        uint64_t key = cases[i].key;
        LLVMBasicBlockRef arm = cases[i].arm;
        LLVMBasicBlockRef rest_bb =
            len <= WORD ? nullptr : LLVMAppendBasicBlockInContext(g->ctx, g->cur_fn, "text.rest");
        LLVMAddCase(sw, LLVMConstInt(bytes_type(g, size), key, 0), len <= WORD ? arm : rest_bb);
        for (; i < n && cases[i].key == key; i++) {
            if (len <= WORD) {
                continue; /* the same text again, which is never reached */
            }
            LLVMPositionBuilderAtEnd(g->builder, rest_bb);
            bool last = i + 1 == n || cases[i + 1].key != key;
            rest_bb = last ? other
                           : LLVMAppendBasicBlockInContext(g->ctx, g->cur_fn, "text.rest");
            LLVMBuildCondBr(g->builder, same_bytes(g, ptr, cases[i].str_id), cases[i].arm, rest_bb);
        }
    }
}

bool lg_emit_switch(gen_t *g, const ir_fn_t *fn, size_t b, const uint32_t *npreds, bool *skip) {
    static constexpr uint32_t LEAST = 3;
    ir_slot_id_t slot = 0;
    if (compared_with(fn, b, false, &slot) == nullptr) {
        return false;
    }
    uint32_t n = 1;
    size_t last = b;
    for (;; n++) {
        size_t next = fn->blocks.items[last].term.else_bb;
        ir_slot_id_t of = 0;
        if (next <= last || npreds[next] != 1 || compared_with(fn, next, true, &of) == nullptr ||
            of != slot) {
            break;
        }
        last = next;
    }
    if (n < LEAST) {
        return false;
    }
    case_t *cases = arena_alloc(g->arena, n * sizeof *cases);
    if (cases == nullptr) {
        g->oom = true;
        return true;
    }
    const ir_block_t *first = &fn->blocks.items[b];
    const ir_inst_t *load = &fn->insts.items[first->first_inst + first->inst_count - 3];
    bool is_text = type_is_str_like(load->type);
    size_t at = b;
    for (uint32_t i = 0; i < n; i++) {
        const ir_inst_t *with = compared_with(fn, at, false, &slot);
        cases[i] = (case_t){.at = i, .arm = g->blocks[fn->blocks.items[at].term.target]};
        if (is_text) {
            cases[i].str_id = with->str_id;
            cases[i].key = g->ir->strings.items[with->str_id].len;
        } else {
            /* As the constant itself is made. */
            unsigned bits = lg_type_bits(load->type);
            cases[i].key = with->ival & (UINT64_MAX >> (64 - bits));
        }
        skip[at] = at != b;
        at = fn->blocks.items[at].term.else_bb;
    }
    qsort(cases, n, sizeof *cases, by_key);

    LLVMBasicBlockRef other = g->blocks[at];
    LLVMValueRef value = g->vals[load->result];
    LLVMValueRef ptr = nullptr;
    if (is_text) {
        ptr = LLVMBuildExtractValue(g->builder, value, 0, "ptr");
        value = LLVMBuildExtractValue(g->builder, value, 1, "len");
    }
    LLVMValueRef sw = LLVMBuildSwitch(g->builder, value, other, n);
    for (uint32_t i = 0; i < n;) {
        uint32_t end = i + 1;
        while (end < n && cases[end].key == cases[i].key) {
            end++;
        }
        LLVMBasicBlockRef to = cases[i].arm;
        uint64_t key = cases[i].key;
        if (is_text) {
            to = LLVMAppendBasicBlockInContext(g->ctx, g->cur_fn, "text.len");
            LLVMPositionBuilderAtEnd(g->builder, to);
            find_text(g, ptr, &cases[i], end - i, (uint32_t)key, other);
        }
        LLVMAddCase(sw, LLVMConstInt(LLVMTypeOf(value), key, 0), to);
        i = end;
    }
    return true;
}
