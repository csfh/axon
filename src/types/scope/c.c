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
static const c_name_t *find_name(resolver_t *r, const axon_module_t *mod, node_id_t at,
                                 str_t name) {
    const c_table_t *table = r->mods->c;
    if (mod->c_header == UINT32_MAX || table->headers.items[mod->c_header].error != nullptr) {
        /* The import was reported, or something in the files that kept headers from being read. */
        r->out->has_errors = true;
        return nullptr;
    }
    const c_name_t *is = c_find_name(table, mod->c_header, name);
    if (is == nullptr) {
        REPORT(r, at, "the C header '%s.h' has no '%.*s'",
               table->headers.items[mod->c_header].path, STR_ARG(name));
        return nullptr;
    }
    if (is->kind == C_NAME_BAD) {
        REPORT(r, at, "%s", is->why_not);
        return nullptr;
    }
    return is;
}

void sc_resolve_c_value(resolver_t *r, node_id_t id, const axon_module_t *mod) {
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
    case LOOKUP_CAPTURE:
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
        if (sym->empty && sym->fn != r->fn->fn) {
            REPORT(r, id, "'%.*s' gets its first value outside of this function, where it is bound",
                   STR_ARG(name));
        }
        sym->empty = false;
        sc_resolve_assign_to(r, at, at, symbol);
        return;
    }
    case LOOKUP_MISSING:
        sc_report_missing(r, at, name);
        return;
    }
}

void sc_resolve_c_call(resolver_t *r, node_id_t id, const axon_module_t *mod) {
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
                        fn != nullptr && i < fn->nparams &&
                            c_is_const(r->mods->c, fn->params[i].type));
        } else {
            sc_resolve_expr(r, args.items[i]);
        }
    }
}

/* The field `index` of a shape for a struct of C. */
static shape_member_t c_member(str_t name, uint32_t index) {
    return (shape_member_t){
        .name = name,
        .decl = NODE_NONE,
        .fn_node = NODE_NONE,
        .default_expr = NODE_NONE,
        .field_index = index,
        .kind = MEMBER_FIELD,
        .bind_kind = BIND_TILDE,
    };
}

void sc_add_c_shapes(resolver_t *r) {
    const c_table_t *table = r->mods->c;
    if (table == nullptr || table->records.len == 0) {
        return;
    }
    shape_id_t *shapes = sc_alloc_filled(r->arena, table->records.len, sizeof *shapes, 0xFF);
    if (shapes == nullptr) {
        sc_set_oom(r);
        return;
    }
    r->out->c_shapes = shapes;
    for (uint32_t i = 0; i < table->records.len; i++) {
        const c_record_t *record = &table->records.items[i];
        if (!record->is_read || record->why_not != nullptr) {
            continue;
        }
        shape_info_t info = {.name = record->name, .decl = NODE_NONE, .decl_shape = SHAPE_NONE,
                             .is_c = true, .c_record = i,
                             .nfields = record->is_union ? 1 : record->nfields};
        map_init(&info.member_map, r->arena);
        bool ok = true;
        for (uint32_t f = 0; f < info.nfields; f++) {
            str_t name = record->is_union ? STR("") : record->fields[f].name;
            ok = ok && array_push(r->arena, &info.members, c_member(name, f)) &&
                 (name.len == 0 || map_put(&info.member_map, name, (void *)(uintptr_t)f));
        }
        shapes[i] = (shape_id_t)r->out->shapes.len;
        if (!ok || !array_push(r->arena, &r->out->shapes, info)) {
            sc_set_oom(r);
            return;
        }
    }
}

shape_id_t sc_find_c_shape(resolver_t *r, node_id_t at, const axon_module_t *mod, str_t name) {
    const c_name_t *is = find_name(r, mod, at, name);
    if (is == nullptr) {
        return SHAPE_NONE;
    }
    if (is->kind != C_NAME_RECORD) {
        REPORT(r, at, "'%.*s' is a C %s, not a struct", STR_ARG(is->full),
               is->kind == C_NAME_FN ? "function" : "constant");
        return SHAPE_NONE;
    }
    const c_record_t *record = &r->mods->c->records.items[is->index];
    shape_id_t shape = r->out->c_shapes[is->index];
    if (!record->is_read) {
        REPORT(r, at, "the C header does not say what is in '%.*s'", STR_ARG(record->name));
    } else if (shape == SHAPE_NONE) {
        REPORT(r, at, "'%.*s' cannot be a value, because %s", STR_ARG(record->name),
               record->why_not);
    }
    return shape;
}

bool sc_check_c_field(resolver_t *r, node_id_t at, const shape_info_t *shape, str_t name) {
    c_path_t path;
    const char *error = c_find_field(r->arena, r->mods->c, shape->c_record, name, true, &path);
    if (error != nullptr) {
        REPORT(r, at, "%s", error);
    }
    return error == nullptr;
}

void sc_report_empty(resolver_t *r) {
    for (size_t i = 0; i < r->out->symbols.len && !r->out->oom; i++) {
        if (r->out->symbols.items[i].empty) {
            r->out->symbols.items[i].empty = false;
            REPORT(r, r->out->symbols.items[i].decl, "binding requires an initializer");
        }
    }
}
