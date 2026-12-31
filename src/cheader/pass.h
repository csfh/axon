/*
 * cheader/pass.h - How C passes a struct or union by value.
 */

#ifndef AXON_CHEADER_PASS_H
#define AXON_CHEADER_PASS_H

#include "cheader/cheader.h"
#include "cheader/clang.h"

/* Finds out how C passes the canonical type `type`, which is `record`, and notes it there. */
void c_read_passing(const clang_t *cx, cx_type_t type, c_record_t *record);

#endif
