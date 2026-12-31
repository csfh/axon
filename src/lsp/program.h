/*
 * lsp/program.h - What `xo lsp` knows about one program: its errors, and what is at a place.
 *
 * It loads and checks the program as `xo run` does, up to where that would make code, and then
 * looks in the tables of the checker. After an error it goes on as far as it can: the names and
 * types that it found still answer questions while someone types.
 *
 * The types of a function come from its calls. So a file that others import is not checked alone:
 * the server finds the programs that use it (lsp/project.h), and asks those.
 */

#ifndef AXON_LSP_PROGRAM_H
#define AXON_LSP_PROGRAM_H

#include <stdint.h>
#include <stdio.h>

#include "modules/loader.h"
#include "types/check.h"

/* A piece of a file. */
typedef struct lsp_place_t {
    const char *path; /* the real path, or as in `std/str.axon` for what is in this program */
    str_t text;       /* of the whole file */
    uint32_t start;   /* in bytes from the start of the file */
    uint32_t end;
} lsp_place_t;

typedef struct lsp_note_t {
    lsp_place_t at;
    const char *message;
} lsp_note_t;

typedef struct lsp_error_t {
    lsp_place_t at;
    const char *message;
    lsp_note_t *notes;
    uint32_t nnotes;
} lsp_error_t;

/* One source file of a program, and where it is in the tree of all of them. */
typedef struct lsp_file_t {
    const char *path;     /* as in lsp_place_t */
    const char *mod_path; /* what the loader calls it */
    str_t text;
    uint32_t src_lo;
    node_id_t node_lo;
    node_id_t node_hi;
    module_id_t mod;
    bool is_std;
} lsp_file_t;

typedef struct lsp_program_t {
    arena_t *arena; /* has all of it, this struct too */
    const char *path; /* the file that `xo run` would get */
    module_graph_t graph;
    check_t check;
    bool is_checked; /* `check` can be used */
    array_t(lsp_file_t) files;
    array_t(lsp_error_t) errors;
} lsp_program_t;

/*
 * Loads and checks the program that starts with the file `path`, whose text is `text`. Files in
 * `sources` have the text that is there. Free the result with lsp_program_free(). Returns NULL
 * when out of memory.
 */
lsp_program_t *lsp_program_new(const char *path, str_t text, const loader_source_t *sources,
                               size_t nsources);
void lsp_program_free(lsp_program_t *program);

/* The file `path` of the program, or NULL if that is not in it. */
const lsp_file_t *lsp_program_file(const lsp_program_t *program, const char *path);

/* Whether the file at `path` is one of the standard library, by where it is. */
bool lsp_is_std_path(arena_t *arena, const char *path);

/*
 * Writes to `out` what is at the byte `offset` of the file, as Markdown or as plain text, and
 * puts in `where` the name that it is about. Returns false, with nothing written, if there is
 * nothing to say.
 */
bool lsp_describe(const lsp_program_t *program, const lsp_file_t *file, uint32_t offset,
                  bool markdown, FILE *out, lsp_place_t *where);

/* Finds where the name at the byte `offset` of the file is made. */
bool lsp_definition(const lsp_program_t *program, const lsp_file_t *file, uint32_t offset,
                    lsp_place_t *out);

#endif
