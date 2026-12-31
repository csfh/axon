#!/bin/sh
# Usage: stubs.sh <library> <object>...
#
# Writes x86-64 assembly with a function for each one of LLVM that the objects call. It jumps to
# where a table says: at first to code that has load.c fill the table, and then to the library.
set -eu
# The name that programs linked with the library look for.
library=$(objdump -p "$1" | awk '$1 == "SONAME" { print $2 }')
[ -n "$library" ]
shift
nm -u "$@" | awk -v library="$library" '
$1 == "U" && $2 ~ /^LLVM/ && !seen[$2]++ { names[n++] = $2 }
END {
    print "\t.text"
    for (i = 0; i < n; i++) {
        printf "\t.globl %s\n\t.type %s, @function\n%s:\n", names[i], names[i], names[i]
        printf "\tendbr64\n\tjmp *at+%d(%%rip)\n", i * 8
        printf "first%d:\n\tendbr64\n\tpushq $%d\n\tjmp load\n", i, i
        printf "\t.size %s, .-%s\n", names[i], names[i]
    }
    # The arguments are kept: six numbers, eight floats, and how many floats there are.
    split("rax rdi rsi rdx rcx r8 r9", regs, " ")
    print "load:\n\tpushq %rbp\n\tmovq %rsp, %rbp\n\tandq $-16, %rsp\n\tsubq $192, %rsp"
    for (i = 1; i <= 7; i++) printf "\tmovq %%%s, %d(%%rsp)\n", regs[i], 120 + i * 8
    for (i = 0; i < 8; i++) printf "\tmovaps %%xmm%d, %d(%%rsp)\n", i, i * 16
    print "\tleaq library(%rip), %rdi\n\tleaq names(%rip), %rsi\n\tleaq at(%rip), %rdx"
    print "\tcall axon_llvm_load"
    for (i = 0; i < 8; i++) printf "\tmovaps %d(%%rsp), %%xmm%d\n", i * 16, i
    for (i = 1; i <= 7; i++) printf "\tmovq %d(%%rsp), %%%s\n", 120 + i * 8, regs[i]
    print "\tleave\n\tpopq %r11\n\tleaq at(%rip), %r10\n\tjmp *(%r10,%r11,8)"
    print "\t.section .rodata\nlibrary:\n\t.asciz \"" library "\"\nnames:"
    for (i = 0; i < n; i++) printf "\t.asciz \"%s\"\n", names[i]
    print "\t.byte 0\n\t.data\n\t.balign 8\nat:"
    for (i = 0; i < n; i++) printf "\t.quad first%d\n", i
    print "\t.section .note.GNU-stack,\"\",@progbits"
}'
