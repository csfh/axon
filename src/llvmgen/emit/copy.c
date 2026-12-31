/*
 * llvmgen/emit/copy.c - Code for IR_COPY: new lists and maps with the same contents.
 *
 * Each type of list or map gets a function that copies one, and what is within it. The runtime
 * copies the bytes, and then each element that has to be is copied or retained in its place.
 * Texts are shared, as they never change, and so are tasks. What was already copied is found in
 * a table of the runtime (runtime/axon_copy.c).
 */

#include "llvmgen/internal.h"

#include <inttypes.h>
#include <stdio.h>

static bool is_counted(gen_t *g, type_id_t type) {
    return lg_type_is_rc_cap_raw(g->ir->types, g->ir->shapes, g->ir->shape_field_types, type, 0);
}

static void count(gen_t *g, LLVMBuilderRef b, type_id_t type, LLVMValueRef val, bool is_retain) {
    lg_emit_rc_op_raw(g->ctx, g->mod, b, g->ir->types, g->ir->shapes, g->ir->shape_field_types,
                      type, val, is_retain);
}

/* Makes a value of one of the same type: emit_copy() or emit_own(). */
typedef LLVMValueRef make_fn_t(gen_t *g, LLVMBuilderRef b, type_id_t type, LLVMValueRef val);

static make_fn_t emit_copy;
static make_fn_t emit_own;

/* A new function that takes and returns `type`, or the one of that name that there is. */
static LLVMValueRef copy_fn(gen_t *g, const char *name, LLVMTypeRef type, bool *is_new) {
    LLVMValueRef fn = LLVMGetNamedFunction(g->mod, name);
    *is_new = fn == nullptr;
    if (fn == nullptr) {
        fn = LLVMAddFunction(g->mod, name, LLVMFunctionType(type, &type, 1, 0));
        LLVMSetLinkage(fn, LLVMInternalLinkage);
    }
    return fn;
}

static LLVMValueRef call_copy(LLVMBuilderRef b, LLVMValueRef fn, LLVMValueRef val) {
    return LLVMBuildCall2(b, LLVMGlobalGetValueType(fn), fn, &val, 1, "copied");
}

/* Puts what `make` makes of the value of `type` at `at` in its place. */
static void replace_at(gen_t *g, LLVMBuilderRef b, type_id_t type, LLVMValueRef at,
                       make_fn_t *make) {
    LLVMTypeRef llvm = lg_llvm_type_of(g, type);
    if (llvm != nullptr && is_counted(g, type)) {
        LLVMValueRef val = LLVMBuildLoad2(b, llvm, at, "old");
        LLVMBuildStore(b, make(g, b, type, val), at);
    }
}

/* A loop from 0 to `n` in a function that then returns `ret`. */
typedef struct each_t {
    LLVMValueRef i;
    LLVMValueRef next;
    LLVMBasicBlockRef head;
    LLVMBasicBlockRef done;
} each_t;

/* Goes to the body of the loop. */
static each_t each_begin(gen_t *g, LLVMBuilderRef b, LLVMValueRef fn, LLVMValueRef n) {
    LLVMTypeRef i64_ty = LLVMInt64TypeInContext(g->ctx);
    LLVMBasicBlockRef from = LLVMGetInsertBlock(b);
    each_t each = {
        .head = LLVMAppendBasicBlockInContext(g->ctx, fn, "each"),
        .done = LLVMAppendBasicBlockInContext(g->ctx, fn, "done"),
    };
    LLVMBasicBlockRef body = LLVMAppendBasicBlockInContext(g->ctx, fn, "body");
    LLVMBuildBr(b, each.head);
    LLVMPositionBuilderAtEnd(b, each.head);
    each.i = LLVMBuildPhi(b, i64_ty, "i");
    LLVMValueRef zero = LLVMConstInt(i64_ty, 0, 0);
    LLVMAddIncoming(each.i, &zero, &from, 1);
    LLVMBuildCondBr(b, LLVMBuildICmp(b, LLVMIntSLT, each.i, n, "more"), body, each.done);
    LLVMPositionBuilderAtEnd(b, body);
    return each;
}

static void each_end(gen_t *g, LLVMBuilderRef b, each_t each) {
    LLVMTypeRef i64_ty = LLVMInt64TypeInContext(g->ctx);
    LLVMBasicBlockRef from = LLVMGetInsertBlock(b);
    LLVMValueRef next = LLVMBuildAdd(b, each.i, LLVMConstInt(i64_ty, 1, 0), "next");
    LLVMAddIncoming(each.i, &next, &from, 1);
    LLVMBuildBr(b, each.head);
    LLVMPositionBuilderAtEnd(b, each.done);
}

/* Calls the runtime function `name`, which copies the bytes of what `from` has. */
static LLVMValueRef copy_bytes(gen_t *g, LLVMBuilderRef b, const char *name, LLVMValueRef from,
                               uint64_t size, uint64_t align, LLVMValueRef drop) {
    LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(g->ctx, 0);
    LLVMTypeRef i64_ty = LLVMInt64TypeInContext(g->ctx);
    LLVMTypeRef params[4] = {ptr_ty, i64_ty, i64_ty, ptr_ty};
    LLVMValueRef args[4] = {from, LLVMConstInt(i64_ty, size, 0), LLVMConstInt(i64_ty, align, 0),
                            drop};
    LLVMTypeRef fn_ty = nullptr;
    LLVMValueRef fn = lg_get_rt_fn(g->mod, g->ctx, name, ptr_ty, params, 4, &fn_ty);
    return LLVMBuildCall2(b, fn_ty, fn, args, 4, "to");
}

/* Goes on if `ptr` is null, or not null if `on_null` is false, and else returns it. */
static void return_unless(gen_t *g, LLVMBuilderRef b, LLVMValueRef fn, LLVMValueRef ptr,
                          bool on_null) {
    LLVMBasicBlockRef ret = LLVMAppendBasicBlockInContext(g->ctx, fn, "ret");
    LLVMBasicBlockRef on = LLVMAppendBasicBlockInContext(g->ctx, fn, "on");
    LLVMValueRef is_null = LLVMBuildIsNull(b, ptr, "null");
    LLVMBuildCondBr(b, is_null, on_null ? on : ret, on_null ? ret : on);
    LLVMPositionBuilderAtEnd(b, ret);
    LLVMBuildRet(b, ptr);
    LLVMPositionBuilderAtEnd(b, on);
}

/* What has the count of the list, map or environment `val`. */
static LLVMValueRef owner_of(gen_t *g, LLVMBuilderRef b, type_id_t type, LLVMValueRef val) {
    LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(g->ctx, 0);
    bool is_list = type_is_list(g->ir->types, type);
    if (!is_list && !type_is_map(g->ir->types, type)) {
        return val;
    }
    LLVMTypeRef hdr_ty =
        is_list ? lg_llvm_list_header_type(g->ctx) : lg_llvm_map_header_type(g->ctx);
    LLVMValueRef at = LLVMBuildStructGEP2(b, hdr_ty, val, is_list ? 3 : 8, "ownerp");
    return LLVMBuildLoad2(b, ptr_ty, at, "owner");
}

/*
 * The start of a function that copies its parameter: returns null, or the copy there is. Else
 * the owner of the parameter.
 */
static LLVMValueRef return_found(gen_t *g, LLVMBuilderRef b, LLVMValueRef fn, type_id_t type) {
    LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(g->ctx, 0);
    LLVMValueRef from = LLVMGetParam(fn, 0);
    return_unless(g, b, fn, from, false);
    LLVMValueRef owner = owner_of(g, b, type, from);
    LLVMTypeRef find_ty = nullptr;
    LLVMValueRef find = lg_get_rt_fn(g->mod, g->ctx, "axon_copy_find", ptr_ty,
                                     (LLVMTypeRef[]){ptr_ty, ptr_ty}, 2, &find_ty);
    LLVMValueRef args[2] = {from, owner};
    LLVMValueRef found = LLVMBuildCall2(b, find_ty, find, args, 2, "found");
    return_unless(g, b, fn, found, true);
    return owner;
}

/* Has others find `to` as the copy of the parameter of `fn`. */
static void note_copy(gen_t *g, LLVMBuilderRef b, LLVMValueRef fn, LLVMValueRef owner,
                      LLVMValueRef to) {
    LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(g->ctx, 0);
    LLVMTypeRef note_ty = nullptr;
    LLVMValueRef note = lg_get_rt_helper(g->mod, g->ctx, "axon_copy_note",
                                         (LLVMTypeRef[]){ptr_ty, ptr_ty, ptr_ty}, 3, &note_ty);
    LLVMBuildCall2(b, note_ty, note, (LLVMValueRef[]){LLVMGetParam(fn, 0), owner, to}, 3, "");
}

/* Has `make` replace each element of `list` that has a count. */
static void each_element(gen_t *g, LLVMBuilderRef b, LLVMValueRef fn, type_id_t type,
                         LLVMValueRef list, make_fn_t *make) {
    LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(g->ctx, 0);
    LLVMTypeRef i64_ty = LLVMInt64TypeInContext(g->ctx);
    LLVMTypeRef hdr_ty = lg_llvm_list_header_type(g->ctx);
    type_id_t elem = type_list_elem(g->ir->types, type);
    LLVMValueRef data =
        LLVMBuildLoad2(b, ptr_ty, LLVMBuildStructGEP2(b, hdr_ty, list, 0, "datap"), "data");
    LLVMValueRef len =
        LLVMBuildLoad2(b, i64_ty, LLVMBuildStructGEP2(b, hdr_ty, list, 1, "lenp"), "len");
    each_t each = each_begin(g, b, fn, len);
    LLVMValueRef at = LLVMBuildGEP2(b, lg_llvm_type_of(g, elem), data, &each.i, 1, "at");
    replace_at(g, b, elem, at, make);
    each_end(g, b, each);
}

/* The same with the keys and values of `map`. */
static void each_entry(gen_t *g, LLVMBuilderRef b, LLVMValueRef fn, type_id_t type,
                       LLVMValueRef map, make_fn_t *make) {
    LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(g->ctx, 0);
    LLVMTypeRef i64_ty = LLVMInt64TypeInContext(g->ctx);
    LLVMTypeRef i8_ty = LLVMInt8TypeInContext(g->ctx);
    LLVMTypeRef hdr_ty = lg_llvm_map_header_type(g->ctx);
    const map_sig_t *sig = type_map_sig(g->ir->types, type);
    lg_map_layout_t at = lg_compute_map_layout_raw(g->ctx, g->ir->types, g->ir->shapes, 0, type);
    LLVMValueRef entries =
        LLVMBuildLoad2(b, ptr_ty, LLVMBuildStructGEP2(b, hdr_ty, map, 0, "entriesp"), "entries");
    LLVMValueRef used =
        LLVMBuildLoad2(b, i64_ty, LLVMBuildStructGEP2(b, hdr_ty, map, 3, "usedp"), "used");
    each_t each = each_begin(g, b, fn, used);
    LLVMValueRef off = LLVMBuildMul(b, each.i, LLVMConstInt(i64_ty, at.entry_sz, 0), "off");
    LLVMValueRef entry = LLVMBuildGEP2(b, i8_ty, entries, &off, 1, "entry");
    /* An entry that was removed has nothing. */
    LLVMValueRef alive_off = LLVMConstInt(i64_ty, 8, 0);
    LLVMValueRef alive = LLVMBuildLoad2(
        b, i8_ty, LLVMBuildGEP2(b, i8_ty, entry, &alive_off, 1, "alivep"), "alive");
    LLVMBasicBlockRef live = LLVMAppendBasicBlockInContext(g->ctx, fn, "live");
    LLVMBasicBlockRef next = LLVMAppendBasicBlockInContext(g->ctx, fn, "skip");
    LLVMBuildCondBr(b, LLVMBuildIsNull(b, alive, "gone"), next, live);
    LLVMPositionBuilderAtEnd(b, live);
    LLVMValueRef key_off = LLVMConstInt(i64_ty, at.key_off, 0);
    LLVMValueRef val_off = LLVMConstInt(i64_ty, at.val_off, 0);
    replace_at(g, b, sig->key, LLVMBuildGEP2(b, i8_ty, entry, &key_off, 1, "key"), make);
    replace_at(g, b, sig->val, LLVMBuildGEP2(b, i8_ty, entry, &val_off, 1, "val"), make);
    LLVMBuildBr(b, next);
    LLVMPositionBuilderAtEnd(b, next);
    each_end(g, b, each);
}

static LLVMValueRef copy_list_fn(gen_t *g, type_id_t type) {
    LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(g->ctx, 0);
    char name[48];
    snprintf(name, sizeof name, "axon.copy.list.%" PRIu32, type);
    bool is_new = false;
    LLVMValueRef fn = copy_fn(g, name, ptr_ty, &is_new);
    type_id_t elem = type_list_elem(g->ir->types, type);
    LLVMTypeRef elem_ty = lg_llvm_type_of(g, elem);
    LLVMTargetDataRef dl = lg_get_alloc_datalayout(g);
    if (!is_new || elem_ty == nullptr || dl == nullptr) {
        return fn;
    }
    LLVMBuilderRef b = LLVMCreateBuilderInContext(g->ctx);
    LLVMPositionBuilderAtEnd(b, LLVMAppendBasicBlockInContext(g->ctx, fn, "entry"));
    LLVMValueRef owner = return_found(g, b, fn, type);
    LLVMValueRef to =
        copy_bytes(g, b, "axon_list_copy", LLVMGetParam(fn, 0), LLVMABISizeOfType(dl, elem_ty),
                   LLVMABIAlignmentOfType(dl, elem_ty), lg_get_list_drop_fn(g, type));
    note_copy(g, b, fn, owner, to);
    if (is_counted(g, elem)) {
        each_element(g, b, fn, type, to, emit_copy);
    }
    LLVMBuildRet(b, to);
    LLVMDisposeBuilder(b);
    return fn;
}

static LLVMValueRef copy_map_fn(gen_t *g, type_id_t type) {
    LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(g->ctx, 0);
    char name[48];
    snprintf(name, sizeof name, "axon.copy.map.%" PRIu32, type);
    bool is_new = false;
    LLVMValueRef fn = copy_fn(g, name, ptr_ty, &is_new);
    const map_sig_t *sig = type_map_sig(g->ir->types, type);
    if (!is_new || sig == nullptr) {
        return fn;
    }
    lg_map_layout_t at =
        lg_compute_map_layout_raw(g->ctx, g->ir->types, g->ir->shapes, 0, type);
    LLVMBuilderRef b = LLVMCreateBuilderInContext(g->ctx);
    LLVMPositionBuilderAtEnd(b, LLVMAppendBasicBlockInContext(g->ctx, fn, "entry"));
    LLVMValueRef owner = return_found(g, b, fn, type);
    LLVMValueRef to = copy_bytes(g, b, "axon_map_copy", LLVMGetParam(fn, 0), at.entry_sz,
                                 at.entry_al, lg_get_map_drop_fn(g, type));
    note_copy(g, b, fn, owner, to);
    if (is_counted(g, sig->key) || is_counted(g, sig->val)) {
        each_entry(g, b, fn, type, to, emit_copy);
    }
    LLVMBuildRet(b, to);
    LLVMDisposeBuilder(b);
    return fn;
}

/* For a value that is one of several types: has `make` replace what it is. */
static LLVMValueRef sum_fn(gen_t *g, type_id_t type, make_fn_t *make) {
    char name[48];
    snprintf(name, sizeof name, "axon.%s.union.%" PRIu32, make == emit_own ? "own" : "copy", type);
    bool is_new = false;
    LLVMTypeRef sum_ty = lg_llvm_type_of(g, type);
    LLVMValueRef fn = copy_fn(g, name, sum_ty, &is_new);
    if (!is_new) {
        return fn;
    }
    LLVMBuilderRef b = LLVMCreateBuilderInContext(g->ctx);
    LLVMPositionBuilderAtEnd(b, LLVMAppendBasicBlockInContext(g->ctx, fn, "entry"));
    LLVMValueRef slot = LLVMBuildAlloca(b, sum_ty, "slot");
    LLVMBuildStore(b, LLVMGetParam(fn, 0), slot);
    LLVMValueRef tag = LLVMBuildExtractValue(b, LLVMGetParam(fn, 0), 0, "tag");
    LLVMValueRef at = LLVMBuildStructGEP2(b, sum_ty, slot, 1, "at");
    LLVMBasicBlockRef done = LLVMAppendBasicBlockInContext(g->ctx, fn, "done");
    uint32_t n = type_sum_variant_count(g->ir->types, type);
    LLVMValueRef which = LLVMBuildSwitch(b, tag, done, n);
    for (uint32_t v = 0; v < n; v++) {
        type_id_t part = type_sum_variant_type(g->ir->types, type, v);
        if (is_counted(g, part)) {
            LLVMBasicBlockRef bb = LLVMAppendBasicBlockInContext(g->ctx, fn, "part");
            LLVMAddCase(which, LLVMConstInt(LLVMInt8TypeInContext(g->ctx), v, 0), bb);
            LLVMPositionBuilderAtEnd(b, bb);
            replace_at(g, b, part, at, make);
            LLVMBuildBr(b, done);
        }
    }
    LLVMPositionBuilderAtEnd(b, done);
    LLVMBuildRet(b, LLVMBuildLoad2(b, sum_ty, slot, "copied"));
    LLVMDisposeBuilder(b);
    return fn;
}

/* Copies what some function captured, with the function that is before it for that. */
static LLVMValueRef copy_any_env_fn(gen_t *g) {
    LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(g->ctx, 0);
    bool is_new = false;
    LLVMValueRef fn = copy_fn(g, "axon.copy.env", ptr_ty, &is_new);
    if (!is_new) {
        return fn;
    }
    LLVMValueRef env = LLVMGetParam(fn, 0);
    LLVMBuilderRef b = LLVMCreateBuilderInContext(g->ctx);
    LLVMPositionBuilderAtEnd(b, LLVMAppendBasicBlockInContext(g->ctx, fn, "entry"));
    return_unless(g, b, fn, env, false);
    LLVMValueRef own = LLVMBuildLoad2(b, ptr_ty, env, "own");
    LLVMBasicBlockRef share = LLVMAppendBasicBlockInContext(g->ctx, fn, "share");
    LLVMBasicBlockRef copy = LLVMAppendBasicBlockInContext(g->ctx, fn, "copy");
    LLVMBuildCondBr(b, LLVMBuildIsNull(b, own, "plain"), share, copy);
    LLVMPositionBuilderAtEnd(b, share);
    LLVMTypeRef retain_ty = nullptr;
    LLVMValueRef retain_fn =
        lg_get_rt_helper(g->mod, g->ctx, "axon_rc_retain", &ptr_ty, 1, &retain_ty);
    LLVMBuildCall2(b, retain_ty, retain_fn, &env, 1, "");
    LLVMBuildRet(b, env);
    LLVMPositionBuilderAtEnd(b, copy);
    LLVMBuildRet(b, LLVMBuildCall2(b, LLVMFunctionType(ptr_ty, &ptr_ty, 1, 0), own, &env, 1, "to"));
    LLVMDisposeBuilder(b);
    return fn;
}

/* True if IR_COPY makes something new for a part of a value of `type`. */
static bool has_new(gen_t *g, type_id_t type, uint32_t depth) {
    const type_table_t *types = g->ir->types;
    if (depth > 64 || !is_counted(g, type)) {
        return false;
    }
    if (type_is_list(types, type) || type_is_map(types, type)) {
        return true;
    }
    if (type_is_closure(types, type) || type_fn_captures(types, type)) {
        return g->ir->copies_captures;
    }
    if (type_is_tuple(types, type)) {
        const tuple_sig_t *sig = type_tuple_sig(types, type);
        for (uint32_t i = 0; i < sig->nelems; i++) {
            if (has_new(g, sig->elems[i], depth + 1)) {
                return true;
            }
        }
    } else if (type_is_shape(types, type)) {
        shape_id_t shape = type_shape_id(types, type);
        for (uint32_t i = 0; i < g->ir->shapes->items[shape].nfields; i++) {
            if (has_new(g, ir_field_type(g->ir, shape, i), depth + 1)) {
                return true;
            }
        }
    }
    for (uint32_t i = 0; i < type_sum_variant_count(types, type); i++) {
        if (has_new(g, type_sum_variant_type(types, type, i), depth + 1)) {
            return true;
        }
    }
    return false;
}

/*
 * Returns `internal ptr @axon.env.copy.<target_id>(ptr %env)`, which copies what a function
 * captured, or `ptr null` if that can be shared.
 */
LLVMValueRef lg_get_env_copy_fn(gen_t *g, uint32_t target_id) {
    LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(g->ctx, 0);
    LLVMTypeRef i64_ty = LLVMInt64TypeInContext(g->ctx);
    const ir_fn_t *target = &g->ir->fns.items[target_id];
    bool any = false;
    for (uint32_t c = 0; c < target->ncaptures && !any; c++) {
        any = has_new(g, target->slots.items[target->captures[c]].type, 0);
    }
    if (!any) {
        return LLVMConstNull(ptr_ty);
    }
    char name[48];
    snprintf(name, sizeof name, "axon.env.copy.%" PRIu32, target_id);
    bool is_new = false;
    LLVMValueRef fn = copy_fn(g, name, ptr_ty, &is_new);
    if (!is_new) {
        return fn;
    }
    LLVMTypeRef env_ty = lg_build_env_type(g, target);
    LLVMTargetDataRef dl = lg_get_alloc_datalayout(g);
    LLVMValueRef drop = lg_get_env_drop_fn(g, target_id);
    if (env_ty == nullptr || dl == nullptr || drop == nullptr) {
        return nullptr;
    }
    LLVMBuilderRef b = LLVMCreateBuilderInContext(g->ctx);
    LLVMPositionBuilderAtEnd(b, LLVMAppendBasicBlockInContext(g->ctx, fn, "entry"));
    LLVMValueRef owner = return_found(g, b, fn, TYPE_NONE);
    LLVMTypeRef params[3] = {i64_ty, i64_ty, ptr_ty};
    LLVMValueRef args[3] = {LLVMConstInt(i64_ty, LLVMABISizeOfType(dl, env_ty), 0),
                            LLVMConstInt(i64_ty, LLVMABIAlignmentOfType(dl, env_ty), 0), drop};
    LLVMTypeRef alloc_ty = nullptr;
    LLVMValueRef alloc = lg_get_rt_fn(g->mod, g->ctx, "axon_rc_alloc", ptr_ty, params, 3,
                                      &alloc_ty);
    LLVMValueRef to = LLVMBuildCall2(b, alloc_ty, alloc, args, 3, "to");
    lg_begin_env(g, b, env_ty, to);
    LLVMBuildStore(b, fn, to);
    note_copy(g, b, fn, owner, to);
    for (uint32_t c = 0; c < target->ncaptures; c++) {
        type_id_t type = target->slots.items[target->captures[c]].type;
        LLVMValueRef from_at = lg_env_field(g, b, env_ty, LLVMGetParam(fn, 0), c, "from.at");
        LLVMValueRef val = LLVMBuildLoad2(b, lg_llvm_type_of(g, type), from_at, "val");
        LLVMBuildStore(b, emit_copy(g, b, type, val),
                       lg_env_field(g, b, env_ty, to, c, "to.at"));
    }
    LLVMBuildRet(b, to);
    LLVMDisposeBuilder(b);
    return fn;
}

/* The shape, tuple or value of several types `val`, with its parts as `make` makes them. */
static LLVMValueRef with_parts(gen_t *g, LLVMBuilderRef b, type_id_t type, LLVMValueRef val,
                               make_fn_t *make) {
    const type_table_t *types = g->ir->types;
    const tuple_sig_t *tuple = type_is_tuple(types, type) ? type_tuple_sig(types, type) : nullptr;
    bool is_shape = type_is_shape(types, type);
    if (tuple == nullptr && !is_shape) {
        return call_copy(b, sum_fn(g, type, make), val);
    }
    shape_id_t shape = is_shape ? type_shape_id(types, type) : SHAPE_NONE;
    uint32_t n = is_shape ? g->ir->shapes->items[shape].nfields : tuple->nelems;
    for (uint32_t i = 0; i < n; i++) {
        type_id_t part = is_shape ? ir_field_type(g->ir, shape, i) : tuple->elems[i];
        if (is_counted(g, part)) {
            LLVMValueRef old = LLVMBuildExtractValue(b, val, i, "part");
            val = LLVMBuildInsertValue(b, val, make(g, b, part, old), i, "with");
        }
    }
    return val;
}

/* A value like `val` of `type` that the caller owns, with new lists and maps. */
static LLVMValueRef emit_copy(gen_t *g, LLVMBuilderRef b, type_id_t type, LLVMValueRef val) {
    const type_table_t *types = g->ir->types;
    if (!has_new(g, type, 0)) {
        count(g, b, type, val, true);
        return val;
    }
    if (type_is_list(types, type)) {
        return call_copy(b, copy_list_fn(g, type), val);
    }
    if (type_is_map(types, type)) {
        return call_copy(b, copy_map_fn(g, type), val);
    }
    if (type_is_closure(types, type) || type_fn_captures(types, type)) {
        LLVMValueRef env = LLVMBuildExtractValue(b, val, 1, "env");
        return LLVMBuildInsertValue(b, val, call_copy(b, copy_any_env_fn(g), env), 1, "with");
    }
    return with_parts(g, b, type, val, emit_copy);
}

/* The IR_COPY after `in` that is for the same task, or null. */
static const ir_inst_t *next_copy(const gen_t *g, const ir_inst_t *in) {
    const ir_inst_t *end = g->fn->insts.items + g->fn->insts.len;
    if ((in->flags & IR_F_COPY_MORE) == 0) {
        return nullptr;
    }
    do {
        in++;
    } while (in < end && in->op != IR_COPY);
    return in < end ? in : nullptr;
}

/* A copy of `val` if axon_sync_copies() says so, and else that itself. */
static LLVMValueRef copy_in_turn(gen_t *g, type_id_t type, LLVMValueRef val) {
    LLVMBuilderRef b = g->builder;
    LLVMTypeRef i8_ty = LLVMInt8TypeInContext(g->ctx);
    LLVMTypeRef in_turn_ty = nullptr;
    LLVMValueRef in_turn =
        lg_get_rt_fn(g->mod, g->ctx, "axon_sync_copies", i8_ty, nullptr, 0, &in_turn_ty);
    LLVMValueRef is_in = LLVMBuildCall2(b, in_turn_ty, in_turn, nullptr, 0, "turn");
    /* With one more count it is its own copy, unless others have it. */
    count(g, b, type, val, true);
    LLVMBasicBlockRef from = LLVMGetInsertBlock(b);
    LLVMValueRef fn = LLVMGetBasicBlockParent(from);
    LLVMBasicBlockRef copy = LLVMAppendBasicBlockInContext(g->ctx, fn, "turn.copy");
    LLVMBasicBlockRef next = LLVMAppendBasicBlockInContext(g->ctx, fn, "turn.next");
    LLVMBuildCondBr(b, LLVMBuildIsNull(b, is_in, "out"), next, copy);
    LLVMPositionBuilderAtEnd(b, copy);
    LLVMValueRef own = lg_emit_own(g, b, type, val);
    LLVMBasicBlockRef copied = LLVMGetInsertBlock(b);
    LLVMBuildBr(b, next);
    LLVMPositionBuilderAtEnd(b, next);
    LLVMValueRef phi = LLVMBuildPhi(b, LLVMTypeOf(val), "put");
    LLVMAddIncoming(phi, (LLVMValueRef[]){val, own}, (LLVMBasicBlockRef[]){from, copied}, 2);
    return phi;
}

/* Says if copies in turns are paused. Returns what was said before. */
static LLVMValueRef pause_copies(gen_t *g, LLVMValueRef paused) {
    LLVMTypeRef i8_ty = LLVMInt8TypeInContext(g->ctx);
    LLVMTypeRef fn_ty = nullptr;
    LLVMValueRef fn = lg_get_rt_fn(g->mod, g->ctx, "axon_sync_pause", i8_ty, &i8_ty, 1, &fn_ty);
    return LLVMBuildCall2(g->builder, fn_ty, fn, &paused, 1, "paused");
}

/* Emits the call `in`, which is IR_F_ONE_SIDE. */
void lg_emit_one_side(gen_t *g, const ir_inst_t *in) {
    ir_inst_t call = *in;
    call.flags &= (uint8_t)~IR_F_ONE_SIDE;
    LLVMValueRef yes = LLVMConstInt(LLVMInt8TypeInContext(g->ctx), 1, false);
    LLVMValueRef before = pause_copies(g, yes);
    lg_emit_ir_inst(g, &call);
    (void)pause_copies(g, before);
}

/* Emits the IR_COPY `in`, and with it all after it that are for the same task. */
void lg_emit_copies(gen_t *g, const ir_inst_t *in) {
    if (g->vals[in->result] != nullptr) {
        return;
    }
    if ((in->flags & IR_F_COPY_IN_TURN) != 0) {
        g->vals[in->result] = copy_in_turn(g, in->type, g->vals[in->unop.operand]);
        return;
    }
    /* With one more count each value itself is found too, if it is also within another. */
    for (const ir_inst_t *one = in; one != nullptr; one = next_copy(g, one)) {
        count(g, g->builder, one->type, g->vals[one->unop.operand], true);
    }
    for (const ir_inst_t *one = in; one != nullptr; one = next_copy(g, one)) {
        g->vals[one->result] = emit_copy(g, g->builder, one->type, g->vals[one->unop.operand]);
    }
    for (const ir_inst_t *one = in; one != nullptr; one = next_copy(g, one)) {
        count(g, g->builder, one->type, g->vals[one->unop.operand], false);
    }
    LLVMTypeRef end_ty = nullptr;
    LLVMValueRef end = lg_get_rt_helper(g->mod, g->ctx, "axon_copy_end", nullptr, 0, &end_ty);
    LLVMBuildCall2(g->builder, end_ty, end, nullptr, 0, "");
}

/* Gives up a count of what others have too, once all is copied. */
static void release_at_end(gen_t *g, LLVMBuilderRef b, LLVMValueRef owner) {
    LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(g->ctx, 0);
    LLVMTypeRef fn_ty = nullptr;
    LLVMValueRef fn = lg_get_rt_helper(g->mod, g->ctx, "axon_copy_release", &ptr_ty, 1, &fn_ty);
    LLVMBuildCall2(b, fn_ty, fn, &owner, 1, "");
}

/*
 * Returns `internal ptr @axon.own.<type>(ptr %box)`, which takes a list or map and returns it if
 * nothing else has it, with what is within it as emit_own() makes it. Else it returns a copy.
 */
static LLVMValueRef own_box_fn(gen_t *g, type_id_t type) {
    LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(g->ctx, 0);
    LLVMTypeRef i8_ty = LLVMInt8TypeInContext(g->ctx);
    char name[48];
    snprintf(name, sizeof name, "axon.own.%" PRIu32, type);
    bool is_new = false;
    LLVMValueRef fn = copy_fn(g, name, ptr_ty, &is_new);
    if (!is_new) {
        return fn;
    }
    LLVMValueRef box = LLVMGetParam(fn, 0);
    LLVMBuilderRef b = LLVMCreateBuilderInContext(g->ctx);
    LLVMPositionBuilderAtEnd(b, LLVMAppendBasicBlockInContext(g->ctx, fn, "entry"));
    return_unless(g, b, fn, box, false);
    LLVMValueRef owner = owner_of(g, b, type, box);
    LLVMTypeRef shared_ty = nullptr;
    LLVMValueRef shared_fn =
        lg_get_rt_fn(g->mod, g->ctx, "axon_copy_is_shared", i8_ty, &ptr_ty, 1, &shared_ty);
    LLVMValueRef shared = LLVMBuildCall2(b, shared_ty, shared_fn, &owner, 1, "shared");
    LLVMBasicBlockRef keep = LLVMAppendBasicBlockInContext(g->ctx, fn, "keep");
    LLVMBasicBlockRef copy = LLVMAppendBasicBlockInContext(g->ctx, fn, "copy");
    LLVMBuildCondBr(b, LLVMBuildIsNull(b, shared, "own"), keep, copy);
    LLVMPositionBuilderAtEnd(b, copy);
    LLVMValueRef to = emit_copy(g, b, type, box);
    release_at_end(g, b, owner);
    LLVMBuildRet(b, to);
    LLVMPositionBuilderAtEnd(b, keep);
    if (type_is_list(g->ir->types, type)) {
        if (has_new(g, type_list_elem(g->ir->types, type), 0)) {
            each_element(g, b, fn, type, box, emit_own);
        }
    } else {
        const map_sig_t *sig = type_map_sig(g->ir->types, type);
        if (has_new(g, sig->key, 0) || has_new(g, sig->val, 0)) {
            each_entry(g, b, fn, type, box, emit_own);
        }
    }
    LLVMBuildRet(b, box);
    LLVMDisposeBuilder(b);
    return fn;
}

/* For lg_emit_own(), without the end of a copy. */
static LLVMValueRef emit_own(gen_t *g, LLVMBuilderRef b, type_id_t type, LLVMValueRef val) {
    const type_table_t *types = g->ir->types;
    if (!has_new(g, type, 0)) {
        return val;
    }
    if (type_is_list(types, type) || type_is_map(types, type)) {
        return call_copy(b, own_box_fn(g, type), val);
    }
    if (type_is_closure(types, type) || type_fn_captures(types, type)) {
        LLVMValueRef to = emit_copy(g, b, type, val);
        release_at_end(g, b, LLVMBuildExtractValue(b, val, 1, "env"));
        return to;
    }
    return with_parts(g, b, type, val, emit_own);
}

/* The value `val` that the caller owns, with copies of the lists and maps that others have. */
LLVMValueRef lg_emit_own(gen_t *g, LLVMBuilderRef b, type_id_t type, LLVMValueRef val) {
    if (!has_new(g, type, 0)) {
        return val;
    }
    LLVMValueRef own = emit_own(g, b, type, val);
    LLVMTypeRef end_ty = nullptr;
    LLVMValueRef end = lg_get_rt_helper(g->mod, g->ctx, "axon_copy_end", nullptr, 0, &end_ty);
    LLVMBuildCall2(b, end_ty, end, nullptr, 0, "");
    return own;
}
