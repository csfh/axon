/*
 * lsp/server.h - `xo lsp`: tells an editor about Axon files while someone writes them.
 *
 * It speaks the Language Server Protocol, which most editors know: messages in JSON, each after a
 * line with its length. It shows errors, says what a name is, goes to where that is made, and
 * lays out files as `xo fmt` does.
 *
 * All happens in one thread. A change only marks what has to be checked again; that is done when
 * the editor asks something, or has been quiet for a moment.
 */

#ifndef AXON_LSP_SERVER_H
#define AXON_LSP_SERVER_H

#include <stdio.h>

/*
 * Reads messages from the file descriptor `in` and writes to `out`, until the editor ends it.
 * Returns 0 if the editor did that in the right way, and 1 if it just went away.
 */
int lsp_serve(int in, FILE *out);

#endif
