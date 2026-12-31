/*
 * types/check/learn.c - What functions tell of variables from outside of them.
 *
 * A function can give a variable that it captures another type than it has where it is bound: the
 * type of what it appends to a list that starts as `[]`, or a union with another shape. But the
 * type of a function has those of its captures in it, so a check that finds this has versions of
 * functions that do not fit it. The next check of the whole file then starts with that type.
 */

#include "types/check/internal.h"

#include <string.h>

#include "types/check/instance.h"
#include "types/types.h"

/* A type on its way into another check. */
typedef struct bring_t {
    const known_var_t *var;
    const check_t *check;
    /* The first value of the variable, and the number of kept functions so far. */
    node_id_t node;
    uint32_t nfns;
} bring_t;

static type_id_t bring(checker_t *k, bring_t *from, type_id_t type);

/* bring() for the shape `sid`. */
static type_id_t bring_shape(checker_t *k, bring_t *from, shape_id_t sid) {
    const shape_info_t *shape = &from->check->names.shapes.items[sid];
    if (shape->is_anon) {
        anon_field_t *fields = arena_alloc(k->c->arena, (shape->nfields + 1) * sizeof *fields);
        if (fields == nullptr) {
            ck_set_oom(k);
            return TYPE_NONE;
        }
        for (uint32_t f = 0; f < shape->nfields; f++) {
            fields[f] = (anon_field_t){.name = shape->members.items[f].name,
                                       .ty = bring(k, from, from->check->shape_field_types[sid][f])};
            if (fields[f].ty == TYPE_NONE) {
                return TYPE_NONE;
            }
        }
        return ck_unnamed_shape(k, fields, shape->nfields);
    }
    if (shape->decl_shape == SHAPE_NONE) {
        return type_shape(&k->c->types, sid);
    }
    type_id_t *open = ck_alloc_u32(k->c->arena, shape->nfields);
    if (open == nullptr) {
        ck_set_oom(k);
        return TYPE_NONE;
    }
    for (uint32_t f = 0; f < shape->nfields; f++) {
        open[f] = shape->open[f] ? bring(k, from, from->check->shape_field_types[sid][f]) : TYPE_UNIT;
        if (open[f] == TYPE_NONE) {
            return TYPE_NONE;
        }
    }
    return ck_shape_version(k, shape->decl_shape, open);
}

/* The type that is `type` in the check `from`, or TYPE_NONE when it cannot be known here. */
static type_id_t bring(checker_t *k, bring_t *from, type_id_t type) {
    const type_table_t *types = &from->check->types;
    type_table_t *to = &k->c->types;
    const type_t *t = type_get(types, type);
    if (type < TYPE_FIRST_FN) {
        return type_is_sentinel(type) ? TYPE_NONE : type;
    }
    switch (t->kind) {
    case TYPE_KIND_LIST:
    case TYPE_KIND_OPTION:
    case TYPE_KIND_SYNC: {
        type_id_t elem = bring(k, from, t->elem_type);
        return elem == TYPE_NONE ? TYPE_NONE
                                 : type_intern(to, (type_t){.kind = t->kind, .elem_type = elem});
    }
    case TYPE_KIND_MAP: {
        const map_sig_t *map = type_map_sig(types, type);
        type_id_t key = bring(k, from, map->key);
        type_id_t val = bring(k, from, map->val);
        return key == TYPE_NONE || val == TYPE_NONE ? TYPE_NONE : type_map(to, key, val);
    }
    case TYPE_KIND_RESULT: {
        const result_sig_t *result = type_result_sig(types, type);
        type_id_t ok = bring(k, from, result->ok);
        type_id_t err = bring(k, from, result->err);
        return ok == TYPE_NONE || err == TYPE_NONE ? TYPE_NONE : type_result(to, ok, err);
    }
    case TYPE_KIND_TUPLE:
    case TYPE_KIND_UNION: {
        bool is_tuple = t->kind == TYPE_KIND_TUPLE;
        const tuple_sig_t *tuple = type_tuple_sig(types, type);
        const union_sig_t *sum = type_union_sig(types, type);
        uint32_t len = is_tuple ? tuple->nelems : sum->nvariants;
        type_id_t *parts = ck_alloc_u32(k->c->arena, len);
        for (uint32_t i = 0; parts != nullptr && i < len; i++) {
            parts[i] = bring(k, from, is_tuple ? tuple->elems[i] : sum->variants[i]);
            if (parts[i] == TYPE_NONE) {
                return TYPE_NONE;
            }
        }
        return parts == nullptr ? TYPE_NONE
               : is_tuple       ? type_tuple(to, parts, len)
                                : type_union(to, parts, len);
    }
    case TYPE_KIND_CLOSURE:
        return ck_open_kept_type(k, from->node, from->nfns++,
                                 type_closure_sig(types, type)->nparams);
    case TYPE_KIND_FN_PENDING:
        return ck_open_kept_type(k, from->node, from->nfns++, from->var->nparams[t->pending_id]);
    case TYPE_KIND_SHAPE:
        return bring_shape(k, from, t->shape_id);
    case TYPE_KIND_C_PTR:
    case TYPE_KIND_C_BYTES:
        return type_intern(to, *t);
    default:
        return TYPE_NONE;
    }
}

type_id_t ck_learned_type(checker_t *k, symbol_id_t symbol) {
    for (size_t i = k->uses->vars.len; i-- > 0;) {
        const known_var_t *var = &k->uses->vars.items[i];
        if (var->symbol == symbol) {
            const ast_node_t *item = ast_get(k->c->ast, k->c->names.symbols.items[symbol].decl);
            bring_t from = {.var = var, .check = var->from, .node = item->b};
            return bring(k, &from, var->type);
        }
    }
    return TYPE_NONE;
}

/* Whether there are kept functions in values of `type`, which are others in each check. */
static bool has_kept_fn(const type_table_t *types, type_id_t type) {
    const tuple_sig_t *tuple = type_tuple_sig(types, type);
    bool has = ck_is_callable_type(types, type);
    for (uint32_t i = 0; tuple != nullptr && i < tuple->nelems && !has; i++) {
        has = has_kept_fn(types, tuple->elems[i]);
    }
    return has || (type_is_list(types, type) && has_kept_fn(types, type_list_elem(types, type)));
}

void ck_learn(checker_t *k, symbol_id_t symbol, type_id_t type) {
    type = ck_unwrap_pending(k, type);
    const ast_node_t *item = ast_get(k->c->ast, k->c->names.symbols.items[symbol].decl);
    if (type_is_sentinel(type) || item == nullptr || item->kind != AST_BIND_ITEM) {
        return;
    }
    for (size_t i = k->uses->vars.len; i-- > 0;) {
        if (k->uses->vars.items[i].symbol == symbol) {
            if (has_kept_fn(&k->c->types, type) || ck_learned_type(k, symbol) == type) {
                return;
            }
            break;
        }
    }
    /* What is there does not change, so that this is all that is needed of it. */
    check_t *from = arena_new(k->c->arena, check_t);
    uint32_t *nparams = ck_alloc_u32(k->c->arena, (uint32_t)k->fn_groups.len + 1);
    if (from == nullptr || nparams == nullptr) {
        ck_set_oom(k);
        return;
    }
    *from = *k->c;
    for (size_t i = 0; i < k->fn_groups.len; i++) {
        nparams[i] = k->fn_groups.items[i].nparams;
    }
    known_var_t var = {.symbol = symbol, .type = type, .from = from, .nparams = nparams};
    if (!array_push(k->c->arena, &k->uses->vars, var)) {
        ck_set_oom(k);
    }
}

symbol_id_t ck_captured_symbol(const checker_t *k, symbol_id_t symbol) {
    const fn_info_t *info = ck_inst_info(k, k->inst);
    for (size_t i = 0; i < info->captures.len; i++) {
        if (info->captures.items[i].local_sym == symbol) {
            return info->captures.items[i].root_sym;
        }
    }
    return symbol;
}

bool ck_start_learning(checker_t *k) {
    if (k->learning) {
        return false;
    }
    for (size_t i = 0; i < k->c->names.symbols.len && !k->learning; i++) {
        const symbol_t *sym = &k->c->names.symbols.items[i];
        const ast_node_t *item = ast_get(k->c->ast, sym->decl);
        if (item == nullptr || item->kind != AST_BIND_ITEM) {
            continue;
        }
        for (size_t j = 0; sym->appended && sym->captured && j < k->c->instances.len; j++) {
            const fn_instance_t *inst = k->c->instances.items[j];
            k->learning = k->learning || (inst->key.fn.node == sym->fn && inst->saw_unknown &&
                                          inst->slot_types[sym->slot.index] == TYPE_UNKNOWN);
        }
    }
    return k->learning;
}

void ck_report_unlearned(checker_t *k) {
    for (size_t i = 0; i < k->c->names.symbols.len; i++) {
        const symbol_t *sym = &k->c->names.symbols.items[i];
        const ast_node_t *item = ast_get(k->c->ast, sym->decl);
        if (sym->appended && sym->captured && item != nullptr && item->kind == AST_BIND_ITEM &&
            ck_is_empty_list(k, item->b)) {
            REPORT_PERSIST(k, nullptr, item->b, "cannot infer element type of empty list");
        }
    }
}
