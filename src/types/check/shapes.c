/*
 * types/check/shapes.c - Shape field defaults, named struct literals,
 * field/receiver lookups, and shape method checks.
 */

#include "types/check/internal.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

/*
 * Adds a shape that no `%` declares: an anonymous object's, or a version of an
 * open shape. `field_types` has a type per field. SHAPE_NONE on OOM.
 */
static shape_id_t add_shape(checker_t *k, shape_info_t info, str_t name, type_id_t *field_types) {
    check_t *c = k->c;
    size_t sid = c->names.shapes.len;
    if (sid >= k->shape_cap) {
        size_t cap = k->shape_cap == 0 ? 8 : k->shape_cap * 2;
        type_id_t **types = arena_alloc_zeroed(c->arena, cap * sizeof *types);
        bool **literals = arena_alloc_zeroed(c->arena, cap * sizeof *literals);
        str_t *names = arena_alloc_zeroed(c->arena, cap * sizeof *names);
        if (types == nullptr || literals == nullptr || names == nullptr) {
            ck_set_oom(k);
            return SHAPE_NONE;
        }
        if (sid > 0) {
            memcpy(types, c->shape_field_types, sid * sizeof *types);
            memcpy(literals, k->field_saw_literal, sid * sizeof *literals);
            memcpy(names, c->names.shape_names, sid * sizeof *names);
        }
        c->shape_field_types = types;
        k->field_saw_literal = literals;
        c->names.shape_names = names;
        k->shape_cap = cap;
    }
    bool *literal = arena_alloc_zeroed(c->arena, info.nfields + 1);
    if (literal == nullptr || !array_push(c->arena, &c->names.shapes, info)) {
        ck_set_oom(k);
        return SHAPE_NONE;
    }
    c->shape_field_types[sid] = field_types;
    k->field_saw_literal[sid] = literal;
    c->names.shape_names[sid] = name;
    type_table_set_shape_names(&c->types, c->names.shape_names, (uint32_t)sid + 1);
    return (shape_id_t)sid;
}

type_id_t ck_field_type(const checker_t *k, shape_id_t sid, uint32_t field) {
    const shape_info_t *shape = &k->c->names.shapes.items[sid];
    if (shape->decl_shape != SHAPE_NONE && !shape->open[field]) {
        sid = shape->decl_shape;
    }
    return k->c->shape_field_types[sid][field];
}

/* Gives field `field` of shape `sid` a type that was unknown, pending, or narrower. */
static void set_field_type(checker_t *k, shape_id_t sid, uint32_t field, type_id_t type) {
    const shape_info_t *shape = &k->c->names.shapes.items[sid];
    if (shape->decl_shape != SHAPE_NONE) {
        if (shape->open[field]) {
            /* It is what makes this version the one it is. */
            return;
        }
        sid = shape->decl_shape;
    }
    k->c->shape_field_types[sid][field] = type;
}

type_id_t ck_shape_version(checker_t *k, shape_id_t decl, const type_id_t *open_types) {
    const shape_info_t *shape = &k->c->names.shapes.items[decl];
    uint32_t nfields = shape->nfields;
    type_id_t *args = ck_alloc_u32(k->c->arena, nfields);
    uint32_t *key = ck_alloc_u32(k->c->arena, nfields + 1);
    type_id_t *types = ck_alloc_u32(k->c->arena, nfields);
    if (args == nullptr || key == nullptr || types == nullptr) {
        ck_set_oom(k);
        return TYPE_ERROR;
    }
    uint32_t nargs = 0;
    for (uint32_t f = 0; f < nfields; f++) {
        types[f] = TYPE_NONE;
        if (shape->open[f]) {
            types[f] = open_types[f];
            args[nargs++] = open_types[f];
        }
    }
    key[0] = decl;
    memcpy(key + 1, args, nargs * sizeof *key);
    str_t skey = {.ptr = (const char *)key, .len = (nargs + 1) * sizeof *key};
    void *found = nullptr;
    shape_id_t sid = SHAPE_NONE;
    if (map_lookup(&k->shape_versions, skey, &found)) {
        sid = (shape_id_t)(uintptr_t)found;
    } else {
        shape_info_t info = *shape;
        info.decl_shape = decl;
        sid = add_shape(k, info, shape->name, types);
        if (sid == SHAPE_NONE) {
            return TYPE_ERROR;
        }
        if (!type_set_shape_args(&k->c->types, sid, args, nargs) ||
            !map_put(&k->shape_versions, skey, (void *)(uintptr_t)sid)) {
            ck_set_oom(k);
            return TYPE_ERROR;
        }
        /* Its invariants have not been checked yet: see ck_specialize_invariants(). */
        k->field_progress = true;
    }
    type_id_t type = type_shape(&k->c->types, sid);
    if (type == TYPE_NONE) {
        ck_set_oom(k);
        return TYPE_ERROR;
    }
    return type;
}

shape_id_t ck_decl_shape(const checker_t *k, shape_id_t sid) {
    shape_id_t decl = k->c->names.shapes.items[sid].decl_shape;
    return decl != SHAPE_NONE ? decl : sid;
}

type_id_t ck_receiver_type(checker_t *k, node_id_t id) {
    shape_id_t sid = k->c->names.shape_of[id];
    if (sid == SHAPE_NONE) {
        return TYPE_ERROR;
    }
    if (!shape_is_open(&k->c->names.shapes.items[sid])) {
        type_id_t type = type_shape(&k->c->types, sid);
        if (type == TYPE_NONE) {
            ck_set_oom(k);
            return TYPE_ERROR;
        }
        return type;
    }
    /* The version is the one that the innermost `%` arm matched, or the method was called on. */
    if (k->arm_shapes.len > 0) {
        return k->arm_shapes.items[k->arm_shapes.len - 1];
    }
    if (ck_inst_info(k, k->inst)->shape != sid || k->inst->key.nargs == 0) {
        return TYPE_ERROR;
    }
    return ck_unwrap_pending(k, k->inst->key.args[0]);
}

/*
 * The type of `value` for field `name` of an object, whose type it decides.
 * TYPE_UNKNOWN when that is not known yet.
 */
static type_id_t check_deciding_value(checker_t *k, str_t name, node_id_t value, type_id_t hint) {
    type_id_t type = ck_adopts(k, value, hint)
                         ? ck_check_literal_as(k, value, hint)
                         : ck_check_expr_hint(k, value, hint);
    if (type == TYPE_UNIT) {
        REPORT(k, value, "cannot initialize field '%.*s' with a value of type unit",
               STR_ARG(name));
        return TYPE_ERROR;
    }
    if (ck_has_known_fn(&k->c->types, type)) {
        type = ck_keep_fns(k, value, type, hint);
    }
    if (type == TYPE_UNKNOWN) {
        ck_saw_unknown(k);
    }
    return type;
}

type_id_t ck_check_field_value(checker_t *k, shape_id_t sid, const shape_member_t *mem,
                                   node_id_t val_id, bool is_assign) {
    const shape_info_t *shape = &k->c->names.shapes.items[sid];
    uint32_t fi = mem->field_index;
    type_id_t ft = ck_field_type(k, sid, fi);
    if (shape->is_c) {
        return ck_check_c_field_value(k, shape, mem, ft, val_id, is_assign);
    }
    if (ft != TYPE_NONE && !type_is_sentinel(ft) && ck_type_has_pending(&k->c->types, ft)) {
        type_id_t uft = ck_unwrap_pending(k, ft);
        if (uft != ft) {
            set_field_type(k, sid, fi, uft);
            ft = uft;
            k->field_progress = true;
        }
    }
    char a[32];
    char b[32];

    if (ck_adopts(k, val_id, ft)) {
        return ck_check_literal_as(k, val_id, ft);
    }
    if (ck_int_literal(k, val_id) != NODE_NONE) {
        if (ft == TYPE_UNKNOWN) {
            k->field_saw_literal[ck_decl_shape(k, sid)][fi] = true;
            ck_saw_unknown(k);
            return ck_literal_pending(k, val_id);
        }
        if (ft == TYPE_ERROR) {
            return ck_literal_pending(k, val_id);
        }
    }

    type_id_t vty = is_assign ? ck_check_effect_rhs(k, val_id, ft)
                              : ck_check_expr_hint(k, val_id, ft);
    if (vty == TYPE_UNIT) {
        REPORT(k, val_id, "cannot %s field '%.*s' with a value of type unit",
               is_assign ? "assign" : "initialize", STR_ARG(mem->name));
        return TYPE_ERROR;
    }
    if (vty == TYPE_UNKNOWN) {
        ck_saw_unknown(k);
        return TYPE_UNKNOWN;
    }
    if (vty == TYPE_ERROR) {
        return TYPE_ERROR;
    }
    if (ck_has_known_fn(&k->c->types, vty)) {
        vty = ck_keep_fns_in(k, mem->decl, val_id, vty, ft);
        if (vty == TYPE_ERROR) {
            if (ft == TYPE_UNKNOWN) {
                set_field_type(k, sid, fi, TYPE_ERROR);
            }
            return TYPE_ERROR;
        }
        if (vty == TYPE_UNKNOWN) {
            ck_saw_unknown(k);
            return TYPE_UNKNOWN;
        }
    }
    if (ck_replaces_fn(k, val_id, mem->decl, ft, vty)) {
        return TYPE_ERROR;
    }
    if (ck_is_callable_type(&k->c->types, vty)) {
        if (ft == TYPE_UNKNOWN) {
            set_field_type(k, sid, fi, vty);
            k->field_progress = true;
            return vty;
        }
        if (ft != TYPE_ERROR && ck_is_callable_type(&k->c->types, ft)) {
            type_id_t unified = ck_unify_callable(k, val_id, ft, vty);
            if (unified == TYPE_ERROR) {
                return TYPE_ERROR;
            }
            if (unified == TYPE_UNKNOWN) {
                ck_saw_unknown(k);
                return TYPE_UNKNOWN;
            }
            if (unified != ft) {
                set_field_type(k, sid, fi, unified);
                k->field_progress = true;
            }
            return unified;
        }
    }
    if (ft == TYPE_UNKNOWN) {
        set_field_type(k, sid, fi, vty);
        k->field_progress = true;
        if (ck_type_has_pending(&k->c->types, vty)) {
            ck_saw_unknown(k);
        }
        return vty;
    }
    if (ft != TYPE_ERROR && ck_is_map_like(&k->c->types, ft) &&
        ck_is_map_like(&k->c->types, vty)) {
        type_id_t unified = ck_unify_map_types(k, val_id, ft, vty);
        if (unified == TYPE_ERROR) {
            return TYPE_ERROR;
        }
        if (unified != ft) {
            set_field_type(k, sid, fi, unified);
            k->field_progress = true;
        }
        if (ck_type_has_pending(&k->c->types, unified)) {
            ck_saw_unknown(k);
        }
        return unified;
    }
    if (ft != TYPE_ERROR && ft != vty) {
        bool open = shape->open != nullptr && shape->open[fi];
        type_id_t unified = TYPE_NONE;
        if (type_c_ptr_fits(&k->c->types, vty, ft)) {
            unified = ft;
        } else if (!open) {
            unified = ck_unify_shape_types(k, val_id, ft, vty);
        }
        if (unified != TYPE_NONE && unified != TYPE_ERROR) {
            set_field_type(k, sid, fi, unified);
            if (unified != ft) {
                k->field_progress = true;
                ck_saw_unknown(k);
            }
            return unified;
        }
        if (is_assign) {
            REPORT(k, val_id, "cannot assign %s to field '%.*s' of shape '%.*s' of type %s",
                   ck_tname(k, vty, a), STR_ARG(mem->name), STR_ARG(shape->name), ck_tname(k, ft, b));
        } else {
            REPORT(k, val_id, "field '%.*s' of shape '%.*s' expects %s, found %s",
                   STR_ARG(mem->name), STR_ARG(shape->name), ck_tname(k, ft, a), ck_tname(k, vty, b));
        }
        return TYPE_ERROR;
    }
    return ft;
}

type_id_t ck_check_named_struct(checker_t *k, node_id_t id, const ast_node_t *node,
                                type_id_t hint) {
    shape_id_t sid = k->c->names.shape_of[id];
    if (sid == SHAPE_NONE) {
        const ast_node_t *obj = ast_get(k->c->ast, node->b);
        if (obj != nullptr && obj->kind == AST_OBJECT) {
            node_list_t fields = ast_kids(k->c->ast, node->b);
            for (uint32_t i = 0; i < fields.len; i++) {
                const ast_node_t *f = ast_get(k->c->ast, fields.items[i]);
                if (f != nullptr && f->kind == AST_OBJ_FIELD) {
                    (void)ck_check_expr(k, f->b);
                }
            }
        }
        return TYPE_ERROR;
    }
    /* A constant names its version there for the lowering: see below. */
    sid = ck_decl_shape(k, sid);
    const shape_info_t *shape = &k->c->names.shapes.items[sid];
    type_id_t *open_types = nullptr;
    shape_id_t hinted = SHAPE_NONE;
    bool saw_error = false;
    bool saw_unknown = false;
    if (shape->open != nullptr) {
        open_types = ck_alloc_u32(k->c->arena, shape->nfields);
        if (open_types == nullptr) {
            ck_set_oom(k);
            return TYPE_ERROR;
        }
        /* What a literal leaves out has the type of its default. */
        memcpy(open_types, k->c->shape_field_types[sid], shape->nfields * sizeof *open_types);
        if (type_is_shape(&k->c->types, hint) &&
            ck_decl_shape(k, type_shape_id(&k->c->types, hint)) == sid) {
            hinted = type_shape_id(&k->c->types, hint);
        }
    }
    const ast_node_t *obj = ast_get(k->c->ast, node->b);
    if (obj != nullptr && obj->kind == AST_OBJECT) {
        node_list_t fields = ast_kids(k->c->ast, node->b);
        for (uint32_t i = 0; i < fields.len; i++) {
            const ast_node_t *f = ast_get(k->c->ast, fields.items[i]);
            if (f == nullptr || f->kind != AST_OBJ_FIELD) {
                continue;
            }
            str_t key = ast_node_text(k->c->ast, f->a);
            const shape_member_t *mem = resolve_find_member(&k->c->names, sid, key);
            if (mem == nullptr || mem->kind != MEMBER_FIELD) {
                (void)ck_check_expr(k, f->b);
                continue;
            }
            if (open_types == nullptr || !shape->open[mem->field_index]) {
                (void)ck_check_field_value(k, sid, mem, f->b, false);
                continue;
            }
            type_id_t type = check_deciding_value(
                k, key, f->b,
                hinted != SHAPE_NONE ? ck_field_type(k, hinted, mem->field_index) : TYPE_NONE);
            open_types[mem->field_index] = type;
            saw_error = saw_error || type == TYPE_ERROR;
            saw_unknown = saw_unknown || type == TYPE_UNKNOWN;
        }
    }
    if (open_types != nullptr) {
        for (uint32_t f = 0; f < shape->nfields; f++) {
            /* Left out without a default: already diagnosed by resolve. */
            saw_error = saw_error || (shape->open[f] && open_types[f] == TYPE_NONE);
        }
        if (saw_error || saw_unknown) {
            return saw_error ? TYPE_ERROR : TYPE_UNKNOWN;
        }
        type_id_t version = ck_shape_version(k, sid, open_types);
        if (k->inst == k->scratch && !k->in_hole && version != TYPE_ERROR) {
            /* A constant is lowered from its node alone, and has one type. */
            k->c->names.shape_of[id] = type_shape_id(&k->c->types, version);
        }
        if (ck_type_has_pending(&k->c->types, version)) {
            ck_saw_unknown(k);
        }
        return version;
    }
    type_id_t sty = type_shape(&k->c->types, sid);
    if (sty == TYPE_NONE) {
        ck_set_oom(k);
        return TYPE_ERROR;
    }
    return sty;
}

static int cmp_str_bytes(str_t a, str_t b) {
    size_t min_len = a.len < b.len ? a.len : b.len;
    int cmp = min_len > 0 ? memcmp(a.ptr, b.ptr, min_len) : 0;
    if (cmp != 0) {
        return cmp;
    }
    return a.len < b.len ? -1 : (a.len > b.len ? 1 : 0);
}

type_id_t ck_unnamed_shape(checker_t *k, anon_field_t *fields, uint32_t nfields) {
    /* Sort fields byte-wise by name for structural canonicalization and layout. */
    for (uint32_t i = 1; i < nfields; i++) {
        anon_field_t tmp = fields[i];
        uint32_t j = i;
        while (j > 0 && cmp_str_bytes(fields[j - 1].name, tmp.name) > 0) {
            fields[j] = fields[j - 1];
            j--;
        }
        fields[j] = tmp;
    }

    /* Build canonical structural key: `<nfields>|<name0>:<ty0>|...` */
    size_t key_cap = 24;
    for (uint32_t i = 0; i < nfields; i++) {
        key_cap += fields[i].name.len + 16;
    }
    char *key_buf = arena_alloc(k->c->arena, key_cap);
    if (key_buf == nullptr) {
        ck_set_oom(k);
        return TYPE_ERROR;
    }
    size_t klen = (size_t)snprintf(key_buf, key_cap, "%" PRIu32, nfields);
    for (uint32_t i = 0; i < nfields; i++) {
        klen += (size_t)snprintf(key_buf + klen, key_cap - klen, "|%.*s:%" PRIu32,
                                 STR_ARG(fields[i].name), fields[i].ty);
    }
    str_t skey = {.ptr = key_buf, .len = klen};

    void *existing = nullptr;
    shape_id_t sid = SHAPE_NONE;
    if (map_lookup(&k->anon_shapes, skey, &existing)) {
        sid = (shape_id_t)(uintptr_t)existing;
    } else {
        shape_info_t sh = {
            .name = {.ptr = "", .len = 0},
            .decl = NODE_NONE,
            .nfields = nfields,
            .is_anon = true,
            .decl_shape = SHAPE_NONE,
        };
        map_init(&sh.member_map, k->c->arena);
        if (nfields > 0 && !array_reserve(k->c->arena, &sh.members, nfields)) {
            ck_set_oom(k);
            return TYPE_ERROR;
        }
        for (uint32_t i = 0; i < nfields; i++) {
            shape_member_t mem = {
                .name = fields[i].name,
                .kind = MEMBER_FIELD,
                .bind_kind = BIND_TILDE,
                .field_index = i,
                .decl = NODE_NONE,
                .default_expr = NODE_NONE,
                .fn_node = NODE_NONE,
                .has_default = false,
            };
            (void)array_push(k->c->arena, &sh.members, mem);
            if (!map_put(&sh.member_map, fields[i].name, (void *)(uintptr_t)i)) {
                ck_set_oom(k);
                return TYPE_ERROR;
            }
        }
        type_id_t *ft = ck_alloc_u32(k->c->arena, nfields + 1);
        if (ft == nullptr) {
            ck_set_oom(k);
            return TYPE_ERROR;
        }
        for (uint32_t i = 0; i < nfields; i++) {
            ft[i] = fields[i].ty;
        }

        /* Build human-readable structural type name `{ f0: T0, f1: T1 }` or `{}`. */
        size_t dcap = 8;
        for (uint32_t i = 0; i < nfields; i++) {
            dcap += fields[i].name.len + 40;
        }
        char *dbuf = arena_alloc(k->c->arena, dcap);
        if (dbuf == nullptr) {
            ck_set_oom(k);
            return TYPE_ERROR;
        }
        size_t dlen = 0;
        if (nfields == 0) {
            memcpy(dbuf, "{}", 2);
            dlen = 2;
        } else {
            dlen = (size_t)snprintf(dbuf, dcap, "{ ");
            for (uint32_t i = 0; i < nfields; i++) {
                char tbuf[64];
                type_name(&k->c->types, fields[i].ty, tbuf, sizeof tbuf);
                dlen += (size_t)snprintf(dbuf + dlen, dcap - dlen, "%s%.*s: %s",
                                         i > 0 ? ", " : "", STR_ARG(fields[i].name), tbuf);
            }
            dlen += (size_t)snprintf(dbuf + dlen, dcap - dlen, " }");
        }
        sid = add_shape(k, sh, (str_t){.ptr = dbuf, .len = dlen}, ft);
        if (sid == SHAPE_NONE) {
            return TYPE_ERROR;
        }
        if (!map_put(&k->anon_shapes, skey, (void *)(uintptr_t)sid)) {
            ck_set_oom(k);
            return TYPE_ERROR;
        }
    }

    type_id_t sty = type_shape(&k->c->types, sid);
    if (sty == TYPE_NONE) {
        ck_set_oom(k);
        return TYPE_ERROR;
    }
    return sty;
}

/*
 * Checks a bare anonymous object literal `{ k: v, ... }`.
 *
 * Anonymous objects are structural stack value types represented as synthesized
 * `shape_info_t` entries with `is_anon = true`, empty `name`, fields sorted
 * byte-wise by name, and every field mutable (`BIND_TILDE`). Two literals with
 * the same sorted field names and types share one canonical `shape_id_t`.
 */
type_id_t ck_check_object(checker_t *k, node_id_t id, const ast_node_t *node, type_id_t hint) {
    (void)node;
    node_list_t raw = ast_kids(k->c->ast, id);
    shape_id_t hint_sid = SHAPE_NONE;
    if (type_is_shape(&k->c->types, hint)) {
        shape_id_t hs = type_shape_id(&k->c->types, hint);
        if (hs < k->c->names.shapes.len && k->c->names.shapes.items[hs].is_anon) {
            hint_sid = hs;
        }
    }

    anon_field_t *fields = raw.len > 0 ? arena_alloc(k->c->arena, raw.len * sizeof *fields)
                                       : nullptr;
    if (raw.len > 0 && fields == nullptr) {
        ck_set_oom(k);
        return TYPE_ERROR;
    }
    uint32_t nfields = 0;
    bool saw_err = false;
    bool saw_unk = false;

    for (uint32_t i = 0; i < raw.len; i++) {
        const ast_node_t *f = ast_get(k->c->ast, raw.items[i]);
        if (f == nullptr || f->kind != AST_OBJ_FIELD) {
            continue;
        }
        str_t key = ast_node_text(k->c->ast, f->a);
        type_id_t fhint = TYPE_NONE;
        if (hint_sid != SHAPE_NONE) {
            const shape_member_t *hmem = resolve_find_member(&k->c->names, hint_sid, key);
            if (hmem != nullptr && hmem->kind == MEMBER_FIELD) {
                fhint = k->c->shape_field_types[hint_sid][hmem->field_index];
            }
        }
        type_id_t vty = check_deciding_value(k, key, f->b, fhint);
        if (vty == TYPE_ERROR) {
            saw_err = true;
            continue;
        }
        if (vty == TYPE_UNKNOWN) {
            saw_unk = true;
            continue;
        }
        /* Skip duplicate field names (already diagnosed by resolve). */
        bool dup = false;
        for (uint32_t j = 0; j < nfields; j++) {
            if (str_eq(fields[j].name, key)) {
                dup = true;
                break;
            }
        }
        if (!dup) {
            fields[nfields++] = (anon_field_t){.name = key, .ty = vty};
        }
    }

    if (saw_err) {
        return TYPE_ERROR;
    }
    if (saw_unk) {
        return TYPE_UNKNOWN;
    }

    type_id_t type = ck_unnamed_shape(k, fields, nfields);
    if (type != TYPE_ERROR && !k->in_hole && id < k->c->ast->nodes.len) {
        k->c->names.shape_of[id] = type_shape_id(&k->c->types, type);
    }
    return type;
}

/* Types a field read (`AST_FIELD`) or receiver read (`AST_RECEIVER`) outside a call callee. */
type_id_t ck_check_field_or_receiver(checker_t *k, node_id_t id, const ast_node_t *node) {
    if (node->kind == AST_FIELD && (k->c->names.flags[id] & RESOLVE_F_MOD_REF) != 0) {
        symbol_id_t sym_id = k->c->names.symbol_of[id];
        if (sym_id == SYMBOL_NONE) {
            return TYPE_ERROR;
        }
        const symbol_t *sym = &k->c->names.symbols.items[sym_id];
        if (sym->fn_value != NODE_NONE) {
            return ck_fn_type(k, sym->fn_value);
        }
        if (sym->kind == BIND_HASH) {
            return ck_constant_type(k, sym_id);
        }
        if (sym->fn == k->inst->key.fn.node) {
            type_id_t st = k->inst->slot_types[sym->slot.index];
            return st == TYPE_NONE ? TYPE_ERROR : st;
        }
        return TYPE_ERROR;
    }
    if (ck_c_const(k, id) != nullptr) {
        return ck_c_const_type(k, ck_c_const(k, id));
    }
    type_id_t base_ty = TYPE_ERROR;
    node_id_t name_node = NODE_NONE;
    if (node->kind == AST_RECEIVER && k->result_type != TYPE_NONE) {
        base_ty = ck_result_value(k, id);
        if (node->a == NODE_NONE) {
            return base_ty;
        }
        name_node = node->a;
    } else if (node->kind == AST_RECEIVER) {
        base_ty = ck_receiver_type(k, id);
        if (node->a == NODE_NONE) {
            return base_ty;
        }
        name_node = node->a;
    } else {
        base_ty = ck_check_expr(k, node->a);
        name_node = node->b;
    }
    if (type_is_sentinel(base_ty)) {
        if (base_ty == TYPE_UNKNOWN) {
            ck_saw_unknown(k);
        }
        return base_ty;
    }
    str_t fname = ast_node_text(k->c->ast, name_node);
    if ((type_is_list(&k->c->types, base_ty) || type_is_str_like(base_ty)) &&
        str_eq_cstr(fname, "len")) {
        return TYPE_I64;
    }
    if (ck_c_record(k, base_ty) != UINT32_MAX) {
        return ck_check_c_field(k, name_node, ck_c_record(k, base_ty), fname);
    }
    if (!type_is_shape(&k->c->types, base_ty)) {
        char a[32];
        const char *note = node->kind == AST_RECEIVER && k->result_type != TYPE_NONE
                               ? " ('.' in a '^' or '!' clause is the returned value)"
                               : "";
        REPORT(k, name_node, "cannot access field '%.*s' on value of type %s%s",
               STR_ARG(fname), ck_tname(k, base_ty, a), note);
        return TYPE_ERROR;
    }
    shape_id_t sid = type_shape_id(&k->c->types, base_ty);
    const shape_info_t *shape = &k->c->names.shapes.items[sid];
    const shape_member_t *mem = resolve_find_member(&k->c->names, sid, fname);
    if (mem == nullptr) {
        REPORT(k, name_node, "shape '%.*s' has no field or method '%.*s'",
               STR_ARG(shape->name), STR_ARG(fname));
        return TYPE_ERROR;
    }
    if (mem->kind == MEMBER_METHOD) {
        REPORT(k, name_node, "method '%.*s' of shape '%.*s' is not a value (call it with '()')",
               STR_ARG(fname), STR_ARG(shape->name));
        return TYPE_ERROR;
    }
    type_id_t ft = ck_field_type(k, sid, mem->field_index);
    if (ft != TYPE_NONE && !type_is_sentinel(ft) && ck_type_has_pending(&k->c->types, ft)) {
        ft = ck_unwrap_pending(k, ft);
        set_field_type(k, sid, mem->field_index, ft);
    }
    if (ft == TYPE_UNKNOWN || ck_type_has_pending(&k->c->types, ft)) {
        ck_saw_unknown(k);
    }
    return ft;
}

/*
 * Checks a method call `x.m(args)` or `.m(args)` whose argument buffer starts
 * at `base` (reserving `base + 0` for the implicit receiver).
 */


void ck_check_shape_methods(checker_t *k, node_id_t stmt_id) {
    (void)k;
    (void)stmt_id;
    /* Method bodies are checked lazily on first call, just like free functions. */
}

