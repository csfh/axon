/*
 * types/types/c.c - The types of Axon that stand for C types (see cheader/cheader.h).
 */

#include <string.h>

#include "cheader/cheader.h"
#include "types/types.h"

bool type_is_c_ptr(const type_table_t *table, type_id_t id) {
    const type_t *type = type_get(table, id);
    return type != nullptr && type->kind == TYPE_KIND_C_PTR;
}

bool type_is_c_bytes(const type_table_t *table, type_id_t id) {
    const type_t *type = type_get(table, id);
    return type != nullptr && type->kind == TYPE_KIND_C_BYTES;
}

const char *type_c_bytes_name(const type_table_t *table, type_id_t id) {
    const c_type_t *type = &table->c->types.items[type_get(table, id)->c_type];
    size_t len = strlen(type->name);
    return type->kind == C_RECORD                    ? "union"
           : len > 0 && type->name[len - 1] == ']' ? "array"
                                                     : type->name;
}

type_id_t type_of_c(type_table_t *table, uint32_t c_type) {
    if (table->c == nullptr || c_type >= table->c->types.len) {
        return TYPE_NONE;
    }
    const c_type_t *type = &table->c->types.items[c_type];
    switch (type->kind) {
    case C_VOID:
        return TYPE_UNIT;
    case C_NUM:
        return type->num;
    case C_PTR:
        return type_intern(table, (type_t){.kind = TYPE_KIND_C_PTR, .c_type = c_type});
    case C_RECORD: {
        uint32_t shape = table->c_shapes != nullptr ? table->c_shapes[type->of] : UINT32_MAX;
        return shape != UINT32_MAX ? type_shape(table, shape) : TYPE_NONE;
    }
    case C_FN:
    case C_OTHER:
        break;
    }
    return TYPE_NONE;
}

type_id_t type_c_bytes(type_table_t *table, uint32_t c_type) {
    return type_intern(table, (type_t){.kind = TYPE_KIND_C_BYTES, .c_type = c_type});
}

type_id_t type_find_c(const type_table_t *table, uint32_t c_type) {
    const c_type_t *type = &table->c->types.items[c_type];
    for (size_t i = 0; type->kind == C_PTR && i < table->types.len; i++) {
        const type_t *one = &table->types.items[i];
        if (one->kind == TYPE_KIND_C_PTR && one->c_type == c_type) {
            return (type_id_t)i;
        }
    }
    if (type->kind == C_RECORD && table->c_shapes != nullptr &&
        table->c_shapes[type->of] != UINT32_MAX) {
        return type_find_shape(table, table->c_shapes[type->of]);
    }
    return type->kind == C_VOID ? TYPE_UNIT : type->kind == C_NUM ? type->num : TYPE_NONE;
}

type_id_t type_wider_int(const type_table_t *table, type_id_t a, type_id_t b) {
    const type_t *x = type_get(table, a);
    const type_t *y = type_get(table, b);
    if (x->bits != y->bits) {
        return x->bits > y->bits ? a : b;
    }
    return x->is_signed ? b : a;
}

type_id_t type_c_target(type_table_t *table, type_id_t id) {
    return type_is_c_ptr(table, id)
               ? type_of_c(table, table->c->types.items[type_get(table, id)->c_type].of)
               : TYPE_NONE;
}

bool type_is_c_const(const type_table_t *table, type_id_t id) {
    return type_is_c_ptr(table, id) && c_is_const(table->c, type_get(table, id)->c_type);
}

bool type_c_ptrs_meet(const type_table_t *table, type_id_t a, type_id_t b) {
    if (!type_is_c_ptr(table, a) || !type_is_c_ptr(table, b)) {
        return false;
    }
    uint32_t to_a = table->c->types.items[type_get(table, a)->c_type].of;
    uint32_t to_b = table->c->types.items[type_get(table, b)->c_type].of;
    return to_a == to_b || table->c->types.items[to_a].kind == C_VOID ||
           table->c->types.items[to_b].kind == C_VOID;
}

bool type_c_ptr_fits(const type_table_t *table, type_id_t from, type_id_t to) {
    return type_c_ptrs_meet(table, from, to) &&
           (type_is_c_const(table, to) || !type_is_c_const(table, from));
}
