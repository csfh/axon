/*
 * modules/loader/c.c - Imports of C headers, as in `/ c/sqlite3` (see cheader/cheader.h).
 *
 * A header has thousands of names, and a program uses a few. So the files are looked through for
 * what comes after the name of the module and a dot, also in texts such as "{sqlite3.errmsg(db)}",
 * and only that is read. It does no harm to find too many.
 */

#include "modules/loader/internal.h"

#include <ctype.h>
#include <string.h>

module_id_t mod_import_c(module_graph_t *g, const axon_module_t *importer, const mod_file_t *file,
                         node_id_t node, str_t path) {
    (void)importer;
    if (path.len > 4 && strcmp(path.ptr + path.len - 2, ".h") == 0) {
        mod_report_at_node(g, file->path, &file->ast, node,
                           "leave out '.h': write '/ %.*s'", (int)(path.len - 2), path.ptr);
        return MODULE_NONE;
    }
    if (g->c == nullptr) {
        g->c = c_table_new(g->arena);
        if (g->c == nullptr) {
            g->oom = true;
            return MODULE_NONE;
        }
    }
    bool created = false;
    module_id_t id = mod_find_or_create_module(g, path.ptr, path.ptr, nullptr, false, false, false,
                                               &created);
    if (id != MODULE_NONE && created) {
        g->modules.items[id].is_c = true;
        g->modules.items[id].c_header = UINT32_MAX;
    }
    return id;
}

static bool is_name_char(char c) {
    return isalnum((unsigned char)c) || c == '_';
}

/* The name that begins at `at` in `text`. */
static str_t name_at(str_t text, size_t at) {
    size_t end = at;
    while (end < text.len && is_name_char(text.ptr[end])) {
        end++;
    }
    return (str_t){.ptr = text.ptr + at, .len = end - at};
}

/* Adds each name in the text `src` that comes after `before` and a dot, or after any dot. */
static bool add_names(map_t *names, str_t src, str_t before) {
    for (size_t i = 0; i + 1 < src.len; i++) {
        if (src.ptr[i] != '.') {
            continue;
        }
        bool fits = i >= before.len &&
                    memcmp(src.ptr + i - before.len, before.ptr, before.len) == 0 &&
                    (before.len == 0 || i == before.len ||
                     !is_name_char(src.ptr[i - before.len - 1]));
        str_t name = name_at(src, i + 1);
        if (fits && name.len > 0 && !isdigit((unsigned char)name.ptr[0]) &&
            !map_has(names, name) && !map_put(names, name, nullptr)) {
            return false;
        }
    }
    return true;
}

/* Reports `message` at each import of the module `id`. */
static void report_imports(module_graph_t *g, module_id_t id, const char *message) {
    for (size_t m = 0; m < g->modules.len; m++) {
        const axon_module_t *mod = &g->modules.items[m];
        uint32_t import = 0;
        for (size_t f = 0; f < mod->files.len; f++) {
            const mod_file_t *file = &mod->files.items[f];
            if (file->ast.nodes.len == 0) {
                continue;
            }
            node_list_t stmts = ast_kids(&file->ast, 0);
            for (uint32_t s = 0; s < stmts.len; s++) {
                const ast_node_t *stmt = ast_get(&file->ast, stmts.items[s]);
                if (stmt == nullptr || stmt->kind != AST_IMPORT || import >= mod->imports.len) {
                    continue;
                }
                if (mod->imports.items[import++].target_mod == id) {
                    mod_report_at_node(g, file->path, &file->ast, stmts.items[s], "%s", message);
                }
            }
        }
    }
}

void mod_read_c_headers(module_graph_t *g) {
    for (size_t m = 0; m < g->modules.len; m++) {
        const axon_module_t *mod = &g->modules.items[m];
        for (size_t f = 0; f < mod->files.len && !mod->is_std; f++) {
            if (!add_names(&g->c->fields, mod->files.items[f].src, STR(""))) {
                g->oom = true;
                return;
            }
        }
    }
    for (size_t c = 0; c < g->modules.len && !g->oom; c++) {
        if (!g->modules.items[c].is_c) {
            continue;
        }
        map_t used;
        map_init(&used, g->arena);
        for (size_t m = 0; m < g->modules.len; m++) {
            const axon_module_t *mod = &g->modules.items[m];
            for (size_t i = 0; i < mod->imports.len; i++) {
                if (mod->imports.items[i].target_mod != c) {
                    continue;
                }
                for (size_t f = 0; f < mod->files.len; f++) {
                    if (!add_names(&used, mod->files.items[f].src,
                                   mod->imports.items[i].bind_name)) {
                        g->oom = true;
                        return;
                    }
                }
            }
        }
        uint32_t header = c_read_header(g->c, g->modules.items[c].key + 2, &used);
        if (header == UINT32_MAX) {
            g->oom = true;
            return;
        }
        g->modules.items[c].c_header = header;
        if (g->c->headers.items[header].error != nullptr) {
            report_imports(g, (module_id_t)c, g->c->headers.items[header].error);
        }
    }
}
