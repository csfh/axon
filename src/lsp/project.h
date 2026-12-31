/*
 * lsp/project.h - Which source files of a folder import which.
 *
 * A file that others import has its types from their calls, so `xo lsp` checks the programs that
 * use it. These are found by reading the imports of all `.axon` files around it.
 */

#ifndef AXON_LSP_PROJECT_H
#define AXON_LSP_PROJECT_H

#include "base/arena.h"
#include "base/array.h"
#include "base/map.h"
#include "modules/loader.h"

typedef array_t(const char *) path_array_t;

typedef struct project_file_t {
    const char *path;     /* the real path */
    path_array_t imports; /* the files and folders that it imports, as real paths */
} project_file_t;

typedef struct project_t {
    arena_t *arena;
    array_t(project_file_t) files;
    map_t by_path; /* index in `files` plus 1 */
    size_t seen;   /* how many entries of folders were looked at */
} project_t;

/*
 * Reads the folder `path` and those below, except for ones that start with "." or that are
 * links, and `node_modules`. It stops when there is too much, as in a home folder. Files in
 * `sources` have the text that is there. Returns false when out of memory.
 */
[[nodiscard]] bool project_add_folder(project_t *project, const char *path,
                                      const loader_source_t *sources, size_t nsources);

/* Adds the file `path` with the text `text`, or replaces what is known of it. */
[[nodiscard]] bool project_add_file(project_t *project, const char *path, str_t text);

/*
 * Adds to `out` the programs that use the file `path`: files that nobody imports, and that
 * import it themselves or through others. At most `max`. None if nobody imports it.
 */
[[nodiscard]] bool project_users(project_t *project, const char *path, size_t max,
                                 path_array_t *out);

#endif
