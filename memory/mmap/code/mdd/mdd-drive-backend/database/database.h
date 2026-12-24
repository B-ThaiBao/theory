#pragma once

#include "../scan.h"
#include "../settings.h"
#include "IDatabase.h"
#include "SQLiteCpp/SQLiteCpp.h"
#include <memory>
#include <unordered_map>

namespace db_detail {

// Deferred commit: one transaction held open across many insert calls.
//
// The commit, not the statement prepare, is what dominates insert cost on both
// scan databases. Each was committing once per scanned file:
//   * database.db3  -- Database's ctor sets NO pragmas, so it runs the SQLite
//                      defaults journal_mode=DELETE + synchronous=FULL. Every
//                      autocommit INSERT creates, fsyncs and unlinks a rollback
//                      journal.
//   * hash_cache/workflow.db3 -- WAL + synchronous=NORMAL, so one WAL frame
//                      commit per row.
// Measured at ~155 us/insert on the WAL database, against ~5 us for the prepare.
//
// Holding the transaction open turns N commits into N/maxRows. Rows stay fully
// visible to reads on the SAME connection while the batch is open, which is how
// every in-process reader of these two databases works.
//
// WHAT MUST FLUSH FIRST (SQLite has no nested BEGIN, and SQLite::Transaction is
// a bare exec("BEGIN") -- Transaction.cpp:26):
//   * anything opening its own SQLite::Transaction
//   * DDL, DELETE-everything and VACUUM -- routed through DatabaseModel::Exec()
//   * anything read by a DIFFERENT connection or copied as a file, notably
//     mksquashfs packaging database.db3 into the report (session.cpp DoneScan)
//     and AtomicMergeFromFile reopening workflow.db3 after the writer closed
//   * closing or replacing _db, or the open transaction rolls back and the rows
//     are lost
class InsertBatch {
public:
    // maxRows <= 1 keeps the old commit-per-call behaviour.
    void Configure(int maxRows) { _maxRows = maxRows > 1 ? maxRows : 1; }

    bool IsOpen() const { return _tx != nullptr; }

    // Opens the shared transaction if it is not open yet.
    void Begin(SQLite::Database &db) {
        if (!_tx) {
            _tx = std::make_unique<SQLite::Transaction>(db);
            _rows = 0;
        }
    }

    void Account(int rows) { _rows += rows; }

    // True once the batch has reached its row count. THE ROW COUNT IS THE ONLY
    // automatic trigger -- there is no elapsed-time bound, so a batch that never
    // reaches maxRows stays open until something calls Flush() explicitly. That
    // makes the flush list above load-bearing rather than belt-and-braces.
    //
    // A time bound was tried and removed. It fired once per second regardless of
    // pacing, because any real scan feeds fewer than maxRows rows per second, so it
    // -- not the row count -- decided when to commit. Measured cost was the
    // marginal commit (~2.3 ms on database.db3 with journal_mode=DELETE +
    // synchronous=FULL) once per bound, i.e. commit_cost/bound = ~0.23% of scan
    // wall-clock, independent of scan length.
    //
    // What it bought did not justify that: on database.db3 nothing survives a crash
    // to be protected -- Database's ctor DROPs files/clean_files/scans on every
    // activation and a scan that dies before DoneScan produces no report either
    // way. On the hash cache it only meant a crashed scan lost the rows it had not
    // yet committed, and that cache is an optimisation, not a result.
    bool Full() const { return _tx && _rows >= _maxRows; }

    // Commits the open transaction. Throws SQLite::Exception if the COMMIT
    // fails; _tx is released first either way, so the failed transaction rolls
    // back in its own destructor and this object is left closed rather than
    // holding a transaction that can never commit.
    void Flush() {
        if (!_tx) {
            return;
        }
        auto tx = std::move(_tx);
        _rows = 0;
        tx->commit();
    }

    // Drops the transaction WITHOUT committing (rolls back). Only for teardown
    // once committing is known to be impossible, e.g. the connection is gone.
    void Abandon() {
        _tx.reset();
        _rows = 0;
    }

private:
    std::unique_ptr<SQLite::Transaction> _tx;
    int _rows = 0;
    int _maxRows = 1;
};

// SAVEPOINT around one insert call, so a failure backs out only that call's rows
// and leaves the rest of the open batch intact -- the same all-or-nothing
// granularity the old one-transaction-per-call code had. Without this, a single
// UNIQUE violation (files_index on files(filename), clean_files_index on
// clean_files(filepath)) would discard every row batched behind it.
//
// SAVEPOINT / RELEASE / ROLLBACK TO do no I/O, which is why this can wrap every
// call while still amortising the fsync-bearing COMMIT.
class SavePoint {
public:
    explicit SavePoint(SQLite::Database &db) :
            _db(&db) {
        _db->exec("SAVEPOINT mdd_insert");
    }

    ~SavePoint() {
        if (!_db) {
            return; // released normally
        }
        try {
            // Still held => the caller threw between construction and Release().
            _db->exec("ROLLBACK TO mdd_insert");
            _db->exec("RELEASE mdd_insert");
        } catch (const std::exception &) {
            // A destructor must not throw; the enclosing batch is still
            // consistent because ROLLBACK TO either applied or never started.
        }
    }

    SavePoint(const SavePoint &) = delete;
    SavePoint &operator=(const SavePoint &) = delete;

    // Keeps this call's rows in the enclosing batch.
    void Release() {
        SQLite::Database *db = _db;
        _db = nullptr;
        db->exec("RELEASE mdd_insert");
    }

private:
    SQLite::Database *_db;
};

// One prepared statement kept alive across calls instead of rebuilt per call.
//
// The scan pipeline drives the insert helpers once per scanned file --
// ScannedResult.h InsertDatabase::Process feeds InsertFiles a single-entry
// object, session.cpp does the same for InsertCleanFiles, and it calls
// HashDatabase::InsertHash per file -- so a local SQLite::Statement cost one
// sqlite3_prepare_v2 (SQL parse + query plan) for every file scanned. Rebinding
// a held statement writes byte-for-byte the same rows without that work.
//
// Thread safety: a sqlite3_stmt must not be used by two threads at once, so
// Acquire() and the exec() that follows it have to run under the owning
// object's _lockDatabaseTransaction -- the same lock the local-Statement
// versions already took.
//
// Lifetime: the vendored SQLiteCpp closes with sqlite3_close(), not
// sqlite3_close_v2(), so a statement outliving its connection makes the close
// return SQLITE_BUSY and leaks the handle. Every site that deletes or replaces
// _db must call DatabaseModel::ReleaseCachedStatements() first.
class CachedStatement {
public:
    // Scoped access to the cached statement, reset on the way out.
    //
    // The reset matters for timing, not just tidiness: the local-Statement
    // version finalized on scope exit, which dropped the bound JSON blob and
    // released the statement's locks right there. Resetting here reproduces that
    // exactly -- including when exec() throws -- so a reused statement never
    // holds anything between calls. That is what keeps HashDatabase's WAL
    // readers (mdproxy HashDbLookup) seeing the same behaviour as before.
    class Scope {
    public:
        explicit Scope(SQLite::Statement &stmt) :
                _stmt(stmt) {}

        ~Scope() {
            // tryReset() is the noexcept form -- sqlite3_reset re-reports the
            // error of a failed step, which exec() has already thrown for, and a
            // destructor must not throw.
            _stmt.tryReset();
        }

        Scope(const Scope &) = delete;
        Scope &operator=(const Scope &) = delete;

        SQLite::Statement &operator*() const { return _stmt; }
        SQLite::Statement *operator->() const { return &_stmt; }

    private:
        SQLite::Statement &_stmt;
    };

    explicit CachedStatement(const char *sql) :
            _sql(sql),
            _preparedOn(nullptr) {}

    // The SQL text, for the error messages that used to log the local `q`.
    const char *Sql() const { return _sql; }

    // Returns the statement ready to bind. Prepares it on first use, and again
    // whenever the connection was replaced -- ReportModel::SelectReport reopens
    // _db on every report switch, and ReportModel inherits these members, so
    // without this check a stale sqlite3_stmt could be stepped against a freed
    // handle.
    Scope Acquire(SQLite::Database &db) {
        if (_stmt && _preparedOn != &db) {
            Release();
        }

        if (!_stmt) {
            _stmt = std::make_unique<SQLite::Statement>(db, _sql);
            _preparedOn = &db;
        } else {
            // Scope's destructor already reset this, but that reset is
            // best-effort (noexcept); repeating it costs one no-op sqlite3_reset
            // and makes each path safe on its own.
            _stmt->tryReset();
        }

        return Scope(*_stmt);
    }

    // Finalizes the sqlite3_stmt. Safe to call when nothing is prepared.
    void Release() {
        _stmt.reset();
        _preparedOn = nullptr;
    }

private:
    const char *_sql;
    const SQLite::Database *_preparedOn; // compared only, never dereferenced
    std::unique_ptr<SQLite::Statement> _stmt;
};

} // namespace db_detail

class DatabaseModel : public IDatabase {
protected:
    mutable std::mutex _lockDatabaseTransaction;
    SQLite::Database *_db;

    // Statements on the per-file insert path, prepared once and reused. All four
    // are guarded by _lockDatabaseTransaction: InsertFiles/InsertCleanFiles take
    // it themselves, while InsertDlp/InsertVuln rely on SplitFileToDlp /
    // SplitFileToVuln already holding it (the mutex is not recursive, so those
    // two must not lock it again).
    db_detail::CachedStatement _stmtInsertFiles{ "INSERT INTO files(filename, json, uuid, result, infected, vulnerable, dlp, coo) VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8)" };
    db_detail::CachedStatement _stmtInsertCleanFiles{ "INSERT INTO clean_files(filepath,json) VALUES(?1, ?2)" };
    // FD-7339: not INSERT OR REPLACE -- archive_children has no unique key. Two archives may
    // hold the same inner path, and both rows are wanted, each under its own root.
    db_detail::CachedStatement _stmtInsertArchiveChildren{ "INSERT INTO archive_children(uuid, root_filepath, root_sha256, filepath, json, infected, vulnerable, dlp, coo) VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9)" };
    db_detail::CachedStatement _stmtInsertDlp{ "INSERT INTO dlp(scan_uuid, dlp_uuid, dlp_type_key, certainty_score, json) VALUES(?1, ?2, ?3, ?4, ?5)" };
    db_detail::CachedStatement _stmtInsertVuln{ "INSERT INTO vulnerabilities(uuid, cve, severity, severity_index, json) VALUES(?1, ?2, ?3, ?4, ?5)" };

    // Finalizes every cached statement. MUST run before `delete _db` at each
    // site that closes or swaps the connection -- see CachedStatement's note on
    // sqlite3_close() vs sqlite3_close_v2().
    void ReleaseCachedStatements();

    // The shared deferred-commit transaction. Mutable because Exec() is const
    // and has to flush before DDL / DELETE / VACUUM, same reason
    // _lockDatabaseTransaction is mutable.
    mutable db_detail::InsertBatch _insertBatch;

    // Commits the open batch. Caller MUST already hold _lockDatabaseTransaction.
    void FlushInsertsLocked() const;

public:
    SQLite::Database *GetRawDb() const { return _db; }

    // Number of rows to accumulate before committing. maxRows <= 1 restores
    // commit-per-call. Off by default; the two scan databases opt in from their
    // constructors. There is deliberately no time bound -- see InsertBatch::Full.
    void SetInsertBatching(int maxRows);

    // Commits whatever the batch has accumulated. Call before reading these rows
    // from another connection, before copying the database file, and before
    // anything that cannot run inside a transaction. Safe to call when nothing
    // is batched.
    void FlushInserts() const;

    enum class FileSection {
        GROUPED = -1,
        EVERYTHING = 0,
        ALLOWED,
        BLOCKED,
        INFECTED,
        VULNERABLE,
        DLP,
        SKIPPED,
        COO,
        CLEAN,
        INTEGRITY,
        BOOTSECTOR,
        // FD-7339: files extracted from archives. Appended last on purpose -- the values above
        // are relied on elsewhere and must not shift. Not a selectable file list: FileSelector
        // has no predicate for it, because these rows do not live in `files`.
        ARCHIVE_CHILDREN,
        // FD-2454: files moved into in-place quarantine. A report section only (json.gz / txt):
        // their `files` rows keep the infected verdict they were scanned with.
        QUARANTINED
    };

    DatabaseModel();
    virtual ~DatabaseModel();

    static json11::Json reduced_scan_detail(const json11::Json &scan_details, const json11::Json::array &active_engines);

    // Scan result
    json11::Json FullScanResults(std::string uuid, bool include_allowed = true) const override;
    json11::Json BriefScanResults(std::string uuid, bool include_allowed = true) const override;

    // Files
    bool DoesFileExist(std::string uuid, std::string filename) const override;
    bool FileResultCheck(std::string uuid, std::string filename, json11::Json::array options) const override;
    json11::Json GetFileResult(std::string uuid, std::string filename) const override;
    json11::Json GetAllFilesByPrefixPathAndOptions(std::string uuid, std::string prefix_path, json11::Json::array options) const override;
    int CountAllFilesByPrefixPathAndOptions(std::string uuid, std::string prefix_path, json11::Json::array options) const;
    bool IsBlockedFile(std::string uuid, std::string filename) const override;
    bool IsCleanFile(std::string uuid, std::string filepath) const override;
    ReportFileTotals FileTotals(std::string uuid) const override;
    int TotalCleanFile(std::string uuid, std::string prefix_path, std::string hash = "") const override;
    void InsertFiles(std::string uuid, const json11::Json &items) override;
    void InsertCleanFiles(std::string uuid, const json11::Json &items) override;
    void InsertArchiveChildren(std::string uuid, const json11::Json &items) override;
    json11::Json GetArchiveChildren(std::string uuid, const std::string &root_filepath, int section) const override;
    // FD-7339: findings grouped by their archive's sha256, projected for the hash-db cache.
    json11::Json ArchiveFindingsForCache(std::string uuid) const;
    // FD-7496: archives that hold a finding of this kind but were not marked with it
    // themselves. MD Core propagates an infected or DLP verdict from an extracted file up to
    // the archive, but not a vulnerability one, so MDD has to do it -- see
    // ScanSession::PropagateArchiveChildVerdicts. Returns { filename : stored result }.
    json11::Json ArchivesMissingChildVerdict(std::string uuid, int section) const;
    void MarkFileWithChildVerdict(std::string uuid, const std::string &filename, int section);
    // FD-2454: put the in-place quarantine outcome under "quarantine" in the file's stored
    // result, so the report written afterwards carries it. False when no row matched.
    bool SetFileQuarantine(std::string uuid, const std::string &filename, const json11::Json &quarantine);
    json11::Json GetFileOverallResult(std::string uuid, std::string filename) const override;
    json11::Json GetFileInfo(std::string uuid, std::string filename) const override;
    json11::Json GetCleanFileInfo(std::string filename) const override;
    json11::Json GetBootSectorInfo(std::string block_device) const override;
    int BootSectorInfectedTotal() const override;
    json11::Json GetCleanFileHash(std::string filepath) const;
    json11::Json GetNOTCleanFileHash(std::string filepath) const;
    json11::Json GetAllBlockedFiles(std::string uuid) const override;
    json11::Json GetAllInfectedFiles(std::string uuid) const override;
    int GetAllNOTCleanFiles(FileSection fs = FileSection::EVERYTHING, std::string prefix_path = "", std::string hash = "") const;
    double GetSize(double &total_number, FileSection fs = FileSection::EVERYTHING, std::string prefix_path = "", std::string hash = "") const;
    // new ui
    json11::Json GetAllBlockedFilesDetail(std::string uuid, FileSection fs = FileSection::EVERYTHING, int limit = 0, int offset = -1) const;
    json11::Json GetAllCleanFilesDetail(std::string uuid, int limit = 0, int offset = -1, std::string prefix = "") const override;
    json11::Json GetSizeCleanFiles(std::string uuid) const override;
    double GetSizeAndNumberOfCleanFiles(double &total_clean_files, std::string prefix_path = "", std::string hash = "") const;
    json11::Json GetAllCleanFilePaths(std::string uuid) const;
    // Dlp
    bool DoesDlpExist(std::string dlp_uuid) const override;
    void InsertDlp(std::string scan_uuid, std::string dlp_uuid, std::string dlp_type_key, double certainty_score, const json11::Json &single_dlp_entry) override;
    json11::Json::object GetDlpByUuid(std::string dlp_uuid) const override;

    // Vuln
    bool DoesVulnExist(std::string cve) const override;
    void InsertVuln(std::string uuid, std::string cve, const json11::Json &single_vuln_entry) override;
    json11::Json GetVuln(std::string cve) const override;

    // Workflows
    bool DoesWorkflowExist(std::string uuid) const override;
    void InsertWorkflow(std::string uuid, const json11::Json &options) override;
    void UpdateWorkflow(std::string uuid, const json11::Json &options) override;
    json11::Json GetWorkflow(std::string uuid) const override;

    // Settings
    void InsertScanSettings(std::string uuid, const json11::Json &configurations) override;
    json11::Json GetScanSettings(std::string uuid) const override;
    /* FD-2945 */
    json11::Json ArchiveSettings(std::string uuid) const;
    json11::Json GetScanResultsSettings(std::string uuid) const;
    json11::Json::object SkippedSummary(std::string uuid) const;

    // Scan
    json11::Json::object GetAllScans() const override;
    json11::Json::object GetScanById(string uuid) const override;
    json11::Json GetEngineStatus() const;
    void ClearScanById(string uuid) override;

    // Integrity
    void AddIntegrityDataFile(const std::string &filename, const std::string &hash) const override;
    std::string GetIntegrityDataFilesHash(const std::string &filename) const override;
    std::unordered_map<std::string, std::string> GetAllIntegrityDataFilesHash() const override;

    // Bootsector
    void InsertBootsectorResult(const std::string &block_device, const json11::Json &result) override;
    json11::Json GetBootsectorResults() const override;
    json11::Json ShortenBootsectorResults(std::string uuid) const override;
    // FD-6065: the skipped subset of the above -- as report list rows, and as raw results.
    json11::Json::array SkippedBootSectorRows(std::string uuid) const;
    json11::Json::object SkippedBootSectorResults() const;
    // FD-7525: boot sector / firmware results counted by verdict, as CountingResult does.
    ArtifactTotals NonFileArtifactTotals() const;
    double clean_bootsector_total() const;

    // Firmware
    void InsertFirmwareResult(const std::string &firmware_dumpfile, const json11::Json &result) override;
    json11::Json GetFirmwareResults() const override;

public:
    std::vector<pair<string, int>> GetAllVulnCve() const;
    json11::Json::object FileResults(std::string uuid, FileSection fs, int resultLimit = 0) const;
    void SplitFileToVuln(std::string uuid, json11::Json::array vulnerabilities);
    void SplitFileToDlp(std::string scan_uuid, const json11::Json &obj_root);
    // `diff_scan_info` is the FD-7220-style summary blob described in
    // ScanSession::DiffScanInfo(): an empty Json when the scan was not a diff
    // scan, otherwise the hash-DB lookup counters + baseline timestamps. It is
    // stored as a JSON TEXT column (same convention as device_info/disks).
    bool InsertScans(int start_time, int stop_time, const json11::Json &paths, const scan::ScanCounts &scanCounts, const json11::Json &device_info, string uuid, bool canceled, const std::string &cancel_reason, const json11::Json &engine_status, const std::string &scan_mode, const json11::Json &disks, const json11::Json &path_information, const json11::Json &diff_scan_info = json11::Json()) const;
    bool DumpScansToJson();
    bool UpdateScans(const json11::Json &engine_status);
    bool UpdateScansBaseLineStopTime(const double &baseline_stop_time);
    void InsertErrorReadingFiles(const std::string &uuid, const std::vector<std::string> &file_paths);
    void ClearScans() const;
    void ClearFiles() const;
    void ClearCleanFiles() const;
    void Vacuum() const;
    void ClearVulns() const;
    void ClearDlp() const;
    void ClearSettings() const;
    void ClearWorkflow() const;
    void ClearIntegrity() const;
    void ClearBootsector() const;
    void ClearFirmware() const;
    void Clear() const;

protected:
    std::string FileSelector(FileSection fs, int resultLimit = 0, int position = -1) const;

private:
    virtual bool ShouldIncludeVuln(std::string vulnSeverity) const;
    json11::Json MakeJson(std::string input) const;

protected:
    void Exec(string query, bool logInfo = true) const;
};

class Database : public DatabaseModel {
private:
    // MdSettingsProxy *_mdSettings;
    std::string _database_folder;
    std::string _database_name;

public:
    static Database *Instance();

    // json11::Json::object Settings();
    // void SetSettings(json11::Json::object settings);
    std::string GetReportPath();
    std::string GetDatabaseFullPath() const;

private:
    Database();
    Database(const Database &) = delete;
    const Database &operator=(const Database &) = delete;

    // Executes a string/script where each statement is delimitated by a new line. Someday maybe we parse for semicolons
    // lines starting with -- are comments
    void ExecNewLineScript(string script);

    static void backup();
    static void restore();
};

class HashDatabase : public DatabaseModel {
private:
    std::string _database_folder;
    std::string _database_name;
    // Single epoch captured at construction. All inserts performed via this
    // instance share this timestamp so KeepMostRecentScans can group rows by
    // "scan run" (one HashDatabase instance == one scan).
    int64_t _scan_timestamp;

    // Opens the database file, applies the pragmas and the schema, and records
    // this scan in `scans`. Throws if the file on disk cannot be used.
    void OpenAndInitialize(const std::string &reset_schema_script);

    // Closes the connection (if any) and unlinks the database file together
    // with its sqlite siblings (-wal / -shm / -journal).
    void DiscardDatabaseFile();

    // Both halves of the split insert, prepared once. InsertHash runs per scanned
    // file, so a local Statement re-parsed these for every file. Guarded by
    // _lockDatabaseTransaction, which InsertHash already held.
    //
    // Order matters: append the value first, then point the hash at the rowid it
    // landed on (sqlite3_last_insert_rowid).
    db_detail::CachedStatement _stmtInsertValue{ "INSERT INTO hash_values (codec, original_size, json_blob) VALUES (?, ?, ?)" };
    db_detail::CachedStatement _stmtInsertHash{ "INSERT OR REPLACE INTO hashes (hash, value_id, timestamp) VALUES (?, ?, ?)" };
    // FD-7339: findings inside an archive, keyed by the ARCHIVE's digest. A table of its own
    // rather than more bytes on the archive's hash_values row: kPageSize was picked so a ~3 KB
    // infected result stays inline under the ~4061 B rowid-table cap, and appending a findings
    // list would push exactly those rows into overflow pages -- the thing the split schema
    // exists to avoid. Written once at the end of a scan, over findings only, so the per-file
    // insert path this statement sits next to is untouched.
    db_detail::CachedStatement _stmtInsertArchiveFindings{ "INSERT OR REPLACE INTO archive_findings (hash, json_blob, timestamp) VALUES (?, ?, ?)" };

public:
    // Page size for the hash cache. NOT SQLite's default 4096.
    //
    // 4096 was catastrophic for the OLD single-table schema: `hashes` is WITHOUT
    // ROWID, i.e. an index b-tree whose per-leaf payload cap is about a quarter of
    // the page (~1000 B at 4096), so every ~1.6 KB scan_result spilled into its own
    // dedicated overflow page -- measured one overflow page per row, 4x file bloat
    // and an extra page fetch on every lookup hit.
    //
    // The split schema below already fixes that by moving the payload into a rowid
    // table (cap ~4061 B). 16384 is kept anyway because it also covers the larger
    // infected-file rows: 8192 caps at ~2029 B, which a ~3 KB result still exceeds.
    // Measured no size penalty for the bigger page at these row widths.
    //
    // PRAGMA page_size fails SILENTLY if mis-ordered: it is ignored once the file
    // has content and ignored entirely in WAL mode, so it must be set before the
    // journal mode and before the first table.
    static constexpr int kPageSize = 16384;

    // hash_values.codec. 0 = stored, i.e. json_blob is the JSON text verbatim.
    // Reserved: 1 = zstd with the trained dictionary in `compression_dictionary`.
    // The column and that table exist now so adding the codec later is a value
    // change rather than a schema migration.
    static constexpr int kCodecStored = 0;

    HashDatabase(const std::string &workflow_id);

    // Releases _stmtInsertHash before ~DatabaseModel closes _db. Member
    // destruction would already run in that order, but the consequence of
    // getting it wrong is a silently leaked connection, so it is spelled out.
    ~HashDatabase() override;

    std::string GetDatabaseFullPath() const;

    // Insert (or replace) a scan result keyed by sha256. Stores current epoch timestamp.
    void InsertHash(const std::string &sha256, const json11::Json::object &scan_result);
    // FD-7339: caches one archive's findings so a later diff scan, which answers the archive
    // from `hashes` without ever sending it to Core, can still report what is inside it.
    void InsertArchiveFindings(const std::string &sha256, const json11::Json &findings);

    // Returns true if a row exists for the given sha256.
    bool DoesHashExist(const std::string &sha256) const;

    // Returns the stored scan result for the sha256, or an empty object if none.
    json11::Json::object GetScanResultByHash(const std::string &sha256) const;

    // Removes all entries whose timestamp is older than the given number of days (default 30).
    void RemoveEntriesOlderThanDays(int days = 30) const;

    // Keeps only the rows belonging to the N most recent scans (a "scan" is
    // identified by its insert timestamp -- ImportFromScanDatabase stamps every
    // row of one import with the same epoch second). Rows whose timestamp is
    // not among the N largest distinct timestamps are deleted.
    // No-op when scans_to_keep <= 0.
    void KeepMostRecentScans(int scans_to_keep) const;

    // Reads sha256/json pairs from the `files` and `clean_files` tables of the given scan
    // database connection and inserts them into this hash database.
    void ImportFromScanDatabase(SQLite::Database &src);

    // Merges all rows from another hash database file (same schema) into this one.
    // On sha256 conflict the row with the newer timestamp wins.
    void MergeFromHashDatabaseFile(const std::string &other_db_path);

    // Atomic publish: copy hash_cache/<workflowId>.db3 to <dest>.tmp, merge
    // rows from src_path into the tmp, then rename tmp over the destination.
    // The tmp is opened in journal_mode=DELETE so the published file has no
    // -wal / -shm siblings — readers (mdproxy HashDbLookup) can use plain
    // OPEN_READONLY without hitting SQLITE_READONLY on -shm creation.
    //
    // Cross-process notes:
    //   * On POSIX, rename(2) is atomic within the same filesystem; existing
    //     readers keep their open inode and see the old snapshot until they
    //     reopen.
    //   * On Windows, rename-over-open-file fails. Callers must invalidate any
    //     reader that holds the destination open (e.g. mdproxy's HashDbLookup
    //     thread_local cache) before invoking this.
    //
    // Returns true on success (rename committed).
    static bool AtomicMergeFromFile(const std::string &workflowId,
            const std::string &src_path);

    // Read-only snapshot of the lookup DB (hash_cache/<workflowId>.db3) that
    // mdproxy's HashDbLookup will consult during this scan. Call BEFORE the
    // scan starts -- afterwards the current scan's own rows are merged in and
    // the "baseline" timestamps would include this scan itself.
    //
    // Returns {} when the DB does not exist yet (first scan of a workflow) or
    // cannot be read. Otherwise:
    //   baseline_entries  INT  rows in `hashes` available to match against
    //   baseline_scans    INT  distinct past scan runs those rows came from
    //   baseline_oldest   INT  epoch seconds of the oldest such run
    //   baseline_newest   INT  epoch seconds of the newest such run
    //
    // Opened OPEN_READONLY, so this never disturbs the writer connection.
    static json11::Json::object ReadBaselineInfo(const std::string &workflowId);

    void ClearHashes() const;

private:
    HashDatabase(const HashDatabase &) = delete;
    const HashDatabase &operator=(const HashDatabase &) = delete;

    // Executes a string/script where each statement is delimitated by a new line.
    // Lines starting with -- are comments.
    void ExecNewLineScript(std::string script);

    // Deletes hash_values rows no `hashes` row points at any more. Caller must hold
    // _lockDatabaseTransaction.
    void SweepOrphanedValuesLocked() const;

    // Drops a pre-split `hashes` table (the one carrying a scan_result column) so
    // the current schema can be created clean.
    //
    // Deliberately discards rather than migrates. This is a cache: rebuilding costs
    // one slower scan, whereas converting a legacy file -- the reported ones reach
    // ~12 GB for 4M hashes -- would mean reading and rewriting every row on USB
    // flash at exactly the moment the user is waiting for a scan to start.
    void DiscardLegacySchema() const;

    // Force the database file and its containing directory to disk.
    //
    // Required because this connection runs journal_mode=MEMORY + synchronous=OFF,
    // so SQLite never fsyncs on its own. Called once from the destructor, after the
    // connection is closed, so the published file is durable even though every
    // commit during the scan was not.
    void FsyncDatabase() const;
};

class SimplifiedDatabaseModel {
protected:
    mutable std::mutex _lockDatabaseTransaction;
    SQLite::Database *_db;

public:
    SimplifiedDatabaseModel();
    virtual ~SimplifiedDatabaseModel();
    virtual void Clear() const = 0;

private:
    json11::Json MakeJson(std::string input) const;

protected:
    void Exec(std::string query, bool logInfo = true) const;
};

class AuthenDatabase : public SimplifiedDatabaseModel {
private:
    std::string _database_folder;
    std::string _database_name;

public:
    static AuthenDatabase &Instance();
    // Authentication
    void InsertSerial(const std::string &serial, const std::string &vendor);
    bool db_authen_check(const std::string &serial);
    void Clear() const override;

private:
    AuthenDatabase();
    AuthenDatabase(const AuthenDatabase &) = delete;
    const AuthenDatabase &operator=(const AuthenDatabase &) = delete;

    // Executes a string/script where each statement is delimitated by a new line. Someday maybe we parse for semicolons
    // lines starting with -- are comments
    void ExecNewLineScript(std::string script);
    void ClearAuthenInfo() const;
};
class PostActionDatabase : public SimplifiedDatabaseModel {
private:
    std::string _database_folder;
    std::string _database_name;
    std::string _uuid;
    std::string _rpt_name;

public:
    enum State {
        VERIFIED,
        FAILED
    };
    static inline std::unordered_map<State, std::string> states{ { State::VERIFIED, "verified" }, { State::FAILED, "failed" } };

public:
    static PostActionDatabase &Instance();
    std::string GetReportPath(const std::string &actionid) const;
    std::string GetDatabaseFullPath() const;
    json11::Json GetAllFiles(const std::string &actionid) const;
    std::string GetUuid() const;
    void SetUuid(const std::string &uuid);
    std::string GetRptName() const;
    std::string MakeFullPath(const std::string &rpt_name) const;
    void SetRptName(const std::string &rpt_name);
    void Clear() const override;
    int GetTotalFilesByState(const std::string &post_action_id, const json11::Json::array &states, const std::string &prefix_path = "") const;
    void UpdateStoptime(const std::string &post_action_id, const int &stop_time);
    void UpdateZipName(const std::string &post_action_id, const std::string &zipname, const std::string &file_id, const string &zip_size, const std::string &hashedPwd, const int &total);
    void UpdateFileCount(const std::string &post_action_id, Database::FileSection type);
    void UpdateDeletedState(const std::string &post_action_id, const std::string &src_path, int deleted);
    void UpdateRestoredState(const std::string &post_action_id, int restored);
    json11::Json::array GetAllPostActions() const;
    json11::Json GetAllDeletedFiles(const std::string &post_action_id) const;
    json11::Json GetDeletedFilesForReport(const std::string &report_uuid) const; //FD-5460
    int GetDeletedFilesTotal(const std::string &post_action_id) const;
    json11::Json GetSpecificZipInfoByFileID(const std::string &file_id) const;
    static void backup();
    static void restore();

public:
    void InsertFilesWithState(const std::string &post_action_id, const json11::Json &export_files);
    json11::Json GetAllFilesByState(const std::string &post_action_id, const json11::Json::array &states, const std::string &prefix_path = "") const;
    void InsertSummaryInfo(const std::string &post_action_id, const int &start_time, const int &stop_time, const string &report_uuid, const string &host_name);
    json11::Json GetSummaryInfoBySession(const std::string &post_action_id) const;
    void DeletePostActionId(const std::string &actionID) const;
    std::unordered_map<std::string, json11::Json::array> uuid_belong_action() const;

private:
    PostActionDatabase();
    PostActionDatabase(const PostActionDatabase &) = delete;
    const PostActionDatabase &operator=(const PostActionDatabase &) = delete;

    // Executes a string/script where each statement is delimitated by a new line. Someday maybe we parse for semicolons
    // lines starting with -- are comments
    void ExecNewLineScript(std::string script);
    void ClearExport() const;
    void ClearSummary() const;
    json11::Json GetAllPostActionIds() const;
    json11::Json GetAllUUID(const std::string &post_action_id) const;
};

class DeleteRestoreDatabase : public SimplifiedDatabaseModel {
private:
    std::string _database_folder;
    std::string _database_name;
    std::string _post_action_id;
    std::string _rpt_name;
    std::string _boot_session_id;
    std::string _uuid;

public:
    enum State {
        VERIFIED,
        FAILED
    };
    static inline std::unordered_map<State, std::string> states{ { State::VERIFIED, "verified" }, { State::FAILED, "failed" } };

public:
    static DeleteRestoreDatabase &Instance();
    std::string GetReportPath(const std::string &actionid) const;
    std::string GetDatabaseFullPath() const;
    json11::Json GetAllFiles(const std::string &actionid) const;
    std::string GetPostActionId() const;
    void SetPostActionId(const std::string &post_action_id);
    std::string GetBootSessionId() const;
    void SetBootSessionId(const std::string &boot_session_id);
    std::string GetRptName() const;
    void SetRptName(const std::string &rpt_name);
    void Clear() const override;
    int GetTotalFilesByState(const std::string &post_action_id, const json11::Json::array &states, const std::string &prefix_path = "") const;
    void UpdateStoptime(const std::string &post_action_id, const int &stop_time);
    void UpdateStoptimeByBootSession(const std::string &boot_session_id, const int &stop_time);
    void UpdateZipName(const std::string &post_action_id, const std::string &zipname);
    void UpdateDeletedState(const std::string &post_action_id, const std::string &src_path, int deleted);

public:
    void InsertFilesWithState(const std::string &post_action_id, const json11::Json &export_files);
    json11::Json GetAllFilesByState(const std::string &post_action_id, const json11::Json::array &states, const std::string &prefix_path = "") const;
    void InsertSummaryInfo(const std::string &post_action_id, const int &start_time, const int &stop_time);
    json11::Json GetSummaryInfoBySession(const std::string &post_action_id) const;

    void InsertBootSummary(const std::string &boot_session_id, const int &start_time, const int &stop_time, const std::string &machine_id);
    void InsertScanReportName(const std::string &boot_session_id, const std::string &scan_report_name);

private:
    DeleteRestoreDatabase();
    DeleteRestoreDatabase(const DeleteRestoreDatabase &) = delete;
    const DeleteRestoreDatabase &operator=(const DeleteRestoreDatabase &) = delete;

    // Executes a string/script where each statement is delimitated by a new line. Someday maybe we parse for semicolons
    // lines starting with -- are comments
    void ExecNewLineScript(std::string script);
    void ClearExport() const;
    void ClearSummary() const;
    void ClearBootSummary() const;
    void ClearScanReport() const;

    static void backup();
    static void restore();
};
