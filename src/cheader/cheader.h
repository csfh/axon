/*
 * cheader/cheader.h - What Axon knows about the C libraries that a program uses.
 *
 * `/ c/sqlite3` stands for the header `sqlite3.h`. libclang reads it, and this table keeps what
 * the program uses of it: functions with their types, constants with their values, and the
 * layout of structs. Nothing here is code: a call goes straight to the function in the library.
 *
 * Names
 * -----
 * A program may leave out the name of the library in front of a C name: `sqlite3.close` is
 * `sqlite3_close`, `sqlite3.OK` is `SQLITE_OK`, `SDL.CreateWindow` is `SDL_CreateWindow`. What is
 * left out is the name of the header, in any case and with or without its last digits. The full
 * name always works, and a C name that is exactly the one written wins.
 *
 * Types
 * -----
 * Each C type is in the table once, also when several headers have it, so a pointer that one
 * library made can be passed to another. A struct has its fields only if the program can reach
 * them.
 */

#ifndef AXON_CHEADER_CHEADER_H
#define AXON_CHEADER_CHEADER_H

#include "base/arena.h"
#include "base/array.h"
#include "base/map.h"
#include "base/str.h"

/* Index in `c_table_t.types`. */
typedef uint32_t c_type_id_t;
constexpr c_type_id_t C_TYPE_NONE = UINT32_MAX;

typedef enum : uint8_t {
    C_VOID,
    C_NUM,    /* a number or a bool; see `num` */
    C_PTR,    /* a pointer to `of` */
    C_RECORD, /* the struct or union `of` in `c_table_t.records` */
    C_FN,     /* a function, which only pointers point to */
    C_OTHER,  /* what Axon has no type for, such as an array in a struct */
} c_kind_t;

typedef struct c_type_t {
    c_kind_t kind;
    uint8_t num;      /* C_NUM: the TYPE_* of types/types.h that is the same */
    bool is_const;    /* C_PTR: what is there must not be changed through it */
    uint32_t of;      /* C_PTR: a type; C_RECORD: a record; C_FN: one of `fn_types` */
    uint32_t size;    /* C_OTHER: in bytes, or 0 if that is not known */
    uint32_t align;   /* C_OTHER */
    const char *name; /* as in C, for messages */
} c_type_t;

/* The type of a parameter, a result or a field. */
typedef struct c_use_t {
    c_type_id_t type;
    bool is_text; /* a `const char *`, whose text ends in a NUL */
} c_use_t;

typedef struct c_field_t {
    str_t name; /* empty for one without */
    c_use_t use;
    uint32_t offset;     /* in bytes */
    const char *why_not; /* Axon cannot read it, or NULL */
} c_field_t;

/* What is in 8 bytes of a struct that C passes in registers. */
typedef enum : uint8_t {
    C_PART_INT,    /* anything but floats */
    C_PART_FLOAT,  /* one `float` */
    C_PART_FLOATS, /* two of them */
    C_PART_DOUBLE,
} c_part_t;

typedef struct c_record_t {
    str_t name;
    c_type_id_t type;    /* the one that is this record */
    uint32_t size;
    uint32_t align;
    bool is_union;
    bool is_defined;     /* the headers say what is in it */
    bool is_read;        /* `fields` are here */
    const char *why_not; /* there can be no value of it in Axon, or NULL */
    /* How a function takes and returns it: in `nparts` registers, or in memory if that is 0. */
    c_part_t parts[2];
    uint8_t nparts;
    const char *why_not_passed; /* Axon cannot do that, or NULL */
    c_field_t *fields;
    uint32_t nfields;
} c_record_t;

typedef struct c_fn_t {
    const char *symbol; /* its name in the library */
    uint32_t header;    /* the one that has it, in `c_table_t.headers` */
    c_use_t ret;
    c_use_t *params;
    uint32_t nparams;
} c_fn_t;

/* What a function is that C gets a pointer to, so that it can call it. */
typedef struct c_fn_type_t {
    c_use_t ret;
    c_use_t *params;
    uint32_t nparams;
    const char *why_not; /* it cannot be a function of Axon, or NULL */
} c_fn_type_t;

typedef enum : uint8_t { C_CONST_INT, C_CONST_FLOAT, C_CONST_TEXT } c_const_kind_t;

typedef struct c_const_t {
    c_const_kind_t kind;
    c_type_id_t type; /* not for C_CONST_TEXT */
    uint64_t bits;    /* C_CONST_INT, also for pointers: with the sign extended */
    double number;    /* C_CONST_FLOAT */
    str_t text;       /* C_CONST_TEXT */
} c_const_t;

typedef enum : uint8_t { C_NAME_FN, C_NAME_CONST, C_NAME_RECORD, C_NAME_BAD } c_name_kind_t;

/* What a name of a program is in C. */
typedef struct c_name_t {
    c_name_kind_t kind;
    uint32_t index;      /* in the list of its kind */
    str_t full;          /* the name in C */
    const char *why_not; /* C_NAME_BAD: the message about it */
} c_name_t;

/* A header that a program imports. */
typedef struct c_header_t {
    const char *path;  /* without `c/` and `.h`, as in `SDL3/SDL` */
    map_t names;       /* what the program wrote -> index in `c_table_t.names` plus 1 */
    const char *error; /* the header cannot be read, or NULL */
    /* What finds the library: options for the linker, as in `-lsqlite3`. */
    const char **libs;
    uint32_t nlibs;
} c_header_t;

typedef struct c_table_t {
    arena_t *arena;
    array_t(c_type_t) types;
    array_t(c_record_t) records;
    array_t(c_fn_t) fns;
    array_t(c_fn_type_t) fn_types;
    array_t(c_const_t) consts;
    array_t(c_name_t) names;
    array_t(c_header_t) headers;
    map_t type_ids;   /* key of a type -> its id plus 1 */
    map_t record_ids; /* name of a struct -> its index plus 1 */
    /* Every name that the program has after a `.`: only such fields are of use. */
    map_t fields;
    bool oom;
    bool no_pkg_config; /* it was needed and is not installed */
} c_table_t;

c_table_t *c_table_new(arena_t *arena);

/*
 * Reads the header `path` for the names in `used`, whose values are not looked at. The new entry
 * of `c_table_t.headers` says in `error` if that does not work. Returns its index, or UINT32_MAX
 * when out of memory.
 */
uint32_t c_read_header(c_table_t *table, const char *path, const map_t *used);

/* What `name` is in the header, or NULL if the program was not seen to use it. */
const c_name_t *c_find_name(const c_table_t *table, uint32_t header, str_t name);

/* The size and alignment of values of `type` in bytes, both 0 if it has none. */
void c_layout_of(const c_table_t *table, c_type_id_t type, uint32_t *size, uint32_t *align);

constexpr uint32_t C_MAX_PATH = 8;

/* How to get from a struct or union to a field, which can be in a part of it without a name. */
typedef struct c_path_t {
    uint32_t steps[C_MAX_PATH]; /* the index of a field in each record on the way */
    uint32_t len;
    uint32_t offset;            /* from the start, in bytes */
    uint32_t align;             /* what the records on the way are aligned to */
    bool in_union;              /* one of them is a union */
    const c_field_t *field;
} c_path_t;

/*
 * Finds the field `name` of the record, to read it or, with `sets`, to write to it. Returns NULL,
 * or a message in `arena` that says why Axon cannot do that.
 */
const char *c_find_field(arena_t *arena, const c_table_t *table, uint32_t record, str_t name,
                         bool sets, c_path_t *out);

/* Whether a value of `type` may have a pointer in it. */
bool c_has_pointer(const c_table_t *table, c_type_id_t type);

/* What a function is that the type `type` points to, or NULL if it does not point to one. */
const c_fn_type_t *c_fn_behind(const c_table_t *table, c_type_id_t type);

/* Whether `type` is a pointer to something that must not be changed through it. */
bool c_is_const(const c_table_t *table, c_type_id_t type);

/*
 * Finds the functions of `table` with a true in `used`, and puts their addresses in `addresses`.
 * Opens their libraries in this process, which keep running code until it ends. Returns false
 * with a message in `*error` if one is missing.
 */
[[nodiscard]] bool c_load_fns(arena_t *arena, const c_table_t *table, const bool *used,
                              void **addresses, const char **error);

#endif
