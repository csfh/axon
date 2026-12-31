/*
 * syntax/spec.h - Shared lexical and syntactic vocabulary tables.
 *
 * Single source of truth consumed by the lexer (`syntax/lexer/`), parser
 * (`syntax/parser/`), type checker (`types/types/types.c`), and TextMate
 * grammar generator (`syntax/textmate.c`).
 */

#ifndef AXON_SYNTAX_SPEC_H
#define AXON_SYNTAX_SPEC_H

#include "syntax/lexer.h"

/* Multi-byte operators, each before any spelling that is its prefix. The
 * second byte of every entry is '=' or a repeat of the first. */
#define AXON_LONG_OPERATORS(X) \
    X("!==", BANG_EQ_EQ) X("===", EQ_EQ_EQ) X("||", PIPE_PIPE) X("&&", AMP_AMP) \
    X("==", EQ_EQ)       X("!=", BANG_EQ)   X("<=", LT_EQ)     X(">=", GT_EQ) \
    X("..", DOT_DOT)     X("<<", LT_LT)     X(">>", GT_GT)

/* One-byte operators, delimiters, and the five leader-only characters. */
#define AXON_SHORT_OPERATORS(X) \
    X('|', PIPE)     X('^', CARET)    X('&', AMP)      X('<', LT) \
    X('>', GT)       X('+', PLUS)     X('-', MINUS)    X('*', STAR) \
    X('/', SLASH)    X('%', PERCENT)  X('!', BANG)     X('~', TILDE) \
    X('=', EQ)       X('.', DOT)      X(',', COMMA)    X(':', COLON) \
    X('(', LPAREN)   X(')', RPAREN)   X('{', LBRACE)   X('}', RBRACE) \
    X('[', LBRACKET) X(']', RBRACKET) X('$', DOLLAR)   X('#', HASH) \
    X('@', AT)       X('?', QUESTION) X('\\', BACKSLASH)

/* Recognized width tags (<i8>, <f64>, etc.) and their fixed type_id_t suffixes. */
#define AXON_WIDTH_TAGS(X) \
    X("i8", I8)     X("i16", I16)   X("i32", I32)   X("i64", I64) \
    X("ui8", UI8)   X("ui16", UI16) X("ui32", UI32) X("ui64", UI64) \
    X("byte", UI8)  X("f32", F32)   X("f64", F64)

/* Single-character escapes accepted in rich ("...") strings (plus \xHH / \XHH). */
#define AXON_RICH_SIMPLE_ESCAPES "ntr\\\"{}"

/* Prefix characters immediately before '...' or "..." for non-str literals. */
#define AXON_STRING_PREFIXES(X) \
    X('b', BYTES, "bytes") \
    X('p', LOCATOR, "locator")

/* Duration unit suffixes: 2-char (no boundary check), then 1-char (unitBoundary). */
#define AXON_DURATION_UNITS_2(X) X("us") X("ms")
#define AXON_DURATION_UNITS_1(X) X("s") X("m") X("h")

/* Contract clause leaders accepted inside `[ ... ]`. */
#define AXON_CONTRACT_LEADERS(X) X(QUESTION) X(CARET) X(BANG)

/* All eighteen statement leaders recognized at line-start leader position. */
#define AXON_STMT_LEADERS(X) \
    X(DOLLAR) X(HASH) X(AT) X(QUESTION) X(BACKSLASH) \
    X(BANG) X(PERCENT) X(COLON) X(PIPE) \
    X(TILDE) X(CARET) X(STAR) X(LT) X(GT) X(PLUS) X(MINUS) X(AMP) X(SLASH)

#endif
