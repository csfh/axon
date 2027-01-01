/*
 * llvmgen/emit/inst_heap.c - Allocation, list, and string-build LLVM IR emission.
 */


#include "llvmgen/internal.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <llvm-c/Analysis.h>
#include <llvm-c/Target.h>
#include <llvm-c/TargetMachine.h>
#include <llvm-c/Transforms/PassBuilder.h>

#include "base/blake3.h"
#include "llvmgen/inline_list.h"
#include "axon_rt.h"

/* A stack slot of type `ty` in the current function's entry block. */
LLVMValueRef lg_entry_alloca(gen_t *g, LLVMTypeRef ty, const char *name) {
    LLVMBasicBlockRef entry = LLVMGetEntryBasicBlock(g->cur_fn);
    LLVMValueRef first = LLVMGetFirstInstruction(entry);
    LLVMBuilderRef eb = LLVMCreateBuilderInContext(g->ctx);
    if (first != nullptr) {
        LLVMPositionBuilderBefore(eb, first);
    } else {
        LLVMPositionBuilderAtEnd(eb, entry);
    }
    LLVMValueRef slot = LLVMBuildAlloca(eb, ty, name);
    LLVMDisposeBuilder(eb);
    return slot;
}

/* Emits a call in the convention of types/rtcall.h and returns its Axon value. */
/* The axon_num_t of the values of `ty`, a type of number or a duration. */
static axon_num_t number_kind(type_id_t ty) {
    switch (ty) {
    case TYPE_I8: return AXON_NUM_I8;
    case TYPE_I16: return AXON_NUM_I16;
    case TYPE_I32: return AXON_NUM_I32;
    case TYPE_UI8: return AXON_NUM_U8;
    case TYPE_UI16: return AXON_NUM_U16;
    case TYPE_UI32: return AXON_NUM_U32;
    case TYPE_UI64: return AXON_NUM_U64;
    case TYPE_F32: return AXON_NUM_F32;
    case TYPE_F64: return AXON_NUM_F64;
    default: return AXON_NUM_I64;
    }
}

/*
 * Fills the `n` new elements at `data` from a table, if at least MANY of them are constants. The
 * others are still to be stored. LLVM takes minutes for thousands of stores in a row.
 */
static bool copy_const_elems(gen_t *g, const ir_val_t *elems, uint32_t n, LLVMTypeRef elem_ty,
                             LLVMValueRef data, uint64_t elem_size, unsigned align) {
    static constexpr uint32_t MANY = 16;
    uint32_t constants = 0;
    for (uint32_t k = 0; k < n; k++) {
        constants += LLVMIsConstant(g->vals[elems[k]]) != 0;
    }
    if (constants < MANY || elem_size == 0) {
        return false;
    }
    LLVMValueRef *values = arena_alloc(g->arena, n * sizeof *values);
    if (values == nullptr) {
        return false;
    }
    for (uint32_t k = 0; k < n; k++) {
        LLVMValueRef v = g->vals[elems[k]];
        values[k] = LLVMIsConstant(v) ? v : LLVMConstNull(elem_ty);
    }
    LLVMTypeRef table_ty = LLVMArrayType2(elem_ty, n);
    LLVMValueRef table = LLVMAddGlobal(g->mod, table_ty, "elems");
    LLVMSetInitializer(table, LLVMConstArray2(elem_ty, values, n));
    LLVMSetGlobalConstant(table, true);
    LLVMSetLinkage(table, LLVMPrivateLinkage);
    LLVMSetUnnamedAddress(table, LLVMGlobalUnnamedAddr);
    LLVMSetAlignment(table, align);
    LLVMValueRef size = LLVMConstInt(LLVMInt64TypeInContext(g->ctx), n * elem_size, 0);
    LLVMBuildMemCpy(g->builder, data, align, table, align, size);
    return true;
}

/*
 * axon_str_at(), with a comparison only if the first byte is the same: most texts differ there, or
 * are too short. `args` are those of the function.
 */
static LLVMValueRef emit_text_at(gen_t *g, LLVMValueRef *args) {
    LLVMTypeRef i8_ty = LLVMInt8TypeInContext(g->ctx);
    LLVMTypeRef i64_ty = LLVMInt64TypeInContext(g->ctx);
    LLVMValueRef zero = LLVMConstInt(i64_ty, 0, 0);
    LLVMValueRef text = args[0];
    LLVMValueRef part = args[2];
    LLVMValueRef part_len = args[3];
    LLVMValueRef at = args[4];
    LLVMBasicBlockRef first_bb = LLVMAppendBasicBlockInContext(g->ctx, g->cur_fn, "at.first");
    LLVMBasicBlockRef call_bb = LLVMAppendBasicBlockInContext(g->ctx, g->cur_fn, "at.call");
    LLVMBasicBlockRef done_bb = LLVMAppendBasicBlockInContext(g->ctx, g->cur_fn, "at.done");

    LLVMValueRef room = LLVMBuildSub(g->builder, args[1], at, "room");
    LLVMValueRef fits = LLVMBuildAnd(
        g->builder, LLVMBuildICmp(g->builder, LLVMIntSGE, at, zero, "after"),
        LLVMBuildICmp(g->builder, LLVMIntSLE, part_len, room, "before"), "fits");
    LLVMValueRef has_first = LLVMBuildAnd(
        g->builder, fits, LLVMBuildICmp(g->builder, LLVMIntSGT, part_len, zero, "some"), "bytes");
    /* An empty part is wherever it fits. */
    LLVMValueRef empty = LLVMBuildZExt(g->builder, fits, i64_ty, "at.empty");
    LLVMBasicBlockRef from_bb = LLVMGetInsertBlock(g->builder);
    LLVMBuildCondBr(g->builder, has_first, first_bb, done_bb);

    LLVMPositionBuilderAtEnd(g->builder, first_bb);
    LLVMValueRef here = LLVMBuildLoad2(
        g->builder, i8_ty, LLVMBuildGEP2(g->builder, i8_ty, text, &at, 1, "atp"), "at.byte");
    LLVMValueRef want = LLVMBuildLoad2(g->builder, i8_ty, part, "at.want");
    LLVMBuildCondBr(g->builder, LLVMBuildICmp(g->builder, LLVMIntEQ, here, want, "at.same"),
                    call_bb, done_bb);

    LLVMPositionBuilderAtEnd(g->builder, call_bb);
    LLVMValueRef same = lg_emit_same_bytes(
        g->mod, g->builder, LLVMBuildGEP2(g->builder, i8_ty, text, &at, 1, "atp"), part, part_len);
    LLVMValueRef found = LLVMBuildZExt(g->builder, same, i64_ty, "found");
    LLVMBuildBr(g->builder, done_bb);

    LLVMPositionBuilderAtEnd(g->builder, done_bb);
    LLVMValueRef res = LLVMBuildPhi(g->builder, i64_ty, "at");
    LLVMValueRef vals[3] = {empty, zero, found};
    LLVMBasicBlockRef from[3] = {from_bb, first_bb, call_bb};
    LLVMAddIncoming(res, vals, from, 3);
    return res;
}

/* `text[start..end)`, clamped to the text, as a part of it without an owner. */
static LLVMValueRef emit_text_view(gen_t *g, LLVMValueRef text, LLVMValueRef start,
                                   LLVMValueRef end) {
    LLVMBuilderRef b = g->builder;
    LLVMValueRef zero = LLVMConstInt(LLVMInt64TypeInContext(g->ctx), 0, 0);
    LLVMValueRef len = LLVMBuildExtractValue(b, text, 1, "cutl");
    LLVMValueRef before = LLVMBuildICmp(b, LLVMIntSLT, start, zero, "cutb");
    LLVMValueRef from = LLVMBuildSelect(b, before, zero, start, "cutfrom");
    LLVMValueRef after = LLVMBuildICmp(b, LLVMIntSGT, end, len, "cuta");
    LLVMValueRef to = LLVMBuildSelect(b, after, len, end, "cutto");
    LLVMValueRef some = LLVMBuildICmp(b, LLVMIntSLT, from, to, "cutsome");
    from = LLVMBuildSelect(b, some, from, zero, "cutat");
    LLVMValueRef size = LLVMBuildSelect(b, some, LLVMBuildSub(b, to, from, "cutn"), zero, "cutlen");
    LLVMValueRef ptr = LLVMBuildGEP2(b, LLVMInt8TypeInContext(g->ctx),
                                     LLVMBuildExtractValue(b, text, 0, "cutp"), &from, 1, "cut");
    LLVMValueRef view = LLVMConstNull(lg_llvm_str_type(g->ctx));
    view = LLVMBuildInsertValue(b, view, ptr, 0, "view0");
    return LLVMBuildInsertValue(b, view, size, 1, "view1");
}

static LLVMValueRef emit_rtcall(gen_t *g, const ir_inst_t *in) {
    if ((in->flags & IR_F_VIEW) != 0) {
        return emit_text_view(g, g->vals[in->rtcall.args[0]], g->vals[in->rtcall.args[1]],
                              g->vals[in->rtcall.args[2]]);
    }
    const rtcall_t *call = rtcall_get(in->rtcall.id);
    LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(g->ctx, 0);
    LLVMTypeRef i8_ty = LLVMInt8TypeInContext(g->ctx);
    LLVMTypeRef i64_ty = LLVMInt64TypeInContext(g->ctx);
    LLVMTypeRef str_ty = lg_llvm_str_type(g->ctx);

    LLVMTypeRef params[3 * RTCALL_MAX_ARGS + 3];
    LLVMValueRef args[3 * RTCALL_MAX_ARGS + 3];
    unsigned n = 0;
    for (uint32_t i = 0; i < call->nargs; i++) {
        LLVMValueRef v = g->vals[in->rtcall.args[i]];
        if (call->args[i] == TYPE_STR || call->args[i] == RTCALL_ARG_TEXT ||
            call->args[i] == RTCALL_ARG_DATA) {
            params[n] = ptr_ty;
            args[n++] = LLVMBuildExtractValue(g->builder, v, 0, "rtp");
            params[n] = i64_ty;
            args[n++] = LLVMBuildExtractValue(g->builder, v, 1, "rtl");
            if (call->ret == RTCALL_UNIT || (call->ret == RTCALL_TEXTS && i == 0)) {
                params[n] = ptr_ty;
                args[n++] = LLVMBuildExtractValue(g->builder, v, 2, "rto");
            }
            continue;
        }
        params[n] = call->args[i] == RTCALL_ARG_INTS || call->args[i] == RTCALL_ARG_PTR ? ptr_ty
                                                                                        : i64_ty;
        args[n++] = call->args[i] == TYPE_UI8 ? LLVMBuildZExt(g->builder, v, i64_ty, "rtb") : v;
    }

    LLVMTypeRef ret_ty = i8_ty;
    LLVMValueRef list_slot = nullptr;
    LLVMValueRef str_slot = nullptr;
    bool is_void =
        call->ret == RTCALL_UNIT || call->ret == RTCALL_BYTES || call->ret == RTCALL_TEXT;
    if (is_void) {
        ret_ty = LLVMVoidTypeInContext(g->ctx);
        if (call->ret != RTCALL_UNIT) {
            str_slot = lg_entry_alloca(g, str_ty, "rtstr");
            params[n] = ptr_ty;
            args[n++] = str_slot;
        }
    } else if (call->ret == RTCALL_I64 || call->ret == RTCALL_DURATION) {
        ret_ty = i64_ty;
    } else if (call->ret == RTCALL_LIST || call->ret == RTCALL_INTS ||
               call->ret == RTCALL_TEXTS) {
        ret_ty = ptr_ty;
        params[n] = ptr_ty;
        args[n++] = lg_get_list_drop_fn(g, in->type);
    } else {
        if (call->ret == RTCALL_RES_LIST || call->ret == RTCALL_RES_INTS) {
            list_slot = lg_entry_alloca(g, ptr_ty, "rtlist");
            params[n] = ptr_ty;
            args[n++] = lg_get_list_drop_fn(g, type_result_sig(g->ir->types, in->type)->ok);
            params[n] = ptr_ty;
            args[n++] = list_slot;
        }
        str_slot = lg_entry_alloca(g, str_ty, "rtstr");
        params[n] = ptr_ty;
        args[n++] = str_slot;
    }

    if (strcmp(call->name, "str_at") == 0) {
        return emit_text_at(g, args);
    }
    LLVMTypeRef fn_ty = nullptr;
    LLVMValueRef fn = lg_get_rt_fn(g->mod, g->ctx, call->symbol, ret_ty, params, n, &fn_ty);
    LLVMValueRef ret = LLVMBuildCall2(g->builder, fn_ty, fn, args, n, is_void ? "" : "rt");
    if (is_void) {
        return str_slot == nullptr ? nullptr
                                   : LLVMBuildLoad2(g->builder, str_ty, str_slot, "rtsv");
    }
    if (str_slot == nullptr) {
        return ret;
    }

    LLVMTypeRef res_ty = lg_llvm_type_of(g, in->type);
    if (res_ty == nullptr) {
        return nullptr;
    }
    LLVMValueRef res = lg_entry_alloca(g, res_ty, "rtres");
    LLVMBuildStore(g->builder, LLVMConstNull(res_ty), res);
    LLVMValueRef failed =
        LLVMBuildICmp(g->builder, LLVMIntEQ, ret, LLVMConstInt(i8_ty, 0, 0), "rterr");
    LLVMBuildStore(g->builder, LLVMBuildZExt(g->builder, failed, i8_ty, "rttag"),
                   LLVMBuildStructGEP2(g->builder, res_ty, res, 0, "rttagp"));
    LLVMValueRef payload = LLVMBuildStructGEP2(g->builder, res_ty, res, 1, "rtpay");

    LLVMBasicBlockRef ok_bb = nullptr;
    LLVMBasicBlockRef done_bb = nullptr;
    if (list_slot != nullptr) {
        LLVMBasicBlockRef err_bb = LLVMAppendBasicBlockInContext(g->ctx, g->cur_fn, "rt.err");
        ok_bb = LLVMAppendBasicBlockInContext(g->ctx, g->cur_fn, "rt.ok");
        done_bb = LLVMAppendBasicBlockInContext(g->ctx, g->cur_fn, "rt.done");
        LLVMBuildCondBr(g->builder, failed, err_bb, ok_bb);
        LLVMPositionBuilderAtEnd(g->builder, err_bb);
    }
    LLVMBuildStore(g->builder, LLVMBuildLoad2(g->builder, str_ty, str_slot, "rtsv"), payload);
    if (list_slot != nullptr) {
        LLVMBuildBr(g->builder, done_bb);
        LLVMPositionBuilderAtEnd(g->builder, ok_bb);
        LLVMBuildStore(g->builder, LLVMBuildLoad2(g->builder, ptr_ty, list_slot, "rtlv"), payload);
        LLVMBuildBr(g->builder, done_bb);
        LLVMPositionBuilderAtEnd(g->builder, done_bb);
    }
    return LLVMBuildLoad2(g->builder, res_ty, res, "rtval");
}

LLVMTypeRef lg_llvm_text_type(LLVMContextRef ctx) {
    LLVMTypeRef fields[2] = {LLVMPointerTypeInContext(ctx, 0), LLVMInt64TypeInContext(ctx)};
    return LLVMStructTypeInContext(ctx, fields, 2, 0);
}

/*
 * True if a part of the string that `in` builds is a text that is copied as it is. One of another
 * type is that only in `b"..."` and `p"..."`: `str`, `bytes`, and locators in the first, `str` and
 * locators in the second.
 */
static bool is_text_part(const ir_inst_t *in, ir_str_part_t p) {
    return !p.is_hole ||
           (p.json == TYPE_NONE &&
            (p.type == in->type || (in->type == TYPE_BYTES && type_is_str_like(p.type)) ||
             (in->type == TYPE_LOCATOR && p.type == TYPE_STR)));
}

uint32_t lg_text_parts(const ir_fn_t *fn, const ir_inst_t *in) {
    uint32_t n = in->str_build.part_count;
    for (uint32_t k = 0; k < n; k++) {
        if (!is_text_part(in, fn->str_parts.items[in->str_build.part_start + k])) {
            return 0;
        }
    }
    return n;
}

static LLVMValueRef text_of(gen_t *g, ir_str_part_t p) {
    return p.is_hole ? g->vals[p.val] : lg_get_str_const(g, p.str_id);
}

/* Writes the parts from `first` on to the buffer `sb`. */
static void emit_str_parts(gen_t *g, const ir_fn_t *fn, const ir_inst_t *in, uint32_t first,
                           LLVMValueRef sb) {
    LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(g->ctx, 0);
    for (uint32_t k = first; k < in->str_build.part_count; k++) {
        ir_str_part_t p = fn->str_parts.items[in->str_build.part_start + k];
        if (!p.is_hole && g->ir->strings.items[p.str_id].len == 0) {
            continue;
        }
        if (!is_text_part(in, p)) {
            lg_emit_fmt_value(g->arena, g->ctx, g->mod, g->builder, sb, g->ir->types,
                              g->shape_descs, g->nshape_descs, p.type, g->vals[p.val], false,
                              p.json, &g->error, &g->oom);
            continue;
        }
        LLVMValueRef text = text_of(g, p);
        LLVMTypeRef params[3] = {ptr_ty, ptr_ty, LLVMInt64TypeInContext(g->ctx)};
        LLVMTypeRef fn_ty = nullptr;
        LLVMValueRef bfn = lg_get_rt_helper(g->mod, g->ctx, "axon_strbuf_bytes", params, 3, &fn_ty);
        LLVMValueRef args[3] = {sb, LLVMBuildExtractValue(g->builder, text, 0, "hptr"),
                                LLVMBuildExtractValue(g->builder, text, 1, "hlen")};
        LLVMBuildCall2(g->builder, fn_ty, bfn, args, 3, "");
    }
}

/*
 * Builds a string. If the first part is one that may have an owner, the others are written behind
 * it where that is possible. With IR_F_MOVED its count is taken too. Texts are copied right to
 * where they go. Anything else is written to a buffer first, since only then is it known how long
 * it is.
 */
static LLVMValueRef emit_str_build(gen_t *g, const ir_fn_t *fn, const ir_inst_t *in) {
    LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(g->ctx, 0);
    LLVMTypeRef i64_ty = LLVMInt64TypeInContext(g->ctx);
    const ir_str_part_t *parts = &fn->str_parts.items[in->str_build.part_start];
    uint32_t n = lg_text_parts(fn, in);
    bool takes = (in->flags & IR_F_MOVED) != 0;
    bool in_region = in->str_build.kind == IR_ALLOC_REGION;
    LLVMValueRef region = in_region ? lg_find_region_alloca(g, in->str_build.scope_id) : nullptr;
    if (in_region && region == nullptr) {
        lg_fail(g, "IR_STR_BUILD references missing region %" PRIu32, in->str_build.scope_id);
        return nullptr;
    }
    const char *name = nullptr;
    LLVMValueRef args[7];
    unsigned nargs = 0;
    if (in_region) {
        args[nargs++] = region;
    }
    LLVMValueRef start = nullptr;
    LLVMValueRef owner = nullptr;
    if (takes || (!in_region && in->str_build.part_count > 1 && parts[0].is_hole &&
                  is_text_part(in, parts[0]))) {
        start = text_of(g, parts[0]);
        owner = LLVMBuildExtractValue(g->builder, start, 2, "aown");
        start = LLVMIsConstant(owner) ? nullptr : start;
    }
    bool appends = start != nullptr;
    LLVMValueRef takes_it = LLVMConstInt(LLVMInt8TypeInContext(g->ctx), takes, 0);
    if (n == 2) {
        name = appends ? "axon_str_append" : in_region ? "axon_str_cat_region" : "axon_str_cat_rc";
        for (uint32_t k = 0; k < 2; k++) {
            LLVMValueRef text = text_of(g, parts[k]);
            args[nargs++] = LLVMBuildExtractValue(g->builder, text, 0, "tptr");
            args[nargs++] = LLVMBuildExtractValue(g->builder, text, 1, "tlen");
            if (k == 0 && appends) {
                args[nargs++] = owner;
                args[nargs++] = takes_it;
            }
        }
    } else if (n > 2) {
        name = appends ? "axon_str_append_parts" : "axon_str_cat_parts";
        LLVMTypeRef text_ty = lg_llvm_text_type(g->ctx);
        for (uint32_t k = 0; k < n; k++) {
            LLVMValueRef text = text_of(g, parts[k]);
            LLVMValueRef at = LLVMConstInt(i64_ty, k, 0);
            LLVMValueRef to =
                LLVMBuildGEP2(g->builder, text_ty, g->texts_alloca, &at, 1, "textp");
            for (unsigned f = 0; f < 2; f++) {
                LLVMBuildStore(g->builder, LLVMBuildExtractValue(g->builder, text, f, "textf"),
                               LLVMBuildStructGEP2(g->builder, text_ty, to, f, "textfp"));
            }
        }
        nargs = 0;
        args[nargs++] = appends ? owner : in_region ? region : LLVMConstNull(ptr_ty);
        if (appends) {
            args[nargs++] = takes_it;
        }
        args[nargs++] = g->texts_alloca;
        args[nargs++] = LLVMConstInt(i64_ty, n, 0);
    } else {
        name = appends     ? "axon_strbuf_finish_append"
               : in_region ? "axon_strbuf_finish_region"
                           : "axon_strbuf_finish_rc";
        LLVMValueRef sb = g->strbuf_alloca;
        if (in_region) {
            LLVMTypeRef open_params[2] = {ptr_ty, ptr_ty};
            LLVMValueRef open_args[2] = {sb, region};
            LLVMTypeRef open_ty = nullptr;
            LLVMValueRef open = lg_get_rt_helper(g->mod, g->ctx, "axon_strbuf_open_region",
                                                 open_params, 2, &open_ty);
            LLVMBuildCall2(g->builder, open_ty, open, open_args, 2, "");
        } else {
            lg_emit_strbuf_open(g->ctx, g->builder, sb);
        }
        emit_str_parts(g, fn, in, appends ? 1 : 0, sb);
        nargs = 0;
        if (appends) {
            args[nargs++] = LLVMBuildExtractValue(g->builder, start, 0, "aptr");
            args[nargs++] = LLVMBuildExtractValue(g->builder, start, 1, "alen");
            args[nargs++] = owner;
            args[nargs++] = takes_it;
        }
        args[nargs++] = sb;
        if (in_region) {
            args[nargs++] = region;
        }
    }
    args[nargs++] = g->strlen_alloca;
    LLVMTypeRef params[7];
    for (unsigned k = 0; k < nargs; k++) {
        params[k] = LLVMTypeOf(args[k]);
    }
    LLVMTypeRef fty = nullptr;
    LLVMValueRef ffn = lg_get_rt_fn(g->mod, g->ctx, name, ptr_ty, params, nargs, &fty);
    LLVMValueRef buf = LLVMBuildCall2(g->builder, fty, ffn, args, nargs, "sbuf");
    LLVMValueRef len = LLVMBuildLoad2(g->builder, i64_ty, g->strlen_alloca, "slen");
    LLVMValueRef res = LLVMGetUndef(lg_llvm_str_type(g->ctx));
    res = LLVMBuildInsertValue(g->builder, res, buf, 0, "s0");
    res = LLVMBuildInsertValue(g->builder, res, len, 1, "s1");
    return LLVMBuildInsertValue(g->builder, res, in_region ? LLVMConstNull(ptr_ty) : buf, 2, "s2");
}

bool lg_emit_heap_inst(gen_t *g, const ir_fn_t *fn, const ir_inst_t *in, LLVMValueRef *out_val) {
    LLVMValueRef out = nullptr;
    switch (in->op) {
    case IR_ALLOC: {
        LLVMTypeRef obj_ty = lg_llvm_type_of(g, in->type);
        LLVMTargetDataRef dl = lg_get_alloc_datalayout(g);
        if (obj_ty == nullptr || dl == nullptr) {
            return true;
        }
        uint64_t size = LLVMABISizeOfType(dl, obj_ty);
        uint64_t align = LLVMABIAlignmentOfType(dl, obj_ty);
        if (align == 0) {
            align = 1;
        }
        LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(g->ctx, 0);
        LLVMTypeRef i64_ty = LLVMInt64TypeInContext(g->ctx);
        LLVMValueRef sz_val = LLVMConstInt(i64_ty, size, 0);
        LLVMValueRef al_val = LLVMConstInt(i64_ty, align, 0);
        if (in->alloc.kind == IR_ALLOC_REGION) {
            LLVMValueRef reg = lg_find_region_alloca(g, in->alloc.scope_id);
            if (reg == nullptr) {
                lg_fail(g, "IR_ALLOC references missing region %" PRIu32, in->alloc.scope_id);
                return true;
            }
            LLVMTypeRef params[3] = {ptr_ty, i64_ty, i64_ty};
            LLVMTypeRef fn_ty = nullptr;
            LLVMValueRef rfn = lg_get_rt_fn(g->mod, g->ctx, "axon_region_alloc", ptr_ty, params, 3,
                                         &fn_ty);
            LLVMValueRef args[3] = {reg, sz_val, al_val};
            out = LLVMBuildCall2(g->builder, fn_ty, rfn, args, 3, "ralloc");
        } else {
            LLVMTypeRef params[3] = {i64_ty, i64_ty, ptr_ty};
            LLVMTypeRef fn_ty = nullptr;
            LLVMValueRef rfn = lg_get_rt_fn(g->mod, g->ctx, "axon_rc_alloc", ptr_ty, params, 3,
                                         &fn_ty);
            LLVMValueRef args[3] = {sz_val, al_val, LLVMConstNull(ptr_ty)};
            out = LLVMBuildCall2(g->builder, fn_ty, rfn, args, 3, "rcalloc");
        }
        break;
    }
    case IR_LIST_NEW: {
        if (!g->has_list_tbaa) {
            llvmgen_init_list_tbaa(g->ctx, &g->list_tbaa);
            g->has_list_tbaa = true;
        }
        type_id_t elem_ty = type_list_elem(g->ir->types, in->type);
        LLVMTypeRef elem_llvm_ty = lg_llvm_type_of(g, elem_ty);
        LLVMTargetDataRef dl = lg_get_alloc_datalayout(g);
        if (elem_llvm_ty == nullptr || dl == nullptr) {
            return true;
        }
        uint64_t elem_size = LLVMABISizeOfType(dl, elem_llvm_ty);
        uint64_t elem_align = LLVMABIAlignmentOfType(dl, elem_llvm_ty);
        if (elem_align == 0) {
            elem_align = 1;
        }
        LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(g->ctx, 0);
        LLVMTypeRef i64_ty = LLVMInt64TypeInContext(g->ctx);
        LLVMValueRef cap_val = LLVMConstInt(i64_ty, in->list_new.arg_count, 0);
        LLVMValueRef sz_val = LLVMConstInt(i64_ty, elem_size, 0);
        LLVMValueRef al_val = LLVMConstInt(i64_ty, elem_align, 0);
        LLVMValueRef list_ptr = nullptr;
        if (in->list_new.kind == IR_ALLOC_REGION) {
            LLVMValueRef reg = lg_find_region_alloca(g, in->list_new.scope_id);
            if (reg == nullptr) {
                lg_fail(g, "IR_LIST_NEW references missing region %" PRIu32, in->list_new.scope_id);
                return true;
            }
            LLVMTypeRef params[4] = {ptr_ty, i64_ty, i64_ty, i64_ty};
            LLVMTypeRef fn_ty = nullptr;
            LLVMValueRef rfn = lg_get_rt_fn(g->mod, g->ctx, "axon_list_new_region", ptr_ty, params,
                                            4, &fn_ty);
            LLVMValueRef args[4] = {reg, cap_val, sz_val, al_val};
            list_ptr = LLVMBuildCall2(g->builder, fn_ty, rfn, args, 4, "list");
        } else {
            LLVMValueRef drop_fn = lg_get_list_drop_fn(g, in->type);
            LLVMTypeRef params[4] = {i64_ty, i64_ty, i64_ty, ptr_ty};
            LLVMTypeRef fn_ty = nullptr;
            LLVMValueRef rfn = lg_get_rt_fn(g->mod, g->ctx, "axon_list_new_rc", ptr_ty, params, 4,
                                         &fn_ty);
            LLVMValueRef args[4] = {cap_val, sz_val, al_val, drop_fn};
            list_ptr = LLVMBuildCall2(g->builder, fn_ty, rfn, args, 4, "rclist");
        }
        if (in->list_new.arg_count > 0) {
            LLVMTypeRef hdr_ty = lg_llvm_list_header_type(g->ctx);
            LLVMValueRef data = LLVMBuildLoad2(
                g->builder, ptr_ty, LLVMBuildStructGEP2(g->builder, hdr_ty, list_ptr, 0, "dp"),
                "data");
            llvmgen_set_tbaa(data, g->list_tbaa.md_kind, g->list_tbaa.data);
            const ir_val_t *elems = &fn->args.items[in->list_new.arg_start];
            bool copied = copy_const_elems(g, elems, in->list_new.arg_count, elem_llvm_ty, data,
                                           elem_size, (unsigned)elem_align);
            for (uint32_t k = 0; k < in->list_new.arg_count; k++) {
                LLVMValueRef ev = g->vals[elems[k]];
                if (copied && LLVMIsConstant(ev)) {
                    continue;
                }
                LLVMValueRef idx = LLVMConstInt(i64_ty, k, 0);
                LLVMValueRef ep = LLVMBuildGEP2(g->builder, elem_llvm_ty, data, &idx, 1, "ep");
                LLVMValueRef st = LLVMBuildStore(g->builder, ev, ep);
                llvmgen_set_elem_tbaa(st, elem_llvm_ty, &g->list_tbaa);
            }
            LLVMValueRef st_len = LLVMBuildStore(
                g->builder, cap_val, LLVMBuildStructGEP2(g->builder, hdr_ty, list_ptr, 1, "lp"));
            llvmgen_set_tbaa(st_len, g->list_tbaa.md_kind, g->list_tbaa.len);
        }
        out = list_ptr;
        break;
    }
    case IR_LIST_LEN: {
        if (!g->has_list_tbaa) {
            llvmgen_init_list_tbaa(g->ctx, &g->list_tbaa);
            g->has_list_tbaa = true;
        }
        LLVMTypeRef i64_ty = LLVMInt64TypeInContext(g->ctx);
        LLVMTypeRef hdr_ty = lg_llvm_list_header_type(g->ctx);
        LLVMValueRef lp = g->vals[in->unop.operand];
        out = LLVMBuildLoad2(g->builder, i64_ty,
                             LLVMBuildStructGEP2(g->builder, hdr_ty, lp, 1, "lenp"), "len");
        llvmgen_set_tbaa(out, g->list_tbaa.md_kind, g->list_tbaa.len);
        break;
    }
    case IR_LIST_GET: {
        if (!g->has_list_tbaa) {
            llvmgen_init_list_tbaa(g->ctx, &g->list_tbaa);
            g->has_list_tbaa = true;
        }
        LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(g->ctx, 0);
        LLVMTypeRef i64_ty = LLVMInt64TypeInContext(g->ctx);
        LLVMTypeRef hdr_ty = lg_llvm_list_header_type(g->ctx);
        LLVMTypeRef elem_ty = lg_llvm_type_of(g, in->type);
        LLVMValueRef lp = g->vals[in->binop.lhs];
        LLVMValueRef idx64 = lg_idx_to_i64(g, g->vals[in->binop.rhs], in->aux_type);
        if ((in->flags & IR_F_UNCHECKED) == 0) {
            LLVMValueRef len = LLVMBuildLoad2(
                g->builder, i64_ty, LLVMBuildStructGEP2(g->builder, hdr_ty, lp, 1, "lenp"), "len");
            llvmgen_set_tbaa(len, g->list_tbaa.md_kind, g->list_tbaa.len);
            LLVMValueRef oob = LLVMBuildICmp(g->builder, LLVMIntUGE, idx64, len, "oob");
            lg_emit_trap_if(g, oob, "oobtrap");
        }
        LLVMValueRef data = LLVMBuildLoad2(
            g->builder, ptr_ty, LLVMBuildStructGEP2(g->builder, hdr_ty, lp, 0, "dp"), "data");
        llvmgen_set_tbaa(data, g->list_tbaa.md_kind, g->list_tbaa.data);
        LLVMValueRef ep = LLVMBuildGEP2(g->builder, elem_ty, data, &idx64, 1, "ep");
        out = LLVMBuildLoad2(g->builder, elem_ty, ep, "lelm");
        llvmgen_set_elem_tbaa(out, elem_ty, &g->list_tbaa);
        lg_add_ref_metadata(g, out, in->type);
        break;
    }
    case IR_LIST_SET: {
        if (!g->has_list_tbaa) {
            llvmgen_init_list_tbaa(g->ctx, &g->list_tbaa);
            g->has_list_tbaa = true;
        }
        LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(g->ctx, 0);
        LLVMTypeRef i64_ty = LLVMInt64TypeInContext(g->ctx);
        LLVMTypeRef hdr_ty = lg_llvm_list_header_type(g->ctx);
        LLVMTypeRef elem_ty = lg_llvm_type_of(g, in->aux_type);
        LLVMValueRef lp = g->vals[in->list_set.list];
        LLVMValueRef idx64 = lg_idx_to_i64(g, g->vals[in->list_set.index], in->list_set.index_type);
        if ((in->flags & IR_F_UNCHECKED) == 0) {
            LLVMValueRef len = LLVMBuildLoad2(
                g->builder, i64_ty, LLVMBuildStructGEP2(g->builder, hdr_ty, lp, 1, "lenp"), "len");
            llvmgen_set_tbaa(len, g->list_tbaa.md_kind, g->list_tbaa.len);
            LLVMValueRef oob = LLVMBuildICmp(g->builder, LLVMIntUGE, idx64, len, "oob");
            lg_emit_trap_if(g, oob, "oobtrap");
        }
        LLVMValueRef data = LLVMBuildLoad2(
            g->builder, ptr_ty, LLVMBuildStructGEP2(g->builder, hdr_ty, lp, 0, "dp"), "data");
        llvmgen_set_tbaa(data, g->list_tbaa.md_kind, g->list_tbaa.data);
        LLVMValueRef ep = LLVMBuildGEP2(g->builder, elem_ty, data, &idx64, 1, "ep");
        if ((in->flags & IR_F_MOVED) == 0 && ir_type_is_rc_capable(g->ir, in->aux_type)) {
            LLVMValueRef old = LLVMBuildLoad2(g->builder, elem_ty, ep, "oldel");
            llvmgen_set_elem_tbaa(old, elem_ty, &g->list_tbaa);
            lg_emit_rc_op(g, in->aux_type, old, false);
        }
        LLVMValueRef st = LLVMBuildStore(g->builder, g->vals[in->list_set.val], ep);
        llvmgen_set_elem_tbaa(st, elem_ty, &g->list_tbaa);
        return true;
    }
    case IR_LIST_RESERVE: {
        LLVMTypeRef elem_llvm_ty = lg_llvm_type_of(g, in->aux_type);
        LLVMTargetDataRef dl = lg_get_alloc_datalayout(g);
        if (elem_llvm_ty == nullptr || dl == nullptr) {
            return true;
        }
        uint64_t elem_size = LLVMABISizeOfType(dl, elem_llvm_ty);
        uint64_t elem_align = LLVMABIAlignmentOfType(dl, elem_llvm_ty);
        if (elem_align == 0) {
            elem_align = 1;
        }
        LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(g->ctx, 0);
        LLVMTypeRef i64_ty = LLVMInt64TypeInContext(g->ctx);
        LLVMTypeRef rparams[4] = {ptr_ty, i64_ty, i64_ty, i64_ty};
        LLVMTypeRef rty = nullptr;
        LLVMValueRef rfn = lg_get_rt_helper(g->mod, g->ctx, "axon_list_reserve", rparams, 4, &rty);
        LLVMValueRef rargs[4] = {
            g->vals[in->binop.lhs],
            g->vals[in->binop.rhs],
            LLVMConstInt(i64_ty, elem_size, 0),
            LLVMConstInt(i64_ty, elem_align, 0),
        };
        /* The length stays, which LLVM only knows if it sees it written back. */
        LLVMValueRef lenp = LLVMBuildStructGEP2(g->builder, lg_llvm_list_header_type(g->ctx),
                                                rargs[0], 1, "lenp");
        LLVMValueRef len = LLVMBuildLoad2(g->builder, i64_ty, lenp, "len");
        LLVMBuildCall2(g->builder, rty, rfn, rargs, 4, "");
        LLVMValueRef same = LLVMBuildStore(g->builder, len, lenp);
        if (!g->has_list_tbaa) {
            llvmgen_init_list_tbaa(g->ctx, &g->list_tbaa);
            g->has_list_tbaa = true;
        }
        llvmgen_set_tbaa(len, g->list_tbaa.md_kind, g->list_tbaa.len);
        llvmgen_set_tbaa(same, g->list_tbaa.md_kind, g->list_tbaa.len);
        return true;
    }
    case IR_ROWS_FIND: {
        LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(g->ctx, 0);
        LLVMTypeRef i64_ty = LLVMInt64TypeInContext(g->ctx);
        LLVMTypeRef params[4] = {ptr_ty, ptr_ty, i64_ty, i64_ty};
        LLVMTypeRef fn_ty = nullptr;
        LLVMValueRef find_fn = lg_get_rt_fn(g->mod, g->ctx, "axon_rows_find", i64_ty, params, 4,
                                            &fn_ty);
        /* By way of another place, so that LLVM can keep the slot itself in a register. */
        LLVMValueRef slot = g->slots[in->rows_find.slot];
        LLVMBuildStore(g->builder, LLVMBuildLoad2(g->builder, ptr_ty, slot, "rows"),
                       g->rows_alloca);
        LLVMValueRef args[4] = {g->rows_alloca, g->vals[in->rows_find.list],
                                g->vals[in->rows_find.first], g->vals[in->rows_find.last]};
        out = LLVMBuildCall2(g->builder, fn_ty, find_fn, args, 4, "shortest");
        LLVMBuildStore(g->builder, LLVMBuildLoad2(g->builder, ptr_ty, g->rows_alloca, "rows"),
                       slot);
        break;
    }
    case IR_ROWS_GET:
    case IR_ROWS_SET: {
        if (!g->has_list_tbaa) {
            llvmgen_init_list_tbaa(g->ctx, &g->list_tbaa);
            g->has_list_tbaa = true;
        }
        LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(g->ctx, 0);
        LLVMTypeRef elem_ty = lg_llvm_type_of(g, in->aux_type);
        if (elem_ty == nullptr) {
            return true;
        }
        LLVMValueRef row = lg_idx_to_i64(g, g->vals[in->rows_op.row], in->rows_op.row_type);
        LLVMValueRef col = lg_idx_to_i64(g, g->vals[in->rows_op.col], in->rows_op.col_type);
        LLVMValueRef rows = LLVMBuildLoad2(g->builder, ptr_ty, g->slots[in->rows_op.slot], "rows");
        LLVMValueRef data = LLVMBuildLoad2(
            g->builder, ptr_ty, LLVMBuildGEP2(g->builder, ptr_ty, rows, &row, 1, "rowp"), "data");
        llvmgen_set_tbaa(data, g->list_tbaa.md_kind, g->list_tbaa.data);
        LLVMValueRef ep = LLVMBuildGEP2(g->builder, elem_ty, data, &col, 1, "ep");
        if (in->op == IR_ROWS_SET) {
            LLVMValueRef st = LLVMBuildStore(g->builder, g->vals[in->rows_op.val], ep);
            llvmgen_set_elem_tbaa(st, elem_ty, &g->list_tbaa);
            return true;
        }
        out = LLVMBuildLoad2(g->builder, elem_ty, ep, "lelm");
        llvmgen_set_elem_tbaa(out, elem_ty, &g->list_tbaa);
        lg_add_ref_metadata(g, out, in->type);
        break;
    }
    case IR_LIST_SORT: {
        LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(g->ctx, 0);
        LLVMTypeRef i32_ty = LLVMInt32TypeInContext(g->ctx);
        LLVMTypeRef params[3] = {ptr_ty, ptr_ty, i32_ty};
        LLVMTypeRef fn_ty = nullptr;
        LLVMValueRef sort_fn =
            lg_get_rt_helper(g->mod, g->ctx, "axon_list_sort", params, 3, &fn_ty);
        LLVMValueRef args[3] = {
            g->vals[in->binop.lhs],
            g->vals[in->binop.rhs],
            LLVMConstInt(i32_ty, number_kind(in->aux_type), 0),
        };
        LLVMBuildCall2(g->builder, fn_ty, sort_fn, args, 3, "");
        return true;
    }
    case IR_LIST_ORDER: {
        LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(g->ctx, 0);
        LLVMTypeRef params[2] = {ptr_ty, ptr_ty};
        LLVMTypeRef fn_ty = nullptr;
        LLVMValueRef order_fn =
            lg_get_rt_helper(g->mod, g->ctx, "axon_text_order", params, 2, &fn_ty);
        LLVMValueRef args[2] = {g->vals[in->binop.lhs], g->vals[in->binop.rhs]};
        LLVMBuildCall2(g->builder, fn_ty, order_fn, args, 2, "");
        return true;
    }
    case IR_LIST_PUSH: {
        LLVMTypeRef elem_llvm_ty = lg_llvm_type_of(g, in->aux_type);
        LLVMTargetDataRef dl = lg_get_alloc_datalayout(g);
        if (elem_llvm_ty == nullptr || dl == nullptr) {
            return true;
        }
        uint64_t elem_size = LLVMABISizeOfType(dl, elem_llvm_ty);
        uint64_t elem_align = LLVMABIAlignmentOfType(dl, elem_llvm_ty);
        if (elem_align == 0) {
            elem_align = 1;
        }
        LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(g->ctx, 0);
        LLVMTypeRef i64_ty = LLVMInt64TypeInContext(g->ctx);
        LLVMTypeRef hdr_ty = lg_llvm_list_header_type(g->ctx);
        LLVMTypeRef rparams[4] = {ptr_ty, i64_ty, i64_ty, i64_ty};
        LLVMTypeRef rty = nullptr;
        LLVMValueRef rfn = nullptr;
        if ((in->flags & IR_F_UNCHECKED) == 0) {
            rfn = lg_get_rt_helper(g->mod, g->ctx, "axon_list_reserve", rparams, 4, &rty);
        }
        if (!g->has_list_tbaa) {
            llvmgen_init_list_tbaa(g->ctx, &g->list_tbaa);
            g->has_list_tbaa = true;
        }
        llvmgen_emit_list_push(g->ctx, g->builder, hdr_ty, g->vals[in->binop.lhs],
                               elem_llvm_ty, elem_size, elem_align, g->vals[in->binop.rhs],
                               rfn, rty, &g->list_tbaa);
        return true;
    }
    case IR_STR_BUILD:
        out = emit_str_build(g, fn, in);
        if (out == nullptr) {
            return true;
        }
        break;
    case IR_STR_LEN: {
        out = LLVMBuildExtractValue(g->builder, g->vals[in->unop.operand], 1, "slen");
        break;
    }
    case IR_STR_GET: {
        LLVMTypeRef i8_ty = LLVMInt8TypeInContext(g->ctx);
        LLVMTypeRef i64_ty = LLVMInt64TypeInContext(g->ctx);
        LLVMValueRef sv = g->vals[in->binop.lhs];
        LLVMValueRef sptr = LLVMBuildExtractValue(g->builder, sv, 0, "sptr");
        LLVMValueRef slen = LLVMBuildExtractValue(g->builder, sv, 1, "slen");
        LLVMValueRef idx = g->vals[in->binop.rhs];
        type_id_t ity = in->aux_type;
        unsigned bits = lg_type_bits(ity);
        bool is_sig = type_is_signed_int(ity);
        LLVMValueRef idx64 =
            bits == 64 ? idx : (is_sig ? LLVMBuildSExt(g->builder, idx, i64_ty, "isext")
                                       : LLVMBuildZExt(g->builder, idx, i64_ty, "izext"));
        if ((in->flags & IR_F_UNCHECKED) == 0) {
            LLVMValueRef bad;
            if (is_sig) {
                LLVMValueRef neg =
                    LLVMBuildICmp(g->builder, LLVMIntSLT, idx64, LLVMConstInt(i64_ty, 0, 0), "sneg");
                LLVMValueRef hi = LLVMBuildICmp(g->builder, LLVMIntSGE, idx64, slen, "shi");
                bad = LLVMBuildOr(g->builder, neg, hi, "soob");
            } else {
                bad = LLVMBuildICmp(g->builder, LLVMIntUGE, idx64, slen, "suoob");
            }
            lg_emit_trap_if(g, bad, "str.oob");
        }
        LLVMValueRef bp = LLVMBuildGEP2(g->builder, i8_ty, sptr, &idx64, 1, "sbp");
        out = LLVMBuildLoad2(g->builder, i8_ty, bp, "sbyte");
        break;
    }
    case IR_STR_SLICE: {
        LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(g->ctx, 0);
        LLVMTypeRef i8_ty = LLVMInt8TypeInContext(g->ctx);
        LLVMTypeRef i32_ty = LLVMInt32TypeInContext(g->ctx);
        LLVMTypeRef i64_ty = LLVMInt64TypeInContext(g->ctx);
        LLVMTypeRef str_ty = lg_llvm_str_type(g->ctx);
        LLVMTypeRef res_ty = lg_llvm_type_of(g, in->type);
        if (res_ty == nullptr) {
            return true;
        }
        LLVMValueRef sv = g->vals[in->str_slice.str];
        LLVMValueRef start_v = g->vals[in->str_slice.start];
        LLVMValueRef end_v = g->vals[in->str_slice.end];
        LLVMValueRef sptr = LLVMBuildExtractValue(g->builder, sv, 0, "slptr");
        LLVMValueRef slen = LLVMBuildExtractValue(g->builder, sv, 1, "sllen");
        LLVMValueRef sowner = LLVMBuildExtractValue(g->builder, sv, 2, "slown");

        LLVMValueRef status = nullptr;
        if (in->aux_type == TYPE_BYTES) {
            /* No characters to respect: 1 if it is out of bounds, or else 0. */
            LLVMValueRef bad = LLVMBuildOr(
                g->builder,
                LLVMBuildICmp(g->builder, LLVMIntSLT, start_v, LLVMConstInt(i64_ty, 0, 0), "slneg"),
                LLVMBuildOr(g->builder,
                            LLVMBuildICmp(g->builder, LLVMIntSLT, end_v, start_v, "slrev"),
                            LLVMBuildICmp(g->builder, LLVMIntSGT, end_v, slen, "slend"), "slout"),
                "slbad");
            status = LLVMBuildZExt(g->builder, bad, i32_ty, "slchk");
        } else {
            LLVMTypeRef cparams[4] = {ptr_ty, i64_ty, i64_ty, i64_ty};
            LLVMTypeRef cty = nullptr;
            LLVMValueRef cfn =
                lg_get_rt_fn(g->mod, g->ctx, "axon_str_slice_check", i32_ty, cparams, 4, &cty);
            LLVMValueRef cargs[4] = {sptr, slen, start_v, end_v};
            status = LLVMBuildCall2(g->builder, cty, cfn, cargs, 4, "slchk");
        }

        LLVMBasicBlockRef entry = LLVMGetEntryBasicBlock(g->cur_fn);
        LLVMValueRef first = LLVMGetFirstInstruction(entry);
        LLVMBuilderRef eb = LLVMCreateBuilderInContext(g->ctx);
        if (first != nullptr) {
            LLVMPositionBuilderBefore(eb, first);
        } else {
            LLVMPositionBuilderAtEnd(eb, entry);
        }
        LLVMValueRef rslot = LLVMBuildAlloca(eb, res_ty, "slres");
        LLVMDisposeBuilder(eb);

        LLVMBasicBlockRef ok_bb = LLVMAppendBasicBlockInContext(g->ctx, g->cur_fn, "sl.ok");
        LLVMBasicBlockRef nonempty_bb =
            LLVMAppendBasicBlockInContext(g->ctx, g->cur_fn, "sl.nonempty");
        LLVMBasicBlockRef empty_bb = LLVMAppendBasicBlockInContext(g->ctx, g->cur_fn, "sl.empty");
        LLVMBasicBlockRef oob_bb = LLVMAppendBasicBlockInContext(g->ctx, g->cur_fn, "sl.oob");
        LLVMBasicBlockRef utf8_bb = LLVMAppendBasicBlockInContext(g->ctx, g->cur_fn, "sl.utf8");
        LLVMBasicBlockRef done_bb = LLVMAppendBasicBlockInContext(g->ctx, g->cur_fn, "sl.done");

        LLVMValueRef sw = LLVMBuildSwitch(g->builder, status, oob_bb, 2);
        LLVMAddCase(sw, LLVMConstInt(i32_ty, 0, 0), ok_bb);
        LLVMAddCase(sw, LLVMConstInt(i32_ty, 2, 0), utf8_bb);

        LLVMPositionBuilderAtEnd(g->builder, ok_bb);
        LLVMValueRef nlen = LLVMBuildSub(g->builder, end_v, start_v, "slnlen");
        LLVMValueRef is_nonempty =
            LLVMBuildICmp(g->builder, LLVMIntSGT, nlen, LLVMConstInt(i64_ty, 0, 0), "slne");
        LLVMBuildCondBr(g->builder, is_nonempty, nonempty_bb, empty_bb);

        LLVMPositionBuilderAtEnd(g->builder, nonempty_bb);
        LLVMValueRef nptr = LLVMBuildGEP2(g->builder, i8_ty, sptr, &start_v, 1, "slnptr");
        LLVMValueRef slice_val = LLVMGetUndef(str_ty);
        slice_val = LLVMBuildInsertValue(g->builder, slice_val, nptr, 0, "sl0");
        slice_val = LLVMBuildInsertValue(g->builder, slice_val, nlen, 1, "sl1");
        slice_val = LLVMBuildInsertValue(g->builder, slice_val, sowner, 2, "sl2");
        lg_emit_rc_op(g, TYPE_STR, slice_val, true);
        LLVMBuildStore(g->builder, LLVMConstNull(res_ty), rslot);
        LLVMBuildStore(g->builder, LLVMConstInt(i8_ty, 0, 0),
                       LLVMBuildStructGEP2(g->builder, res_ty, rslot, 0, "slokt"));
        LLVMBuildStore(g->builder, slice_val,
                       LLVMBuildStructGEP2(g->builder, res_ty, rslot, 1, "slokp"));
        LLVMBuildBr(g->builder, done_bb);

        LLVMPositionBuilderAtEnd(g->builder, empty_bb);
        LLVMBuildStore(g->builder, LLVMConstNull(res_ty), rslot);
        LLVMBuildStore(g->builder, LLVMConstInt(i8_ty, 0, 0),
                       LLVMBuildStructGEP2(g->builder, res_ty, rslot, 0, "slemt"));
        LLVMBuildBr(g->builder, done_bb);

        LLVMPositionBuilderAtEnd(g->builder, oob_bb);
        {
            LLVMValueRef emsg = LLVMBuildGlobalStringPtr(g->builder, "out of bounds", "sloobmsg");
            LLVMValueRef estr = LLVMGetUndef(str_ty);
            estr = LLVMBuildInsertValue(g->builder, estr, emsg, 0, "oe0");
            estr = LLVMBuildInsertValue(g->builder, estr, LLVMConstInt(i64_ty, 13, 0), 1, "oe1");
            estr = LLVMBuildInsertValue(g->builder, estr, LLVMConstNull(ptr_ty), 2, "oe2");
            LLVMBuildStore(g->builder, LLVMConstNull(res_ty), rslot);
            LLVMBuildStore(g->builder, LLVMConstInt(i8_ty, 1, 0),
                           LLVMBuildStructGEP2(g->builder, res_ty, rslot, 0, "sloobt"));
            LLVMBuildStore(g->builder, estr,
                           LLVMBuildStructGEP2(g->builder, res_ty, rslot, 1, "sloobp"));
            LLVMBuildBr(g->builder, done_bb);
        }

        LLVMPositionBuilderAtEnd(g->builder, utf8_bb);
        {
            LLVMValueRef emsg =
                LLVMBuildGlobalStringPtr(g->builder, "not a utf-8 boundary", "slutf8msg");
            LLVMValueRef estr = LLVMGetUndef(str_ty);
            estr = LLVMBuildInsertValue(g->builder, estr, emsg, 0, "ue0");
            estr = LLVMBuildInsertValue(g->builder, estr, LLVMConstInt(i64_ty, 20, 0), 1, "ue1");
            estr = LLVMBuildInsertValue(g->builder, estr, LLVMConstNull(ptr_ty), 2, "ue2");
            LLVMBuildStore(g->builder, LLVMConstNull(res_ty), rslot);
            LLVMBuildStore(g->builder, LLVMConstInt(i8_ty, 1, 0),
                           LLVMBuildStructGEP2(g->builder, res_ty, rslot, 0, "slutf8t"));
            LLVMBuildStore(g->builder, estr,
                           LLVMBuildStructGEP2(g->builder, res_ty, rslot, 1, "slutf8p"));
            LLVMBuildBr(g->builder, done_bb);
        }

        LLVMPositionBuilderAtEnd(g->builder, done_bb);
        out = LLVMBuildLoad2(g->builder, res_ty, rslot, "slval");
        break;
    }
    case IR_STR_CASE: {
        LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(g->ctx, 0);
        LLVMTypeRef i8_ty = LLVMInt8TypeInContext(g->ctx);
        LLVMTypeRef i64_ty = LLVMInt64TypeInContext(g->ctx);
        LLVMValueRef sv = g->vals[in->str_alloc.a];
        LLVMValueRef sptr = LLVMBuildExtractValue(g->builder, sv, 0, "cptr");
        LLVMValueRef slen = LLVMBuildExtractValue(g->builder, sv, 1, "clen");
        LLVMValueRef up = LLVMConstInt(i8_ty, in->str_alloc.subop, 0);
        LLVMValueRef buf_ptr = nullptr;
        LLVMValueRef owner = nullptr;
        if (in->str_alloc.kind == IR_ALLOC_REGION) {
            LLVMValueRef reg = lg_find_region_alloca(g, in->str_alloc.scope_id);
            if (reg == nullptr) {
                lg_fail(g, "IR_STR_CASE references missing region %" PRIu32,
                        in->str_alloc.scope_id);
                return true;
            }
            LLVMTypeRef cparams[4] = {ptr_ty, ptr_ty, i64_ty, i8_ty};
            LLVMTypeRef cty = nullptr;
            LLVMValueRef cfn =
                lg_get_rt_fn(g->mod, g->ctx, "axon_str_case_region", ptr_ty, cparams, 4, &cty);
            LLVMValueRef cargs[4] = {reg, sptr, slen, up};
            buf_ptr = LLVMBuildCall2(g->builder, cty, cfn, cargs, 4, "casebuf");
            owner = LLVMConstNull(ptr_ty);
        } else {
            LLVMTypeRef cparams[3] = {ptr_ty, i64_ty, i8_ty};
            LLVMTypeRef cty = nullptr;
            LLVMValueRef cfn =
                lg_get_rt_fn(g->mod, g->ctx, "axon_str_case_rc", ptr_ty, cparams, 3, &cty);
            LLVMValueRef cargs[3] = {sptr, slen, up};
            buf_ptr = LLVMBuildCall2(g->builder, cty, cfn, cargs, 3, "casebuf");
            owner = buf_ptr;
        }
        LLVMValueRef res = LLVMGetUndef(lg_llvm_str_type(g->ctx));
        res = LLVMBuildInsertValue(g->builder, res, buf_ptr, 0, "cs0");
        res = LLVMBuildInsertValue(g->builder, res, slen, 1, "cs1");
        res = LLVMBuildInsertValue(g->builder, res, owner, 2, "cs2");
        out = res;
        break;
    }
    case IR_STR_REPEAT: {
        LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(g->ctx, 0);
        LLVMTypeRef i64_ty = LLVMInt64TypeInContext(g->ctx);
        LLVMValueRef sv = g->vals[in->str_alloc.a];
        LLVMValueRef nv = g->vals[in->str_alloc.b];
        LLVMValueRef sptr = LLVMBuildExtractValue(g->builder, sv, 0, "rptr");
        LLVMValueRef slen = LLVMBuildExtractValue(g->builder, sv, 1, "rlen");
        LLVMValueRef len_ptr = g->strlen_alloca;
        LLVMValueRef buf_ptr = nullptr;
        LLVMValueRef owner = nullptr;
        if (in->str_alloc.kind == IR_ALLOC_REGION) {
            LLVMValueRef reg = lg_find_region_alloca(g, in->str_alloc.scope_id);
            if (reg == nullptr) {
                lg_fail(g, "IR_STR_REPEAT references missing region %" PRIu32,
                        in->str_alloc.scope_id);
                return true;
            }
            LLVMTypeRef rparams[5] = {ptr_ty, ptr_ty, i64_ty, i64_ty, ptr_ty};
            LLVMTypeRef rty = nullptr;
            LLVMValueRef rfn =
                lg_get_rt_fn(g->mod, g->ctx, "axon_str_repeat_region", ptr_ty, rparams, 5, &rty);
            LLVMValueRef rargs[5] = {reg, sptr, slen, nv, len_ptr};
            buf_ptr = LLVMBuildCall2(g->builder, rty, rfn, rargs, 5, "repbuf");
            owner = LLVMConstNull(ptr_ty);
        } else {
            LLVMTypeRef rparams[4] = {ptr_ty, i64_ty, i64_ty, ptr_ty};
            LLVMTypeRef rty = nullptr;
            LLVMValueRef rfn =
                lg_get_rt_fn(g->mod, g->ctx, "axon_str_repeat_rc", ptr_ty, rparams, 4, &rty);
            LLVMValueRef rargs[4] = {sptr, slen, nv, len_ptr};
            buf_ptr = LLVMBuildCall2(g->builder, rty, rfn, rargs, 4, "repbuf");
            owner = buf_ptr;
        }
        LLVMValueRef out_len = LLVMBuildLoad2(g->builder, i64_ty, len_ptr, "replen");
        LLVMValueRef res = LLVMGetUndef(lg_llvm_str_type(g->ctx));
        res = LLVMBuildInsertValue(g->builder, res, buf_ptr, 0, "rp0");
        res = LLVMBuildInsertValue(g->builder, res, out_len, 1, "rp1");
        res = LLVMBuildInsertValue(g->builder, res, owner, 2, "rp2");
        out = res;
        break;
    }
    case IR_STR_JOIN: {
        LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(g->ctx, 0);
        LLVMTypeRef i64_ty = LLVMInt64TypeInContext(g->ctx);
        LLVMValueRef parts = g->vals[in->str_alloc.a];
        LLVMValueRef sep = g->vals[in->str_alloc.b];
        LLVMValueRef sep_ptr = LLVMBuildExtractValue(g->builder, sep, 0, "jsep");
        LLVMValueRef sep_len = LLVMBuildExtractValue(g->builder, sep, 1, "jsepl");
        LLVMValueRef len_ptr = g->strlen_alloca;
        LLVMValueRef buf_ptr = nullptr;
        LLVMValueRef owner = nullptr;
        if (in->str_alloc.kind == IR_ALLOC_REGION) {
            LLVMValueRef reg = lg_find_region_alloca(g, in->str_alloc.scope_id);
            if (reg == nullptr) {
                lg_fail(g, "IR_STR_JOIN references missing region %" PRIu32,
                        in->str_alloc.scope_id);
                return true;
            }
            LLVMTypeRef jparams[5] = {ptr_ty, ptr_ty, ptr_ty, i64_ty, ptr_ty};
            LLVMTypeRef jty = nullptr;
            LLVMValueRef jfn =
                lg_get_rt_fn(g->mod, g->ctx, "axon_str_join_region", ptr_ty, jparams, 5, &jty);
            LLVMValueRef jargs[5] = {reg, parts, sep_ptr, sep_len, len_ptr};
            buf_ptr = LLVMBuildCall2(g->builder, jty, jfn, jargs, 5, "jbuf");
            owner = LLVMConstNull(ptr_ty);
        } else {
            LLVMTypeRef jparams[4] = {ptr_ty, ptr_ty, i64_ty, ptr_ty};
            LLVMTypeRef jty = nullptr;
            LLVMValueRef jfn =
                lg_get_rt_fn(g->mod, g->ctx, "axon_str_join_rc", ptr_ty, jparams, 4, &jty);
            LLVMValueRef jargs[4] = {parts, sep_ptr, sep_len, len_ptr};
            buf_ptr = LLVMBuildCall2(g->builder, jty, jfn, jargs, 4, "jbuf");
            owner = buf_ptr;
        }
        LLVMValueRef out_len = LLVMBuildLoad2(g->builder, i64_ty, len_ptr, "jlen");
        LLVMValueRef res = LLVMGetUndef(lg_llvm_str_type(g->ctx));
        res = LLVMBuildInsertValue(g->builder, res, buf_ptr, 0, "jn0");
        res = LLVMBuildInsertValue(g->builder, res, out_len, 1, "jn1");
        res = LLVMBuildInsertValue(g->builder, res, owner, 2, "jn2");
        out = res;
        break;
    }
    case IR_STR_PARSE_INT:
    case IR_STR_PARSE_FLOAT: {
        bool is_int = in->op == IR_STR_PARSE_INT;
        LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(g->ctx, 0);
        LLVMTypeRef i8_ty = LLVMInt8TypeInContext(g->ctx);
        LLVMTypeRef i64_ty = LLVMInt64TypeInContext(g->ctx);
        LLVMTypeRef val_ty = is_int ? i64_ty : LLVMDoubleTypeInContext(g->ctx);
        LLVMTypeRef str_ty = lg_llvm_str_type(g->ctx);
        LLVMTypeRef res_ty = lg_llvm_type_of(g, in->type);
        if (res_ty == nullptr) {
            return true;
        }
        LLVMBasicBlockRef entry = LLVMGetEntryBasicBlock(g->cur_fn);
        LLVMValueRef first = LLVMGetFirstInstruction(entry);
        LLVMBuilderRef eb = LLVMCreateBuilderInContext(g->ctx);
        if (first != nullptr) {
            LLVMPositionBuilderBefore(eb, first);
        } else {
            LLVMPositionBuilderAtEnd(eb, entry);
        }
        LLVMValueRef vslot = LLVMBuildAlloca(eb, val_ty, "pval");
        LLVMValueRef rslot = LLVMBuildAlloca(eb, res_ty, "pres");
        LLVMDisposeBuilder(eb);

        LLVMValueRef sv = g->vals[in->unop.operand];
        LLVMValueRef sptr = LLVMBuildExtractValue(g->builder, sv, 0, "pptr");
        LLVMValueRef slen = LLVMBuildExtractValue(g->builder, sv, 1, "plen");
        LLVMTypeRef pparams[3] = {ptr_ty, i64_ty, ptr_ty};
        LLVMTypeRef pty = nullptr;
        LLVMValueRef pfn = lg_get_rt_fn(g->mod, g->ctx,
                                        is_int ? "axon_str_parse_int" : "axon_str_parse_float",
                                        i8_ty, pparams, 3, &pty);
        LLVMValueRef pargs[3] = {sptr, slen, vslot};
        LLVMValueRef ok_raw = LLVMBuildCall2(g->builder, pty, pfn, pargs, 3, "pok");
        LLVMValueRef ok_b =
            LLVMBuildICmp(g->builder, LLVMIntNE, ok_raw, LLVMConstInt(i8_ty, 0, 0), "pokb");

        LLVMBasicBlockRef ok_bb = LLVMAppendBasicBlockInContext(g->ctx, g->cur_fn, "p.ok");
        LLVMBasicBlockRef err_bb = LLVMAppendBasicBlockInContext(g->ctx, g->cur_fn, "p.err");
        LLVMBasicBlockRef done_bb = LLVMAppendBasicBlockInContext(g->ctx, g->cur_fn, "p.done");
        LLVMBuildCondBr(g->builder, ok_b, ok_bb, err_bb);

        LLVMPositionBuilderAtEnd(g->builder, ok_bb);
        LLVMValueRef parsed = LLVMBuildLoad2(g->builder, val_ty, vslot, "pv");
        LLVMBuildStore(g->builder, LLVMConstNull(res_ty), rslot);
        LLVMBuildStore(g->builder, LLVMConstInt(i8_ty, 0, 0),
                       LLVMBuildStructGEP2(g->builder, res_ty, rslot, 0, "pokt"));
        LLVMBuildStore(g->builder, parsed,
                       LLVMBuildStructGEP2(g->builder, res_ty, rslot, 1, "pokp"));
        LLVMBuildBr(g->builder, done_bb);

        LLVMPositionBuilderAtEnd(g->builder, err_bb);
        LLVMValueRef emsg = LLVMBuildGlobalStringPtr(g->builder, "parse failed", "pfmsg");
        LLVMValueRef estr = LLVMGetUndef(str_ty);
        estr = LLVMBuildInsertValue(g->builder, estr, emsg, 0, "pe0");
        estr = LLVMBuildInsertValue(g->builder, estr, LLVMConstInt(i64_ty, 12, 0), 1, "pe1");
        estr = LLVMBuildInsertValue(g->builder, estr, LLVMConstNull(ptr_ty), 2, "pe2");
        LLVMBuildStore(g->builder, LLVMConstNull(res_ty), rslot);
        LLVMBuildStore(g->builder, LLVMConstInt(i8_ty, 1, 0),
                       LLVMBuildStructGEP2(g->builder, res_ty, rslot, 0, "perrt"));
        LLVMBuildStore(g->builder, estr,
                       LLVMBuildStructGEP2(g->builder, res_ty, rslot, 1, "perrp"));
        LLVMBuildBr(g->builder, done_bb);

        LLVMPositionBuilderAtEnd(g->builder, done_bb);
        out = LLVMBuildLoad2(g->builder, res_ty, rslot, "pvalres");
        break;
    }
    case IR_RTCALL:
        out = emit_rtcall(g, in);
        break;
    default:
        return false;
    }
    *out_val = out;
    return true;
}
