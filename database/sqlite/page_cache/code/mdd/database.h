#pragma once

#include "../../3rdparty/json11/json11.hpp"
#include "SQLiteCpp/SQLiteCpp.h"
#include <atomic>
#include <memory>
#include <mutex>
#include <string>

// Owns the SQLite connection and its lifetime. Kept as a base class because it is
// what gives HashDbLookup a virtual destructor that closes _db.
class DatabaseModel {
protected:
    SQLite::Database *_db;

public:
    DatabaseModel();
    virtual ~DatabaseModel();
};

// Read-only lookup against the workflow hash cache hash_cache/<workflowId>.db3.
// Split schema, written by mdd-drive-backend's HashDatabase:
//   hashes(hash BLOB PRIMARY KEY CHECK(length=32), value_id, timestamp) WITHOUT ROWID
//   hash_values(id INTEGER PRIMARY KEY, codec, original_size, json_blob)
//
// The scan-result JSON lives in hash_values, so the randomly-ordered hash b-tree
// holds only a 32-byte digest plus two integers. `hash` is the raw digest rather
// than 64-char hex, which also removes the hex-case mismatch noted on
// hash_util::sha256HexToBytes.
class HashDbLookup : public DatabaseModel {
private:
    std::string _database_folder;
    std::string _database_name;
    // FD-7411: set once if the file cannot be opened or the statement cannot be
    // prepared -- the schema-mismatch case, i.e. a baseline published by a
    // pre-split build. Without it every worker retried the open and prepare, and
    // logged, once per scanned file. Per instance rather than thread_local so one
    // thread's discovery silences all of them and a later job (a new instance)
    // starts clean; `mutable` because the lookup is const.
    mutable std::atomic_bool _unusable{ false };

public:
    explicit HashDbLookup(const std::string &dbName);
    ~HashDbLookup() override;
    HashDbLookup(const HashDbLookup &) = delete;
    HashDbLookup &operator=(const HashDbLookup &) = delete;

    // Returns the stored scan result for the given sha256, or an empty json object when missing.
    json11::Json LookupFileHash(const std::string &sha256) const;

private:
    // FD-7339: the findings MD Core reported inside this archive on the scan that cached it.
    // A separate table and a separate seek, not extra columns on the result row: the result
    // row is sized to stay inline (see kPageSize in mdd-drive-backend), and folding a
    // findings list into it would push exactly the infected rows back into overflow pages.
    // Only called when the cached result is already a finding, so a clean hit -- the
    // overwhelming majority -- costs nothing.
    json11::Json LookupArchiveFindings(const std::string &key) const;

    // Whether a cached result is worth a findings seek at all.
    static bool ResultCarriesFinding(const json11::Json &result);
};

class DatabaseManager {
public:
    static DatabaseManager &Instance();
    void InitHashDb(const std::string &workflowId);
    void ResetFileMatchedCount();
    json11::Json GetScanResult(const std::string &hash);
    int GetFileMatchedCount() const;
    void ReleaseHashDb();
    void IncrementFileMatchedCount();

private:
    std::shared_ptr<HashDbLookup> _hashDbLookup;
    DatabaseManager();
    DatabaseManager(const DatabaseManager &) = delete;
    const DatabaseManager &operator=(const DatabaseManager &) = delete;
    ~DatabaseManager();
    // FD-7411: atomic rather than int + shared_mutex. IncrementFileMatchedCount runs
    // once per hash hit from FileScanWorker -- i.e. once per file on a diff scan, from
    // every worker thread -- and it took an EXCLUSIVE lock purely to bump a counter.
    // Relaxed ordering is enough: the count is only read by the ~FileScanJob log line
    // and needs no ordering against the lookup itself.
    std::atomic<int> _matchedFilesCount{ 0 };
};
