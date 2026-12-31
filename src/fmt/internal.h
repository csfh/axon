/*
 * fmt/internal.h - Tokens with their roles, shared by the files of the formatter.
 */

#ifndef AXON_FMT_INTERNAL_H
#define AXON_FMT_INTERNAL_H

#include "base/array.h"
#include "fmt/fmt.h"
#include "syntax/ast.h"

typedef array_t(char) fmt_text_t;

/* What the tree says about a token. */
enum : uint8_t {
    ROLE_TIGHT_BEFORE = 1u << 0, /* no space before it */
    ROLE_TIGHT_AFTER = 1u << 1,  /* no space after it */
    ROLE_STARTS = 1u << 2,       /* it starts a statement or an arm */
    ROLE_BODY = 1u << 3,         /* a "{" with statements or arms in it */
    ROLE_GROUP = 1u << 4,        /* a "(" with one expression in it */
};

typedef struct fmt_role_t {
    uint8_t flags;
    /*
     * For the "{" of a body and the "[" of contracts, the first token of the
     * statement or function they belong to. For a string, its node. Else
     * UINT32_MAX.
     */
    uint32_t of;
} fmt_role_t;

typedef struct fmt_tokens_t {
    arena_t *arena;
    ast_t ast;
    fmt_role_t *roles; /* one for each token */
} fmt_tokens_t;

/*
 * Reads `src` and finds the role of each token. With syntax errors, which are
 * appended to `diags`, FMT_REJECTED.
 */
[[nodiscard]] fmt_status_t fmt_read(arena_t *arena, str_t src, diag_array_t *diags,
                                    fmt_tokens_t *out);

/* Whether a space goes between token `i` and the one before it on its line. */
bool fmt_needs_space(const fmt_tokens_t *f, uint32_t i);

/* The comment between token `i` and the one before it, without spaces at its end, or "". */
str_t fmt_comment_before(const fmt_tokens_t *f, uint32_t i);

/* Appends the text of token `i`. Both return false when memory runs out. */
[[nodiscard]] bool fmt_put_token(const fmt_tokens_t *f, uint32_t i, fmt_text_t *out);
[[nodiscard]] bool fmt_put(arena_t *arena, fmt_text_t *out, str_t text);

#endif
