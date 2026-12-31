/*
 * lsp/describe.c - What is at a place in a program: its type, and where it is made.
 *
 * A place leads to a name (`spot_t`), and the name to what it stands for (`thing_t`), from the
 * tables of the checker. A name in a text such as "{count}" has tables of its own.
 */

#include "lsp/program.h"

#include <string.h>

/* A name in the source, and the tables that know about it. */
typedef struct spot_t {
    const lsp_program_t *p;
    const lsp_file_t *file;

    /* The tree with the name. For a text it is that of the expression in it. */
    const ast_t *ast;
    const symbol_id_t *symbol_of;
    const shape_id_t *shape_of;
    const uint32_t *member_of;
    const uint32_t *flags;
    node_id_t lo;
    node_id_t hi;
    uint32_t base;     /* where that source starts in all sources */
    node_id_t text;    /* the text that it is in, or NODE_NONE */
    uint32_t piece;    /* and which piece of that */

    uint32_t token;
    node_id_t name;    /* the AST_IDENT */
    node_id_t parent;  /* the node that has it, and so on; or NODE_NONE */
    node_id_t outer;
    node_id_t outmost;
} spot_t;

typedef enum : uint8_t {
    THING_NONE,
    THING_VALUE, /* only its type is known, as for `.len` of a list */
    THING_SYMBOL,
    THING_MEMBER,
    THING_SHAPE,
    THING_MODULE,
    THING_C_FN,
} thing_kind_t;

typedef struct thing_t {
    thing_kind_t kind;
    uint32_t index;  /* the symbol, shape, module or C function */
    uint32_t member; /* THING_MEMBER: which one of the shape `index` */
    node_id_t node;  /* what has the type of it, or NODE_NONE */
    node_id_t call;  /* the call of it there, or NODE_NONE */
} thing_t;

/* Types and functions of one name: a function has several when its calls differ. */
constexpr uint32_t MAX_SHOWN = 4;

typedef struct found_t {
    uint32_t items[MAX_SHOWN];
    uint32_t len;
    uint32_t more; /* those that did not fit */
} found_t;

static void add_found(found_t *found, uint32_t item) {
    for (uint32_t i = 0; i < found->len; i++) {
        if (found->items[i] == item) {
            return;
        }
    }
    if (found->len < MAX_SHOWN) {
        found->items[found->len++] = item;
    } else {
        found->more++;
    }
}

static bool has_child(const ast_t *ast, node_id_t id, node_id_t child) {
    const ast_node_t *node = ast_get(ast, id);
    if (node->a == child || node->b == child || node->c == child) {
        return true;
    }
    node_list_t kids = ast_kids(ast, id);
    for (uint32_t i = 0; i < kids.len; i++) {
        if (kids.items[i] == child) {
            return true;
        }
    }
    return false;
}

static node_id_t parent_of(const spot_t *s, node_id_t child) {
    for (node_id_t id = s->lo; id < s->hi && child != NODE_NONE; id++) {
        if (has_child(s->ast, id, child)) {
            return id;
        }
    }
    return NODE_NONE;
}

static ast_kind_t kind_of(const spot_t *s, node_id_t id) {
    const ast_node_t *node = ast_get(s->ast, id);
    return node != nullptr ? node->kind : AST_ERROR;
}

/* The last token that starts at or before the byte `offset` of the tree's source. */
static uint32_t token_before(const ast_t *ast, uint32_t offset) {
    uint32_t lo = 0;
    uint32_t hi = ast->ntokens;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (ast->tokens[mid].offset <= offset) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return lo > 0 ? lo - 1 : 0;
}

/* Finds the name at `offset`, or the one that ends there, as next to a cursor behind it. */
static bool find_name(spot_t *s, uint32_t offset) {
    if (s->ast->ntokens == 0) {
        return false;
    }
    uint32_t at = token_before(s->ast, offset);
    if (at > 0 && s->ast->tokens[at].kind != TOK_IDENT && s->ast->tokens[at].offset == offset) {
        at--;
    }
    const token_t *token = &s->ast->tokens[at];
    if (token->kind != TOK_IDENT || offset < token->offset ||
        offset > token->offset + token->len) {
        return false;
    }
    s->token = at;
    for (node_id_t id = s->lo; id < s->hi; id++) {
        const ast_node_t *node = ast_get(s->ast, id);
        if (node->kind == AST_IDENT && node->first_token == at) {
            s->name = id;
            s->parent = parent_of(s, id);
            s->outer = parent_of(s, s->parent);
            s->outmost = parent_of(s, s->outer);
            return true;
        }
    }
    return false;
}

/* Goes from a text at `offset` to the expression in it that is there, if there is one. */
static bool enter_text(spot_t *s, uint32_t offset) {
    const resolve_t *names = &s->p->check.names;
    const token_t *token = &s->ast->tokens[token_before(s->ast, offset)];
    if (token->kind != TOK_STRING && token->kind != TOK_BYTES && token->kind != TOK_LOCATOR) {
        return false;
    }
    for (node_id_t id = s->lo; id < s->hi; id++) {
        const ast_node_t *node = ast_get(s->ast, id);
        const interp_info_t *info = names->interp_of[id];
        if (info == nullptr || &s->ast->tokens[node->first_token] != token) {
            continue;
        }
        for (uint32_t i = 0; i < info->npieces; i++) {
            const interp_piece_t *piece = &info->pieces[i];
            if (piece->is_hole && piece->hole_expr != NODE_NONE && offset >= piece->offset &&
                offset <= piece->offset + piece->text.len) {
                s->ast = &piece->hole_ast;
                s->symbol_of = piece->symbol_of;
                s->shape_of = piece->shape_of;
                s->member_of = piece->member_of;
                s->flags = piece->flags;
                s->lo = 0;
                s->hi = (node_id_t)piece->hole_ast.nodes.len;
                s->base = (uint32_t)piece->offset;
                s->text = id;
                s->piece = i;
                return true;
            }
        }
    }
    return false;
}

static bool find_spot(const lsp_program_t *p, const lsp_file_t *file, uint32_t offset,
                      spot_t *out) {
    if (!p->is_checked) {
        return false;
    }
    const resolve_t *names = &p->check.names;
    *out = (spot_t){
        .p = p,
        .file = file,
        .ast = &p->graph.ast,
        .symbol_of = names->symbol_of,
        .shape_of = names->shape_of,
        .member_of = names->member_of,
        .flags = names->flags,
        .lo = file->node_lo,
        .hi = file->node_hi,
        .text = NODE_NONE,
        .name = NODE_NONE,
        .parent = NODE_NONE,
        .outer = NODE_NONE,
        .outmost = NODE_NONE,
    };
    offset += file->src_lo;
    if (enter_text(out, offset)) {
        offset -= out->base;
    }
    return find_name(out, offset);
}

/* The types and the called functions of the nodes that `inst` has for the spot's tree. */
static bool tables_of(const spot_t *s, const fn_instance_t *inst, const type_id_t **types,
                      const instance_id_t **targets, node_id_t *lo, uint32_t *count) {
    *types = inst->types;
    *targets = inst->targets;
    *lo = inst->lo;
    *count = inst->count;
    if (s->text == NODE_NONE) {
        return inst->types != nullptr;
    }
    if (inst->interp_types == nullptr || s->text < inst->lo ||
        s->text - inst->lo >= inst->count || inst->interp_types[s->text - inst->lo] == nullptr) {
        return false;
    }
    const interp_instance_t *text = inst->interp_types[s->text - inst->lo];
    if (s->piece >= text->nholes || text->holes[s->piece].types == nullptr) {
        return false;
    }
    *types = text->holes[s->piece].types;
    *targets = text->holes[s->piece].targets;
    *lo = 0;
    *count = text->holes[s->piece].count;
    return true;
}

static void add_type(found_t *found, type_id_t type) {
    if (type != TYPE_NONE && type != TYPE_ERROR && type != TYPE_UNKNOWN) {
        add_found(found, type);
    }
}

static found_t types_of(const spot_t *s, node_id_t node) {
    found_t found = {};
    for (size_t i = 0; i < s->p->check.instances.len && node != NODE_NONE; i++) {
        const type_id_t *types = nullptr;
        const instance_id_t *targets = nullptr;
        node_id_t lo = 0;
        uint32_t count = 0;
        if (tables_of(s, s->p->check.instances.items[i], &types, &targets, &lo, &count) &&
            node >= lo && node - lo < count) {
            add_type(&found, types[node - lo]);
        }
    }
    return found;
}

/* The versions of a function that the call `node` calls. */
static found_t called_at(const spot_t *s, node_id_t node) {
    found_t found = {};
    for (size_t i = 0; i < s->p->check.instances.len && node != NODE_NONE; i++) {
        const type_id_t *types = nullptr;
        const instance_id_t *targets = nullptr;
        node_id_t lo = 0;
        uint32_t count = 0;
        if (tables_of(s, s->p->check.instances.items[i], &types, &targets, &lo, &count) &&
            node >= lo && node - lo < count && targets[node - lo] != INSTANCE_NONE) {
            add_found(&found, targets[node - lo]);
        }
    }
    return found;
}

static str_t name_of(const spot_t *s) {
    return ast_token_text(s->ast, s->token);
}

/* The module that `name` stands for in the file, as `/ std/str` makes it for `str`. */
static thing_t module_named(const spot_t *s, str_t name) {
    const axon_module_t *mod = &s->p->graph.modules.items[s->file->mod];
    for (size_t i = 0; i < mod->imports.len; i++) {
        if (str_eq(mod->imports.items[i].bind_name, name) &&
            mod->imports.items[i].target_mod != MODULE_NONE) {
            return (thing_t){.kind = THING_MODULE, .index = mod->imports.items[i].target_mod};
        }
    }
    return (thing_t){};
}

static thing_t symbol_thing(const spot_t *s, symbol_id_t id, node_id_t node) {
    const resolve_t *names = &s->p->check.names;
    if (id == SYMBOL_NONE || id >= names->symbols.len) {
        return (thing_t){};
    }
    const symbol_t *symbol = &names->symbols.items[id];
    if (symbol->kind == BIND_MODULE) {
        return (thing_t){.kind = THING_MODULE, .index = symbol->mod_id};
    }
    return (thing_t){.kind = THING_SYMBOL, .index = id, .node = node};
}

static thing_t member_thing(const spot_t *s, shape_id_t shape, str_t name, node_id_t node) {
    const resolve_t *names = &s->p->check.names;
    void *index = nullptr;
    if (shape >= names->shapes.len) {
        return (thing_t){};
    }
    const shape_info_t *info = &names->shapes.items[shape];
    if (info->is_c || info->is_anon || !map_lookup(&info->member_map, name, &index)) {
        return (thing_t){.kind = THING_VALUE, .node = node};
    }
    return (thing_t){
        .kind = THING_MEMBER,
        .index = shape,
        .member = (uint32_t)(uintptr_t)index,
        .node = node,
    };
}

/* The shape of the values of `node`, or SHAPE_NONE. */
static shape_id_t shape_at(const spot_t *s, node_id_t node) {
    found_t types = types_of(s, node);
    for (uint32_t i = 0; i < types.len; i++) {
        if (type_is_shape(&s->p->check.types, types.items[i])) {
            return type_shape_id(&s->p->check.types, types.items[i]);
        }
    }
    return SHAPE_NONE;
}

/* A name that a module gives with `\`. */
static thing_t exported_thing(const spot_t *s) {
    const resolve_t *names = &s->p->check.names;
    for (size_t i = 0; i < names->symbols.len; i++) {
        const symbol_t *symbol = &names->symbols.items[i];
        if (symbol->global && !symbol->is_capture && symbol->decl >= s->lo &&
            symbol->decl < s->hi && str_eq(symbol->name, name_of(s))) {
            return symbol_thing(s, (symbol_id_t)i, symbol->decl);
        }
    }
    for (size_t i = 0; i < names->shapes.len; i++) {
        const shape_info_t *shape = &names->shapes.items[i];
        if (!shape->is_anon && !shape->is_c && shape->decl >= s->lo && shape->decl < s->hi &&
            str_eq(shape->name, name_of(s))) {
            return (thing_t){.kind = THING_SHAPE, .index = (uint32_t)i};
        }
    }
    return (thing_t){};
}

static thing_t field_thing(const spot_t *s, node_id_t call) {
    const ast_node_t *field = ast_get(s->ast, s->parent);
    if ((s->flags[s->parent] & RESOLVE_F_MOD_REF) != 0) {
        return symbol_thing(s, s->symbol_of[s->parent], s->parent);
    }
    if (call != NODE_NONE && (s->flags[call] & RESOLVE_F_C_CALL) != 0) {
        return (thing_t){.kind = THING_C_FN, .index = s->member_of[call]};
    }
    shape_id_t shape = shape_at(s, field->a);
    return shape == SHAPE_NONE ? (thing_t){.kind = THING_VALUE, .node = s->parent}
                               : member_thing(s, shape, name_of(s), s->parent);
}

/* What the name stands for, going by what it is a part of. */
static thing_t find_thing(const spot_t *s) {
    const ast_node_t *parent = ast_get(s->ast, s->parent);
    thing_t thing = {};
    if (parent == nullptr) {
        return symbol_thing(s, s->symbol_of[s->name], s->name);
    }
    node_id_t callee = parent->kind == AST_FIELD || parent->kind == AST_RECEIVER ? s->parent
                                                                                 : s->name;
    node_id_t above = callee == s->name ? s->parent : s->outer;
    bool is_called = kind_of(s, above) == AST_CALL && ast_get(s->ast, above)->a == callee;
    node_id_t call = is_called ? above : NODE_NONE;
    shape_id_t shape = s->shape_of[s->parent];
    switch (parent->kind) {
    case AST_FIELD:
        thing = parent->b == s->name ? field_thing(s, call)
                                     : symbol_thing(s, s->symbol_of[s->name], s->name);
        break;
    case AST_RECEIVER:
        thing = shape != SHAPE_NONE ? member_thing(s, shape, name_of(s), s->parent)
                                    : (thing_t){.kind = THING_VALUE, .node = s->parent};
        break;
    case AST_OBJ_FIELD:
        if (parent->a == s->name) {
            shape = kind_of(s, s->outmost) == AST_NAMED_STRUCT ? s->shape_of[s->outmost]
                                                               : SHAPE_NONE;
            thing = shape != SHAPE_NONE ? member_thing(s, shape, name_of(s), parent->b)
                                        : (thing_t){.kind = THING_VALUE, .node = parent->b};
        } else {
            thing = symbol_thing(s, s->symbol_of[s->name], s->name);
        }
        break;
    case AST_PATH:
        if (kind_of(s, s->outer) == AST_NAMED_STRUCT) {
            node_list_t parts = ast_kids(s->ast, s->parent);
            shape = s->shape_of[s->outer];
            if (parts.items[parts.len - 1] == s->name && shape != SHAPE_NONE) {
                thing = (thing_t){.kind = THING_SHAPE, .index = shape};
            }
        } else if (kind_of(s, s->outer) == AST_IMPORT) {
            node_list_t parts = ast_kids(s->ast, s->outer);
            thing = module_named(s, ast_node_text(s->ast, parts.items[parts.len - 1]));
        }
        break;
    case AST_PERCENT_SHAPE:
    case AST_AT_SHAPE:
        if (parent->a == s->name && shape != SHAPE_NONE) {
            thing = (thing_t){.kind = THING_SHAPE, .index = shape};
        } else if (shape != SHAPE_NONE) {
            thing = member_thing(s, shape, name_of(s), NODE_NONE);
        }
        break;
    case AST_EXPORT:
        thing = exported_thing(s);
        break;
    case AST_BIND_ITEM:
        if (parent->a != s->name) {
            thing = symbol_thing(s, s->symbol_of[s->name], s->name);
        } else if (s->symbol_of[s->parent] != SYMBOL_NONE) {
            thing = symbol_thing(s, s->symbol_of[s->parent], s->parent);
        } else if (shape != SHAPE_NONE && s->member_of[s->parent] != UINT32_MAX) {
            thing = member_thing(s, shape, name_of(s), s->parent);
        }
        break;
    case AST_CAST:
    case AST_TAGGED:
        if (parent->a == s->name) {
            thing = (thing_t){.kind = THING_VALUE, .node = s->parent};
        } else {
            thing = symbol_thing(s, s->symbol_of[s->name], s->name);
        }
        break;
    default:
        thing = symbol_thing(s, s->symbol_of[s->name], s->name);
        if (thing.kind == THING_NONE && parent->a == s->name) {
            thing = symbol_thing(s, s->symbol_of[s->parent], s->parent);
        }
        break;
    }
    if (thing.kind == THING_NONE &&
        (parent->kind != AST_FIELD || parent->a == s->name || parent->kind == AST_PATH)) {
        thing = module_named(s, name_of(s));
    }
    thing.call = call;
    return thing;
}

/* The symbol that the function around it has for what a function uses from there. */
static const symbol_t *own_symbol(const lsp_program_t *p, symbol_id_t id) {
    const resolve_t *names = &p->check.names;
    const symbol_t *symbol = &names->symbols.items[id];
    if (symbol->is_capture && symbol->decl < p->graph.ast.nodes.len) {
        symbol_id_t own = names->symbol_of[symbol->decl];
        if (own != SYMBOL_NONE && str_eq(names->symbols.items[own].name, symbol->name)) {
            return &names->symbols.items[own];
        }
    }
    return symbol;
}

/* The name in the declaration `decl`. */
static node_id_t name_node_of(const ast_t *ast, node_id_t decl) {
    const ast_node_t *node = ast_get(ast, decl);
    if (node == nullptr) {
        return NODE_NONE;
    }
    const ast_node_t *first = ast_get(ast, node->a);
    return node->kind != AST_IDENT && first != nullptr && first->kind == AST_IDENT ? node->a
                                                                                   : decl;
}

/* Where the declaration `decl` in all sources is, if that has the name `name`. */
static bool place_of_decl(const lsp_program_t *p, node_id_t decl, str_t name, lsp_place_t *out) {
    node_id_t at = name_node_of(&p->graph.ast, decl);
    str_t text = ast_node_text(&p->graph.ast, at);
    if (at == NODE_NONE || !str_eq(text, name)) {
        return false; /* it is in a text, whose nodes have numbers of their own */
    }
    for (size_t i = 0; i < p->files.len; i++) {
        const lsp_file_t *file = &p->files.items[i];
        if (at >= file->node_lo && at < file->node_hi) {
            const token_t *token = ast_token(&p->graph.ast, ast_get(&p->graph.ast, at)->first_token);
            *out = (lsp_place_t){
                .path = file->path,
                .text = file->text,
                .start = token->offset - file->src_lo,
                .end = token->offset - file->src_lo + token->len,
            };
            return true;
        }
    }
    return false;
}

/* Where the thing is made. */
static bool place_of_thing(const lsp_program_t *p, thing_t thing, lsp_place_t *out) {
    const resolve_t *names = &p->check.names;
    switch (thing.kind) {
    case THING_SYMBOL: {
        const symbol_t *symbol = own_symbol(p, thing.index);
        return place_of_decl(p, symbol->decl, symbol->name, out);
    }
    case THING_MEMBER: {
        const shape_member_t *member =
            &names->shapes.items[thing.index].members.items[thing.member];
        return place_of_decl(p, member->decl, member->name, out);
    }
    case THING_SHAPE:
        return place_of_decl(p, names->shapes.items[thing.index].decl,
                             names->shapes.items[thing.index].name, out);
    case THING_MODULE:
        for (size_t i = 0; i < p->files.len; i++) {
            if (p->files.items[i].mod == thing.index) {
                *out = (lsp_place_t){.path = p->files.items[i].path,
                                     .text = p->files.items[i].text};
                return true;
            }
        }
        return false;
    default:
        return false;
    }
}

bool lsp_definition(const lsp_program_t *program, const lsp_file_t *file, uint32_t offset,
                    lsp_place_t *out) {
    spot_t spot;
    return find_spot(program, file, offset, &spot) &&
           place_of_thing(program, find_thing(&spot), out);
}

/* Writes the name of a type. A function that has no type of its own is `fn`. */
static void write_type(FILE *out, const lsp_program_t *p, type_id_t type) {
    char name[512];
    type_name(&p->check.types, type, name, sizeof name);
    for (const char *at = name; *at != '\0';) {
        if (strncmp(at, "fn#", 3) == 0) {
            fputs("fn", out);
            at += 3 + strspn(at + 3, "0123456789");
        } else {
            fputc(*at++, out);
        }
    }
}

static void write_types(FILE *out, const lsp_program_t *p, const found_t *types) {
    for (uint32_t i = 0; i < types->len; i++) {
        fputs(i > 0 ? " or " : ": ", out);
        write_type(out, p, types->items[i]);
    }
    if (types->more > 0) {
        fputs(" or others", out);
    }
}

/* Writes a function and its parameters, with their types if it is called as `inst`. */
static void write_fn(FILE *out, const lsp_program_t *p, str_t shape, str_t name, node_id_t fn,
                     const fn_instance_t *inst) {
    node_list_t params = ast_kids(&p->graph.ast, fn);
    if (shape.len > 0) {
        fprintf(out, "%.*s.", STR_ARG(shape));
    }
    fprintf(out, "%.*s(", STR_ARG(name));
    /* A method gets its value as the first argument. */
    uint32_t skip = inst != nullptr && inst->key.nargs > params.len ? inst->key.nargs - params.len
                                                                    : 0;
    for (uint32_t i = 0; i < params.len; i++) {
        str_t param = ast_node_text(&p->graph.ast, params.items[i]);
        fprintf(out, "%s%.*s", i > 0 ? ", " : "", STR_ARG(param));
        if (inst != nullptr && skip + i < inst->key.nargs) {
            fputs(": ", out);
            write_type(out, p, inst->key.args[skip + i]);
        }
    }
    fputc(')', out);
    if (inst != nullptr && inst->return_type > TYPE_UNKNOWN && inst->return_type != TYPE_UNIT) {
        fputs(" -> ", out);
        write_type(out, p, inst->return_type);
    }
    fputc('\n', out);
}

/* Writes the versions of a function: the one called at the spot, or else all of them. */
static void write_fns(FILE *out, const spot_t *s, str_t shape, str_t name, node_id_t fn,
                      node_id_t call) {
    const check_t *check = &s->p->check;
    found_t found = called_at(s, call);
    bool is_called = found.len > 0;
    for (size_t i = 0; i < check->instances.len && !is_called; i++) {
        if (check->instances.items[i]->key.fn.node == fn) {
            add_found(&found, (uint32_t)i);
        }
    }
    for (uint32_t i = 0; i < found.len; i++) {
        write_fn(out, s->p, shape, name, fn, check->instances.items[found.items[i]]);
    }
    if (found.len == 0) {
        write_fn(out, s->p, shape, name, fn, nullptr);
    } else if (found.more > 0) {
        fprintf(out, "; and %u more\n", found.more);
    }
}

static bool is_fn(const lsp_program_t *p, node_id_t node) {
    const ast_node_t *value = ast_get(&p->graph.ast, node);
    return value != nullptr && value->kind == AST_FUNCTION;
}

/* The types that the variable has where it is made. */
static found_t types_of_symbol(const lsp_program_t *p, const symbol_t *symbol) {
    found_t found = {};
    for (size_t i = 0; i < p->check.instances.len; i++) {
        const fn_instance_t *inst = p->check.instances.items[i];
        if (inst->key.fn.node == symbol->fn && symbol->slot.index < inst->nslots &&
            inst->slot_types != nullptr) {
            add_type(&found, inst->slot_types[symbol->slot.index]);
        }
    }
    return found;
}

static void write_symbol(FILE *out, const spot_t *s, thing_t thing) {
    const lsp_program_t *p = s->p;
    const symbol_t *symbol = own_symbol(p, thing.index);
    lsp_place_t place;
    bool is_known = place_of_decl(p, symbol->decl, symbol->name, &place);
    const ast_node_t *decl = is_known ? ast_get(&p->graph.ast, symbol->decl) : nullptr;
    bool is_item = decl != nullptr && decl->kind == AST_BIND_ITEM;
    if (is_item && is_fn(p, decl->b)) {
        write_fns(out, s, (str_t){}, symbol->name, decl->b, thing.call);
        return;
    }
    if (symbol->kind != BIND_PARAM) {
        fprintf(out, "%s ", bind_kind_name(symbol->kind));
    }
    fprintf(out, "%.*s", STR_ARG(symbol->name));
    found_t types = types_of(s, thing.node);
    if (types.len == 0) {
        types = types_of_symbol(p, symbol);
    }
    write_types(out, p, &types);
    str_t value = is_item ? ast_node_text(&p->graph.ast, decl->b) : (str_t){};
    if (symbol->kind == BIND_HASH && value.len > 0 && value.len <= 60 &&
        memchr(value.ptr, '\n', value.len) == nullptr) {
        fprintf(out, " = %.*s", STR_ARG(value));
    }
    fputc('\n', out);
}

static void write_field(FILE *out, const lsp_program_t *p, shape_id_t shape,
                        const shape_member_t *field) {
    found_t types = {};
    add_type(&types, check_field_type(&p->check, shape, field->field_index));
    fprintf(out, "%s %.*s", bind_kind_name(field->bind_kind), STR_ARG(field->name));
    write_types(out, p, &types);
}

static void write_member(FILE *out, const spot_t *s, thing_t thing) {
    const shape_info_t *shape = &s->p->check.names.shapes.items[thing.index];
    const shape_member_t *member = &shape->members.items[thing.member];
    if (member->kind == MEMBER_METHOD) {
        write_fns(out, s, shape->name, member->name, member->fn_node, thing.call);
        return;
    }
    fprintf(out, "%s %.*s.%.*s", bind_kind_name(member->bind_kind), STR_ARG(shape->name),
            STR_ARG(member->name));
    found_t types = types_of(s, thing.node);
    if (types.len == 0) {
        add_type(&types, check_field_type(&s->p->check, thing.index, member->field_index));
    }
    write_types(out, s->p, &types);
    fputc('\n', out);
}

static void write_shape(FILE *out, const lsp_program_t *p, shape_id_t id) {
    const shape_info_t *shape = &p->check.names.shapes.items[id];
    fprintf(out, "%% %.*s {\n", STR_ARG(shape->name));
    for (size_t i = 0; i < shape->members.len; i++) {
        const shape_member_t *member = &shape->members.items[i];
        fputs("  ", out);
        if (member->kind == MEMBER_METHOD) {
            write_fn(out, p, (str_t){}, member->name, member->fn_node, nullptr);
        } else {
            write_field(out, p, id, member);
            fputc('\n', out);
        }
    }
    fputs("}\n", out);
}

static void write_c_fn(FILE *out, const lsp_program_t *p, uint32_t index) {
    const c_table_t *c = p->graph.c;
    const c_fn_t *fn = &c->fns.items[index];
    fprintf(out, "%s(", fn->symbol);
    for (uint32_t i = 0; i < fn->nparams; i++) {
        const char *name = c->types.items[fn->params[i].type].name;
        fprintf(out, "%s%s", i > 0 ? ", " : "", name != nullptr ? name : "?");
    }
    fputc(')', out);
    const c_type_t *ret = fn->ret.type < c->types.len ? &c->types.items[fn->ret.type] : nullptr;
    if (ret != nullptr && ret->kind != C_VOID && ret->name != nullptr) {
        fprintf(out, " -> %s", ret->name);
    }
    fputc('\n', out);
}

/* Writes the import that names the module in this file. */
static void write_module(FILE *out, const spot_t *s, module_id_t id) {
    const axon_module_t *mod = &s->p->graph.modules.items[s->file->mod];
    for (size_t i = 0; i < mod->imports.len; i++) {
        if (mod->imports.items[i].target_mod == id) {
            str_t import = ast_node_text(&s->p->graph.ast, mod->imports.items[i].import_node);
            fprintf(out, "%.*s\n", STR_ARG(import));
            return;
        }
    }
}

/* Writes text so that Markdown shows it as it is. */
static void write_plain(FILE *out, str_t text, bool markdown) {
    for (size_t i = 0; i < text.len; i++) {
        if (markdown && strchr("\\*_<[#`|", text.ptr[i]) != nullptr && text.ptr[i] != '\0') {
            fputc('\\', out);
        }
        fputc(text.ptr[i], out);
    }
}

/* Writes the comment whose lines start with the one at `start`, without the `;`. */
static void write_comment(FILE *out, str_t text, size_t start, bool markdown) {
    for (size_t at = start; at < text.len;) {
        size_t end = text.len;
        const char *stop = memchr(text.ptr + at, '\n', text.len - at);
        if (stop != nullptr) {
            end = (size_t)(stop - text.ptr);
        }
        str_t line = str_slice(text, at, end);
        while (line.len > 0 && (line.ptr[0] == ' ' || line.ptr[0] == '\t')) {
            line = str_slice(line, 1, line.len);
        }
        if (line.len == 0 || line.ptr[0] != ';') {
            return;
        }
        line = str_slice(line, line.len > 1 && line.ptr[1] == ' ' ? 2 : 1, line.len);
        if (line.len > 0 && line.ptr[line.len - 1] == '\r') {
            line.len--;
        }
        write_plain(out, line, markdown);
        fputc('\n', out);
        at = end + 1;
    }
}

/* Where the comment right above the line of `offset` starts, or SIZE_MAX if there is none. */
static size_t comment_above(str_t text, size_t offset) {
    size_t line = offset;
    while (line > 0 && text.ptr[line - 1] != '\n') {
        line--;
    }
    size_t found = SIZE_MAX;
    while (line > 0) {
        size_t above = line - 1;
        while (above > 0 && text.ptr[above - 1] != '\n') {
            above--;
        }
        size_t first = above;
        while (first < line && (text.ptr[first] == ' ' || text.ptr[first] == '\t')) {
            first++;
        }
        if (text.ptr[first] != ';') {
            break;
        }
        found = above;
        line = above;
    }
    return found;
}

bool lsp_describe(const lsp_program_t *program, const lsp_file_t *file, uint32_t offset,
                  bool markdown, FILE *out, lsp_place_t *where) {
    spot_t spot;
    if (!find_spot(program, file, offset, &spot)) {
        return false;
    }
    thing_t thing = find_thing(&spot);
    found_t types = types_of(&spot, thing.node);
    /* What the language itself can do with a value, such as `put` of a map. */
    bool is_built_in = thing.kind == THING_VALUE && types.len == 0 && thing.call != NODE_NONE &&
                       kind_of(&spot, spot.parent) == AST_FIELD;
    if (is_built_in) {
        types = types_of(&spot, ast_get(spot.ast, spot.parent)->a);
    }
    if (thing.kind == THING_NONE || (thing.kind == THING_VALUE && types.len == 0)) {
        return false;
    }
    const token_t *token = &spot.ast->tokens[spot.token];
    uint32_t start = token->offset + spot.base - file->src_lo;
    *where = (lsp_place_t){
        .path = file->path, .text = file->text, .start = start, .end = start + token->len};

    fputs(markdown ? "```axon\n" : "", out);
    switch (thing.kind) {
    case THING_SYMBOL: write_symbol(out, &spot, thing); break;
    case THING_MEMBER: write_member(out, &spot, thing); break;
    case THING_SHAPE: write_shape(out, program, thing.index); break;
    case THING_C_FN: write_c_fn(out, program, thing.index); break;
    case THING_MODULE: write_module(out, &spot, thing.index); break;
    default:
        if (is_built_in) {
            write_type(out, program, types.items[0]);
            fputc('.', out);
            types = types_of(&spot, thing.call);
        }
        fprintf(out, "%.*s%s", STR_ARG(name_of(&spot)), is_built_in ? "()" : "");
        write_types(out, program, &types);
        fputc('\n', out);
        break;
    }
    fputs(markdown ? "```\n" : "", out);

    lsp_place_t made;
    bool is_param = thing.kind == THING_SYMBOL && own_symbol(program, thing.index)->kind == BIND_PARAM;
    if (!is_param && place_of_thing(program, thing, &made)) {
        size_t comment = thing.kind == THING_MODULE ? 0 : comment_above(made.text, made.start);
        if (comment != SIZE_MAX && made.text.len > 0) {
            fputc('\n', out);
            write_comment(out, made.text, comment, markdown);
        }
    }
    return true;
}
