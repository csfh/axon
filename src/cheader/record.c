/*
 * cheader/record.c - Where the parts of a struct or union are.
 */

#include "cheader/cheader.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "types/types.h"

void c_layout_of(const c_table_t *table, c_type_id_t type, uint32_t *size, uint32_t *align) {
    static const uint8_t SIZES[] = {
        [TYPE_BOOL] = 1, [TYPE_I8] = 1,   [TYPE_I16] = 2,  [TYPE_I32] = 4, [TYPE_I64] = 8,
        [TYPE_UI8] = 1,  [TYPE_UI16] = 2, [TYPE_UI32] = 4, [TYPE_UI64] = 8, [TYPE_F32] = 4,
        [TYPE_F64] = 8,
    };
    *size = 0;
    *align = 0;
    if (type == C_TYPE_NONE) {
        return;
    }
    const c_type_t *t = &table->types.items[type];
    if (t->kind == C_NUM) {
        *size = SIZES[t->num];
        *align = *size;
    } else if (t->kind == C_PTR) {
        *size = sizeof(void *);
        *align = alignof(void *);
    } else if (t->kind == C_RECORD) {
        *size = table->records.items[t->of].size;
        *align = table->records.items[t->of].align;
    } else {
        *size = t->size;
        *align = t->align;
    }
}

static bool find_field(const c_table_t *table, uint32_t record, str_t name, c_path_t *out) {
    const c_record_t *in = &table->records.items[record];
    if (out->len == C_MAX_PATH) {
        return false;
    }
    uint32_t depth = out->len++;
    uint32_t offset = out->offset;
    uint32_t align = out->align;
    bool in_union = out->in_union;
    for (uint32_t i = 0; i < in->nfields; i++) {
        const c_field_t *field = &in->fields[i];
        out->steps[depth] = i;
        out->offset = offset + field->offset;
        out->align = align == 0 || in->align < align ? in->align : align;
        out->in_union = in_union || in->is_union;
        if (field->name.len > 0 && str_eq(field->name, name)) {
            out->field = field;
            return true;
        }
        const c_type_t *type = field->name.len == 0 && field->use.type != C_TYPE_NONE
                                   ? &table->types.items[field->use.type]
                                   : nullptr;
        if (type != nullptr && type->kind == C_RECORD && find_field(table, type->of, name, out)) {
            return true;
        }
    }
    /* The steps to here stay. */
    out->len = depth;
    out->offset = offset;
    out->align = align;
    out->in_union = in_union;
    return false;
}

/* What `format` says, in `arena`. */
[[gnu::format(printf, 2, 3)]]
static const char *say(arena_t *arena, const char *format, ...) {
    char text[512];
    va_list args;
    va_start(args, format);
    (void)vsnprintf(text, sizeof text, format, args);
    va_end(args);
    const char *copy = arena_strndup(arena, text, strlen(text));
    return copy != nullptr ? copy : "out of memory";
}

const char *c_find_field(arena_t *arena, const c_table_t *table, uint32_t record, str_t name,
                         bool sets, c_path_t *out) {
    const c_record_t *in = &table->records.items[record];
    const char *word = in->is_union ? "union" : "struct";
    *out = (c_path_t){0};
    if (!in->is_read) {
        return say(arena, "the C header does not say what is in '%.*s'", STR_ARG(in->name));
    }
    if (!find_field(table, record, name, out)) {
        return say(arena, "the C %s '%.*s' has no field '%.*s'", word, STR_ARG(in->name),
                   STR_ARG(name));
    }
    const c_field_t *field = out->field;
    if (field->why_not != nullptr) {
        return say(arena, "Axon cannot use the field '%.*s' of the C %s '%.*s': %s", STR_ARG(name),
                   word, STR_ARG(in->name), field->why_not);
    }
    const c_type_t *type = &table->types.items[field->use.type];
    const c_record_t *part = type->kind == C_RECORD ? &table->records.items[type->of] : nullptr;
    if (part != nullptr && part->why_not != nullptr) {
        return say(arena, "Axon cannot use the field '%.*s' of the C %s '%.*s': '%.*s' cannot be a "
                          "value, because %s",
                   STR_ARG(name), word, STR_ARG(in->name), STR_ARG(part->name), part->why_not);
    }
    if (sets && out->in_union) {
        return say(arena, "Axon cannot write to a C union yet, and '%.*s' is in one",
                   STR_ARG(name));
    }
    if (sets && out->len > 1) {
        return say(arena, "Axon cannot write to '%.*s' yet: it is in a part of the C struct '%.*s' "
                          "that has no name",
                   STR_ARG(name), STR_ARG(in->name));
    }
    return nullptr;
}

bool c_has_pointer(const c_table_t *table, c_type_id_t type) {
    const c_type_t *t = &table->types.items[type];
    if (t->kind == C_OTHER) {
        /* An array of pointers has a star in its name. */
        return strchr(t->name, '*') != nullptr;
    }
    bool found = t->kind == C_PTR;
    for (uint32_t i = 0; t->kind == C_RECORD && i < table->records.items[t->of].nfields; i++) {
        found = found || c_has_pointer(table, table->records.items[t->of].fields[i].use.type);
    }
    return found;
}
