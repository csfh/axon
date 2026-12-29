/*
 * types/scope/unused.c - Reports names that nothing uses.
 *
 * Such a name is a leftover or a mistake, such as an error that is bound and then forgotten,
 * or a function that nobody calls, whose types are never checked. Lookups note what is used
 * (`symbol_t.used`). Parameters may stay unused, since callers decide how many there are.
 */

#include "types/scope/internal.h"

static void report_unused(resolver_t *r, const symbol_t *sym) {
    const ast_node_t *decl = ast_get(r->ast, sym->decl);
    if (decl == nullptr) {
        return;
    }
    switch (decl->kind) {
    case AST_IMPORT:
        REPORT(r, sym->decl, "module '%.*s' is never used", STR_ARG(sym->name));
        break;
    case AST_BIND_ITEM: {
        const ast_node_t *init = ast_get(r->ast, decl->b);
        if (init != nullptr && init->kind == AST_FUNCTION) {
            REPORT(r, sym->decl, "function '%.*s' is never used", STR_ARG(sym->name));
        } else if (sym->kind == BIND_HASH) {
            REPORT(r, sym->decl, "constant '%.*s' is never used", STR_ARG(sym->name));
        } else if (sym->assigned) {
            REPORT(r, sym->decl, "'%.*s' gets values, but nothing uses them", STR_ARG(sym->name));
        } else if (init != nullptr && init->kind == AST_CALL) {
            REPORT(r, sym->decl, "'%.*s' is never used: write '$ _ = ...' to ignore the value",
                   STR_ARG(sym->name));
        } else {
            REPORT(r, sym->decl, "'%.*s' is never used", STR_ARG(sym->name));
        }
        break;
    }
    case AST_EFFECT:
        REPORT(r, decl->a, "'%.*s' is never used: write '& _ = { ... }' to ignore the result",
               STR_ARG(sym->name));
        break;
    case AST_JOIN:
        REPORT(r, decl->a, "'%.*s' is never used: write '- _ = ...' to ignore the result",
               STR_ARG(sym->name));
        break;
    case AST_SPAWN:
        REPORT(r, decl->a, "'%.*s' is never used: leave out '%.*s ='", STR_ARG(sym->name),
               STR_ARG(sym->name));
        break;
    default:
        /* A loop variable, a match arm, or a part of a tuple. */
        REPORT(r, sym->decl, "'%.*s' is never used: write '_' instead", STR_ARG(sym->name));
        break;
    }
}

void sc_report_unused(resolver_t *r) {
    if (r->out->oom || r->out->has_errors) {
        /* What looks unused may be what an unknown name was meant to be. */
        return;
    }
    for (size_t i = 0; i < r->out->symbols.len && !r->out->oom; i++) {
        const symbol_t *sym = &r->out->symbols.items[i];
        if (!sym->used && !sym->is_capture && sym->kind != BIND_PARAM) {
            report_unused(r, sym);
        }
    }
}
