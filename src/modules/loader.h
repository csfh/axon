/*
 * modules/loader.h - Module discovery, cycle checking, and AST bundling.
 *
 * Overview
 * --------
 * loader_load() reads, lexes, and parses an entry `.xo` file together with all
 * modules reachable through `/` import statements (`std/io`, `std/str`,
 * `./path`, `../path`, directory modules of sorted `*.xo` files, and the
 * privileged virtual `runtime` module allowed only inside embedded stdlib
 * sources).
 *
 * When the entry file has no imports, the loader keeps its `ast_t` unchanged.
 * Otherwise it merges every source file's tokens, nodes, child lists, and
 * source bytes into one flat `ast_t` with:
 *   - the entry module's `AST_FILE` always at node id 0 (preserving `<main>` =
 *     fn 0 = `axon.0` across the checker, IR, BLAKE3 cache, and LLVM backend);
 *   - every token's original `line` and `col` preserved verbatim;
 *   - `file_spans[]` mapping any node id or source byte offset back to its
 *     originating file path for multi-file diagnostics and notes.
 */

#ifndef AXON_MODULES_LOADER_H
#define AXON_MODULES_LOADER_H

#include <stdint.h>

#include "base/arena.h"
#include "base/array.h"
#include "base/map.h"
#include "base/str.h"
#include "cheader/cheader.h"
#include "syntax/ast.h"
#include "syntax/lexer.h"

/* The length of a file name without its `.xo`, or 0 if it is not that of a source file. */
size_t loader_stem_len(const char *name);

typedef uint32_t module_id_t;
constexpr module_id_t MODULE_NONE = UINT32_MAX;

/* One imported edge inside a module's file scope. */
typedef struct axon_import_t {
    node_id_t import_node;  /* AST_IMPORT node id in the merged ast_t */
    str_t bind_name;        /* last path segment bound in the importer */
    module_id_t target_mod; /* target module id, or MODULE_NONE on error */
} axon_import_t;

typedef array_t(axon_import_t) axon_import_array_t;

/* One source file's range inside the merged `ast_t` (for diagnostics). */
typedef struct mod_src_span_t {
    uint32_t src_lo;
    uint32_t src_hi;
    uint32_t node_lo;
    uint32_t node_hi;
    const char *path;
    module_id_t mod_id;
} mod_src_span_t;

typedef array_t(mod_src_span_t) mod_src_span_array_t;

/* One parsed source file inside a module (a directory module has >= 1). */
typedef struct mod_file_t {
    const char *path;
    str_t src;
    token_array_t tokens;
    ast_t ast;
    node_id_t merged_file_node;
    uint32_t src_base;
} mod_file_t;

typedef array_t(mod_file_t) mod_file_array_t;

/* One loaded module in `module_graph_t`. */
typedef struct axon_module_t {
    module_id_t id;
    const char *key;          /* canonical key: "std/io", "runtime", or realpath */
    const char *display_path; /* human-readable path for diagnostics */
    const char *dir_path;     /* directory used to resolve relative imports, or NULL */
    bool is_std;              /* true for embedded stdlib modules (may `/ runtime`) */
    bool is_virtual_runtime;  /* true only for the virtual `runtime` module */
    bool is_entry;            /* true for module 0 (the user entry file) */
    bool loading;             /* cycle detection flag during DFS */
    bool is_c;                /* true for a C header, as in `/ c/sqlite3` */
    uint32_t c_header;        /* for `is_c`: its index in `module_graph_t.c->headers` */

    /* Parsed source files (sorted by filename for directory modules). */
    mod_file_array_t files;

    /* Root AST_FILE node id in merged `ast` (0 for entry module). */
    node_id_t file_node;

    /* Resolved imports for this module. */
    axon_import_array_t imports;
} axon_module_t;

typedef array_t(axon_module_t) axon_module_array_t;

/* False for the `runtime` and for C headers, whose names the compiler knows itself. */
static inline bool module_has_source(const axon_module_t *mod) {
    return !mod->is_virtual_runtime && !mod->is_c;
}

/* The text of a file that counts instead of what is on disk. */
typedef struct loader_source_t {
    const char *path; /* as realpath() gives it */
    str_t text;
} loader_source_t;

/* How an editor loads a program; see lsp/program.h. */
typedef struct loader_opts_t {
    /* Files with changes that are not saved yet. The graph gets copies of them. */
    const loader_source_t *sources;
    size_t nsources;

    /* The entry file is part of the standard library, so it may use `runtime`. */
    bool is_std;

    /* After errors, load all that can be loaded, so that the result still answers questions. */
    bool keep_going;
} loader_opts_t;

/*
 * Loaded module graph plus the merged `ast_t` passed to `check_modules()`.
 * `modules.items[0]` is always the entry module.
 * `topo_order[]` lists non-entry modules in dependency-first order (so every
 * imported module precedes its importers), ending with module 0 (entry).
 */
typedef struct module_graph_t {
    arena_t *arena;
    axon_module_array_t modules;
    map_t by_key;

    /* Topological order of module ids (entry module 0 is always last). */
    module_id_t *topo_order;
    uint32_t ntopo;

    /* Per-file source spans inside merged `ast` (for diagnostic paths). */
    mod_src_span_array_t file_spans;

    /* How it is loaded, or NULL for the usual way. NULL once it is. */
    const loader_opts_t *opts;

    /* What the program uses of C, or NULL if it imports no C header. */
    c_table_t *c;

    /* Merged AST covering all loaded modules (entry file's AST_FILE at node 0). */
    ast_t ast;

    /* Diagnostics emitted while loading/lexing/parsing imported modules. */
    diag_array_t diags;

    /* Corresponding file path for each entry in `diags`. */
    const char **diag_paths;
    size_t diag_paths_cap;

    bool ok;
    bool oom;
    bool read_error; /* true if opening/reading the entry file failed */
    const char *error;
} module_graph_t;

/*
 * Loads, lexes, parses, and bundles `entry_path` and all transitively imported
 * modules into a `module_graph_t`.
 *
 * `entry_src` is the already-read source of `entry_path` (so stdin/pipes work
 * for the entry file). Set `command` to the CLI subcommand name for error text.
 */
[[nodiscard]] module_graph_t loader_load(arena_t *arena, const char *entry_path, str_t entry_src,
                                         const char *command);

/* As loader_load(), in the way that `opts` says, which must outlive the call. */
[[nodiscard]] module_graph_t loader_load_with(arena_t *arena, const char *entry_path,
                                              str_t entry_src, const loader_opts_t *opts);

/* Maps a byte offset inside `graph->ast.src` to the originating source path. */
const char *module_path_for_offset(const module_graph_t *graph, size_t offset,
                                   const char *fallback);

/* Maps a node id inside `graph->ast` to the originating source path. */
const char *module_path_for_node(const module_graph_t *graph, node_id_t id,
                                 const char *fallback);

/* Maps a diagnostic's byte offset in `graph->ast.src` to its source path. */
const char *module_path_for_diag(const module_graph_t *graph, const diag_t *d,
                                 const char *fallback);

#endif
