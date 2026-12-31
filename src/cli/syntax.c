/*
 * cli/syntax.c - `axon syntax [-o <file>]` TextMate grammar (.tmLanguage.json) emitter.
 */

#include "cli/internal.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include "syntax/textmate.h"

int axon_cli_cmd_syntax(int argc, char **argv) {
    const char *out_path = nullptr;
    for (int i = 0; i < argc; i++) {
        if (strcmp(argv[i], "-o") == 0) {
            if (out_path != nullptr) {
                fprintf(stderr, "axon syntax: duplicate '-o' option\n\n");
                axon_cli_print_usage(stderr);
                return 2;
            }
            if (i + 1 >= argc || argv[i + 1][0] == '\0') {
                fprintf(stderr, "axon syntax: '-o' requires an output path\n\n");
                axon_cli_print_usage(stderr);
                return 2;
            }
            out_path = argv[++i];
        } else if (argv[i][0] == '-' && argv[i][1] != '\0') {
            fprintf(stderr, "axon syntax: unknown option '%s'\n\n", argv[i]);
            axon_cli_print_usage(stderr);
            return 2;
        } else {
            fprintf(stderr, "axon syntax: unexpected argument '%s'\n\n", argv[i]);
            axon_cli_print_usage(stderr);
            return 2;
        }
    }

    arena_t *arena = arena_create(16 * 1024);
    if (arena == nullptr) {
        fprintf(stderr, "axon syntax: out of memory\n");
        return 1;
    }

    FILE *out = stdout;
    if (out_path != nullptr) {
        out = fopen(out_path, "wb");
        if (out == nullptr) {
            fprintf(stderr, "axon syntax: cannot open '%s': %s\n", out_path, strerror(errno));
            arena_destroy(arena);
            return 1;
        }
    }

    bool ok = textmate_emit(arena, out);
    int status = 0;
    if (out_path != nullptr) {
        int close_rc = fclose(out);
        if (!ok || close_rc != 0) {
            fprintf(stderr, "axon syntax: failed to write '%s'\n", out_path);
            status = 1;
        }
    } else if (!ok || fflush(out) != 0) {
        fprintf(stderr, "axon syntax: failed to write output\n");
        status = 1;
    }

    arena_destroy(arena);
    return status;
}
