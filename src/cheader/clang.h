/*
 * cheader/clang.h - The part of libclang that reads headers.
 *
 * It is loaded when a program first imports a C header. So Axon needs neither it nor its headers to
 * build, and programs without C do not need it. What is declared here is what clang calls the
 * stable interface; tests/unit/cheader compares it with the headers of clang if they are there.
 */

#ifndef AXON_CHEADER_CLANG_H
#define AXON_CHEADER_CLANG_H

#include <stdint.h>

typedef void *cx_index_t;
typedef struct cx_unit_t *cx_unit_ptr_t;
typedef void *cx_diag_t;
typedef void *cx_eval_t;
typedef void *cx_file_t;

typedef struct cx_string_t {
    const void *data;
    unsigned flags;
} cx_string_t;

typedef struct cx_cursor_t {
    int kind;
    int xdata;
    const void *data[3];
} cx_cursor_t;

typedef struct cx_type_t {
    int kind;
    void *data[2];
} cx_type_t;

typedef struct cx_location_t {
    const void *ptr_data[2];
    unsigned int_data;
} cx_location_t;

typedef struct cx_unsaved_t {
    const char *name;
    const char *text;
    unsigned long len;
} cx_unsaved_t;

typedef int (*cx_visit_fn_t)(cx_cursor_t cursor, cx_cursor_t parent, void *data);
typedef int (*cx_field_fn_t)(cx_cursor_t cursor, void *data);

/* Kinds of cursors. */
enum : int {
    CX_STRUCT = 2,
    CX_UNION = 3,
    CX_ENUM = 5,
    CX_FIELD = 6,
    CX_ENUM_CONSTANT = 7,
    CX_FUNCTION = 8,
    CX_VAR = 9,
    CX_TYPEDEF = 20,
    CX_DECL_REF = 101,
    CX_MACRO = 501,
};

/* Kinds of types. */
enum : int {
    CXT_VOID = 2,
    CXT_BOOL = 3,
    CXT_CHAR_U = 4,
    CXT_UCHAR = 5,
    CXT_CHAR16 = 6,
    CXT_CHAR32 = 7,
    CXT_USHORT = 8,
    CXT_UINT = 9,
    CXT_ULONG = 10,
    CXT_ULONGLONG = 11,
    CXT_CHAR_S = 13,
    CXT_SCHAR = 14,
    CXT_WCHAR = 15,
    CXT_SHORT = 16,
    CXT_INT = 17,
    CXT_LONG = 18,
    CXT_LONGLONG = 19,
    CXT_FLOAT = 21,
    CXT_DOUBLE = 22,
    CXT_NULLPTR = 24,
    CXT_POINTER = 101,
    CXT_RECORD = 105,
    CXT_ENUM = 106,
    CXT_FN_NO_PROTO = 110,
    CXT_FN_PROTO = 111,
    CXT_ARRAY = 112,
    CXT_OPEN_ARRAY = 114,
};

/* Kinds of values, what visitors return, options for reading, and a storage class. */
enum : int {
    CXE_INT = 1,
    CXE_FLOAT = 2,
    CXE_TEXT = 4,
    CXV_CONTINUE = 1,
    CXV_RECURSE = 2,
    CXO_MACROS = 0x01,
    CXO_NO_BODIES = 0x40,
    CXO_KEEP_GOING = 0x200,
    CXS_STATIC = 3,
};

#define CLANG_FUNCTIONS(F)                                                                       \
    F(cx_index_t, createIndex, (int, int))                                                       \
    F(void, disposeIndex, (cx_index_t))                                                          \
    F(int, parseTranslationUnit2,                                                                \
      (cx_index_t, const char *, const char *const *, int, cx_unsaved_t *, unsigned, unsigned,   \
       cx_unit_ptr_t *))                                                                         \
    F(void, disposeTranslationUnit, (cx_unit_ptr_t))                                             \
    F(cx_cursor_t, getTranslationUnitCursor, (cx_unit_ptr_t))                                    \
    F(unsigned, visitChildren, (cx_cursor_t, cx_visit_fn_t, void *))                             \
    F(cx_string_t, getClangVersion, (void))                                                      \
    F(const char *, getCString, (cx_string_t))                                                   \
    F(void, disposeString, (cx_string_t))                                                        \
    F(cx_string_t, getCursorSpelling, (cx_cursor_t))                                             \
    F(cx_string_t, Cursor_getMangling, (cx_cursor_t))                                            \
    F(cx_cursor_t, getCursorReferenced, (cx_cursor_t))                                           \
    F(cx_cursor_t, getCursorDefinition, (cx_cursor_t))                                           \
    F(cx_cursor_t, getCursorSemanticParent, (cx_cursor_t))                                       \
    F(int, Cursor_isNull, (cx_cursor_t))                                                         \
    F(unsigned, Cursor_isMacroFunctionLike, (cx_cursor_t))                                       \
    F(unsigned, Cursor_isMacroBuiltin, (cx_cursor_t))                                            \
    F(unsigned, Cursor_isBitField, (cx_cursor_t))                                                \
    F(int, Cursor_getStorageClass, (cx_cursor_t))                                                \
    F(long long, Cursor_getOffsetOfField, (cx_cursor_t))                                         \
    F(cx_type_t, getCursorType, (cx_cursor_t))                                                   \
    F(cx_type_t, getCanonicalType, (cx_type_t))                                                  \
    F(cx_type_t, getPointeeType, (cx_type_t))                                                    \
    F(cx_type_t, getArrayElementType, (cx_type_t))                                               \
    F(cx_type_t, getResultType, (cx_type_t))                                                     \
    F(cx_type_t, getArgType, (cx_type_t, unsigned))                                              \
    F(int, getNumArgTypes, (cx_type_t))                                                          \
    F(unsigned, isFunctionTypeVariadic, (cx_type_t))                                             \
    F(unsigned, isConstQualifiedType, (cx_type_t))                                               \
    F(cx_string_t, getTypeSpelling, (cx_type_t))                                                 \
    F(cx_cursor_t, getTypeDeclaration, (cx_type_t))                                              \
    F(long long, Type_getSizeOf, (cx_type_t))                                                    \
    F(long long, Type_getAlignOf, (cx_type_t))                                                   \
    F(unsigned, Type_visitFields, (cx_type_t, cx_field_fn_t, void *))                            \
    F(cx_type_t, getEnumDeclIntegerType, (cx_cursor_t))                                          \
    F(long long, getEnumConstantDeclValue, (cx_cursor_t))                                        \
    F(cx_eval_t, Cursor_Evaluate, (cx_cursor_t))                                                 \
    F(void, EvalResult_dispose, (cx_eval_t))                                                     \
    F(int, EvalResult_getKind, (cx_eval_t))                                                      \
    F(long long, EvalResult_getAsLongLong, (cx_eval_t))                                          \
    F(double, EvalResult_getAsDouble, (cx_eval_t))                                               \
    F(const char *, EvalResult_getAsStr, (cx_eval_t))                                            \
    F(unsigned, getNumDiagnostics, (cx_unit_ptr_t))                                              \
    F(cx_diag_t, getDiagnostic, (cx_unit_ptr_t, unsigned))                                       \
    F(void, disposeDiagnostic, (cx_diag_t))                                                      \
    F(int, getDiagnosticSeverity, (cx_diag_t))                                                   \
    F(cx_string_t, getDiagnosticSpelling, (cx_diag_t))

typedef struct clang_t {
#define DECLARE(ret, name, args) ret(*name) args;
    CLANG_FUNCTIONS(DECLARE)
#undef DECLARE
    const char *resources; /* where clang has its own headers, or NULL if it finds them itself */
    const char *why_not;   /* it cannot be used, or NULL */
} clang_t;

/* Loads libclang on the first call. Look at `why_not` before anything else. */
const clang_t *clang_load(void);

#endif
