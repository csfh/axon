/*
 * fmt/fmt.c - Lines, their indentation and comments, and the check that the
 * program is still the same.
 */

#include "fmt/internal.h"

#include <string.h>

#include "types/types.h"

constexpr uint32_t STEP = 2;

/* What is open: the file, or a bracket. */
typedef struct frame_t {
    uint32_t outer; /* the indentation of the line it is closed on */
    uint32_t inner; /* and of the lines in it */
    uint32_t item;  /* the first token of the statement or element that is being read */
    bool body;      /* it holds statements or arms, not elements */
    bool group;     /* it holds one expression */
    bool fresh;     /* the next token starts an element */
} frame_t;

typedef struct layout_t {
    fmt_tokens_t f;
    fmt_text_t out;
    array_t(frame_t) frames;
    uint32_t *indents; /* for each token, the indentation of its line */
    uint32_t indent;   /* of the current line */
    uint32_t next;     /* the first token that is no newline, from the current one on */
    uint32_t breaks;   /* line ends since the last code or comment */
    bool open;         /* code or a comment is on the current line */
    bool after_opener; /* the last line with something on it ends in "(", "[", or "{" */
} layout_t;

static bool is_opener(token_kind_t kind) {
    return kind == TOK_LPAREN || kind == TOK_LBRACKET || kind == TOK_LBRACE;
}

static bool is_closer(token_kind_t kind) {
    return kind == TOK_RPAREN || kind == TOK_RBRACKET || kind == TOK_RBRACE;
}

static frame_t *top(layout_t *l) {
    return &l->frames.items[l->frames.len - 1];
}

/* Whether token `i` starts a statement, an arm, or an element. */
static bool starts_item(layout_t *l, uint32_t i) {
    return top(l)->body ? (l->f.roles[i].flags & ROLE_STARTS) != 0 : top(l)->fresh;
}

/* The indentation of a line that starts with token `i`, or of a comment above it. */
static uint32_t indent_of(layout_t *l, uint32_t i, bool comment) {
    token_kind_t kind = l->f.ast.tokens[i].kind;
    const frame_t *frame = top(l);
    if (kind == TOK_EOF) {
        return 0;
    }
    if (is_closer(kind)) {
        return comment ? frame->inner : frame->outer;
    }
    if (is_opener(kind) && l->f.roles[i].of != UINT32_MAX) {
        return l->indents[l->f.roles[i].of];
    }
    if (starts_item(l, i) || frame->group) {
        return frame->inner;
    }
    return l->indents[frame->item] + STEP;
}

static bool put(layout_t *l, str_t text) {
    return fmt_put(l->f.arena, &l->out, text);
}

/* Starts a line with token `i`, or with a comment above it. */
static bool open_line(layout_t *l, uint32_t i, bool comment) {
    bool blank = l->out.len != 0 && l->breaks > 1 && !l->after_opener &&
                 (comment || !is_closer(l->f.ast.tokens[i].kind));
    l->indent = indent_of(l, i, comment);
    l->open = true;
    l->breaks = 0;
    bool ok = !blank || put(l, STR("\n"));
    for (uint32_t n = 0; ok && n < l->indent; n++) {
        ok = put(l, STR(" "));
    }
    return ok;
}

/* Adds the comment before token `i`, a line end, to the current line or as its own. */
static bool add_comment(layout_t *l, uint32_t i) {
    str_t text = fmt_comment_before(&l->f, i);
    if (text.len == 0) {
        return true;
    }
    if (l->open) {
        return put(l, STR(" ")) && put(l, text);
    }
    if (l->next <= i) {
        l->next = i;
        while (l->f.ast.tokens[l->next].kind == TOK_NEWLINE) {
            l->next++;
        }
    }
    if (!open_line(l, l->next, true)) {
        return false;
    }
    l->after_opener = false;
    return put(l, text);
}

static bool add_token(layout_t *l, uint32_t i) {
    const fmt_tokens_t *f = &l->f;
    token_kind_t kind = f->ast.tokens[i].kind;
    fmt_role_t role = f->roles[i];
    if (l->open ? fmt_needs_space(f, i) && !put(l, STR(" ")) : !open_line(l, i, false)) {
        return false;
    }
    if (!fmt_put_token(f, i, &l->out)) {
        return false;
    }
    l->indents[i] = l->indent;
    l->after_opener = is_opener(kind);
    if (is_closer(kind)) {
        l->frames.len--;
        return true;
    }
    if (starts_item(l, i)) {
        top(l)->item = i;
        top(l)->fresh = false;
    }
    if (kind == TOK_COMMA) {
        top(l)->fresh = true;
    }
    if (!is_opener(kind)) {
        return true;
    }
    uint32_t outer = role.of != UINT32_MAX ? l->indents[role.of] : l->indent;
    frame_t frame = {
        .outer = outer,
        .inner = outer + STEP,
        .body = (role.flags & ROLE_BODY) != 0,
        .group = (role.flags & ROLE_GROUP) != 0,
        .fresh = true,
    };
    return array_push(f->arena, &l->frames, frame);
}

static bool lay_out(layout_t *l) {
    frame_t file = {.body = true};
    l->indents = arena_alloc_zeroed(l->f.arena, l->f.ast.ntokens * sizeof *l->indents);
    if (l->indents == nullptr || !array_push(l->f.arena, &l->frames, file)) {
        return false;
    }
    for (uint32_t i = 0; i < l->f.ast.ntokens; i++) {
        token_kind_t kind = l->f.ast.tokens[i].kind;
        if (kind != TOK_NEWLINE && kind != TOK_EOF) {
            if (!add_token(l, i)) {
                return false;
            }
            continue;
        }
        if (!add_comment(l, i) || (l->open && !put(l, STR("\n")))) {
            return false;
        }
        l->breaks++;
        l->open = false;
    }
    return true;
}

static bool is_string(token_kind_t kind) {
    return kind == TOK_STRING || kind == TOK_BYTES || kind == TOK_LOCATOR;
}

/* Whether two strings, which are the nodes `id`, have the same text and expressions in it. */
static bool same_string(const fmt_tokens_t *a, const fmt_tokens_t *b, node_id_t id) {
    str_interp_piece_array_t left = {};
    str_interp_piece_array_t right = {};
    if (type_scan_interp(a->arena, &a->ast, id, &left, nullptr, nullptr, nullptr) != INTERP_OK ||
        type_scan_interp(b->arena, &b->ast, id, &right, nullptr, nullptr, nullptr) != INTERP_OK ||
        left.len != right.len) {
        return false;
    }
    for (size_t i = 0; i < left.len; i++) {
        const str_interp_piece_t *x = &left.items[i];
        const str_interp_piece_t *y = &right.items[i];
        if (x->is_hole != y->is_hole ||
            (!str_eq(x->text, y->text) &&
             (!x->is_hole || !fmt_same_program(a->arena, x->text, y->text)))) {
            return false;
        }
    }
    return true;
}

static bool same_tree(const ast_t *a, const ast_t *b) {
    if (a->nodes.len != b->nodes.len || a->nkids != b->nkids ||
        memcmp(a->kids, b->kids, a->nkids * sizeof *a->kids) != 0) {
        return false;
    }
    for (size_t i = 0; i < a->nodes.len; i++) {
        const ast_node_t *x = &a->nodes.items[i];
        const ast_node_t *y = &b->nodes.items[i];
        if (x->kind != y->kind || x->op != y->op || x->flags != y->flags || x->a != y->a ||
            x->b != y->b || x->c != y->c || x->kids != y->kids) {
            return false;
        }
    }
    return true;
}

/*
 * Every line with something on it: its tokens, a space after each, and its
 * comment. Strings are left out, since expressions in them may differ in spaces.
 */
static bool put_content(const fmt_tokens_t *f, fmt_text_t *out) {
    size_t line = 0;
    for (uint32_t i = 0; i < f->ast.ntokens; i++) {
        token_kind_t kind = f->ast.tokens[i].kind;
        str_t text = fmt_comment_before(f, i);
        if (kind != TOK_NEWLINE && kind != TOK_EOF) {
            text = ast_token_text(&f->ast, i);
            text = is_string(kind) ? STR("") : text;
            if (!fmt_put(f->arena, out, text) || !fmt_put(f->arena, out, STR(" "))) {
                return false;
            }
            continue;
        }
        if (!fmt_put(f->arena, out, text)) {
            return false;
        }
        if (out->len > line && !fmt_put(f->arena, out, STR("\n"))) {
            return false;
        }
        line = out->len;
    }
    return true;
}

bool fmt_same_program(arena_t *arena, str_t a, str_t b) {
    diag_array_t diags = {};
    fmt_tokens_t x;
    fmt_tokens_t y;
    fmt_text_t left = {};
    fmt_text_t right = {};
    if (fmt_read(arena, a, &diags, &x) != FMT_OK || fmt_read(arena, b, &diags, &y) != FMT_OK ||
        !put_content(&x, &left) || !put_content(&y, &right) || left.len != right.len ||
        (left.len != 0 && memcmp(left.items, right.items, left.len) != 0) ||
        !same_tree(&x.ast, &y.ast)) {
        return false;
    }
    for (size_t id = 0; id < x.ast.nodes.len; id++) {
        const ast_node_t *n = &x.ast.nodes.items[id];
        bool string = n->kind == AST_STRING || n->kind == AST_BYTES || n->kind == AST_LOCATOR;
        if (string && !str_eq(ast_node_text(&x.ast, (node_id_t)id),
                              ast_node_text(&y.ast, (node_id_t)id)) &&
            !same_string(&x, &y, (node_id_t)id)) {
            return false;
        }
    }
    return true;
}

fmt_status_t fmt_source(arena_t *arena, str_t src, diag_array_t *diags, str_t *out) {
    layout_t l = {};
    fmt_status_t status = fmt_read(arena, src, diags, &l.f);
    if (status != FMT_OK) {
        return status;
    }
    if (!lay_out(&l)) {
        return FMT_OOM;
    }
    *out = l.out.len == 0 ? STR("") : (str_t){.ptr = l.out.items, .len = l.out.len};
    return fmt_same_program(arena, src, *out) ? FMT_OK : FMT_UNSAFE;
}
