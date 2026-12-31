#!/bin/sh
# Golden tests for `axon fmt`: tests/golden/fmt/<name>.axon becomes <name>.fmt, which
# stays as it is. Then what the command does with files and folders, and that the
# Axon code of this repository is formatted.

set -u

BIN=$(realpath "${1:-./build/debug/axon}")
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

# Runs axon fmt in "$tmp/w", and gives its exit code, then what it prints.
fmt() {
    out=$(cd "$tmp/w" && "$BIN" fmt "$@" 2>&1)
    printf '%s %s' "$?" "$out"
}

for source in "$ROOT"/tests/golden/fmt/*.axon; do
    name=$(basename "$source" .axon)
    rm -rf "$tmp/w"
    mkdir "$tmp/w"
    cp "$source" "$tmp/w/a.axon"
    expect "$name" '0 a.axon' "$(fmt a.axon)"
    expect "$name text" "$(cat "${source%.axon}.fmt")" "$(cat "$tmp/w/a.axon")"
    expect "$name again" '0 ' "$(fmt a.axon)"
done

ugly='$ _=1'
pretty='$ _ = 1'
reset() {
    rm -rf "$tmp/w"
    mkdir -p "$tmp/w/lib/deep" "$tmp/w/.hidden"
    for file in b.axon a.axon lib/c.axon lib/deep/d.axon .hidden/e.axon notes.txt; do
        printf '%s\n' "$ugly" >"$tmp/w/$file"
    done
}

reset
all=$(printf 'a.axon\nb.axon\nlib/c.axon\nlib/deep/d.axon')
expect 'check lists files' "1 $all" "$(fmt --check)"
expect 'check changes nothing' "$ugly" "$(cat "$tmp/w/a.axon")"
expect 'a folder' "0 $(printf 'lib/c.axon\nlib/deep/d.axon')" "$(fmt lib)"
expect 'two files' "0 $(printf 'b.axon\na.axon')" "$(fmt b.axon a.axon)"
expect 'files are written' "$pretty" "$(cat "$tmp/w/lib/deep/d.axon")"
expect 'hidden folders are left alone' "$ugly" "$(cat "$tmp/w/.hidden/e.axon")"
expect 'other files are left alone' "$ugly" "$(cat "$tmp/w/notes.txt")"
expect 'check of formatted files' '0 ' "$(fmt --check)"
expect 'a named file needs no .axon' '0 notes.txt' "$(fmt notes.txt)"

reset
printf '$ _ = (1\n' >"$tmp/w/a.axon"
expect 'a syntax error stops one file' \
    "1 $(printf "a.axon:2:1: error: expected ')'\nb.axon\nlib/c.axon\nlib/deep/d.axon")" "$(fmt)"
expect 'and leaves it alone' '$ _ = (1' "$(cat "$tmp/w/a.axon")"

reset
chmod 640 "$tmp/w/a.axon"
ln -s a.axon "$tmp/w/link.axon"
ln -s . "$tmp/w/loop"
expect 'links are not followed in folders' "1 $all" "$(fmt --check)"
expect 'but are when named' '0 link.axon' "$(fmt link.axon)"
expect 'and stay links' "a.axon $pretty" "$(readlink "$tmp/w/link.axon") $(cat "$tmp/w/a.axon")"
expect 'permissions stay' '-rw-r-----' "$(ls -l "$tmp/w/a.axon" | cut -c1-10)"
expect 'nothing is left over' "$(printf 'a.axon\nb.axon\nlib\nlink.axon\nloop\nnotes.txt')" \
    "$(ls "$tmp/w")"

expect 'no such file' "1 axon fmt: cannot open 'nope.axon': No such file or directory" \
    "$(fmt nope.axon)"
expect 'an unknown option' "2 axon fmt: unknown option '--fast'" "$(fmt --fast | head -n 1)"
if [ "$(id -u)" -ne 0 ]; then
    chmod a-w "$tmp/w/lib"
    expect 'a folder that is read-only' \
        "1 axon fmt: cannot write 'lib/c.axon': Permission denied" "$(fmt lib/c.axon)"
fi

expect 'this repository is formatted' '' \
    "$(cd "$ROOT" && "$BIN" fmt --check std examples benchmarks 2>&1)"

if [ "$failures" -ne 0 ]; then
    printf '%d fmt tests failed\n' "$failures" >&2
    exit 1
fi
printf '%d fmt tests passed\n' "$passed"
