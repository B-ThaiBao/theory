#!/usr/bin/env bash
#
# measure_overflow.sh [-n rows] [-p page_size] [row_bytes ...]
#
# Insert the same rows into a rowid table and into a WITHOUT ROWID table, then
# count pages by type with the dbstat virtual table. Shows how the lower local
# payload cap of index b-trees pushes medium-sized rows into overflow pages.
#
#   -n           rows per table, default 1000
#   -p           page size in bytes, default 4096
#   row_bytes    blob size of each row, default 1600 3000
#   -h           show this help
#
# Requires sqlite3 built with SQLITE_ENABLE_DBSTAT_VTAB. The Debian and Ubuntu
# packages are.
# Exit status: 0 = ok, 2 = bad usage, missing tool or missing dbstat

set -euo pipefail

prog=$(basename "$0")
rows=1000
page=4096
sizes=()

usage() {
    awk 'NR>2 { if (!/^#/) exit; sub(/^# ?/, ""); print }' "$0"
}

die() { printf '%s: %s\n' "$prog" "$1" >&2; exit 2; }

is_uint() { [[ "$1" =~ ^[0-9]+$ ]]; }

while [[ $# -gt 0 ]]; do
    case "$1" in
        -n)        [[ $# -ge 2 ]] || die "missing value for $1"; rows="$2"; shift 2 ;;
        -p)        [[ $# -ge 2 ]] || die "missing value for $1"; page="$2"; shift 2 ;;
        -h|--help) usage; exit 0 ;;
        -*)        die "unknown argument: $1  (use -h for help)" ;;
        *)         sizes+=("$1"); shift ;;
    esac
done

[[ ${#sizes[@]} -gt 0 ]] || sizes=(1600 3000)
is_uint "$rows" && [[ $rows -gt 0 ]] || die "rows must be a positive integer: $rows"
is_uint "$page" && (( page >= 512 && page <= 65536 && (page & (page - 1)) == 0 )) \
    || die "page size must be a power of two from 512 to 65536: $page"
for size in "${sizes[@]}"; do
    is_uint "$size" || die "row_bytes must be a non-negative integer: $size"
done

command -v sqlite3 >/dev/null || die "missing tool: sqlite3"
sqlite3 :memory: "SELECT count(*) FROM dbstat;" >/dev/null 2>&1 \
    || die "this sqlite3 has no dbstat virtual table"

dir=$(mktemp -d)
trap 'rm -rf "$dir"' EXIT

# Pages of table t by type, plus how full its overflow pages are.
stats_sql="SELECT sum(pagetype='leaf'), sum(pagetype='internal'),
                  sum(pagetype='overflow'), sum(pgsize),
                  coalesce(round(100.0 * sum(CASE WHEN pagetype='overflow' THEN pgsize - unused END)
                                       / sum(CASE WHEN pagetype='overflow' THEN pgsize END), 1), '-')
           FROM dbstat WHERE name='t';"

printf '%-9s %-13s %6s %8s %8s %10s %12s\n' \
    row_bytes layout leaf internal overflow bytes overflow_fill
for size in "${sizes[@]}"; do
    for layout in rowid without_rowid; do
        option=""
        [[ $layout == without_rowid ]] && option="WITHOUT ROWID"
        db="$dir/${layout}_${size}.db"
        sqlite3 "$db" "PRAGMA page_size=$page;
            CREATE TABLE t(k INTEGER PRIMARY KEY, v BLOB) $option;
            WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < $rows)
            INSERT INTO t SELECT i, randomblob($size) FROM n;"
        read -r leaf internal overflow bytes fill < <(sqlite3 -separator ' ' "$db" "$stats_sql")
        [[ $fill == - ]] || fill="$fill%"
        printf '%-9s %-13s %6s %8s %8s %10s %12s\n' \
            "$size" "$layout" "$leaf" "$internal" "$overflow" "$bytes" "$fill"
    done
done
