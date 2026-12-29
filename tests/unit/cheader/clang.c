/*
 * tests/unit/cheader/clang.c - Compares what cheader/clang.h declares with the headers of clang,
 * if they are here.
 */

#include "cheader/clang.h"

#include <stddef.h>

#include "test.h"

#if __has_include(<clang-c/Index.h>)
#include <clang-c/Index.h>

/* The same size and the same places for what is in it. */
static_assert(sizeof(cx_string_t) == sizeof(CXString));
static_assert(sizeof(cx_cursor_t) == sizeof(CXCursor));
static_assert(offsetof(cx_cursor_t, data) == offsetof(CXCursor, data));
static_assert(sizeof(cx_type_t) == sizeof(CXType));
static_assert(offsetof(cx_type_t, data) == offsetof(CXType, data));
static_assert(sizeof(cx_unsaved_t) == sizeof(struct CXUnsavedFile));

#define SAME(ours, theirs) static_assert((int)(ours) == (int)(theirs))
SAME(CX_STRUCT, CXCursor_StructDecl);
SAME(CX_UNION, CXCursor_UnionDecl);
SAME(CX_ENUM, CXCursor_EnumDecl);
SAME(CX_FIELD, CXCursor_FieldDecl);
SAME(CX_ENUM_CONSTANT, CXCursor_EnumConstantDecl);
SAME(CX_FUNCTION, CXCursor_FunctionDecl);
SAME(CX_VAR, CXCursor_VarDecl);
SAME(CX_TYPEDEF, CXCursor_TypedefDecl);
SAME(CX_DECL_REF, CXCursor_DeclRefExpr);
SAME(CX_MACRO, CXCursor_MacroDefinition);
SAME(CXT_VOID, CXType_Void);
SAME(CXT_BOOL, CXType_Bool);
SAME(CXT_CHAR_U, CXType_Char_U);
SAME(CXT_UCHAR, CXType_UChar);
SAME(CXT_CHAR16, CXType_Char16);
SAME(CXT_CHAR32, CXType_Char32);
SAME(CXT_USHORT, CXType_UShort);
SAME(CXT_UINT, CXType_UInt);
SAME(CXT_ULONG, CXType_ULong);
SAME(CXT_ULONGLONG, CXType_ULongLong);
SAME(CXT_CHAR_S, CXType_Char_S);
SAME(CXT_SCHAR, CXType_SChar);
SAME(CXT_WCHAR, CXType_WChar);
SAME(CXT_SHORT, CXType_Short);
SAME(CXT_INT, CXType_Int);
SAME(CXT_LONG, CXType_Long);
SAME(CXT_LONGLONG, CXType_LongLong);
SAME(CXT_FLOAT, CXType_Float);
SAME(CXT_DOUBLE, CXType_Double);
SAME(CXT_NULLPTR, CXType_NullPtr);
SAME(CXT_POINTER, CXType_Pointer);
SAME(CXT_RECORD, CXType_Record);
SAME(CXT_ENUM, CXType_Enum);
SAME(CXT_FN_NO_PROTO, CXType_FunctionNoProto);
SAME(CXT_FN_PROTO, CXType_FunctionProto);
SAME(CXT_ARRAY, CXType_ConstantArray);
SAME(CXT_OPEN_ARRAY, CXType_IncompleteArray);
SAME(CXE_INT, CXEval_Int);
SAME(CXE_FLOAT, CXEval_Float);
SAME(CXE_TEXT, CXEval_StrLiteral);
SAME(CXV_CONTINUE, CXChildVisit_Continue);
SAME(CXV_CONTINUE, CXVisit_Continue);
SAME(CXV_RECURSE, CXChildVisit_Recurse);
SAME(CXO_MACROS, CXTranslationUnit_DetailedPreprocessingRecord);
SAME(CXO_NO_BODIES, CXTranslationUnit_SkipFunctionBodies);
SAME(CXO_KEEP_GOING, CXTranslationUnit_KeepGoing);
SAME(CXS_STATIC, CX_SC_Static);
SAME(4, CXDiagnostic_Fatal);

/* A pointer, a number, or a struct: what counts when a function is called. */
#define SORT(x)                                                                                  \
    _Generic((x),                                                                                \
        CXString: 100, cx_string_t: 100,                                                         \
        CXCursor: 101, cx_cursor_t: 101,                                                         \
        CXType: 102, cx_type_t: 102,                                                             \
        double: 103,                                                                             \
        default: (int)sizeof(x))

/* Calls both with zeroes, without running them, and compares what they return. */
#define NONE {0}
static_assert(SORT(clang_getCursorSpelling((CXCursor)NONE)) ==
              SORT(((clang_t *)0)->getCursorSpelling((cx_cursor_t)NONE)));
static_assert(SORT(clang_Type_getSizeOf((CXType)NONE)) ==
              SORT(((clang_t *)0)->Type_getSizeOf((cx_type_t)NONE)));
static_assert(SORT(clang_getArgType((CXType)NONE, 0)) ==
              SORT(((clang_t *)0)->getArgType((cx_type_t)NONE, 0)));
static_assert(SORT(clang_EvalResult_getAsDouble(0)) ==
              SORT(((clang_t *)0)->EvalResult_getAsDouble(0)));
#endif

static void test_loads(void) {
    const clang_t *cx = clang_load();
    REQUIRE(cx->why_not == nullptr);
    CHECK(cx->resources != nullptr);
    CHECK(clang_load() == cx);
}

int main(void) {
    RUN(test_loads);
    return test_failures > 0 ? 1 : 0;
}
