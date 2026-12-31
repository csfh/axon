/*
 * llvmgen/lazy/load.h - Loads the LLVM library when it is first called.
 */

#ifndef AXON_LLVMGEN_LAZY_LOAD_H
#define AXON_LLVMGEN_LAZY_LOAD_H

/*
 * Writes the addresses of the functions of `library` to `at`. Their `names` end with a NUL each,
 * and the last with two. Only the code from stubs.sh calls this. Exits when that fails.
 */
void axon_llvm_load(const char *library, const char *names, _Atomic(void *) *at);

#endif
