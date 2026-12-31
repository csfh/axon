/*
 * cli/lsp.c - `xo lsp`: the server that editors start for Axon files.
 */

#include "cli/internal.h"

#include <string.h>
#include <unistd.h>

#include "lsp/server.h"

int axon_cli_cmd_lsp(int argc, char **argv) {
    for (int i = 0; i < argc; i++) {
        /* Many editors add it, and there is no other way. */
        if (strcmp(argv[i], "--stdio") != 0) {
            fprintf(stderr, "xo lsp: unknown option '%s'\n\n", argv[i]);
            axon_cli_print_usage(stderr);
            return 2;
        }
    }
    /* Whatever else is printed must not get in between the messages. */
    int fd = dup(STDOUT_FILENO);
    FILE *out = fd >= 0 && dup2(STDERR_FILENO, STDOUT_FILENO) >= 0 ? fdopen(fd, "wb") : nullptr;
    if (out == nullptr) {
        fprintf(stderr, "xo lsp: cannot write to the editor\n");
        return 1;
    }
    int status = lsp_serve(STDIN_FILENO, out);
    fclose(out);
    return status;
}
