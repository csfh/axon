/*
 * lsp/server.c - `xo lsp`: tells an editor about Axon files while someone writes them.
 */

#include "lsp/server.h"

#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "base/version.h"
#include "cache/cache.h"
#include "fmt/fmt.h"
#include "lsp/json.h"
#include "lsp/program.h"
#include "lsp/project.h"
#include "lsp/text.h"
#include "modules/loader/internal.h"

/* How long the editor has to be quiet before errors are looked for, in milliseconds. */
constexpr int QUIET_MS = 100;
constexpr size_t MAX_MESSAGE = 256 * 1024 * 1024;
/* A file that many programs use is checked in this many of them. */
constexpr size_t MAX_USERS = 8;

/* The codes of the protocol for requests that fail. */
constexpr int BAD_JSON = -32700;
constexpr int BAD_REQUEST = -32600;
constexpr int UNKNOWN_METHOD = -32601;
constexpr int NOT_STARTED = -32002;

/* A file that is open in the editor. */
typedef struct doc_t {
    char *uri;
    char *path; /* the real path, or `uri` if it is not a file */
    char *text;
    size_t len;
    uint32_t version;
} doc_t;

typedef struct checked_t {
    lsp_program_t *program;
    bool stale; /* one of its files changed */
} checked_t;

/* What the editor shows for a file now. */
typedef struct shown_t {
    char *uri;
    char *message;
    bool is_empty;
    bool keep;
} shown_t;

typedef struct server_t {
    int in;
    FILE *out;

    /* What was read and is not used yet. */
    char *input;
    size_t input_len;
    size_t input_cap;

    bool is_started;
    bool is_shut_down;
    bool is_ended;
    bool utf8;      /* columns count bytes, not UTF-16 units */
    bool markdown;
    bool can_watch; /* the editor can tell when files on disk change */

    char **folders;
    size_t nfolders;
    doc_t *docs;
    size_t ndocs;
    checked_t *programs;
    size_t nprograms;
    shown_t *shown;
    size_t nshown;

    project_t project;
    bool project_stale; /* files on disk may have changed */
    bool stale;         /* there is something to check */
} server_t;

[[noreturn]] static void out_of_memory(void) {
    fputs("xo lsp: out of memory\n", stderr);
    exit(1);
}

static void *must(void *ptr) {
    if (ptr == nullptr) {
        out_of_memory();
    }
    return ptr;
}

static char *copy_text(str_t text) {
    char *copy = must(malloc(text.len + 1));
    memcpy(copy, text.ptr != nullptr ? text.ptr : "", text.len);
    copy[text.len] = '\0';
    return copy;
}

/* `items` with room for one more after `len`. */
static void *grown(void *items, size_t len, size_t size) {
    return must(realloc(items, (len + 1) * size));
}

/* --- Messages ---------------------------------------------------------------------------- */

/* Text that is put together with a FILE. */
typedef struct buffer_t {
    FILE *file;
    char *text;
    size_t len;
} buffer_t;

static void buffer_open(buffer_t *b) {
    b->text = nullptr;
    b->file = must(open_memstream(&b->text, &b->len));
}

static char *buffer_close(buffer_t *b) {
    if (fclose(b->file) != 0) {
        out_of_memory();
    }
    return b->text;
}

static void send(server_t *s, const char *text, size_t len) {
    fprintf(s->out, "Content-Length: %zu\r\n\r\n", len);
    fwrite(text, 1, len, s->out);
    if (fflush(s->out) != 0) {
        s->is_ended = true;
    }
}

/* Starts the answer to the request `id`; its result comes next, and then end_answer(). */
static FILE *begin_answer(buffer_t *b, const json_t *id) {
    buffer_open(b);
    fputs("{\"jsonrpc\":\"2.0\",\"id\":", b->file);
    json_write_id(b->file, id);
    fputs(",\"result\":", b->file);
    return b->file;
}

static void end_answer(server_t *s, buffer_t *b) {
    fputc('}', b->file);
    char *text = buffer_close(b);
    send(s, text, b->len);
    free(text);
}

static void answer(server_t *s, const json_t *id, const char *result) {
    buffer_t b;
    fputs(result, begin_answer(&b, id));
    end_answer(s, &b);
}

static void refuse(server_t *s, const json_t *id, int code, const char *why) {
    buffer_t b;
    buffer_open(&b);
    fputs("{\"jsonrpc\":\"2.0\",\"id\":", b.file);
    json_write_id(b.file, id);
    fprintf(b.file, ",\"error\":{\"code\":%d,\"message\":", code);
    json_write_text(b.file, str_from_cstr(why));
    fputc('}', b.file);
    end_answer(s, &b);
}

/* --- Files -------------------------------------------------------------------------------- */

static int hex_digit(char c) {
    return c >= '0' && c <= '9'   ? c - '0'
           : c >= 'a' && c <= 'f' ? c - 'a' + 10
           : c >= 'A' && c <= 'F' ? c - 'A' + 10
                                  : -1;
}

/* The real path of the file that `uri` names; the path as it is if there is no file yet. */
static char *path_of_uri(str_t uri) {
    static const char scheme[] = "file://";
    char *path = copy_text(uri);
    if (strncmp(path, scheme, strlen(scheme)) != 0) {
        return path;
    }
    /* `file://host/path`: the host is this computer. */
    const char *from = strchr(path + strlen(scheme), '/');
    char *to = path;
    for (; from != nullptr && *from != '\0'; from++) {
        if (*from == '%' && hex_digit(from[1]) >= 0 && hex_digit(from[2]) >= 0) {
            *to++ = (char)(hex_digit(from[1]) * 16 + hex_digit(from[2]));
            from += 2;
        } else {
            *to++ = *from;
        }
    }
    *to = '\0';
    char *real = realpath(path, nullptr);
    if (real != nullptr) {
        free(path);
        return real;
    }
    return path;
}

static void write_uri(FILE *out, const char *path) {
    fputs("\"file://", out);
    for (const char *at = path; *at != '\0'; at++) {
        unsigned char c = (unsigned char)*at;
        bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                     strchr("/-_.~", c) != nullptr;
        fprintf(out, plain ? "%c" : "%%%02X", c);
    }
    fputc('"', out);
}

static doc_t *find_doc(server_t *s, const char *path) {
    for (size_t i = 0; i < s->ndocs; i++) {
        if (strcmp(s->docs[i].path, path) == 0) {
            return &s->docs[i];
        }
    }
    return nullptr;
}

static doc_t *doc_of_uri(server_t *s, str_t uri) {
    for (size_t i = 0; i < s->ndocs; i++) {
        if (str_eq_cstr(uri, s->docs[i].uri)) {
            return &s->docs[i];
        }
    }
    return nullptr;
}

static bool make_folders(const char *path) {
    char *copy = copy_text(str_from_cstr(path));
    for (char *at = strchr(copy + 1, '/'); at != nullptr; at = strchr(at + 1, '/')) {
        *at = '\0';
        (void)mkdir(copy, 0755);
        *at = '/';
    }
    struct stat info;
    char *last = strrchr(copy, '/');
    *last = '\0';
    bool ok = stat(copy, &info) == 0 && S_ISDIR(info.st_mode);
    free(copy);
    return ok;
}

static bool has_text(arena_t *arena, const char *path, str_t text) {
    str_t found = {};
    return mod_read_disk_file(arena, path, &found) && str_eq(found, text);
}

/*
 * A file with the text of a module of the standard library, such as `std/str.axon`, which is a
 * part of `xo` itself. That of an open folder if it is the same, or else a copy in the cache
 * folder. NULL if there can be none.
 */
static const char *std_file(server_t *s, arena_t *arena, const char *name, str_t text) {
    for (size_t i = 0; i < s->nfolders; i++) {
        const char *path = mod_fmt_arena(arena, "%s/%s", s->folders[i], name);
        if (path != nullptr && has_text(arena, path, text)) {
            return path;
        }
    }
    const char *cache = axon_cache_dir(arena);
    const char *path = cache == nullptr ? nullptr
                                        : mod_fmt_arena(arena, "%s/source/%016llx/%s", cache,
                                                        (unsigned long long)str_hash(text), name);
    if (path == nullptr || has_text(arena, path, text)) {
        return path;
    }
    const char *temp = mod_fmt_arena(arena, "%s.%ld", path, (long)getpid());
    FILE *file = temp != nullptr && make_folders(path) ? fopen(temp, "wb") : nullptr;
    if (file == nullptr) {
        return nullptr;
    }
    bool ok = fwrite(text.ptr, 1, text.len, file) == text.len;
    ok = fchmod(fileno(file), 0444) == 0 && ok; /* a change to it would do nothing */
    ok = fclose(file) == 0 && ok;
    if (!ok || rename(temp, path) != 0) {
        unlink(temp);
        return nullptr;
    }
    return path;
}

/* --- Places ------------------------------------------------------------------------------- */

static void write_position(FILE *out, text_pos_t pos) {
    fprintf(out, "{\"line\":%u,\"character\":%u}", pos.line, pos.column);
}

static void write_range(const server_t *s, FILE *out, str_t text, size_t start, size_t end) {
    fputs("{\"start\":", out);
    write_position(out, text_pos_of(text, start, s->utf8));
    fputs(",\"end\":", out);
    write_position(out, text_pos_of(text, end, s->utf8));
    fputc('}', out);
}

/* Writes the address of the file of a place, in the words of the editor. False if it has none. */
static bool write_place_uri(server_t *s, arena_t *arena, FILE *out, const lsp_place_t *place) {
    const doc_t *doc = find_doc(s, place->path);
    if (doc != nullptr) {
        json_write_text(out, str_from_cstr(doc->uri));
        return true;
    }
    const char *path = place->path[0] == '/' ? place->path
                                             : std_file(s, arena, place->path, place->text);
    if (path != nullptr) {
        write_uri(out, path);
    }
    return path != nullptr;
}

/* A `Location`, or false with nothing written. */
static bool write_location(server_t *s, arena_t *arena, FILE *out, const lsp_place_t *place) {
    buffer_t uri;
    buffer_open(&uri);
    bool ok = write_place_uri(s, arena, uri.file, place);
    char *text = buffer_close(&uri);
    if (ok) {
        fprintf(out, "{\"uri\":%s,\"range\":", text);
        write_range(s, out, place->text, place->start, place->end);
        fputc('}', out);
    }
    free(text);
    return ok;
}

/* --- Checking ----------------------------------------------------------------------------- */

static loader_source_t *open_sources(server_t *s, arena_t *arena) {
    loader_source_t *sources = must(arena_alloc(arena, (s->ndocs + 1) * sizeof *sources));
    for (size_t i = 0; i < s->ndocs; i++) {
        sources[i] = (loader_source_t){
            .path = s->docs[i].path,
            .text = {.ptr = s->docs[i].text, .len = s->docs[i].len},
        };
    }
    return sources;
}

static void read_project(server_t *s, const loader_source_t *sources) {
    if (s->project.arena != nullptr) {
        arena_destroy(s->project.arena);
    }
    s->project = (project_t){.arena = must(arena_create(256 * 1024))};
    bool ok = true;
    for (size_t i = 0; i < s->nfolders; i++) {
        ok = ok && project_add_folder(&s->project, s->folders[i], sources, s->ndocs);
    }
    /* Files outside of the folders have what is next to them and below. */
    for (size_t i = 0; i < s->ndocs && ok; i++) {
        const char *path = s->docs[i].path;
        if (path[0] == '/' && (s->project.by_path.arena == nullptr ||
                               !map_has(&s->project.by_path, str_from_cstr(path)))) {
            const char *dir = mod_dirname_dup(s->project.arena, path);
            ok = dir != nullptr && project_add_folder(&s->project, dir, sources, s->ndocs) &&
                 project_add_file(&s->project, path, sources[i].text);
        }
    }
    if (!ok) {
        out_of_memory();
    }
    s->project_stale = false;
}

static bool has_path(const path_array_t *paths, const char *path) {
    for (size_t i = 0; i < paths->len; i++) {
        if (strcmp(paths->items[i], path) == 0) {
            return true;
        }
    }
    return false;
}

/* The programs to check so that all open files are: those that use them, or the files alone. */
static path_array_t programs_to_check(server_t *s, arena_t *arena) {
    path_array_t all = {};
    for (size_t i = 0; i < s->ndocs; i++) {
        const char *path = s->docs[i].path;
        path_array_t users = {};
        if (path[0] == '/' && !lsp_is_std_path(arena, path) &&
            !project_users(&s->project, path, MAX_USERS, &users)) {
            out_of_memory();
        }
        if (users.len == 0 && !array_push(arena, &users, path)) {
            out_of_memory();
        }
        for (size_t u = 0; u < users.len; u++) {
            /* The arena of the project may be gone when this one still is not. */
            if (!has_path(&all, users.items[u]) &&
                !array_push(arena, &all, (const char *)arena_strdup(arena, users.items[u]))) {
                out_of_memory();
            }
        }
    }
    return all;
}

static void check_program(server_t *s, arena_t *arena, const char *path,
                          const loader_source_t *sources) {
    const doc_t *doc = find_doc(s, path);
    str_t text = doc != nullptr ? (str_t){.ptr = doc->text, .len = doc->len} : (str_t){};
    if (doc == nullptr && !mod_read_disk_file(arena, path, &text)) {
        return;
    }
    lsp_program_t *program = lsp_program_new(path, text, sources, s->ndocs);
    if (program != nullptr) {
        s->programs = grown(s->programs, s->nprograms, sizeof *s->programs);
        s->programs[s->nprograms++] = (checked_t){.program = program};
    }
}

/* One error, as the editor gets it. */
typedef struct finding_t {
    const char *uri; /* in quotes */
    const char *path;
    const char *json;
} finding_t;

typedef array_t(finding_t) finding_array_t;

static const char *arena_text(arena_t *arena, buffer_t *b) {
    char *text = buffer_close(b);
    const char *copy = must(arena_strndup(arena, text, b->len));
    free(text);
    return copy;
}

static void add_finding(server_t *s, arena_t *arena, const lsp_error_t *error,
                        finding_array_t *findings) {
    buffer_t b;
    buffer_open(&b);
    bool has_uri = write_place_uri(s, arena, b.file, &error->at);
    finding_t finding = {.uri = arena_text(arena, &b), .path = error->at.path};
    if (!has_uri) {
        return;
    }
    buffer_open(&b);
    fputs("{\"range\":", b.file);
    write_range(s, b.file, error->at.text, error->at.start, error->at.end);
    fputs(",\"severity\":1,\"source\":\"xo\",\"message\":", b.file);
    json_write_text(b.file, str_from_cstr(error->message));
    if (strstr(error->message, "is never used") != nullptr) {
        fputs(",\"tags\":[1]", b.file); /* editors show it in gray */
    }
    uint32_t written = 0;
    for (uint32_t i = 0; i < error->nnotes; i++) {
        buffer_t place;
        buffer_open(&place);
        bool ok = write_location(s, arena, place.file, &error->notes[i].at);
        const char *location = arena_text(arena, &place);
        if (ok) {
            fprintf(b.file, "%s{\"location\":%s,\"message\":",
                    written++ == 0 ? ",\"relatedInformation\":[" : ",", location);
            json_write_text(b.file, str_from_cstr(error->notes[i].message));
            fputc('}', b.file);
        }
    }
    fputs(written > 0 ? "]}" : "}", b.file);
    finding.json = arena_text(arena, &b);
    for (size_t i = 0; i < findings->len; i++) {
        if (strcmp(findings->items[i].uri, finding.uri) == 0 &&
            strcmp(findings->items[i].json, finding.json) == 0) {
            return; /* another program with the same file found it too */
        }
    }
    if (!array_push(arena, findings, finding)) {
        out_of_memory();
    }
}

/* Shows the errors of the file `uri`, which is in quotes, unless the editor has them already. */
static void show(server_t *s, const char *uri, const doc_t *doc, const finding_array_t *findings) {
    buffer_t b;
    buffer_open(&b);
    fprintf(b.file,
            "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/publishDiagnostics\","
            "\"params\":{\"uri\":%s,",
            uri);
    if (doc != nullptr) {
        fprintf(b.file, "\"version\":%u,", doc->version);
    }
    fputs("\"diagnostics\":[", b.file);
    size_t written = 0;
    for (size_t i = 0; i < findings->len; i++) {
        if (strcmp(findings->items[i].uri, uri) == 0) {
            fprintf(b.file, "%s%s", written++ > 0 ? "," : "", findings->items[i].json);
        }
    }
    fputs("]}}", b.file);
    char *message = buffer_close(&b);
    shown_t *shown = nullptr;
    for (size_t i = 0; i < s->nshown && shown == nullptr; i++) {
        shown = strcmp(s->shown[i].uri, uri) == 0 ? &s->shown[i] : nullptr;
    }
    if (shown == nullptr) {
        s->shown = grown(s->shown, s->nshown, sizeof *s->shown);
        shown = &s->shown[s->nshown++];
        *shown = (shown_t){.uri = copy_text(str_from_cstr(uri))};
    }
    shown->keep = true;
    shown->is_empty = written == 0;
    if (shown->message != nullptr && strcmp(shown->message, message) == 0) {
        free(message);
        return;
    }
    send(s, message, b.len);
    free(shown->message);
    shown->message = message;
}

static void show_errors(server_t *s, arena_t *arena) {
    finding_array_t findings = {};
    for (size_t i = 0; i < s->nprograms; i++) {
        const lsp_program_t *program = s->programs[i].program;
        for (size_t e = 0; e < program->errors.len; e++) {
            add_finding(s, arena, &program->errors.items[e], &findings);
        }
    }
    for (size_t i = 0; i < s->nshown; i++) {
        s->shown[i].keep = false;
    }
    for (size_t i = 0; i < s->ndocs; i++) {
        buffer_t b;
        buffer_open(&b);
        json_write_text(b.file, str_from_cstr(s->docs[i].uri));
        show(s, arena_text(arena, &b), &s->docs[i], &findings);
    }
    for (size_t i = 0; i < findings.len; i++) {
        if (find_doc(s, findings.items[i].path) == nullptr) {
            show(s, findings.items[i].uri, nullptr, &findings);
        }
    }
    for (size_t i = 0; i < s->nshown; i++) {
        if (!s->shown[i].keep && !s->shown[i].is_empty) {
            show(s, s->shown[i].uri, nullptr, &(finding_array_t){});
            s->shown[i].keep = false;
        }
    }
    size_t kept = 0;
    for (size_t i = 0; i < s->nshown; i++) {
        if (s->shown[i].keep) {
            s->shown[kept++] = s->shown[i];
        } else {
            free(s->shown[i].uri);
            free(s->shown[i].message);
        }
    }
    s->nshown = kept;
}

/* Checks what changed, and shows the errors. */
static void refresh(server_t *s) {
    if (!s->stale) {
        return;
    }
    s->stale = false;
    arena_t *arena = must(arena_create(256 * 1024));
    loader_source_t *sources = open_sources(s, arena);
    if (s->project_stale) {
        read_project(s, sources);
    }
    path_array_t wanted = programs_to_check(s, arena);
    size_t kept = 0;
    for (size_t i = 0; i < s->nprograms; i++) {
        if (!s->programs[i].stale && has_path(&wanted, s->programs[i].program->path)) {
            s->programs[kept++] = s->programs[i];
        } else {
            lsp_program_free(s->programs[i].program);
        }
    }
    s->nprograms = kept;
    for (size_t w = 0; w < wanted.len; w++) {
        bool is_checked = false;
        for (size_t i = 0; i < kept && !is_checked; i++) {
            is_checked = strcmp(s->programs[i].program->path, wanted.items[w]) == 0;
        }
        if (!is_checked) {
            check_program(s, arena, wanted.items[w], sources);
        }
    }
    show_errors(s, arena);
    arena_destroy(arena);
}

/* The file `path` has another text: programs with it have to be checked again. */
static void file_changed(server_t *s, const char *path) {
    for (size_t i = 0; i < s->nprograms; i++) {
        if (lsp_program_file(s->programs[i].program, path) != nullptr) {
            s->programs[i].stale = true;
        }
    }
    s->stale = true;
}

/* Any file on disk may be another one now, be new, or be gone. */
static void disk_changed(server_t *s) {
    for (size_t i = 0; i < s->nprograms; i++) {
        s->programs[i].stale = true;
    }
    s->project_stale = true;
    s->stale = true;
}

/* --- What the editor sends ---------------------------------------------------------------- */

static void add_folder(server_t *s, str_t uri) {
    if (uri.len == 0) {
        return;
    }
    s->folders = grown(s->folders, s->nfolders, sizeof *s->folders);
    s->folders[s->nfolders++] = path_of_uri(uri);
}

static void on_initialize(server_t *s, const json_t *id, const json_t *params) {
    const json_t *encodings = json_at(params, "capabilities.general.positionEncodings");
    for (const json_t *e = encodings->first; e != nullptr; e = e->next) {
        s->utf8 = s->utf8 || str_eq_cstr(e->text, "utf-8");
    }
    const json_t *formats = json_at(params, "capabilities.textDocument.hover.contentFormat");
    for (const json_t *f = formats->first; f != nullptr; f = f->next) {
        s->markdown = s->markdown || str_eq_cstr(f->text, "markdown");
    }
    s->can_watch =
        json_at(params, "capabilities.workspace.didChangeWatchedFiles.dynamicRegistration")
            ->is_true;
    const json_t *folders = json_at(params, "workspaceFolders");
    for (const json_t *f = folders->first; f != nullptr; f = f->next) {
        add_folder(s, json_text_at(f, "uri"));
    }
    if (s->nfolders == 0) {
        add_folder(s, json_text_at(params, "rootUri"));
    }
    s->is_started = true;
    s->project_stale = true;

    buffer_t b;
    fprintf(begin_answer(&b, id),
            "{\"capabilities\":{\"positionEncoding\":\"%s\","
            "\"textDocumentSync\":{\"openClose\":true,\"change\":1,\"save\":true},"
            "\"hoverProvider\":true,\"definitionProvider\":true,"
            "\"documentFormattingProvider\":true,"
            "\"workspace\":{\"workspaceFolders\":{\"supported\":true,"
            "\"changeNotifications\":true}}},"
            "\"serverInfo\":{\"name\":\"xo\",\"version\":\"%s\"}}",
            s->utf8 ? "utf-8" : "utf-16", AXON_VERSION);
    end_answer(s, &b);
}

static void on_initialized(server_t *s) {
    static const char watch[] =
        "{\"jsonrpc\":\"2.0\",\"id\":\"watch\",\"method\":\"client/registerCapability\","
        "\"params\":{\"registrations\":[{\"id\":\"watch\","
        "\"method\":\"workspace/didChangeWatchedFiles\","
        "\"registerOptions\":{\"watchers\":[{\"globPattern\":\"**/*.axon\"}]}}]}}";
    if (s->can_watch) {
        send(s, watch, strlen(watch));
    }
}

static void on_folders(server_t *s, const json_t *params) {
    const json_t *removed = json_at(params, "event.removed");
    for (const json_t *f = removed->first; f != nullptr; f = f->next) {
        char *path = path_of_uri(json_text_at(f, "uri"));
        size_t kept = 0;
        for (size_t i = 0; i < s->nfolders; i++) {
            if (strcmp(s->folders[i], path) == 0) {
                free(s->folders[i]);
            } else {
                s->folders[kept++] = s->folders[i];
            }
        }
        s->nfolders = kept;
        free(path);
    }
    const json_t *added = json_at(params, "event.added");
    for (const json_t *f = added->first; f != nullptr; f = f->next) {
        add_folder(s, json_text_at(f, "uri"));
    }
    disk_changed(s);
}

static void set_text(server_t *s, doc_t *doc, str_t text) {
    free(doc->text);
    doc->text = copy_text(text);
    doc->len = text.len;
    if (!s->project_stale && doc->path[0] == '/' &&
        !project_add_file(&s->project, doc->path, text)) {
        out_of_memory();
    }
    file_changed(s, doc->path);
}

static void close_doc(server_t *s, str_t uri) {
    doc_t *doc = doc_of_uri(s, uri);
    if (doc == nullptr) {
        return;
    }
    file_changed(s, doc->path);
    free(doc->uri);
    free(doc->path);
    free(doc->text);
    *doc = s->docs[--s->ndocs];
    s->project_stale = true; /* what is on disk counts again */
}

static void on_open(server_t *s, const json_t *params) {
    str_t uri = json_text_at(params, "textDocument.uri");
    close_doc(s, uri);
    s->docs = grown(s->docs, s->ndocs, sizeof *s->docs);
    doc_t *doc = &s->docs[s->ndocs++];
    *doc = (doc_t){
        .uri = copy_text(uri),
        .path = path_of_uri(uri),
        .version = json_u32_at(params, "textDocument.version", 0),
    };
    if (s->project.by_path.arena == nullptr ||
        !map_has(&s->project.by_path, str_from_cstr(doc->path))) {
        s->project_stale = true;
    }
    set_text(s, doc, json_text_at(params, "textDocument.text"));
}

static void on_change(server_t *s, const json_t *params) {
    doc_t *doc = doc_of_uri(s, json_text_at(params, "textDocument.uri"));
    const json_t *change = json_at(params, "contentChanges")->first;
    while (change != nullptr && change->next != nullptr) {
        change = change->next; /* each has the whole text, so the last one counts */
    }
    if (doc != nullptr && change != nullptr) {
        doc->version = json_u32_at(params, "textDocument.version", doc->version);
        set_text(s, doc, json_text_at(change, "text"));
    }
}

/* Finds the file and the byte in it that a request is about. */
static doc_t *asked_place(server_t *s, const json_t *params, uint32_t *offset) {
    doc_t *doc = doc_of_uri(s, json_text_at(params, "textDocument.uri"));
    if (doc != nullptr) {
        text_pos_t pos = {
            .line = json_u32_at(params, "position.line", 0),
            .column = json_u32_at(params, "position.character", 0),
        };
        str_t text = {.ptr = doc->text, .len = doc->len};
        *offset = (uint32_t)text_offset_of(text, pos, s->utf8);
    }
    return doc;
}

static void on_hover(server_t *s, const json_t *id, const json_t *params) {
    refresh(s);
    uint32_t offset = 0;
    const doc_t *doc = asked_place(s, params, &offset);
    for (size_t i = 0; i < s->nprograms && doc != nullptr; i++) {
        const lsp_program_t *program = s->programs[i].program;
        const lsp_file_t *file = lsp_program_file(program, doc->path);
        lsp_place_t where;
        buffer_t text;
        buffer_open(&text);
        bool found = file != nullptr &&
                     lsp_describe(program, file, offset, s->markdown, text.file, &where);
        char *said = buffer_close(&text);
        if (found) {
            buffer_t b;
            FILE *out = begin_answer(&b, id);
            fprintf(out, "{\"contents\":{\"kind\":\"%s\",\"value\":",
                    s->markdown ? "markdown" : "plaintext");
            json_write_text(out, (str_t){.ptr = said, .len = text.len});
            fputs("},\"range\":", out);
            write_range(s, out, where.text, where.start, where.end);
            fputc('}', out);
            end_answer(s, &b);
            free(said);
            return;
        }
        free(said);
    }
    answer(s, id, "null");
}

static void on_definition(server_t *s, arena_t *arena, const json_t *id, const json_t *params) {
    refresh(s);
    uint32_t offset = 0;
    const doc_t *doc = asked_place(s, params, &offset);
    for (size_t i = 0; i < s->nprograms && doc != nullptr; i++) {
        const lsp_program_t *program = s->programs[i].program;
        const lsp_file_t *file = lsp_program_file(program, doc->path);
        lsp_place_t place;
        if (file != nullptr && lsp_definition(program, file, offset, &place)) {
            buffer_t b;
            FILE *out = begin_answer(&b, id);
            if (!write_location(s, arena, out, &place)) {
                fputs("null", out);
            }
            end_answer(s, &b);
            return;
        }
    }
    answer(s, id, "null");
}

static void on_format(server_t *s, arena_t *arena, const json_t *id, const json_t *params) {
    const doc_t *doc = doc_of_uri(s, json_text_at(params, "textDocument.uri"));
    str_t text = doc != nullptr ? (str_t){.ptr = doc->text, .len = doc->len} : (str_t){};
    diag_array_t diags = {};
    str_t laid_out = {};
    text_edit_array_t edits = {};
    if (doc == nullptr || fmt_source(arena, text, &diags, &laid_out) != FMT_OK ||
        !text_edits(arena, text, laid_out, &edits)) {
        answer(s, id, "null"); /* a file with a syntax error stays as it is */
        return;
    }
    buffer_t b;
    FILE *out = begin_answer(&b, id);
    fputc('[', out);
    for (size_t i = 0; i < edits.len; i++) {
        fputs(i > 0 ? ",{\"range\":" : "{\"range\":", out);
        write_range(s, out, text, edits.items[i].start, edits.items[i].end);
        fputs(",\"newText\":", out);
        json_write_text(out, edits.items[i].text);
        fputc('}', out);
    }
    fputc(']', out);
    end_answer(s, &b);
}

static void on_request(server_t *s, arena_t *arena, const json_t *id, str_t method,
                       const json_t *params) {
    if (str_eq_cstr(method, "initialize") && !s->is_started) {
        on_initialize(s, id, params);
    } else if (!s->is_started) {
        refuse(s, id, NOT_STARTED, "the first request has to be 'initialize'");
    } else if (s->is_shut_down || str_eq_cstr(method, "initialize")) {
        refuse(s, id, BAD_REQUEST, "this request is not possible now");
    } else if (str_eq_cstr(method, "shutdown")) {
        s->is_shut_down = true;
        answer(s, id, "null");
    } else if (str_eq_cstr(method, "textDocument/hover")) {
        on_hover(s, id, params);
    } else if (str_eq_cstr(method, "textDocument/definition")) {
        on_definition(s, arena, id, params);
    } else if (str_eq_cstr(method, "textDocument/formatting")) {
        on_format(s, arena, id, params);
    } else {
        refuse(s, id, UNKNOWN_METHOD, "xo lsp does not have this method");
    }
}

static void on_notification(server_t *s, str_t method, const json_t *params) {
    if (str_eq_cstr(method, "exit")) {
        s->is_ended = true;
    } else if (!s->is_started || s->is_shut_down) {
        return;
    } else if (str_eq_cstr(method, "initialized")) {
        on_initialized(s);
    } else if (str_eq_cstr(method, "textDocument/didOpen")) {
        on_open(s, params);
    } else if (str_eq_cstr(method, "textDocument/didChange")) {
        on_change(s, params);
    } else if (str_eq_cstr(method, "textDocument/didClose")) {
        close_doc(s, json_text_at(params, "textDocument.uri"));
    } else if (str_eq_cstr(method, "textDocument/didSave") ||
               str_eq_cstr(method, "workspace/didChangeWatchedFiles")) {
        disk_changed(s);
    } else if (str_eq_cstr(method, "workspace/didChangeWorkspaceFolders")) {
        on_folders(s, params);
    }
}

static void on_message(server_t *s, str_t text) {
    arena_t *arena = must(arena_create(64 * 1024));
    const json_t *message = json_read(arena, text);
    const json_t *id = json_at(message, "id");
    str_t method = json_text_at(message, "method");
    if (message == nullptr) {
        refuse(s, id, BAD_JSON, "this is not JSON");
    } else if (method.len == 0) {
        /* An answer to a request of ours; there is nothing to do with it. */
    } else if (id->kind != JSON_NULL) {
        on_request(s, arena, id, method, json_at(message, "params"));
    } else {
        on_notification(s, method, json_at(message, "params"));
    }
    arena_destroy(arena);
}

/* --- Reading ------------------------------------------------------------------------------ */

/*
 * Finds the message at the start of the input. Returns how long that is with its header, or 0 if
 * not all of it is here yet, or SIZE_MAX if this is not the protocol.
 */
static size_t find_message(const server_t *s, str_t *out) {
    static const char name[] = "Content-Length:";
    const char *end = memmem(s->input, s->input_len, "\r\n\r\n", 4);
    if (end == nullptr) {
        return s->input_len > 4096 ? SIZE_MAX : 0;
    }
    size_t len = SIZE_MAX;
    for (const char *line = s->input; line < end + 2;) {
        const char *stop = memmem(line, (size_t)(end + 2 - line), "\r\n", 2);
        if ((size_t)(stop - line) > strlen(name) && strncasecmp(line, name, strlen(name)) == 0) {
            len = 0;
            const char *at = line + strlen(name);
            while (*at == ' ') {
                at++;
            }
            for (; *at >= '0' && *at <= '9' && len <= MAX_MESSAGE; at++) {
                len = len * 10 + (size_t)(*at - '0');
            }
        }
        line = stop + 2;
    }
    if (len > MAX_MESSAGE) {
        return SIZE_MAX;
    }
    size_t header = (size_t)(end + 4 - s->input);
    if (s->input_len - header < len) {
        return 0;
    }
    *out = (str_t){.ptr = s->input + header, .len = len};
    return header + len;
}

/* Reads what there is. Returns false at the end. */
static bool read_input(server_t *s) {
    if (s->input_cap - s->input_len < 64 * 1024) {
        s->input_cap = s->input_cap * 2 + 64 * 1024;
        s->input = must(realloc(s->input, s->input_cap));
    }
    ssize_t n = read(s->in, s->input + s->input_len, s->input_cap - s->input_len);
    s->input_len += n > 0 ? (size_t)n : 0;
    return n > 0;
}

static void free_server(server_t *s) {
    for (size_t i = 0; i < s->nprograms; i++) {
        lsp_program_free(s->programs[i].program);
    }
    for (size_t i = 0; i < s->ndocs; i++) {
        free(s->docs[i].uri);
        free(s->docs[i].path);
        free(s->docs[i].text);
    }
    for (size_t i = 0; i < s->nfolders; i++) {
        free(s->folders[i]);
    }
    for (size_t i = 0; i < s->nshown; i++) {
        free(s->shown[i].uri);
        free(s->shown[i].message);
    }
    free(s->programs);
    free(s->docs);
    free(s->folders);
    free(s->shown);
    free(s->input);
    arena_destroy(s->project.arena);
}

int lsp_serve(int in, FILE *out) {
    server_t s = {.in = in, .out = out};
    while (!s.is_ended) {
        str_t message = {};
        size_t used = s.input_len > 0 ? find_message(&s, &message) : 0;
        if (used == SIZE_MAX) {
            fputs("xo lsp: this is for editors, which send messages of the Language Server "
                  "Protocol\n",
                  stderr);
            break;
        }
        if (used > 0) {
            on_message(&s, message);
            s.input_len -= used;
            memmove(s.input, s.input + used, s.input_len);
            continue;
        }
        struct pollfd ready = {.fd = in, .events = POLLIN};
        if (s.stale && poll(&ready, 1, QUIET_MS) == 0) {
            refresh(&s);
        } else if (!read_input(&s)) {
            break;
        }
    }
    int status = s.is_ended && s.is_shut_down ? 0 : 1;
    free_server(&s);
    return status;
}
