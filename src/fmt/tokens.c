/*
 * fmt/tokens.c - What the syntax tree says about each token, the spaces that
 * follow from it, and the text of a token.
 */

#include "fmt/internal.h"

#include <string.h>

#include "syntax/parser.h"
#include "types/types.h"

/* The first token from `i` on that is no newline. The last one is TOK_EOF. */
static uint32_t skip_newlines(const ast_t *ast, uint32_t i) {
    while (ast->tokens[i].kind == TOK_NEWLINE) {
        i++;
    }
    return i;
}

static void mark(fmt_tokens_t *f, uint32_t token, uint8_t flags) {
    f->roles[token].flags |= flags;
}

/* The operator, ".", "(", or "[" right after the node `a`. */
static uint32_t after(const ast_t *ast, node_id_t a) {
    return ast->nodes.items[a].last_token + 1;
}

/* Marks what holds statements or contracts as belonging to the node `n`. */
static void mark_body(fmt_tokens_t *f, const ast_node_t *n, node_id_t child) {
    const ast_node_t *body = ast_get(&f->ast, child);
    if (body != nullptr && (body->kind == AST_BLOCK || body->kind == AST_CONTRACTS)) {
        f->roles[body->first_token].of = n->first_token;
        mark(f, body->first_token, body->kind == AST_BLOCK ? ROLE_BODY : 0);
    }
}

static void mark_node(fmt_tokens_t *f, node_id_t id) {
    const ast_t *ast = &f->ast;
    const ast_node_t *n = &ast->nodes.items[id];
    node_list_t kids = ast_kids(ast, id);
    uint32_t at;
    mark_body(f, n, n->a);
    mark_body(f, n, n->b);
    mark_body(f, n, n->c);
    switch (n->kind) {
    case AST_MATCH:
        at = skip_newlines(ast, after(ast, n->a));
        f->roles[at].of = n->first_token;
        mark(f, at, ROLE_BODY);
        [[fallthrough]];
    case AST_FILE:
    case AST_BLOCK:
        for (uint32_t i = 0; i < kids.len; i++) {
            mark(f, ast->nodes.items[kids.items[i]].first_token, ROLE_STARTS);
        }
        break;
    case AST_LOOP:
        /* Its invariants have no node of their own, but come right before the body. */
        at = skip_newlines(ast, n->b != NODE_NONE ? after(ast, n->b) : n->first_token + 1);
        if (ast->tokens[at].kind == TOK_LBRACKET) {
            f->roles[at].of = n->first_token;
        }
        break;
    case AST_PERCENT_SHAPE:
        /* The fields that a caller gives, as in `% pair(a, b) {`. */
        if (ast->tokens[after(ast, n->a)].kind == TOK_LPAREN) {
            mark(f, after(ast, n->a), ROLE_TIGHT_BEFORE);
        }
        break;
    case AST_UNARY:
        /* `- -x`, since `--x` looks like one operator. */
        if (n->op != TOK_MINUS || ast->tokens[n->aux_token + 1].kind != TOK_MINUS) {
            mark(f, n->aux_token, ROLE_TIGHT_AFTER);
        }
        break;
    case AST_BINARY:
        if (n->op == TOK_DOT_DOT) {
            mark(f, n->aux_token, ROLE_TIGHT_BEFORE | ROLE_TIGHT_AFTER);
        }
        break;
    case AST_TAGGED:
        if ((n->flags & AST_F_NEGATIVE) != 0) {
            mark(f, n->last_token - 1, ROLE_TIGHT_AFTER);
        }
        [[fallthrough]];
    case AST_CAST:
        mark(f, n->first_token, ROLE_TIGHT_AFTER);
        mark(f, n->first_token + 2, ROLE_TIGHT_BEFORE);
        break;
    case AST_FIELD:
    case AST_TUPLE_INDEX:
        /* The second index of `t.0.1` is in the same token as the first. */
        if (ast->nodes.items[n->a].last_token != n->last_token) {
            mark(f, after(ast, n->a), ROLE_TIGHT_BEFORE | ROLE_TIGHT_AFTER);
        }
        break;
    case AST_CALL:
    case AST_INDEX:
    case AST_NAMED_STRUCT:
        mark(f, after(ast, n->a), ROLE_TIGHT_BEFORE);
        break;
    case AST_RECEIVER:
        if (n->a != NODE_NONE) {
            mark(f, n->first_token, ROLE_TIGHT_AFTER);
        }
        break;
    case AST_PATH:
        for (at = n->first_token + 1; at <= n->last_token; at++) {
            mark(f, at, ROLE_TIGHT_BEFORE);
        }
        break;
    case AST_IMPORT:
        for (at = n->first_token + 2; at <= n->last_token; at++) {
            mark(f, at, ROLE_TIGHT_BEFORE);
        }
        break;
    case AST_GROUP:
        mark(f, n->first_token, ROLE_GROUP);
        break;
    case AST_STRING:
    case AST_BYTES:
    case AST_LOCATOR:
        f->roles[n->first_token].of = id;
        break;
    default:
        break;
    }
}

fmt_status_t fmt_read(arena_t *arena, str_t src, diag_array_t *diags, fmt_tokens_t *out) {
    size_t before = diags->len;
    token_array_t *toks = arena_new(arena, token_array_t);
    if (toks == nullptr) {
        return FMT_OOM;
    }
    *toks = lex_file(arena, src, diags);
    if (toks->len == 0) {
        return FMT_OOM;
    }
    *out = (fmt_tokens_t){.arena = arena, .ast = parse_tokens(arena, src, toks, diags)};
    if (out->ast.oom) {
        return FMT_OOM;
    }
    if (diags->len != before) {
        return FMT_REJECTED;
    }
    out->roles = arena_alloc(arena, toks->len * sizeof *out->roles);
    if (out->roles == nullptr) {
        return FMT_OOM;
    }
    for (size_t i = 0; i < toks->len; i++) {
        out->roles[i] = (fmt_role_t){.of = UINT32_MAX};
    }
    for (size_t id = 0; id < out->ast.nodes.len; id++) {
        mark_node(out, (node_id_t)id);
    }
    return FMT_OK;
}

bool fmt_needs_space(const fmt_tokens_t *f, uint32_t i) {
    const token_t *t = &f->ast.tokens[i];
    token_kind_t left = t[-1].kind;
    token_kind_t right = t->kind;
    /* `0.. .n` and `t.0 .1` would be read as other tokens without it. */
    if ((left == TOK_DOT || left == TOK_DOT_DOT) && (right == TOK_DOT || right == TOK_DOT_DOT)) {
        return true;
    }
    if (left == TOK_NUMBER && right == TOK_DOT && t[1].kind == TOK_NUMBER) {
        return true;
    }
    if ((f->roles[i - 1].flags & ROLE_TIGHT_AFTER) != 0 ||
        (f->roles[i].flags & ROLE_TIGHT_BEFORE) != 0) {
        return false;
    }
    if (left == TOK_LPAREN || left == TOK_LBRACKET || right == TOK_RPAREN ||
        right == TOK_RBRACKET || right == TOK_COMMA || right == TOK_COLON) {
        return false;
    }
    return left != TOK_LBRACE || right != TOK_RBRACE;
}

str_t fmt_comment_before(const fmt_tokens_t *f, uint32_t i) {
    const token_t *t = &f->ast.tokens[i];
    str_t src = f->ast.src;
    size_t start = i == 0 ? 0 : (size_t)t[-1].offset + t[-1].len;
    size_t end = t->offset;
    while (start < end && src.ptr[start] != ';') {
        start++;
    }
    while (end > start && (src.ptr[end - 1] == ' ' || src.ptr[end - 1] == '\t')) {
        end--;
    }
    return start == end ? STR("") : (str_t){.ptr = src.ptr + start, .len = end - start};
}

bool fmt_put(arena_t *arena, fmt_text_t *out, str_t text) {
    if (!array_reserve(arena, out, out->len + text.len + 1)) {
        return false;
    }
    if (text.len != 0) {
        memcpy(out->items + out->len, text.ptr, text.len);
    }
    out->len += text.len;
    return true;
}

/* The expression `text` of a string, or `text` as it is when it is not one. */
static bool put_hole(arena_t *arena, str_t text, fmt_text_t *out) {
    diag_array_t diags = {};
    fmt_tokens_t f;
    fmt_status_t status = fmt_read(arena, text, &diags, &f);
    if (status == FMT_OOM) {
        return false;
    }
    bool plain = status != FMT_OK;
    for (uint32_t i = 0; !plain && i < f.ast.ntokens; i++) {
        plain = fmt_comment_before(&f, i).len != 0;
    }
    if (plain) {
        return fmt_put(arena, out, text);
    }
    for (uint32_t i = 0; i + 1 < f.ast.ntokens; i++) {
        if ((i > 0 && fmt_needs_space(&f, i) && !fmt_put(arena, out, STR(" "))) ||
            !fmt_put_token(&f, i, out)) {
            return false;
        }
    }
    return true;
}

bool fmt_put_token(const fmt_tokens_t *f, uint32_t i, fmt_text_t *out) {
    const ast_t *ast = &f->ast;
    str_t text = ast_token_text(ast, i);
    token_kind_t kind = ast->tokens[i].kind;
    if (kind != TOK_STRING && kind != TOK_BYTES && kind != TOK_LOCATOR) {
        return fmt_put(f->arena, out, text);
    }
    str_interp_piece_array_t pieces = {};
    interp_status_t status =
        type_scan_interp(f->arena, ast, f->roles[i].of, &pieces, nullptr, nullptr, nullptr);
    if (status == INTERP_OOM) {
        return false;
    }
    /* What is wrong in a string is for the checker to say. */
    size_t done = 0;
    for (size_t k = 0; status == INTERP_OK && k < pieces.len; k++) {
        const str_interp_piece_t *piece = &pieces.items[k];
        if (!piece->is_hole) {
            continue;
        }
        size_t start = piece->offset - ast->tokens[i].offset;
        size_t end = start + piece->text.len;
        while (text.ptr[start - 1] != '{') {
            start--;
        }
        if (!fmt_put(f->arena, out, str_slice(text, done, start)) ||
            !put_hole(f->arena, piece->text, out)) {
            return false;
        }
        while (text.ptr[end] != '}') {
            end++;
        }
        done = end;
    }
    return fmt_put(f->arena, out, str_slice(text, done, text.len));
}
