#include "database.h"
#include "../../utils/Logging.h"
#include "../../utils/Sha256Key.h" // hashes.hash is a 32-byte BLOB, not hex TEXT

DatabaseModel::DatabaseModel() :
        _db(nullptr) {}

DatabaseModel::~DatabaseModel() {
    logWrite(LogLevel::info, 0, "DatabaseModel::~DatabaseModel called", {});
    if (_db) {
        delete _db;
        _db = nullptr;
    }
}

HashDbLookup::HashDbLookup(const std::string &dbName) :
        _database_folder("hash_cache/"), // Assuming the folder is not needed anymore
        _database_name(dbName) {
    try {
        // Validate the file exists / schema is reachable. The connection itself
        // is not used on the hot lookup path (each thread opens its own).
        _db = new SQLite::Database(_database_folder + _database_name, SQLite::OPEN_READONLY);
    } catch (const std::exception &e) {
        logWrite(LogLevel::error, 0, "HashDbLookup: could not open workflow.db3", e.what());
        throw;
    }
}

HashDbLookup::~HashDbLookup() {
    logWrite(LogLevel::info, 0, "HashDbLookup::~HashDbLookup", _database_folder + _database_name);
}

json11::Json HashDbLookup::LookupFileHash(const std::string &sha256) const {
    if (sha256.empty()) {
        return json11::Json(json11::Json::object{});
    }

    // Nothing here can start working again on its own: the file is opened READONLY
    // and the writer publishes to it only at DoneScan, so once the open or the
    // prepare has failed it will keep failing for the rest of this scan.
    if (_unusable.load(std::memory_order_relaxed)) {
        return json11::Json(json11::Json::object{});
    }

    // Two-hop, both index seeks: hash -> value_id on the WITHOUT ROWID primary key,
    // then value_id -> row on hash_values' INTEGER PRIMARY KEY (which IS its rowid).
    // The big JSON lives in hash_values so the hash b-tree stays small; see
    // HashDatabase's schema in mdd-drive-backend.
    static constexpr const char *kSql =
            "SELECT v.codec, v.json_blob FROM hashes h "
            "JOIN hash_values v ON v.id = h.value_id WHERE h.hash = ? LIMIT 1";
    // Must match HashDatabase::kCodecStored. 1 is reserved for zstd + dictionary.
    static constexpr int kCodecStored = 0;

    // Per-thread connection + prepared statement: no locks, no SQL re-parsing.
    // Re-init when the owning HashDbLookup instance changes (rare).
    thread_local std::unique_ptr<SQLite::Database> tlDb;
    thread_local std::unique_ptr<SQLite::Statement> tlStmt;
    thread_local const HashDbLookup *tlOwner = nullptr;

    if (tlOwner != this) {
        // IMPORTANT: tear down dependent Statement BEFORE its owning Database.
        // Otherwise `tlDb = std::make_unique<...>(...)` destroys the old
        // SQLite::Database while the old Statement still holds a sqlite3_stmt
        // on it, and sqlite3_close() returns SQLITE_BUSY -> SQLiteCpp asserts
        // "database is locked" in ~Database. Same reason the catch-block resets
        // tlStmt before tlDb.
        tlOwner = nullptr;
        tlStmt.reset();
        tlDb.reset();
        try {
            tlDb = std::make_unique<SQLite::Database>(_database_folder + _database_name,
                    SQLite::OPEN_READONLY);
            tlStmt = std::make_unique<SQLite::Statement>(*tlDb, kSql);
            tlOwner = this;
        } catch (const std::exception &e) {
            tlStmt.reset();
            tlDb.reset();
            // tlOwner stays null, so without the latch below this path would run
            // again -- open, prepare, fail, log -- for every single scanned file.
            // exchange() also makes the log line fire exactly once across all
            // worker threads instead of once per thread.
            if (!_unusable.exchange(true, std::memory_order_relaxed)) {
                logWrite(LogLevel::error, 0,
                        std::string("HashDbLookup::LookupFileHash open failed, disabling hash reuse "
                                    "against this baseline: ") +
                                e.what(),
                        _database_folder + _database_name);
            }
            return json11::Json(json11::Json::object{});
        }
    }

    // Decode to the 32 raw bytes the table is keyed on. Also rejects the "N/A"
    // placeholder stored for unreadable files, which can never match.
    std::string key;
    if (!hash_util::sha256HexToBytes(sha256, key)) {
        return json11::Json(json11::Json::object{});
    }

    try {
        tlStmt->reset();
        // No clearBindings(): the statement has exactly one parameter and it is
        // rebound on the next line, so clearing it first is a wasted
        // sqlite3_clear_bindings on every lookup.
        tlStmt->bind(1, key.data(), static_cast<int>(key.size()));
        if (tlStmt->executeStep()) {
            const int codec = tlStmt->getColumn(0).getInt();
            if (codec != kCodecStored) {
                logWrite(LogLevel::error, 0,
                        "HashDbLookup: unknown codec in hash_values, ignoring row", sha256);
                return json11::Json(json11::Json::object{});
            }
            auto result = json11::JsonParse(std::string(
                    static_cast<const char *>(tlStmt->getColumn(1).getBlob()),
                    static_cast<size_t>(tlStmt->getColumn(1).getBytes())));

            // FD-7339: this result never went to Core on this run, so no post action fired
            // and the files inside the archive are not coming. Put back what the scan that
            // cached this result found inside it. Gated on the verdict so the common clean
            // hit does not pay for a second seek.
            if (ResultCarriesFinding(result)) {
                auto findings = LookupArchiveFindings(key);
                if (!findings.array_items().empty()) {
                    auto resultObj = result.object_items();
                    resultObj["archive_children"] = findings;
                    result = json11::Json(resultObj);
                }
            }

            return result;
        }
    } catch (const SQLite::Exception &e) {
        // Drop the cached connection so the next call re-opens cleanly.
        tlStmt.reset();
        tlDb.reset();
        tlOwner = nullptr;
        logWrite(LogLevel::error, 0,
                std::string("HashDbLookup::LookupFileHash exec failed: ") + e.what(), sha256);
    }
    return json11::Json(json11::Json::object{});
}
// FD-7339: cheap verdict test on the already-parsed result. Mirrors the backend's
// IsArchiveChildWorthReporting: the workflow rule's own Blocked decision first, then the
// finding flags the report sections are built from.
bool HashDbLookup::ResultCarriesFinding(const json11::Json &result) {
    if (result["process_info"]["result"].string_value() == "Blocked") {
        return true;
    }

    // Kept as literals rather than pulling the backend's Utils in: an infected verdict is
    // scan_all_result_i 1 or 2 (Infected / Suspicious), and the other three are plain flags.
    auto result_i = result["scan_results"]["scan_all_result_i"].int_value();
    if (result_i == 1 || result_i == 2) {
        return true;
    }

    return result["vulnerability_info"]["verdict"].int_value() == 1 ||
            result["dlp_info"]["verdict"].int_value() == 1 ||
            !result["coo"].is_null();
}

json11::Json HashDbLookup::LookupArchiveFindings(const std::string &key) const {
    // One index seek on archive_findings' unique hash index. The payload lives in a rowid
    // table so the seek stays cheap and the blob does not widen the hashes b-tree.
    static constexpr const char *kSql =
            "SELECT json_blob FROM archive_findings WHERE hash = ? LIMIT 1";

    // Same per-thread pattern as LookupFileHash, and deliberately its own connection key:
    // this statement is prepared the first time a thread actually meets a finding, so a
    // scan without any never prepares it at all.
    thread_local std::unique_ptr<SQLite::Database> tlDb;
    thread_local std::unique_ptr<SQLite::Statement> tlStmt;
    thread_local const HashDbLookup *tlOwner = nullptr;

    if (tlOwner != this) {
        // Tear the Statement down before its Database -- see LookupFileHash.
        tlOwner = nullptr;
        tlStmt.reset();
        tlDb.reset();
        try {
            tlDb = std::make_unique<SQLite::Database>(_database_folder + _database_name,
                    SQLite::OPEN_READONLY);
            tlStmt = std::make_unique<SQLite::Statement>(*tlDb, kSql);
            tlOwner = this;
        } catch (const std::exception &e) {
            tlStmt.reset();
            tlDb.reset();
            // No _unusable latch here: a baseline published before this table existed is
            // the expected case, not a broken one, and it must not disable hash reuse.
            // Logged at trace because it can repeat once per thread.
            logWrite(LogLevel::trace, 0,
                    std::string("HashDbLookup: no archive findings table in this baseline: ") + e.what(),
                    _database_folder + _database_name);
            return json11::Json(json11::Json::array{});
        }
    }

    try {
        tlStmt->reset();
        tlStmt->bind(1, key.data(), static_cast<int>(key.size()));
        if (tlStmt->executeStep()) {
            return json11::JsonParse(std::string(
                    static_cast<const char *>(tlStmt->getColumn(0).getBlob()),
                    static_cast<size_t>(tlStmt->getColumn(0).getBytes())));
        }
    } catch (const SQLite::Exception &e) {
        tlStmt.reset();
        tlDb.reset();
        tlOwner = nullptr;
        logWrite(LogLevel::error, 0,
                std::string("HashDbLookup::LookupArchiveFindings exec failed: ") + e.what(), {});
    }

    return json11::Json(json11::Json::array{});
}

/* database manager */
DatabaseManager &DatabaseManager::Instance() {
    // Thread-safe since C++11 (magic static)
    static DatabaseManager instance;
    return instance; // returns a reference
}

DatabaseManager::DatabaseManager() = default;
DatabaseManager::~DatabaseManager() = default;

void DatabaseManager::InitHashDb(const std::string &workflowId) {
    std::shared_ptr<HashDbLookup> newLookup;
    try {
        auto dbName = simple_format(R"END(%.db3)END", workflowId);
        newLookup = std::make_shared<HashDbLookup>(dbName);
        logWrite(LogLevel::info, 0, "DatabaseManager::InitHashDb opened", dbName);
    } catch (const std::exception &e) {
        logWrite(LogLevel::error, 0, "DatabaseManager::InitHashDb failed", e.what());
        newLookup.reset();
    }
    std::atomic_store_explicit(&_hashDbLookup, newLookup, std::memory_order_release);
}

json11::Json DatabaseManager::GetScanResult(const std::string &hash) {
    auto lookup = std::atomic_load_explicit(&_hashDbLookup, std::memory_order_acquire);
    if (!lookup) {
        return json11::Json(json11::Json::object{});
    }
    return lookup->LookupFileHash(hash);
    // std::shared_lock<std::shared_mutex> lock(_operationMutex);
    // auto it = _sha256JsonMap.find(hash);
    // if (it != _sha256JsonMap.end()) {
    //     return it->second;
    // }
    // return json11::Json(json11::Json::object{});
}

void DatabaseManager::ResetFileMatchedCount() {
    _matchedFilesCount.store(0, std::memory_order_relaxed);
}

int DatabaseManager::GetFileMatchedCount() const {
    return _matchedFilesCount.load(std::memory_order_relaxed);
}

void DatabaseManager::ReleaseHashDb() {
    // Atomic store to match the atomic_load in LookupFileHash / GetScanResult;
    // a plain reset() would race with concurrent readers.
    //
    // NOTE: this only drops the manager's reference. Each worker thread keeps
    // its own per-thread SQLite::Database in HashDbLookup::LookupFileHash
    // (thread_local tlDb). Those connections will be closed by the cache-key
    // logic on the next LookupFileHash call (different db path -> reopen) or
    // when the worker thread exits. If you need the .db3 file fully closed
    // before this returns, you must also stop / join the worker pool.
    std::atomic_store_explicit(&_hashDbLookup,
            std::shared_ptr<HashDbLookup>{},
            std::memory_order_release);
}

void DatabaseManager::IncrementFileMatchedCount() {
    _matchedFilesCount.fetch_add(1, std::memory_order_relaxed);
}
