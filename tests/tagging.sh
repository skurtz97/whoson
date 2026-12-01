#!/bin/sh
# Character-set behaviour that broke output in 1.12 and 1.13: a regular file
# must be written as ISO8859-1 text, and the table must reach the next
# program through a pipe.  (A pipe cannot show the 1.12 bug at all: the next
# shell re-arms conversion when it starts, so only a terminal does.)
# Usage: sh tests/tagging.sh ./whoson
set -eu

w=$1
out=${TMPDIR:-/tmp}/whoson-tagging.$$
trap 'rm -f "$out"' EXIT

fail() {
    echo "tagging: $*" >&2
    exit 1
}

"$w" --version > "$out" || fail "writing a regular file"
grep -q "^whoson " "$out" || fail "regular file output unreadable"
case $(ls -T "$out") in
*IBM-1047*) fail "output file tagged IBM-1047: $(ls -T "$out")" ;;
esac

"$w" | grep -q JOBNAME || fail "pipe output unreadable"

echo "tagging: ok"
