#!/usr/bin/env bash
#
# dump_layout.sh [-k]
#
# Build two small SQLite databases with 4096-byte pages and print the bytes
# that storage.md decodes: the 100-byte file header, a table-leaf page header,
# a cell that fits in its page, and a cell that spills to an overflow page.
#
#   -k   keep the temporary directory and print its path
#   -h   show this help
#
# Requires sqlite3 and xxd.
# Exit status: 0 = ok, 2 = bad usage or missing tool

set -euo pipefail

prog=$(basename "$0")
keep=0

usage() {
    awk 'NR>2 { if (!/^#/) exit; sub(/^# ?/, ""); print }' "$0"
}

die() { printf '%s: %s\n' "$prog" "$1" >&2; exit 2; }

while [[ $# -gt 0 ]]; do
    case "$1" in
        -k|--keep) keep=1; shift ;;
        -h|--help) usage; exit 0 ;;
        *)         die "unknown argument: $1  (use -h for help)" ;;
    esac
done

for tool in sqlite3 xxd; do
    command -v "$tool" >/dev/null || die "missing tool: $tool"
done

dir=$(mktemp -d)
if [[ $keep -eq 0 ]]; then
    trap 'rm -rf "$dir"' EXIT
fi

# Small row: the whole record fits in the table leaf page.
sqlite3 "$dir/small.db" <<'SQL'
PRAGMA page_size=4096;
CREATE TABLE t(a INTEGER, b TEXT);
INSERT INTO t VALUES(1, 'hello');
SQL

# Large row: always 5000 hex characters, so the payload is always 5004 bytes
# and every offset below is the same on each run. Only the text differs.
sqlite3 "$dir/large.db" <<'SQL'
PRAGMA page_size=4096;
CREATE TABLE t(a INTEGER, b TEXT);
INSERT INTO t VALUES(1, hex(randomblob(2500)));
SQL

show() {
    printf '\n== %s\n' "$1"
    shift
    "$@"
}

show "file header, 100 bytes"                  xxd -l 100 "$dir/small.db"
show "page 2 header and cell pointer array"    xxd -s 4096 -l 10 "$dir/small.db"
show "cell of (1, 'hello'), page offset 4086"  xxd -s 8182 -l 10 "$dir/small.db"
show "large row: page count"                   sqlite3 "$dir/large.db" "PRAGMA page_count;"
show "large row: page 2 header"                xxd -s 4096 -l 10 "$dir/large.db"
show "large row: cell head"                    xxd -s 7273 -l 7 "$dir/large.db"
show "large row: last 4 bytes of the cell"     xxd -s 8188 -l 4 "$dir/large.db"
show "page 3: next overflow page"              xxd -s 8192 -l 4 "$dir/large.db"

if [[ $keep -eq 1 ]]; then
    printf '\nkept: %s\n' "$dir"
fi
