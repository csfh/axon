#!/bin/sh
# Golden tests for `xo fmt`: tests/golden/fmt/<name>.xo becomes <name>.fmt, which
# stays as it is. Then what the command does with files and folders, and that the
# Axon code of this repository is formatted.

set -u

BIN=$(realpath "${1:-./build/debug/xo}")
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
tmp=$(mktemp -d)
trap 'chmod -R u+w "$tmp"; rm -rf "$tmp"' EXIT
passed=0
failures=0

# expect <name> <wanted> <got>
expect() {
    if [ "$2" = "$3" ]; then
        passed=$((passed + 1))
    else
        printf 'FAIL %s:\n--- expected\n%s\n--- got\n%s\n' "$1" "$2" "$3" >&2
        failures=$((failures + 1))
    fi
}

# Runs xo fmt in "$tmp/w", and gives its exit code, then what it prints.
fmt() {
    out=$(cd "$tmp/w" && "$BIN" fmt "$@" 2>&1)
    printf '%s %s' "$?" "$out"
}

for source in "$ROOT"/tests/golden/fmt/*.xo; do
    name=$(basename "$source" .xo)
    rm -rf "$tmp/w"
    mkdir "$tmp/w"
    cp "$source" "$tmp/w/a.xo"
    expect "$name" '0 a.xo' "$(fmt a.xo)"
    expect "$name text" "$(cat "${source%.xo}.fmt")" "$(cat "$tmp/w/a.xo")"
    expect "$name again" '0 ' "$(fmt a.xo)"
done

ugly='$ _=1'
pretty='$ _ = 1'
reset() {
    rm -rf "$tmp/w"
    mkdir -p "$tmp/w/lib/deep" "$tmp/w/.hidden"
    for file in b.xo a.xo lib/c.xo lib/deep/d.xo .hidden/e.xo notes.txt; do
        printf '%s\n' "$ugly" >"$tmp/w/$file"
    done
}

reset
all=$(printf 'a.xo\nb.xo\nlib/c.xo\nlib/deep/d.xo')
expect 'check lists files' "1 $all" "$(fmt --check)"
expect 'check changes nothing' "$ugly" "$(cat "$tmp/w/a.xo")"
expect 'a folder' "0 $(printf 'lib/c.xo\nlib/deep/d.xo')" "$(fmt lib)"
expect 'two files' "0 $(printf 'b.xo\na.xo')" "$(fmt b.xo a.xo)"
expect 'files are written' "$pretty" "$(cat "$tmp/w/lib/deep/d.xo")"
expect 'hidden folders are left alone' "$ugly" "$(cat "$tmp/w/.hidden/e.xo")"
expect 'other files are left alone' "$ugly" "$(cat "$tmp/w/notes.txt")"
expect 'check of formatted files' '0 ' "$(fmt --check)"
expect 'a named file needs no .xo' '0 notes.txt' "$(fmt notes.txt)"

reset
printf '$ _ = (1\n' >"$tmp/w/a.xo"
expect 'a syntax error stops one file' \
    "1 $(printf "a.xo:2:1: error: expected ')'\nb.xo\nlib/c.xo\nlib/deep/d.xo")" "$(fmt)"
expect 'and leaves it alone' '$ _ = (1' "$(cat "$tmp/w/a.xo")"

reset
chmod 640 "$tmp/w/a.xo"
ln -s a.xo "$tmp/w/link.xo"
ln -s . "$tmp/w/loop"
expect 'links are not followed in folders' "1 $all" "$(fmt --check)"
expect 'but are when named' '0 link.xo' "$(fmt link.xo)"
expect 'and stay links' "a.xo $pretty" "$(readlink "$tmp/w/link.xo") $(cat "$tmp/w/a.xo")"
expect 'permissions stay' '-rw-r-----' "$(ls -l "$tmp/w/a.xo" | cut -c1-10)"
expect 'nothing is left over' "$(printf 'a.xo\nb.xo\nlib\nlink.xo\nloop\nnotes.txt')" \
    "$(ls "$tmp/w")"

expect 'no such file' "1 xo fmt: cannot open 'nope.xo': No such file or directory" \
    "$(fmt nope.xo)"
expect 'an unknown option' "2 xo fmt: unknown option '--fast'" "$(fmt --fast | head -n 1)"
if [ "$(id -u)" -ne 0 ]; then
    chmod a-w "$tmp/w/lib"
    expect 'a folder that is read-only' \
        "1 xo fmt: cannot write 'lib/c.xo': Permission denied" "$(fmt lib/c.xo)"
fi

expect 'this repository is formatted' '' \
    "$(cd "$ROOT" && "$BIN" fmt --check std examples benchmarks 2>&1)"

if [ "$failures" -ne 0 ]; then
    printf '%d fmt tests failed\n' "$failures" >&2
    exit 1
fi
printf '%d fmt tests passed\n' "$passed"
