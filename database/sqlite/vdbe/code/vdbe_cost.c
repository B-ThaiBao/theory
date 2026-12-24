/*
 * vdbe_cost.c - what preparing and running SQLite bytecode costs.
 *
 * Build:  cc -O2 -o vdbe_cost vdbe_cost.c sqlite3.c -lpthread -ldl -lm
 * Usage:  vdbe_cost <prepare|insert|steps|reprepare|close|unreset> <dir>
 *
 *   prepare    microseconds to prepare and finalize three statements,
 *              median of 5 rounds of 20000
 *   insert     20000 rows into MDD's files table: prepare per row vs reuse,
 *              median of 5 rounds
 *   steps      bytecode instructions executed by one lookup, three ways
 *   reprepare  a schema change forces a prepared statement to recompile
 *   close      sqlite3_close vs sqlite3_close_v2 with a live statement
 *   unreset    a SELECT stepped once and not reset blocks another writer
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "sqlite3.h"

static const char *sql_files =
    "CREATE TABLE files(filename TEXT, json TEXT, uuid TEXT, result TEXT, infected BOOL, "
    "vulnerable BOOL, dlp BOOL, coo BOOL); CREATE UNIQUE INDEX files_index ON files(filename);";
static const char *sql_insert =
    "INSERT INTO files(filename, json, uuid, result, infected, vulnerable, dlp, coo) "
    "VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8)";
static const char *sql_lookup =
    "SELECT json_extract(json, '$.file_info.file_size') as file_size, "
    "json_extract(json, '$.file_info.md5') as md5, json_extract(json, '$.file_info.sha1') as sha1, "
    "json_extract(json, '$.file_info.sha256') as sha256, result, infected, vulnerable, dlp, coo "
    "from files WHERE filename = ?1";

static int cmp_double(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

static double median5(double *v) {
    qsort(v, 5, sizeof *v, cmp_double);
    return v[2];
}

static double us_now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e6 + ts.tv_nsec / 1e3;
}

static sqlite3 *open_fresh(const char *dir, const char *name) {
    char path[4096];
    sqlite3 *db;
    snprintf(path, sizeof path, "%s/%s", dir, name);
    unlink(path);
    if (sqlite3_open(path, &db) != SQLITE_OK) {
        fprintf(stderr, "open: %s\n", sqlite3_errmsg(db));
        exit(1);
    }
    return db;
}

static void must(sqlite3 *db, const char *sql) {
    char *err = NULL;
    if (sqlite3_exec(db, sql, NULL, NULL, &err) != SQLITE_OK) {
        fprintf(stderr, "%s: %s\n", sql, err);
        exit(1);
    }
}

/* A JSON document of about 2000 bytes, shaped like a scan result. */
static void make_json(char *buf, size_t size, int i) {
    int n = snprintf(buf, size, "{\"file_info\":{\"file_size\":%d,\"md5\":\"%032x\",\"sha1\":\"%040x\","
                     "\"sha256\":\"%064x\"},\"pad\":\"", i * 7, i, i, i);
    while ((size_t)n < size - 3) {
        buf[n] = 'a' + (n % 26);
        n++;
    }
    strcpy(buf + n, "\"}");
}

static void bind_row(sqlite3_stmt *st, int i, const char *json) {
    char name[64];
    snprintf(name, sizeof name, "/media/usb/dir%d/file%06d.bin", i % 97, i);
    sqlite3_bind_text(st, 1, name, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, json, -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 3, "6f1c2a7e-4b1d-4c3e-9a55-0d3f6a1b2c4d", -1, SQLITE_STATIC);
    sqlite3_bind_text(st, 4, "No Threat Detected", -1, SQLITE_STATIC);
    for (int c = 5; c <= 8; c++) sqlite3_bind_int(st, c, 0);
}

static void scenario_prepare(const char *dir) {
    sqlite3 *db = open_fresh(dir, "prepare.db");
    must(db, sql_files);
    must(db, "CREATE TABLE t(x);");
    const char *names[] = { "INSERT INTO t VALUES(?1)", "MDD files INSERT", "MDD files lookup" };
    const char *sqls[] = { "INSERT INTO t VALUES(?1)", sql_insert, sql_lookup };
    printf("%-26s %12s %10s\n", "statement", "us_prepare", "opcodes");
    for (int s = 0; s < 3; s++) {
        int n = 20000, ops = 0;
        double rounds[5];
        for (int r = 0; r < 5; r++) {
        double t0 = us_now();
        for (int i = 0; i < n; i++) {
            sqlite3_stmt *st;
            sqlite3_prepare_v2(db, sqls[s], -1, &st, NULL);
            if (i == 0) {
                sqlite3_stmt *ex;
                char sql[1024];
                snprintf(sql, sizeof sql, "SELECT count(*) FROM bytecode(?1)");
                /* The bytecode() table needs SQLITE_ENABLE_BYTECODE_VTAB. */
                ops = -1;
                if (sqlite3_prepare_v2(db, sql, -1, &ex, NULL) == SQLITE_OK) {
                    sqlite3_bind_text(ex, 1, sqls[s], -1, SQLITE_STATIC);
                    if (sqlite3_step(ex) == SQLITE_ROW) ops = sqlite3_column_int(ex, 0);
                }
                sqlite3_finalize(ex);
            }
            sqlite3_finalize(st);
        }
        rounds[r] = (us_now() - t0) / n;
        }
        char opstr[16];
        snprintf(opstr, sizeof opstr, ops < 0 ? "-" : "%d", ops);
        printf("%-26s %12.2f %10s\n", names[s], median5(rounds), opstr);
    }
    sqlite3_close(db);
}

static void scenario_insert(const char *dir) {
    static char json[2000];
    int n = 20000;
    printf("%-22s %12s\n", "variant", "us_per_row");
    for (int v = 0; v < 2; v++) {
        double rounds[5];
        for (int r = 0; r < 5; r++) {
        sqlite3 *db = open_fresh(dir, "insert.db");
        must(db, sql_files);
        sqlite3_stmt *st = NULL;
        if (v == 1) sqlite3_prepare_v2(db, sql_insert, -1, &st, NULL);
        must(db, "BEGIN");
        double t0 = us_now();
        for (int i = 0; i < n; i++) {
            make_json(json, sizeof json, i);
            if (v == 0) sqlite3_prepare_v2(db, sql_insert, -1, &st, NULL);
            bind_row(st, i, json);
            if (sqlite3_step(st) != SQLITE_DONE) { fprintf(stderr, "%s\n", sqlite3_errmsg(db)); exit(1); }
            if (v == 0) sqlite3_finalize(st); else sqlite3_reset(st);
        }
        rounds[r] = (us_now() - t0) / n;
        must(db, "COMMIT");
        if (v == 1) sqlite3_finalize(st);
        sqlite3_close(db);
        }
        printf("%-22s %12.2f\n", v == 0 ? "prepare every row" : "prepare once, reuse", median5(rounds));
    }
}

static long run_steps(sqlite3 *db, const char *sql, int arg) {
    sqlite3_stmt *st;
    sqlite3_prepare_v2(db, sql, -1, &st, NULL);
    sqlite3_bind_int(st, 1, arg);
    while (sqlite3_step(st) == SQLITE_ROW) {}
    long steps = sqlite3_stmt_status(st, SQLITE_STMTSTATUS_VM_STEP, 0);
    sqlite3_finalize(st);
    return steps;
}

static void scenario_steps(const char *dir) {
    sqlite3 *db = open_fresh(dir, "steps.db");
    must(db, "CREATE TABLE t(id INTEGER PRIMARY KEY, a INTEGER, b INTEGER); CREATE INDEX t_a ON t(a);"
             "WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < 100000) "
             "INSERT INTO t SELECT i, i, i FROM n;");
    printf("100000 rows, one matching row per query\n%-36s %14s\n", "query", "opcodes_run");
    printf("%-36s %14ld\n", "WHERE id = 50000  (rowid)", run_steps(db, "SELECT b FROM t WHERE id = ?1", 50000));
    printf("%-36s %14ld\n", "WHERE a = 50000   (indexed)", run_steps(db, "SELECT b FROM t WHERE a = ?1", 50000));
    printf("%-36s %14ld\n", "WHERE b = 50000   (not indexed)", run_steps(db, "SELECT b FROM t WHERE b = ?1", 50000));
    sqlite3_close(db);
}

static void scenario_reprepare(const char *dir) {
    sqlite3 *db = open_fresh(dir, "reprepare.db");
    must(db, "CREATE TABLE t(a INTEGER, b INTEGER); INSERT INTO t VALUES(1, 2);");
    sqlite3_stmt *st, *sv;
    sqlite3_prepare_v2(db, "SELECT b FROM t WHERE a = 1", -1, &st, NULL);
    sqlite3_prepare_v2(db, "PRAGMA schema_version", -1, &sv, NULL);
    for (int round = 0; round < 2; round++) {
        sqlite3_step(sv);
        int cookie = sqlite3_column_int(sv, 0);
        sqlite3_reset(sv);
        sqlite3_step(st);
        sqlite3_reset(st);
        printf("round %d: schema cookie %d, reprepare count %d\n", round + 1, cookie,
               sqlite3_stmt_status(st, SQLITE_STMTSTATUS_REPREPARE, 0));
        if (round == 0) {
            must(db, "CREATE INDEX t_a ON t(a);");
            printf("  CREATE INDEX t_a ON t(a)\n");
        }
    }
    sqlite3_finalize(st);
    sqlite3_finalize(sv);
    sqlite3_close(db);
}

static void scenario_close(const char *dir) {
    for (int v = 0; v < 2; v++) {
        sqlite3 *db = open_fresh(dir, "close.db");
        sqlite3_stmt *st;
        sqlite3_prepare_v2(db, "SELECT 1", -1, &st, NULL);
        int rc = v == 0 ? sqlite3_close(db) : sqlite3_close_v2(db);
        printf("%-15s with a live statement -> %s%s%s\n", v == 0 ? "sqlite3_close" : "sqlite3_close_v2",
               sqlite3_errstr(rc), rc ? ": " : "", rc ? sqlite3_errmsg(db) : "");
        sqlite3_finalize(st);
        if (v == 0) sqlite3_close(db);
    }
}

static void scenario_unreset(const char *dir) {
    sqlite3 *a = open_fresh(dir, "unreset.db"), *b;
    must(a, "CREATE TABLE t(x); INSERT INTO t VALUES(1), (2), (3);");
    char path[4096];
    snprintf(path, sizeof path, "%s/unreset.db", dir);
    sqlite3_open(path, &b);
    sqlite3_busy_timeout(b, 500);
    sqlite3_stmt *st;
    sqlite3_prepare_v2(a, "SELECT x FROM t", -1, &st, NULL);
    sqlite3_step(st);
    printf("A stepped its SELECT once and did not reset it\n");
    for (int round = 0; round < 2; round++) {
        double t0 = us_now();
        int rc = sqlite3_exec(b, "INSERT INTO t VALUES(4)", NULL, NULL, NULL);
        printf("  B INSERT -> %-20s %8.1f ms\n", rc == SQLITE_OK ? "ok" : sqlite3_errstr(rc), (us_now() - t0) / 1e3);
        if (round == 0) {
            sqlite3_reset(st);
            printf("A reset its SELECT\n");
        }
    }
    sqlite3_finalize(st);
    sqlite3_close(a);
    sqlite3_close(b);
}

int main(int argc, char **argv) {
    if (argc != 3) {
        fprintf(stderr, "usage: %s <prepare|insert|steps|reprepare|close|unreset> <dir>\n", argv[0]);
        return 2;
    }
    const char *s = argv[1], *dir = argv[2];
    if (!strcmp(s, "prepare")) scenario_prepare(dir);
    else if (!strcmp(s, "insert")) scenario_insert(dir);
    else if (!strcmp(s, "steps")) scenario_steps(dir);
    else if (!strcmp(s, "reprepare")) scenario_reprepare(dir);
    else if (!strcmp(s, "close")) scenario_close(dir);
    else if (!strcmp(s, "unreset")) scenario_unreset(dir);
    else { fprintf(stderr, "unknown scenario: %s\n", s); return 2; }
    return 0;
}
