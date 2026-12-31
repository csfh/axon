/*
 * lsp/project.c - Which source files of a folder import which.
 */

#include "lsp/project.h"

#include <dirent.h>
#include <string.h>
#include <sys/stat.h>

#include "modules/loader/internal.h"

/* More than any folder of source files has, and still read in a moment. */
constexpr size_t MAX_ENTRIES = 50'000;
constexpr size_t MAX_FILES = 5'000;
constexpr uint32_t MAX_DEPTH = 16;

/* The path in an import of a file on this line, as in `/ ./search`, or an empty text. */
static str_t import_on(str_t line) {
    size_t at = 0;
    while (at < line.len && (line.ptr[at] == ' ' || line.ptr[at] == '\t')) {
        at++;
    }
    if (at >= line.len || line.ptr[at] != '/') {
        return (str_t){};
    }
    at++;
    while (at < line.len && (line.ptr[at] == ' ' || line.ptr[at] == '\t')) {
        at++;
    }
    size_t end = at;
    while (end < line.len && strchr(" \t\r;", line.ptr[end]) == nullptr) {
        end++;
    }
    str_t path = str_slice(line, at, end);
    return path.len > 1 && path.ptr[0] == '.' ? path : (str_t){};
}

/* The file or folder that `path` names in a file in the folder `dir`, or NULL. */
static const char *find_import(arena_t *arena, const char *dir, str_t path) {
    struct stat info;
    char *file = mod_fmt_arena(arena, "%s/%.*s.axon", dir, STR_ARG(path));
    if (file != nullptr && stat(file, &info) == 0 && S_ISREG(info.st_mode)) {
        return mod_realpath_arena(arena, file);
    }
    char *folder = mod_fmt_arena(arena, "%s/%.*s", dir, STR_ARG(path));
    return folder != nullptr ? mod_realpath_arena(arena, folder) : nullptr;
}

bool project_add_file(project_t *project, const char *path, str_t text) {
    arena_t *arena = project->arena;
    project_file_t file = {.path = arena_strdup(arena, path)};
    const char *dir = mod_dirname_dup(arena, path);
    if (file.path == nullptr || dir == nullptr) {
        return false;
    }
    for (size_t at = 0; at < text.len;) {
        const char *stop = memchr(text.ptr + at, '\n', text.len - at);
        size_t end = stop != nullptr ? (size_t)(stop - text.ptr) : text.len;
        str_t import = import_on(str_slice(text, at, end));
        const char *found = import.len > 0 ? find_import(arena, dir, import) : nullptr;
        if (found != nullptr && !array_push(arena, &file.imports, found)) {
            return false;
        }
        at = end + 1;
    }
    size_t known = (size_t)(uintptr_t)map_get(&project->by_path, str_from_cstr(path));
    if (known > 0) {
        project->files.items[known - 1] = file;
        return true;
    }
    return array_push(arena, &project->files, file) &&
           map_put(&project->by_path, str_from_cstr(path),
                   (void *)(uintptr_t)project->files.len);
}

static bool is_source_name(const char *name) {
    size_t len = strlen(name);
    return len > 5 && strcmp(name + len - 5, ".axon") == 0;
}

static bool add_folder(project_t *project, const char *path, const loader_source_t *sources,
                       size_t nsources, uint32_t depth) {
    DIR *dir = depth < MAX_DEPTH ? opendir(path) : nullptr;
    if (dir == nullptr) {
        return true;
    }
    bool ok = true;
    const struct dirent *entry = nullptr;
    while (ok && project->seen < MAX_ENTRIES && project->files.len < MAX_FILES &&
           (entry = readdir(dir)) != nullptr) {
        project->seen++;
        struct stat info;
        if (entry->d_name[0] == '.' || strcmp(entry->d_name, "node_modules") == 0 ||
            (entry->d_type == DT_REG && !is_source_name(entry->d_name))) {
            continue;
        }
        const char *child = mod_fmt_arena(project->arena, "%s/%s",
                                          strcmp(path, "/") == 0 ? "" : path, entry->d_name);
        if (child == nullptr) {
            ok = false;
        } else if (lstat(child, &info) != 0) {
            continue;
        } else if (S_ISDIR(info.st_mode)) {
            ok = add_folder(project, child, sources, nsources, depth + 1);
        } else if (S_ISREG(info.st_mode) && is_source_name(entry->d_name)) {
            str_t text = {};
            bool found = false;
            for (size_t i = 0; i < nsources && !found; i++) {
                found = strcmp(sources[i].path, child) == 0;
                text = found ? sources[i].text : text;
            }
            if (found || mod_read_disk_file(project->arena, child, &text)) {
                ok = project_add_file(project, child, text);
            }
        }
    }
    closedir(dir);
    return ok;
}

bool project_add_folder(project_t *project, const char *path, const loader_source_t *sources,
                        size_t nsources) {
    if (project->by_path.arena == nullptr) {
        map_init(&project->by_path, project->arena);
    }
    const char *real = mod_realpath_arena(project->arena, path);
    return real == nullptr || add_folder(project, real, sources, nsources, 0);
}

static bool imports(const project_file_t *file, const char *path, const char *dir) {
    for (size_t i = 0; i < file->imports.len; i++) {
        if (strcmp(file->imports.items[i], path) == 0 || strcmp(file->imports.items[i], dir) == 0) {
            return true;
        }
    }
    return false;
}

bool project_users(project_t *project, const char *path, size_t max, path_array_t *out) {
    arena_t *arena = project->arena;
    path_array_t queue = {};
    map_t seen;
    map_init(&seen, arena);
    if (!array_push(arena, &queue, path) || !map_put(&seen, str_from_cstr(path), nullptr)) {
        return false;
    }
    for (size_t i = 0; i < queue.len; i++) {
        const char *used = queue.items[i];
        const char *dir = mod_dirname_dup(arena, used);
        bool is_used = false;
        if (dir == nullptr) {
            return false;
        }
        for (size_t f = 0; f < project->files.len; f++) {
            const project_file_t *file = &project->files.items[f];
            if (strcmp(file->path, used) == 0 || !imports(file, used, dir)) {
                continue;
            }
            is_used = true;
            if (!map_has(&seen, str_from_cstr(file->path)) &&
                (!array_push(arena, &queue, file->path) ||
                 !map_put(&seen, str_from_cstr(file->path), nullptr))) {
                return false;
            }
        }
        if (!is_used && i > 0) {
            if (out->len >= max) {
                return true;
            }
            if (!array_push(arena, out, used)) {
                return false;
            }
        }
    }
    return true;
}
