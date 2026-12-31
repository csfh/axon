/*
 * cheader/read.c - Reads a C header with libclang (see cheader.h).
 *
 * clang reads a small C file that includes the header. After that come declarations for each name
 * that the program uses, for the case that it is a macro: only clang can work out its value. The
 * C names that a used name may stand for are known before the header is read, except for how the
 * library writes its prefix, so each is guarded by an `#ifdef`.
 */

#include "cheader/internal.h"
#include "cheader/pass.h"

#include <ctype.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cheader/clang.h"
#include "types/types.h"

/* What a C name is. A name may be a macro, a struct, and something else at once. */
typedef struct entry_t {
    str_t name;
    cx_cursor_t decl;   /* a function, a constant of an enum, or a variable */
    cx_cursor_t type;   /* a typedef or a struct */
    cx_cursor_t value;  /* the variable with the value of the macro, or none */
    cx_cursor_t text;   /* the same for a text */
    cx_cursor_t number; /* the same as a number, for a pointer */
    bool has_decl;
    bool has_type;
    bool is_macro;
    bool takes_args; /* a macro with parameters */
} entry_t;

typedef array_t(const char *) names_t;

/* What a used name may stand for. */
typedef struct found_t {
    entry_t *exact; /* the name itself */
    entry_t *first; /* a name that has the prefix as well */
    entry_t *second;
} found_t;

typedef struct reader_t {
    c_table_t *table;
    const clang_t *cx;
    uint32_t header;
    const char *module; /* the last part of the path */
    const map_t *used;
    map_t entries;  /* C name -> entry_t */
    map_t found;    /* used name -> found_t */
    names_t macros; /* what the declarations after the header are for, by number */
    bool no_header; /* there is none of this name */
} reader_t;

static void set_oom(reader_t *r) {
    r->table->oom = true;
}

/* A copy of `s`, which is given back to clang. */
static str_t take(reader_t *r, cx_string_t s) {
    const char *text = r->cx->getCString(s);
    size_t len = text == nullptr ? 0 : strlen(text);
    char *copy = arena_strndup(r->table->arena, text == nullptr ? "" : text, len);
    r->cx->disposeString(s);
    if (copy == nullptr) {
        set_oom(r);
        return STR("");
    }
    return (str_t){.ptr = copy, .len = len};
}

/* ---- Names ---- */

/*
 * What a program may write for `name`: the name without that of the module in front, if a `_`
 * comes after that or a new word begins, as in `glfwInit`. Returns `name` itself if there is no
 * such, or if a digit would be the first.
 */
static str_t short_name(str_t name, const char *module) {
    size_t whole = strlen(module);
    size_t digits = whole;
    while (digits > 0 && isdigit((unsigned char)module[digits - 1])) {
        digits--;
    }
    size_t lens[2] = {whole, digits};
    for (int i = 0; i < 2; i++) {
        size_t n = lens[i];
        if (n == 0 || name.len <= n || (i == 1 && n == whole)) {
            continue;
        }
        bool same = true;
        for (size_t c = 0; c < n && same; c++) {
            same = tolower((unsigned char)name.ptr[c]) == tolower((unsigned char)module[c]);
        }
        if (!same) {
            continue;
        }
        size_t at = n;
        while (at < name.len && name.ptr[at] == '_') {
            at++;
        }
        bool word = at > n || (islower((unsigned char)name.ptr[n - 1]) &&
                               isupper((unsigned char)name.ptr[n]));
        if (word && at < name.len && !isdigit((unsigned char)name.ptr[at])) {
            return (str_t){.ptr = name.ptr + at, .len = name.len - at};
        }
    }
    return name;
}

/* Adds `name` to `macros` if it is not there yet. */
static void add_macro(reader_t *r, size_t from, const char *name) {
    for (size_t i = from; i < r->macros.len; i++) {
        if (strcmp(r->macros.items[i], name) == 0) {
            return;
        }
    }
    if (!array_push(r->table->arena, &r->macros, name)) {
        set_oom(r);
    }
}

static const char *with_case(c_table_t *table, const char *s, size_t len, int (*change)(int)) {
    char *copy = c_fmt(table, "%.*s", (int)len, s);
    for (char *c = copy; change != nullptr && *c != '\0'; c++) {
        *c = (char)change((unsigned char)*c);
    }
    return copy;
}

/* The macros that the used name `name` may stand for. */
static void add_macros(reader_t *r, str_t name) {
    size_t from = r->macros.len;
    add_macro(r, from, c_fmt(r->table, "%.*s", STR_ARG(name)));
    size_t whole = strlen(r->module);
    size_t digits = whole;
    while (digits > 0 && isdigit((unsigned char)r->module[digits - 1])) {
        digits--;
    }
    size_t lens[2] = {whole, digits};
    int (*const cases[])(int) = {nullptr, toupper, tolower};
    for (int i = 0; i < 2; i++) {
        for (size_t c = 0; c < sizeof cases / sizeof cases[0] && lens[i] > 0; c++) {
            const char *prefix = with_case(r->table, r->module, lens[i], cases[c]);
            add_macro(r, from, c_fmt(r->table, "%s_%.*s", prefix, STR_ARG(name)));
            if (islower((unsigned char)prefix[lens[i] - 1]) &&
                isupper((unsigned char)name.ptr[0])) {
                add_macro(r, from, c_fmt(r->table, "%s%.*s", prefix, STR_ARG(name)));
            }
        }
    }
}

/* ---- Types ---- */

static c_type_id_t type_of(reader_t *r, cx_type_t type);

/* The id of `type`, which is one for all that have the same `key`. */
static c_type_id_t intern(c_table_t *table, const char *key, c_type_t type) {
    void *known = map_get(&table->type_ids, str_from_cstr(key));
    if (known != nullptr) {
        return (c_type_id_t)(uintptr_t)known - 1;
    }
    if (!array_push(table->arena, &table->types, type) ||
        !map_put(&table->type_ids, str_from_cstr(key), (void *)(uintptr_t)table->types.len)) {
        table->oom = true;
        return C_TYPE_NONE;
    }
    return (c_type_id_t)(table->types.len - 1);
}

bool c_is_const(const c_table_t *table, c_type_id_t type) {
    return type != C_TYPE_NONE && table->types.items[type].is_const;
}

const c_fn_type_t *c_fn_behind(const c_table_t *table, c_type_id_t type) {
    const c_type_t *ptr = &table->types.items[type];
    const c_type_t *target = ptr->kind == C_PTR ? &table->types.items[ptr->of] : ptr;
    return target->kind == C_FN ? &table->fn_types.items[target->of] : nullptr;
}

static c_type_id_t pointer_to(c_table_t *table, c_type_id_t of, bool is_const) {
    if (of == C_TYPE_NONE) {
        return C_TYPE_NONE;
    }
    const char *name = table->types.items[of].name;
    size_t len = strlen(name);
    bool stars = len > 0 && name[len - 1] == '*';
    const char *shown = stars ? (is_const ? "%sconst *" : "%s*") : is_const ? "const %s *" : "%s *";
    c_type_t type = {
        .kind = C_PTR, .is_const = is_const, .of = of, .name = c_fmt(table, shown, name)};
    return intern(table, c_fmt(table, is_const ? "*c%" PRIu32 : "*%" PRIu32, of), type);
}

/* The TYPE_* that is the same as the C type `type`, or TYPE_NONE. */
static type_id_t number_type(const reader_t *r, cx_type_t type) {
    bool is_signed = false;
    switch (type.kind) {
    case CXT_BOOL:
        return TYPE_BOOL;
    case CXT_FLOAT:
        return TYPE_F32;
    case CXT_DOUBLE:
        return TYPE_F64;
    case CXT_CHAR_S:
    case CXT_SCHAR:
    case CXT_SHORT:
    case CXT_INT:
    case CXT_LONG:
    case CXT_LONGLONG:
        is_signed = true;
        break;
    case CXT_WCHAR:
        is_signed = (wchar_t)-1 < 0;
        break;
    case CXT_CHAR_U:
    case CXT_UCHAR:
    case CXT_CHAR16:
    case CXT_CHAR32:
    case CXT_USHORT:
    case CXT_UINT:
    case CXT_ULONG:
    case CXT_ULONGLONG:
        break;
    default:
        return TYPE_NONE;
    }
    switch (r->cx->Type_getSizeOf(type)) {
    case 1:
        return is_signed ? TYPE_I8 : TYPE_UI8;
    case 2:
        return is_signed ? TYPE_I16 : TYPE_UI16;
    case 4:
        return is_signed ? TYPE_I32 : TYPE_UI32;
    case 8:
        return is_signed ? TYPE_I64 : TYPE_UI64;
    default:
        return TYPE_NONE;
    }
}

static const char *NUMBER_NAMES[] = {
    [TYPE_BOOL] = "bool",  [TYPE_I8] = "i8",     [TYPE_I16] = "i16",
    [TYPE_I32] = "i32",    [TYPE_I64] = "i64",   [TYPE_UI8] = "ui8",
    [TYPE_UI16] = "ui16",  [TYPE_UI32] = "ui32", [TYPE_UI64] = "ui64",
    [TYPE_F32] = "f32",    [TYPE_F64] = "f64",
};

/* The length of `:12:5)` at the start of `text`, or 0. */
static size_t place_end(const char *text) {
    size_t at = 0;
    for (int i = 0; i < 2; i++) {
        size_t digits = strspn(text + at + (text[at] == ':'), "0123456789");
        if (text[at] != ':' || digits == 0) {
            return 0;
        }
        at += 1 + digits;
    }
    return text[at] == ')' ? at + 1 : 0;
}

/*
 * The name of a type for messages. That of one without a name has the file and the line in it,
 * `(anonymous at /usr/include/a.h:12:5)`, which differ from one computer to the next.
 */
static const char *shown_name(reader_t *r, const char *name) {
    static const char MARK[] = " at ";
    char *copy = arena_alloc(r->table->arena, strlen(name) + 1);
    if (copy == nullptr) {
        set_oom(r);
        return name;
    }
    size_t len = 0;
    for (const char *c = name; *c != '\0';) {
        if (strncmp(c, MARK, sizeof MARK - 1) == 0) {
            const char *end = c;
            while (*end != '\0' && place_end(end) == 0) {
                end++;
            }
            if (*end != '\0') {
                copy[len++] = ')';
                c = end + place_end(end);
                continue;
            }
        }
        copy[len++] = *c++;
    }
    copy[len] = '\0';
    return copy;
}

/* What Axon has no type for. */
static c_type_id_t other_type(reader_t *r, cx_type_t type) {
    long long size = r->cx->Type_getSizeOf(type);
    long long align = r->cx->Type_getAlignOf(type);
    str_t name = take(r, r->cx->getTypeSpelling(type));
    c_type_t other = {
        .kind = C_OTHER,
        .size = size > 0 && size < UINT32_MAX ? (uint32_t)size : 0,
        .align = align > 0 && align < UINT32_MAX ? (uint32_t)align : 0,
        .name = shown_name(r, name.ptr),
    };
    return intern(r->table, c_fmt(r->table, "?%s", name.ptr), other);
}

/* The record that the canonical type `type` is. */
static c_type_id_t record_type(reader_t *r, cx_type_t type) {
    c_table_t *table = r->table;
    str_t name = take(r, r->cx->getTypeSpelling(type));
    static const char *const WORDS[] = {"const ", "volatile ", "struct ", "union "};
    for (size_t i = 0; i < sizeof WORDS / sizeof WORDS[0]; i++) {
        size_t n = strlen(WORDS[i]);
        if (name.len > n && memcmp(name.ptr, WORDS[i], n) == 0) {
            name = str_slice(name, n, name.len);
        }
    }
    uint32_t index = (uint32_t)(uintptr_t)map_get(&table->record_ids, name);
    if (index == 0) {
        c_record_t record = {.name = str_from_cstr(shown_name(r, name.ptr))};
        if (!array_push(table->arena, &table->records, record) ||
            !map_put(&table->record_ids, name, (void *)(uintptr_t)table->records.len)) {
            set_oom(r);
            return C_TYPE_NONE;
        }
        index = (uint32_t)table->records.len;
    }
    index--;
    long long size = r->cx->Type_getSizeOf(type);
    c_record_t *record = &table->records.items[index];
    if (!record->is_defined && size >= 0 && size < UINT32_MAX) {
        record->is_defined = true;
        record->size = (uint32_t)size;
        record->align = (uint32_t)r->cx->Type_getAlignOf(type);
        record->is_union = r->cx->getTypeDeclaration(type).kind == CX_UNION;
    }
    c_type_t made = {.kind = C_RECORD, .of = index, .name = record->name.ptr};
    record->type = intern(table, c_fmt(table, "s%" PRIu32, index), made);
    return record->type;
}

static void read_fields(reader_t *r, cx_type_t type);
static c_type_id_t type_of(reader_t *r, cx_type_t type);

/* The type of a function that the canonical type `type` is. */
static c_type_id_t fn_type(reader_t *r, cx_type_t type) {
    c_table_t *table = r->table;
    str_t name = take(r, r->cx->getTypeSpelling(type));
    const char *key = c_fmt(table, "f%s", name.ptr);
    void *known = map_get(&table->type_ids, str_from_cstr(key));
    if (known != nullptr) {
        return (c_type_id_t)(uintptr_t)known - 1;
    }
    /* First, as a struct that it gets can have a pointer to such a function. */
    uint32_t index = (uint32_t)table->fn_types.len;
    c_fn_type_t fn = {0};
    if (!array_push(table->arena, &table->fn_types, fn)) {
        set_oom(r);
        return C_TYPE_NONE;
    }
    c_type_id_t id =
        intern(table, key, (c_type_t){.kind = C_FN, .of = index, .name = shown_name(r, name.ptr)});
    int nparams = r->cx->getNumArgTypes(type);
    fn.nparams = nparams < 0 ? 0 : (uint32_t)nparams;
    fn.params = arena_alloc_zeroed(table->arena, (fn.nparams + 1) * sizeof *fn.params);
    if (fn.params == nullptr) {
        set_oom(r);
        return C_TYPE_NONE;
    }
    if (type.kind == CXT_FN_NO_PROTO) {
        fn.why_not = "the C header does not say what it takes";
    } else if (r->cx->isFunctionTypeVariadic(type) != 0) {
        fn.why_not = "it takes any number of arguments";
    }
#ifndef __x86_64__
    fn.why_not = "that works only on x86-64 so far";
#endif
    for (uint32_t i = 0; i <= fn.nparams && !table->oom; i++) {
        bool is_ret = i == fn.nparams;
        cx_type_t part = is_ret ? r->cx->getResultType(type) : r->cx->getArgType(type, i);
        c_use_t *use = is_ret ? &fn.ret : &fn.params[i];
        use->type = type_of(r, part);
        read_fields(r, part);
        const c_type_t *t = use->type != C_TYPE_NONE ? &table->types.items[use->type] : nullptr;
        bool fits = t != nullptr &&
                    (t->kind == C_NUM || t->kind == C_PTR || (is_ret && t->kind == C_VOID));
        if (!fits && fn.why_not == nullptr && t != nullptr) {
            fn.why_not = c_fmt(table, "it %s '%s'%s", is_ret ? "returns" : "gets", t->name,
                               t->kind == C_RECORD ? " without a pointer" : "");
        }
    }
    table->fn_types.items[index] = fn;
    return id;
}

static c_type_id_t type_of(reader_t *r, cx_type_t type) {
    c_table_t *table = r->table;
    cx_type_t canon = r->cx->getCanonicalType(type);
    type_id_t num = number_type(r, canon);
    if (num != TYPE_NONE) {
        /* `char *` is not the same as `int8_t *`, and messages about text should say `char`. */
        bool is_char = canon.kind == CXT_CHAR_S || canon.kind == CXT_CHAR_U;
        const char *name = is_char ? "char" : NUMBER_NAMES[num];
        return intern(table, name, (c_type_t){.kind = C_NUM, .num = (uint8_t)num, .name = name});
    }
    switch (canon.kind) {
    case CXT_VOID:
        return intern(table, "void", (c_type_t){.kind = C_VOID, .name = "void"});
    case CXT_ENUM:
        return type_of(r, r->cx->getEnumDeclIntegerType(r->cx->getTypeDeclaration(canon)));
    case CXT_NULLPTR:
        return pointer_to(table, intern(table, "void", (c_type_t){.kind = C_VOID, .name = "void"}),
                          false);
    case CXT_POINTER: {
        cx_type_t to = r->cx->getPointeeType(canon);
        return pointer_to(table, type_of(r, to), r->cx->isConstQualifiedType(to) != 0);
    }
    case CXT_FN_PROTO:
    case CXT_FN_NO_PROTO:
        return fn_type(r, canon);
    case CXT_RECORD:
        return record_type(r, canon);
    default:
        return other_type(r, canon);
    }
}

/*
 * The type of a parameter, a result or a field. `unsigned char` is a text only if it is written
 * so: behind another name, such as Uint8, it means bytes.
 */
static c_use_t use_of(reader_t *r, cx_type_t type) {
    cx_type_t canon = r->cx->getCanonicalType(type);
    c_use_t use = {.type = type_of(r, type)};
    if (canon.kind != CXT_POINTER || !c_is_const(r->table, use.type)) {
        return use;
    }
    cx_type_t to = r->cx->getPointeeType(canon);
    use.is_text = to.kind == CXT_CHAR_S || to.kind == CXT_CHAR_U;
    if (to.kind == CXT_UCHAR) {
        cx_type_t written = r->cx->getPointeeType(type);
        use.is_text = written.kind == CXT_UCHAR;
    }
    return use;
}

/* ---- Structs ---- */

typedef struct fields_t {
    reader_t *r;
    array_t(c_field_t) items;
    array_t(cx_type_t) types;
    bool has_bits;
} fields_t;

static int add_field(cx_cursor_t cursor, void *data) {
    fields_t *f = data;
    reader_t *r = f->r;
    long long offset = r->cx->Cursor_getOffsetOfField(cursor);
    c_field_t field = {
        .name = take(r, r->cx->getCursorSpelling(cursor)),
        .use = use_of(r, r->cx->getCursorType(cursor)),
        .offset = offset < 0 ? 0 : (uint32_t)(offset / 8),
    };
    /* clang names those without a name by where they are. */
    if (memchr(field.name.ptr, '(', field.name.len) != nullptr) {
        field.name = STR("");
    }
    if (r->cx->Cursor_isBitField(cursor) != 0) {
        f->has_bits = true;
        field.why_not = "it has only some bits of a number";
    } else if (field.use.type != C_TYPE_NONE &&
               r->table->types.items[field.use.type].kind == C_OTHER) {
        field.why_not = c_fmt(r->table, "it has the C type '%s'",
                              r->table->types.items[field.use.type].name);
    }
    if (!array_push(r->table->arena, &f->items, field) ||
        !array_push(r->table->arena, &f->types, r->cx->getCursorType(cursor))) {
        set_oom(r);
    }
    return CXV_CONTINUE;
}

static uint32_t round_up(uint32_t n, uint32_t align) {
    return align < 2 ? n : (n + align - 1) / align * align;
}

/*
 * Axon lays out a shape as C does a struct: each field at the next offset that fits it. Says why
 * the struct is not laid out so, or NULL.
 */
static const char *check_layout(const c_table_t *table, const c_record_t *record) {
    static const char *const UNUSUAL = "its layout is unusual";
    uint32_t at = 0;
    uint32_t most = 1;
    for (uint32_t i = 0; i < record->nfields; i++) {
        const c_field_t *field = &record->fields[i];
        uint32_t size = 0;
        uint32_t align = 0;
        c_layout_of(table, field->use.type, &size, &align);
        if (size == 0 || align == 0 || align > 8) {
            return UNUSUAL;
        }
        at = record->is_union ? 0 : round_up(at, align);
        if (field->offset != at) {
            return UNUSUAL;
        }
        at += size;
        most = align > most ? align : most;
        const c_type_t *t = &table->types.items[field->use.type];
        if (t->kind == C_RECORD && table->records.items[t->of].why_not != nullptr) {
            return table->records.items[t->of].why_not;
        }
    }
    bool same = record->align == most &&
                (record->is_union || round_up(at, most) == record->size);
    return same && record->size > 0 ? nullptr : UNUSUAL;
}

/* Reads the fields of `type` if it is a struct, or a pointer to one, and of those in it. */
static void read_fields(reader_t *r, cx_type_t type) {
    c_table_t *table = r->table;
    cx_type_t canon = r->cx->getCanonicalType(type);
    while (canon.kind == CXT_POINTER) {
        canon = r->cx->getCanonicalType(r->cx->getPointeeType(canon));
    }
    if (canon.kind != CXT_RECORD) {
        return;
    }
    c_type_id_t id = record_type(r, canon);
    if (id == C_TYPE_NONE) {
        return;
    }
    uint32_t index = table->types.items[id].of;
    if (!table->records.items[index].is_defined || table->records.items[index].is_read) {
        return;
    }
    table->records.items[index].is_read = true;
    fields_t fields = {.r = r};
    (void)r->cx->Type_visitFields(canon, add_field, &fields);
    if (table->oom) {
        return;
    }
    table->records.items[index].fields = fields.items.items;
    table->records.items[index].nfields = (uint32_t)fields.items.len;
    for (size_t i = 0; i < fields.types.len; i++) {
        if (r->cx->getCanonicalType(fields.types.items[i]).kind == CXT_RECORD) {
            read_fields(r, fields.types.items[i]);
        }
    }
    c_record_t *record = &table->records.items[index];
    c_read_passing(r->cx, canon, record);
    record->why_not = fields.has_bits ? "some of its fields are only bits of a number"
                                      : check_layout(table, record);
    /* What is behind a pointer matters only if the program goes there. */
    for (size_t i = 0; i < fields.types.len; i++) {
        if (r->cx->getCanonicalType(fields.types.items[i]).kind == CXT_POINTER &&
            map_has(&table->fields, fields.items.items[i].name)) {
            read_fields(r, fields.types.items[i]);
        }
    }
}

/* ---- What the header declares ---- */

static entry_t *entry_of(reader_t *r, str_t name) {
    entry_t *entry = map_get(&r->entries, name);
    if (entry != nullptr) {
        return entry;
    }
    entry = arena_new(r->table->arena, entry_t);
    if (entry == nullptr || !map_put(&r->entries, name, entry)) {
        set_oom(r);
        return nullptr;
    }
    entry->name = name;
    str_t brief = short_name(name, r->module);
    bool same = brief.len == name.len;
    for (int i = 0; i < 2; i++) {
        str_t used = i == 0 ? name : brief;
        if ((i == 1 && same) || !map_has(r->used, used)) {
            continue;
        }
        found_t *found = map_get(&r->found, used);
        if (found == nullptr) {
            found = arena_new(r->table->arena, found_t);
            if (found == nullptr || !map_put(&r->found, used, found)) {
                set_oom(r);
                return nullptr;
            }
        }
        entry_t **place = i == 0                   ? &found->exact
                          : found->first == nullptr ? &found->first
                                                    : &found->second;
        *place = *place == nullptr ? entry : *place;
    }
    return entry;
}

/* The number at the end of the name of one of our own declarations, as in `axon_a_12`. */
static int own_number(str_t name, char *what) {
    if (name.len < 8 || memcmp(name.ptr, "axon_", 5) != 0 || name.ptr[6] != '_' ||
        !isdigit((unsigned char)name.ptr[7])) {
        return -1;
    }
    *what = name.ptr[5];
    return atoi(name.ptr + 7);
}

static int see_declaration(cx_cursor_t cursor, cx_cursor_t parent, void *data) {
    (void)parent;
    reader_t *r = data;
    switch (cursor.kind) {
    case CX_FUNCTION:
    case CX_VAR:
    case CX_ENUM_CONSTANT:
    case CX_TYPEDEF:
    case CX_STRUCT:
    case CX_UNION:
        break;
    case CX_ENUM:
        return CXV_RECURSE;
    case CX_MACRO:
        if (r->cx->Cursor_isMacroBuiltin(cursor) != 0) {
            return CXV_CONTINUE;
        }
        break;
    default:
        return CXV_CONTINUE;
    }
    str_t name = take(r, r->cx->getCursorSpelling(cursor));
    if (r->table->oom) {
        return 0;
    }
    if (name.len == 0) {
        return CXV_CONTINUE;
    }
    char what = 0;
    int number = cursor.kind == CX_VAR ? own_number(name, &what) : -1;
    if (number >= 0 && what == 'h') {
        r->no_header = true;
        return CXV_CONTINUE;
    }
    if (number >= 0 && (size_t)number < r->macros.len) {
        entry_t *entry = map_get(&r->entries, str_from_cstr(r->macros.items[number]));
        if (entry != nullptr) {
            *(what == 'a' ? &entry->value : what == 't' ? &entry->text : &entry->number) = cursor;
        }
        return CXV_CONTINUE;
    }
    entry_t *entry = entry_of(r, name);
    if (entry == nullptr) {
        return 0;
    }
    if (cursor.kind == CX_MACRO) {
        entry->is_macro = true;
        entry->takes_args = r->cx->Cursor_isMacroFunctionLike(cursor) != 0;
    } else if (cursor.kind == CX_TYPEDEF || cursor.kind == CX_STRUCT || cursor.kind == CX_UNION) {
        entry->type = cursor;
        entry->has_type = true;
    } else {
        entry->decl = cursor;
        entry->has_decl = true;
    }
    return CXV_CONTINUE;
}

/* ---- What the used names are ---- */

static c_name_t bad_name(const char *why) {
    return (c_name_t){.kind = C_NAME_BAD, .why_not = why};
}

static c_name_t add_const(reader_t *r, c_const_t value) {
    if (!array_push(r->table->arena, &r->table->consts, value)) {
        set_oom(r);
    }
    return (c_name_t){.kind = C_NAME_CONST, .index = (uint32_t)r->table->consts.len - 1};
}

/*
 * Whether Axon can pass or get a value of the type `use`, whose fields are read; else `*why` says
 * why not. `verb` is what it would do with it.
 */
static bool can_pass(reader_t *r, c_use_t use, const char *verb, const char **why) {
    if (use.type == C_TYPE_NONE) {
        *why = "out of memory";
        return false;
    }
    const c_type_t *type = &r->table->types.items[use.type];
    if (type->kind == C_RECORD) {
        const c_record_t *record = &r->table->records.items[type->of];
        if (!record->is_read) {
            *why = c_fmt(r->table, "'%s', and the C header does not say what is in it", type->name);
        } else if (record->why_not != nullptr) {
            *why = c_fmt(r->table, "'%s', which cannot be a value, because %s", type->name,
                         record->why_not);
        } else if (record->why_not_passed != nullptr) {
            *why = c_fmt(r->table, "'%s', which Axon cannot %s without a pointer, because %s",
                         type->name, verb, record->why_not_passed);
        } else {
            return true;
        }
    } else if (type->kind == C_OTHER || type->kind == C_FN) {
        *why = c_fmt(r->table, "the C type '%s', which Axon cannot %s yet", type->name, verb);
    }
    return type->kind == C_NUM || type->kind == C_PTR;
}

static c_name_t read_function(reader_t *r, const entry_t *entry) {
    c_table_t *table = r->table;
    const clang_t *cx = r->cx;
    cx_type_t type = cx->getCanonicalType(cx->getCursorType(entry->decl));
    if (cx->Cursor_getStorageClass(entry->decl) == CXS_STATIC) {
        return bad_name(c_fmt(table, "'%.*s' is only in the header, not in the library, so Axon "
                                     "cannot call it", STR_ARG(entry->name)));
    }
    if (cx->isFunctionTypeVariadic(type) != 0 && type.kind == CXT_FN_PROTO) {
        return bad_name(c_fmt(table, "'%.*s' takes any number of arguments, which Axon cannot "
                                     "pass yet", STR_ARG(entry->name)));
    }
    str_t symbol = take(r, cx->Cursor_getMangling(entry->decl));
    if (symbol.len > 0 && symbol.ptr[0] == '\1') {
        symbol = str_slice(symbol, 1, symbol.len);
    }
    c_fn_t fn = {
        .symbol = symbol.len > 0 ? symbol.ptr : c_fmt(table, "%.*s", STR_ARG(entry->name)),
        .header = r->header,
    };
    cx_type_t written = cx->getCursorType(entry->decl);
    int nparams = cx->getNumArgTypes(type);
    fn.nparams = nparams < 0 ? 0 : (uint32_t)nparams;
    fn.params = arena_alloc_zeroed(table->arena, (fn.nparams + 1) * sizeof *fn.params);
    if (fn.params == nullptr) {
        set_oom(r);
        return bad_name("");
    }
    const char *why = nullptr;
    cx_type_t result = cx->getResultType(written);
    fn.ret = use_of(r, result);
    read_fields(r, result);
    if (cx->getCanonicalType(result).kind != CXT_VOID && !can_pass(r, fn.ret, "take", &why)) {
        return bad_name(c_fmt(table, "'%.*s' returns %s", STR_ARG(entry->name), why));
    }
    for (uint32_t i = 0; i < fn.nparams; i++) {
        cx_type_t param = cx->getArgType(written, i);
        fn.params[i] = use_of(r, param);
        read_fields(r, param);
        if (!can_pass(r, fn.params[i], "pass", &why)) {
            return bad_name(c_fmt(table, "'%.*s' takes %s", STR_ARG(entry->name), why));
        }
    }
    if (!array_push(table->arena, &table->fns, fn)) {
        set_oom(r);
    }
    return (c_name_t){.kind = C_NAME_FN, .index = (uint32_t)table->fns.len - 1};
}

/* The value of the variable `cursor`; false if clang cannot tell. */
static bool read_value(reader_t *r, cx_cursor_t cursor, c_const_t *out) {
    if (cursor.kind != CX_VAR) {
        return false;
    }
    cx_eval_t value = r->cx->Cursor_Evaluate(cursor);
    if (value == nullptr) {
        return false;
    }
    bool ok = true;
    switch (r->cx->EvalResult_getKind(value)) {
    case CXE_INT:
        out->kind = C_CONST_INT;
        out->bits = (uint64_t)r->cx->EvalResult_getAsLongLong(value);
        break;
    case CXE_FLOAT:
        out->kind = C_CONST_FLOAT;
        out->number = r->cx->EvalResult_getAsDouble(value);
        break;
    case CXE_TEXT: {
        out->kind = C_CONST_TEXT;
        out->text = str_dup(r->table->arena, str_from_cstr(r->cx->EvalResult_getAsStr(value)));
        ok = out->text.ptr != nullptr;
        break;
    }
    default:
        ok = false;
        break;
    }
    r->cx->EvalResult_dispose(value);
    return ok;
}

/* The function that a macro is another name of, as `gzopen` is of `gzopen64`. */
typedef struct reference_t {
    const reader_t *r;
    cx_cursor_t fn;
    bool found;
} reference_t;

static int see_reference(cx_cursor_t cursor, cx_cursor_t parent, void *data) {
    (void)parent;
    reference_t *find = data;
    if (cursor.kind == CX_DECL_REF) {
        cx_cursor_t to = find->r->cx->getCursorReferenced(cursor);
        find->found = to.kind == CX_FUNCTION;
        find->fn = to;
        return 0;
    }
    return CXV_RECURSE;
}

static c_name_t read_macro(reader_t *r, const entry_t *entry) {
    c_const_t value = {.type = C_TYPE_NONE};
    if (entry->takes_args) {
        return bad_name(c_fmt(r->table, "'%.*s' is a macro with arguments, which Axon cannot use",
                              STR_ARG(entry->name)));
    }
    if (entry->value.kind == CX_VAR) {
        cx_type_t type = r->cx->getCanonicalType(r->cx->getCursorType(entry->value));
        c_type_id_t id = type_of(r, type);
        c_kind_t kind = id == C_TYPE_NONE ? C_OTHER : r->table->types.items[id].kind;
        if (type.kind == CXT_POINTER && read_value(r, entry->text, &value) &&
            value.kind == C_CONST_TEXT) {
            return add_const(r, value);
        }
        value.type = id;
        if (kind == C_NUM && read_value(r, entry->value, &value)) {
            return add_const(r, value);
        }
        reference_t find = {.r = r};
        if (kind == C_PTR) {
            (void)r->cx->visitChildren(entry->value, see_reference, &find);
        }
        if (find.found) {
            entry_t other = {.name = entry->name, .decl = find.fn, .has_decl = true};
            return read_function(r, &other);
        }
        if (kind == C_PTR && read_value(r, entry->number, &value)) {
            return add_const(r, value);
        }
    }
    return bad_name(c_fmt(r->table, "'%.*s' is a macro whose value Axon cannot tell",
                          STR_ARG(entry->name)));
}

static c_name_t read_entry(reader_t *r, const entry_t *entry) {
    if (entry->has_decl && entry->decl.kind == CX_FUNCTION) {
        return read_function(r, entry);
    }
    if (entry->has_decl && entry->decl.kind == CX_ENUM_CONSTANT) {
        cx_cursor_t in = r->cx->getCursorSemanticParent(entry->decl);
        c_const_t value = {
            .kind = C_CONST_INT,
            .type = type_of(r, r->cx->getEnumDeclIntegerType(in)),
            .bits = (uint64_t)r->cx->getEnumConstantDeclValue(entry->decl),
        };
        return add_const(r, value);
    }
    if (entry->has_type) {
        cx_type_t type = r->cx->getCanonicalType(r->cx->getCursorType(entry->type));
        if (type.kind == CXT_RECORD) {
            read_fields(r, type);
            c_type_id_t id = type_of(r, type);
            return (c_name_t){
                .kind = C_NAME_RECORD,
                .index = id == C_TYPE_NONE ? 0 : r->table->types.items[id].of,
            };
        }
    }
    if (entry->is_macro) {
        return read_macro(r, entry);
    }
    return bad_name(c_fmt(r->table, "'%.*s' is a %s in C, which Axon cannot use",
                          STR_ARG(entry->name), entry->has_decl ? "variable" : "type"));
}

/* Puts what the used name `name` is into the table. */
static void read_name(reader_t *r, str_t name) {
    c_table_t *table = r->table;
    const found_t *found = map_get(&r->found, name);
    if (found == nullptr) {
        return;
    }
    const entry_t *entry = found->exact != nullptr ? found->exact : found->first;
    c_name_t is = {0};
    if (found->exact == nullptr && found->second != nullptr) {
        is = bad_name(c_fmt(table, "'%.*s' can be '%.*s' or '%.*s' in C: write the full name",
                            STR_ARG(name), STR_ARG(found->first->name),
                            STR_ARG(found->second->name)));
    } else {
        is = read_entry(r, entry);
    }
    is.full = entry->name;
    if (!array_push(table->arena, &table->names, is) ||
        !map_put(&table->headers.items[r->header].names, name,
                 (void *)(uintptr_t)table->names.len)) {
        set_oom(r);
    }
}

/* ---- Reading ---- */

/* The C file that clang reads. */
static char *write_source(reader_t *r, const char *include) {
    size_t cap = 256 + strlen(include) * 2;
    for (size_t i = 0; i < r->macros.len; i++) {
        cap += 256 + 5 * strlen(r->macros.items[i]);
    }
    char *text = arena_alloc(r->table->arena, cap);
    if (text == nullptr) {
        set_oom(r);
        return nullptr;
    }
    size_t n = (size_t)snprintf(text, cap,
                                "#if !__has_include(<%s>)\nint axon_h_0;\n#else\n"
                                "#include <%s>\n#endif\n", include, include);
    for (size_t i = 0; i < r->macros.len; i++) {
        const char *name = r->macros.items[i];
        n += (size_t)snprintf(text + n, cap - n,
                              "#ifdef %s\n__auto_type axon_a_%zu = (%s);\n"
                              "static const char axon_t_%zu[] = %s;\n"
                              "static const __INTPTR_TYPE__ axon_p_%zu = (__INTPTR_TYPE__)(%s);\n"
                              "#endif\n", name, i, name, i, name, i, name);
    }
    return text;
}

/* The first thing that made clang give up, or NULL. Lesser mistakes do not matter here. */
static const char *fatal_error(reader_t *r, cx_unit_ptr_t unit) {
    unsigned n = r->cx->getNumDiagnostics(unit);
    for (unsigned i = 0; i < n; i++) {
        cx_diag_t diag = r->cx->getDiagnostic(unit, i);
        bool fatal = r->cx->getDiagnosticSeverity(diag) == 4;
        str_t text = fatal ? take(r, r->cx->getDiagnosticSpelling(diag)) : STR("");
        r->cx->disposeDiagnostic(diag);
        if (fatal) {
            return text.ptr;
        }
    }
    return nullptr;
}

typedef enum : uint8_t { READ_OK, READ_NO_HEADER, READ_FAILED } outcome_t;

static outcome_t read_at(reader_t *r, const c_place_t *place, const char **why) {
    c_table_t *table = r->table;
    const char *source = write_source(r, place->include);
    c_options_t args = {0};
    bool ok = array_push(table->arena, &args, "-std=gnu23") &&
              array_push(table->arena, &args, "-w");
    if (r->cx->resources != nullptr) {
        ok = ok && array_push(table->arena, &args, "-resource-dir") &&
             array_push(table->arena, &args, r->cx->resources);
    }
    for (size_t i = 0; i < place->cflags.len; i++) {
        ok = ok && array_push(table->arena, &args, place->cflags.items[i]);
    }
    if (!ok || source == nullptr) {
        set_oom(r);
        return READ_FAILED;
    }
    cx_unsaved_t file = {.name = "axon.c", .text = source, .len = strlen(source)};
    cx_index_t index = r->cx->createIndex(0, 0);
    cx_unit_ptr_t unit = nullptr;
    int err = r->cx->parseTranslationUnit2(index, "axon.c", args.items, (int)args.len, &file, 1,
                                           CXO_MACROS | CXO_NO_BODIES | CXO_KEEP_GOING, &unit);
    outcome_t outcome = READ_FAILED;
    if (err != 0 || unit == nullptr) {
        *why = "clang cannot read it";
    } else if ((*why = fatal_error(r, unit)) == nullptr) {
        r->no_header = false;
        map_init(&r->entries, table->arena);
        map_init(&r->found, table->arena);
        (void)r->cx->visitChildren(r->cx->getTranslationUnitCursor(unit), see_declaration, r);
        outcome = r->no_header ? READ_NO_HEADER : READ_OK;
        size_t it = 0;
        str_t name = {0};
        void *value = nullptr;
        while (outcome == READ_OK && !table->oom && map_next(r->used, &it, &name, &value)) {
            read_name(r, name);
        }
    }
    if (unit != nullptr) {
        r->cx->disposeTranslationUnit(unit);
    }
    r->cx->disposeIndex(index);
    return outcome;
}

c_table_t *c_table_new(arena_t *arena) {
    c_table_t *table = arena_new(arena, c_table_t);
    if (table != nullptr) {
        table->arena = arena;
        map_init(&table->type_ids, arena);
        map_init(&table->record_ids, arena);
        map_init(&table->fields, arena);
    }
    return table;
}

uint32_t c_read_header(c_table_t *table, const char *path, const map_t *used) {
    c_header_t header = {.path = path};
    map_init(&header.names, table->arena);
    uint32_t index = (uint32_t)table->headers.len;
    if (!array_push(table->arena, &table->headers, header)) {
        table->oom = true;
        return UINT32_MAX;
    }
    const char *slash = strrchr(path, '/');
    reader_t r = {
        .table = table,
        .cx = clang_load(),
        .header = index,
        .module = slash == nullptr ? path : slash + 1,
        .used = used,
    };
    if (r.cx->why_not != nullptr) {
        table->headers.items[index].error = r.cx->why_not;
        return index;
    }
    size_t it = 0;
    str_t name = {0};
    void *value = nullptr;
    while (map_next(used, &it, &name, &value)) {
        add_macros(&r, name);
    }
    const char *why = nullptr;
    outcome_t outcome = READ_NO_HEADER;
    c_place_t place = {0};
    for (int pass = 0; pass < 2 && outcome == READ_NO_HEADER && !table->oom; pass++) {
        if (c_find_place(table, path, pass == 1, &place)) {
            outcome = read_at(&r, &place, &why);
        }
    }
    c_header_t *made = &table->headers.items[index];
    if (outcome == READ_NO_HEADER) {
        made->error = c_fmt(table, "cannot find the C header '%s.h': install %s", path,
                            table->no_pkg_config
                                ? "the program pkg-config, which knows where the library is"
                                : "the library with its headers, or name its package first, as in "
                                  "'c/libjpeg/jpeglib'");
    } else if (outcome == READ_FAILED) {
        made->error = c_fmt(table, "cannot read the C header '%s.h': %s", path,
                            why != nullptr ? why : "out of memory");
    } else {
        made->libs = place.libs.items;
        made->nlibs = (uint32_t)place.libs.len;
    }
    return table->oom ? UINT32_MAX : index;
}

const c_name_t *c_find_name(const c_table_t *table, uint32_t header, str_t name) {
    if (table == nullptr || header >= table->headers.len) {
        return nullptr;
    }
    void *at = map_get(&table->headers.items[header].names, name);
    return at == nullptr ? nullptr : &table->names.items[(uintptr_t)at - 1];
}
