/*
 * syntax/textmate.c - Compiler-driven TextMate grammar (.tmLanguage.json) generator.
 *
 * Emits a self-contained Oniguruma-compatible TextMate grammar (`source.axon`)
 * built directly from the shared lexical/syntactic tables in `syntax/spec.h`
 * and `syntax/lexer.h`. Every token kind in `AXON_TOKEN_KINDS` is classified by
 * an exhaustive switch (no `default:` label), and every statement leader in
 * `AXON_STMT_LEADERS` is verified at compile time so grammar changes in the
 * compiler cannot silently drift out of sync with `axon syntax`.
 */

#include "syntax/textmate.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "base/array.h"
#include "syntax/lexer.h"
#include "syntax/spec.h"

static const char TM_SCHEMA_URL[] =
    "https://raw.githubusercontent.com/martinring/tmlanguage/master/tmlanguage.json";

static const char IDENT_PAT[] = "[A-Za-z][A-Za-z0-9_]*|_[A-Za-z0-9_]+";

/* ---- Compile-time token classification ---- */

typedef enum : uint8_t {
    TM_TOK_SKIP,        /* EOF, ERROR, NEWLINE */
    TM_TOK_OP_CMP,      /* ===, !==, ==, !=, <=, >=, <, > */
    TM_TOK_OP_LOGIC,    /* ||, &&, ! */
    TM_TOK_OP_RANGE,    /* .. */
    TM_TOK_OP_BITWISE,  /* <<, >>, |, ^, &, ~ */
    TM_TOK_OP_ARITH,    /* +, -, *, /, % */
    TM_TOK_OP_ASSIGN,   /* = */
    TM_TOK_PUNCT,       /* ., ,, :, (, ), {, }, [, ] */
    TM_TOK_LEADER_ONLY, /* $, #, @, ?, \ */
    TM_TOK_LITERAL,     /* IDENT, FALSE, NUMBER, DURATION, STRING, BYTES, LOCATOR */
} tm_tok_class_t;

/*
 * Exhaustive classification of every token_kind_t. No `default:` label: adding
 * a token to AXON_TOKEN_KINDS fails compilation (-Wswitch -Werror) until it is
 * classified here.
 */
static tm_tok_class_t classify_token(token_kind_t kind) {
    switch (kind) {
    case TOK_EOF:
    case TOK_ERROR:
    case TOK_NEWLINE:
    case TOK_KIND_COUNT:
        return TM_TOK_SKIP;
    case TOK_BANG_EQ_EQ:
    case TOK_EQ_EQ_EQ:
    case TOK_EQ_EQ:
    case TOK_BANG_EQ:
    case TOK_LT_EQ:
    case TOK_GT_EQ:
    case TOK_LT:
    case TOK_GT:
        return TM_TOK_OP_CMP;
    case TOK_PIPE_PIPE:
    case TOK_AMP_AMP:
    case TOK_BANG:
        return TM_TOK_OP_LOGIC;
    case TOK_DOT_DOT:
        return TM_TOK_OP_RANGE;
    case TOK_LT_LT:
    case TOK_GT_GT:
    case TOK_PIPE:
    case TOK_CARET:
    case TOK_AMP:
    case TOK_TILDE:
        return TM_TOK_OP_BITWISE;
    case TOK_PLUS:
    case TOK_MINUS:
    case TOK_STAR:
    case TOK_SLASH:
    case TOK_PERCENT:
        return TM_TOK_OP_ARITH;
    case TOK_EQ:
        return TM_TOK_OP_ASSIGN;
    case TOK_DOT:
    case TOK_COMMA:
    case TOK_COLON:
    case TOK_LPAREN:
    case TOK_RPAREN:
    case TOK_LBRACE:
    case TOK_RBRACE:
    case TOK_LBRACKET:
    case TOK_RBRACKET:
        return TM_TOK_PUNCT;
    case TOK_DOLLAR:
    case TOK_HASH:
    case TOK_AT:
    case TOK_QUESTION:
    case TOK_BACKSLASH:
        return TM_TOK_LEADER_ONLY;
    case TOK_IDENT:
    case TOK_FALSE:
    case TOK_NUMBER:
    case TOK_DURATION:
    case TOK_STRING:
    case TOK_BYTES:
    case TOK_LOCATOR:
        return TM_TOK_LITERAL;
    }
    return TM_TOK_SKIP;
}

static char token_short_char(token_kind_t kind) {
    switch (kind) {
#define AXON_SHORT_CHAR(ch, k) \
    case TOK_##k:            \
        return (ch);
        AXON_SHORT_OPERATORS(AXON_SHORT_CHAR)
#undef AXON_SHORT_CHAR
    default:
        return '\0';
    }
}

/* Compile-time check that every statement leader in AXON_STMT_LEADERS is handled. */
#define TM_BIT(k) (1ull << (TOK_##k))
#define TM_SIMPLE_LEADERS(X)                                                                  \
    X(DOLLAR, "storage.type.binding.axon")       X(TILDE, "storage.type.mutable.axon")            \
    X(HASH, "storage.type.constant.axon")        X(QUESTION, "keyword.control.conditional.axon")  \
    X(COLON, "keyword.control.conditional.axon") X(STAR, "keyword.control.loop.axon")             \
    X(CARET, "keyword.control.return.axon")      X(BANG, "keyword.control.return.error.axon")     \
    X(PLUS, "keyword.control.spawn.axon")        X(MINUS, "keyword.control.join.axon")            \
    X(AMP, "keyword.control.effect.axon")        X(BACKSLASH, "keyword.control.export.axon")

static constexpr uint64_t SPEC_STMT_LEADER_BITS = 0
#define TM_SPEC_LEADER(k) | TM_BIT(k)
    AXON_STMT_LEADERS(TM_SPEC_LEADER)
#undef TM_SPEC_LEADER
    ;

static constexpr uint64_t HANDLED_STMT_LEADER_BITS =
    TM_BIT(SLASH) | TM_BIT(PERCENT) | TM_BIT(AT) | TM_BIT(PIPE) | TM_BIT(LT) | TM_BIT(GT)
#define TM_SIMPLE_BIT(k, scope) | TM_BIT(k)
    TM_SIMPLE_LEADERS(TM_SIMPLE_BIT)
#undef TM_SIMPLE_BIT
    ;

static_assert(HANDLED_STMT_LEADER_BITS == SPEC_STMT_LEADER_BITS,
              "textmate.c must handle every statement leader in AXON_STMT_LEADERS");

/* ---- Arena-backed regex builder ---- */

typedef array_t(char) tm_buf_t;

static bool buf_char(arena_t *arena, tm_buf_t *b, char c) {
    return array_push(arena, b, c);
}

static bool buf_str(arena_t *arena, tm_buf_t *b, const char *s) {
    for (size_t i = 0; s[i] != '\0'; i++) {
        if (!array_push(arena, b, s[i])) {
            return false;
        }
    }
    return true;
}

/* Appends `s` escaped for literal matching in Oniguruma regexes (outside `[...]`). */
static bool buf_regex_lit(arena_t *arena, tm_buf_t *b, const char *s) {
    for (size_t i = 0; s[i] != '\0'; i++) {
        if (strchr("\\.+*?[^]$(){}|", (unsigned char)s[i]) != nullptr) {
            if (!buf_char(arena, b, '\\')) {
                return false;
            }
        }
        if (!buf_char(arena, b, s[i])) {
            return false;
        }
    }
    return true;
}

/* Appends `c` escaped for inclusion inside an Oniguruma `[...]` character class. */
static bool buf_class_char(arena_t *arena, tm_buf_t *b, char c) {
    if (c == '\\' || c == ']' || c == '[' || c == '-' || c == '^') {
        if (!buf_char(arena, b, '\\')) {
            return false;
        }
    }
    return buf_char(arena, b, c);
}

static const char *buf_finish(arena_t *arena, tm_buf_t *b) {
    if (!buf_char(arena, b, '\0')) {
        return nullptr;
    }
    return b->items;
}

/* ---- Dynamic pattern builders from syntax/spec.h ---- */

static const char *build_op_regex(arena_t *arena, tm_tok_class_t cls, bool want_long) {
    tm_buf_t b = {};
    bool first = true;
    if (want_long) {
        static const struct {
            const char *text;
            token_kind_t kind;
        } longs[] = {
#define AXON_L(text, kind) {text, TOK_##kind},
            AXON_LONG_OPERATORS(AXON_L)
#undef AXON_L
        };
        for (size_t i = 0; i < sizeof longs / sizeof longs[0]; i++) {
            if (classify_token(longs[i].kind) != cls) {
                continue;
            }
            if (!first && !buf_char(arena, &b, '|')) {
                return nullptr;
            }
            if (!buf_regex_lit(arena, &b, longs[i].text)) {
                return nullptr;
            }
            first = false;
        }
    } else {
        static const struct {
            char ch;
            token_kind_t kind;
        } shorts[] = {
#define AXON_S(ch, kind) {(ch), TOK_##kind},
            AXON_SHORT_OPERATORS(AXON_S)
#undef AXON_S
        };
        for (size_t i = 0; i < sizeof shorts / sizeof shorts[0]; i++) {
            if (classify_token(shorts[i].kind) != cls) {
                continue;
            }
            if (!first && !buf_char(arena, &b, '|')) {
                return nullptr;
            }
            char lit[2] = {shorts[i].ch, '\0'};
            if (!buf_regex_lit(arena, &b, lit)) {
                return nullptr;
            }
            first = false;
        }
    }
    if (first) {
        return "";
    }
    return buf_finish(arena, &b);
}

static const char *build_width_tags_regex(arena_t *arena) {
    static const char *const widths[] = {
#define AXON_W(name, ty) name,
        AXON_WIDTH_TAGS(AXON_W)
#undef AXON_W
    };
    tm_buf_t b = {};
    if (!buf_str(arena, &b, "(<)(")) {
        return nullptr;
    }
    for (size_t i = 0; i < sizeof widths / sizeof widths[0]; i++) {
        if (i > 0 && !buf_char(arena, &b, '|')) {
            return nullptr;
        }
        if (!buf_regex_lit(arena, &b, widths[i])) {
            return nullptr;
        }
    }
    if (!buf_str(arena, &b, ")(>)")) {
        return nullptr;
    }
    return buf_finish(arena, &b);
}

static const char *build_duration_regex(arena_t *arena) {
    static const char *const units2[] = {
#define AXON_U2(u) u,
        AXON_DURATION_UNITS_2(AXON_U2)
#undef AXON_U2
    };
    static const char *const units1[] = {
#define AXON_U1(u) u,
        AXON_DURATION_UNITS_1(AXON_U1)
#undef AXON_U1
    };
    tm_buf_t b = {};
    if (!buf_str(arena, &b,
                 "(?<![A-Za-z0-9_])(0[xX][0-9A-Fa-f_]*|0[bB][01_]*|[0-9][0-9_]*)(")) {
        return nullptr;
    }
    for (size_t i = 0; i < sizeof units2 / sizeof units2[0]; i++) {
        if (i > 0 && !buf_char(arena, &b, '|')) {
            return nullptr;
        }
        if (!buf_regex_lit(arena, &b, units2[i])) {
            return nullptr;
        }
    }
    if (!buf_str(arena, &b, "|(?:")) {
        return nullptr;
    }
    for (size_t i = 0; i < sizeof units1 / sizeof units1[0]; i++) {
        if (i > 0 && !buf_char(arena, &b, '|')) {
            return nullptr;
        }
        if (!buf_regex_lit(arena, &b, units1[i])) {
            return nullptr;
        }
    }
    if (!buf_str(arena, &b, ")(?![A-Za-z0-9_]))")) {
        return nullptr;
    }
    return buf_finish(arena, &b);
}

static const char *build_rich_escape_regex(arena_t *arena) {
    const char *escapes = AXON_RICH_SIMPLE_ESCAPES;
    tm_buf_t b = {};
    if (!buf_str(arena, &b, "\\\\(?:[")) {
        return nullptr;
    }
    for (size_t i = 0; escapes[i] != '\0'; i++) {
        if (!buf_class_char(arena, &b, escapes[i])) {
            return nullptr;
        }
    }
    if (!buf_str(arena, &b, "]|[xX][0-9A-Fa-f]{2})")) {
        return nullptr;
    }
    return buf_finish(arena, &b);
}

static const char *build_contracts_regex(arena_t *arena) {
    static const token_kind_t leaders[] = {
#define AXON_C(k) TOK_##k,
        AXON_CONTRACT_LEADERS(AXON_C)
#undef AXON_C
    };
    tm_buf_t b = {};
    if (!buf_str(arena, &b, "(?<=\\[|,)[ \\t]*([")) {
        return nullptr;
    }
    for (size_t i = 0; i < sizeof leaders / sizeof leaders[0]; i++) {
        char ch = token_short_char(leaders[i]);
        if (ch == '\0' || !buf_class_char(arena, &b, ch)) {
            return nullptr;
        }
    }
    if (!buf_str(arena, &b, "])(?=[ \\t])")) {
        return nullptr;
    }
    return buf_finish(arena, &b);
}

static const char *build_simple_leader_regex(arena_t *arena, token_kind_t kind) {
    char ch = token_short_char(kind);
    if (ch == '\0') {
        return nullptr;
    }
    char lit[2] = {ch, '\0'};
    tm_buf_t b = {};
    if (!buf_str(arena, &b, "^([ \\t]*)(") || !buf_regex_lit(arena, &b, lit) ||
        !buf_str(arena, &b, ")(?=[ \\t]|$)")) {
        return nullptr;
    }
    return buf_finish(arena, &b);
}

static const char *build_prefixed_begin_regex(arena_t *arena, char prefix, char quote) {
    char p[2] = {prefix, '\0'};
    char q[2] = {quote, '\0'};
    tm_buf_t b = {};
    if (!buf_str(arena, &b, "(?<![A-Za-z0-9_])(") || !buf_regex_lit(arena, &b, p) ||
        !buf_str(arena, &b, ")(") || !buf_regex_lit(arena, &b, q) || !buf_char(arena, &b, ')')) {
        return nullptr;
    }
    return buf_finish(arena, &b);
}

static const char *build_scope_name(arena_t *arena, const char *base, const char *mid,
                                    const char *tail) {
    tm_buf_t b = {};
    if (!buf_str(arena, &b, base) || !buf_str(arena, &b, mid) || !buf_str(arena, &b, tail)) {
        return nullptr;
    }
    return buf_finish(arena, &b);
}

static const char *build_ident_wrapped(arena_t *arena, const char *prefix, const char *suffix) {
    tm_buf_t b = {};
    if (!buf_str(arena, &b, prefix) || !buf_str(arena, &b, IDENT_PAT) ||
        !buf_str(arena, &b, suffix)) {
        return nullptr;
    }
    return buf_finish(arena, &b);
}

/* ---- Structured JSON writer ---- */

static constexpr int MAX_JSON_DEPTH = 16;

typedef struct tm_writer_t {
    arena_t *arena;
    FILE *out;
    int depth;
    bool has_item[MAX_JSON_DEPTH];
    bool err;
} tm_writer_t;

static void w_putc(tm_writer_t *w, char c) {
    if (!w->err && fputc((unsigned char)c, w->out) == EOF) {
        w->err = true;
    }
}

static void w_puts(tm_writer_t *w, const char *s) {
    if (!w->err && fputs(s, w->out) == EOF) {
        w->err = true;
    }
}

static void w_indent(tm_writer_t *w, int depth) {
    for (int i = 0; i < depth * 2; i++) {
        w_putc(w, ' ');
    }
}

static void w_json_str(tm_writer_t *w, const char *s) {
    if (s == nullptr) {
        w->err = true;
        return;
    }
    w_putc(w, '"');
    for (size_t i = 0; !w->err && s[i] != '\0'; i++) {
        unsigned char c = (unsigned char)s[i];
        switch (c) {
        case '"':
            w_puts(w, "\\\"");
            break;
        case '\\':
            w_puts(w, "\\\\");
            break;
        case '\b':
            w_puts(w, "\\b");
            break;
        case '\f':
            w_puts(w, "\\f");
            break;
        case '\n':
            w_puts(w, "\\n");
            break;
        case '\r':
            w_puts(w, "\\r");
            break;
        case '\t':
            w_puts(w, "\\t");
            break;
        default:
            if (c < 0x20) {
                char esc[7];
                snprintf(esc, sizeof esc, "\\u%04x", c);
                w_puts(w, esc);
            } else {
                w_putc(w, (char)c);
            }
            break;
        }
    }
    w_putc(w, '"');
}

static void w_sep(tm_writer_t *w) {
    if (w->depth <= 0 || w->depth >= MAX_JSON_DEPTH) {
        w->err = true;
        return;
    }
    if (w->has_item[w->depth]) {
        w_puts(w, ",\n");
    } else {
        w_putc(w, '\n');
        w->has_item[w->depth] = true;
    }
    w_indent(w, w->depth);
}

static void w_obj_begin(tm_writer_t *w) {
    if (w->depth + 1 >= MAX_JSON_DEPTH) {
        w->err = true;
        return;
    }
    w_putc(w, '{');
    w->depth++;
    w->has_item[w->depth] = false;
}

static void w_obj_end(tm_writer_t *w) {
    if (w->depth <= 0) {
        w->err = true;
        return;
    }
    bool had = w->has_item[w->depth];
    w->depth--;
    if (had) {
        w_putc(w, '\n');
        w_indent(w, w->depth);
    }
    w_putc(w, '}');
}

static void w_arr_begin(tm_writer_t *w) {
    if (w->depth + 1 >= MAX_JSON_DEPTH) {
        w->err = true;
        return;
    }
    w_putc(w, '[');
    w->depth++;
    w->has_item[w->depth] = false;
}

static void w_arr_end(tm_writer_t *w) {
    if (w->depth <= 0) {
        w->err = true;
        return;
    }
    bool had = w->has_item[w->depth];
    w->depth--;
    if (had) {
        w_putc(w, '\n');
        w_indent(w, w->depth);
    }
    w_putc(w, ']');
}

static void w_key(tm_writer_t *w, const char *key) {
    w_sep(w);
    w_json_str(w, key);
    w_puts(w, ": ");
}

static void w_kv_str(tm_writer_t *w, const char *key, const char *val) {
    w_key(w, key);
    w_json_str(w, val);
}

static void w_arr_str(tm_writer_t *w, const char *val) {
    w_sep(w);
    w_json_str(w, val);
}

static void w_arr_obj_begin(tm_writer_t *w) {
    w_sep(w);
    w_obj_begin(w);
}

static void w_include(tm_writer_t *w, const char *ref) {
    w_arr_obj_begin(w);
    w_kv_str(w, "include", ref);
    w_obj_end(w);
}

static void w_match(tm_writer_t *w, const char *name, const char *pattern) {
    w_arr_obj_begin(w);
    w_kv_str(w, "name", name);
    w_kv_str(w, "match", pattern);
    w_obj_end(w);
}

static void w_cap(tm_writer_t *w, const char *group, const char *scope) {
    w_key(w, group);
    w_obj_begin(w);
    w_kv_str(w, "name", scope);
    w_obj_end(w);
}

static void w_repo_patterns_begin(tm_writer_t *w, const char *name) {
    w_key(w, name);
    w_obj_begin(w);
    w_key(w, "patterns");
    w_arr_begin(w);
}

static void w_repo_patterns_end(tm_writer_t *w) {
    w_arr_end(w);
    w_obj_end(w);
}

/* ---- Grammar sections ---- */

static void emit_comments(tm_writer_t *w) {
    w_repo_patterns_begin(w, "comments");
    w_arr_obj_begin(w);
    w_kv_str(w, "name", "comment.line.semicolon.axon");
    w_kv_str(w, "match", "(;).*$");
    w_key(w, "captures");
    w_obj_begin(w);
    w_cap(w, "1", "punctuation.definition.comment.axon");
    w_obj_end(w);
    w_obj_end(w);
    w_repo_patterns_end(w);
}

static void emit_statements(tm_writer_t *w) {
    w_repo_patterns_begin(w, "statements");

    /* `/` import line: `/ std/io`, `/ ./math`, `/ github.com/user/repo`. */
    w_arr_obj_begin(w);
    w_kv_str(w, "name", "meta.import.axon");
    w_kv_str(w, "begin", "^([ \\t]*)(/)(?=[ \\t])");
    w_key(w, "beginCaptures");
    w_obj_begin(w);
    w_cap(w, "2", "keyword.control.import.axon");
    w_obj_end(w);
    w_kv_str(w, "end", "(?=;|$)");
    w_key(w, "patterns");
    w_arr_begin(w);
    w_match(w, "punctuation.separator.path.axon", "\\.\\.|\\.|/");
    w_match(w, "entity.name.namespace.axon", IDENT_PAT);
    w_arr_end(w);
    w_obj_end(w);

    /* `% name(a, b)` open shape declaration. */
    w_arr_obj_begin(w);
    w_kv_str(w, "begin", build_ident_wrapped(w->arena, "^([ \\t]*)(%)([ \\t]+)(", ")(\\()"));
    w_key(w, "beginCaptures");
    w_obj_begin(w);
    w_cap(w, "2", "storage.type.shape.axon");
    w_cap(w, "4", "entity.name.type.shape.axon");
    w_cap(w, "5", "punctuation.section.parens.begin.axon");
    w_obj_end(w);
    w_kv_str(w, "end", "(\\))|(?=$)");
    w_key(w, "endCaptures");
    w_obj_begin(w);
    w_cap(w, "1", "punctuation.section.parens.end.axon");
    w_obj_end(w);
    w_key(w, "patterns");
    w_arr_begin(w);
    w_match(w, "variable.parameter.type.axon", IDENT_PAT);
    w_match(w, "punctuation.separator.comma.axon", ",");
    w_arr_end(w);
    w_obj_end(w);

    /* `% name` shape declaration or shape match arm. */
    w_arr_obj_begin(w);
    w_kv_str(w, "match", build_ident_wrapped(w->arena, "^([ \\t]*)(%)([ \\t]+)(", ")"));
    w_key(w, "captures");
    w_obj_begin(w);
    w_cap(w, "2", "storage.type.shape.axon");
    w_cap(w, "4", "entity.name.type.shape.axon");
    w_obj_end(w);
    w_obj_end(w);

    /* `@ name` shape extension block. */
    w_arr_obj_begin(w);
    w_kv_str(w, "match", build_ident_wrapped(w->arena, "^([ \\t]*)(@)([ \\t]+)(", ")"));
    w_key(w, "captures");
    w_obj_begin(w);
    w_cap(w, "2", "storage.type.extension.axon");
    w_cap(w, "4", "entity.name.type.shape.axon");
    w_obj_end(w);
    w_obj_end(w);

    /* `$ name = (params) {` or `$ name = (params) [? ...]` function binding. */
    w_arr_obj_begin(w);
    w_kv_str(w, "match",
             build_ident_wrapped(
                 w->arena, "^([ \\t]*)(\\$)([ \\t]+)(",
                 ")([ \\t]*)(=)(?=[ \\t]*\\([A-Za-z0-9_, \\t]*\\)[ \\t]*(?:\\{|\\[[ \\t]*(?:[?^!]|$)))"));
    w_key(w, "captures");
    w_obj_begin(w);
    w_cap(w, "2", "storage.type.binding.axon");
    w_cap(w, "4", "entity.name.function.axon");
    w_cap(w, "6", "keyword.operator.assignment.axon");
    w_obj_end(w);
    w_obj_end(w);

    /* `# CONST` compile-time constant binding. */
    w_arr_obj_begin(w);
    w_kv_str(w, "match", build_ident_wrapped(w->arena, "^([ \\t]*)(#)([ \\t]+)(", ")"));
    w_key(w, "captures");
    w_obj_begin(w);
    w_cap(w, "2", "storage.type.constant.axon");
    w_cap(w, "4", "variable.other.constant.axon");
    w_obj_end(w);
    w_obj_end(w);

    /* `* name: iterable` for-in loop header. */
    w_arr_obj_begin(w);
    w_kv_str(w, "match", build_ident_wrapped(w->arena, "^([ \\t]*)(\\*)([ \\t]+)(", ")([ \\t]*)(:)"));
    w_key(w, "captures");
    w_obj_begin(w);
    w_cap(w, "2", "keyword.control.loop.axon");
    w_cap(w, "4", "variable.other.axon");
    w_cap(w, "6", "punctuation.separator.colon.axon");
    w_obj_end(w);
    w_obj_end(w);

    /* `| {` boolean-true match arm, standalone `|`, and general `| expr {` match. */
    w_arr_obj_begin(w);
    w_kv_str(w, "match", "^([ \\t]*)(\\|)(?=[ \\t]+\\{[ \\t]*(?:;|$))");
    w_key(w, "captures");
    w_obj_begin(w);
    w_cap(w, "2", "constant.language.boolean.true.axon");
    w_obj_end(w);
    w_obj_end(w);

    w_arr_obj_begin(w);
    w_kv_str(w, "match", "^([ \\t]*)(\\|)(?=[ \\t]*(?:;|$))");
    w_key(w, "captures");
    w_obj_begin(w);
    w_cap(w, "2", "constant.language.boolean.true.axon");
    w_obj_end(w);
    w_obj_end(w);

    w_arr_obj_begin(w);
    w_kv_str(w, "match", "^([ \\t]*)(\\|)(?=[ \\t])");
    w_key(w, "captures");
    w_obj_begin(w);
    w_cap(w, "2", "keyword.control.match.axon");
    w_obj_end(w);
    w_obj_end(w);

    /* Standalone `<` (break) and `>` (continue): never steal `<i32> 7`. */
    w_arr_obj_begin(w);
    w_kv_str(w, "match", "^([ \\t]*)(<)(?=[ \\t]*(?:;|$))");
    w_key(w, "captures");
    w_obj_begin(w);
    w_cap(w, "2", "keyword.control.flow.break.axon");
    w_obj_end(w);
    w_obj_end(w);

    w_arr_obj_begin(w);
    w_kv_str(w, "match", "^([ \\t]*)(>)(?=[ \\t]*(?:;|$))");
    w_key(w, "captures");
    w_obj_begin(w);
    w_cap(w, "2", "keyword.control.flow.continue.axon");
    w_obj_end(w);
    w_obj_end(w);

    /* Remaining line-start leaders driven from AXON_SHORT_OPERATORS via TM_SIMPLE_LEADERS. */
    static const struct {
        token_kind_t kind;
        const char *scope;
    } simple_leaders[] = {
#define TM_SIMPLE_ROW(k, scope) {TOK_##k, scope},
        TM_SIMPLE_LEADERS(TM_SIMPLE_ROW)
#undef TM_SIMPLE_ROW
    };
    for (size_t i = 0; i < sizeof simple_leaders / sizeof simple_leaders[0]; i++) {
        w_arr_obj_begin(w);
        w_kv_str(w, "match", build_simple_leader_regex(w->arena, simple_leaders[i].kind));
        w_key(w, "captures");
        w_obj_begin(w);
        w_cap(w, "2", simple_leaders[i].scope);
        w_obj_end(w);
        w_obj_end(w);
    }

    w_repo_patterns_end(w);
}

static void emit_strings(tm_writer_t *w) {
    static const struct {
        char prefix;
        const char *scope;
    } prefixes[] = {
#define AXON_P(ch, kind, scope) {(ch), scope},
        AXON_STRING_PREFIXES(AXON_P)
#undef AXON_P
    };

    /* Pure single-quoted strings (`b'...'`, `p'...'`, `'...'`): raw, no escapes. */
    w_repo_patterns_begin(w, "strings-pure");
    for (size_t i = 0; i < sizeof prefixes / sizeof prefixes[0]; i++) {
        w_arr_obj_begin(w);
        w_kv_str(w, "name",
                 build_scope_name(w->arena, "string.quoted.single.", prefixes[i].scope, ".axon"));
        w_kv_str(w, "begin", build_prefixed_begin_regex(w->arena, prefixes[i].prefix, '\''));
        w_key(w, "beginCaptures");
        w_obj_begin(w);
        w_cap(w, "1", "storage.type.string.axon");
        w_cap(w, "2", "punctuation.definition.string.begin.axon");
        w_obj_end(w);
        w_kv_str(w, "end", "(')|(?=$)");
        w_key(w, "endCaptures");
        w_obj_begin(w);
        w_cap(w, "1", "punctuation.definition.string.end.axon");
        w_obj_end(w);
        w_obj_end(w);
    }
    w_arr_obj_begin(w);
    w_kv_str(w, "name", "string.quoted.single.axon");
    w_kv_str(w, "begin", "'");
    w_key(w, "beginCaptures");
    w_obj_begin(w);
    w_cap(w, "0", "punctuation.definition.string.begin.axon");
    w_obj_end(w);
    w_kv_str(w, "end", "(')|(?=$)");
    w_key(w, "endCaptures");
    w_obj_begin(w);
    w_cap(w, "1", "punctuation.definition.string.end.axon");
    w_obj_end(w);
    w_obj_end(w);
    w_repo_patterns_end(w);

    /* Rich double-quoted strings (`b"..."`, `p"..."`, `"..."`): escapes + `{expr}`. */
    w_repo_patterns_begin(w, "strings-rich");
    for (size_t i = 0; i < sizeof prefixes / sizeof prefixes[0]; i++) {
        w_arr_obj_begin(w);
        w_kv_str(w, "name",
                 build_scope_name(w->arena, "string.quoted.double.", prefixes[i].scope, ".axon"));
        w_kv_str(w, "begin", build_prefixed_begin_regex(w->arena, prefixes[i].prefix, '"'));
        w_key(w, "beginCaptures");
        w_obj_begin(w);
        w_cap(w, "1", "storage.type.string.axon");
        w_cap(w, "2", "punctuation.definition.string.begin.axon");
        w_obj_end(w);
        w_kv_str(w, "end", "(\")|(?=$)");
        w_key(w, "endCaptures");
        w_obj_begin(w);
        w_cap(w, "1", "punctuation.definition.string.end.axon");
        w_obj_end(w);
        w_key(w, "patterns");
        w_arr_begin(w);
        w_include(w, "#string-rich-escapes");
        w_include(w, "#string-interpolation");
        w_arr_end(w);
        w_obj_end(w);
    }
    w_arr_obj_begin(w);
    w_kv_str(w, "name", "string.quoted.double.axon");
    w_kv_str(w, "begin", "\"");
    w_key(w, "beginCaptures");
    w_obj_begin(w);
    w_cap(w, "0", "punctuation.definition.string.begin.axon");
    w_obj_end(w);
    w_kv_str(w, "end", "(\")|(?=$)");
    w_key(w, "endCaptures");
    w_obj_begin(w);
    w_cap(w, "1", "punctuation.definition.string.end.axon");
    w_obj_end(w);
    w_key(w, "patterns");
    w_arr_begin(w);
    w_include(w, "#string-rich-escapes");
    w_include(w, "#string-interpolation");
    w_arr_end(w);
    w_obj_end(w);
    w_repo_patterns_end(w);

    /* Escapes derived from AXON_RICH_SIMPLE_ESCAPES + `\xHH`. */
    w_repo_patterns_begin(w, "string-rich-escapes");
    w_match(w, "constant.character.escape.axon", build_rich_escape_regex(w->arena));
    w_match(w, "invalid.illegal.escape.axon", "\\\\.");
    w_repo_patterns_end(w);

    /* Interpolation `{expr}` inside rich strings, with nested `{ ... }` tracking. */
    w_repo_patterns_begin(w, "string-interpolation");
    w_arr_obj_begin(w);
    w_kv_str(w, "name", "meta.embedded.line.axon");
    w_kv_str(w, "begin", "\\{");
    w_key(w, "beginCaptures");
    w_obj_begin(w);
    w_cap(w, "0", "punctuation.section.interpolation.begin.axon");
    w_obj_end(w);
    w_kv_str(w, "end", "(\\})|(?=$)");
    w_key(w, "endCaptures");
    w_obj_begin(w);
    w_cap(w, "1", "punctuation.section.interpolation.end.axon");
    w_obj_end(w);
    w_key(w, "patterns");
    w_arr_begin(w);
    w_include(w, "#interpolation-braces");
    w_include(w, "#expression");
    w_arr_end(w);
    w_obj_end(w);
    w_repo_patterns_end(w);

    w_repo_patterns_begin(w, "interpolation-braces");
    w_arr_obj_begin(w);
    w_kv_str(w, "begin", "\\{");
    w_key(w, "beginCaptures");
    w_obj_begin(w);
    w_cap(w, "0", "punctuation.section.braces.begin.axon");
    w_obj_end(w);
    w_kv_str(w, "end", "(\\})|(?=$)");
    w_key(w, "endCaptures");
    w_obj_begin(w);
    w_cap(w, "1", "punctuation.section.braces.end.axon");
    w_obj_end(w);
    w_key(w, "patterns");
    w_arr_begin(w);
    w_include(w, "#interpolation-braces");
    w_include(w, "#expression");
    w_arr_end(w);
    w_obj_end(w);
    w_repo_patterns_end(w);
}

static void emit_contracts(tm_writer_t *w) {
    w_repo_patterns_begin(w, "contracts");
    w_arr_obj_begin(w);
    w_kv_str(w, "match", build_contracts_regex(w->arena));
    w_key(w, "captures");
    w_obj_begin(w);
    w_cap(w, "1", "keyword.control.contract.axon");
    w_obj_end(w);
    w_obj_end(w);
    w_repo_patterns_end(w);
}

static void emit_width_tags(tm_writer_t *w) {
    w_repo_patterns_begin(w, "width-tags");
    w_arr_obj_begin(w);
    w_kv_str(w, "match", build_width_tags_regex(w->arena));
    w_key(w, "captures");
    w_obj_begin(w);
    w_cap(w, "1", "punctuation.definition.type.begin.axon");
    w_cap(w, "2", "storage.type.primitive.axon");
    w_cap(w, "3", "punctuation.definition.type.end.axon");
    w_obj_end(w);
    w_obj_end(w);
    w_repo_patterns_end(w);
}

static void emit_function_params(tm_writer_t *w) {
    w_repo_patterns_begin(w, "function-params");
    w_arr_obj_begin(w);
    w_kv_str(w, "begin",
             "(?<![A-Za-z0-9_)\\]])(\\()(?=[A-Za-z0-9_, \\t]*\\)[ \\t]*(?:\\{|\\[[ \\t]*(?:[?^!]|$)))");
    w_key(w, "beginCaptures");
    w_obj_begin(w);
    w_cap(w, "1", "punctuation.section.parens.begin.axon");
    w_obj_end(w);
    w_kv_str(w, "end", "(\\))|(?=$)");
    w_key(w, "endCaptures");
    w_obj_begin(w);
    w_cap(w, "1", "punctuation.section.parens.end.axon");
    w_obj_end(w);
    w_key(w, "patterns");
    w_arr_begin(w);
    w_match(w, "variable.parameter.axon", IDENT_PAT);
    w_match(w, "punctuation.separator.comma.axon", ",");
    w_arr_end(w);
    w_obj_end(w);
    w_repo_patterns_end(w);
}

static void emit_numbers(tm_writer_t *w) {
    w_repo_patterns_begin(w, "numbers");

    /* Tuple index projection `.0` / `.0.1` before numeric literals. */
    w_arr_obj_begin(w);
    w_kv_str(w, "match", "(?<=[A-Za-z0-9_)\\]])(\\.)([0-9]+(?:\\.[0-9]+)?)");
    w_key(w, "captures");
    w_obj_begin(w);
    w_cap(w, "1", "punctuation.accessor.axon");
    w_cap(w, "2", "constant.numeric.tuple-index.axon");
    w_obj_end(w);
    w_obj_end(w);

    /* Durations driven from AXON_DURATION_UNITS_2 and AXON_DURATION_UNITS_1. */
    w_arr_obj_begin(w);
    w_kv_str(w, "name", "constant.numeric.duration.axon");
    w_kv_str(w, "match", build_duration_regex(w->arena));
    w_key(w, "captures");
    w_obj_begin(w);
    w_cap(w, "1", "constant.numeric.integer.axon");
    w_cap(w, "2", "keyword.other.unit.duration.axon");
    w_obj_end(w);
    w_obj_end(w);

    w_match(w, "constant.numeric.integer.hexadecimal.axon", "(?<![A-Za-z0-9_])0[xX][0-9A-Fa-f_]*");
    w_match(w, "constant.numeric.integer.binary.axon", "(?<![A-Za-z0-9_])0[bB][01_]*");
    w_match(w, "constant.numeric.float.axon",
            "(?<![A-Za-z0-9_])[0-9][0-9_]*(?:\\.[0-9][0-9_]*(?:[eE][+-]?[0-9][0-9_]*)?|[eE][+-]?[0-9][0-9_]*)");
    w_match(w, "constant.numeric.integer.decimal.axon", "(?<![A-Za-z0-9_])[0-9][0-9_]*");

    w_repo_patterns_end(w);
}

static void emit_booleans(tm_writer_t *w) {
    w_repo_patterns_begin(w, "booleans");
    w_match(w, "constant.language.boolean.false.axon", "(?<![A-Za-z0-9_])_(?![A-Za-z0-9_])");

    /* Value-position `|` (boolean true), leaving `a | b` as bitwise OR. */
    w_arr_obj_begin(w);
    w_kv_str(w, "match", "(?<=[=,(\\[:?!~^&+*/%<>-])[ \\t]*(\\|)(?!\\|)");
    w_key(w, "captures");
    w_obj_begin(w);
    w_cap(w, "1", "constant.language.boolean.true.axon");
    w_obj_end(w);
    w_obj_end(w);

    w_arr_obj_begin(w);
    w_kv_str(w, "match", "(?<!\\|)(\\|)(?=[ \\t]*[,)\\]}])");
    w_key(w, "captures");
    w_obj_begin(w);
    w_cap(w, "1", "constant.language.boolean.true.axon");
    w_obj_end(w);
    w_obj_end(w);

    w_repo_patterns_end(w);
}

static void emit_identifiers(tm_writer_t *w) {
    w_repo_patterns_begin(w, "identifiers");

    /* Qualified struct literal `.vec{ ... }`. */
    w_arr_obj_begin(w);
    w_kv_str(w, "match", build_ident_wrapped(w->arena, "(\\.)(", ")(?=\\{)"));
    w_key(w, "captures");
    w_obj_begin(w);
    w_cap(w, "1", "punctuation.accessor.axon");
    w_cap(w, "2", "entity.name.type.axon");
    w_obj_end(w);
    w_obj_end(w);

    /* Method call `.area(...)`. */
    w_arr_obj_begin(w);
    w_kv_str(w, "match", build_ident_wrapped(w->arena, "(\\.)(", ")(?=\\()"));
    w_key(w, "captures");
    w_obj_begin(w);
    w_cap(w, "1", "punctuation.accessor.axon");
    w_cap(w, "2", "entity.name.function.call.axon");
    w_obj_end(w);
    w_obj_end(w);

    /* Field / module member access `.x`, `obj.field`. */
    w_arr_obj_begin(w);
    w_kv_str(w, "match", build_ident_wrapped(w->arena, "(\\.)(", ")"));
    w_key(w, "captures");
    w_obj_begin(w);
    w_cap(w, "1", "punctuation.accessor.axon");
    w_cap(w, "2", "variable.other.property.axon");
    w_obj_end(w);
    w_obj_end(w);

    /* Bare receiver `.` (excluding `..`, `.field`, and floats). */
    w_match(w, "variable.language.self.axon", "(?<![A-Za-z0-9_.])\\.(?![A-Za-z0-9_.])");

    /* Named struct literal `point{ ... }`. */
    w_match(w, "entity.name.type.axon", build_ident_wrapped(w->arena, "(", ")(?=\\{)"));

    /* Direct function call `foo(...)`. */
    w_match(w, "entity.name.function.call.axon", build_ident_wrapped(w->arena, "(", ")(?=\\()"));

    /* Object / struct literal field key `x: val`. */
    w_match(w, "variable.other.property.axon", build_ident_wrapped(w->arena, "(", ")(?=[ \\t]*:(?!:))"));

    /* Compile-time constants (`SCREAMING_SNAKE_CASE`, 2+ chars). */
    w_match(w, "variable.other.constant.axon", "(?<![A-Za-z0-9_])[A-Z][A-Z0-9_]+(?![A-Za-z0-9_])");

    /* General identifiers. */
    w_match(w, "variable.other.axon", IDENT_PAT);

    w_repo_patterns_end(w);
}

static void emit_operators(tm_writer_t *w) {
    static const struct {
        tm_tok_class_t cls;
        const char *scope;
    } groups[] = {
        {TM_TOK_OP_CMP, "keyword.operator.comparison.axon"},
        {TM_TOK_OP_LOGIC, "keyword.operator.logical.axon"},
        {TM_TOK_OP_RANGE, "keyword.operator.range.axon"},
        {TM_TOK_OP_BITWISE, "keyword.operator.bitwise.axon"},
        {TM_TOK_OP_ARITH, "keyword.operator.arithmetic.axon"},
        {TM_TOK_OP_ASSIGN, "keyword.operator.assignment.axon"},
    };

    w_repo_patterns_begin(w, "operators");
    /* Emit multi-byte operators before single-byte operators so longest-match
     * holds across groups (e.g. `<<` before `<`, `||` before `|`, `..` before `.`). */
    for (int pass = 0; pass < 2; pass++) {
        bool want_long = pass == 0;
        for (size_t i = 0; i < sizeof groups / sizeof groups[0]; i++) {
            const char *pat = build_op_regex(w->arena, groups[i].cls, want_long);
            if (pat == nullptr) {
                w->err = true;
                return;
            }
            if (pat[0] != '\0') {
                w_match(w, groups[i].scope, pat);
            }
        }
    }
    w_repo_patterns_end(w);
}

static void emit_punctuation(tm_writer_t *w) {
    w_repo_patterns_begin(w, "punctuation");
    w_match(w, "punctuation.section.braces.begin.axon", "\\{");
    w_match(w, "punctuation.section.braces.end.axon", "\\}");
    w_match(w, "punctuation.section.brackets.begin.axon", "\\[");
    w_match(w, "punctuation.section.brackets.end.axon", "\\]");
    w_match(w, "punctuation.section.parens.begin.axon", "\\(");
    w_match(w, "punctuation.section.parens.end.axon", "\\)");
    w_match(w, "punctuation.separator.comma.axon", ",");
    w_match(w, "punctuation.separator.colon.axon", ":");
    w_match(w, "punctuation.accessor.axon", "\\.");
    w_repo_patterns_end(w);
}

static void emit_expression(tm_writer_t *w) {
    w_repo_patterns_begin(w, "expression");
    w_include(w, "#comments");
    w_include(w, "#strings-pure");
    w_include(w, "#strings-rich");
    w_include(w, "#contracts");
    w_include(w, "#width-tags");
    w_include(w, "#function-params");
    w_include(w, "#numbers");
    w_include(w, "#booleans");
    w_include(w, "#identifiers");
    w_include(w, "#operators");
    w_include(w, "#punctuation");
    w_repo_patterns_end(w);
}

bool textmate_emit(arena_t *arena, FILE *out) {
    if (arena == nullptr || out == nullptr) {
        return false;
    }

    tm_writer_t w = {.arena = arena, .out = out};
    w_obj_begin(&w);
    w_kv_str(&w, "$schema", TM_SCHEMA_URL);
    w_kv_str(&w, "name", "axon");
    w_kv_str(&w, "scopeName", "source.axon");

    w_key(&w, "fileTypes");
    w_arr_begin(&w);
    w_arr_str(&w, "axon");
    w_arr_end(&w);

    w_key(&w, "patterns");
    w_arr_begin(&w);
    w_include(&w, "#comments");
    w_include(&w, "#statements");
    w_include(&w, "#expression");
    w_arr_end(&w);

    w_key(&w, "repository");
    w_obj_begin(&w);
    emit_comments(&w);
    emit_statements(&w);
    emit_expression(&w);
    emit_strings(&w);
    emit_contracts(&w);
    emit_width_tags(&w);
    emit_function_params(&w);
    emit_numbers(&w);
    emit_booleans(&w);
    emit_identifiers(&w);
    emit_operators(&w);
    emit_punctuation(&w);
    w_obj_end(&w);

    w_obj_end(&w);
    w_putc(&w, '\n');

    return !w.err && !ferror(out);
}
