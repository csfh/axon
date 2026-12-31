#!/bin/sh
# Golden test for `std/cli`: what a program does with its arguments.
#
# Builds tests/golden/cli/options.xo and starts it once for each line of arguments below. What
# it prints, with stderr after stdout, and its exit status must match
# tests/golden/cli/options.expected. To see a change: sh tests/golden/cli.sh build/debug/xo --show

set -u

BIN="${1:-./build/debug/xo}"
src=tests/golden/cli/options.xo
expected=tests/golden/cli/options.expected

tmp=$(mktemp -d)
export AXON_CACHE_DIR="$tmp/cache"
trap 'rm -rf "$tmp"' EXIT

if ! "$BIN" build "$src" -o "$tmp/options"; then
    printf 'FAIL cli/options: build failed\n' >&2
    exit 1
fi

try() {
    printf '$ options'
    for arg in "$@"; do
        printf " '%s'" "$arg"
    done
    printf '\n'
    "$tmp/options" "$@" 2>&1
    printf 'exit %s\n\n' "$?"
}

{
    try
    try --help
    try -h
    try -v --help --nonsense
    try --width 400 a.jpg -v b.jpg
    try -w400 -w=500 --width=600
    try -vw 400 - ''
    try --tag x -ty --tag=y=z -t=q --out=
    try -o there -- -v --width --
    try --height -7 -n
    try -5
    try -n
    try --widht 3
    try --hel
    try --xyz
    try -vx
    try -é
    try --w 3
    try --n
    try --=3
    try ---
    try -w
    try --width=
    try --width abc
    try -w 1.5
    try -w 99999999999999999999
    try --verbose=1
    try -v=1
} >"$tmp/out"

if [ "${2:-}" = --show ]; then
    cat "$tmp/out"
    exit 0
fi

# The same under `xo run`, which has the program inside the compiler.
"$BIN" run "$src" -- -vw 400 a >"$tmp/run" 2>&1 && "$tmp/options" -vw 400 a >"$tmp/built" 2>&1
"$BIN" run "$src" -- --width abc >>"$tmp/run" 2>&1
printf 'exit %s\n' "$?" >>"$tmp/run"
"$tmp/options" --width abc >>"$tmp/built" 2>&1
printf 'exit %s\n' "$?" >>"$tmp/built"

failures=0
for pair in "options $expected $tmp/out" "run $tmp/built $tmp/run"; do
    # shellcheck disable=SC2086 # three words
    set -- $pair
    if diff -u "$2" "$3" >&2; then
        printf '  ok   cli/%s\n' "$1"
    else
        printf 'FAIL cli/%s\n' "$1" >&2
        failures=$((failures + 1))
    fi
done
[ "$failures" -eq 0 ]
