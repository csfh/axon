/*
 * main.c - Command-line driver for the `xo` executable.
 *
 *   xo run [-p|--profile] [--json] [--no-cache] [--watch] [--mem-limit <limit>] <file>
 *   xo bench [-n <N>|--iters <N>] [--warmup <W>] [--json] [--no-cache] [--mem-limit <limit>] <file>
 *   xo llvm <file>             print verified LLVM IR for a program
 *   xo build [-o <out>] [-p|--profile] [--json] [--no-cache] <file>
 *   xo hash <file>             print per-function BLAKE3 content hashes
 *   xo cache <stats|clear>     inspect or clear the BLAKE3 compile cache
 *   xo verify <file>           prove contracts and runtime safety with z3
 *   xo ir <file>               lower, verify, and dump typed Axon IR
 *   xo lex <file>              print the tokens of a source file
 *   xo parse <file>            print the syntax tree of a source file
 *   xo check <file>            resolve names and infer types, and print the instances
 *   xo fmt [--check] [<file or folder>...]
 *                              lay out source files the one way there is
 *   xo lsp                     tell an editor about errors, types, and places
 *   xo syntax [-o <file>]      emit a TextMate grammar (.tmLanguage.json)
 *   xo version                 print the Axon and LLVM versions
 */


#include <stdio.h>
#include <string.h>

#include <llvm-c/Core.h>

#include "cli/internal.h"

/* Parses a positive (or zero when `allow_zero`) decimal count argument. */

int main(int argc, char **argv) {
    if (argc < 2) {
        axon_cli_print_usage(stderr);
        return 2;
    }

    const char *command = argv[1];
    int rest_argc = argc - 2;
    char **rest_argv = argv + 2;

    if (strcmp(command, "run") == 0) {
        return axon_cli_cmd_llvm("run", true, rest_argc, rest_argv);
    }
    if (strcmp(command, "bench") == 0) {
        return axon_cli_cmd_bench(rest_argc, rest_argv);
    }
    if (strcmp(command, "hash") == 0) {
        return axon_cli_cmd_hash(rest_argc, rest_argv);
    }
    if (strcmp(command, "cache") == 0) {
        return axon_cli_cmd_cache(rest_argc, rest_argv);
    }
    if (strcmp(command, "verify") == 0) {
        return axon_cli_cmd_verify(rest_argc, rest_argv);
    }
    if (strcmp(command, "llvm") == 0) {
        return axon_cli_cmd_llvm("llvm", false, rest_argc, rest_argv);
    }
    if (strcmp(command, "build") == 0) {
        return axon_cli_cmd_build(rest_argc, rest_argv);
    }
    if (strcmp(command, "ir") == 0) {
        return axon_cli_cmd_ir(rest_argc, rest_argv);
    }
    if (strcmp(command, "lex") == 0) {
        return axon_cli_cmd_lex(rest_argc, rest_argv);
    }
    if (strcmp(command, "parse") == 0) {
        return axon_cli_cmd_parse(rest_argc, rest_argv);
    }
    if (strcmp(command, "check") == 0) {
        return axon_cli_cmd_check(rest_argc, rest_argv);
    }
    if (strcmp(command, "fmt") == 0) {
        return axon_cli_cmd_fmt(rest_argc, rest_argv);
    }
    if (strcmp(command, "lsp") == 0) {
        return axon_cli_cmd_lsp(rest_argc, rest_argv);
    }
    if (strcmp(command, "syntax") == 0) {
        return axon_cli_cmd_syntax(rest_argc, rest_argv);
    }
    if (strcmp(command, "version") == 0) {
        unsigned major = 0;
        unsigned minor = 0;
        unsigned patch = 0;
        LLVMGetVersion(&major, &minor, &patch);
        printf("xo %s (LLVM %u.%u.%u)\n", AXON_VERSION, major, minor, patch);
        return 0;
    }
    if (strcmp(command, "help") == 0 || strcmp(command, "-h") == 0 ||
        strcmp(command, "--help") == 0) {
        axon_cli_print_usage(stdout);
        return 0;
    }

    fprintf(stderr, "xo: unknown command '%s'\n\n", command);
    axon_cli_print_usage(stderr);
    return 2;
}
