/*
 * report.h - Human-readable and JSON printers for `axon run -p`, `axon build -p`,
 * and `axon bench`.
 */

#ifndef AXON_REPORT_H
#define AXON_REPORT_H

#include <stdio.h>

#include "base/time.h"
#include "llvmgen/llvmgen.h"
#include "axon_rt.h"

void print_profile_report(FILE *out, const char *path, const axon_profile_t *p,
                          const axon_rt_stats_t *st, bool is_build, bool json);

void print_bench_report(FILE *out, const char *path, const llvmgen_bench_t *b,
                        const axon_profile_t *p, bool json);

#endif
