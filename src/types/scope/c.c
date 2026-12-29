/*
 * types/scope/c.c - Names of C headers, and the variables that C functions fill in.
 *
 * `sqlite3.OK` and `sqlite3.open(..)` are looked up in the table that the loader made of the
 * header (cheader/cheader.h). An argument `&db` lets the function read or change the variable
 * `db`. That is also what gives `~ db`, declared without a value, its first one.
 */

#include "types/scope/internal.h"

#include <inttypes.h>

#include "modules/loader.h"

/* What the C name at `at` stands for in the header of `mod`, or NULL, which is reported. */
static const c_name_t *find_name(resolver_t *r, const xo_module_t *mod, node_id_t at, str_t name) {
    const c_name_t *is = c_find_name(r->mods->c, mod->c_header, name);
    if (is == nullptr && r->mods->c->headers.items[mod->c_header].error != nullptr) {
        /* The import was reported. */
        r->out->has_errors = true;
        return nullptr;
    }
    if (is == nullptr) {
        REPORT(r, at, "the C header '%s.h' has no '%.*s'",
               r->mods->c->headers.items[mod->c_header].path, STR_ARG(name));
        return nullptr;
    }
    if (is->kind == C_NAME_BAD) {
        REPORT(r, at, "%s", is->why_not);
        return nullptr;
    }
    return is;
}

void sc_resolve_c_value(resolver_t *r, node_id_t id, const xo_module_t *mod) {
    const ast_node_t *node = ast_get(r->ast, id);
    str_t base = sc_ident_name(r->ast, node->a);
    str_t name = sc_ident_name(r->ast, node->b);
    const c_name_t *is = find_name(r, mod, node->b, name);
    if (is == nullptr) {
        return;
    }
    if (is->kind == C_NAME_CONST) {
        r->out->flags[id] |= RESOLVE_F_C_CONST;
        r->out->member_of[id] = is->index;
    } else if (is->kind == C_NAME_FN) {
        REPORT(r, id, "'%.*s.%.*s' is a C function, which can only be called", STR_ARG(base),
               STR_ARG(name));
    } else {
        REPORT(r, id, "'%.*s.%.*s' is a struct, not a value", STR_ARG(base), STR_ARG(name));
    }
}

/* Resolves the argument `&name`, which the C function only reads if `reads`. */
static void resolve_ref(resolver_t *r, node_id_t id, bool reads) {
    node_id_t at = ast_get(r->ast, id)->a;
    const ast_node_t *target = ast_get(r->ast, at);
    if (target == nullptr || target->kind != AST_IDENT) {
        if (target != nullptr && target->kind == AST_ERROR) {
            r->out->has_errors = true;
            return;
        }
        REPORT(r, id, "'&' needs the name of a variable, as in '&x'");
        sc_resolve_expr(r, at);
        return;
    }
    str_t name = sc_ident_name(r->ast, at);
    if (r->ast != r->out->ast) {
        REPORT(r, id, "'&%.*s' cannot be used inside a text", STR_ARG(name));
        return;
    }
    if (reads) {
        sc_resolve_use(r, at);
        return;
    }
    symbol_id_t symbol = SYMBOL_NONE;
    switch (sc_lookup(r, name, &symbol)) {
    case LOOKUP_FOUND:
    case LOOKUP_OUTER: {
        symbol_t *sym = &r->out->symbols.items[symbol];
        sym->used = true;
        if (sym->kind == BIND_MODULE) {
            REPORT(r, id, "'&' needs the name of a variable, as in '&x'");
            return;
        }
        if (sym->kind != BIND_TILDE && sym->kind != BIND_PARAM) {
            REPORT(r, id, "the C function may change '%.*s': bind it with '~'", STR_ARG(name));
            return;
        }
        sym->empty = false;
        sc_resolve_assign_to(r, at, at, symbol);
        return;
    }
    case LOOKUP_CAPTURE:
        r->out->symbols.items[symbol].used = true;
        sc_report_capture(r, at, name, true);
        return;
    case LOOKUP_MISSING:
        sc_report_missing(r, at, name, true);
        return;
    }
}

void sc_resolve_c_call(resolver_t *r, node_id_t id, const xo_module_t *mod) {
    const ast_node_t *callee = ast_get(r->ast, ast_get(r->ast, id)->a);
    str_t base = sc_ident_name(r->ast, callee->a);
    str_t name = sc_ident_name(r->ast, callee->b);
    node_list_t args = ast_kids(r->ast, id);
    const c_name_t *is = find_name(r, mod, callee->b, name);
    const c_fn_t *fn = nullptr;
    if (is != nullptr && is->kind != C_NAME_FN) {
        REPORT(r, callee->b, "'%.*s.%.*s' is a %s, not a function", STR_ARG(base), STR_ARG(name),
               is->kind == C_NAME_CONST ? "constant" : "struct");
    } else if (is != nullptr) {
        fn = &r->mods->c->fns.items[is->index];
        if (r->contract != CONTRACT_NONE) {
            REPORT(r, id, "a contract cannot call '%.*s.%.*s' (contracts must be pure)",
                   STR_ARG(base), STR_ARG(name));
        }
        if (args.len != fn->nparams) {
            REPORT(r, id, "'%.*s.%.*s' takes %" PRIu32 " argument%s, but %" PRIu32 " %s given",
                   STR_ARG(base), STR_ARG(name), fn->nparams, fn->nparams == 1 ? "" : "s",
                   args.len, args.len == 1 ? "was" : "were");
        }
        r->out->flags[id] |= RESOLVE_F_C_CALL;
        r->out->member_of[id] = is->index;
    }
    for (uint32_t i = 0; i < args.len; i++) {
        const ast_node_t *arg = ast_get(r->ast, args.items[i]);
        if (arg != nullptr && arg->kind == AST_UNARY && arg->op == TOK_AMP) {
            resolve_ref(r, args.items[i],
                        fn != nullptr && i < fn->nparams && fn->params[i].to_const);
        } else {
            sc_resolve_expr(r, args.items[i]);
        }
    }
}

void sc_report_empty(resolver_t *r) {
    for (size_t i = 0; i < r->out->symbols.len && !r->out->oom; i++) {
        if (r->out->symbols.items[i].empty) {
            r->out->symbols.items[i].empty = false;
            REPORT(r, r->out->symbols.items[i].decl, "binding requires an initializer");
        }
    }
}
