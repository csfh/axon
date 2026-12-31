/*
 * lsp/program.c - Loads and checks a program for `xo lsp`, and finds its errors.
 */

#include "lsp/program.h"

#include <ctype.h>
#include <string.h>

#include "ir/lower.h"
#include "ir/tasks.h"
#include "modules/loader/internal.h"
#include "modules/std_embed.h"

/* The name of the module in a path such as `/x/std/http/as_json.axon`: `std/http/as_json`. */
static str_t std_module_of(const char *path) {
    str_t all = str_from_cstr(path);
    if (all.len < 5 || strcmp(path + all.len - 5, ".axon") != 0) {
        return (str_t){};
    }
    const char *found = nullptr;
    for (const char *at = strstr(path, "/std/"); at != nullptr; at = strstr(at + 1, "/std/")) {
        found = at + 1;
    }
    return found == nullptr ? (str_t){}
                            : (str_t){.ptr = found, .len = (size_t)(path + all.len - 5 - found)};
}

bool lsp_is_std_path(arena_t *arena, const char *path) {
    str_t name = std_module_of(path);
    str_t text = {};
    return name.len > 0 && std_lookup_module(arena, name, &text, nullptr);
}

const lsp_file_t *lsp_program_file(const lsp_program_t *program, const char *path) {
    for (size_t i = 0; i < program->files.len; i++) {
        if (strcmp(program->files.items[i].path, path) == 0) {
            return &program->files.items[i];
        }
    }
    return nullptr;
}

static bool find_files(lsp_program_t *p) {
    for (size_t i = 0; i < p->graph.file_spans.len; i++) {
        const mod_src_span_t *span = &p->graph.file_spans.items[i];
        const axon_module_t *mod = &p->graph.modules.items[span->mod_id];
        const char *real = mod->is_std && !mod->is_entry && span->path[0] != '/'
                               ? nullptr
                               : mod_realpath_arena(p->arena, span->path);
        lsp_file_t file = {
            .path = real != nullptr ? real : span->path,
            .mod_path = span->path,
            .src_lo = span->src_lo,
            .node_lo = span->node_lo,
            .node_hi = span->node_hi,
            .mod = span->mod_id,
            .is_std = mod->is_std,
        };
        for (size_t f = 0; f < mod->files.len; f++) {
            if (strcmp(mod->files.items[f].path, span->path) == 0) {
                file.text = mod->files.items[f].src;
            }
        }
        if (!array_push(p->arena, &p->files, file)) {
            return false;
        }
    }
    return p->files.len > 0;
}

/* The token that starts at the byte `offset` of all sources, or NULL. */
static const token_t *token_at(const ast_t *ast, uint32_t offset) {
    size_t lo = 0;
    size_t hi = ast->ntokens;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (ast->tokens[mid].offset < offset) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    bool found = lo < ast->ntokens && ast->tokens[lo].offset == offset &&
                 ast->tokens[lo].kind != TOK_EOF && ast->tokens[lo].kind != TOK_NEWLINE;
    return found ? &ast->tokens[lo] : nullptr;
}

/*
 * Where what an error at the byte `offset` of the file is about ends. The error only says where
 * that starts. It is the name or the value there, or the whole of what begins with a sign.
 */
static uint32_t end_of(const lsp_program_t *p, const lsp_file_t *file, uint32_t offset) {
    const ast_t *ast = &p->graph.ast;
    const token_t *token = token_at(ast, file->src_lo + offset);
    size_t end = offset;
    if (token == nullptr) {
        /* In a text, as in "{name}", or at the end of the file. */
        while (end < file->text.len &&
               (isalnum((unsigned char)file->text.ptr[end]) || file->text.ptr[end] == '_')) {
            end++;
        }
    } else {
        end = token->offset + token->len - file->src_lo;
        bool alone = token->kind >= TOK_IDENT; /* names, numbers and texts */
        uint32_t index = (uint32_t)(token - ast->tokens);
        for (node_id_t id = file->node_lo; id < file->node_hi && !alone; id++) {
            const ast_node_t *node = ast_get(ast, id);
            const token_t *last = ast_token(ast, node->last_token);
            if (node->first_token == index && node->kind != AST_FILE && last != nullptr &&
                last->offset + last->len - file->src_lo > end) {
                end = last->offset + last->len - file->src_lo;
            }
        }
    }
    size_t line_end = offset;
    while (line_end < file->text.len && file->text.ptr[line_end] != '\n' &&
           file->text.ptr[line_end] != '\r') {
        line_end++;
    }
    return (uint32_t)(end < line_end ? end : line_end);
}

static lsp_place_t place_in(const lsp_program_t *p, const lsp_file_t *file, uint32_t offset) {
    offset = offset < file->text.len ? offset : (uint32_t)file->text.len;
    return (lsp_place_t){
        .path = file->path,
        .text = file->text,
        .start = offset,
        .end = end_of(p, file, offset),
    };
}

/* The file that the byte `offset` of all sources is in. */
static const lsp_file_t *file_at(const lsp_program_t *p, uint32_t offset) {
    const lsp_file_t *found = &p->files.items[0];
    for (size_t i = 0; i < p->files.len; i++) {
        const lsp_file_t *file = &p->files.items[i];
        if (offset >= file->src_lo && offset - file->src_lo <= file->text.len) {
            found = file;
        }
    }
    return found;
}

static lsp_place_t place_at(const lsp_program_t *p, uint32_t offset) {
    const lsp_file_t *file = file_at(p, offset);
    return place_in(p, file, offset - file->src_lo);
}

/* Adds what the loader reports: files that are not there, and syntax errors. */
static bool add_load_errors(lsp_program_t *p) {
    for (size_t i = 0; i < p->graph.diags.len; i++) {
        const diag_t *diag = &p->graph.diags.items[i];
        const char *path = p->graph.diag_paths != nullptr ? p->graph.diag_paths[i] : nullptr;
        const lsp_file_t *file = &p->files.items[0];
        for (size_t f = 0; path != nullptr && f < p->files.len; f++) {
            if (strcmp(p->files.items[f].mod_path, path) == 0) {
                file = &p->files.items[f];
            }
        }
        lsp_error_t error = {.at = place_in(p, file, diag->offset), .message = diag->message};
        if (!array_push(p->arena, &p->errors, error)) {
            return false;
        }
    }
    return true;
}

/* Whether the file that the program starts with is a module, which has `\` for its names. */
static bool is_module(const lsp_program_t *p) {
    node_list_t stmts = ast_kids(&p->graph.ast, 0);
    for (uint32_t i = 0; i < stmts.len; i++) {
        const ast_node_t *stmt = ast_get(&p->graph.ast, stmts.items[i]);
        if (stmt != nullptr && stmt->kind == AST_EXPORT) {
            return true;
        }
    }
    return false;
}

/*
 * Adds what the checker reports. An error in the standard library is about a wrong call, so it
 * goes to the call in the program that led there.
 */
static bool add_check_errors(lsp_program_t *p, const diag_array_t *diags) {
    const check_note_array_t *notes = &p->check.notes;
    bool alone = is_module(p);
    size_t next = 0;
    for (size_t i = 0; i < diags->len; i++) {
        const diag_t *diag = &diags->items[i];
        lsp_error_t error = {.at = place_at(p, diag->offset), .message = diag->message};
        while (next < notes->len && notes->items[next].diag < i) {
            next++;
        }
        size_t first = next;
        while (next < notes->len && notes->items[next].diag == i) {
            next++;
        }
        if (alone && strncmp(diag->message, "cannot infer", 12) == 0) {
            continue; /* the types come from programs that use this module, and none is here */
        }
        error.notes = arena_alloc(p->arena, (next - first + 1) * sizeof *error.notes);
        if (error.notes == nullptr) {
            return false;
        }
        bool in_std = file_at(p, diag->offset)->is_std && !p->files.items[0].is_std;
        if (in_std) {
            error.notes[error.nnotes++] = (lsp_note_t){.at = error.at, .message = "found here"};
        }
        for (size_t n = first; n < next; n++) {
            const diag_t *note = &notes->items[n].note;
            lsp_place_t at = place_at(p, note->offset);
            if (in_std && !file_at(p, note->offset)->is_std) {
                error.at = at;
                in_std = false;
            } else {
                error.notes[error.nnotes++] = (lsp_note_t){.at = at, .message = note->message};
            }
        }
        if (!array_push(p->arena, &p->errors, error)) {
            return false;
        }
    }
    return true;
}

static bool check_program(lsp_program_t *p) {
    diag_array_t diags = {};
    p->check = check_modules(p->arena, &p->graph, &diags);
    if (p->check.oom) {
        return false;
    }
    p->is_checked = true;
    if (p->errors.len > 0) {
        return true; /* what follows from a syntax error is no help */
    }
    if (diags.len == 0 && !p->check.has_errors) {
        ir_module_t ir = ir_lower(p->arena, &p->check);
        if (ir.ok && !ir_check_tasks(p->arena, &ir, &p->check, TASK_COPIES_NONE, &diags)) {
            return false;
        }
    }
    return add_check_errors(p, &diags);
}

lsp_program_t *lsp_program_new(const char *path, str_t text, const loader_source_t *sources,
                               size_t nsources) {
    arena_t *arena = arena_create(256 * 1024);
    lsp_program_t *p = arena != nullptr ? arena_new(arena, lsp_program_t) : nullptr;
    if (p == nullptr) {
        arena_destroy(arena);
        return nullptr;
    }
    p->arena = arena;
    p->path = arena_strdup(arena, path);
    text = str_dup(arena, text);
    loader_opts_t opts = {
        .sources = sources,
        .nsources = nsources,
        .is_std = lsp_is_std_path(arena, path),
        .keep_going = true,
    };
    if (p->path != nullptr && text.ptr != nullptr) {
        p->graph = loader_load_with(arena, p->path, text, &opts);
    }
    if (p->graph.arena == nullptr || p->graph.oom || !find_files(p) || !add_load_errors(p) ||
        !check_program(p)) {
        arena_destroy(arena);
        return nullptr;
    }
    return p;
}

void lsp_program_free(lsp_program_t *program) {
    if (program != nullptr) {
        arena_destroy(program->arena);
    }
}
