#!/usr/bin/env bash
#
# measure_planner.sh [scenario ...]
#
# Show the plan SQLite picks and what it costs, for the cases in
# query_planner.md. With no argument, run all of them. Each scenario prints
# EXPLAIN QUERY PLAN and the shell's .timer output before and after one change.
#
#   index      1000000 rows, lookup on a column without and with an index
#   covering   100000 lookups through an index on (a) vs one on (a, b)
#   orderby    ORDER BY b LIMIT 10 without and with an index on b
#   expr       WHERE json_extract(j, '$.k') = ? without and with an index
#              on that expression
#   analyze    two candidate indexes, before and after ANALYZE
#   autoindex  join of two 5000-row tables with no index, automatic_index
#              on and off
#   selectivity  delete 1% and 10% of 1000000 rows keyed by a random
#              32-byte key, filtering on another column, without and with an
#              index on that column, three runs each
#   mdd        model of MDD's hash cache, 1000000 rows from 10 scans: list
#              the newest 5 scans from hashes and from the scans table, and
#              the plan of the per-file lookup on files
#   -h         show this help
#
# Set SQLITE3 to choose the binary, default sqlite3.
# Exit status: 0 = ok, 2 = bad usage or missing tool

set -euo pipefail
export LC_ALL=C

prog=$(basename "$0")
sqlite="${SQLITE3:-sqlite3}"
all=(index covering orderby expr analyze autoindex selectivity mdd)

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
command -v "$sqlite" >/dev/null || die "missing tool: $sqlite"

dir=$(mktemp -d)
trap 'rm -rf "$dir"' EXIT

million="WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < 1000000)"

# Print the plan, then run the query once with the timer on.
show() {
    local db="$1" label="$2" sql="$3"
    printf -- '-- %s\n' "$label"
    "$sqlite" "$db" "EXPLAIN QUERY PLAN $sql" | sed 1d
    printf '.timer on\n%s\n' "$sql" | "$sqlite" "$db" | grep '^Run Time' | awk '{ print "   time " $4 " s" }'
}

base() {
    local db="$dir/base.db"
    if [[ ! -e $db ]]; then
        "$sqlite" "$db" "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER, b INTEGER, c TEXT, j TEXT);
            $million INSERT INTO t SELECT i, i, i % 1000, 'name' || i,
                json_object('k', i % 100000, 'tag', 'x') FROM n;"
    fi
    cp "$db" "$dir/$1.db"
    echo "$dir/$1.db"
}

run_index() {
    local db; db=$(base index)
    show "$db" "no index on a" "SELECT c FROM t WHERE a = 500000;"
    "$sqlite" "$db" "CREATE INDEX t_a ON t(a);"
    show "$db" "index t_a(a)" "SELECT c FROM t WHERE a = 500000;"
}

run_covering() {
    local db q; db=$(base covering)
    q="WITH RECURSIVE r(i, x) AS (SELECT 1, abs(random()) % 1000000 + 1
         UNION ALL SELECT i + 1, abs(random()) % 1000000 + 1 FROM r WHERE i < 100000)
       SELECT sum(t.b) FROM r JOIN t ON t.a = r.x;"
    "$sqlite" "$db" "CREATE INDEX t_a ON t(a);"
    show "$db" "index t_a(a)" "$q"
    "$sqlite" "$db" "DROP INDEX t_a; CREATE INDEX t_ab ON t(a, b);"
    show "$db" "index t_ab(a, b)" "$q"
}

run_orderby() {
    local db; db=$(base orderby)
    show "$db" "no index on b" "SELECT id FROM t ORDER BY b LIMIT 10;"
    "$sqlite" "$db" "CREATE INDEX t_b ON t(b);"
    show "$db" "index t_b(b)" "SELECT id FROM t ORDER BY b LIMIT 10;"
}

run_expr() {
    local db; db=$(base expr)
    show "$db" "no expression index" "SELECT count(*) FROM t WHERE json_extract(j, '\$.k') = 4242;"
    "$sqlite" "$db" "CREATE INDEX t_jk ON t(json_extract(j, '\$.k'));"
    show "$db" "index on json_extract(j, '\$.k')" "SELECT count(*) FROM t WHERE json_extract(j, '\$.k') = 4242;"
}

run_analyze() {
    local db="$dir/analyze.db"
    "$sqlite" "$db" "CREATE TABLE t(id INTEGER PRIMARY KEY, kind INTEGER, owner INTEGER, pad BLOB);
        CREATE INDEX t_kind ON t(kind); CREATE INDEX t_owner ON t(owner);
        $million INSERT INTO t SELECT i, i % 2, i, randomblob(50) FROM n;"
    local q="SELECT count(*) FROM t WHERE kind = 1 AND owner > 999000;"
    show "$db" "before ANALYZE" "$q"
    "$sqlite" "$db" "ANALYZE;"
    "$sqlite" "$db" "SELECT '   sqlite_stat1: ' || idx || ' = ' || stat FROM sqlite_stat1 ORDER BY idx;"
    show "$db" "after ANALYZE" "$q"
}

run_autoindex() {
    local db="$dir/autoindex.db"
    "$sqlite" "$db" "CREATE TABLE p(x INTEGER); CREATE TABLE q(x INTEGER);
        WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < 5000)
        INSERT INTO p SELECT i FROM n;
        INSERT INTO q SELECT x FROM p;"
    show "$db" "automatic_index on (default)" "SELECT count(*) FROM p JOIN q ON p.x = q.x;"
    printf -- '-- %s\n' "automatic_index off"
    printf 'PRAGMA automatic_index=OFF;\nEXPLAIN QUERY PLAN SELECT count(*) FROM p JOIN q ON p.x = q.x;\n' \
        | "$sqlite" "$db" | sed 1d
    printf 'PRAGMA automatic_index=OFF;\n.timer on\nSELECT count(*) FROM p JOIN q ON p.x = q.x;\n' \
        | "$sqlite" "$db" | grep '^Run Time' | awk '{ print "   time " $4 " s" }'
}

run_selectivity() {
    local db="$dir/selectivity.db" pct cutoff idx t times
    "$sqlite" "$db" "CREATE TABLE t(k BLOB PRIMARY KEY, v INTEGER NOT NULL, ts INTEGER NOT NULL) WITHOUT ROWID;
        $million INSERT INTO t SELECT randomblob(32), i, (i - 1) / 10000 FROM n;"
    "$sqlite" "$db" "EXPLAIN QUERY PLAN DELETE FROM t WHERE ts < 1;" | sed 1d | sed 's/^/   no index:   /'
    cp "$db" "$dir/sel_plan.db"
    "$sqlite" "$dir/sel_plan.db" "CREATE INDEX t_ts ON t(ts); EXPLAIN QUERY PLAN DELETE FROM t WHERE ts < 1;" \
        | sed 1d | sed 's/^/   with index: /'
    for pct in 1 10; do
        cutoff=$pct
        for idx in no yes; do
            times=""
            for _ in 1 2 3; do
                cp "$db" "$dir/sel.db"
                [[ $idx == yes ]] && "$sqlite" "$dir/sel.db" "CREATE INDEX t_ts ON t(ts);"
                t=$(printf '.timer on\nDELETE FROM t WHERE ts < %s;\n' "$cutoff" | "$sqlite" "$dir/sel.db" \
                    | awk '/^Run Time/ { print $4 }')
                times="$times $t"
            done
            printf 'delete %2s%% (%6s rows)  index=%-3s  seconds:%s\n' "$pct" "$((pct * 10000))" "$idx" "$times"
        done
    done
}

run_mdd() {
    local db="$dir/mdd.db"
    "$sqlite" "$db" "CREATE TABLE hashes(hash BLOB PRIMARY KEY, value_id INTEGER NOT NULL,
            timestamp INTEGER NOT NULL) WITHOUT ROWID;
        CREATE TABLE scans(timestamp INTEGER PRIMARY KEY);
        CREATE INDEX hashes_timestamp_idx ON hashes(timestamp);
        $million INSERT INTO hashes SELECT randomblob(32), i, 1760000000 + (i - 1) / 100000 FROM n;
        INSERT INTO scans SELECT DISTINCT timestamp FROM hashes;
        CREATE TABLE files(filename TEXT, json TEXT, uuid TEXT, result TEXT, infected BOOL,
            vulnerable BOOL, dlp BOOL, coo BOOL);
        CREATE UNIQUE INDEX files_index ON files(filename);"
    show "$db" "newest 5 scans from hashes" "SELECT DISTINCT timestamp FROM hashes ORDER BY timestamp DESC LIMIT 5;"
    show "$db" "newest 5 scans from scans" "SELECT timestamp FROM scans ORDER BY timestamp DESC LIMIT 5;"
    printf -- '-- %s\n' "per-file lookup on files"
    "$sqlite" "$db" "EXPLAIN QUERY PLAN SELECT json_extract(json, '\$.file_info.file_size'), result
        FROM files WHERE filename = 'x';" | sed 1d
}

for s in "${scenarios[@]}"; do
    [[ " ${all[*]} " == *" $s "* ]] || die "unknown scenario: $s  (use -h for help)"
done
command -v "$sqlite" >/dev/null || die "missing tool: $sqlite"

dir=$(mktemp -d)
trap 'rm -rf "$dir"' EXIT

million="WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < 1000000)"

# Print the plan, then run the query once with the timer on.
show() {
    local db="$1" label="$2" sql="$3"
    printf -- '-- %s\n' "$label"
    "$sqlite" "$db" "EXPLAIN QUERY PLAN $sql" | sed 1d
    printf '.timer on\n%s\n' "$sql" | "$sqlite" "$db" | grep '^Run Time' | awk '{ print "   time " $4 " s" }'
}

base() {
    local db="$dir/base.db"
    if [[ ! -e $db ]]; then
        "$sqlite" "$db" "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER, b INTEGER, c TEXT, j TEXT);
            $million INSERT INTO t SELECT i, i, i % 1000, 'name' || i,
                json_object('k', i % 100000, 'tag', 'x') FROM n;"
    fi
    cp "$db" "$dir/$1.db"
    echo "$dir/$1.db"
}

run_index() {
    local db; db=$(base index)
    show "$db" "no index on a" "SELECT c FROM t WHERE a = 500000;"
    "$sqlite" "$db" "CREATE INDEX t_a ON t(a);"
    show "$db" "index t_a(a)" "SELECT c FROM t WHERE a = 500000;"
}

run_covering() {
    local db q; db=$(base covering)
    q="WITH RECURSIVE r(i, x) AS (SELECT 1, abs(random()) % 1000000 + 1
         UNION ALL SELECT i + 1, abs(random()) % 1000000 + 1 FROM r WHERE i < 100000)
       SELECT sum(t.b) FROM r JOIN t ON t.a = r.x;"
    "$sqlite" "$db" "CREATE INDEX t_a ON t(a);"
    show "$db" "index t_a(a)" "$q"
    "$sqlite" "$db" "DROP INDEX t_a; CREATE INDEX t_ab ON t(a, b);"
    show "$db" "index t_ab(a, b)" "$q"
}

run_orderby() {
    local db; db=$(base orderby)
    show "$db" "no index on b" "SELECT id FROM t ORDER BY b LIMIT 10;"
    "$sqlite" "$db" "CREATE INDEX t_b ON t(b);"
    show "$db" "index t_b(b)" "SELECT id FROM t ORDER BY b LIMIT 10;"
}

run_expr() {
    local db; db=$(base expr)
    show "$db" "no expression index" "SELECT count(*) FROM t WHERE json_extract(j, '\$.k') = 4242;"
    "$sqlite" "$db" "CREATE INDEX t_jk ON t(json_extract(j, '\$.k'));"
    show "$db" "index on json_extract(j, '\$.k')" "SELECT count(*) FROM t WHERE json_extract(j, '\$.k') = 4242;"
}

run_analyze() {
    local db="$dir/analyze.db"
    "$sqlite" "$db" "CREATE TABLE t(id INTEGER PRIMARY KEY, kind INTEGER, owner INTEGER, pad BLOB);
        CREATE INDEX t_kind ON t(kind); CREATE INDEX t_owner ON t(owner);
        $million INSERT INTO t SELECT i, i % 2, i, randomblob(50) FROM n;"
    local q="SELECT count(*) FROM t WHERE kind = 1 AND owner > 999000;"
    show "$db" "before ANALYZE" "$q"
    "$sqlite" "$db" "ANALYZE;"
    "$sqlite" "$db" "SELECT '   sqlite_stat1: ' || idx || ' = ' || stat FROM sqlite_stat1 ORDER BY idx;"
    show "$db" "after ANALYZE" "$q"
}

run_autoindex() {
    local db="$dir/autoindex.db"
    "$sqlite" "$db" "CREATE TABLE p(x INTEGER); CREATE TABLE q(x INTEGER);
        WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < 5000)
        INSERT INTO p SELECT i FROM n;
        INSERT INTO q SELECT x FROM p;"
    show "$db" "automatic_index on (default)" "SELECT count(*) FROM p JOIN q ON p.x = q.x;"
    printf -- '-- %s\n' "automatic_index off"
    printf 'PRAGMA automatic_index=OFF;\nEXPLAIN QUERY PLAN SELECT count(*) FROM p JOIN q ON p.x = q.x;\n' \
        | "$sqlite" "$db" | sed 1d
    printf 'PRAGMA automatic_index=OFF;\n.timer on\nSELECT count(*) FROM p JOIN q ON p.x = q.x;\n' \
        | "$sqlite" "$db" | grep '^Run Time' | awk '{ print "   time " $4 " s" }'
}

run_retention() {
    local db="$dir/retention.db"
    "$sqlite" "$db" "CREATE TABLE hashes(hash BLOB PRIMARY KEY, value_id INTEGER NOT NULL,
            timestamp INTEGER NOT NULL) WITHOUT ROWID;
        CREATE TABLE scans(timestamp INTEGER PRIMARY KEY);
        $million INSERT INTO hashes SELECT randomblob(32), i, 1760000000 + (i - 1) / 100000 FROM n;
        INSERT INTO scans SELECT DISTINCT timestamp FROM hashes;"
    cp "$db" "$dir/retention_noidx.db"
    "$sqlite" "$db" "CREATE INDEX hashes_timestamp_idx ON hashes(timestamp);"
    show "$dir/retention_noidx.db" "delete oldest scan, no index" "DELETE FROM hashes WHERE timestamp < 1760000001;"
    show "$db" "delete oldest scan, hashes_timestamp_idx" "DELETE FROM hashes WHERE timestamp < 1760000001;"
    show "$db" "newest 5 scans from hashes" "SELECT DISTINCT timestamp FROM hashes ORDER BY timestamp DESC LIMIT 5;"
    show "$db" "newest 5 scans from scans" "SELECT timestamp FROM scans ORDER BY timestamp DESC LIMIT 5;"
}

for s in "${scenarios[@]}"; do
    printf '##### %s\n' "$s"
    "run_$s"
done
