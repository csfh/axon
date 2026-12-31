/*
 * llvmgen/print/fmt.c - Value stdout printing and `axon_strbuf_t`
 * interpolation formatting dispatch.
 */

#include "llvmgen/internal.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* ---- Formatting helpers for stdout (`print`/result) and `axon_strbuf_t` (interpolation) ---- */

static LLVMTypeRef type_of(LLVMContextRef ctx, const type_table_t *types,
                                             uint32_t nshapes, type_id_t id) {
    if (type_is_shape(types, id)) {
        shape_id_t sid = type_shape_id(types, id);
        if (sid < nshapes) {
            char sname[32];
            snprintf(sname, sizeof sname, "axon.shape.%" PRIu32, sid);
            return LLVMGetTypeByName2(ctx, sname);
        }
        return nullptr;
    }
    if (type_is_sum(types, id)) {
        return lg_llvm_sum_type_of_raw(ctx, types, nullptr, nshapes, id);
    }
    if (type_is_tuple(types, id)) {
        const tuple_sig_t *ts = type_tuple_sig(types, id);
        if (ts == nullptr || ts->nelems == 0 || ts->nelems > 64) {
            return nullptr;
        }
        LLVMTypeRef fields[64];
        for (uint32_t i = 0; i < ts->nelems; i++) {
            fields[i] = type_of(ctx, types, nshapes, ts->elems[i]);
            if (fields[i] == nullptr) {
                return nullptr;
            }
        }
        return LLVMStructTypeInContext(ctx, fields, ts->nelems, 0);
    }
    return lg_llvm_type_of_raw(ctx, types, nullptr, id);
}

static void emit_str(LLVMModuleRef mod, LLVMContextRef ctx, LLVMBuilderRef builder,
                        LLVMValueRef sb, const char *s) {
    if (s == nullptr || s[0] == '\0') {
        return;
    }
    LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(ctx, 0);
    LLVMTypeRef i64_ty = LLVMInt64TypeInContext(ctx);
    LLVMTypeRef params[3] = {ptr_ty, ptr_ty, i64_ty};
    LLVMTypeRef fn_ty = nullptr;
    LLVMValueRef fn = lg_get_rt_helper(mod, ctx, "axon_strbuf_bytes", params, 3, &fn_ty);
    LLVMValueRef str_val = LLVMBuildGlobalStringPtr(builder, s, "str");
    LLVMValueRef args[3] = {sb, str_val, LLVMConstInt(i64_ty, strlen(s), 0)};
    LLVMBuildCall2(builder, fn_ty, fn, args, 3, "");
}


/* Writes `val`, a `value` of std/json: { text, tape, pos, problem }. */
static void emit_json_value(LLVMContextRef ctx, LLVMModuleRef mod, LLVMBuilderRef builder,
                            LLVMValueRef sb, LLVMValueRef val) {
    LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(ctx, 0);
    LLVMTypeRef i64_ty = LLVMInt64TypeInContext(ctx);
    LLVMValueRef text = LLVMBuildExtractValue(builder, val, 0, "text");
    LLVMValueRef problem = LLVMBuildExtractValue(builder, val, 3, "problem");
    LLVMValueRef args[6] = {
        sb,
        LLVMBuildExtractValue(builder, text, 0, "tptr"),
        LLVMBuildExtractValue(builder, text, 1, "tlen"),
        LLVMBuildExtractValue(builder, val, 1, "tape"),
        LLVMBuildExtractValue(builder, val, 2, "pos"),
        LLVMBuildExtractValue(builder, problem, 1, "plen"),
    };
    LLVMTypeRef params[6] = {ptr_ty, ptr_ty, i64_ty, ptr_ty, i64_ty, i64_ty};
    LLVMTypeRef fn_ty = nullptr;
    LLVMValueRef fn = lg_get_rt_helper(mod, ctx, "axon_strbuf_json_value", params, 6, &fn_ty);
    LLVMBuildCall2(builder, fn_ty, fn, args, 6, "");
}

/* Writes what kind of thing `val` is, for one that has no text of its own. */
static void emit_kind(LLVMContextRef ctx, LLVMModuleRef mod, LLVMBuilderRef builder,
                      LLVMValueRef sb, const type_table_t *types, type_id_t ty, LLVMValueRef val) {
    if (!type_is_c_ptr(types, ty)) {
        emit_str(mod, ctx, builder, sb,
                          type_is_c_bytes(types, ty) ? type_c_bytes_name(types, ty)
                          : type_is_task(types, ty)  ? "task"
                          : type_is_sync(types, ty)  ? "value"
                          : ty == TYPE_UNIT          ? "unit"
                                                     : "function");
        return;
    }
    LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(ctx, 0);
    LLVMTypeRef params[2] = {ptr_ty, ptr_ty};
    LLVMTypeRef fn_ty = nullptr;
    LLVMValueRef fn = lg_get_rt_helper(mod, ctx, "axon_strbuf_str", params, 2, &fn_ty);
    LLVMValueRef args[2] = {
        sb,
        LLVMBuildSelect(builder, LLVMBuildIsNull(builder, val, "isnull"),
                        LLVMBuildGlobalStringPtr(builder, "NULL", "str"),
                        LLVMBuildGlobalStringPtr(builder, "pointer", "str"), "kind"),
    };
    LLVMBuildCall2(builder, fn_ty, fn, args, 2, "");
}

/* Where the fields of a shape are written to. */
typedef struct shape_out_t {
    arena_t *arena;
    LLVMContextRef ctx;
    LLVMModuleRef mod;
    LLVMBuilderRef builder;
    LLVMValueRef sb;
    const type_table_t *types;
    const llvmgen_shape_t *shapes;
    uint32_t nshapes;
    type_id_t json;
    const char *start; /* what comes before the next field */
    const char **err_out;
    bool *oom_out;
} shape_out_t;

/*
 * Writes the fields of `agg`. Those in a part of a C struct that has no name are written as if
 * they were its own, which is also how a program reads them.
 */
static void emit_fields(shape_out_t *out, const llvmgen_shape_t *shape, LLVMValueRef agg) {
    bool is_json = out->json != TYPE_NONE;
    for (uint32_t f = 0; f < shape->nfields; f++) {
        const llvmgen_shape_field_t *field = &shape->fields[f];
        LLVMValueRef val = LLVMBuildExtractValue(out->builder, agg, f, "ffld");
        if (field->name.len == 0 && type_is_shape(out->types, field->type)) {
            emit_fields(out, &out->shapes[type_shape_id(out->types, field->type)], val);
            continue;
        }
        const char *format = field->name.len == 0 ? "%s" : is_json ? "%s\"%.*s\":" : "%s%.*s: ";
        emit_str(out->mod, out->ctx, out->builder, out->sb,
                          lg_fmt_error(out->arena, format, out->start, STR_ARG(field->name)));
        out->start = is_json ? "," : ", ";
        lg_emit_fmt_value(out->arena, out->ctx, out->mod, out->builder, out->sb, out->types,
                          out->shapes, out->nshapes, field->type, val, true, out->json,
                          out->err_out, out->oom_out);
    }
}

static LLVMValueRef shape_fmt(arena_t *arena, LLVMContextRef ctx, LLVMModuleRef mod,
                                       const type_table_t *types,
                                       const llvmgen_shape_t *shapes, uint32_t nshapes,
                                       shape_id_t sid, type_id_t json,
                                const char **err_out, bool *oom_out) {
    bool is_json = json != TYPE_NONE;
    char fname[48];
    snprintf(fname, sizeof fname, "axon.%s.shape.%" PRIu32, is_json ? "json" : "fmt", sid);
    LLVMValueRef existing = LLVMGetNamedFunction(mod, fname);
    if (existing != nullptr) {
        return existing;
    }
    const llvmgen_shape_t *shape = &shapes[sid];
    char sname[32];
    snprintf(sname, sizeof sname, "axon.shape.%" PRIu32, sid);
    LLVMTypeRef st_ty = LLVMGetTypeByName2(ctx, sname);
    LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(ctx, 0);
    LLVMTypeRef params[2] = {ptr_ty, st_ty};
    LLVMTypeRef ffn_ty = LLVMFunctionType(LLVMVoidTypeInContext(ctx), params, 2, 0);
    LLVMValueRef ffn = LLVMAddFunction(mod, fname, ffn_ty);
    LLVMSetLinkage(ffn, LLVMInternalLinkage);

    LLVMBuilderRef builder = LLVMCreateBuilderInContext(ctx);
    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(ctx, ffn, "entry");
    LLVMPositionBuilderAtEnd(builder, entry);
    LLVMValueRef sb = LLVMGetParam(ffn, 0);
    LLVMValueRef agg = LLVMGetParam(ffn, 1);

    /* `name{ a: 1, b: 2 }`, or `{"a":1,"b":2}`. A part of a C struct without a name has none here. */
    bool has_name = !is_json && memchr(shape->name.ptr, '(', shape->name.len) == nullptr;
    str_t name = has_name ? shape->name : STR("");
    shape_out_t out = {.arena = arena, .ctx = ctx, .mod = mod, .builder = builder, .sb = sb,
                       .types = types, .shapes = shapes, .nshapes = nshapes, .json = json,
                       .start = lg_fmt_error(arena, "%.*s{%s", STR_ARG(name), is_json ? "" : " "),
                       .err_out = err_out, .oom_out = oom_out};
    emit_fields(&out, shape, agg);
    emit_str(mod, ctx, builder, sb,
                      shape->nfields == 0 ? lg_fmt_error(arena, "%.*s{}", STR_ARG(name))
                      : is_json           ? "}"
                                          : " }");
    LLVMBuildRetVoid(builder);
    LLVMDisposeBuilder(builder);
    return ffn;
}

static LLVMValueRef list_fmt(arena_t *arena, LLVMContextRef ctx, LLVMModuleRef mod,
                                      const type_table_t *types,
                                      const llvmgen_shape_t *shapes, uint32_t nshapes,
                                      type_id_t list_ty, type_id_t json,
                                const char **err_out, bool *oom_out) {
    bool is_json = json != TYPE_NONE;
    char fname[48];
    snprintf(fname, sizeof fname, "axon.%s.list.%" PRIu32, is_json ? "json" : "fmt", list_ty);
    LLVMValueRef existing = LLVMGetNamedFunction(mod, fname);
    if (existing != nullptr) {
        return existing;
    }
    type_id_t elem_ty = type_list_elem(types, list_ty);
    LLVMTypeRef elem_llvm_ty = type_of(ctx, types, nshapes, elem_ty);
    LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(ctx, 0);
    LLVMTypeRef i64_ty = LLVMInt64TypeInContext(ctx);
    LLVMTypeRef hdr_ty = lg_llvm_list_header_type(ctx);
    LLVMTypeRef params[2] = {ptr_ty, ptr_ty};
    LLVMTypeRef ffn_ty = LLVMFunctionType(LLVMVoidTypeInContext(ctx), params, 2, 0);
    LLVMValueRef ffn = LLVMAddFunction(mod, fname, ffn_ty);
    LLVMSetLinkage(ffn, LLVMInternalLinkage);

    LLVMBuilderRef builder = LLVMCreateBuilderInContext(ctx);
    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(ctx, ffn, "entry");
    LLVMBasicBlockRef cond = LLVMAppendBasicBlockInContext(ctx, ffn, "cond");
    LLVMBasicBlockRef body = LLVMAppendBasicBlockInContext(ctx, ffn, "body");
    LLVMBasicBlockRef sep_bb = LLVMAppendBasicBlockInContext(ctx, ffn, "sep");
    LLVMBasicBlockRef emit_bb = LLVMAppendBasicBlockInContext(ctx, ffn, "emit");
    LLVMBasicBlockRef done = LLVMAppendBasicBlockInContext(ctx, ffn, "done");

    LLVMPositionBuilderAtEnd(builder, entry);
    LLVMValueRef sb = LLVMGetParam(ffn, 0);
    LLVMValueRef lp = LLVMGetParam(ffn, 1);
    LLVMValueRef data = LLVMBuildLoad2(builder, ptr_ty,
                                       LLVMBuildStructGEP2(builder, hdr_ty, lp, 0, "dp"), "data");
    LLVMValueRef len = LLVMBuildLoad2(builder, i64_ty,
                                      LLVMBuildStructGEP2(builder, hdr_ty, lp, 1, "lp"), "len");
    emit_str(mod, ctx, builder, sb, "[");
    LLVMValueRef idx_slot = LLVMBuildAlloca(builder, i64_ty, "i");
    LLVMBuildStore(builder, LLVMConstInt(i64_ty, 0, 0), idx_slot);
    LLVMBuildBr(builder, cond);

    LLVMPositionBuilderAtEnd(builder, cond);
    LLVMValueRef ci = LLVMBuildLoad2(builder, i64_ty, idx_slot, "ci");
    LLVMBuildCondBr(builder, LLVMBuildICmp(builder, LLVMIntSLT, ci, len, "lt"), body, done);

    LLVMPositionBuilderAtEnd(builder, body);
    LLVMBuildCondBr(builder, LLVMBuildICmp(builder, LLVMIntSGT, ci, LLVMConstInt(i64_ty, 0, 0), "gt0"),
                    sep_bb, emit_bb);

    LLVMPositionBuilderAtEnd(builder, sep_bb);
    emit_str(mod, ctx, builder, sb, is_json ? "," : ", ");
    LLVMBuildBr(builder, emit_bb);

    LLVMPositionBuilderAtEnd(builder, emit_bb);
    LLVMValueRef ev = LLVMBuildLoad2(builder, elem_llvm_ty,
                                     LLVMBuildGEP2(builder, elem_llvm_ty, data, &ci, 1, "ep"), "ev");
    lg_emit_fmt_value(arena, ctx, mod, builder, sb, types, shapes, nshapes, elem_ty, ev,
                   true, json, err_out, oom_out);
    LLVMBuildStore(builder, LLVMBuildAdd(builder, ci, LLVMConstInt(i64_ty, 1, 0), "ni"), idx_slot);
    LLVMBuildBr(builder, cond);

    LLVMPositionBuilderAtEnd(builder, done);
    emit_str(mod, ctx, builder, sb, "]");
    LLVMBuildRetVoid(builder);
    LLVMDisposeBuilder(builder);
    return ffn;
}

static LLVMValueRef tuple_fmt(arena_t *arena, LLVMContextRef ctx, LLVMModuleRef mod,
                                 const type_table_t *types, const llvmgen_shape_t *shapes,
                                 uint32_t nshapes, type_id_t tuple_ty, type_id_t json,
                                const char **err_out, bool *oom_out) {
    bool is_json = json != TYPE_NONE;
    char fname[48];
    snprintf(fname, sizeof fname, "axon.%s.tuple.%" PRIu32, is_json ? "json" : "fmt", tuple_ty);
    LLVMValueRef existing = LLVMGetNamedFunction(mod, fname);
    if (existing != nullptr) {
        return existing;
    }
    const tuple_sig_t *ts = type_tuple_sig(types, tuple_ty);
    LLVMTypeRef tup_llvm = type_of(ctx, types, nshapes, tuple_ty);
    if (ts == nullptr || tup_llvm == nullptr) {
        if (err_out != nullptr) {
            *err_out = lg_fmt_error(arena, "missing LLVM type for tuple %" PRIu32, tuple_ty);
        }
        return nullptr;
    }
    LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(ctx, 0);
    LLVMTypeRef params[2] = {ptr_ty, tup_llvm};
    LLVMTypeRef ffn_ty = LLVMFunctionType(LLVMVoidTypeInContext(ctx), params, 2, 0);
    LLVMValueRef ffn = LLVMAddFunction(mod, fname, ffn_ty);
    LLVMSetLinkage(ffn, LLVMInternalLinkage);

    LLVMBuilderRef b = LLVMCreateBuilderInContext(ctx);
    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(ctx, ffn, "entry");
    LLVMPositionBuilderAtEnd(b, entry);
    LLVMValueRef sb = LLVMGetParam(ffn, 0);
    LLVMValueRef agg = LLVMGetParam(ffn, 1);
    emit_str(mod, ctx, b, sb, is_json ? "[" : "(");
    for (uint32_t i = 0; i < ts->nelems; i++) {
        if (i > 0) {
            emit_str(mod, ctx, b, sb, is_json ? "," : ", ");
        }
        LLVMValueRef ev = LLVMBuildExtractValue(b, agg, i, "te");
        lg_emit_fmt_value(arena, ctx, mod, b, sb, types, shapes, nshapes, ts->elems[i], ev,
                          true, json, err_out, oom_out);
    }
    emit_str(mod, ctx, b, sb, is_json ? "]" : ")");
    LLVMBuildRetVoid(b);
    LLVMDisposeBuilder(b);
    return ffn;
}

static LLVMValueRef map_fmt(arena_t *arena, LLVMContextRef ctx, LLVMModuleRef mod,
                               const type_table_t *types, const llvmgen_shape_t *shapes,
                               uint32_t nshapes, type_id_t map_ty, type_id_t json,
                                const char **err_out, bool *oom_out) {
    bool is_json = json != TYPE_NONE;
    char fname[48];
    snprintf(fname, sizeof fname, "axon.%s.map.%" PRIu32, is_json ? "json" : "fmt", map_ty);
    LLVMValueRef existing = LLVMGetNamedFunction(mod, fname);
    if (existing != nullptr) {
        return existing;
    }
    const map_sig_t *ms = type_map_sig(types, map_ty);
    LLVMTypeRef klt = ms != nullptr ? type_of(ctx, types, nshapes, ms->key) : nullptr;
    LLVMTypeRef vlt = ms != nullptr ? type_of(ctx, types, nshapes, ms->val) : nullptr;
    if (ms == nullptr || klt == nullptr || vlt == nullptr) {
        if (err_out != nullptr) {
            *err_out = lg_fmt_error(arena, "missing LLVM key/value type for map %" PRIu32, map_ty);
        }
        return nullptr;
    }
    lg_map_layout_t ml = lg_compute_map_layout_raw(ctx, types, nullptr, nshapes, map_ty);
    LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(ctx, 0);
    LLVMTypeRef i8_ty = LLVMInt8TypeInContext(ctx);
    LLVMTypeRef i64_ty = LLVMInt64TypeInContext(ctx);
    LLVMTypeRef mhdr_ty = lg_llvm_map_header_type(ctx);
    LLVMTypeRef params[2] = {ptr_ty, ptr_ty};
    LLVMTypeRef ffn_ty = LLVMFunctionType(LLVMVoidTypeInContext(ctx), params, 2, 0);
    LLVMValueRef ffn = LLVMAddFunction(mod, fname, ffn_ty);
    LLVMSetLinkage(ffn, LLVMInternalLinkage);

    LLVMBuilderRef b = LLVMCreateBuilderInContext(ctx);
    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(ctx, ffn, "entry");
    LLVMBasicBlockRef empty_bb = LLVMAppendBasicBlockInContext(ctx, ffn, "empty");
    LLVMBasicBlockRef nonempty_bb = LLVMAppendBasicBlockInContext(ctx, ffn, "nonempty");
    LLVMBasicBlockRef cond = LLVMAppendBasicBlockInContext(ctx, ffn, "cond");
    LLVMBasicBlockRef body = LLVMAppendBasicBlockInContext(ctx, ffn, "body");
    LLVMBasicBlockRef live = LLVMAppendBasicBlockInContext(ctx, ffn, "live");
    LLVMBasicBlockRef sep_bb = LLVMAppendBasicBlockInContext(ctx, ffn, "sep");
    LLVMBasicBlockRef emit_bb = LLVMAppendBasicBlockInContext(ctx, ffn, "emit");
    LLVMBasicBlockRef step = LLVMAppendBasicBlockInContext(ctx, ffn, "step");
    LLVMBasicBlockRef done = LLVMAppendBasicBlockInContext(ctx, ffn, "done");

    LLVMPositionBuilderAtEnd(b, entry);
    LLVMValueRef sb = LLVMGetParam(ffn, 0);
    LLVMValueRef mp = LLVMGetParam(ffn, 1);
    LLVMValueRef idx_slot = LLVMBuildAlloca(b, i64_ty, "i");
    LLVMValueRef em_slot = LLVMBuildAlloca(b, i64_ty, "em");
    LLVMValueRef len =
        LLVMBuildLoad2(b, i64_ty, LLVMBuildStructGEP2(b, mhdr_ty, mp, 2, "lp"), "len");
    LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntEQ, len, LLVMConstInt(i64_ty, 0, 0), "isz"),
                    empty_bb, nonempty_bb);

    LLVMPositionBuilderAtEnd(b, empty_bb);
    emit_str(mod, ctx, b, sb, is_json ? "{}" : "map{}");
    LLVMBuildRetVoid(b);

    LLVMPositionBuilderAtEnd(b, nonempty_bb);
    LLVMValueRef entries =
        LLVMBuildLoad2(b, ptr_ty, LLVMBuildStructGEP2(b, mhdr_ty, mp, 0, "ep"), "entries");
    LLVMValueRef used =
        LLVMBuildLoad2(b, i64_ty, LLVMBuildStructGEP2(b, mhdr_ty, mp, 3, "up"), "used");
    emit_str(mod, ctx, b, sb, is_json ? "{" : "map{ ");
    LLVMBuildStore(b, LLVMConstInt(i64_ty, 0, 0), idx_slot);
    LLVMBuildStore(b, LLVMConstInt(i64_ty, 0, 0), em_slot);
    LLVMBuildBr(b, cond);

    LLVMPositionBuilderAtEnd(b, cond);
    LLVMValueRef ci = LLVMBuildLoad2(b, i64_ty, idx_slot, "ci");
    LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntSLT, ci, used, "lt"), body, done);

    LLVMPositionBuilderAtEnd(b, body);
    LLVMValueRef base_off = LLVMBuildMul(b, ci, LLVMConstInt(i64_ty, ml.entry_sz, 0), "boff");
    LLVMValueRef aoff = LLVMBuildAdd(b, base_off, LLVMConstInt(i64_ty, 8, 0), "aoff");
    LLVMValueRef alive =
        LLVMBuildLoad2(b, i8_ty, LLVMBuildGEP2(b, i8_ty, entries, &aoff, 1, "aptr"), "alive");
    LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntNE, alive, LLVMConstInt(i8_ty, 0, 0), "islive"),
                    live, step);

    LLVMPositionBuilderAtEnd(b, live);
    LLVMValueRef em = LLVMBuildLoad2(b, i64_ty, em_slot, "emv");
    LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntSGT, em, LLVMConstInt(i64_ty, 0, 0), "gt0"),
                    sep_bb, emit_bb);

    LLVMPositionBuilderAtEnd(b, sep_bb);
    emit_str(mod, ctx, b, sb, is_json ? "," : ", ");
    LLVMBuildBr(b, emit_bb);

    LLVMPositionBuilderAtEnd(b, emit_bb);
    LLVMValueRef koff = LLVMBuildAdd(b, base_off, LLVMConstInt(i64_ty, ml.key_off, 0), "koff");
    LLVMValueRef kv =
        LLVMBuildLoad2(b, klt, LLVMBuildGEP2(b, i8_ty, entries, &koff, 1, "kptr"), "kv");
    lg_emit_fmt_value(arena, ctx, mod, b, sb, types, shapes, nshapes, ms->key, kv, true, json,
                      err_out, oom_out);
    emit_str(mod, ctx, b, sb, is_json ? ":" : ": ");
    LLVMValueRef voff = LLVMBuildAdd(b, base_off, LLVMConstInt(i64_ty, ml.val_off, 0), "voff");
    LLVMValueRef vv =
        LLVMBuildLoad2(b, vlt, LLVMBuildGEP2(b, i8_ty, entries, &voff, 1, "vptr"), "vv");
    lg_emit_fmt_value(arena, ctx, mod, b, sb, types, shapes, nshapes, ms->val, vv, true, json,
                      err_out, oom_out);
    LLVMBuildStore(b, LLVMBuildAdd(b, em, LLVMConstInt(i64_ty, 1, 0), "nem"), em_slot);
    LLVMBuildBr(b, step);

    LLVMPositionBuilderAtEnd(b, step);
    LLVMBuildStore(b, LLVMBuildAdd(b, ci, LLVMConstInt(i64_ty, 1, 0), "ni"), idx_slot);
    LLVMBuildBr(b, cond);

    LLVMPositionBuilderAtEnd(b, done);
    emit_str(mod, ctx, b, sb, is_json ? "}" : " }");
    LLVMBuildRetVoid(b);
    LLVMDisposeBuilder(b);
    return ffn;
}

static LLVMValueRef sum_fmt(arena_t *arena, LLVMContextRef ctx, LLVMModuleRef mod,
                               const type_table_t *types, const llvmgen_shape_t *shapes,
                               uint32_t nshapes, type_id_t sum_ty, type_id_t json,
                                const char **err_out, bool *oom_out) {
    bool is_json = json != TYPE_NONE;
    char fname[48];
    snprintf(fname, sizeof fname, "axon.%s.sum.%" PRIu32, is_json ? "json" : "fmt", sum_ty);
    LLVMValueRef existing = LLVMGetNamedFunction(mod, fname);
    if (existing != nullptr) {
        return existing;
    }
    LLVMTypeRef sum_llvm = type_of(ctx, types, nshapes, sum_ty);
    if (sum_llvm == nullptr) {
        if (err_out != nullptr) {
            *err_out = lg_fmt_error(arena, "missing LLVM type for sum %" PRIu32, sum_ty);
        }
        return nullptr;
    }
    LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(ctx, 0);
    LLVMTypeRef params[2] = {ptr_ty, sum_llvm};
    LLVMTypeRef ffn_ty = LLVMFunctionType(LLVMVoidTypeInContext(ctx), params, 2, 0);
    LLVMValueRef ffn = LLVMAddFunction(mod, fname, ffn_ty);
    LLVMSetLinkage(ffn, LLVMInternalLinkage);

    LLVMBuilderRef b = LLVMCreateBuilderInContext(ctx);
    LLVMBasicBlockRef entry = LLVMAppendBasicBlockInContext(ctx, ffn, "entry");
    LLVMBasicBlockRef done = LLVMAppendBasicBlockInContext(ctx, ffn, "done");
    LLVMPositionBuilderAtEnd(b, entry);
    LLVMValueRef sb = LLVMGetParam(ffn, 0);
    LLVMValueRef val = LLVMGetParam(ffn, 1);
    LLVMValueRef slot = LLVMBuildAlloca(b, sum_llvm, "sum");
    LLVMBuildStore(b, val, slot);
    LLVMValueRef tag = LLVMBuildExtractValue(b, val, 0, "tag");
    LLVMValueRef pay_ptr = LLVMBuildStructGEP2(b, sum_llvm, slot, 1, "payp");

    bool is_res = type_is_result(types, sum_ty);
    bool is_opt = type_is_option(types, sum_ty);
    uint32_t nv = type_sum_variant_count(types, sum_ty);
    LLVMValueRef sw = LLVMBuildSwitch(b, tag, done, nv);
    LLVMTypeRef i8_ty = LLVMInt8TypeInContext(ctx);
    for (uint32_t v = 0; v < nv; v++) {
        type_id_t vty = type_sum_variant_type(types, sum_ty, v);
        LLVMBasicBlockRef vbb = LLVMAppendBasicBlockInContext(ctx, ffn, "vf");
        LLVMAddCase(sw, LLVMConstInt(i8_ty, v, 0), vbb);
        LLVMPositionBuilderAtEnd(b, vbb);
        if (is_opt) {
            if (v == 1) {
                emit_str(mod, ctx, b, sb, is_json ? "null" : "none");
            } else {
                emit_str(mod, ctx, b, sb, is_json ? "" : "some(");
                LLVMTypeRef vllvm = type_of(ctx, types, nshapes, vty);
                LLVMValueRef pv = LLVMBuildLoad2(b, vllvm, pay_ptr, "pv");
                lg_emit_fmt_value(arena, ctx, mod, b, sb, types, shapes, nshapes, vty, pv,
                                  true, json, err_out, oom_out);
                emit_str(mod, ctx, b, sb, is_json ? "" : ")");
            }
            LLVMBuildBr(b, done);
            continue;
        }
        if (is_res) {
            emit_str(mod, ctx, b, sb, v == 0 ? "ok(" : "err(");
        }
        if (vty == TYPE_UNIT) {
            emit_str(mod, ctx, b, sb, is_json ? "null" : "unit");
        } else {
            LLVMTypeRef vllvm = type_of(ctx, types, nshapes, vty);
            LLVMValueRef pv = LLVMBuildLoad2(b, vllvm, pay_ptr, "pv");
            lg_emit_fmt_value(arena, ctx, mod, b, sb, types, shapes, nshapes, vty, pv,
                              true, json, err_out, oom_out);
        }
        if (is_res) {
            emit_str(mod, ctx, b, sb, ")");
        }
        LLVMBuildBr(b, done);
    }
    LLVMPositionBuilderAtEnd(b, done);
    LLVMBuildRetVoid(b);
    LLVMDisposeBuilder(b);
    return ffn;
}

void lg_emit_fmt_value(arena_t *arena, LLVMContextRef ctx, LLVMModuleRef mod,
                           LLVMBuilderRef builder, LLVMValueRef sb,
                           const type_table_t *types, const llvmgen_shape_t *shapes,
                           uint32_t nshapes, type_id_t ty, LLVMValueRef val,
                           bool quote_str, type_id_t json, const char **err_out,
                           bool *oom_out) {
    bool is_json = json != TYPE_NONE;
    LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(ctx, 0);
    LLVMTypeRef i64_ty = LLVMInt64TypeInContext(ctx);
    if (type_is_signed_int(ty)) {
        if (lg_type_bits(ty) < 64) {
            val = LLVMBuildSExt(builder, val, i64_ty, "sext");
        }
        LLVMTypeRef params[2] = {ptr_ty, i64_ty};
        LLVMTypeRef fn_ty = nullptr;
        LLVMValueRef fn = lg_get_rt_helper(mod, ctx, "axon_strbuf_i64", params, 2, &fn_ty);
        LLVMValueRef args[2] = {sb, val};
        LLVMBuildCall2(builder, fn_ty, fn, args, 2, "");
    } else if (type_is_unsigned_int(ty)) {
        if (lg_type_bits(ty) < 64) {
            val = LLVMBuildZExt(builder, val, i64_ty, "zext");
        }
        LLVMTypeRef params[2] = {ptr_ty, i64_ty};
        LLVMTypeRef fn_ty = nullptr;
        LLVMValueRef fn = lg_get_rt_helper(mod, ctx, "axon_strbuf_ui64", params, 2, &fn_ty);
        LLVMValueRef args[2] = {sb, val};
        LLVMBuildCall2(builder, fn_ty, fn, args, 2, "");
    } else if (ty == TYPE_BOOL) {
        LLVMTypeRef i8_ty = LLVMInt8TypeInContext(ctx);
        val = LLVMBuildZExt(builder, val, i8_ty, "zext");
        LLVMTypeRef params[2] = {ptr_ty, i8_ty};
        LLVMTypeRef fn_ty = nullptr;
        LLVMValueRef fn = lg_get_rt_helper(
            mod, ctx, is_json ? "axon_strbuf_json_bool" : "axon_strbuf_bool", params, 2, &fn_ty);
        LLVMValueRef args[2] = {sb, val};
        LLVMBuildCall2(builder, fn_ty, fn, args, 2, "");
    } else if (ty == TYPE_F32) {
        LLVMTypeRef f32_ty = LLVMFloatTypeInContext(ctx);
        LLVMTypeRef params[2] = {ptr_ty, f32_ty};
        LLVMTypeRef fn_ty = nullptr;
        LLVMValueRef fn = lg_get_rt_helper(
            mod, ctx, is_json ? "axon_strbuf_json_f32" : "axon_strbuf_f32", params, 2, &fn_ty);
        LLVMValueRef args[2] = {sb, val};
        LLVMBuildCall2(builder, fn_ty, fn, args, 2, "");
    } else if (ty == TYPE_F64) {
        LLVMTypeRef f64_ty = LLVMDoubleTypeInContext(ctx);
        LLVMTypeRef params[2] = {ptr_ty, f64_ty};
        LLVMTypeRef fn_ty = nullptr;
        LLVMValueRef fn = lg_get_rt_helper(
            mod, ctx, is_json ? "axon_strbuf_json_f64" : "axon_strbuf_f64", params, 2, &fn_ty);
        LLVMValueRef args[2] = {sb, val};
        LLVMBuildCall2(builder, fn_ty, fn, args, 2, "");
    } else if (type_is_str_like(ty)) {
        LLVMTypeRef params[3] = {ptr_ty, ptr_ty, i64_ty};
        LLVMTypeRef fn_ty = nullptr;
        const char *hname = is_json ? "axon_strbuf_json_str"
                            : ty == TYPE_BYTES
                                ? "axon_strbuf_bytes_lit"
                                : (ty == TYPE_LOCATOR
                                       ? "axon_strbuf_locator_lit"
                                       : (quote_str ? "axon_strbuf_str_quoted"
                                                    : "axon_strbuf_bytes"));
        LLVMValueRef fn = lg_get_rt_helper(mod, ctx, hname, params, 3, &fn_ty);
        LLVMValueRef args[3] = {
            sb,
            LLVMBuildExtractValue(builder, val, 0, "sptr"),
            LLVMBuildExtractValue(builder, val, 1, "slen"),
        };
        LLVMBuildCall2(builder, fn_ty, fn, args, 3, "");
    } else if (ty == TYPE_DURATION) {
        LLVMTypeRef params[2] = {ptr_ty, i64_ty};
        LLVMTypeRef fn_ty = nullptr;
        LLVMValueRef fn = lg_get_rt_helper(
            mod, ctx, is_json ? "axon_strbuf_json_duration" : "axon_strbuf_duration", params, 2, &fn_ty);
        LLVMValueRef args[2] = {sb, val};
        LLVMBuildCall2(builder, fn_ty, fn, args, 2, "");
    } else if (is_json && ty == json) {
        emit_json_value(ctx, mod, builder, sb, val);
    } else if (is_json && ty == TYPE_UNIT) {
        emit_str(mod, ctx, builder, sb, "null");
    } else if (type_is_shape(types, ty)) {
        LLVMValueRef ffn = shape_fmt(arena, ctx, mod, types, shapes, nshapes,
                                              type_shape_id(types, ty), json, err_out, oom_out);
        if (ffn != nullptr) {
            LLVMValueRef args[2] = {sb, val};
            LLVMBuildCall2(builder, LLVMGlobalGetValueType(ffn), ffn, args, 2, "");
        }
    } else if (type_is_sum(types, ty)) {
        LLVMValueRef ffn = sum_fmt(arena, ctx, mod, types, shapes, nshapes,
                                             ty, json, err_out, oom_out);
        if (ffn != nullptr) {
            LLVMValueRef args[2] = {sb, val};
            LLVMBuildCall2(builder, LLVMGlobalGetValueType(ffn), ffn, args, 2, "");
        }
    } else if (type_is_list(types, ty)) {
        LLVMValueRef ffn = list_fmt(arena, ctx, mod, types, shapes, nshapes,
                                             ty, json, err_out, oom_out);
        if (ffn != nullptr) {
            LLVMValueRef args[2] = {sb, val};
            LLVMBuildCall2(builder, LLVMGlobalGetValueType(ffn), ffn, args, 2, "");
        }
    } else if (type_is_map(types, ty)) {
        LLVMValueRef ffn = map_fmt(arena, ctx, mod, types, shapes, nshapes,
                                             ty, json, err_out, oom_out);
        if (ffn != nullptr) {
            LLVMValueRef args[2] = {sb, val};
            LLVMBuildCall2(builder, LLVMGlobalGetValueType(ffn), ffn, args, 2, "");
        }
    } else if (type_is_tuple(types, ty)) {
        LLVMValueRef ffn = tuple_fmt(arena, ctx, mod, types, shapes, nshapes,
                                               ty, json, err_out, oom_out);
        if (ffn != nullptr) {
            LLVMValueRef args[2] = {sb, val};
            LLVMBuildCall2(builder, LLVMGlobalGetValueType(ffn), ffn, args, 2, "");
        }
    } else {
        emit_kind(ctx, mod, builder, sb, types, ty, val);
    }
}

/* Prints a value made of others, by writing all of it into a text first. */
static void print_text_of(arena_t *arena, LLVMContextRef ctx, LLVMModuleRef mod,
                          LLVMBuilderRef builder, const type_table_t *types,
                          const llvmgen_shape_t *shapes, uint32_t nshapes, type_id_t ty,
                          LLVMValueRef val, const char **err_out, bool *oom_out) {
    /* In the entry block, or a loop would take more of the stack each time. */
    LLVMBasicBlockRef entry =
        LLVMGetEntryBasicBlock(LLVMGetBasicBlockParent(LLVMGetInsertBlock(builder)));
    LLVMBuilderRef at_entry = LLVMCreateBuilderInContext(ctx);
    LLVMValueRef first = LLVMGetFirstInstruction(entry);
    if (first != nullptr) {
        LLVMPositionBuilderBefore(at_entry, first);
    } else {
        LLVMPositionBuilderAtEnd(at_entry, entry);
    }
    LLVMValueRef sb = LLVMBuildAlloca(at_entry, lg_llvm_strbuf_type(ctx), "print");
    LLVMDisposeBuilder(at_entry);

    LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(ctx, 0);
    LLVMTypeRef init_ty = nullptr;
    LLVMValueRef init = lg_get_rt_helper(mod, ctx, "axon_strbuf_init", &ptr_ty, 1, &init_ty);
    LLVMBuildCall2(builder, init_ty, init, &sb, 1, "");
    lg_emit_fmt_value(arena, ctx, mod, builder, sb, types, shapes, nshapes, ty, val, false,
                      TYPE_NONE, err_out, oom_out);
    LLVMTypeRef print_ty = nullptr;
    LLVMValueRef print =
        lg_get_rt_helper(mod, ctx, "axon_strbuf_print_destroy", &ptr_ty, 1, &print_ty);
    LLVMBuildCall2(builder, print_ty, print, &sb, 1, "");
}

void lg_emit_print_value(arena_t *arena, LLVMContextRef ctx, LLVMModuleRef mod,
                             LLVMBuilderRef builder, const type_table_t *types,
                             const llvmgen_shape_t *shapes, uint32_t nshapes,
                             type_id_t ty, LLVMValueRef val,
                             const char **err_out, bool *oom_out) {
    if (type_is_signed_int(ty)) {
        LLVMTypeRef i64_ty = LLVMInt64TypeInContext(ctx);
        if (lg_type_bits(ty) < 64) {
            val = LLVMBuildSExt(builder, val, i64_ty, "sext");
        }
        LLVMTypeRef fn_ty = nullptr;
        LLVMValueRef fn = lg_get_rt_helper(mod, ctx, "axon_print_i64", &i64_ty, 1, &fn_ty);
        LLVMBuildCall2(builder, fn_ty, fn, &val, 1, "");
    } else if (type_is_unsigned_int(ty)) {
        LLVMTypeRef i64_ty = LLVMInt64TypeInContext(ctx);
        if (lg_type_bits(ty) < 64) {
            val = LLVMBuildZExt(builder, val, i64_ty, "zext");
        }
        LLVMTypeRef fn_ty = nullptr;
        LLVMValueRef fn = lg_get_rt_helper(mod, ctx, "axon_print_ui64", &i64_ty, 1, &fn_ty);
        LLVMBuildCall2(builder, fn_ty, fn, &val, 1, "");
    } else if (ty == TYPE_BOOL) {
        LLVMTypeRef i8_ty = LLVMInt8TypeInContext(ctx);
        val = LLVMBuildZExt(builder, val, i8_ty, "zext");
        LLVMTypeRef fn_ty = nullptr;
        LLVMValueRef fn = lg_get_rt_helper(mod, ctx, "axon_print_bool", &i8_ty, 1, &fn_ty);
        LLVMBuildCall2(builder, fn_ty, fn, &val, 1, "");
    } else if (ty == TYPE_F32) {
        LLVMTypeRef f32_ty = LLVMFloatTypeInContext(ctx);
        LLVMTypeRef fn_ty = nullptr;
        LLVMValueRef fn = lg_get_rt_helper(mod, ctx, "axon_print_f32", &f32_ty, 1, &fn_ty);
        LLVMBuildCall2(builder, fn_ty, fn, &val, 1, "");
    } else if (ty == TYPE_F64) {
        LLVMTypeRef f64_ty = LLVMDoubleTypeInContext(ctx);
        LLVMTypeRef fn_ty = nullptr;
        LLVMValueRef fn = lg_get_rt_helper(mod, ctx, "axon_print_f64", &f64_ty, 1, &fn_ty);
        LLVMBuildCall2(builder, fn_ty, fn, &val, 1, "");
    } else if (type_is_str_like(ty)) {
        LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(ctx, 0);
        LLVMTypeRef i64_ty = LLVMInt64TypeInContext(ctx);
        LLVMTypeRef params[2] = {ptr_ty, i64_ty};
        LLVMTypeRef fn_ty = nullptr;
        const char *pname = ty == TYPE_BYTES
                                ? "axon_print_bytes_lit"
                                : (ty == TYPE_LOCATOR ? "axon_print_locator_lit"
                                                      : "axon_print_bytes");
        LLVMValueRef fn = lg_get_rt_helper(mod, ctx, pname, params, 2, &fn_ty);
        LLVMValueRef args[2] = {
            LLVMBuildExtractValue(builder, val, 0, "sptr"),
            LLVMBuildExtractValue(builder, val, 1, "slen"),
        };
        LLVMBuildCall2(builder, fn_ty, fn, args, 2, "");
    } else if (ty == TYPE_DURATION) {
        LLVMTypeRef i64_ty = LLVMInt64TypeInContext(ctx);
        LLVMTypeRef fn_ty = nullptr;
        LLVMValueRef fn = lg_get_rt_helper(mod, ctx, "axon_print_duration", &i64_ty, 1, &fn_ty);
        LLVMBuildCall2(builder, fn_ty, fn, &val, 1, "");
    } else {
        print_text_of(arena, ctx, mod, builder, types, shapes, nshapes, ty, val, err_out, oom_out);
    }
}
