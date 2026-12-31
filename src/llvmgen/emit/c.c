/*
 * llvmgen/emit/c.c - Code for calls straight to a function in a C library (IR_CCALL), and for
 * reading and writing what is at a pointer that one gave (IR_C_LOAD, IR_C_STORE), reading a member
 * of a union (IR_C_MEMBER), and functions that C can call (IR_C_FN).
 *
 * What goes over to C
 * -------------------
 * - Numbers and pointers as they are. C wants numbers of less than 32 bits extended to 32.
 * - `&name` as the address of a copy, which is on the stack for as long as the function runs. What
 *   C leaves there is a part of the result.
 * - A text as a copy that ends in a NUL. One that the program spells out needs no copy. Bytes for
 *   a `const char *` get that NUL too, as many functions look for it.
 * - A struct as C does it (cheader/pass.c): in registers, or as a copy in memory.
 * - Other bytes and lists as the address of their first element. For none of them that is not
 *   NULL, which has a meaning of its own for many functions.
 */

#include "llvmgen/internal.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "cheader/cheader.h"
#include "axon_rt.h"

/* The LLVM type for the type `id` of C, as a parameter or a result. */
static LLVMTypeRef type_of(gen_t *g, c_type_id_t id) {
    const c_type_t *type = &g->ir->c->types.items[id];
    return type->kind == C_VOID ? LLVMVoidTypeInContext(g->ctx)
           : type->kind == C_NUM ? lg_llvm_type_of(g, type->num)
                                 : LLVMPointerTypeInContext(g->ctx, 0);
}

/* The struct or union that the type `id` of C is, or NULL. */
static const c_record_t *record_of(gen_t *g, c_type_id_t id) {
    const c_type_t *type = &g->ir->c->types.items[id];
    return type->kind == C_RECORD ? &g->ir->c->records.items[type->of] : nullptr;
}

/* The LLVM type for part `i` of a struct that goes in registers. */
static LLVMTypeRef part_type(gen_t *g, const c_record_t *record, uint32_t i) {
    LLVMTypeRef float_ty = LLVMFloatTypeInContext(g->ctx);
    switch (record->parts[i]) {
    case C_PART_FLOAT:
        return float_ty;
    case C_PART_FLOATS:
        return LLVMVectorType(float_ty, 2);
    case C_PART_DOUBLE:
        return LLVMDoubleTypeInContext(g->ctx);
    case C_PART_INT:
        break;
    }
    return LLVMInt64TypeInContext(g->ctx);
}

/* The LLVM type of what a function returns whose result is `record`, in registers. */
static LLVMTypeRef parts_type(gen_t *g, const c_record_t *record) {
    LLVMTypeRef types[2] = {part_type(g, record, 0)};
    if (record->nparts == 1) {
        return types[0];
    }
    types[1] = part_type(g, record, 1);
    return LLVMStructTypeInContext(g->ctx, types, 2, /*Packed=*/0);
}

/* Memory for `record`, with room for all of its last register. */
static LLVMValueRef record_room(gen_t *g, const c_record_t *record, const char *name) {
    uint32_t size = record->nparts > 0 ? record->nparts * 8u : record->size;
    LLVMValueRef room =
        lg_entry_alloca(g, LLVMArrayType2(LLVMInt8TypeInContext(g->ctx), size), name);
    LLVMSetAlignment(room, 8);
    return room;
}

/* The address of part `i` of the struct at `at`. */
static LLVMValueRef part_at(gen_t *g, LLVMValueRef at, uint32_t i) {
    LLVMValueRef offset = LLVMConstInt(LLVMInt64TypeInContext(g->ctx), i * 8u, 0);
    return i == 0 ? at
                  : LLVMBuildGEP2(g->builder, LLVMInt8TypeInContext(g->ctx), at, &offset, 1,
                                  "c.part");
}

/* The arguments of a call as LLVM gets them: a struct can be two. */
typedef struct passed_t {
    LLVMValueRef *vals;
    LLVMTypeRef *types;
    uint32_t n;
    uint32_t ints;   /* registers that are left for them */
    uint32_t floats;
} passed_t;

static void pass(passed_t *p, LLVMValueRef v, LLVMTypeRef type) {
    p->vals[p->n] = v;
    p->types[p->n++] = type;
}

/* Passes a number or a pointer. */
static void pass_one(passed_t *p, LLVMValueRef v, LLVMTypeRef type) {
    LLVMTypeKind kind = LLVMGetTypeKind(type);
    bool is_float = kind == LLVMFloatTypeKind || kind == LLVMDoubleTypeKind;
    uint32_t *left = is_float ? &p->floats : &p->ints;
    *left -= *left > 0;
    pass(p, v, type);
}

/*
 * Passes the struct `v`. If there are too few registers for all of it, then it goes in memory, and
 * they stay free for the arguments after it. Returns whether it is in memory.
 */
static bool pass_record(gen_t *g, passed_t *p, const c_record_t *record, LLVMValueRef v) {
    LLVMValueRef room = record_room(g, record, "c.struct");
    LLVMSetAlignment(LLVMBuildStore(g->builder, v, room), record->align);
    uint32_t ints = 0;
    for (uint32_t i = 0; i < record->nparts; i++) {
        ints += record->parts[i] == C_PART_INT;
    }
    uint32_t floats = record->nparts - ints;
    if (record->nparts == 0 || ints > p->ints || floats > p->floats) {
        pass(p, room, LLVMPointerTypeInContext(g->ctx, 0));
        return true;
    }
    p->ints -= ints;
    p->floats -= floats;
    for (uint32_t i = 0; i < record->nparts; i++) {
        LLVMTypeRef type = part_type(g, record, i);
        LLVMValueRef part = LLVMBuildLoad2(g->builder, type, part_at(g, room, i), "c.reg");
        LLVMSetAlignment(part, 8);
        pass(p, part, type);
    }
    return false;
}

/* The struct that `call` returned in registers, as a value of the type `type`. */
static LLVMValueRef take_record(gen_t *g, const c_record_t *record, LLVMValueRef call,
                                LLVMTypeRef type) {
    LLVMValueRef room = record_room(g, record, "c.struct");
    for (uint32_t i = 0; i < record->nparts; i++) {
        LLVMValueRef part =
            record->nparts == 1 ? call : LLVMBuildExtractValue(g->builder, call, i, "c.reg");
        LLVMSetAlignment(LLVMBuildStore(g->builder, part, part_at(g, room, i)), 8);
    }
    LLVMValueRef v = LLVMBuildLoad2(g->builder, type, room, "c.value");
    LLVMSetAlignment(v, record->align);
    return v;
}

/* Says that argument `i` of `call` is the address of a struct: a copy, or where the result goes. */
static void mark_memory(gen_t *g, LLVMValueRef call, uint32_t i, const char *what,
                        const c_record_t *record) {
    LLVMTypeRef type = LLVMArrayType2(LLVMInt8TypeInContext(g->ctx), record->size);
    unsigned kind = LLVMGetEnumAttributeKindForName(what, strlen(what));
    LLVMAddCallSiteAttribute(call, i + 1, LLVMCreateTypeAttribute(g->ctx, kind, type));
    kind = LLVMGetEnumAttributeKindForName("align", 5);
    LLVMAddCallSiteAttribute(call, i + 1, LLVMCreateEnumAttribute(g->ctx, kind, 8));
}

/* A constant without a name that only this module has. */
static LLVMValueRef add_constant(gen_t *g, LLVMValueRef value, const char *name) {
    LLVMValueRef at = LLVMAddGlobal(g->mod, LLVMTypeOf(value), name);
    LLVMSetInitializer(at, value);
    LLVMSetGlobalConstant(at, 1);
    LLVMSetLinkage(at, LLVMPrivateLinkage);
    LLVMSetUnnamedAddress(at, LLVMGlobalUnnamedAddr);
    return at;
}

/* The text or bytes `v` as a constant that ends in a NUL, or NULL if they are not one. */
static LLVMValueRef constant_text(gen_t *g, LLVMValueRef v) {
    LLVMValueRef at = LLVMIsConstant(v) ? LLVMGetAggregateElement(v, 0) : nullptr;
    if (at == nullptr) {
        return nullptr;
    }
    size_t len = 0;
    const char *text = "";
    if (!LLVMIsNull(at)) {
        LLVMValueRef value = LLVMIsAGlobalVariable(at) ? LLVMGetInitializer(at) : nullptr;
        if (value == nullptr || !LLVMIsConstantString(value)) {
            return nullptr;
        }
        text = LLVMGetAsString(value, &len);
    }
    return add_constant(g, LLVMConstStringInContext2(g->ctx, text, len, /*DontNullTerminate=*/0),
                        "c.str");
}

/* A text on its way to C, which may have to be freed. */
typedef struct given_t {
    LLVMValueRef copy;
    LLVMValueRef room;
} given_t;

/*
 * Copies the text or bytes `v` for C, to the stack if they fit in the room for the `nth` ones of a
 * call.
 */
static given_t give_text(gen_t *g, LLVMValueRef v, uint32_t nth) {
    LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(g->ctx, 0);
    LLVMTypeRef room_ty = LLVMArrayType2(LLVMInt8TypeInContext(g->ctx), AXON_C_TEXT_ROOM);
    if (nth == g->c_rooms.len &&
        !array_push(g->arena, &g->c_rooms, lg_entry_alloca(g, room_ty, "c.room"))) {
        g->oom = true;
        return (given_t){0};
    }
    LLVMValueRef room = g->c_rooms.items[nth];
    LLVMTypeRef params[3] = {ptr_ty, LLVMInt64TypeInContext(g->ctx), ptr_ty};
    LLVMValueRef args[3] = {LLVMBuildExtractValue(g->builder, v, 0, "ctp"),
                            LLVMBuildExtractValue(g->builder, v, 1, "ctl"), room};
    LLVMTypeRef fn_ty = nullptr;
    LLVMValueRef fn = lg_get_rt_fn(g->mod, g->ctx, "axon_c_give", ptr_ty, params, 3, &fn_ty);
    return (given_t){.copy = LLVMBuildCall2(g->builder, fn_ty, fn, args, 3, "c.text"),
                     .room = room};
}

/* Frees the copy of a text after the call, if it was too long for the stack. */
static void take_text(gen_t *g, given_t given) {
    LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(g->ctx, 0);
    LLVMBasicBlockRef free_bb = LLVMAppendBasicBlockInContext(g->ctx, g->cur_fn, "c.free");
    LLVMBasicBlockRef next_bb = LLVMAppendBasicBlockInContext(g->ctx, g->cur_fn, "c.freed");
    LLVMValueRef fits = LLVMBuildICmp(g->builder, LLVMIntEQ, given.copy, given.room, "c.fits");
    LLVMBuildCondBr(g->builder, fits, next_bb, free_bb);
    LLVMPositionBuilderAtEnd(g->builder, free_bb);
    LLVMTypeRef fn_ty = nullptr;
    LLVMValueRef fn = lg_get_rt_helper(g->mod, g->ctx, "axon_c_take", &ptr_ty, 1, &fn_ty);
    LLVMBuildCall2(g->builder, fn_ty, fn, &given.copy, 1, "");
    LLVMBuildBr(g->builder, next_bb);
    LLVMPositionBuilderAtEnd(g->builder, next_bb);
}

/* The address of the first element of a list, a text or bytes: `at`, unless that is null. */
static LLVMValueRef first_element(gen_t *g, LLVMValueRef at) {
    LLVMValueRef none = LLVMGetNamedGlobal(g->mod, "c.none");
    if (none == nullptr) {
        none = add_constant(g, LLVMConstNull(LLVMInt64TypeInContext(g->ctx)), "c.none");
    }
    return LLVMBuildSelect(g->builder, LLVMBuildIsNull(g->builder, at, "c.empty"), none, at,
                           "c.first");
}

/* Where C finds the variable in `slot`: always at the same address. */
static LLVMValueRef home_of(gen_t *g, ir_slot_id_t slot, LLVMTypeRef type) {
    if (g->c_homes == nullptr) {
        g->c_homes = arena_alloc_zeroed(g->arena, g->fn->slots.len * sizeof *g->c_homes);
        if (g->c_homes == nullptr) {
            g->oom = true;
            return nullptr;
        }
    }
    if (g->c_homes[slot] == nullptr) {
        g->c_homes[slot] = lg_entry_alloca(g, type, "c.home");
    }
    return g->c_homes[slot];
}

/* The type of the value `v` in the function at hand. */
static type_id_t value_type(gen_t *g, ir_val_t v) {
    if (g->c_types == nullptr) {
        g->c_types = arena_alloc_zeroed(g->arena, (g->fn->nvalues + 1) * sizeof *g->c_types);
        if (g->c_types == nullptr) {
            g->oom = true;
            return TYPE_NONE;
        }
        for (size_t i = 0; i < g->fn->insts.len; i++) {
            const ir_inst_t *in = &g->fn->insts.items[i];
            if (in->result < g->fn->nvalues) {
                g->c_types[in->result] = in->type;
            }
        }
    }
    return g->c_types[v];
}

/* C wants numbers of less than 32 bits extended to that. */
static void extend_param(gen_t *g, LLVMValueRef call, uint32_t i, type_id_t type) {
    bool is_signed = type_is_signed_int(type);
    if (type == TYPE_BOOL || (type_is_int(type) && lg_type_bits(type) < 32)) {
        const char *name = is_signed ? "signext" : "zeroext";
        unsigned kind = LLVMGetEnumAttributeKindForName(name, strlen(name));
        LLVMAddCallSiteAttribute(call, i + 1, LLVMCreateEnumAttribute(g->ctx, kind, 0));
    }
}

static LLVMValueRef declare(gen_t *g, const c_fn_t *callee, LLVMTypeRef type) {
    LLVMValueRef fn = LLVMGetNamedFunction(g->mod, callee->symbol);
    if (fn == nullptr) {
        fn = LLVMAddFunction(g->mod, callee->symbol, type);
        lg_add_fn_attr(g, fn, "nounwind");
    }
    return fn;
}

LLVMValueRef lg_emit_ccall(gen_t *g, const ir_inst_t *in) {
    const c_fn_t *callee = &g->ir->c->fns.items[in->ccall.fn];
    uint32_t nargs = in->ccall.arg_count;
    const c_record_t *ret = record_of(g, callee->ret.type);
    passed_t passed = {.ints = 6, .floats = 8};
    passed.vals = arena_alloc(g->arena, (2 * nargs + 1) * sizeof *passed.vals);
    passed.types = arena_alloc(g->arena, (2 * nargs + 1) * sizeof *passed.types);
    given_t *given = arena_alloc(g->arena, (nargs + 1) * sizeof *given);
    /* Where each argument begins, and whether it is a struct in memory. */
    uint32_t *starts = arena_alloc(g->arena, (nargs + 1) * sizeof *starts);
    bool *in_memory = arena_alloc_zeroed(g->arena, (nargs + 1) * sizeof *in_memory);
    if (passed.vals == nullptr || passed.types == nullptr || given == nullptr ||
        starts == nullptr || in_memory == nullptr) {
        g->oom = true;
        return nullptr;
    }
    LLVMValueRef result = nullptr;
    if (ret != nullptr && ret->nparts == 0) {
        result = record_room(g, ret, "c.result");
        pass_one(&passed, result, LLVMPointerTypeInContext(g->ctx, 0));
    }
    uint32_t ngiven = 0;
    uint32_t next = in->ccall.ref_start;
    uint32_t end = next + in->ccall.ref_count;
    for (uint32_t i = 0; i < nargs && !g->oom; i++) {
        ir_val_t arg = g->fn->args.items[in->ccall.arg_start + i];
        LLVMValueRef v = g->vals[arg];
        type_id_t type = value_type(g, arg);
        LLVMValueRef to_c = v;
        starts[i] = passed.n;
        if (next < end && g->fn->c_refs.items[next].arg == i) {
            to_c = home_of(g, g->fn->c_refs.items[next++].slot, LLVMTypeOf(v));
            if (to_c != nullptr) {
                LLVMBuildStore(g->builder, v, to_c);
            }
        } else if (record_of(g, callee->params[i].type) != nullptr) {
            in_memory[i] = pass_record(g, &passed, record_of(g, callee->params[i].type), v);
            continue;
        } else if (type == TYPE_STR || (type == TYPE_BYTES && callee->params[i].is_text)) {
            to_c = constant_text(g, v);
            if (to_c == nullptr) {
                given[ngiven] = give_text(g, v, ngiven);
                to_c = given[ngiven++].copy;
            }
        } else if (type == TYPE_BYTES) {
            to_c = first_element(g, LLVMBuildExtractValue(g->builder, v, 0, "c.bytes"));
        } else if (type_is_list(g->ir->types, type)) {
            LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(g->ctx, 0);
            LLVMValueRef at = LLVMBuildStructGEP2(g->builder, lg_llvm_list_header_type(g->ctx), v,
                                                  0, "c.datap");
            to_c = first_element(g, LLVMBuildLoad2(g->builder, ptr_ty, at, "c.data"));
        }
        pass_one(&passed, to_c, type_of(g, callee->params[i].type));
    }
    LLVMTypeRef ret_ty = result != nullptr ? LLVMVoidTypeInContext(g->ctx)
                         : ret != nullptr  ? parts_type(g, ret)
                                           : type_of(g, callee->ret.type);
    LLVMTypeRef fn_ty = LLVMFunctionType(ret_ty, passed.types, passed.n, /*IsVarArg=*/0);
    if (g->oom || g->error != nullptr) {
        return nullptr;
    }
    bool returns = result != nullptr || LLVMGetTypeKind(ret_ty) != LLVMVoidTypeKind;
    LLVMValueRef call =
        LLVMBuildCall2(g->builder, fn_ty, declare(g, callee, fn_ty), passed.vals, passed.n,
                       returns && result == nullptr ? "c" : "");
    if (result != nullptr) {
        mark_memory(g, call, 0, "sret", ret);
    }
    for (uint32_t i = 0; i < nargs; i++) {
        const c_type_t *type = &g->ir->c->types.items[callee->params[i].type];
        if (type->kind == C_NUM) {
            extend_param(g, call, starts[i], type->num);
        } else if (in_memory[i]) {
            mark_memory(g, call, starts[i], "byval", record_of(g, callee->params[i].type));
        }
    }
    for (uint32_t i = 0; i < ngiven; i++) {
        take_text(g, given[i]);
    }

    const tuple_sig_t *parts = type_tuple_sig(g->ir->types, in->type);
    if (ret != nullptr) {
        LLVMTypeRef type = lg_llvm_type_of(g, parts != nullptr ? parts->elems[0] : in->type);
        if (type == nullptr) {
            return nullptr;
        }
        if (result == nullptr) {
            call = take_record(g, ret, call, type);
        } else {
            call = LLVMBuildLoad2(g->builder, type, result, "c.value");
            LLVMSetAlignment(call, ret->align);
        }
    }
    LLVMValueRef out = parts == nullptr ? call : LLVMGetUndef(lg_llvm_type_of(g, in->type));
    uint32_t part = 0;
    if (parts != nullptr && returns) {
        out = LLVMBuildInsertValue(g->builder, out, call, part++, "c.ret");
    }
    for (uint32_t r = in->ccall.ref_start; r < end; r++) {
        ir_c_ref_t ref = g->fn->c_refs.items[r];
        if (ref.is_out) {
            LLVMTypeRef type = lg_llvm_type_of(g, g->fn->slots.items[ref.slot].type);
            LLVMValueRef v = LLVMBuildLoad2(g->builder, type, g->c_homes[ref.slot], "c.out");
            out = parts == nullptr ? v
                                   : LLVMBuildInsertValue(g->builder, out, v, part++, "c.part");
        }
    }
    return out;
}

/* Stops the program if the pointer `at`, of the type `type`, is NULL. */
static void check_null(gen_t *g, LLVMValueRef at, type_id_t type) {
    LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(g->ctx, 0);
    LLVMBasicBlockRef null_bb = LLVMAppendBasicBlockInContext(g->ctx, g->cur_fn, "c.null");
    LLVMBasicBlockRef next_bb = LLVMAppendBasicBlockInContext(g->ctx, g->cur_fn, "c.there");
    LLVMValueRef is_null = LLVMBuildIsNull(g->builder, at, "c.isnull");
    LLVMBuildCondBr(g->builder, is_null, null_bb, next_bb);
    LLVMPositionBuilderAtEnd(g->builder, null_bb);
    const char *name = g->ir->c->types.items[type_get(g->ir->types, type)->c_type].name;
    LLVMValueRef text = add_constant(
        g, LLVMConstStringInContext2(g->ctx, name, strlen(name), /*DontNullTerminate=*/0),
        "c.type");
    LLVMTypeRef fn_ty = nullptr;
    LLVMValueRef fn = lg_get_rt_helper(g->mod, g->ctx, "axon_c_null", &ptr_ty, 1, &fn_ty);
    LLVMBuildCall2(g->builder, fn_ty, fn, &text, 1, "");
    LLVMBuildUnreachable(g->builder);
    LLVMPositionBuilderAtEnd(g->builder, next_bb);
}

/* The address that `in` reads or writes, and in `*align` what it is aligned to. */
static LLVMValueRef address_of(gen_t *g, const ir_inst_t *in, uint32_t *align) {
    LLVMTypeRef i8_ty = LLVMInt8TypeInContext(g->ctx);
    LLVMTypeRef i64_ty = LLVMInt64TypeInContext(g->ctx);
    LLVMValueRef at = g->vals[in->c_mem.ptr];
    check_null(g, at, in->aux_type);
    if (in->c_mem.index != IR_VAL_NONE) {
        LLVMValueRef index = g->vals[in->c_mem.index];
        index = type_is_signed_int(in->c_mem.index_type)
                    ? LLVMBuildSExtOrBitCast(g->builder, index, i64_ty, "c.i")
                    : LLVMBuildZExtOrBitCast(g->builder, index, i64_ty, "c.i");
        LLVMValueRef bytes = LLVMBuildMul(g->builder, index,
                                          LLVMConstInt(i64_ty, in->c_mem.stride, 0), "c.bytes");
        at = LLVMBuildGEP2(g->builder, i8_ty, at, &bytes, 1, "c.elem");
    }
    if (in->c_mem.offset > 0) {
        LLVMValueRef offset = LLVMConstInt(i64_ty, in->c_mem.offset, 0);
        at = LLVMBuildGEP2(g->builder, i8_ty, at, &offset, 1, "c.field");
    }
    *align = in->c_mem.align;
    while (in->c_mem.offset % *align != 0) {
        *align /= 2;
    }
    return at;
}

LLVMValueRef lg_emit_c_load(gen_t *g, const ir_inst_t *in) {
    LLVMTypeRef type = lg_llvm_type_of(g, in->type);
    if (type == nullptr) {
        return nullptr;
    }
    uint32_t align = 0;
    LLVMValueRef at = address_of(g, in, &align);
    LLVMValueRef load = LLVMBuildLoad2(g->builder, type, at, "c.value");
    LLVMSetAlignment(load, align);
    return load;
}

void lg_emit_c_store(gen_t *g, const ir_inst_t *in) {
    uint32_t align = 0;
    LLVMValueRef at = address_of(g, in, &align);
    LLVMSetAlignment(LLVMBuildStore(g->builder, g->vals[in->c_mem.val], at), align);
}

LLVMValueRef lg_emit_c_member(gen_t *g, const ir_inst_t *in) {
    LLVMValueRef v = g->vals[in->unop.operand];
    LLVMTypeRef type = lg_llvm_type_of(g, in->type);
    if (type == nullptr) {
        return nullptr;
    }
    LLVMValueRef at = lg_entry_alloca(g, LLVMTypeOf(v), "c.union");
    LLVMBuildStore(g->builder, v, at);
    return LLVMBuildLoad2(g->builder, type, at, "c.member");
}

/*
 * The function that C comes to when it calls a kept function of the type `cs`. Which one that is
 * says a register that C does not use for arguments (`nest`): see runtime/axon_c.c.
 */
static LLVMValueRef entry_from_c(gen_t *g, type_id_t type, const closure_sig_t *cs) {
    char name[48];
    (void)snprintf(name, sizeof name, "axon.from.c.%" PRIu32, type);
    LLVMValueRef fn = LLVMGetNamedFunction(g->mod, name);
    if (fn != nullptr) {
        return fn;
    }
    LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(g->ctx, 0);
    LLVMTypeRef ret_ty = lg_llvm_type_of(g, cs->ret);
    LLVMTypeRef *types = arena_alloc(g->arena, (cs->nparams + 1u) * sizeof *types);
    LLVMValueRef *args = arena_alloc(g->arena, (cs->nparams + 1u) * sizeof *args);
    if (ret_ty == nullptr || types == nullptr || args == nullptr) {
        g->oom = g->oom || ret_ty != nullptr;
        return nullptr;
    }
    types[0] = ptr_ty;
    for (uint32_t i = 0; i < cs->nparams; i++) {
        types[i + 1] = lg_llvm_type_of(g, cs->params[i]);
        if (types[i + 1] == nullptr) {
            return nullptr;
        }
    }
    LLVMTypeRef fn_ty = LLVMFunctionType(ret_ty, types, cs->nparams + 1, /*IsVarArg=*/0);
    fn = LLVMAddFunction(g->mod, name, fn_ty);
    LLVMSetLinkage(fn, LLVMInternalLinkage);
    LLVMAddAttributeAtIndex(
        fn, 1,
        LLVMCreateEnumAttribute(g->ctx, LLVMGetEnumAttributeKindForName("nest", 4), 0));
    if (cs->ret == TYPE_BOOL || (type_is_int(cs->ret) && lg_type_bits(cs->ret) < 32)) {
        const char *extend = type_is_signed_int(cs->ret) ? "signext" : "zeroext";
        unsigned kind = LLVMGetEnumAttributeKindForName(extend, strlen(extend));
        LLVMAddAttributeAtIndex(fn, LLVMAttributeReturnIndex,
                                LLVMCreateEnumAttribute(g->ctx, kind, 0));
    }

    LLVMBuilderRef b = LLVMCreateBuilderInContext(g->ctx);
    LLVMPositionBuilderAtEnd(b, LLVMAppendBasicBlockInContext(g->ctx, fn, "entry"));
    LLVMTypeRef enter_ty = nullptr;
    LLVMValueRef enter = lg_get_rt_helper(g->mod, g->ctx, "axon_c_enter", nullptr, 0, &enter_ty);
    LLVMBuildCall2(b, enter_ty, enter, nullptr, 0, "");
    LLVMTypeRef closure_ty = lg_llvm_closure_type(g->ctx);
    LLVMValueRef kept = LLVMBuildLoad2(b, closure_ty, LLVMGetParam(fn, 0), "kept");
    args[0] = LLVMBuildExtractValue(b, kept, 1, "env");
    for (uint32_t i = 0; i < cs->nparams; i++) {
        args[i + 1] = LLVMGetParam(fn, i + 1);
    }
    bool returns = LLVMGetTypeKind(ret_ty) != LLVMVoidTypeKind;
    LLVMValueRef result = LLVMBuildCall2(b, fn_ty, LLVMBuildExtractValue(b, kept, 0, "fn"), args,
                                         cs->nparams + 1, returns ? "result" : "");
    if (returns) {
        LLVMBuildRet(b, result);
    } else {
        LLVMBuildRetVoid(b);
    }
    LLVMDisposeBuilder(b);
    return fn;
}

LLVMValueRef lg_emit_c_fn(gen_t *g, const ir_inst_t *in) {
    const closure_sig_t *cs = type_closure_sig(g->ir->types, in->aux_type);
    if (cs == nullptr) {
        lg_fail(g, "invalid type of a function for C");
        return nullptr;
    }
    LLVMTypeRef ptr_ty = LLVMPointerTypeInContext(g->ctx, 0);
    LLVMTypeRef i64_ty = LLVMInt64TypeInContext(g->ctx);
    LLVMValueRef entry = entry_from_c(g, in->aux_type, cs);
    if (entry == nullptr) {
        return nullptr;
    }
    LLVMValueRef kept = g->vals[in->unop.operand];
    LLVMTypeRef types[4] = {ptr_ty, ptr_ty, ptr_ty, i64_ty};
    LLVMValueRef args[4] = {entry, LLVMBuildExtractValue(g->builder, kept, 0, "kept.fn"),
                            LLVMBuildExtractValue(g->builder, kept, 1, "kept.env"),
                            LLVMConstInt(i64_ty, g->ir->copies_captures ? sizeof(void *) : 0, 0)};
    LLVMTypeRef fn_ty = nullptr;
    LLVMValueRef fn = lg_get_rt_fn(g->mod, g->ctx, "axon_c_fn", ptr_ty, types, 4, &fn_ty);
    return LLVMBuildCall2(g->builder, fn_ty, fn, args, 4, "c.fn");
}
