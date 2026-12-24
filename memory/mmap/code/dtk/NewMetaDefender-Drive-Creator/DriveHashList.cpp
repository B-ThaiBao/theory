#include "DriveHashList.h"

#include "WhitelistCsv.h"
#include "Logging.h"
#include "utils.h"

#include <SQLiteCpp/SQLiteCpp.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <unordered_map>
#include <vector>

namespace fs = std::filesystem;

namespace DriveHashList {

namespace {

// The backend's CHECK, expressed once: hex only, and a length its hash_type agrees with.
std::string HashTypeFor(const std::string &hash) {
    if (hash.empty() || hash.find_first_not_of("0123456789abcdef") != std::string::npos) {
        return {};
    }
    switch (hash.size()) {
        case 32: return "md5";
        case 40: return "sha1";
        case 64: return "sha256";
        default: return {};
    }
}

std::string ToLower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}

std::string ToUpper(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
        [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return value;
}

std::string DatabasePath(const std::string &dos_drive) {
    return Utils::DriveRelativePath(dos_drive, fs::path(kRelativePath)).string();
}

/* Open the drive's list for reading or writing, or say why not.
 *
 * Never OPEN_CREATE: a missing hashes.db3 is made whole by CreateEmptyDatabase or by MDD on boot, and a zero-byte file left by
 * this process is worse than no file at all. The schema check is the other half of the same rule --
 * this build knows the column set of exactly one version and must not guess at another. */
bool OpenDrive(const std::string &dos_drive, int flags, std::unique_ptr<SQLite::Database> &out,
        bool &absent, std::string &error) {
    absent = false;
    const auto path = DatabasePath(dos_drive);
    std::error_code ec;
    if (!fs::exists(path, ec)) {
        absent = true;
        error = "the drive has no Skip by Hash database yet";
        return false;
    }
    try {
        out = std::make_unique<SQLite::Database>(path, flags);
        const int version = out->execAndGet("PRAGMA user_version").getInt();
        if (version != kSupportedSchemaVersion) {
            absent = true;
            error = simple_format("the drive's Skip by Hash database is schema v%, this build handles v%",
                version, kSupportedSchemaVersion);
            out.reset();
            return false;
        }
        if (!out->tableExists("hash_list")) {
            absent = true;
            error = "the drive's Skip by Hash database has no hash_list table";
            out.reset();
            return false;
        }
    } catch (const std::exception &e) {
        out.reset();
        error = e.what();
        return false;
    }
    return true;
}

/* Leave no hashes.db3-wal behind. The drive is about to be unplugged, and a sidecar the boot does
 * not fold back in has already cost one device its entire list. */
void Checkpoint(SQLite::Database &db) {
    try {
        db.exec("PRAGMA wal_checkpoint(TRUNCATE)");
    } catch (const std::exception &e) {
        logWrite(LogLevel::error, 0, "[DriveHashList] could not checkpoint the write-ahead log", e.what());
    }
}

// FD-8646: verbatim from mdd-drive-backend HashList/HashListDatabase.cpp (kCreateHashListSql, the same text 4.4.9-4.4.12),
// as SMC's OCM/SkipByHash.cpp copies it: MDD keeps a table at user_version 2 without checking its shape.
constexpr char kCreateTableSql[] = R"SQL(
        CREATE TABLE hash_list(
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
constexpr char kCreateIndexSql[] = "CREATE INDEX IF NOT EXISTS idx_hash_list_updated_at ON hash_list(updated_at DESC, hash)";

constexpr std::array kSidecarSuffixes{ "-journal", "-wal", "-shm" };

/* FD-8791: a sidecar beside a MISSING (or empty) hashes.db3 holds nothing SQLite will ever restore. A rollback journal
 * holds the pages a transaction overwrote, to put back into the database it came from; with no database, SQLite takes it
 * for the remnant of a deleted one and deletes it on the next open (pager.c, hasHotJournal: "If the database is zero pages
 * in size ... the journal file can be deleted"), and likewise deletes a -wal beside an empty database
 * (pagerOpenWalIfPresent). MDD's open on boot would do exactly that, so refusing to create the database protected nothing:
 * it only left the drive without a list. The sidecars are moved aside -- renamed, not deleted, so their bytes stay on the
 * drive for whoever wants to look -- under a name SQLite does not look for, and the database is created. False, and the
 * database is not created, when one cannot be checked or moved. */
bool MoveOrphanedSidecarsAside(const std::string &path, std::string &error) {
    std::time_t now = std::time(nullptr);
    std::tm utc{};
    gmtime_s(&utc, &now);
    std::ostringstream stamp;
    stamp << std::put_time(&utc, "%Y%m%dT%H%M%SZ");
    for (const char *suffix : kSidecarSuffixes) {
        const std::string sidecar = path + suffix;
        std::error_code ec;
        if (!fs::exists(sidecar, ec)) {
            if (!ec)
                continue;
            error = std::string("a ") + (suffix + 1) + " file beside it could not be checked";
            return false;
        }
        std::string aside = sidecar + ".orphaned-" + stamp.str();
        for (int n = 2; fs::exists(aside, ec) && n < 100; ++n) {
            aside = sidecar + ".orphaned-" + stamp.str() + "-" + std::to_string(n);
        }
        fs::rename(sidecar, aside, ec);
        if (ec) {
            // The OS text is in the system code page: logged, kept out of the message the UI shows.
            logWrite(LogLevel::warn, 0, "[DriveHashList] could not move an orphaned sidecar aside: " + ec.message(),
                json11::Json::object({ { "from", sidecar }, { "to", aside } }));
            error = std::string("a ") + (suffix + 1) + " file beside it, which no database can be recovered from, could not be moved aside";
            return false;
        }
        logWrite(LogLevel::warn, 0, "[DriveHashList] hashes.db3 was missing but its sidecar was not: SQLite would delete it on the "
            "next open, as it belongs to no database. Moved aside, and the database is created.",
            json11::Json::object({ { "from", sidecar }, { "to", aside } }));
    }
    return true;
}

void RemoveWithSidecars(const std::string &path) {
    std::error_code ec;
    fs::remove(path, ec);
    for (const char *suffix : kSidecarSuffixes) {
        fs::remove(path + suffix, ec);
    }
}

bool CanCreateDatabase(const std::string &drive_version) {
    return !drive_version.empty() && Utils::IsNewer(drive_version, kMinDriveVersionForDatabase, true);
}

// Built whole beside the drive's path and moved over it, so the drive never holds a half-made database.
bool CreateEmptyDatabase(const std::string &dos_drive, std::string &error) {
    const std::string path = DatabasePath(dos_drive);
    if (!MoveOrphanedSidecarsAside(path, error)) {
        return false;
    }
    const std::string staging = path + ".part";
    RemoveWithSidecars(staging); // a hot journal from a staging cut short would be rolled back into this one
    try {
        SQLite::Database db(staging, SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
        db.exec("PRAGMA journal_mode=DELETE");
        SQLite::Transaction transaction(db);
        db.exec(kCreateTableSql);
        db.exec(kCreateIndexSql);
        db.exec("PRAGMA user_version = " + std::to_string(kSupportedSchemaVersion));
        transaction.commit();
    } catch (const std::exception &e) {
        error = e.what();
        RemoveWithSidecars(staging);
        return false;
    }
    std::string reason;
    if (!Utils::PublishFile(staging, path, &reason)) {
        // The OS text is in the system code page: logged, kept out of the message the UI shows.
        logWrite(LogLevel::info, 0, "[DriveHashList] the new database could not be moved into place: " + reason, nullptr);
        error = "the new database could not be moved into place";
        RemoveWithSidecars(staging);
        return false;
    }
    return true;
}

} // namespace

std::string HashDatabasePath(const std::string &dos_drive) {
    return DatabasePath(dos_drive);
}

bool HoldsNoHashDatabase(const std::string &dos_drive) {
    std::error_code ec;
    const std::filesystem::path db_path(HashDatabasePath(dos_drive));
    if (db_path.empty() || !std::filesystem::is_directory(db_path.parent_path(), ec) || ec) {
        return false; // no drive, or not one this can see: not "no list"
    }
    if (!std::filesystem::exists(db_path, ec)) {
        return !ec;
    }
    const auto size = std::filesystem::file_size(db_path, ec);
    return !ec && size == 0;
}

ReadResult ReadRows(const std::string &dos_drive) {
    ReadResult result;
    std::unique_ptr<SQLite::Database> db;
    if (!OpenDrive(dos_drive, SQLite::OPEN_READONLY, db, result.absent, result.error)) {
        logWrite(LogLevel::info, 0, "[DriveHashList] not reading the drive's list: " + result.error, nullptr);
        return result;
    }

    try {
        SQLite::Statement query(*db,
            "SELECT hash_type, hash, file_name, reason, action, updated_at FROM hash_list");
        while (query.executeStep()) {
            const std::string hash_type = query.getColumn(0).getString();
            const std::string hash = query.getColumn(1).getString();
            const auto updated_at = static_cast<int64_t>(query.getColumn(5).getInt64());
            result.rows.push_back(json11::Json::object{
                { "id", hash_type + ":" + hash },
                { "action", query.getColumn(4).getString() },
                { "file_name", query.getColumn(2).getString() },
                { "skip_reason", query.getColumn(3).getString() },
                // Uppercase on the wire, lowercase in the table -- presentation only, and every
                // match on both sides is case-insensitive. Mirrors the backend's SkipByHashRow.
                { "hash", ToUpper(hash) },
                // The table keeps seconds; the slot carries milliseconds.
                { "date_added", static_cast<double>(updated_at) * 1000.0 },
            });
        }
    } catch (const std::exception &e) {
        result.rows.clear();
        result.error = e.what();
        logWrite(LogLevel::error, 0, "[DriveHashList] failed to read the drive's list", e.what());
        return result;
    }

    result.ok = true;
    logWrite(LogLevel::info, 0, "[DriveHashList] read the drive's list",
        json11::Json::object({ { "rows", static_cast<int>(result.rows.size()) } }));
    return result;
}

MirrorResult MirrorRows(const std::string &dos_drive, const json11::Json::array &rows,
        const std::unordered_set<std::string> &exempt, size_t max_entries, const std::string &drive_version) {
    MirrorResult result;
    if (CanCreateDatabase(drive_version) && HoldsNoHashDatabase(dos_drive)) {
        std::string create_error;
        if (!CreateEmptyDatabase(dos_drive, create_error)) {
            result.absent = true; // still no list database, as before this call
            result.error = "the drive has no Skip by Hash database yet, and one could not be created: " + create_error;
            logWrite(LogLevel::info, 0, "[DriveHashList] not mirroring onto the drive: " + result.error, nullptr);
            return result;
        }
        logWrite(LogLevel::info, 0, "[DriveHashList] the drive had no Skip by Hash database yet: created an empty one at schema v2",
            json11::Json::object({ { "drive_version", drive_version } }));
    }
    std::unique_ptr<SQLite::Database> db;
    if (!OpenDrive(dos_drive, SQLite::OPEN_READWRITE, db, result.absent, result.error)) {
        logWrite(LogLevel::info, 0, "[DriveHashList] not mirroring onto the drive: " + result.error, nullptr);
        return result;
    }

    // Validate everything up front, so a row this schema refuses costs only itself.
    struct Entry {
        std::string hash_type, hash, file_name, reason, action;
        int64_t updated_at{ 0 };
    };
    std::vector<Entry> entries;
    std::unordered_set<std::string> cm_hashes;
    entries.reserve(rows.size());
    for (const auto &row : rows) {
        // Rows past the ceiling are dropped AND not counted as CM's, so the delete pass removes
        // any this drive already held -- the list ends at the bound rather than straddling it.
        if (max_entries != kNoMaxEntries && entries.size() >= max_entries) {
            ++result.dropped;
            continue;
        }
        Entry entry;
        entry.hash = ToLower(row["hash"].string_value());
        entry.hash_type = HashTypeFor(entry.hash);
        entry.file_name = row["file_name"].string_value();
        entry.reason = row["skip_reason"].string_value();
        entry.action = row["action"].string_value();
        entry.updated_at = static_cast<int64_t>(row["date_added"].number_value() / 1000.0);
        if (entry.reason.size() > kMaxReason) {
            entry.reason.resize(kMaxReason);
        }
        /* Counted as CM's even though it is dropped: CM does have this hash, this end just cannot
         * store it, so it must not then be deleted as a row CM does not have. Same reasoning as the
         * backend's ApplySkipByHashFromCm. */
        if (!entry.hash.empty()) {
            cm_hashes.insert(entry.hash);
        }
        if (entry.hash_type.empty() || (entry.action != kActionSafe && entry.action != kActionUnsafe)) {
            ++result.malformed;
            continue;
        }
        entries.push_back(std::move(entry));
    }

    try {
        SQLite::Transaction transaction(*db);

        /* 'ui' always wins in the backend's precedence rules and CM rows are 'ui', so the only
         * conditional left is file_name: the Add Hash modal sends "", and a row already carrying a
         * name from a scan report or a provisioned allowlist must keep it. */
        SQLite::Statement upsert(*db,
            "INSERT INTO hash_list(hash_type, hash, file_name, reason, source, action, updated_at) "
            "VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7) "
            "ON CONFLICT(hash_type, hash) DO UPDATE SET "
            "file_name = CASE WHEN excluded.file_name <> '' THEN excluded.file_name ELSE hash_list.file_name END, "
            "reason = excluded.reason, source = excluded.source, "
            "action = excluded.action, updated_at = excluded.updated_at");
        for (const auto &entry : entries) {
            upsert.reset();
            upsert.bind(1, entry.hash_type);
            upsert.bind(2, entry.hash);
            upsert.bind(3, entry.file_name);
            upsert.bind(4, entry.reason);
            upsert.bind(5, std::string(kSourceUi));
            upsert.bind(6, entry.action);
            upsert.bind(7, static_cast<long long>(entry.updated_at));
            upsert.exec();
            ++result.upserted;
        }

        // The delete pass, computed here rather than in SQL so the exemption is visible.
        std::vector<std::pair<std::string, std::string>> doomed;
        {
            SQLite::Statement local(*db, "SELECT hash_type, hash FROM hash_list");
            while (local.executeStep()) {
                const std::string hash_type = local.getColumn(0).getString();
                const std::string hash = ToLower(local.getColumn(1).getString());
                if (cm_hashes.count(hash) != 0) {
                    continue;
                }
                if (exempt.count(hash) != 0) {
                    ++result.exempted;
                    continue;
                }
                doomed.emplace_back(hash_type, hash);
            }
        }
        SQLite::Statement remove(*db, "DELETE FROM hash_list WHERE hash_type = ?1 AND hash = ?2");
        for (const auto &[hash_type, hash] : doomed) {
            remove.reset();
            remove.bind(1, hash_type);
            remove.bind(2, hash);
            remove.exec();
            ++result.deleted;
        }

        transaction.commit();
    } catch (const std::exception &e) {
        // The transaction rolls back in its destructor, so the drive is untouched.
        result.upserted = result.deleted = result.exempted = 0;
        result.error = e.what();
        logWrite(LogLevel::error, 0, "[DriveHashList] mirror refused, the drive's list is unchanged", e.what());
        Checkpoint(*db);
        return result;
    }

    Checkpoint(*db);
    result.ok = true;
    logWrite(LogLevel::info, 0, "[DriveHashList] mirrored CM's list onto the drive",
        json11::Json::object({ { "upserted", static_cast<int>(result.upserted) },
            { "deleted", static_cast<int>(result.deleted) },
            { "exempted", static_cast<int>(result.exempted) },
            { "malformed", static_cast<int>(result.malformed) },
            { "dropped", static_cast<int>(result.dropped) } }));
    return result;
}

std::unordered_set<std::string> ProvisionedHashes(const std::string &dos_drive) {
    std::unordered_set<std::string> hashes;
    const auto path = Utils::DriveRelativePath(dos_drive, fs::path("settings") / "whitelist.csv");
    std::error_code ec;
    if (!fs::exists(path, ec)) {
        return hashes;
    }
    std::ifstream file(path, std::ios::binary);
    if (!file.is_open()) {
        logWrite(LogLevel::info, 0, "[DriveHashList] provisioned allowlist present but unreadable; not exempting any hash", nullptr);
        return hashes;
    }
    std::stringstream buffer;
    buffer << file.rdbuf();
    // The same validator that wrote the file, so what is exempted is exactly what was provisioned.
    const auto parsed = WhitelistCsv::Validate(buffer.str());
    if (!parsed.Succeeded()) {
        logWrite(LogLevel::info, 0, "[DriveHashList] provisioned allowlist did not validate; not exempting any hash",
            json11::Json::object({ { "error", parsed.error } }));
        return hashes;
    }
    for (const auto &row : parsed.rows) {
        hashes.insert(ToLower(row.hash));
    }
    return hashes;
}

} // namespace DriveHashList
