#include "HashListDatabase.h"

#include "../GatewayMode.h"
#include "../Utils.h"
#include "SQLiteCpp/VariadicBind.h"

/* FD-7662: for the SQLITE_* result codes WriteErrorCode maps. SQLiteCpp's own headers do not pull
   this in, and the codes are the whole reason a failure can be told apart from another. */
#include <sqlite3.h>

#include "../DeviceLayout.h"
#include <algorithm>
#include <ctime>
#include <filesystem>

namespace fs = std::filesystem;

namespace {

// Bump when hash_list's shape changes, and extend CreateSchema to actually
// migrate old rows instead of just recreating the table.
constexpr int kSchemaVersion = 2;

// The shape as of kSchemaVersion. Shared by the fresh-create and the migrate paths so the two
// cannot drift -- a device upgraded from v1 and a device flashed today must end up identical.
constexpr const char *kCreateHashListSql = R"SQL(
        CREATE TABLE %TABLE%(
            hash_type TEXT NOT NULL COLLATE NOCASE
                CHECK(hash_type IN ('md5', 'sha1', 'sha256')),
            hash TEXT NOT NULL COLLATE NOCASE
                CHECK(
                    hash NOT GLOB '*[^0-9a-f]*' AND (
                        (hash_type = 'md5' AND length(hash) = 32) OR
                        (hash_type = 'sha1' AND length(hash) = 40) OR
                        (hash_type = 'sha256' AND length(hash) = 64)
                    )
                ),
            file_name TEXT NOT NULL DEFAULT '' COLLATE NOCASE,
            reason TEXT NOT NULL DEFAULT '' CHECK(length(reason) <= 255),
            source TEXT NOT NULL CHECK(source IN ('ui', 'auto')),
            action TEXT NOT NULL DEFAULT 'safe' CHECK(action IN ('safe', 'unsafe')),
            updated_at INTEGER NOT NULL,
            PRIMARY KEY(hash_type, hash)
        ) WITHOUT ROWID
    )SQL";

/* FD-7810: the one write statement behind Upsert and Mirror, so a row written singly and a row
 * written as part of a Central Management mirror cannot end up under different precedence rules.
 *
 * kSourceUi always wins; kSourceAuto only overwrites a row that is not already kSourceUi -- see
 * Upsert's doc comment in the header. file_name additionally never overwrites with nothing: the Add
 * Hash modal sends "", and a hash already on the list because a scan report named it, or because a
 * provisioned allowlist described it, must keep what it had. */
constexpr const char *kUpsertSql =
        "INSERT INTO hash_list(hash_type, hash, file_name, reason, source, action, updated_at) "
        "VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7) "
        "ON CONFLICT(hash_type, hash) DO UPDATE SET "
        "file_name = CASE WHEN excluded.file_name <> '' "
        "AND (excluded.source = 'ui' OR hash_list.source <> 'ui') "
        "THEN excluded.file_name ELSE hash_list.file_name END, "
        "reason = CASE WHEN excluded.source = 'ui' OR hash_list.source <> 'ui' "
        "THEN excluded.reason ELSE hash_list.reason END, "
        "source = CASE WHEN excluded.source = 'ui' OR hash_list.source <> 'ui' "
        "THEN excluded.source ELSE hash_list.source END, "
        "updated_at = CASE WHEN excluded.source = 'ui' OR hash_list.source <> 'ui' "
        "THEN excluded.updated_at ELSE hash_list.updated_at END, "
        /* action follows the same precedence as reason: the operator's classification wins, and an
           automatic write never overrules one they made by hand. Re-adding a hash under the other
           action is how it is moved between the two lists, so this has to overwrite rather than keep
           the old value. */
        "action = CASE WHEN excluded.source = 'ui' OR hash_list.source <> 'ui' "
        "THEN excluded.action ELSE hash_list.action END";

std::string CreateTableSql(const std::string &table) {
    std::string sql = kCreateHashListSql;
    const auto at = sql.find("%TABLE%");
    sql.replace(at, sizeof("%TABLE%") - 1, table);
    return sql;
}

/* FD-7551: the UI's search box is free text and the reference implementation trims it before
   matching, so " eicar " and "eicar" must find the same rows -- without this a LIKE '% eicar %'
   quietly matches nothing and the tab looks empty. */
std::string Trim(const std::string &value) {
    const auto first = value.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        return "";
    }
    return value.substr(first, value.find_last_not_of(" \t\r\n") - first + 1);
}

std::string ToLower(const std::string &value) {
    std::string result = value;
    std::transform(result.begin(), result.end(), result.begin(),
            [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return result;
}

/* FD-7662: the SQLite failure, as one of HashListDatabase's write codes.
 *
 * Only the causes an operator can act on are told apart. A full disk and a database another
 * process is holding are things they can do something about; SQLITE_CONSTRAINT means the entry
 * itself was refused by the schema, which is a bug or a caller sending something it should have
 * validated, and either way is not the same news as "the drive is full". Everything else -- I/O
 * errors, a read-only mount, a corrupt file -- stays kWriteFailed: naming them would give the
 * operator a word, not a remedy.
 *
 * Masked to the primary code: SQLite's extended codes (SQLITE_IOERR_WRITE, SQLITE_BUSY_SNAPSHOT
 * and the rest) are the same news with more detail, and that detail is already in the log line the
 * caller writes. */
std::string WriteErrorCode(const SQLite::Exception &e) {
    switch (e.getErrorCode() & 0xff) {
        case SQLITE_FULL:
            return HashListDatabase::kWriteDiskFull;
        case SQLITE_BUSY:
        case SQLITE_LOCKED:
            return HashListDatabase::kWriteBusy;
        case SQLITE_CONSTRAINT:
            return HashListDatabase::kWriteRejected;
        default:
            return HashListDatabase::kWriteFailed;
    }
}

/* FD-7659: a reason is stored as the operator's words alone, with no label in front of them.
 *
 * A caller may send one anyway. mdd-drive-ui's Add form prefixes what was typed with
 * "Skipped by hash - " before it sends it, and vpack's does the same, so that label arrived here as
 * DATA. It is then labelled a second time on the way out -- Utils::skip_by_hash_label, called from
 * ProcessScannedResult for every entry however it was added -- and the report came out reading
 *
 *     Skip by hash - Skipped by hash - <reason>
 *
 * the label twice. (The report side said "Skip by hash" at the time; QA has since asked for the past
 * tense there too, so both halves of that line would now read alike -- which makes the duplication
 * harder to spot, not easier, and is another reason it is removed here rather than lived with.) It
 * showed in the Skip by Hash dialog too, whose Reason column renders the stored string as it is.
 *
 * Stripped here rather than fixed in each caller, because this is the only place all of them pass
 * through and the rule belongs to the data: whatever a client sends, what is STORED is the words.
 * Repeated, so a client that manages to prefix twice is still stored clean, and case-insensitively,
 * since the wording is a client's display string and not something this side pins down.
 *
 * Only the hash-list label. "Skipped reason - ", which the mid-scan skip prefixes, is deliberately
 * left alone -- nothing labels that path (xplat's SetOperatorSkippedResult reports the reason
 * verbatim, and the file is not on this list, so skip_by_hash_label never runs on it), which makes
 * the client's prefix the only label that report gets. It also never reaches this function. */
std::string StripSkipByHashLabel(const std::string &reason) {
    static constexpr const char *kLabels[] = { "skipped by hash - ", "skip by hash - " };

    std::string result = reason;
    bool stripped = true;
    while (stripped) {
        stripped = false;
        // Leading blanks first: a label may be preceded, or followed by the next one, by a space.
        const auto first = result.find_first_not_of(" \t");
        if (first == std::string::npos) {
            return std::string();
        }
        if (first > 0) {
            result.erase(0, first);
        }
        const std::string lowered = ToLower(result);
        for (const char *label : kLabels) {
            const std::string prefix(label);
            if (lowered.compare(0, prefix.size(), prefix) == 0) {
                result.erase(0, prefix.size());
                stripped = true;
                break;
            }
        }
    }
    return result;
}

} // namespace

HashListDatabase::HashListDatabase(const std::string &db_path) :
        _db_path(db_path) {
    OpenLocked();
}

void HashListDatabase::OpenLocked() {
    std::error_code ec;
    fs::create_directories(fs::path(_db_path).parent_path(), ec);
    if (ec) {
        alwaysLogAsError("HashListDatabase: failed to create directory for hash list database", ec.value(), ec.message());
    }
    _db = std::make_unique<SQLite::Database>(_db_path, SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
    /* Set before any pragma below: the WAL demotion has to be able to WAIT for another connection
       rather than throw out of here, and this runs at boot (and again on a Reset). */
    _db->setBusyTimeout(5000);
    UseRollbackJournal();
    CreateSchema();
    /* FD-7551 open point 3: the settings tab pages with OFFSET, and the scrollbar can jump anywhere
       in a list specified to reach 5,000,000 rows. Without an index on the ordering columns a deep
       offset degrades into a full scan of a WITHOUT ROWID table. Created here rather than in
       CreateSchema so a database built by an earlier build gets it too (CreateSchema returns early
       once user_version matches). Idempotent, and an index needs no schema-version bump. */
    try {
        _db->exec("CREATE INDEX IF NOT EXISTS idx_hash_list_updated_at ON hash_list(updated_at DESC, hash)");
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("HashListDatabase: could not create ordering index" << e.what(), e.getErrorCode(), {});
    }
}

/* FD-7680: this database runs in journal_mode=DELETE, deliberately, and older devices are demoted
 * into it here.
 *
 * It was WAL, and that is what emptied the operator's list on every reboot. A WAL commit lands in
 * hashes.db3-wal, not in hashes.db3, and is only folded into the main file by a checkpoint --
 * automatic at 1,000 pages, which a list of a few hashes never reaches, or on the last connection
 * close, which never happens either: Instance() leaks its HashListDatabase on purpose, so nothing
 * closes the connection and a device that is powered off simply stops. So a hash the operator added
 * existed ONLY in the -wal. Then cleanup_drive_data() -- first thing in RunMdd, before anything
 * opens this file -- walked /data, did not recognise `hashes.db3-wal`, and deleted it. Boot
 * finished with an intact but empty hashes.db3. Utils::getRegexList now covers the sidecars too,
 * which fixes that on its own; this leaves nothing to lose in the first place.
 *
 * And WAL was never paying for itself here. It buys concurrent readers during a write and cheaper
 * commits, and this file needs neither: at most 1,000 operator-entered rows, written only when
 * someone edits the list or Central Management syncs it, with one out-of-process reader that takes
 * a single snapshot at job start. What it COSTS is all downstream of those two sidecars:
 *
 *   * mdproxy reads this file OPEN_READONLY from another process (xplat's SkipByHashLookup). A WAL
 *     reader must attach the -shm, which means it needs WRITE permission on the file and its
 *     directory even though it only reads. mdproxy runs unprivileged; when that fails the open
 *     throws, the snapshot is empty, and every listed file is uploaded to MD Core again -- which
 *     from the outside is indistinguishable from a device with no list.
 *   * Two more files that everything walking /data has to know about, as above.
 *   * A WAL database is not self-contained, so it cannot be copied, backed up or published by a
 *     bare rename. mdd-drive-backend already paid for that once on the diff-scan baseline
 *     (CreateWorkFlow demotes hash_cache/workflow.db3 for exactly this reason).
 *
 * In DELETE mode the journal exists only for the duration of a commit, so the steady state on disk
 * is one self-contained file, and the read-only reader needs no write access to anything.
 *
 * synchronous=FULL, not the NORMAL that came with WAL: under WAL, NORMAL only risks losing the most
 * recent commits after a power cut, but under a rollback journal it risks CORRUPTING the database.
 * This device is unplugged by hand for a living, and the list is not something an operator can be
 * asked to re-enter, so the extra fsync per commit is bought. Commits here are operator actions and
 * CM syncs, not the scan hot path.
 *
 * A failure is logged and lived with rather than thrown: a database that stays in WAL still works
 * for everything in this process, and refusing to boot over it would be worse than the sidecars. */
void HashListDatabase::UseRollbackJournal() {
    try {
        /* Folds any existing WAL content back into the main file first. journal_mode=DELETE does
           this itself, but only if it can -- doing it explicitly means a checkpoint blocked by
           another connection is reported as itself instead of as a failed mode change. */
        _db->exec("PRAGMA wal_checkpoint(TRUNCATE)");

        /* Asked as a query, not exec()'d: the pragma returns the mode actually in force, and a
           refused change (another connection open on the file) reports success to exec(). */
        std::string mode;
        {
            SQLite::Statement journal_mode(*_db, "PRAGMA journal_mode=DELETE");
            if (journal_mode.executeStep()) {
                mode = ToLower(journal_mode.getColumn(0).getString());
            }
        }
        if (mode != "delete") {
            alwaysLogAsError("HashListDatabase: could not leave WAL, journal_mode is still "
                            << mode << " -- mdproxy may fail to read the list read-only",
                    0, {});
            return;
        }

        _db->exec("PRAGMA synchronous=FULL");

        /* The sidecars a previous WAL build left behind. The mode change removes them when it owns
           the file; these are the leftovers of a run that did not get that far -- an orphaned -shm
           is the specific thing that makes mdproxy's read-only open fail. Errors ignored: the
           normal case is that there is nothing to remove. */
        std::error_code ec;
        fs::remove(_db_path + "-wal", ec);
        fs::remove(_db_path + "-shm", ec);
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("HashListDatabase: failed to demote the hash list database out of WAL: "
                        << e.what(),
                e.getErrorCode(), {});
    }
}

HashListDatabase::~HashListDatabase() = default;

bool HashListDatabase::Reset() {
    std::lock_guard<std::mutex> lock(_mutex);
    /* FD-8448: behind the gateway mdd-rs writes this file too, through its own connection, which
       _mutex does not exclude. It holds this lock shared for each request; holding it exclusively
       here keeps every such request out of the close-unlink-reopen below, as _mutex keeps out this
       process's own. */
    GatewayFileLock others(kGatewayLockPath, true);
    if (BehindRustGateway().load() && !others.Held()) {
        alwaysLogAsError("HashListDatabase::Reset: could not lock out mdd-rs", errno, kGatewayLockPath);
    }

    /* Close first, so the unlink cannot race a commit: in journal_mode=DELETE a write is a
       rollback journal beside the file plus a write into the file itself, and removing either half
       from under a live connection is how a database gets corrupted rather than emptied. */
    _db.reset();

    /* All three sidecars, not just the -journal this file's journal_mode produces: a device that
       upgraded from a pre-FD-7680 WAL build is demoted by UseRollbackJournal at open, but a boot
       where that demotion failed still has a -wal holding rows. Removing what is not there is not
       an error (fs::remove reports it by returning false, leaving ec clear), so the extra two cost
       nothing on the normal path. */
    bool removed = true;
    for (const auto &suffix : { "", "-journal", "-wal", "-shm" }) {
        std::error_code ec;
        fs::remove(_db_path + suffix, ec);
        if (ec) {
            removed = false;
            alwaysLogAsError("HashListDatabase::Reset: could not remove the skip-by-hash database",
                    ec.value(), _db_path + suffix + ": " + ec.message());
        }
    }

    try {
        OpenLocked();
    } catch (const std::exception &e) {
        /* Left with no connection deliberately: every later call throws or answers false, which is
           the truth. Reopening the old file is not an option -- it is gone -- and pretending the
           list is still readable would be worse than failing. */
        _db.reset();
        alwaysLogAsError("HashListDatabase::Reset: could not reopen an empty skip-by-hash database", 0, e.what());
        return false;
    }

    /* A caller that had marked a snapshot loaded is now looking at a different file. Say so. */
    _loaded_data_version = -1;
    _dirty = true;

    if (removed) {
        alwaysLogAsInfo("HashListDatabase::Reset: skip-by-hash list removed", 0, _db_path);
    }
    return removed;
}

HashListDatabase &HashListDatabase::Instance() {
    static HashListDatabase *instance = new HashListDatabase(mdd::DeviceLayout::Data("settings/hashes.db3"));
    return *instance;
}

void HashListDatabase::CreateSchema() {
    /* Both probes are scoped so their statements are FINALIZED before any DDL runs below.
     *
     * Not tidiness. A live cursor on sqlite_master -- which is what the existence check leaves
     * behind -- makes SQLite refuse the DROP and the ALTER with SQLITE_LOCKED ("database table is
     * locked"), thrown straight out of this constructor. On an upgrading device that is the boot
     * that was supposed to migrate the operator's list. */
    int64_t version = 0;
    {
        SQLite::Statement version_query(*_db, "PRAGMA user_version");
        version_query.executeStep();
        version = version_query.getColumn(0).getInt64();
    }
    if (version == kSchemaVersion) {
        return;
    }

    bool table_exists = false;
    {
        SQLite::Statement exists_query(*_db,
                "SELECT 1 FROM sqlite_master WHERE type='table' AND name='hash_list'");
        table_exists = exists_query.executeStep();
    }

    /* FD-5531 added the `action` column, and this is the first version bump since the table
     * started carrying rows the operator typed in by hand. Those rows are NOT droppable: the list
     * is the operator's own record of what this device is allowed to skip, and re-entering it is
     * not a thing anyone can be asked to do. So v1 is migrated rather than recreated.
     *
     * The migration is the standard SQLite rebuild -- create the new shape beside the old, copy,
     * drop, rename -- rather than ALTER TABLE ADD COLUMN, because ALTER cannot carry the CHECK
     * constraint and would leave an upgraded device with a subtly different schema from a freshly
     * flashed one. One copy of up to 5,000,000 rows, once, at the boot that upgrades.
     *
     * Every migrated row becomes `safe`, because that is what it already was: before FD-5531,
     * ReloadHashListIfChanged pushed the entire list to Core's WHITELIST unconditionally. Calling
     * them anything else would silently change how matching files are reported.
     *
     * Wrapped in a transaction so an interrupted boot cannot leave the table half-copied or
     * missing. */
    if (table_exists && version == 1) {
        alwaysLogAsInfo("HashListDatabase:CreateSchema migrating hash_list from v1 to v2 "
                        "(adding `action`, existing rows become 'safe')",
                0, {});
        SQLite::Transaction migration(*_db);
        _db->exec("DROP TABLE IF EXISTS hash_list_migrating");
        _db->exec(CreateTableSql("hash_list_migrating"));
        _db->exec("INSERT INTO hash_list_migrating"
                  "(hash_type, hash, file_name, reason, source, action, updated_at) "
                  "SELECT hash_type, hash, file_name, reason, source, 'safe', updated_at FROM hash_list");
        _db->exec("DROP TABLE hash_list");
        _db->exec("ALTER TABLE hash_list_migrating RENAME TO hash_list");
        _db->exec("PRAGMA user_version = " + std::to_string(kSchemaVersion));
        migration.commit();
        return;
    }

    /* Anything else: a brand-new database (user_version 0, no table), or a table left by a build
     * that predates versioning entirely and whose shape is therefore unknown -- missing CHECK
     * constraints, no source/updated_at, nullable reason. There is no safe way to migrate a shape
     * nobody recorded, so that one is recreated, and it says so loudly because rows are lost. */
    if (table_exists) {
        alwaysLogAsError("HashListDatabase:CreateSchema hash_list exists at unrecognised user_version "
                        << version << ", expected " << kSchemaVersion << " -- recreating, existing rows are dropped",
                0, {});
    }

    _db->exec("DROP TABLE IF EXISTS hash_list");
    _db->exec(CreateTableSql("hash_list"));
    _db->exec("PRAGMA user_version = " + std::to_string(kSchemaVersion));
}

int64_t HashListDatabase::CurrentDataVersionLocked() const {
    SQLite::Statement query(*_db, "PRAGMA data_version");
    query.executeStep();
    return query.getColumn(0).getInt64();
}

bool HashListDatabase::Upsert(const std::string &hash_type, const std::string &hash, const std::string &reason,
        const std::string &source, const std::string &action, const std::string &file_name,
        int64_t updated_at) {
    return UpsertOrError(hash_type, hash, reason, source, action, file_name, updated_at).empty();
}

std::string HashListDatabase::UpsertOrError(const std::string &hash_type, const std::string &hash,
        const std::string &reason, const std::string &source, const std::string &action,
        const std::string &file_name, int64_t updated_at) {
    const std::string normalized_type = ToLower(hash_type);
    const std::string normalized_hash = ToLower(hash);
    const std::string normalized_action = ToLower(action);
    const std::string normalized_reason = StripSkipByHashLabel(reason);
    int64_t stamp = static_cast<int64_t>(std::time(nullptr));
    if (updated_at > 0) {
        stamp = updated_at;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    try {
        // kSourceUi always wins; kSourceAuto only overwrites a row that isn't
        // already kSourceUi -- see Upsert's doc comment in the header.
        //
        // file_name additionally never overwrites with nothing: the Add Hash modal sends "", and a
        // hash already on the list because a scan report named it must keep that name.
        SQLite::Statement query(*_db, kUpsertSql);
        SQLite::bind(query, normalized_type, normalized_hash, file_name, normalized_reason, source,
                normalized_action, stamp);
        query.exec();
    } catch (const SQLite::Exception &e) {
        /* The log keeps SQLite's own message and code; the caller gets the one word it can put in
           front of an operator. */
        alwaysLogAsError("HashListDatabase:Upsert " << e.what(), e.getErrorCode(), {});
        return WriteErrorCode(e);
    }
    _dirty = true;
    return "";
}

namespace {

/* The entry checks Mirror and UpsertCapped share. Run before either opens its transaction, so a row
 * the schema would refuse is refused without the table having been touched at all. */
std::string RejectUnusableEntry(const std::vector<HashListDatabase::Entry> &entries, const char *caller) {
    for (const auto &entry : entries) {
        const auto type = ToLower(entry.hash_type);
        const auto action = ToLower(entry.action);
        if (type != "md5" && type != "sha1" && type != "sha256") {
            alwaysLogAsError(std::string(caller) + " rejected hash_type", 0, entry.hash_type);
            return HashListDatabase::kWriteRejected;
        }
        if (action != HashListDatabase::kActionSafe && action != HashListDatabase::kActionUnsafe) {
            alwaysLogAsError(std::string(caller) + " rejected action", 0, entry.action);
            return HashListDatabase::kWriteRejected;
        }
        if (entry.source != HashListDatabase::kSourceUi && entry.source != HashListDatabase::kSourceAuto) {
            alwaysLogAsError(std::string(caller) + " rejected source", 0, entry.source);
            return HashListDatabase::kWriteRejected;
        }
        if (entry.reason.size() > 255) {
            alwaysLogAsError(std::string(caller) + " rejected over-long reason", 0, entry.hash);
            return HashListDatabase::kWriteRejected;
        }
    }
    return "";
}

} // namespace

HashListDatabase::CappedUpsertResult HashListDatabase::UpsertCapped(const std::vector<Entry> &entries,
        int64_t max_entries) {
    CappedUpsertResult result;
    const int64_t now = static_cast<int64_t>(std::time(nullptr));

    /* Validated in full BEFORE the transaction opens, so a bad row is refused without ever having
     * touched the table -- the same order ApplyBatch uses, and for the same reason: "nothing was
     * written" should be a property of the code, not a consequence of error handling. */
    if (auto rejected = RejectUnusableEntry(entries, "HashListDatabase:UpsertCapped"); !rejected.empty()) {
        result.error = rejected;
        return result;
    }

    std::lock_guard<std::mutex> lock(_mutex);
    try {
        SQLite::Transaction batch(*_db);

        /* The row count is read once and then kept by hand as rows go in, rather than re-counted per
         * entry: it is the same number either way -- this transaction is the only writer -- and a
         * COUNT(*) per row would be a thousand full scans of a table the ceiling exists to keep
         * small. */
        int64_t total = 0;
        {
            SQLite::Statement count_query(*_db, "SELECT COUNT(*) FROM hash_list");
            count_query.executeStep();
            total = count_query.getColumn(0).getInt64();
        }

        SQLite::Statement exists_query(*_db, "SELECT 1 FROM hash_list WHERE hash_type=?1 AND hash=?2");
        /* file_name = CASE ... : an empty name never blanks one already stored, exactly as in
         * Upsert. action and source are not in the SET list at all -- that is the merge rule, not an
         * omission (see the header). */
        SQLite::Statement update_query(*_db,
                "UPDATE hash_list SET "
                "file_name = CASE WHEN ?3 <> '' THEN ?3 ELSE file_name END, "
                "reason = ?4, updated_at = ?5 "
                "WHERE hash_type=?1 AND hash=?2");
        SQLite::Statement insert_query(*_db,
                "INSERT INTO hash_list(hash_type, hash, file_name, reason, source, action, updated_at) "
                "VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7)");

        for (const auto &entry : entries) {
            const auto type = ToLower(entry.hash_type);
            const auto hash = ToLower(entry.hash);
            const auto reason = StripSkipByHashLabel(entry.reason);

            exists_query.reset();
            SQLite::bind(exists_query, type, hash);
            const bool exists = exists_query.executeStep();

            if (exists) {
                update_query.reset();
                SQLite::bind(update_query, type, hash, entry.file_name, reason, now);
                update_query.exec();
                ++result.updated;
                continue;
            }
            if (total >= max_entries) {
                /* Not an error: the file is bigger than the list is allowed to be, which is a thing
                 * to report, not a reason to refuse the rows that did fit. */
                result.skipped.push_back(hash);
                continue;
            }
            insert_query.reset();
            SQLite::bind(insert_query, type, hash, entry.file_name, reason, entry.source,
                    ToLower(entry.action), now);
            insert_query.exec();
            ++total;
            ++result.inserted;
        }

        batch.commit();
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("HashListDatabase:UpsertCapped " << e.what(), e.getErrorCode(), {});
        // The transaction rolled back, so nothing landed -- say so rather than reporting part of it.
        return CappedUpsertResult{ WriteErrorCode(e), 0, 0, {} };
    }
    _dirty = true;
    return result;
}

HashListDatabase::MirrorResult HashListDatabase::Mirror(const std::vector<Entry> &entries,
        const std::unordered_set<std::string> &exempt_hashes, int64_t max_entries) {
    MirrorResult result;
    const int64_t now = static_cast<int64_t>(std::time(nullptr));

    if (auto rejected = RejectUnusableEntry(entries, "HashListDatabase:Mirror"); !rejected.empty()) {
        result.error = rejected;
        return result;
    }

    // What the mirror is allowed to keep: the hashes it was given, plus the ones held back from it.
    std::unordered_set<std::string> keep;
    keep.reserve(entries.size() + exempt_hashes.size());
    for (const auto &entry : entries) {
        keep.insert(ToLower(entry.hash));
    }
    for (const auto &hash : exempt_hashes) {
        keep.insert(ToLower(hash));
    }

    std::lock_guard<std::mutex> lock(_mutex);
    try {
        SQLite::Transaction batch(*_db);

        /* Read the rows to delete HERE rather than taking them from the caller: the point of doing
         * this in one transaction is that what is deleted is what is actually on the list now. */
        std::vector<std::pair<std::string, std::string>> doomed;
        int64_t total = 0;
        {
            SQLite::Statement all(*_db, "SELECT hash_type, hash FROM hash_list");
            while (all.executeStep()) {
                ++total;
                const auto type = all.getColumn(0).getString();
                const auto hash = all.getColumn(1).getString();
                if (keep.count(ToLower(hash)) == 0) {
                    doomed.emplace_back(type, hash);
                }
            }
        }

        // Deletes first: a full list being replaced by a different full list must not hit the
        // ceiling on rows that are on their way out anyway.
        SQLite::Statement remove_query(*_db, "DELETE FROM hash_list WHERE hash_type=?1 AND hash=?2");
        for (const auto &row : doomed) {
            remove_query.reset();
            SQLite::bind(remove_query, row.first, row.second);
            remove_query.exec();
        }
        result.deleted = static_cast<int64_t>(doomed.size());
        total -= result.deleted;

        SQLite::Statement exists_query(*_db, "SELECT 1 FROM hash_list WHERE hash_type=?1 AND hash=?2");
        SQLite::Statement upsert_query(*_db, kUpsertSql);
        for (const auto &entry : entries) {
            const auto type = ToLower(entry.hash_type);
            const auto hash = ToLower(entry.hash);

            exists_query.reset();
            SQLite::bind(exists_query, type, hash);
            const bool exists = exists_query.executeStep();
            if (!exists && total >= max_entries) {
                result.skipped.push_back(hash);
                continue;
            }

            upsert_query.reset();
            SQLite::bind(upsert_query, type, hash, entry.file_name, StripSkipByHashLabel(entry.reason),
                    entry.source, ToLower(entry.action), entry.updated_at > 0 ? entry.updated_at : now);
            upsert_query.exec();
            if (exists) {
                ++result.updated;
            } else {
                ++total;
                ++result.inserted;
            }
        }

        batch.commit();
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("HashListDatabase:Mirror " << e.what(), e.getErrorCode(), {});
        // The transaction rolled back, so nothing landed -- say so rather than reporting part of it.
        return MirrorResult{ WriteErrorCode(e), 0, 0, 0, {} };
    }
    _dirty = true;
    return result;
}

bool HashListDatabase::Remove(const std::string &hash_type, const std::string &hash) {
    const std::string normalized_type = ToLower(hash_type);
    const std::string normalized_hash = ToLower(hash);
    std::lock_guard<std::mutex> lock(_mutex);
    try {
        SQLite::Statement query(*_db, "DELETE FROM hash_list WHERE hash_type=?1 AND hash=?2");
        SQLite::bind(query, normalized_type, normalized_hash);
        query.exec();
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("HashListDatabase:Remove " << e.what(), e.getErrorCode(), {});
        return false;
    }
    _dirty = true;
    return true;
}

std::pair<bool, std::vector<HashListDatabase::Entry>> HashListDatabase::AllEntries() const {
    std::lock_guard<std::mutex> lock(_mutex);
    std::vector<Entry> result;
    try {
        SQLite::Statement query(*_db, "SELECT hash_type, hash, file_name, reason, source, updated_at, action FROM hash_list");
        while (query.executeStep()) {
            result.push_back({ query.getColumn(0).getString(), query.getColumn(1).getString(),
                    query.getColumn(2).getString(), query.getColumn(3).getString(),
                    query.getColumn(4).getString(), query.getColumn(5).getInt64(),
                    query.getColumn(6).getString() });
        }
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("HashListDatabase:AllEntries " << e.what(), e.getErrorCode(), {});
        return { false, {} };
    }
    return { true, result };
}

/* FD-7551: one WHERE clause shared by Count, Page and DeleteMatching.
 *
 * `search` is a case-insensitive substring matched against hash OR file_name -- the pair the
 * settings tab's search box advertises ("search by hash or file name"). Both columns are
 * COLLATE NOCASE; LIKE on a NOCASE column is case-insensitive for ASCII, which covers a hex digest
 * by definition and ordinary file names in practice.
 *
 * Returns SQL that binds exactly one parameter (?1, the pattern) when a search is present, and none
 * when it is empty, so callers must bind in that order. ?1 is referenced twice on purpose -- named
 * once, bound once. */
static std::string SearchClause(const std::string &search) {
    return search.empty() ? std::string() : std::string(" WHERE (hash LIKE ?1 OR file_name LIKE ?1)");
}

static std::string SearchPattern(const std::string &search) {
    return "%" + search + "%";
}

std::pair<bool, int64_t> HashListDatabase::Count(const std::string &search) const {
    const std::string normalized = ToLower(Trim(search));
    std::lock_guard<std::mutex> lock(_mutex);
    try {
        SQLite::Statement query(*_db, "SELECT count(*) FROM hash_list" + SearchClause(normalized));
        if (!normalized.empty()) {
            query.bind(1, SearchPattern(normalized));
        }
        if (!query.executeStep()) {
            return { false, 0 };
        }
        return { true, query.getColumn(0).getInt64() };
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("HashListDatabase:Count " << e.what(), e.getErrorCode(), {});
        return { false, 0 };
    }
}

std::pair<bool, std::vector<HashListDatabase::Entry>> HashListDatabase::Page(
        const std::string &search, int64_t offset, int64_t limit) const {
    std::vector<Entry> result;
    if (limit <= 0) {
        return { true, result };
    }
    if (offset < 0) {
        offset = 0;
    }
    const std::string normalized = ToLower(Trim(search));
    std::lock_guard<std::mutex> lock(_mutex);
    try {
        /* `updated_at DESC, hash` is the deterministic order FD-7551 requires; `hash` breaks ties so
           rows added in the same second cannot shuffle between pages. idx_hash_list_updated_at (see
           the constructor) is what keeps a deep offset from turning into a full scan. */
        const std::string sql = "SELECT hash_type, hash, file_name, reason, source, updated_at, action FROM hash_list" +
                SearchClause(normalized) + " ORDER BY updated_at DESC, hash LIMIT ?2 OFFSET ?3";
        SQLite::Statement query(*_db, sql);
        if (!normalized.empty()) {
            query.bind(1, SearchPattern(normalized));
        }
        query.bind(2, limit);
        query.bind(3, offset);
        while (query.executeStep()) {
            result.push_back({ query.getColumn(0).getString(), query.getColumn(1).getString(),
                    query.getColumn(2).getString(), query.getColumn(3).getString(),
                    query.getColumn(4).getString(), query.getColumn(5).getInt64(),
                    query.getColumn(6).getString() });
        }
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("HashListDatabase:Page " << e.what(), e.getErrorCode(), {});
        return { false, {} };
    }
    return { true, result };
}

std::pair<bool, std::unordered_set<std::string>> HashListDatabase::HashesBeyond(int64_t offset) const {
    std::unordered_set<std::string> result;
    if (offset < 0) {
        offset = 0;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    try {
        /* THE SAME ORDER AS Page(), deliberately -- see the header. LIMIT -1 is SQLite's "no limit",
           which OFFSET requires a LIMIT to be written at all. */
        SQLite::Statement query(
                *_db, "SELECT hash FROM hash_list ORDER BY updated_at DESC, hash LIMIT -1 OFFSET ?1");
        query.bind(1, offset);
        while (query.executeStep()) {
            result.insert(query.getColumn(0).getString());
        }
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("HashListDatabase:HashesBeyond " << e.what(), e.getErrorCode(), {});
        return { false, {} };
    }
    return { true, std::move(result) };
}

std::pair<bool, std::vector<HashListDatabase::Entry>> HashListDatabase::Snapshot() const {
    std::lock_guard<std::mutex> lock(_mutex);
    std::vector<Entry> result;
    try {
        /* Counted first, and refused before a single row is read. The point is to never build the
         * vector at all when the list is too big -- discovering that after materialising 5,000,000
         * rows would already have cost the memory this check exists to protect. */
        SQLite::Statement count_query(*_db, "SELECT count(*) FROM hash_list");
        if (!count_query.executeStep()) {
            return { false, {} };
        }
        const auto total = count_query.getColumn(0).getInt64();
        if (total > kSnapshotMaxEntries) {
            alwaysLogAsInfo("HashListDatabase:Snapshot list too large for one read ("
                            << total << " > " << kSnapshotMaxEntries << "), caller must page",
                    0, {});
            return { false, {} };
        }

        SQLite::Statement query(*_db,
                "SELECT hash_type, hash, file_name, reason, source, updated_at, action FROM hash_list "
                "ORDER BY updated_at DESC, hash");
        while (query.executeStep()) {
            result.push_back({ query.getColumn(0).getString(), query.getColumn(1).getString(),
                    query.getColumn(2).getString(), query.getColumn(3).getString(),
                    query.getColumn(4).getString(), query.getColumn(5).getInt64(),
                    query.getColumn(6).getString() });
        }
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("HashListDatabase:Snapshot " << e.what(), e.getErrorCode(), {});
        return { false, {} };
    }
    return { true, result };
}

std::pair<bool, HashListDatabase::ActionCounts> HashListDatabase::CountByAction() const {
    std::lock_guard<std::mutex> lock(_mutex);
    ActionCounts counts;
    try {
        // One statement, so the two numbers are read from the same snapshot of the table and cannot
        // disagree with each other on the card that shows them side by side.
        SQLite::Statement query(*_db,
                "SELECT SUM(action = 'safe'), SUM(action = 'unsafe') FROM hash_list");
        if (!query.executeStep()) {
            return { false, counts };
        }
        // SUM over no rows is NULL, which getInt64 would read as 0 anyway -- but say so explicitly
        // rather than relying on that.
        counts.safe = query.getColumn(0).isNull() ? 0 : query.getColumn(0).getInt64();
        counts.unsafe = query.getColumn(1).isNull() ? 0 : query.getColumn(1).getInt64();
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("HashListDatabase:CountByAction " << e.what(), e.getErrorCode(), {});
        return { false, counts };
    }
    return { true, counts };
}

bool HashListDatabase::ApplyBatch(const std::vector<Entry> &to_add,
        const std::vector<std::pair<std::string, std::string>> &to_remove) {
    const int64_t now = static_cast<int64_t>(std::time(nullptr));

    /* Validated in full BEFORE the transaction opens, so a bad row is refused without ever having
     * touched the table. Doing it inside would mean rolling back, which works but makes "nothing
     * was written" a consequence of error handling rather than a property of the code. */
    for (const auto &entry : to_add) {
        const auto type = ToLower(entry.hash_type);
        const auto action = ToLower(entry.action);
        if (type != "md5" && type != "sha1" && type != "sha256") {
            alwaysLogAsError("HashListDatabase:ApplyBatch rejected hash_type", 0, entry.hash_type);
            return false;
        }
        if (action != kActionSafe && action != kActionUnsafe) {
            alwaysLogAsError("HashListDatabase:ApplyBatch rejected action", 0, entry.action);
            return false;
        }
        if (entry.reason.size() > 255) {
            alwaysLogAsError("HashListDatabase:ApplyBatch rejected over-long reason", 0, entry.hash);
            return false;
        }
    }

    std::lock_guard<std::mutex> lock(_mutex);
    try {
        SQLite::Transaction batch(*_db);

        /* Removals first. The operator can remove a hash and add it back under the other action in
         * one sitting, and in that order the add is what survives -- which is what the dialog
         * showed them. The other order would delete the row they had just created. */
        SQLite::Statement remove_query(*_db, "DELETE FROM hash_list WHERE hash_type=?1 AND hash=?2");
        for (const auto &pair : to_remove) {
            remove_query.reset();
            SQLite::bind(remove_query, ToLower(pair.first), ToLower(pair.second));
            remove_query.exec();
        }

        /* Plain INSERT OR REPLACE rather than Upsert's source-precedence dance: everything here is
         * the operator pressing Save, so there is no automatic write to protect against, and the
         * value they are looking at is the one that must land. */
        SQLite::Statement add_query(*_db,
                "INSERT OR REPLACE INTO hash_list"
                "(hash_type, hash, file_name, reason, source, action, updated_at) "
                "VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7)");
        for (const auto &entry : to_add) {
            add_query.reset();
            SQLite::bind(add_query, ToLower(entry.hash_type), ToLower(entry.hash), entry.file_name,
                    StripSkipByHashLabel(entry.reason), std::string(kSourceUi), ToLower(entry.action),
                    now);
            add_query.exec();
        }

        batch.commit();
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("HashListDatabase:ApplyBatch " << e.what(), e.getErrorCode(), {});
        return false;
    }
    _dirty = true;
    return true;
}

std::pair<bool, std::optional<std::string>> HashListDatabase::ReasonFor(const std::string &hash_type,
        const std::string &hash) const {
    std::lock_guard<std::mutex> lock(_mutex);
    try {
        SQLite::Statement query(*_db, "SELECT reason FROM hash_list WHERE hash_type=?1 AND hash=?2");
        SQLite::bind(query, ToLower(hash_type), ToLower(hash));
        if (!query.executeStep()) {
            // A successful query that found nothing. See the header on why this is not "".
            return { true, std::nullopt };
        }
        return { true, query.getColumn(0).getString() };
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("HashListDatabase:ReasonFor " << e.what(), e.getErrorCode(), {});
        return { false, std::nullopt };
    }
}

std::pair<bool, bool> HashListDatabase::Exists(const std::string &hash_type, const std::string &hash) const {
    const std::string normalized_type = ToLower(hash_type);
    const std::string normalized_hash = ToLower(hash);
    std::lock_guard<std::mutex> lock(_mutex);
    try {
        SQLite::Statement query(*_db, "SELECT 1 FROM hash_list WHERE hash_type=?1 AND hash=?2");
        SQLite::bind(query, normalized_type, normalized_hash);
        return { true, query.executeStep() };
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("HashListDatabase:Exists " << e.what(), e.getErrorCode(), {});
        return { false, false };
    }
}

std::pair<bool, int64_t> HashListDatabase::DeleteMany(
        const std::vector<std::pair<std::string, std::string>> &entries) {
    if (entries.empty()) {
        return { true, 0 };
    }
    std::lock_guard<std::mutex> lock(_mutex);
    int64_t deleted = 0;
    try {
        // One transaction: a partially applied delete would leave the UI's "deleted" count wrong and
        // the MDCore sync working from a list that never existed.
        SQLite::Transaction transaction(*_db);
        SQLite::Statement query(*_db, "DELETE FROM hash_list WHERE hash_type=?1 AND hash=?2");
        for (const auto &entry : entries) {
            query.reset();
            SQLite::bind(query, ToLower(entry.first), ToLower(entry.second));
            deleted += query.exec(); // exec() returns the rows this statement modified
        }
        transaction.commit();
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("HashListDatabase:DeleteMany " << e.what(), e.getErrorCode(), {});
        return { false, 0 };
    }
    if (deleted > 0) {
        _dirty = true;
    }
    return { true, deleted };
}

std::pair<bool, int64_t> HashListDatabase::DeleteMatching(const std::string &search,
        const std::vector<std::pair<std::string, std::string>> &excluded) {
    const std::string normalized = ToLower(Trim(search));
    std::lock_guard<std::mutex> lock(_mutex);
    int64_t deleted = 0;
    try {
        SQLite::Transaction transaction(*_db);
        /* Build the exclusion as a temp table rather than an N-term NOT IN: "select all" over
           millions of rows can carry an arbitrary number of exclusions, and a statement with that
           many bound parameters would blow SQLite's limit. */
        _db->exec("CREATE TEMP TABLE IF NOT EXISTS skip_delete_excluded("
                  "hash_type TEXT COLLATE NOCASE, hash TEXT COLLATE NOCASE, "
                  "PRIMARY KEY(hash_type, hash)) WITHOUT ROWID");
        _db->exec("DELETE FROM skip_delete_excluded");
        if (!excluded.empty()) {
            SQLite::Statement insert(*_db,
                    "INSERT OR IGNORE INTO skip_delete_excluded(hash_type, hash) VALUES(?1, ?2)");
            for (const auto &entry : excluded) {
                insert.reset();
                SQLite::bind(insert, ToLower(entry.first), ToLower(entry.second));
                insert.exec();
            }
        }

        std::string sql = "DELETE FROM hash_list";
        sql += normalized.empty() ? " WHERE 1=1" : SearchClause(normalized);
        sql += " AND NOT EXISTS (SELECT 1 FROM skip_delete_excluded e "
               "WHERE e.hash_type = hash_list.hash_type AND e.hash = hash_list.hash)";
        SQLite::Statement query(*_db, sql);
        if (!normalized.empty()) {
            query.bind(1, SearchPattern(normalized));
        }
        deleted = query.exec();
        _db->exec("DELETE FROM skip_delete_excluded");
        transaction.commit();
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("HashListDatabase:DeleteMatching " << e.what(), e.getErrorCode(), {});
        return { false, 0 };
    }
    if (deleted > 0) {
        _dirty = true;
    }
    return { true, deleted };
}

bool HashListDatabase::HasChangedSinceLoad() const {
    std::lock_guard<std::mutex> lock(_mutex);
    return _dirty || CurrentDataVersionLocked() != _loaded_data_version;
}

void HashListDatabase::MarkLoaded() {
    std::lock_guard<std::mutex> lock(_mutex);
    _dirty = false;
    _loaded_data_version = CurrentDataVersionLocked();
}
