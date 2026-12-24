#!/usr/bin/env bash
#
# run_vdbe.sh [scenario ...]
#
# Compile code/vdbe_cost.c and run its scenarios. With no argument, run all.
#
#   prepare    microseconds to prepare and finalize three statements
#   insert     20000 rows into MDD's files table: prepare per row vs reuse
#   steps      bytecode instructions executed by one lookup, three ways
#   reprepare  a schema change forces a prepared statement to recompile
#   close      sqlite3_close vs sqlite3_close_v2 with a live statement
#   unreset    a SELECT stepped once and not reset blocks another writer
#   -h         show this help
#
# Set SQLITE_SRC to a directory holding sqlite3.c and sqlite3.h to compile
# against that amalgamation, with the bytecode() table enabled. Otherwise the
# program links with -lsqlite3 and the opcode count may show "-".
# Exit status: 0 = ok, 2 = bad usage or missing tool

set -euo pipefail
export LC_ALL=C

prog=$(basename "$0")
here=$(cd "$(dirname "$0")" && pwd)
all=(prepare insert steps reprepare close unreset)

usage() {
    awk 'NR>2 { if (!/^#/) exit; sub(/^# ?/, ""); print }' "$0"
}

die() { printf '%s: %s\n' "$prog" "$1" >&2; exit 2; }

[[ "${1:-}" == -h || "${1:-}" == --help ]] && { usage; exit 0; }
scenarios=("$@")
[[ ${#scenarios[@]} -gt 0 ]] || scenarios=("${all[@]}")
for s in "${scenarios[@]}"; do
    [[ " ${all[*]} " == *" $s "* ]] || die "unknown scenario: $s  (use -h for help)"
done
command -v cc >/dev/null || die "missing tool: cc"

dir=$(mktemp -d)
trap 'rm -rf "$dir"' EXIT

if [[ -n "${SQLITE_SRC:-}" ]]; then
    cc -O2 -DSQLITE_ENABLE_BYTECODE_VTAB -I "$SQLITE_SRC" -o "$dir/vdbe_cost" \
        "$here/../code/vdbe_cost.c" "$SQLITE_SRC/sqlite3.c" -lpthread -ldl -lm
else
    cc -O2 -o "$dir/vdbe_cost" "$here/../code/vdbe_cost.c" -lsqlite3
fi

for s in "${scenarios[@]}"; do
    printf '##### %s\n' "$s"
    "$dir/vdbe_cost" "$s" "$dir"
done
