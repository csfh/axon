/*
 * cheader/pass.c - How C passes a struct or union by value: in registers or in memory.
 *
 * These are the rules of the System V ABI for x86-64, which Linux uses. One of more than 16 bytes
 * goes in memory. Each 8 bytes of a smaller one go in a register of their own: one for floats if
 * there is nothing else in them, and one for integers otherwise.
 */

#include "cheader/pass.h"

/* What is in a struct, by where it is. */
typedef struct parts_t {
    const clang_t *cx;
    long long start;    /* of the struct at hand, in bytes */
    bool has_int[2];
    bool has_double[2];
    bool has_float[4];  /* for each 4 bytes */
    bool is_unknown;    /* there is something for which the rules are others */
} parts_t;

static void add_type(parts_t *p, cx_type_t type, long long at);

static int add_field(cx_cursor_t cursor, void *data) {
    parts_t *p = data;
    long long bits = p->cx->Cursor_getOffsetOfField(cursor);
    if (bits < 0 || p->cx->Cursor_isBitField(cursor) != 0) {
        p->is_unknown = true;
        return 0;
    }
    add_type(p, p->cx->getCursorType(cursor), p->start + bits / 8);
    return CXV_CONTINUE;
}

/* Adds what is in a value of `type` that starts at byte `at`, of 16 at most. */
static void add_type(parts_t *p, cx_type_t type, long long at) {
    cx_type_t canon = p->cx->getCanonicalType(type);
    long long size = p->cx->Type_getSizeOf(canon);
    if (size <= 0 || at < 0 || at + size > 16) {
        p->is_unknown = p->is_unknown || size != 0; /* a `char text[]` at the end has none */
        return;
    }
    switch (canon.kind) {
    case CXT_RECORD: {
        long long start = p->start;
        p->start = at;
        (void)p->cx->Type_visitFields(canon, add_field, p);
        p->start = start;
        return;
    }
    case CXT_ARRAY: {
        cx_type_t elem = p->cx->getArrayElementType(canon);
        long long step = p->cx->Type_getSizeOf(elem);
        for (long long i = 0; step > 0 && i < size / step; i++) {
            add_type(p, elem, at + i * step);
        }
        return;
    }
    case CXT_FLOAT:
        p->has_float[at / 4] = true;
        return;
    case CXT_DOUBLE:
        p->has_double[at / 8] = true;
        return;
    case CXT_POINTER:
    case CXT_ENUM:
    case CXT_NULLPTR:
        p->has_int[at / 8] = true;
        return;
    default:
        break;
    }
    if (canon.kind >= CXT_BOOL && canon.kind <= CXT_LONGLONG && size <= 8) {
        p->has_int[at / 8] = true;
    } else {
        p->is_unknown = true;
    }
}

void c_read_passing(const clang_t *cx, cx_type_t type, c_record_t *record) {
#ifdef __x86_64__
    record->nparts = 0;
    if (record->size > 16) {
        return;
    }
    parts_t p = {.cx = cx};
    add_type(&p, type, 0);
    if (p.is_unknown) {
        record->why_not_passed = "of what is in it";
        return;
    }
    record->nparts = (uint8_t)((record->size + 7) / 8);
    for (uint32_t i = 0; i < record->nparts; i++) {
        bool first = p.has_float[2 * i];
        bool second = p.has_float[2 * i + 1];
        record->parts[i] = p.has_int[i]                                ? C_PART_INT
                           : p.has_double[i] || (second && !first)     ? C_PART_DOUBLE
                           : second                                    ? C_PART_FLOATS
                                                                       : C_PART_FLOAT;
    }
#else
    (void)cx;
    (void)type;
    record->why_not_passed = "that works only on x86-64 so far";
#endif
}
