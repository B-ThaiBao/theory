#include "database.h"
#include "../../xplat/3rdparty/Simple-Web-Server/crypto.hpp"
#include "../../xplat/utils/Sha256Key.h" // hash_util::sha256HexToBytes -- hashes.hash is a 32-byte BLOB
#include "../DeviceLayout.h"
#include "../Encryption/Encryption.h"
#include "../ResourceMonitor.h"
#include "../WorkFlow.h"
#include "SQLiteCpp/VariadicBind.h"
#include <fcntl.h> // FsyncDatabase
#include <openssl/rand.h>
#include <unistd.h>
#include <algorithm> // std::max, clamping the system-skipped subtraction
#include <ctime>
#include <string_view>

enum class DeviceStatusCode {
    UnsafeDevice,
    PotentialVulnerabilities,
    Warning,
    NoThreatsFound
};

inline constexpr std::string_view toString(DeviceStatusCode code) {
    switch (code) {
        case DeviceStatusCode::UnsafeDevice:
            return "Unsafe Device";
        case DeviceStatusCode::PotentialVulnerabilities:
            return "Potential Vulnerabilities";
        case DeviceStatusCode::Warning:
            return "Warning";
        case DeviceStatusCode::NoThreatsFound:
            return "No Threats Found";
    }
    return "Unknown";
}

DatabaseModel::DatabaseModel() :
        _db(nullptr) {}

void DatabaseModel::ReleaseCachedStatements() {
    _stmtInsertFiles.Release();
    _stmtInsertCleanFiles.Release();
    _stmtInsertDlp.Release();
    _stmtInsertVuln.Release();
}

void DatabaseModel::SetInsertBatching(int maxRows) {
    std::lock_guard<std::mutex> guard(_lockDatabaseTransaction);
    FlushInsertsLocked();
    _insertBatch.Configure(maxRows);
}

void DatabaseModel::FlushInsertsLocked() const {
    if (!_insertBatch.IsOpen()) {
        return;
    }
    try {
        _insertBatch.Flush();
    } catch (const SQLite::Exception &e) {
        // The batch is already closed and rolled back by InsertBatch::Flush, so
        // the rows are gone. Log loudly: this is data loss, unlike the
        // per-statement failures the insert helpers swallow.
        alwaysLogAsError("Database:FlushInserts failed, batched rows rolled back. Exception:" << e.what(), e.getErrorCode(), {});
    }
}

void DatabaseModel::FlushInserts() const {
    std::lock_guard<std::mutex> guard(_lockDatabaseTransaction);
    FlushInsertsLocked();
}

DatabaseModel::~DatabaseModel() {
    alwaysLogAsInfo("DatabaseModel::~DatabaseModel called", 0, {});
    if (_db) {
        // Commit first: ~Transaction would otherwise ROLLBACK and silently drop
        // every row batched since the last flush.
        FlushInsertsLocked();
        // Before the delete, not after: the cached statements are members of this
        // class, so they would otherwise be destroyed after this body runs and
        // sqlite3_close() would already have failed with SQLITE_BUSY.
        ReleaseCachedStatements();
        delete _db;
        _db = nullptr;
    } else {
        // No connection to commit against; drop the transaction object so it does
        // not outlive _db and try to ROLLBACK on a dangling handle.
        _insertBatch.Abandon();
    }
}

// Combined fileresult sections into one json object. For central management
// ```json
// {
//   "allowed": {
//     "filename1" : {},
//     "filename2" : {},
//     },
//   "blocked": {
//     "filename3" : {}
//   },
//   "infected": {
//     "filename4" : {}
//   },
//   "vulnerable": {
//     "filename5" : {}
//   },
//   "dlp": {
//     "filename6" : {}
//   }
// }
// ```
json11::Json DatabaseModel::FullScanResults(std::string uuid, bool include_allowed) const {
    logMessage("Getting full scan results");

    // Limiting to 250 results of each for now. Will paginate later but full results are crashing UI.
    auto vulnerable = FileResults(uuid, FileSection::VULNERABLE, 250);
    auto infected = FileResults(uuid, FileSection::INFECTED, 250);
    auto dlp = FileResults(uuid, FileSection::DLP, 250);
    auto skipped = FileResults(uuid, FileSection::SKIPPED, 250);
    auto coo = FileResults(uuid, FileSection::COO, 250);
    auto workflow = GetWorkflow(uuid);
    bool rerun = (Utils::GetDeviceId() == workflow["system_serial_number"].string_value());
    auto scan_results_settings = GetScanResultsSettings(uuid).object_items();

    if (!workflow["id"].string_value().empty()) { // FD-1533: rename/delete wf => only change in UI, no change in rpt file
        std::string profile_id = workflow["id"].string_value();
        auto maybeWorkflow = ScannedWorkFlow::Instance().GetProfile(profile_id);
        if (!maybeWorkflow.has_value()) {
            rerun = false;
        }
    }
    auto bootsector_result = GetBootsectorResults().object_items();
    json11::Json::object infected_bootsector;
    for (const auto &[device, result] : bootsector_result) {
        auto result_i = result["scan_results"]["scan_all_result_i"].int_value();
        if (Utils::is_infected(result_i)) {
            infected_bootsector.insert({ device, result });
        }
    }

    auto scan = GetScanById(uuid);
    auto start_time = scan["start_time"].int_value();
    auto stop_time = scan["stop_time"].int_value();
    auto baseline_stop_time = scan["baseline_stop_time"].int_value();
    auto paths = scan["paths"].array_items();
    auto disks = scan["disks"].array_items();
    const auto totals = FileTotals(uuid);
    auto allowed_total = totals.allowed;
    auto blocked_total = totals.blocked;
    auto infected_total = totals.infected;
    auto vulnerable_total = totals.vulnerable;
    auto dlp_total = totals.dlp;
    auto coo_total = totals.coo;
    auto files_total = totals.files;
    auto skipped_total = totals.skipped;
    auto infected_bootsector_total = static_cast<int>(infected_bootsector.size());
    auto clean_file_total = totals.clean;
    auto device_info = scan["device_info"];
    auto deployment_id = Utils::GetDeploymentId();
    auto canceled = (scan["canceled"].int_value() == 1);
    auto engine_status = scan["engine_status"].array_items();
    auto final_verdict = scan["final_verdict"].string_value();
    /* Whether any of these was turned OFF, i.e. whether the verdict was reached with an exception
     * in force -- which the report says out loud.
     *
     * FD-5530 deliberately leaves `operator_skipped_files` out. It ships OFF, so including it
     * would put the "exceptions in force" note on every report on a default unit, which is the
     * opposite of what the note is for. It belongs here only if its default ever becomes true. */
    auto scan_results_settings_changed = scan_results_settings.count("bios_vulnerabilities") &&
            scan_results_settings.count("cancelled_scans") &&
            scan_results_settings.count("skipped_files") &&
            (!scan_results_settings["bios_vulnerabilities"].bool_value() ||
                    !scan_results_settings["cancelled_scans"].bool_value() ||
                    !scan_results_settings["skipped_files"].bool_value());
    auto scan_mode = scan["scan_mode"].string_value();
    auto path_information = scan["path_information"].array_items();
    auto workflow_infos = json11::Json::object{
        { "id", workflow["id"] },
        { "name", workflow["name"] }
    };

    for (int i = 0; i != paths.size(); ++i) {
        auto folderpath = paths[i].string_value();
        for (auto disk : disks) {
            auto mountpoint = Filesystem::EnsurePathEnding(disk["mountpoint"].string_value());
            auto label = disk["label"].string_value();
            auto pos = folderpath.find(mountpoint);
            if (pos == 0 && !mountpoint.empty() && !label.empty()) {
                paths[i] = folderpath.replace(pos, mountpoint.length() - 1, label);
                json11::Json::object result(paths[i].object_items());
                break;
            }
        }
    }
    auto results = json11::Json::object{
        { "skipped", skipped },
        { "vulnerable", vulnerable },
        { "infected", infected },
        { "dlp", dlp },
        { "coo", coo },
        { "uuid", uuid },
        { "start_time", start_time },
        { "stop_time", stop_time },
        { "baseline_stop_time", baseline_stop_time },
        { "paths", paths },
        { "allowed_total", allowed_total },
        { "blocked_total", blocked_total },
        { "infected_total", infected_total },
        { "quarantined_total", totals.quarantined },
        { "dlp_total", dlp_total },
        { "vulnerable_total", vulnerable_total },
        { "coo_total", coo_total },
        { "files_total", files_total },
        { "skipped_total", skipped_total },
        { "infected_bootsector_total", infected_bootsector_total },
        { "clean_file_total", clean_file_total },
        { "device_info", device_info },
        { "deployment_id", deployment_id },
        { "workflow", workflow_infos },
        { "rerun", rerun },
        { "canceled", canceled },
        { "engine_status", engine_status },
        { "final_verdict", final_verdict },
        { "scan_results_settings_changed", scan_results_settings_changed },
        { "scan_mode", scan_mode },
        { "infected_bootsector", infected_bootsector },
        { "path_information", path_information }
    };

    if (include_allowed) {
        auto allowed = FileResults(uuid, FileSection::ALLOWED);
        results["allowed"] = allowed;
    }

    if (results.empty()) {
        logWrite(LogLevel::warn, 0, "scan results are empty", {});
    }
    return results;
}

json11::Json DatabaseModel::BriefScanResults(std::string uuid, bool include_allowed) const {
    auto workflow = GetWorkflow(uuid);
    auto scan = GetScanById(uuid);
    auto start_time = scan["start_time"].int_value();
    auto stop_time = scan["stop_time"].int_value();

    auto bootsector_result = GetBootsectorResults().object_items();
    json11::Json::object infected_bootsector;
    for (const auto &[device, result] : bootsector_result) {
        auto result_i = result["scan_results"]["scan_all_result_i"].int_value();
        if (Utils::is_infected(result_i)) {
            infected_bootsector.insert({ device, result });
        }
    }
    auto device_info = scan["device_info"];

    // FD-6065: counted from the report tables, not the `scans` row -- see IDatabase.h.
    const auto totals = FileTotals(uuid);
    auto allowed_total = totals.allowed;
    auto blocked_total = totals.blocked;
    auto vulnerable_total = totals.vulnerable;
    auto dlp_total = totals.dlp;
    auto coo_total = totals.coo;
    auto files_total = totals.files;
    auto skipped_total = totals.skipped;
    auto boot_sector_infected_total = static_cast<int>(infected_bootsector.size());
    auto infected_total = totals.infected;
    auto clean_file_total = totals.clean;
    // FD-6065: GetAllNOTCleanFiles counts `files` rows; the skipped boot sectors are reported
    // in the Skipped section alongside them, so they belong in this total too.
    auto not_clean_total = GetAllNOTCleanFiles() + totals.skipped_boot_sector;

    auto final_verdict = scan["final_verdict"].string_value();
    auto scan_mode = scan["scan_mode"].string_value();
    auto workflow_infos = json11::Json::object{
        { "id", workflow["id"] },
        { "name", workflow["name"] }
    };
    auto results = json11::Json::object{
        { "brand_name", device_info["brand_name"].string_value() },
        { "mac", device_info["mac"].string_value() },
        { "serial_number", device_info["serial_number"].string_value() },
        { "scan_start_time", start_time },
        { "scan_stop_time", stop_time },
        { "allowed_total", allowed_total },
        { "blocked_total", blocked_total },
        { "infected_total", infected_total },
        { "quarantined_total", totals.quarantined },
        { "dlp_total", dlp_total },
        { "vulnerable_total", vulnerable_total },
        { "coo_total", coo_total },
        { "files_total", files_total },
        { "skipped_total", skipped_total },
        { "boot_sector_infected_total", boot_sector_infected_total },
        { "clean_file_total", clean_file_total },
        { "not_clean_total", not_clean_total },
        { "final_verdict", final_verdict },
        { "scan_mode", scan_mode },
        { "workflow", workflow_infos }
    };
    return results;
}

std::string DatabaseModel::FileSelector(FileSection fs, int resultLimit, int position) const {
    string query_string;

    if (fs == FileSection::ALLOWED) {
        query_string += " AND result='Allowed'";
    } else if (fs == FileSection::BLOCKED) {
        query_string += " AND result='Blocked'";
    } else if (fs == FileSection::VULNERABLE) {
        query_string += " AND vulnerable=1";
    } else if (fs == FileSection::INFECTED) {
        query_string += " AND infected=1";
    } else if (fs == FileSection::DLP) {
        query_string += " AND dlp=1";
    } else if (fs == FileSection::COO) {
        query_string += " AND coo=1";
    } else if (fs == FileSection::SKIPPED) {
        query_string += " AND result ='Skipped'";
    }

    if (resultLimit > 0) {
        query_string += simple_format(" LIMIT %", resultLimit);
    }

    if (position >= 0) {
        query_string += simple_format(" OFFSET %", position);
    }

    return query_string;
}

json11::Json::object DatabaseModel::FileResults(std::string uuid, FileSection fs, int resultLimit) const {
    auto selector = FileSelector(fs, resultLimit);
    auto q = simple_format("SELECT filename, json FROM files WHERE uuid = ?1 %", selector);
    alwaysLogAsTrace("FileResults", 0, q);

    try {
        SQLite::Statement query(*_db, q);
        SQLite::bind(query, uuid);

        json11::Json::object result;
        while (query.executeStep()) {
            auto filename = query.getColumn(0).getString();
            auto json_string = query.getColumn(1).getString();
            auto json = JsonParse(json_string);
            result.insert({ filename, json });
        }

        // FD-6065: a boot sector that could not be scanned belongs in the Skipped section but has
        // no row in `files`, so it has to be merged in here too -- otherwise this map holds one
        // entry fewer than skipped_total claims.
        if (fs == FileSection::SKIPPED) {
            for (const auto &[device, boot_sector] : SkippedBootSectorResults()) {
                result.insert({ device, boot_sector });
            }
        }

        return result;
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), uuid);
        return {};
    }

    // never reached
}

bool DatabaseModel::DoesFileExist(std::string uuid, std::string filename) const {
    auto q = "SELECT count(*) from files WHERE filename = \"?1\" AND uuid = \"?2\"";

    try {
        SQLite::Statement query(*_db, q);
        SQLite::bind(query, filename, uuid);

        if (!query.executeStep())
            return false;

        int count = query.getColumn(0);
        return count >= 1;
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), (Json::object{ { filename, uuid } }));
        return {};
    }
}

json11::Json DatabaseModel::GetFileOverallResult(std::string uuid, std::string filename) const {
    auto q = "SELECT * from files WHERE filename = ?1 AND uuid = ?2";

    try {
        SQLite::Statement query(*_db, q);
        SQLite::bind(query, filename, uuid);

        if (!query.executeStep()) {
            alwaysLogAsError(simple_format("Could not get data of: %, query: %", filename, q), 0, "");
            return {};
        }

        json11::Json::object result;
        result["result"] = query.getColumn("result").getString();
        result["infected"] = query.getColumn("infected").getInt();
        result["vuln"] = query.getColumn("vulnerable").getInt();
        result["dlp"] = query.getColumn("dlp").getInt();
        result["coo"] = query.getColumn("coo").getInt();

        return json11::Json(result);
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), (Json::object{ { filename, uuid } }));
        return {};
    }
}

json11::Json DatabaseModel::GetFileInfo(std::string uuid, std::string filename) const {
    auto q = "SELECT json from files WHERE filename = ?1 AND uuid = ?2";

    try {
        SQLite::Statement query(*_db, q);
        SQLite::bind(query, filename, uuid);

        if (!query.executeStep()) {
            alwaysLogAsError(simple_format("Could not get data of: %, query: %", filename, q), 0, "");
            return {};
        }

        auto json_string = query.getColumn("json").getString();
        auto result = JsonParse(json_string).object_items();
        //return result["file_info"].object_items();
        return result;
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), (Json::object{ { filename, uuid } }));
        return {};
    }
}

json11::Json DatabaseModel::GetCleanFileInfo(std::string filename) const {
    auto q = "SELECT json from clean_files WHERE filepath = ?1";

    try {
        SQLite::Statement query(*_db, q);
        SQLite::bind(query, filename);

        if (!query.executeStep()) {
            alwaysLogAsError(simple_format("Could not get data of: %, query: %", filename, q), 0, "");
            return {};
        }

        auto json_string = query.getColumn("json").getString();
        auto result = JsonParse(json_string).object_items();
        return result;
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), filename);
        return {};
    }
}

json11::Json DatabaseModel::GetBootSectorInfo(std::string block_device) const {
    auto q = "SELECT result from bootsector WHERE block_device = ?1";

    try {
        SQLite::Statement query(*_db, q);
        SQLite::bind(query, block_device);

        if (!query.executeStep()) {
            alwaysLogAsError(simple_format("Could not get data of: %, query: %", block_device, q), 0, "");
            return {};
        }

        auto json_string = query.getColumn("result").getString();
        auto result = JsonParse(json_string).object_items();
        return result;
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), block_device);
        return {};
    }
}

int DatabaseModel::BootSectorInfectedTotal() const {
    auto q = simple_format(R"END(SELECT count(*) FROM bootsector where (json_extract(result, '$.scan_results.scan_all_result_i') == 1) or (json_extract(result, '$.scan_results.scan_all_result_i') == 22))END");
    try {
        SQLite::Statement query(*_db, q);

        if (!query.executeStep()) {
            alwaysLogAsError(simple_format("Could not get infected boot sector"), 0, q);
            return {};
        }

        return query.getColumn(0).getInt();
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
        return 0;
    }
}

json11::Json DatabaseModel::GetCleanFileHash(std::string filepath) const {
    auto q = "SELECT json_extract(json, '$.file_info.file_size') as file_size, json_extract(json, '$.file_info.md5') as md5, json_extract(json, '$.file_info.sha1') as sha1, json_extract(json, '$.file_info.sha256') as sha256 from clean_files WHERE filepath = ?1";

    try {
        SQLite::Statement query(*_db, q);
        SQLite::bind(query, filepath);

        if (!query.executeStep()) {
            alwaysLogAsError(simple_format("Could not get data of: %, query: %", filepath, q), 0, "");
            return {};
        }

        auto file_size = query.getColumn("file_size").getDouble();
        auto md5 = query.getColumn("md5").getString();
        auto sha1 = query.getColumn("sha1").getString();
        auto sha256 = query.getColumn("sha256").getString();
        return json11::Json::object{ { "file_size", file_size }, { "md5", md5 }, { "sha1", sha1 }, { "sha256", sha256 } };
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), filepath);
        return {};
    }
}

json11::Json DatabaseModel::GetNOTCleanFileHash(std::string filepath) const {
    auto q = "SELECT json_extract(json, '$.file_info.file_size') as file_size, json_extract(json, '$.file_info.md5') as md5, json_extract(json, '$.file_info.sha1') as sha1, json_extract(json, '$.file_info.sha256') as sha256, result, infected, vulnerable, dlp, coo from files WHERE filename = ?1";

    try {
        SQLite::Statement query(*_db, q);
        SQLite::bind(query, filepath);

        if (!query.executeStep()) {
            alwaysLogAsError(simple_format("Could not get data of: %, query: %", filepath, q), 0, "");
            return {};
        }

        auto file_size = query.getColumn("file_size").getDouble();
        auto md5 = query.getColumn("md5").getString();
        auto sha1 = query.getColumn("sha1").getString();
        auto sha256 = query.getColumn("sha256").getString();
        auto result = query.getColumn("result").getString();
        auto infected = query.getColumn("infected").getInt();
        auto vulnerable = query.getColumn("vulnerable").getInt();
        auto dlp = query.getColumn("dlp").getInt();
        auto coo = query.getColumn("coo").getInt();
        return json11::Json::object{ { "file_size", file_size }, { "md5", md5 }, { "sha1", sha1 }, { "sha256", sha256 }, { "result", result }, { "infected", infected }, { "vulnerable", vulnerable }, { "dlp", dlp }, { "coo", coo } };
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), filepath);
        return {};
    }
}

bool DatabaseModel::ShouldIncludeVuln(std::string vulnSeverity) const {
    return false;
}

void DatabaseModel::SplitFileToVuln(std::string uuid, json11::Json::array vulnerabilities) {
    std::lock_guard<std::mutex> guard(_lockDatabaseTransaction);
    // Joins the shared batch. InsertVuln below deliberately has no transaction
    // and no lock of its own -- this scope owns both.
    _insertBatch.Begin(*_db);
    try {
        db_detail::SavePoint savepoint(*_db);
        int rows = 0;
        for (const auto &vuln : vulnerabilities) {
            auto cve = vuln["details"]["cve"].string_value();
            auto severity = vuln["severity"].string_value();

            if (!DoesVulnExist(cve)) { // Stop logging exception when InsertVuln
                InsertVuln(uuid, cve, vuln);
                ++rows;
            }
        }
        savepoint.Release();
        _insertBatch.Account(rows);
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:SplitFileToVuln Exception:" << e.what(), e.getErrorCode(), uuid);
    }
    if (_insertBatch.Full()) {
        FlushInsertsLocked();
    }
}

void DatabaseModel::SplitFileToDlp(std::string scan_uuid, const json11::Json &obj_root) {
    std::lock_guard<std::mutex> guard(_lockDatabaseTransaction);
    _insertBatch.Begin(*_db);
    try {
        db_detail::SavePoint savepoint(*_db);
        int rows = 0;
        for (const auto &dlp : obj_root.array_items()) {
            InsertDlp(scan_uuid,
                    dlp["dlp_uuid"].string_value(),
                    dlp["dlp_type_key_name"].string_value(),
                    dlp["certainty_score"].number_value(),
                    dlp["dlp_hit_entry"]);
            ++rows;
        }
        savepoint.Release();
        _insertBatch.Account(rows);
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:SplitFileToDlp Exception:" << e.what(), e.getErrorCode(), scan_uuid);
    }
    if (_insertBatch.Full()) {
        FlushInsertsLocked();
    }
}

void DatabaseModel::InsertFiles(std::string uuid, const json11::Json &items) {
    logMessage("Inserting files");

    if (items.object_items().empty()) {
        return;
    }

    string filename;
    Json scan_info;
    int rows = 0;

    try {
        std::lock_guard<std::mutex> guard(_lockDatabaseTransaction);
        // Join the shared deferred transaction instead of committing per call,
        // with a SAVEPOINT so a bad row still backs out only this call.
        _insertBatch.Begin(*_db);
        db_detail::SavePoint savepoint(*_db);
        // Reused across calls rather than prepared here: callers pass one file at
        // a time, so a local Statement re-parsed this INSERT for every scanned
        // file. The loop below still resets between rows for the multi-item case.
        auto query = _stmtInsertFiles.Acquire(*_db);

        for (const auto &pair : items.object_items()) {
            filename = pair.first;
            scan_info = pair.second;

            auto result = scan_info["process_info"]["result"].string_value();
            auto result_i = scan_info["scan_results"]["scan_all_result_i"].int_value();
            auto vulnerable = Utils::is_vulnerable(scan_info["vulnerability_info"]["verdict"].int_value());

            // FD-6065: must agree with CountingResult, or the stored result column and the
            // skipped counter disagree -- see Utils::is_skipped_or_error.
            // FD-7608: a blocked file no engine reached a verdict on is filed the same way, so
            // the Skipped total, the Skipped list and SkippedSummary all pick it up from this
            // one column instead of each growing its own copy of the predicate.
            if (Utils::is_skipped_or_error(result_i) || Utils::is_blocked_without_verdict(scan_info)) {
                result = "Skipped";
            }

            //auto infected = scan_info["scan_results"]["scan_all_result_i"].int_value() != 0 && scan_info["scan_results"]["scan_all_result_i"].int_value() < 2;
            auto infected = Utils::is_infected(result_i);
            auto dlp = scan_info["dlp_info"]["verdict"].int_value();
            auto coo = !scan_info["coo"].is_null();

            SQLite::bind(*query, filename, scan_info.dump(), uuid, result, infected, vulnerable, dlp, coo);
            query->exec();
            query->reset();
            ++rows;
        }

        savepoint.Release();
        _insertBatch.Account(rows);
        if (_insertBatch.Full()) {
            FlushInsertsLocked();
        }
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << _stmtInsertFiles.Sql() << " Exception:" << e.what(), e.getErrorCode(), (Json::object{ { filename, scan_info } }));
    }
}

// FD-7339: files MD Core extracted from an archive. They are stored apart from `files` on
// purpose -- see the ReportFileTotals comment in IDatabase.h. Keeping them out of that table
// is what stops every report total from counting them, and every `files`-backed list from
// showing them as if MDD had scanned them itself.
void DatabaseModel::InsertArchiveChildren(std::string uuid, const json11::Json &items) {
    if (items.object_items().empty()) {
        return;
    }

    string filepath;
    Json scan_info;
    int rows = 0;

    try {
        std::lock_guard<std::mutex> guard(_lockDatabaseTransaction);
        _insertBatch.Begin(*_db);
        db_detail::SavePoint savepoint(*_db);
        auto query = _stmtInsertArchiveChildren.Acquire(*_db);

        for (const auto &pair : items.object_items()) {
            filepath = pair.first;
            scan_info = pair.second;

            auto root = scan_info[ARCHIVE_ROOT_PATH_KEY].string_value();
            if (root.empty()) {
                // Nothing to nest it under, so it would render as an orphan. Drop it rather
                // than invent a parent; the archive still carries its own verdict.
                alwaysLogAsError("Archive child has no root path, not stored", 0, filepath);
                continue;
            }

            auto result_i = scan_info["scan_results"]["scan_all_result_i"].int_value();
            auto infected = Utils::is_infected(result_i);
            auto vulnerable = Utils::is_vulnerable(scan_info["vulnerability_info"]["verdict"].int_value());
            auto dlp = scan_info["dlp_info"]["verdict"].int_value();
            auto coo = !scan_info["coo"].is_null();

            SQLite::bind(*query, uuid, root, scan_info[ARCHIVE_ROOT_SHA256_KEY].string_value(),
                    filepath, scan_info.dump(), infected, vulnerable, dlp, coo);
            query->exec();
            query->reset();
            ++rows;
        }

        savepoint.Release();
        _insertBatch.Account(rows);
        if (_insertBatch.Full()) {
            FlushInsertsLocked();
        }
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << _stmtInsertArchiveChildren.Sql() << " Exception:" << e.what(), e.getErrorCode(), (Json::object{ { filepath, scan_info } }));
    }
}

// FD-7339: the findings of every archive in this report, grouped by the archive's sha256 and
// projected down to the fields WriteArchiveChildren actually renders. This is what gets cached
// for a later diff scan, so it is deliberately NOT the stored result: a full child result runs
// to a few KB, and the point of caching is to stay small enough that the hash db does not
// notice. Paths are made relative to the archive so the next scan can re-root them -- the same
// content can sit at a different mount point.
json11::Json DatabaseModel::ArchiveFindingsForCache(std::string uuid) const {
    static constexpr const char *kQuery =
            "SELECT root_sha256, root_filepath, filepath, json FROM archive_children "
            "WHERE uuid = ?1 AND root_sha256 <> '' ORDER BY rowid";

    std::map<std::string, json11::Json::array> byDigest;
    try {
        SQLite::Statement query(*_db, kQuery);
        SQLite::bind(query, uuid);

        while (query.executeStep()) {
            const std::string digest = query.getColumn(0).getString();
            const std::string root = query.getColumn(1).getString();
            std::string path = query.getColumn(2).getString();
            const auto stored = JsonParse(query.getColumn(3).getString());

            // Store the path inside the archive only. Guarded the same way the report is: a
            // path that does not sit under its own root is kept whole rather than truncated.
            if (path.length() > root.length() && path.rfind(root, 0) == 0 && path[root.length()] == '/') {
                path = path.substr(root.length() + 1);
            }

            // Keep the shape WriteArchiveChildren expects, so the replayed row renders through
            // exactly the same code as a freshly scanned one.
            json11::Json::object details;
            for (const auto &engine : stored["scan_results"]["scan_details"].object_items()) {
                details[engine.first] = json11::Json::object{
                    { "threat_found", engine.second["threat_found"].string_value() },
                    { "def_time", engine.second["def_time"].string_value() }
                };
            }

            // FD-7496: the verdict fields have to travel too, not just the text. On replay
            // InsertArchiveChildren recomputes the infected/vulnerable/dlp/coo columns from
            // this json, and those columns are what narrows each nested block to its section.
            // Projecting them away would store every replayed child with all four flags at 0,
            // so a diff-scan report would list none of them under any heading.
            json11::Json::object child{
                { "label_filepath", path },
                { "file_info", json11::Json::object{ { "sha256", stored["file_info"]["sha256"].string_value() } } },
                { "scan_results", json11::Json::object{ { "scan_all_result_i", stored["scan_results"]["scan_all_result_i"] }, { "scan_all_result_a", stored["scan_results"]["scan_all_result_a"].string_value() }, { "scan_details", details } } },
                { "vulnerability_info", json11::Json::object{ { "verdict", stored["vulnerability_info"]["verdict"] } } },
                { "dlp_info", json11::Json::object{ { "verdict", stored["dlp_info"]["verdict"] } } }
            };
            // `coo` is tested for presence, not value, so it is carried only when it is there.
            if (!stored["coo"].is_null()) {
                child["coo"] = stored["coo"];
            }

            byDigest[digest].push_back(child);
        }
    } catch (const SQLite::Exception &e) {
        alwaysLogAsTrace("No archive findings to cache", e.getErrorCode(), uuid);
        return json11::Json(json11::Json::object{});
    }

    json11::Json::object grouped;
    for (auto &entry : byDigest) {
        grouped[entry.first] = json11::Json(std::move(entry.second));
    }
    return json11::Json(grouped);
}

namespace {
// FD-7496: the flag column backing each section, shared by the two functions below. Returns
// nullptr for a section that is not one of the four an extracted file can be flagged with.
const char *ChildVerdictColumn(DatabaseModel::FileSection section) {
    switch (section) {
        case DatabaseModel::FileSection::INFECTED:
            return "infected";
        case DatabaseModel::FileSection::DLP:
            return "dlp";
        case DatabaseModel::FileSection::VULNERABLE:
            return "vulnerable";
        case DatabaseModel::FileSection::COO:
            return "coo";
        default:
            return nullptr;
    }
}
} // namespace

// FD-7496: archives holding a finding of this kind that are not flagged with it themselves.
// MD Core propagates an infected or a DLP verdict from an extracted file up to the archive
// that contained it, which is why those two sections list the archive and can nest the files
// underneath. It does not do that for vulnerabilities: a scan of data_100_Files.7z stored 7
// children reading "Potentially Vulnerable File" while the archive itself came back with no
// vulnerability verdict at all, so the report had no Found Vulnerabilities section to put
// them in and counted 0 vulnerable files.
//
// The join is on label_filepath rather than filename: archive_children is keyed by the path
// the report prints, which is what the nested block looks up.
json11::Json DatabaseModel::ArchivesMissingChildVerdict(std::string uuid, int section) const {
    const char *column = ChildVerdictColumn(static_cast<FileSection>(section));
    if (column == nullptr) {
        return json11::Json(json11::Json::object{});
    }

    const std::string query = simple_format(
            "SELECT f.filename, f.json FROM files f "
            "WHERE f.uuid = ?1 AND f.% = 0 AND EXISTS ("
            "  SELECT 1 FROM archive_children c "
            "  WHERE c.uuid = f.uuid AND c.% = 1 "
            "    AND c.root_filepath = json_extract(f.json, '$.label_filepath'))",
            column, column);

    json11::Json::object archives;
    try {
        SQLite::Statement statement(*_db, query);
        SQLite::bind(statement, uuid);
        while (statement.executeStep()) {
            archives[statement.getColumn(0).getString()] = JsonParse(statement.getColumn(1).getString());
        }
    } catch (const SQLite::Exception &e) {
        // A report with no archive_children table has nothing to propagate.
        alwaysLogAsTrace("No archive child verdicts to propagate", e.getErrorCode(), uuid);
    }

    return json11::Json(archives);
}

// FD-7496: flag the archive itself, so the read-time totals count it and FileSelector lists it
// in that section -- exactly what an infected or DLP verdict from MD Core already does.
void DatabaseModel::MarkFileWithChildVerdict(std::string uuid, const std::string &filename, int section) {
    const char *column = ChildVerdictColumn(static_cast<FileSection>(section));
    if (column == nullptr) {
        return;
    }

    const std::string query = simple_format("UPDATE files SET % = 1 WHERE uuid = ?1 AND filename = ?2", column);
    try {
        std::lock_guard<std::mutex> guard(_lockDatabaseTransaction);
        SQLite::Statement statement(*_db, query);
        SQLite::bind(statement, uuid, filename);
        statement.exec();
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << query << " Exception:" << e.what(), e.getErrorCode(), filename);
    }
}

// FD-2454: json_set edits the stored text in SQLite, so the rest of MD Core's result is kept as
// is -- a json11 round trip would turn every number into a double. json(?3) stores an object,
// not a quoted string. The report generators dump files.json whole, so the key reaches the
// .json.gz entry, and TxtReport::WriteFileInfo prints it (and with it the pdf).
bool DatabaseModel::SetFileQuarantine(std::string uuid, const std::string &filename, const json11::Json &quarantine) {
    const auto query = "UPDATE files SET json = json_set(json, '$.quarantine', json(?3)) WHERE uuid = ?1 AND filename = ?2";
    try {
        std::lock_guard<std::mutex> guard(_lockDatabaseTransaction);
        SQLite::Statement statement(*_db, query);
        SQLite::bind(statement, uuid, filename, quarantine.dump());
        return statement.exec() > 0;
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << query << " Exception:" << e.what(), e.getErrorCode(), filename);
        return false;
    }
}

// FD-7339: the files inside one scanned archive, in the order MD Core reported them,
// narrowed to the finding the caller is listing. The report shows each archive once per
// section it belongs to, so an archive that is both infected and holds sensitive data is
// listed twice; without this filter both entries would print the same full list and the
// Infected section would show rows reading "Sensitive Data Found" (FD-7496).
json11::Json DatabaseModel::GetArchiveChildren(std::string uuid, const std::string &root_filepath, int section) const {
    // The same flag columns FileSelector uses for the top-level lists, so a nested row can
    // never appear under a section its own verdict does not belong to.
    std::string predicate;
    switch (static_cast<FileSection>(section)) {
        case FileSection::INFECTED:
            predicate = " AND infected = 1";
            break;
        case FileSection::DLP:
            predicate = " AND dlp = 1";
            break;
        case FileSection::VULNERABLE:
            predicate = " AND vulnerable = 1";
            break;
        case FileSection::COO:
            predicate = " AND coo = 1";
            break;
        default:
            break; // EVERYTHING: the caching path, which wants them all
    }

    const std::string kQuery =
            "SELECT filepath, json FROM archive_children WHERE uuid = ?1 AND root_filepath = ?2" +
            predicate + " ORDER BY rowid";

    json11::Json::array children;
    try {
        SQLite::Statement query(*_db, kQuery);
        SQLite::bind(query, uuid, root_filepath);

        while (query.executeStep()) {
            auto child = JsonParse(query.getColumn(1).getString()).object_items();
            child["filepath"] = query.getColumn(0).getString();
            children.push_back(child);
        }
    } catch (const SQLite::Exception &e) {
        // A report written before this table existed: no children to show, not an error.
        alwaysLogAsTrace("No archive children available", e.getErrorCode(), root_filepath);
    }

    return children;
}

void DatabaseModel::InsertCleanFiles(std::string uuid, const json11::Json &items) {
    logMessage("Inserting clean files");

    if (items.object_items().empty()) {
        return;
    }

    //auto q = "INSERT INTO clean_files(filepath,hash,uuid) VALUES(?1, ?2, ?3)";
    std::string filepath;
    int rows = 0;

    try {
        std::lock_guard<std::mutex> guard(_lockDatabaseTransaction);
        _insertBatch.Begin(*_db);
        db_detail::SavePoint savepoint(*_db);
        // Reused across calls -- session.cpp inserts one clean file per call.
        auto query = _stmtInsertCleanFiles.Acquire(*_db);

        for (const auto &pair : items.object_items()) {
            filepath = pair.first;
            SQLite::bind(*query, filepath, json11::Json(pair.second).dump());
            query->exec();
            query->reset();
            ++rows;
        }

        savepoint.Release();
        _insertBatch.Account(rows);
        if (_insertBatch.Full()) {
            FlushInsertsLocked();
        }
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << _stmtInsertCleanFiles.Sql() << " Exception:" << e.what(), e.getErrorCode(), items);
    }
}

bool DatabaseModel::DoesDlpExist(std::string dlp_uuid) const {
    auto q = "SELECT count(*) from dlp WHERE dlp_uuid = ?1";

    try {
        SQLite::Statement query(*_db, q);
        SQLite::bind(query, dlp_uuid);
        query.executeStep();
        int count = query.getColumn(0);
        return count >= 1;
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), dlp_uuid);
        return false;
    }
}

bool DatabaseModel::DoesVulnExist(std::string cve) const {
    auto q = "SELECT count(*) from vulnerabilities WHERE cve = ?1";
    try {
        SQLite::Statement query(*_db, q);
        SQLite::bind(query, cve);
        query.executeStep();
        int count = query.getColumn(0);
        return count >= 1;
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), cve);
        return false;
    }
}

void DatabaseModel::InsertDlp(std::string scan_uuid, std::string dlp_uuid, std::string dlp_type_key, double certainty_score, const json11::Json &single_dlp_entry) {
    if (single_dlp_entry.is_null()) {
        alwaysLogAsError("Database:InsertDlp: Tried to insert empty record at DLP", 0, dlp_uuid);
        return;
    }

    try {
        // Reused across calls. Sharing the statement is safe because the only
        // caller, SplitFileToDlp, holds _lockDatabaseTransaction for the whole
        // loop -- this function must not lock it again (non-recursive mutex).
        auto query = _stmtInsertDlp.Acquire(*_db);
        SQLite::bind(*query, scan_uuid, dlp_uuid, dlp_type_key, certainty_score, single_dlp_entry.dump());
        query->exec();
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << _stmtInsertDlp.Sql() << " Exception:" << e.what(), e.getErrorCode(), (Json::object{ { scan_uuid, Json::array{ dlp_uuid, dlp_type_key, certainty_score, single_dlp_entry } } }));
    }
}

void DatabaseModel::InsertVuln(std::string uuid, std::string cve, const json11::Json &single_vuln_entry) {
    if (single_vuln_entry.is_null()) {
        alwaysLogAsError("Database:InsertVuln: Tried to insert empty record at CVE", 0, cve);
        return;
    }

    auto severity = single_vuln_entry["severity"].string_value();
    auto severity_index = single_vuln_entry["severity_index"].int_value();

    try {
        // Reused across calls; SplitFileToVuln holds _lockDatabaseTransaction for
        // the whole loop, so this function must not lock it again.
        auto query = _stmtInsertVuln.Acquire(*_db);
        SQLite::bind(*query, uuid, cve, severity, severity_index, single_vuln_entry.dump());
        query->exec();
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << _stmtInsertVuln.Sql() << " Exception:" << e.what(), e.getErrorCode(), (Json::object{ { uuid, Json::array{ cve, single_vuln_entry } } }));
    }
}

bool DatabaseModel::DoesWorkflowExist(std::string uuid) const {
    auto q = "SELECT count(*) from workflow WHERE uuid = ?1";
    try {
        SQLite::Statement query(*_db, q);
        SQLite::bind(query, uuid);
        query.executeStep();
        int count = query.getColumn(0);
        return count >= 1;
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), uuid);
        return false;
    }
}

void DatabaseModel::InsertWorkflow(std::string uuid, const json11::Json &options) {
    auto q = "INSERT INTO workflow(uuid, options) VALUES(?1, ?2)";
    try {
        SQLite::Statement query(*_db, q);
        SQLite::bind(query, uuid, options.dump());
        query.exec();
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
    }
}

void DatabaseModel::UpdateWorkflow(std::string uuid, const json11::Json &options) {
    auto q = "UPDATE workflow SET options = ?1 WHERE uuid = ?2";
    try {
        SQLite::Statement query(*_db, q);
        SQLite::bind(query, options.dump(), uuid);
        query.exec();
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
    }
}

json11::Json DatabaseModel::GetWorkflow(std::string uuid) const {
    auto q = "SELECT options FROM workflow WHERE uuid = ?1";
    try {
        SQLite::Statement query(*_db, q);
        SQLite::bind(query, uuid);

        if (query.executeStep()) {
            auto json_string = query.getColumn(0).getString();
            return JsonParse(json_string);
        }
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
    }
    return {};
}

void DatabaseModel::InsertScanSettings(std::string uuid, const json11::Json &configurations) {
    auto q = "INSERT INTO settings(uuid, configuration) VALUES(?1, ?2)";
    try {
        SQLite::Statement query(*_db, q);
        SQLite::bind(query, uuid, configurations.dump());
        query.exec();
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
    }
}

json11::Json DatabaseModel::GetScanSettings(std::string uuid) const {
    auto q = "SELECT configuration FROM settings WHERE uuid = ?1";
    try {
        SQLite::Statement query(*_db, q);
        SQLite::bind(query, uuid);

        if (query.executeStep()) {
            auto json_string = query.getColumn(0).getString();
            return JsonParse(json_string);
        }
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
    }
    return {};
}

json11::Json DatabaseModel::ArchiveSettings(std::string uuid) const {
    auto settings = GetScanSettings(uuid).object_items();
    auto archive_settings = settings["settings"]["archive_handling"].object_items();
    json11::Json::object retval{};
    retval["max_recursion_level"] = archive_settings["max_recursion_level"].number_value();
    retval["max_number_files"] = archive_settings["max_number_files"].number_value();
    retval["max_size_files"] = archive_settings["max_size_files"].number_value();
    retval["scan_archive"] = archive_settings["scan_archive"].bool_value();
    retval["timeout"] = archive_settings["timeout"].number_value();
    return retval;
}

json11::Json DatabaseModel::GetScanResultsSettings(std::string uuid) const {
    auto settings = GetScanSettings(uuid).object_items();
    return settings["settings"]["scan_results_settings"].object_items();
}

// FD-6065: see the ReportFileTotals comment in IDatabase.h. Each predicate below is the
// one FileSelector() uses for the matching list, so a total can never disagree with the
// list it labels, and `skipped` is the exact row set SkippedSummary breaks down by reason.
//
// `allowed` / `blocked` read process_info.result out of the stored JSON rather than the
// `result` column: InsertFiles() overwrites that column with "Skipped" for anything
// is_skipped() matches, so a blocked-and-skipped file (an archive over the size limit, say)
// keeps its Blocked verdict only in the JSON.
ReportFileTotals DatabaseModel::FileTotals(std::string uuid) const {
    static constexpr const char *kQuery = R"sql(
    SELECT
      (SELECT COUNT(*) FROM clean_files)                                       AS clean,
      COUNT(*)                                                                 AS not_clean,
      SUM(json_extract(json, '$.process_info.result') = 'Allowed')             AS allowed,
      SUM(json_extract(json, '$.process_info.result') = 'Blocked')             AS blocked,
      SUM(result = 'Skipped')                                                  AS skipped,
      SUM(infected = 1)                                                        AS infected,
      SUM(vulnerable = 1)                                                      AS vulnerable,
      SUM(dlp = 1)                                                             AS dlp,
      SUM(coo = 1)                                                             AS coo,
      SUM(json_extract(json, '$.quarantine.quarantine_path') IS NOT NULL)      AS quarantined
    FROM files WHERE uuid = ?1
)sql";
    ReportFileTotals totals;
    try {
        SQLite::Statement statement(*_db, kQuery);
        SQLite::bind(statement, uuid);
        if (!statement.executeStep()) {
            alwaysLogAsError("Could not count report file totals", 0, uuid);
            return totals;
        }
        totals.clean = statement.getColumn("clean").getInt();
        totals.not_clean = statement.getColumn("not_clean").getInt();
        totals.allowed = totals.clean + statement.getColumn("allowed").getInt();
        totals.blocked = statement.getColumn("blocked").getInt();
        totals.skipped = statement.getColumn("skipped").getInt();
        totals.infected = statement.getColumn("infected").getInt();
        totals.vulnerable = statement.getColumn("vulnerable").getInt();
        totals.dlp = statement.getColumn("dlp").getInt();
        totals.coo = statement.getColumn("coo").getInt();
        // FD-2454: a quarantine_path is only recorded for a file that WAS quarantined.
        totals.quarantined = statement.getColumn("quarantined").getInt();
        // FD-6065: the Skipped section spans both tables -- a boot sector that could not be
        // scanned is listed there alongside the files -- so it is counted here too, or the total
        // would once again disagree with the list beneath it.
        totals.skipped_boot_sector = static_cast<int>(SkippedBootSectorRows(uuid).size());
        totals.skipped += totals.skipped_boot_sector;
        // FD-7525: every boot sector and firmware result was processed, so all of them count
        // towards Total Processed Files and towards the allowed/blocked verdict totals -- not
        // just the skipped ones. They stay out of clean/not_clean (they are not files) and out
        // of infected/vulnerable/dlp/coo, whose lists read `files` alone; an infected boot
        // sector is reported through infected_bootsector_total instead.
        const auto artifacts = NonFileArtifactTotals();
        totals.allowed += artifacts.allowed;
        totals.blocked += artifacts.blocked;
        totals.files = totals.clean + totals.not_clean + artifacts.total;
        return totals;
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << kQuery << " Exception:" << e.what(), e.getErrorCode(), uuid);
        return totals;
    }
}

json11::Json::object DatabaseModel::SkippedSummary(std::string uuid) const {
    const std::string query = R"sql(
    SELECT json_extract(json, '$.scan_results.scan_all_result_a') AS reason,
           COUNT(*) as count
    FROM files
    WHERE result = ? AND uuid = ?
    GROUP BY reason
)sql";
    json11::Json::object reason_counts;
    try {
        SQLite::Statement statement(*_db, query);
        SQLite::bind(statement, "Skipped", uuid);
        while (statement.executeStep()) {
            std::string reason = statement.getColumn(0).getString();
            int count = statement.getColumn(1).getInt();
            reason_counts[reason] = count;
        }

        // FD-6065: this breakdown is printed directly beneath the skipped total, so it has to
        // account for the skipped boot sectors that total includes.
        for (const auto &row : SkippedBootSectorRows(uuid)) {
            auto reason = row["scan_all_result_a"].string_value();
            if (reason.empty()) {
                continue;
            }
            reason_counts[reason] = reason_counts[reason].int_value() + 1;
        }

        return reason_counts;
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << query << " Exception:" << e.what(), e.getErrorCode(), uuid);
        return json11::Json::object{};
    }
}

json11::Json::object DatabaseModel::GetDlpByUuid(std::string dlp_uuid) const {
    auto q = "SELECT dlp_uuid, json FROM dlp WHERE dlp_uuid = ?1";

    try {
        SQLite::Statement query(*_db, q);
        SQLite::bind(query, dlp_uuid);

        json11::Json::object result;
        while (query.executeStep()) {
            string dlp_uuid = query.getColumn(0);
            auto json = JsonParse(query.getColumn(1));
            result.insert({ dlp_uuid, json });
        }

        return result;
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), dlp_uuid);
        return {};
    }
}

json11::Json DatabaseModel::GetVuln(std::string cve) const {
    auto q = "SELECT cve, json FROM vulnerabilities WHERE cve = ?1";

    try {
        SQLite::Statement query(*_db, q);
        SQLite::bind(query, cve);

        json11::Json::object result;
        while (query.executeStep()) {
            auto cve = query.getColumn(0).getString();
            auto json_string = query.getColumn(1).getString();
            auto json = JsonParse(json_string);
            result.insert({ cve, json });
        }

        return result;
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), cve);
        return {};
    }
}

vector<pair<string, int>> DatabaseModel::GetAllVulnCve() const {
    auto q = "SELECT cve, severity_index FROM vulnerabilities";

    try {
        SQLite::Statement query(*_db, q);

        vector<pair<string, int>> result;
        while (query.executeStep()) {
            string cve = query.getColumn(0);
            int severity_index = query.getColumn(1);
            result.push_back({ cve, severity_index });
        }

        return result;
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
        return {};
    }
}

bool DatabaseModel::InsertScans(int start_time,
        int stop_time,
        const json11::Json &paths,
        const scan::ScanCounts &scanCounts,
        const json11::Json &device_info,
        string uuid, bool canceled, const std::string &cancel_reason, const json11::Json &engine_status, const std::string &scan_mode,
        const json11::Json &disks, const json11::Json &path_information, const json11::Json &diff_scan_info) const {
    alwaysLogAsTrace("Inserting scan", 0, {});
    // The scan summary is written once, at the end of the scan. Commit whatever
    // the per-file batch still holds so this row and the files it summarises land
    // together.
    FlushInserts();
    auto q = "INSERT INTO scans(start_time, stop_time, paths, allowed, blocked, infected, vulnerable, dlp, coo, files, skipped, device_info, uuid, canceled, cancel_reason, engine_status, scan_mode, disks, path_information, final_verdict, diff_scan_info, verdict_reasons) "
             "VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13, ?14, ?15, ?16, ?17, ?18, ?19, ?20, ?21, ?22)";

    try {
        /* build up final verdict */
        auto boot_sector_obj = GetBootsectorResults().object_items();
        std::string final_verdict{};

        auto iter_infected_boot_sector = std::find_if(boot_sector_obj.cbegin(), boot_sector_obj.cend(), [](const auto &ele) {
            auto result_i = ele.second["scan_results"]["scan_all_result_i"].int_value();
            return Utils::is_infected(result_i);
        });

        auto iter_vulnerable_boot_sector = std::find_if(boot_sector_obj.cbegin(), boot_sector_obj.cend(), [](const auto &ele) {
            return Utils::is_vulnerable(ele.second["vulnerability_info"]["verdict"].int_value());
        });

        auto iter_skipped_boot_sector = std::find_if(boot_sector_obj.cbegin(), boot_sector_obj.cend(), [](const auto &ele) {
            auto result_i = ele.second["scan_results"]["scan_all_result_i"].int_value();
            return Utils::is_skipped(result_i);
        });

        auto bios_sector_obj = GetFirmwareResults().object_items();
        auto iter_infected_bios_sector = std::find_if(bios_sector_obj.cbegin(), bios_sector_obj.cend(), [](const auto &ele) {
            auto result_i = ele.second["scan_results"]["scan_all_result_i"].int_value();
            return Utils::is_infected(result_i);
        });

        auto iter_vulnerable_bios_sector = std::find_if(bios_sector_obj.cbegin(), bios_sector_obj.cend(), [](const auto &ele) {
            return Utils::is_vulnerable(ele.second["vulnerability_info"]["verdict"].int_value());
        });

        auto iter_skipped_bios_sector = std::find_if(bios_sector_obj.cbegin(), bios_sector_obj.cend(), [](const auto &ele) {
            auto result_i = ele.second["scan_results"]["scan_all_result_i"].int_value();
            return Utils::is_skipped(result_i);
        });
        /* FD-8176: `bios_scan` is the BIOS-CVE table row for this host's MODEL, so `severity` is
         * present whenever the model is listed at all -- testing it marked every listed model
         * Unsafe, including one already on (or past) the fixed BIOS. Whether THIS machine is
         * exposed is `firmware_update_available`: installed version older than the fixed one. It
         * is also what the reports print, so the verdict now agrees with "Firmware updates
         * available". Absent when the model is not in the table -> false, as before. */
        auto is_bios_vulnerable = device_info["bios_scan"]["firmware_update_available"].bool_value();

        auto scan_results_settings = GetScanResultsSettings(uuid).object_items();

        /* FD-5530: the two kinds of skipped file are answered by two different settings, so they
         * have to be counted apart here.
         *
         * `scanCounts.operator_skipped` is a SUBSET of `scanCounts.skipped` (see the note on
         * ScanCounts), so the system-skipped count is the difference -- not the total. Reading the
         * total for the system side would mean that with "System Skipped Files" ticked and
         * "Operator Skipped Files" unticked, an operator's own deliberate skip still marked the
         * device Unsafe, which is exactly the distinction this setting exists to make. Clamped at
         * zero: the subtraction cannot legitimately go negative, but a verdict is the wrong place
         * to find out otherwise.
         *
         * Boot sector and firmware skips are always system skips -- there is no operator skip path
         * for them -- so they stay on the system side. */
        /* FD-2454: the counts less what in-place quarantine removed from the volume -- a file
         * quarantined successfully no longer makes the device Unsafe, and is no reason for it. The
         * stored counts below stay as scanned. */
        const scan::VerdictCounts verdict(scanCounts);
        const auto operator_skipped_count = verdict.operator_skipped;
        const auto system_skipped_count = verdict.system_skipped;

        /* FD-8176: every condition that makes the device Unsafe is recorded as a reason, and the
         * verdict is simply "is there any reason". Before, the verdict was one OR expression that
         * left no trace, so an Unsafe Device with every file total at zero (a BIOS, skipped boot
         * sector or cancel condition) could not be explained from the report. Building the list
         * where the verdict is decided means the two cannot disagree.
         *
         * `code` is stable, for machine readers (JSON report, CM). `text` is what the TXT/PDF
         * prints. The counts are the ones the verdict used (ScanCounts, less quarantined files), not the report-table
         * totals. */
        json11::Json::array verdict_reasons;
        const auto add_reason = [&verdict_reasons](const char *code, const std::string &text) {
            verdict_reasons.push_back(json11::Json::object{ { "code", code }, { "text", text } });
        };

        if (verdict.infected > 0) {
            add_reason("infected_files", simple_format("Potentially infected files: %", verdict.infected));
        }
        if (iter_infected_boot_sector != boot_sector_obj.end()) {
            add_reason("infected_boot_sector", "Potentially infected boot sector");
        }
        if (iter_infected_bios_sector != bios_sector_obj.end()) {
            add_reason("infected_firmware", "Potentially infected BIOS firmware dump");
        }
        if (verdict.vulnerable > 0) {
            add_reason("vulnerable_files", simple_format("Potentially vulnerable files: %", verdict.vulnerable));
        }
        if (iter_vulnerable_boot_sector != boot_sector_obj.end()) {
            add_reason("vulnerable_boot_sector", "Potentially vulnerable boot sector");
        }
        if (verdict.dlp > 0) {
            add_reason("dlp_files", simple_format("Files with sensitive data detected: %", verdict.dlp));
        }
        if (verdict.coo > 0) {
            add_reason("coo_files", simple_format("Files with COO detected: %", verdict.coo));
        }
        if (scan_results_settings["skipped_files"].bool_value()) {
            if (system_skipped_count > 0) {
                add_reason("system_skipped_files", simple_format("System skipped files: %", system_skipped_count));
            }
            if (iter_skipped_boot_sector != boot_sector_obj.end()) {
                add_reason("skipped_boot_sector", "Boot sector could not be scanned");
            }
            if (iter_skipped_bios_sector != bios_sector_obj.end()) {
                add_reason("skipped_firmware", "BIOS firmware dump could not be scanned");
            }
        }
        if ((operator_skipped_count > 0) && scan_results_settings["operator_skipped_files"].bool_value()) {
            add_reason("operator_skipped_files", simple_format("Operator skipped files: %", operator_skipped_count));
        }
        if (scan_results_settings["bios_vulnerabilities"].bool_value()) {
            if (is_bios_vulnerable) {
                const auto &bios_scan = device_info["bios_scan"];
                std::string cves;
                for (const auto &cve : bios_scan["fixed_cves"].array_items()) {
                    cves += (cves.empty() ? "" : ", ") + cve.string_value();
                }
                add_reason("bios_outdated",
                        simple_format("BIOS outdated: installed %, fixed in % (%; severity %)",
                                device_info["bios_info"]["bios_version"].string_value(),
                                bios_scan["bios_version"].string_value(),
                                cves,
                                bios_scan["severity"].string_value()));
            }
            if (iter_vulnerable_bios_sector != bios_sector_obj.end()) {
                add_reason("vulnerable_firmware", "Potentially vulnerable BIOS firmware dump");
            }
        }
        if (canceled && scan_results_settings["cancelled_scans"].bool_value()) {
            add_reason("scan_cancelled", "Scan cancelled");
        }

        final_verdict = verdict_reasons.empty() ? ::toString(DeviceStatusCode::NoThreatsFound) : ::toString(DeviceStatusCode::UnsafeDevice);

        SQLite::Statement query(*_db, q);
        SQLite::bind(query,
                start_time,
                stop_time,
                paths.dump(),
                scanCounts.allowed.load(),
                scanCounts.blocked.load(),
                scanCounts.infected.load(),
                scanCounts.vulnerable.load(),
                scanCounts.dlp.load(),
                scanCounts.coo.load(),
                scanCounts.files.load(),
                scanCounts.skipped.load(),
                device_info.dump(),
                uuid,
                canceled,
                cancel_reason,
                engine_status.dump(),
                scan_mode,
                disks.dump(),
                path_information.dump(),
                final_verdict,
                // Empty string (not "null") for a non-diff scan, so GetScanById
                // leaves the key absent and every renderer skips the section.
                diff_scan_info.is_object() ? diff_scan_info.dump() : std::string{},
                // FD-8176: empty for a No Threats Found scan, same convention as above.
                verdict_reasons.empty() ? std::string{} : json11::Json(verdict_reasons).dump());
        query.exec();
        return true;
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), (Json::object{ { uuid, Json::array{ start_time, stop_time, paths } } }));
        return false;
    }
}

bool DatabaseModel::DumpScansToJson() {
    alwaysLogAsTrace("Dumping scans to JSON", 0, {});
    // Reads on this connection would see uncommitted rows anyway, but this writes
    // a persistent json.gz -- commit first so the artifact matches disk.
    FlushInserts();

    auto q = R"(
        SELECT json_group_array(
            json_object(
                'start_time', start_time,
                'stop_time', stop_time,
                'baseline_stop_time', baseline_stop_time,
                'paths', json(paths),
                'allowed', allowed,
                'blocked', blocked,
                'infected', infected,
                'vulnerable', vulnerable,
                'dlp', dlp,
                'coo', coo,
                'files', files,
                'skipped', skipped,
                'device_info', json(device_info),
                'uuid', uuid,
                'canceled', canceled,
                'cancel_reason', cancel_reason,
                'engine_status', json(engine_status),
                'scan_mode', scan_mode,
                'disks', json(disks),
                'path_information', json(path_information)
            )
        ) FROM scans
    )";

    try {
        SQLite::Statement query(*_db, q);
        if (query.executeStep()) {
            auto jsonResult = query.getColumn(0).getString();

            std::ofstream ofs("scans.json");
            ofs << jsonResult;
            return true;
        }
        return false;
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
        return false;
    }
}

void DatabaseModel::InsertErrorReadingFiles(const std::string &uuid, const std::vector<std::string> &file_paths) {
    alwaysLogAsTrace("Inserting error reading files", 0, {});
    for (const auto &file : file_paths) {
        std::error_code ec;
        double file_size = fs::file_size(file, ec);
        json11::Json::object json;
        json[file] = json11::Json::object{
            { "scan_results", json11::Json::object{ { "scan_all_result_i", 5000 }, /* make sure, Utils::is_skipped(int scan_result) return true */
                                      { "scan_all_result_a", "Error reading files" } } },
            { "file_info", json11::Json::object{ { "file_size", file_size } } },
        };
        InsertFiles(uuid, json);
    }
    // std::string q = "INSERT INTO error_reading_files(filepath) VALUES ";
    // try {
    //     std::lock_guard<std::mutex> lg(_lockDatabaseTransaction);
    //     SQLite::Transaction transaction(*_db);

    //     std::string values;
    //     for (size_t i = 0; i < file_paths.size(); ++i) {
    //         values += "(?),";
    //     }
    //     values.pop_back(); // Remove the last comma
    //     q += values;

    //     SQLite::Statement query(*_db, q);
    //     for (size_t i = 0; i < file_paths.size(); ++i) {
    //         query.bind(i + 1, file_paths[i]);
    //     }

    //     query.exec();
    //     transaction.commit();
    // } catch (const SQLite::Exception &e) {
    //     alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
    // }
}

bool DatabaseModel::UpdateScans(const json11::Json &engine_status) {
    alwaysLogAsTrace("UpdateScans", 0, {});
    auto q = "UPDATE scans SET engine_status = ?1";
    try {
        SQLite::Statement query(*_db, q);
        SQLite::bind(query,
                engine_status.dump());
        query.exec();
        return true;
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
        return false;
    }
}

bool DatabaseModel::UpdateScansBaseLineStopTime(const double &baseline_stop_time) {
    alwaysLogAsTrace("UpdateScansBaseLineStopTime", 0, {});
    auto q = "UPDATE scans SET baseline_stop_time = ?1";
    try {
        SQLite::Statement query(*_db, q);
        SQLite::bind(query,
                baseline_stop_time);
        query.exec();
        return true;
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
        return false;
    }
}

json11::Json::object DatabaseModel::GetAllScans() const {
    // [issue] query only retrieves distinct scans for testing, also uuid is being used for report id, FD-34-cory
    auto q = "SELECT DISTINCT start_time, stop_time, paths, uuid, device_info FROM scans";
    alwaysLogAsInfo("Database Query", 0, q);

    try {
        SQLite::Statement query(*_db, q);

        json11::Json::object results;
        while (query.executeStep()) {
            int start_time = query.getColumn(0);
            int stop_time = query.getColumn(1);
            auto paths = MakeJson(query.getColumn(2));
            string uuid = query.getColumn(3);
            auto device_info = MakeJson(query.getColumn("device_info"));
            json11::Json::object device_info_brief{ { "brand_name", device_info["brand_name"].string_value() }, { "hostname", device_info["hostname"].string_value() }, { "mac", device_info["mac"].string_value() }, { "serial_number", device_info["serial_number"].string_value() } };

            results[uuid] = json11::Json::object{ { "start_time", start_time },
                { "stop_time", stop_time },
                { "paths", paths },
                { "device_info_brief", device_info_brief } };
        }

        if (results.empty()) {
            alwaysLogAsTrace("scan results are empty", 0, {});
        }

        return results;
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), e.what());
        return {};
    }
}

json11::Json DatabaseModel::MakeJson(std::string input) const {
    auto json = JsonParse(input);

    if (json.is_null()) { // error
        alwaysLogAsError("MakeJson", 0, json);
        return {};
    }

    return json;
}

json11::Json::object DatabaseModel::GetScanById(string uuid) const {
    auto q = "SELECT * FROM scans WHERE uuid = ?1";
    json11::Json::object ret_val{};
    alwaysLogAsTrace("Getting scan from uuid", 0, uuid);

    try {
        SQLite::Statement query(*_db, q);
        SQLite::bind(query, uuid);
        if (!query.executeStep()) {
            alwaysLogAsInfo("scan results are empty for uuid", 0, uuid);
            return {};
        }
        auto columns = query.getColumnCount();
        for (int i = 0; i < columns; i++) {
            std::string col_name = query.getColumnName(i);
            if (col_name != "uuid") {
                if (col_name == "diff_scan_info" || col_name == "verdict_reasons") {
                    // Stored empty for a non-diff scan, and the column is absent
                    // altogether on reports written before FD-7220. Leave the key
                    // out in both cases rather than feeding "" to MakeJson (which
                    // would log a parse error on every ordinary scan).
                    // FD-8176 verdict_reasons: same, empty for a No Threats Found
                    // scan and absent on reports written before it.
                    auto raw = query.getColumn(col_name.c_str()).getString();
                    if (!raw.empty()) {
                        ret_val.insert(std::make_pair(col_name, MakeJson(raw)));
                    }
                } else if (col_name == "device_info" || col_name == "paths" || col_name == "engine_status" || col_name == "disks" || col_name == "path_information") {
                    auto object = MakeJson(query.getColumn(col_name.c_str()));
                    ret_val.insert(std::make_pair(col_name, object));
                } else if (col_name == "scan_mode" || col_name == "final_verdict" || col_name == "cancel_reason") {
                    ret_val.insert(std::make_pair(col_name, query.getColumn(col_name.c_str()).getString()));
                } else {
                    int val = query.getColumn(col_name.c_str());
                    ret_val.insert(std::make_pair(col_name, val));
                }
            }
        }

        return ret_val;
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), uuid);
        return {};
    }
}

json11::Json DatabaseModel::GetEngineStatus() const {
    //auto q = "SELECT engine_status FROM scans WHERE uuid = ?1";
    auto q = "SELECT engine_status FROM scans";
    json11::Json::object ret_val{};
    alwaysLogAsTrace("Getting engine_status from scans", 0, {});

    try {
        SQLite::Statement query(*_db, q);
        //SQLite::bind(query, uuid);
        if (!query.executeStep()) {
            alwaysLogAsInfo("scan results are empty for uuid", 0, {});
            return {};
        }

        return MakeJson(query.getColumn(0)).array_items();
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
        return {};
    }
}

void DatabaseModel::ClearFiles() const { Exec("DELETE FROM files;"); }
void DatabaseModel::ClearCleanFiles() const { Exec("DELETE FROM clean_files;"); }
void DatabaseModel::Vacuum() const { Exec("VACUUM;"); }
void DatabaseModel::ClearVulns() const { Exec("DELETE FROM vulnerabilities;"); }
void DatabaseModel::ClearScans() const { Exec("DELETE FROM scans;"); }
void DatabaseModel::ClearDlp() const { Exec("DELETE FROM dlp;"); }
void DatabaseModel::ClearSettings() const { Exec("DELETE FROM settings"); }
void DatabaseModel::ClearWorkflow() const { Exec("DELETE FROM workflow"); }
void DatabaseModel::ClearIntegrity() const { Exec("DELETE FROM integrity"); }
void DatabaseModel::ClearBootsector() const { Exec("DELETE FROM bootsector"); }
void DatabaseModel::ClearFirmware() const { Exec("DELETE FROM firmware"); }

void DatabaseModel::Clear() const {
    ClearFiles();
    ClearCleanFiles();
    ClearScans();
    ClearVulns();
    ClearDlp();
    ClearSettings();
    ClearWorkflow();
    ClearIntegrity();
    ClearBootsector();
    ClearFirmware();
    Vacuum();
}

void DatabaseModel::ClearScanById(string uuid) {
    auto q = "DELETE FROM scans where uuid=?1;";

    try {
        SQLite::Statement query(*_db, q);
        SQLite::bind(query, uuid);
        query.exec();
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), uuid);
    }
}

void DatabaseModel::AddIntegrityDataFile(const std::string &filename, const std::string &hash) const {
    auto q = "INSERT INTO integrity(filename, hash) VALUES(?1, ?2)";
    try {
        std::lock_guard<std::mutex> guard(_lockDatabaseTransaction);
        SQLite::Statement query(*_db, q);
        SQLite::bind(query, filename, hash);
        query.exec();
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
    }
}

std::unordered_map<std::string, std::string> DatabaseModel::GetAllIntegrityDataFilesHash() const {
    std::unordered_map<std::string, std::string> hashes;
    auto q = "SELECT filename, hash FROM integrity";
    try {
        SQLite::Statement query(*_db, q);
        while (query.executeStep()) {
            hashes.emplace(query.getColumn(0).getString(), query.getColumn(1).getString());
        }
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
    }
    return hashes;
}

std::string DatabaseModel::GetIntegrityDataFilesHash(const std::string &filename) const {
    auto q = "SELECT hash FROM integrity where filename=?1";
    try {
        SQLite::Statement query(*_db, q);
        SQLite::bind(query, filename);
        if (query.executeStep()) {
            return query.getColumn(0).getString();
        }
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
    }
    return "";
}

// Bios
void DatabaseModel::InsertBootsectorResult(const std::string &block_device, const json11::Json &result) {
    auto q = "INSERT INTO bootsector(block_device, result) VALUES(?1, ?2)";
    try {
        SQLite::Statement query(*_db, q);
        SQLite::bind(query, block_device, result.dump());
        query.exec();
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
    }
}

json11::Json DatabaseModel::GetBootsectorResults() const {
    auto q = "SELECT * FROM bootsector";
    try {
        SQLite::Statement query(*_db, q);
        json11::Json::object result;
        while (query.executeStep()) {
            auto block_device = query.getColumn("block_device").getString();
            auto value = JsonParse(query.getColumn("result").getString());
            result.insert({ block_device, value });
        }

        return result;
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
    }
    return {};
}

json11::Json DatabaseModel::reduced_scan_detail(const json11::Json &scan_details, const json11::Json::array &active_engines) {
    json11::Json::array retVal;
    for (const auto &[engine_name, scan_result] : scan_details.object_items()) {
        if (!scan_result["threat_found"].string_value().empty()) {
            auto iter = std::find_if(active_engines.cbegin(), active_engines.cend(), [&](const auto &ele) -> bool { return (ele["eng_id"].string_value() == scan_result["eng_id"].string_value()); });
            auto eng_ver = (iter != active_engines.cend()) ? (*iter)["eng_ver"].string_value() : "";
            retVal.push_back(json11::Json::object{ { "engine_name", engine_name }, { "def_time", scan_result["def_time"].string_value() }, { "threat_found", scan_result["threat_found"].string_value() }, { "eng_ver", eng_ver } });
        }
    }
    return retVal;
}

json11::Json DatabaseModel::ShortenBootsectorResults(std::string uuid) const {
    auto active_engines = GetEngineStatus().array_items();
    auto boot_sector = GetBootsectorResults().object_items();
    json11::Json::array retVal{};
    for (const auto &[device, scan_result] : boot_sector) {
        // if (scan_result["scan_results"]["scan_all_result_i"].int_value() == 1){
        auto result_i = scan_result["scan_results"]["scan_all_result_i"].int_value();
        auto infected = Utils::is_infected(result_i);
        auto vulnerable = Utils::is_vulnerable(scan_result["vulnerability_info"]["verdict"].int_value());
        auto dlp = scan_result["dlp_info"]["verdict"].int_value();
        // auto coo = !scan_info["coo"].is_null();
        // FD-6065: the same predicate the file sections classify with, so this flag picks out
        // exactly the boot sectors SkippedBootSectorRows feeds into the Skipped section.
        auto skipped = Utils::is_skipped_or_error(result_i);
        std::string last_scanned = scan_result["scan_results"]["start_time"].string_value();
        std::string scan_all_result_a = scan_result["scan_results"]["scan_all_result_a"].string_value();

        json11::Json::object tmp{
            { "file_name", device },
            { "file_path", device },
            { "file_size", scan_result["file_info"]["file_size"].number_value() },
            //{"last_modified", scan_result["last_modified"].string_value()},
            { "last_scanned", last_scanned },
            { "skipped", skipped },
            { "infected", infected },
            { "vulnerable", vulnerable },
            { "dlp", dlp },
            { "coo", scan_result["coo"]["coo"].string_value() },
            { "clean", scan_result["clean"].bool_value() },
            { "detected_engine", scan_result["detected_engine"].string_value() },
            { "scan_details", reduced_scan_detail(scan_result["scan_results"]["scan_details"].object_items(), active_engines).array_items() },
            { "checked", false }, /* hard code for UI */
            { "boot_sector", true } /* hard code for UI filter */
        };
        if (scan_all_result_a != "No Threat Detected" && skipped) {
            tmp["scan_all_result_a"] = scan_all_result_a;
        }
        retVal.push_back(tmp);
        //}
    }
    return retVal;
}

// FD-6065: the boot sectors that could not be scanned, shaped as report list rows.
//
// A boot sector is not a file, so it has no row in `files` -- which is why the Skipped total
// and the Skipped list disagreed in the first place. The Skipped section is nevertheless where
// these findings belong, so the list, the total and the TXT per-reason breakdown all take them
// from here and cannot drift apart. Each row already carries its reason in scan_all_result_a
// and boot_sector=true, which the UI uses to render it as a non-selectable entry.
// FD-7525: boot sector and firmware results are processed items that live outside `files`.
// CountingResult classifies them by verdict during the scan; this reproduces that at read time
// so Total Processed Files and the verdict totals match what the scan reported.
ArtifactTotals DatabaseModel::NonFileArtifactTotals() const {
    ArtifactTotals totals;
    const auto tables = { GetBootsectorResults(), GetFirmwareResults() };
    for (const auto &table : tables) {
        for (const auto &[name, result] : table.object_items()) {
            ++totals.total;
            const auto verdict = result["process_info"]["result"].string_value();
            if (verdict == "Allowed") {
                ++totals.allowed;
            } else if (verdict == "Blocked") {
                ++totals.blocked;
            }
        }
    }
    return totals;
}

// The same boot sectors as SkippedBootSectorRows, but as the raw scan results the report
// payload's `skipped` map is built from rather than the flattened list rows. Both filter on
// Utils::is_skipped_or_error -- this one directly, the other through the `skipped` flag
// ShortenBootsectorResults stamps with it.
json11::Json::object DatabaseModel::SkippedBootSectorResults() const {
    json11::Json::object retVal;
    const auto boot_sectors = GetBootsectorResults();
    for (const auto &[device, result] : boot_sectors.object_items()) {
        if (Utils::is_skipped_or_error(result["scan_results"]["scan_all_result_i"].int_value())) {
            retVal.insert({ device, result });
        }
    }
    return retVal;
}

json11::Json::array DatabaseModel::SkippedBootSectorRows(std::string uuid) const {
    json11::Json::array retVal;
    // Keep the result alive: array_items() hands back a reference into it, which a range-for
    // over the call expression alone would leave dangling.
    const auto boot_sectors = ShortenBootsectorResults(uuid);
    for (const auto &row : boot_sectors.array_items()) {
        if (row["skipped"].bool_value()) {
            retVal.push_back(row);
        }
    }
    return retVal;
}

double DatabaseModel::clean_bootsector_total() const {
    auto q = R"(select DISTINCT count(*) from bootsector where result like '%"clean": true,%')";
    int retVal{ 0 };
    try {
        SQLite::Statement query(*_db, q);
        while (query.executeStep()) {
            retVal = query.getColumn(0).getInt();
        }

        return retVal;
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
        return retVal;
    }
}

// Firmware
void DatabaseModel::InsertFirmwareResult(const std::string &firmware_dumpfile, const json11::Json &result) {
    auto q = "INSERT INTO firmware(firmware_dumpfile, result) VALUES(?1, ?2)";
    try {
        SQLite::Statement query(*_db, q);
        SQLite::bind(query, firmware_dumpfile, result.dump());
        query.exec();
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
    }
}

json11::Json DatabaseModel::GetFirmwareResults() const {
    auto q = "SELECT * FROM firmware";
    try {
        SQLite::Statement query(*_db, q);
        json11::Json::object result;
        while (query.executeStep()) {
            auto block_device = query.getColumn("firmware_dumpfile").getString();
            auto value = JsonParse(query.getColumn("result").getString());
            result.insert({ block_device, value });
        }

        return result;
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
    }
    return {};
}

bool DatabaseModel::IsBlockedFile(std::string uuid, std::string filename) const {
    auto q = "SELECT * FROM files where filename=?1 AND uuid=?2 AND (infected=1 OR vulnerable=1 OR dlp=1 OR result=\"Skipped\")";
    try {
        SQLite::Statement query(*_db, q);
        SQLite::bind(query, filename, uuid);
        return query.executeStep();
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), filename);
        return true;
    }
}

bool DatabaseModel::IsCleanFile(std::string uuid, std::string filepath) const {
    //auto q = "SELECT * FROM clean_files where filepath=?1 AND uuid=?2";
    auto q = "SELECT * FROM clean_files where filepath=?1";
    try {
        SQLite::Statement query(*_db, q);
        //SQLite::bind(query, filepath, uuid);
        SQLite::bind(query, filepath);
        return query.executeStep();
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), filepath);
        return true;
    }
}
/*
https://www.sqlite.org/lang_expr.html -> part 5
*/
int DatabaseModel::TotalCleanFile(std::string uuid, std::string prefix_path, std::string hash) const {
    std::stringstream prefix_ss;
    prefix_ss << "%";
    prefix_ss << prefix_path;
    prefix_ss << "%";
    std::string prefix_str = prefix_ss.str();

    auto q = simple_format(R"END(SELECT DISTINCT COUNT(*) FROM clean_files where (filepath like '%'))END", prefix_str);
    if (!hash.empty()) {
        std::stringstream hash_ss;
        hash_ss << "%";
        hash_ss << hash;
        hash_ss << "%";
        std::string hash_str = hash_ss.str();
        q = simple_format(R"END(SELECT DISTINCT COUNT(*) FROM clean_files where (json_extract(json, '$.file_info.md5') like '%') or (json_extract(json, '$.file_info.sha1') like '%') or (json_extract(json, '$.file_info.sha256') like '%'))END", hash_str, hash_str, hash_str);
    }
    int retVal{ 0 };
    try {
        SQLite::Statement query(*_db, q);
        //SQLite::bind(query, prefix_str);
        while (query.executeStep()) {
            retVal = query.getColumn(0).getInt();
        }

        return retVal;
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
        return retVal;
    }
}

/*
[input]:  uuid, filepath, one or many options ("infected", "vulnerable", "dlp", "coo") in vector format: {"infected"}
[output]: true/false
*/
bool DatabaseModel::FileResultCheck(std::string uuid, std::string filename, json11::Json::array options) const {
    std::string q = "SELECT * FROM files where filename=?1 AND uuid=?2";
    if (!options.empty()) {
        std::string cmd;
        for (const auto &option : options) {
            cmd += simple_format("%=1 OR ", option.string_value());
        }
        cmd.erase(cmd.end() - 4, cmd.end());

        q += simple_format(" AND (%)", cmd);
    }
    try {
        SQLite::Statement query(*_db, q);
        SQLite::bind(query, filename, uuid);
        return query.executeStep();
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), filename);
        return false;
    }
}

/*
[input]:  uuid, filepath
[output]: {}, "infected", "vulnerable", "dlp", "coo"
*/
json11::Json DatabaseModel::GetFileResult(std::string uuid, std::string filename) const {
    auto q = "SELECT * FROM files where filename=?1 AND uuid=?2";
    try {
        SQLite::Statement query(*_db, q);
        SQLite::bind(query, filename, uuid);
        while (query.executeStep()) {
            std::vector<std::string> column_names{ "infected", "vulnerable", "dlp", "coo" };
            for (const auto &column_name : column_names) {
                if (query.getColumn(column_name.c_str()).getUInt() == 1) {
                    return column_name;
                }
            }
        }
        return json11::Json::object{};
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), filename);
        return json11::Json::object{};
    }
}

/*
[input]:  uuid, prefix_path, one or many options ("infected", "vulnerable", "dlp", "coo") in vector format: {"infected"}
[output]: {}, vector of filepaths

[ref]:    https://www.sqlite.org/lang_expr.html -> part 5
[notes]:  The REGEXP operator is a special syntax for the regexp() user function.
          No regexp() user function is defined by default and so use of the REGEXP operator will normally result in an error message.
          -> will be update later
*/
json11::Json DatabaseModel::GetAllFilesByPrefixPathAndOptions(std::string uuid, std::string prefix_path, json11::Json::array options) const {
    std::stringstream prefix_ss;
    prefix_ss << prefix_path;
    prefix_ss << "%";
    std::string prefix_str = prefix_ss.str();

    std::string q = simple_format("SELECT filename FROM files where (uuid=?1) AND (filename like ?2)");
    if (!options.empty()) {
        std::string cmd;
        for (const auto &option : options) {
            cmd += simple_format("%=1 OR ", option.string_value());
        }
        cmd.erase(cmd.end() - 4, cmd.end());

        q += simple_format(" AND (%)", cmd);
    }

    try {
        SQLite::Statement query(*_db, q);
        SQLite::bind(query, uuid, prefix_str);
        json11::Json::array retVal{};
        while (query.executeStep()) {
            auto filename = query.getColumn(0).getString();
            retVal.push_back(filename);
        }

        return json11::Json(retVal);
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
        return json11::Json();
    }
}

int DatabaseModel::CountAllFilesByPrefixPathAndOptions(std::string uuid, std::string prefix_path, json11::Json::array options) const {
    std::stringstream prefix_ss;
    prefix_ss << prefix_path;
    prefix_ss << "%";
    std::string prefix_str = prefix_ss.str();

    std::string q = simple_format("SELECT DISTINCT COUNT(*) FROM files where (uuid=?1) AND (filename like ?2)");
    if (!options.empty()) {
        std::string cmd;
        for (const auto &option : options) {
            cmd += simple_format("%=1 OR ", option.string_value());
        }
        cmd.erase(cmd.end() - 4, cmd.end());

        q += simple_format(" AND (%)", cmd);
    }
    int retVal = 0;
    try {
        SQLite::Statement query(*_db, q);
        SQLite::bind(query, uuid, prefix_str);
        while (query.executeStep()) {
            retVal = query.getColumn(0).getInt();
        }
        return retVal;
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
        return retVal;
    }
}

json11::Json DatabaseModel::GetAllBlockedFiles(std::string uuid) const {
    auto q = "SELECT filename FROM files where uuid=?1 AND (infected=1 OR vulnerable=1 OR dlp=1 OR result=\"Skipped\")";
    try {
        SQLite::Statement query(*_db, q);
        SQLite::bind(query, uuid);
        json11::Json::array blockedFiles;
        while (query.executeStep()) {
            auto filename = query.getColumn(0).getString();
            blockedFiles.push_back(filename);
        }

        return json11::Json(blockedFiles);
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
        return json11::Json();
    }
}

int DatabaseModel::GetAllNOTCleanFiles(FileSection fs, std::string prefix_path, std::string hash) const {
    std::stringstream prefix_ss;
    prefix_ss << "%";
    prefix_ss << prefix_path;
    prefix_ss << "%";
    std::string prefix_str = prefix_ss.str();

    auto selector = FileSelector(fs, 0, -1);
    auto q = simple_format(R"END(SELECT COUNT(DISTINCT filename) FROM files where filename like '%' %)END", prefix_str, selector);
    if (!hash.empty()) {
        std::stringstream hash_ss;
        hash_ss << "%";
        hash_ss << hash;
        hash_ss << "%";
        std::string hash_str = hash_ss.str();
        q = simple_format(R"END(SELECT COUNT(DISTINCT filename) FROM files where (json_extract(json, '$.file_info.md5') like '%') or (json_extract(json, '$.file_info.sha1') like '%') or (json_extract(json, '$.file_info.sha256') like '%') %)END", hash_str, hash_str, hash_str, selector);
    }
    try {
        SQLite::Statement query(*_db, q);
        //SQLite::bind(query, prefix_str);
        if (query.executeStep()) {
            auto not_clean_total = query.getColumn(0).getUInt();
            return not_clean_total;
        }
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
        return 0;
    }
    return 0; // unreachable, just to satisfy the compiler
}

double DatabaseModel::GetSize(double &total_number, FileSection fs, std::string prefix_path, std::string hash) const {
    double total_size = 0;
    total_number = GetAllNOTCleanFiles(fs, prefix_path, hash);
    std::stringstream prefix_ss;
    prefix_ss << "%";
    prefix_ss << prefix_path;
    prefix_ss << "%";
    std::string prefix_str = prefix_ss.str();

    auto selector = FileSelector(fs, 0, -1);
    //auto q = simple_format("SELECT json FROM files where (filename like ?1) %", selector);
    std::string q = simple_format(R"END(select sum (json_extract(json,'$.file_info.file_size')) as total_size from files where (filename like '%') %)END", prefix_str, selector);
    if (!hash.empty()) {
        std::stringstream hash_ss;
        hash_ss << "%";
        hash_ss << hash;
        hash_ss << "%";
        std::string hash_str = hash_ss.str();
        q = simple_format(R"END(select sum (json_extract(json,'$.file_info.file_size')) as total_size from files where (json_extract(json, '$.file_info.md5') like '%') or (json_extract(json, '$.file_info.sha1') like '%') or (json_extract(json, '$.file_info.sha256') like '%') %)END", hash_str, hash_str, hash_str, selector);
    }
    try {
        SQLite::Statement query(*_db, q);
        //SQLite::bind(query, prefix_str);
        while (query.executeStep()) {
            total_size = query.getColumn("total_size");
        }
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
    }

    return total_size;
}

json11::Json DatabaseModel::GetAllBlockedFilesDetail(std::string uuid, FileSection fs, int limit, int offset) const {
    auto active_engines = GetEngineStatus().array_items();
    //auto q = "SELECT filename,json,infected,vulnerable,dlp,coo FROM files where uuid=?1 AND (infected=1 OR vulnerable=1 OR dlp=1 OR result=\"Skipped\")";
    //auto q = "SELECT filename,json,result,infected,vulnerable,dlp,coo FROM files where (infected=1 OR vulnerable=1 OR dlp=1 OR result=\"Skipped\")";
    auto selector = FileSelector(fs, limit, offset);
    auto q = simple_format("SELECT filename,json,result,infected,vulnerable,dlp FROM files where true %", selector);
    try {
        SQLite::Statement query(*_db, q);
        //SQLite::bind(query, uuid);
        json11::Json::object blockedFiles;
        while (query.executeStep()) {
            auto filename = query.getColumn("filename").getString();
            auto json_string = query.getColumn("json").getString();
            auto result = JsonParse(json_string).object_items();
            auto skipped = (query.getColumn("result").getString() == "Skipped");
            auto infected = (query.getColumn("infected").getInt64() == 1);
            auto vulnerable = (query.getColumn("vulnerable").getInt64() == 1);
            auto dlp = (query.getColumn("dlp").getInt64() == 1);
            std::string last_scanned = result["scan_results"]["start_time"].string_value();
            std::string scan_all_result_a = result["scan_results"]["scan_all_result_a"].string_value();

            json11::Json::object tmp{
                { "file_name", fs::path(filename).filename().string() },
                { "file_path", filename },
                { "file_size", result["file_info"]["file_size"].number_value() },
                { "sha256", result["file_info"]["sha256"].string_value() },
                { "sha1", result["file_info"]["sha1"].string_value() },
                { "md5", result["file_info"]["md5"].string_value() },
                //{"last_modified", result["last_modified"].string_value()},
                { "last_scanned", last_scanned },
                { "skipped", skipped },
                { "infected", infected },
                { "vulnerable", vulnerable },
                { "dlp", dlp },
                { "coo", result["coo"]["coo"].string_value() },
                { "processing_time", result["process_info"]["processing_time"].int_value() },
                { "clean", result["clean"].bool_value() },
                { "detected_engine", result["detected_engine"].string_value() },
                { "scan_details", reduced_scan_detail(result["scan_results"]["scan_details"].object_items(), active_engines).array_items() },
                { "checked", false } /* hard code for UI */
            };
            if (scan_all_result_a != "No Threat Detected" && skipped) {
                tmp["scan_all_result_a"] = scan_all_result_a;
            }
            if (result.find("vulnerability_info") != result.end()) {
                tmp["vulnerability_info"] = result["vulnerability_info"]["result"]["detected_product"]["vulnerabilities"].array_items();
            }
            if (result.find("dlp_info") != result.end()) {
                tmp["dlp_info_hits"] = result["dlp_info"]["hits"].object_items();
            }
            auto file_path_hash = std::hash<std::string>{}(filename);
            blockedFiles.insert({ std::to_string(file_path_hash), tmp });
        }

        return blockedFiles;
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
        return json11::Json();
    }
}

json11::Json DatabaseModel::GetAllCleanFilesDetail(std::string uuid, int limit, int offset, std::string prefix) const {
    //auto q = "SELECT filename,hash FROM clean_files where uuid=?1";
    std::string q = "SELECT filepath,json FROM clean_files";
    if (limit > 0) {
        q += simple_format(" LIMIT %", limit);
    }

    if (offset >= 0) {
        q += simple_format(" OFFSET %", offset);
    }
    try {
        SQLite::Statement query(*_db, q);
        //SQLite::bind(query, uuid);
        json11::Json::object cleanFiles;
        while (query.executeStep()) {
            auto filepath = query.getColumn("filepath").getString();
            auto json_string = query.getColumn("json").getString();
            auto result = JsonParse(json_string).object_items();

            auto file_name = result["file_info"].is_null() ? fs::path(filepath).filename().string() : result["file_info"]["display_name"].string_value();
            auto file_size = result["file_info"].is_null() ? result["file_size"].number_value() : result["file_info"]["file_size"].number_value();
            std::string last_scanned;
            std::string scan_all_result_a;
            if (result["scan_results"].is_null()) {
                last_scanned = result["last_scanned"].string_value();
            } else {
                last_scanned = result["scan_results"]["start_time"].string_value();
                scan_all_result_a = result["scan_results"]["scan_all_result_a"].string_value();
            }
            auto sha256 = result["file_info"].is_null() ? result["sha256"].string_value() : result["file_info"]["sha256"].string_value();
            auto sha1 = result["file_info"].is_null() ? result["sha1"].string_value() : result["file_info"]["sha1"].string_value();
            auto md5 = result["file_info"].is_null() ? result["md5"].string_value() : result["file_info"]["md5"].string_value();

            json11::Json::object tmp{
                { "file_name", file_name },
                { "file_path", filepath },
                { "file_size", file_size },
                { "last_scanned", last_scanned },
                { "sha256", sha256 },
                { "sha1", sha1 },
                { "md5", md5 },
                { "processing_time", result["process_info"]["processing_time"].int_value() },
                { "clean", result["clean"].bool_value() },
                { "detected_engine", result["detected_engine"].string_value() },
                { "checked", false } /* hard code for UI */
            };
            if (scan_all_result_a != "No Threat Detected") {
                tmp["scan_all_result_a"] = scan_all_result_a;
            }
            auto file_path_hash = std::hash<std::string>{}(filepath);
            cleanFiles.insert({ std::to_string(file_path_hash), tmp });
        }

        return cleanFiles;
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
        return json11::Json();
    }
}

json11::Json DatabaseModel::GetSizeCleanFiles(std::string uuid) const {
    //auto q = "SELECT filename,hash FROM clean_files where uuid=?1";
    auto q = "SELECT filepath,json FROM clean_files";
    try {
        SQLite::Statement query(*_db, q);
        //SQLite::bind(query, uuid);
        json11::Json::object cleanFiles;
        while (query.executeStep()) {
            auto filepath = query.getColumn("filepath").getString();
            auto json_string = query.getColumn("json").getString();
            auto result = JsonParse(json_string).object_items();
            auto file_path_hash = std::hash<std::string>{}(filepath);
            cleanFiles.insert({ std::to_string(file_path_hash), result["file_info"]["file_size"].number_value() });
        }
        return cleanFiles;
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
        return json11::Json();
    }
}

double DatabaseModel::GetSizeAndNumberOfCleanFiles(double &clean_file_total, std::string prefix_path, std::string hash) const {
    double size_total = 0;
    clean_file_total = TotalCleanFile("", prefix_path, hash);

    std::stringstream prefix_ss;
    prefix_ss << "%";
    prefix_ss << prefix_path;
    prefix_ss << "%";
    std::string prefix_str = prefix_ss.str();

    //auto q = "SELECT json FROM clean_files where filepath like ?1";
    std::string q = simple_format(R"END(select sum (json_extract(json,'$.file_info.file_size')) as total_size from clean_files where filepath like '%')END", prefix_str);
    if (!hash.empty()) {
        std::stringstream hash_ss;
        hash_ss << "%";
        hash_ss << hash;
        hash_ss << "%";
        std::string hash_str = hash_ss.str();
        q = simple_format(R"END(select sum (json_extract(json,'$.file_info.file_size')) as total_size from clean_files where (json_extract(json, '$.file_info.md5') like '%') or (json_extract(json, '$.file_info.sha1') like '%') or (json_extract(json, '$.file_info.sha256') like '%'))END", hash_str, hash_str, hash_str);
    }
    try {
        SQLite::Statement query(*_db, q);
        //SQLite::bind(query, prefix_str);
        json11::Json::object cleanFiles;
        while (query.executeStep()) {
            size_total = query.getColumn("total_size");
        }
        return size_total;
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
        return size_total;
    }
}

json11::Json DatabaseModel::GetAllCleanFilePaths(std::string uuid) const {
    //auto q = "SELECT filename,hash FROM clean_files where uuid=?1";
    auto q = "SELECT filepath FROM clean_files";
    try {
        SQLite::Statement query(*_db, q);
        //SQLite::bind(query, uuid);
        json11::Json::object cleanFiles;
        while (query.executeStep()) {
            auto filepath = query.getColumn("filepath").getString();
            auto file_path_hash = std::hash<std::string>{}(filepath);
            cleanFiles.insert({ std::to_string(file_path_hash), "" });
        }
        return cleanFiles;
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
        return json11::Json();
    }
}

json11::Json DatabaseModel::GetAllInfectedFiles(std::string uuid) const {
    auto q = "SELECT filename FROM files where uuid=?1 AND (infected=1)";
    try {
        SQLite::Statement query(*_db, q);
        SQLite::bind(query, uuid);
        json11::Json::array infectedFiles;
        while (query.executeStep()) {
            auto filename = query.getColumn(0).getString();
            infectedFiles.push_back(filename);
        }

        return json11::Json(infectedFiles);
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
        return json11::Json();
    }
}

void DatabaseModel::Exec(string query, bool logInfo) const {
    // Every Clear*/Vacuum path funnels through here. VACUUM cannot run inside a
    // transaction at all, and a DELETE that is meant to empty a table must not
    // race an open batch that would then commit rows back into it.
    FlushInserts();

    int rowCount;
    try {
        rowCount = _db->exec(query);
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:Exception: " << query, e.getErrorCode(), e.what());
        return;
    }

    if (logInfo)
        alwaysLogAsInfo("Database Query", rowCount, query);
    else
        alwaysLogAsTrace("Database Query", rowCount, query);
}

Database *Database::Instance() {
    static Database *instance = new Database;
    return instance;
}

// json11::Json::object Database::Settings()
// {
//     return _mdSettings->Settings();
// }

// void Database::SetSettings(json11::Json::object settings)
// {
//     _mdSettings->SetSettings(settings);
// }

std::string Database::GetReportPath() {
    return MdSettingsProxy::Instance().GetReportPath();
}

std::string Database::GetDatabaseFullPath() const {
    return _database_folder + _database_name;
}

Database::Database() :
        _database_folder(""),
        _database_name("database.db3") {
    auto resetSchemaScript = R"SQL(
        DROP TABLE IF EXISTS files
        DROP TABLE IF EXISTS archive_children
        DROP TABLE IF EXISTS clean_files
        DROP TABLE IF EXISTS scans
        DROP TABLE IF EXISTS vulnerabilities
        DROP TABLE IF EXISTS dlp
        DROP TABLE IF EXISTS workflow
        DROP TABLE IF EXISTS settings
        DROP TABLE IF EXISTS integrity
        DROP TABLE IF EXISTS bootsector
        DROP TABLE IF EXISTS firmware

        CREATE TABLE IF NOT EXISTS files(filename TEXT, json TEXT, uuid TEXT, result TEXT, infected BOOL, vulnerable BOOL, dlp BOOL, coo BOOL)
        CREATE TABLE IF NOT EXISTS archive_children(uuid TEXT, root_filepath TEXT, root_sha256 TEXT, filepath TEXT, json TEXT, infected BOOL, vulnerable BOOL, dlp BOOL, coo BOOL)
        CREATE TABLE IF NOT EXISTS scans(start_time INT, stop_time INT, paths TEXT, allowed INT, blocked INT, infected INT, vulnerable INT, dlp INT, coo INT, files INT, skipped INT, device_info TEXT, uuid TEXT, canceled BOOL, cancel_reason TEXT, engine_status TEXT, scan_mode TEXT, disks TEXT, baseline_stop_time INT, path_information TEXT, final_verdict TEXT, diff_scan_info TEXT, verdict_reasons TEXT)
        CREATE TABLE IF NOT EXISTS clean_files(filepath TEXT, json TEXT)
        CREATE TABLE IF NOT EXISTS settings(uuid TEXT, configuration TEXT)
        CREATE TABLE IF NOT EXISTS vulnerabilities(uuid TEXT, cve TEXT, severity TEXT, severity_index INT, json TEXT)
        CREATE TABLE IF NOT EXISTS dlp(scan_uuid TEXT, dlp_uuid TEXT, dlp_type_key TEXT, certainty_score INT, json TEXT)
        CREATE TABLE IF NOT EXISTS workflow(uuid TEXT, options TEXT)
        CREATE TABLE IF NOT EXISTS integrity(filename TEXT, hash TEXT)
        CREATE TABLE IF NOT EXISTS bootsector(block_device TEXT, result TEXT)
        CREATE TABLE IF NOT EXISTS firmware(firmware_dumpfile TEXT, result TEXT)
        CREATE UNIQUE INDEX files_index ON files(filename)
        CREATE INDEX archive_children_root_index ON archive_children(root_filepath)
        CREATE UNIQUE INDEX clean_files_index ON clean_files(filepath)
        CREATE UNIQUE INDEX scans_index ON scans(uuid)
        CREATE UNIQUE INDEX workflow_index ON workflow(uuid)
        CREATE UNIQUE INDEX settings_index ON settings(uuid)
        CREATE UNIQUE INDEX vuln_index ON vulnerabilities(cve)
        CREATE UNIQUE INDEX dlp_index ON dlp(dlp_uuid)
        CREATE UNIQUE INDEX file_index ON integrity(filename)
        CREATE UNIQUE INDEX block_device_index ON bootsector(block_device)
        CREATE UNIQUE INDEX firmware_dumpfile_index ON firmware(firmware_dumpfile)
    )SQL";

    logMessage("starting db");
    // uint64_t condition = (uint64_t)12 * (uint64_t)1024 * (uint64_t)1024 * (uint64_t)1024;
    // if (ResourceMonitor::GetTotalRam() >= condition) {
    //     std::string output;
    //     std::string cmd = "mkdir -p /tmp/ramdisk 2>&1";
    //     if (0 != Utils::SimpleSpawn(cmd, output) || !output.empty()) {
    //         alwaysLogAsError("Can not create ramdisk folder", 0, output);
    //     }
    //     else {
    //         // drive is device name
    //         cmd = "mount -t tmpfs -o size=4096m drive /tmp/ramdisk";
    //         if (0 != Utils::SimpleSpawn(cmd, output) || !output.empty()) {
    //             alwaysLogAsError("Can not mount to ramdisk folder", 0, output);
    //         }
    //         else {
    //             _database_folder = "/tmp/ramdisk/";
    //             alwaysLogAsInfo("Have successfully created ramdisk", 0, {});
    //         }
    //     }
    // }
    try {
        _db = new SQLite::Database(_database_folder + _database_name, SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
        // _mdSettings = new MdSettingsProxy();

        // Drop table in between activations to make sure we can upgrade correctly, also previous scans should be cached
        // between same runs, but not between new runs. Previous reports should come from json.gz in /reports
        // Do not drop settings, those are persistent
        ExecNewLineScript(resetSchemaScript);
        // Defer commits on the per-file insert path. database.db3 is opened above
        // with no pragmas, so it runs the SQLite defaults journal_mode=DELETE +
        // synchronous=FULL and each autocommit INSERT costs a journal create plus
        // fsync. Bounded at 256 rows, with no time bound -- see InsertBatch::Full;
        // nothing on this database survives a crash to be protected, because the
        // schema script above DROPs the tables on every activation. DoneScan flushes
        // before mksquashfs copies this file into the report.
        SetInsertBatching(256);
    } catch (std::exception &e) {
        alwaysLogAsError("Database:Could not initialize database", 0, e.what());
        throw;
    }
}

// Executes a string/script where each statement is delimitated by a new line. Someday maybe we parse for semicolons
// lines starting with -- are comments
void Database::ExecNewLineScript(string script) {
    stringstream ss(script);
    while (!ss.eof()) {
        string cmd;
        std::getline(ss, cmd);

        if (cmd.empty() || cmd.length() < 2 || cmd.substr(0, 2) == "--")
            continue;
        _db->exec(cmd);
    }
}

void Database::backup() {
    namespace fs = std::filesystem;
    auto ntfs_path = fs::path(mdd::DeviceLayout::Data("backup/database.db3"));
    fs::create_directories(mdd::DeviceLayout::Data("backup"));
    auto current_path = fs::current_path() / "database.db3";
    fs::rename(current_path, ntfs_path);
}

void Database::restore() {
    namespace fs = std::filesystem;
    auto ntfs_path = fs::path(mdd::DeviceLayout::Data("backup/database.db3"));
    auto current_path = fs::current_path() / "database.db3";
    if (!fs::exists(ntfs_path)) {
        fs::create_directory(mdd::DeviceLayout::Data("backup"));
    }

    fs::rename(ntfs_path, current_path);
}

SimplifiedDatabaseModel::SimplifiedDatabaseModel() :
        _db(nullptr) {}

SimplifiedDatabaseModel::~SimplifiedDatabaseModel() {
    if (_db) {
        delete _db;
        _db = nullptr;
    }
}

json11::Json SimplifiedDatabaseModel::MakeJson(std::string input) const {
    auto json = JsonParse(input);

    if (json.is_null()) { // error
        alwaysLogAsError("MakeJson", 0, json);
        return {};
    }

    return json;
}

void SimplifiedDatabaseModel::Exec(std::string query, bool logInfo) const {
    int rowCount;
    try {
        rowCount = _db->exec(query);
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:Exception: " << query, e.getErrorCode(), e.what());
        return;
    }

    if (logInfo)
        alwaysLogAsInfo("Database Query", rowCount, query);
    else
        alwaysLogAsTrace("Database Query", rowCount, query);
}

AuthenDatabase &AuthenDatabase::Instance() {
    static AuthenDatabase instance;
    return instance;
}

AuthenDatabase::AuthenDatabase() :
        _database_folder(""),
        _database_name("authen.db3") {
    auto resetSchemaScript = R"SQL(
        CREATE TABLE IF NOT EXISTS authen_info (id INTEGER PRIMARY KEY AUTOINCREMENT, encrypted_key_1 BLOB, encrypted_key_2 BLOB, iv BLOB, tag BLOB);
        CREATE UNIQUE INDEX IF NOT EXISTS authen_info_index ON authen_info(id);
    )SQL";

    logMessage("starting authen db");
    try {
        std::error_code ec;
        fs::create_directories(fs::path(_database_folder), ec);
        _db = new SQLite::Database(_database_folder + _database_name, SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);

        // Drop table in between activations to make sure we can upgrade correctly, also previous scans should be cached
        // between same runs, but not between new runs. Previous reports should come from json.gz in /reports
        // Do not drop settings, those are persistent
        ExecNewLineScript(resetSchemaScript);
    } catch (std::exception &e) {
        logWrite(LogLevel::error, 0, "Database:Could not initialize database", e.what());
        std::cerr << simple_format("Database:Could not initialize database: %", e.what()) << std::endl;
        throw;
    }
}

// Executes a string/script where each statement is delimitated by a new line. Someday maybe we parse for semicolons
// lines starting with -- are comments
void AuthenDatabase::ExecNewLineScript(std::string script) {
    std::stringstream ss(script);
    while (!ss.eof()) {
        std::string cmd;
        std::getline(ss, cmd);

        if (cmd.empty() || cmd.length() < 2 || cmd.substr(0, 2) == "--")
            continue;
        _db->exec(cmd);
    }
}

void AuthenDatabase::ClearAuthenInfo() const { Exec("DELETE FROM authen_info"); }

void AuthenDatabase::Clear() const {
    ClearAuthenInfo();
}

void AuthenDatabase::InsertSerial(const std::string &serial, const std::string &vendor) {
    if (db_authen_check(serial)) {
        return;
    }
    unsigned char iv[AES_IV_SIZE];
    RAND_bytes(iv, AES_IV_SIZE); // Generate IV
    unsigned char tag[AES_TAG_SIZE];
    // Encrypt serial
    std::string encryptedData1 = Encryption::encryptAES(serial, iv, tag);
    std::string encryptedData2 = Encryption::encryptAES(vendor, iv, tag);
    auto q = "INSERT INTO authen_info (encrypted_key_1, encrypted_key_2, iv, tag) VALUES (?, ?, ?, ?)";
    try {
        SQLite::Statement query(*_db, q);
        query.bind(1, encryptedData1);
        query.bind(2, encryptedData2);
        query.bind(3, std::string((char *)iv, AES_IV_SIZE));
        query.bind(4, std::string((char *)tag, AES_TAG_SIZE));
        query.exec();
    } catch (const SQLite::Exception &e) {
        logWrite(LogLevel::error, e.getErrorCode(), "Database:" << q << " Exception:" << e.what(), {});
    }
}

bool AuthenDatabase::db_authen_check(const std::string &serial) {
    auto q = "SELECT encrypted_key_1, encrypted_key_2, iv, tag FROM authen_info ORDER BY id DESC";
    SQLite::Statement query(*_db, q);
    try {
        while (query.executeStep()) {
            std::string encryptedData1 = query.getColumn(0).getString();
            std::string encryptedData2 = query.getColumn(1).getString();
            std::string ivStr = query.getColumn(2).getString();
            std::string tagStr = query.getColumn(3).getString();
            unsigned char iv[AES_IV_SIZE];
            unsigned char tag[AES_TAG_SIZE];
            memcpy(iv, ivStr.data(), AES_IV_SIZE);
            memcpy(tag, tagStr.data(), AES_TAG_SIZE);
            auto decoded_sn = Encryption::decryptAES(encryptedData1, iv, tag);
            auto decoded_vendor = Encryption::decryptAES(encryptedData2, iv, tag);
            if (decoded_sn == serial && Utils::physical_check({ decoded_sn, mdd::DeviceLayout::Os() }, { decoded_vendor })) {
                return true;
            }
        }
        return false;
    } catch (const SQLite::Exception &e) {
        logWrite(LogLevel::error, e.getErrorCode(), "Database:" << q << " Exception:" << e.what(), serial);
        return false;
    }
}

PostActionDatabase &PostActionDatabase::Instance() {
    static PostActionDatabase instance;
    return instance;
}

std::string PostActionDatabase::GetReportPath(const std::string &actionid) const {
    namespace fs = std::filesystem;
    return (fs::current_path().string() + actionid + ".csv");
}

std::string PostActionDatabase::GetDatabaseFullPath() const {
    return _database_folder + _database_name;
}

json11::Json PostActionDatabase::GetAllFiles(const std::string &actionid) const {
    return GetAllFilesByState(actionid, { states[State::VERIFIED], states[State::FAILED] });
}

std::string PostActionDatabase::GetUuid() const {
    return _uuid;
}

void PostActionDatabase::SetUuid(const std::string &uuid) {
    _uuid = uuid;
}

std::string PostActionDatabase::GetRptName() const {
    return mdd::DeviceLayout::Data("reports/" + _rpt_name + "_post_action.csv");
}

std::string PostActionDatabase::MakeFullPath(const std::string &rpt_name) const {
    return mdd::DeviceLayout::Data("reports/" + rpt_name + ".csv");
}

void PostActionDatabase::SetRptName(const std::string &rpt_name) {
    _rpt_name = rpt_name;
}

PostActionDatabase::PostActionDatabase() :
        _database_folder(mdd::DeviceLayout::Data("backup/")),
        _database_name("post_actions.db3") {
    auto resetSchemaScript = R"SQL(
        CREATE TABLE IF NOT EXISTS export(actionid TEXT, src_path TEXT, dst_path TEXT, state TEXT, src_uuid TEXT, dst_uuid TEXT, dst_url TEXT, deleted INT, md5 TEXT, sha1 TEXT, sha256 TEXT, file_size INT, result TEXT, infected BOOL, vulnerable BOOL, dlp BOOL, coo BOOL)
        CREATE TABLE IF NOT EXISTS summary(actionid TEXT, start_time INT, stop_time INT, zipname TEXT, total_files INT, file_id TEXT, zip_size TEXT, report_uuid TEXT, pwd TEXT, restored INT, host_name TEXT, infected INT,vulnerable INT,dlp INT,skipped INT,coo INT)
        CREATE UNIQUE INDEX IF NOT EXISTS summary_index ON summary(actionid)
    )SQL";

    logMessage("starting post actions db");
    try {
        std::error_code ec;
        fs::create_directories(fs::path(_database_folder), ec);
        _db = new SQLite::Database(_database_folder + _database_name, SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);

        // Drop table in between activations to make sure we can upgrade correctly, also previous scans should be cached
        // between same runs, but not between new runs. Previous reports should come from json.gz in /reports
        // Do not drop settings, those are persistent
        ExecNewLineScript(resetSchemaScript);
    } catch (std::exception &e) {
        alwaysLogAsError("Database:Could not initialize database", 0, e.what());
        throw;
    }
}

// Executes a string/script where each statement is delimitated by a new line. Someday maybe we parse for semicolons
// lines starting with -- are comments
void PostActionDatabase::ExecNewLineScript(std::string script) {
    stringstream ss(script);
    while (!ss.eof()) {
        string cmd;
        std::getline(ss, cmd);

        if (cmd.empty() || cmd.length() < 2 || cmd.substr(0, 2) == "--")
            continue;
        _db->exec(cmd);
    }
}

void PostActionDatabase::backup() {
    namespace fs = std::filesystem;
    auto ntfs_path = fs::path(mdd::DeviceLayout::Data("backup/post_actions.db3"));
    fs::create_directories(mdd::DeviceLayout::Data("backup"));
    auto current_path = fs::current_path() / "post_actions.db3";
    if (fs::exists(current_path))
        fs::rename(current_path, ntfs_path);
}

void PostActionDatabase::restore() {
    namespace fs = std::filesystem;
    auto ntfs_path = fs::path(mdd::DeviceLayout::Data("backup/post_actions.db3"));
    auto current_path = fs::current_path() / "post_actions.db3";
    if (!fs::exists(ntfs_path)) {
        fs::create_directory(mdd::DeviceLayout::Data("backup"));
    }
    if (fs::exists(ntfs_path)) {
        std::error_code ec;
        fs::rename(ntfs_path, current_path, ec);
        alwaysLogAsInfo(ec.message(), 0, {});
    }
}

/*
[input]:  post_action_id, export_files: vector of json object {src_path, dst_path, state, src_uuid, dst_uuid, dst_url}
[output]: none
*/
void PostActionDatabase::InsertFilesWithState(const std::string &post_action_id, const json11::Json &export_files) {
    logMessage("Inserting export files");

    if (export_files.array_items().empty()) {
        alwaysLogAsError("empty data insert", 0, {});
        return;
    }

    std::string src_path, dst_path, state, src_uuid, dst_uuid, dst_url, md5, sha1, sha256;
    double file_size;
    int deleted;
    auto q = "INSERT INTO export(actionid, src_path, dst_path, state, src_uuid, dst_uuid, dst_url, deleted, md5, sha1, sha256, file_size, result, infected, vulnerable, dlp, coo) VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13, ?14, ?15, ?16, ?17)";

    try {
        std::lock_guard<std::mutex> guard(_lockDatabaseTransaction);
        SQLite::Transaction transaction(*_db);
        SQLite::Statement query(*_db, q);

        for (const auto &ele : export_files.array_items()) {
            src_path = ele["src_path"].string_value();
            dst_path = ele["dst_path"].string_value();
            state = ele["state"].string_value();
            src_uuid = ele["src_uuid"].string_value();
            dst_uuid = ele["dst_uuid"].string_value();
            dst_url = ele["dst_url"].string_value();
            deleted = ele["deleted"].int_value();
            md5 = ele["md5"].string_value();
            sha1 = ele["sha1"].string_value();
            sha256 = ele["sha256"].string_value();
            file_size = ele["file_size"].number_value();
            auto result = ele["result"].string_value();
            auto infected = ele["infected"].int_value();
            auto vulnerable = ele["vulnerable"].int_value();
            auto dlp = ele["dlp"].int_value();
            auto coo = ele["coo"].int_value();

            SQLite::bind(query, post_action_id, src_path, dst_path, state, src_uuid, dst_uuid, dst_url, deleted, md5, sha1, sha256, file_size, result, infected, vulnerable, dlp, coo);
            query.exec();
            query.reset();
        }

        transaction.commit();
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), Json(export_files).dump());
    }
}

int PostActionDatabase::GetTotalFilesByState(const std::string &post_action_id, const json11::Json::array &states, const std::string &prefix_path) const {
    std::stringstream prefix_ss;
    prefix_ss << prefix_path;
    prefix_ss << "%";
    std::string prefix_str = prefix_ss.str();

    std::string q = simple_format("SELECT DISTINCT COUNT(*) FROM export where (actionid=?1) AND (src_path like ?2)");
    if (!states.empty()) {
        std::string cmd;
        for (const auto &state : states) {
            cmd += simple_format("state='%' OR ", state.string_value());
        }
        cmd.erase(cmd.end() - 4, cmd.end());

        q += simple_format(" AND (%)", cmd);
    }

    int retVal{ 0 };

    try {
        SQLite::Statement query(*_db, q);
        SQLite::bind(query, post_action_id, prefix_str);
        while (query.executeStep()) {
            retVal = query.getColumn(0).getInt();
        }

        return retVal;
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
        return retVal;
    }
}

json11::Json PostActionDatabase::GetAllFilesByState(const std::string &post_action_id, const json11::Json::array &states, const std::string &prefix_path) const {
    std::stringstream prefix_ss;
    prefix_ss << prefix_path;
    prefix_ss << "%";
    std::string prefix_str = prefix_ss.str();

    std::string q = simple_format("SELECT src_path, dst_path, state, src_uuid, dst_uuid, dst_url, deleted, md5, file_size FROM export where (actionid=?1) AND (src_path like ?2)");
    if (!states.empty()) {
        std::string cmd;
        for (const auto &state : states) {
            cmd += simple_format("state='%' OR ", state.string_value());
        }
        cmd.erase(cmd.end() - 4, cmd.end());

        q += simple_format(" AND (%)", cmd);
    }

    try {
        SQLite::Statement query(*_db, q);
        SQLite::bind(query, post_action_id, prefix_str);
        json11::Json::array retVal{};
        while (query.executeStep()) {
            auto src_path = query.getColumn(0).getString();
            auto dst_path = query.getColumn(1).getString();
            auto state = query.getColumn(2).getString();
            auto src_uuid = query.getColumn(3).getString();
            auto dst_uuid = query.getColumn(4).getString();
            auto dst_url = query.getColumn(5).getString();
            auto deleted = query.getColumn(6).getInt();
            auto md5 = query.getColumn("md5").getString();
            auto file_size = query.getColumn(8).getInt();
            retVal.push_back(json11::Json::object{ { "src_path", src_path }, { "dst_path", dst_path }, { "state", state }, { "src_uuid", src_uuid }, { "dst_uuid", dst_uuid }, { "dst_url", dst_url }, { "deleted", deleted }, { "src_hash", md5 }, { "file_size", file_size } });
        }

        return json11::Json(retVal);
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
        return json11::Json();
    }
}

void PostActionDatabase::InsertSummaryInfo(const std::string &post_action_id, const int &start_time, const int &stop_time, const string &report_uuid, const string &host_name) {
    logMessage("Inserting export summary info");

    auto q = "INSERT INTO summary(actionid, start_time, stop_time, report_uuid, host_name) VALUES(?1, ?2, ?3, ?4, ?5)";

    try {
        std::lock_guard<std::mutex> guard(_lockDatabaseTransaction);
        SQLite::Transaction transaction(*_db);
        SQLite::Statement query(*_db, q);

        SQLite::bind(query, post_action_id, start_time, stop_time, report_uuid, host_name);
        query.exec();
        // query.reset();

        transaction.commit();
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
    }
}

void PostActionDatabase::UpdateStoptime(const std::string &post_action_id, const int &stop_time) {
    logMessage("Updating export summary info");

    auto q = "UPDATE summary SET stop_time = ?1 WHERE actionid = ?2";

    try {
        std::lock_guard<std::mutex> guard(_lockDatabaseTransaction);
        SQLite::Transaction transaction(*_db);
        SQLite::Statement query(*_db, q);

        SQLite::bind(query, stop_time, post_action_id);
        query.exec();
        // query.reset();

        transaction.commit();
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
    }
}

void PostActionDatabase::UpdateZipName(const std::string &post_action_id, const std::string &zipname, const std::string &file_id, const string &zip_size, const std::string &hashedPwd, const int &total) {
    logMessage("Updating export summary info");

    auto q = "UPDATE summary SET zipname = ?1, file_id = ?2, zip_size = ?3, pwd = ?4, total_files = ?5, restored = ?6 WHERE actionid = ?7";

    try {
        std::lock_guard<std::mutex> guard(_lockDatabaseTransaction);
        SQLite::Transaction transaction(*_db);
        SQLite::Statement query(*_db, q);

        SQLite::bind(query, zipname, file_id, zip_size, hashedPwd, total, 0, post_action_id);
        query.exec();
        // query.reset();

        transaction.commit();
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
    }
}

void PostActionDatabase::UpdateFileCount(const std::string &post_action_id, Database::FileSection type) {
    logMessage("Updating export summary info: file count");
    std::map<Database::FileSection, int> sum_map{ { Database::FileSection::INFECTED, 0 },
        { Database::FileSection::VULNERABLE, 0 },
        { Database::FileSection::DLP, 0 },
        { Database::FileSection::SKIPPED, 0 },
        { Database::FileSection::COO, 0 } };

    sum_map[type] = GetDeletedFilesTotal(post_action_id);

    auto q = "UPDATE summary SET infected = ?1, vulnerable = ?2, dlp = ?3, skipped = ?4, coo = ?5 WHERE actionid = ?6";

    try {
        std::lock_guard<std::mutex> guard(_lockDatabaseTransaction);
        SQLite::Transaction transaction(*_db);
        SQLite::Statement query(*_db, q);

        SQLite::bind(query, sum_map[Database::FileSection::INFECTED], sum_map[Database::FileSection::VULNERABLE], sum_map[Database::FileSection::DLP], sum_map[Database::FileSection::SKIPPED], sum_map[Database::FileSection::COO], post_action_id);
        query.exec();
        // query.reset();

        transaction.commit();
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
    }
}

void PostActionDatabase::UpdateDeletedState(const std::string &post_action_id, const std::string &src_path, int deleted) {
    logMessage("Updating export summary info");
    auto q = simple_format("UPDATE export SET deleted = '%' WHERE (actionid = '%') AND (src_path = '%')", deleted, post_action_id, src_path);
    try {
        std::lock_guard<std::mutex> guard(_lockDatabaseTransaction);
        SQLite::Transaction transaction(*_db);
        SQLite::Statement query(*_db, q);

        // SQLite::bind(query);
        query.exec();
        // query.reset();

        transaction.commit();
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
    }
}

void PostActionDatabase::UpdateRestoredState(const std::string &fileId, int restored) {
    logMessage("Updating export summary info");
    auto q = simple_format("UPDATE summary SET restored = '%' WHERE (file_id = '%')", restored, fileId);
    try {
        std::lock_guard<std::mutex> guard(_lockDatabaseTransaction);
        SQLite::Transaction transaction(*_db);
        SQLite::Statement query(*_db, q);

        query.exec();

        transaction.commit();
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
    }
}

json11::Json PostActionDatabase::GetSummaryInfoBySession(const std::string &post_action_id) const {
    std::string q = simple_format("SELECT start_time, stop_time, zipname FROM summary where (actionid=?1)");
    try {
        SQLite::Statement query(*_db, q);
        SQLite::bind(query, post_action_id);
        json11::Json::array retVal{};
        while (query.executeStep()) {
            auto start_time = query.getColumn(0).getInt();
            auto stop_time = query.getColumn(1).getInt();
            auto zipname = query.getColumn(2).getString();
            retVal.push_back(json11::Json::object{ { "start_time", start_time }, { "stop_time", stop_time }, { "zipname", zipname } });
        }

        return json11::Json(retVal);
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
        return json11::Json();
    }
}

void PostActionDatabase::ClearExport() const { Exec("DELETE FROM export"); }
void PostActionDatabase::ClearSummary() const { Exec("DELETE FROM summary"); }

std::unordered_map<std::string, json11::Json::array> PostActionDatabase::uuid_belong_action() const {
    std::unordered_map<std::string, json11::Json::array> retval;
    auto action_ids = GetAllPostActionIds().array_items();
    for (const auto &ele : action_ids) {
        auto action_id = ele.string_value();
        auto uuids = GetAllUUID(action_id).array_items();
        retval[action_id] = uuids;
    }
    return retval;
}

json11::Json PostActionDatabase::GetAllUUID(const std::string &post_action_id) const {
    auto q = simple_format("SELECT DISTINCT src_uuid FROM export where (actionid=?1) ORDER BY src_uuid DESC");

    try {
        SQLite::Statement query(*_db, q);
        SQLite::bind(query, post_action_id);

        json11::Json::array results;
        while (query.executeStep()) {
            std::string src_uuid = query.getColumn(0);
            results.push_back(src_uuid);
        }

        if (results.empty()) {
            alwaysLogAsTrace(simple_format("no uuid belong to post-action-id: %", post_action_id), 0, {});
        }

        return results;
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), e.what());
        return {};
    }
}

json11::Json PostActionDatabase::GetAllPostActionIds() const {
    auto q = "SELECT DISTINCT actionid FROM summary ORDER BY actionid DESC";
    alwaysLogAsInfo("database query all action id from summary table", 0, q);

    try {
        SQLite::Statement query(*_db, q);

        json11::Json::array results;
        while (query.executeStep()) {
            std::string action_id = query.getColumn(0);
            results.push_back(action_id);
        }

        if (results.empty()) {
            alwaysLogAsTrace("no action id in summary table", 0, {});
        }

        return results;
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), e.what());
        return {};
    }
}

json11::Json::array PostActionDatabase::GetAllPostActions() const {
    // [issue] query only retrieves distinct scans for testing, also uuid is being used for report id, FD-34-cory
    auto q = "SELECT DISTINCT actionid, start_time, stop_time, zipname, file_id, zip_size, report_uuid, host_name, restored FROM summary ORDER BY stop_time DESC";
    alwaysLogAsInfo("Database Query", 0, q);

    try {
        SQLite::Statement query(*_db, q);

        json11::Json::array results;
        while (query.executeStep()) {
            string uuid = query.getColumn(0);
            int start_time = query.getColumn(1);
            int stop_time = query.getColumn(2);
            string zipname = query.getColumn(3);
            string file_id = query.getColumn(4);
            string zip_size = query.getColumn(5);
            string report_uuid = query.getColumn(6);
            string host_name = query.getColumn(7);
            int restored = query.getColumn(8);

            results.push_back(json11::Json::object{ { "actionid", uuid },
                    { "start_time", std::to_string(start_time) },
                    { "stop_time", std::to_string(stop_time) },
                    { "zipname", zipname },
                    { "zip_size", zip_size },
                    { "report_uuid", report_uuid },
                    { "host_name", host_name },
                    { "restored", restored },
                    { "file_id", file_id } });
        }

        if (results.empty()) {
            alwaysLogAsTrace("scan results are empty", 0, {});
        }

        return results;
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), e.what());
        return {};
    }
}

void PostActionDatabase::DeletePostActionId(const std::string &actionID) const {
    auto q = "DELETE FROM summary WHERE actionid = ?1";
    try {
        std::lock_guard<std::mutex> guard(_lockDatabaseTransaction);
        SQLite::Transaction transaction(*_db);
        //Delete summary table
        SQLite::Statement querySum(*_db, q);
        SQLite::bind(querySum, actionID);
        querySum.exec();

        //Delete export table
        q = "DELETE FROM export WHERE actionid = ?1";
        SQLite::Statement queryExport(*_db, q);
        SQLite::bind(queryExport, actionID);
        queryExport.exec();

        transaction.commit();
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
    }
}

json11::Json PostActionDatabase::GetAllDeletedFiles(const std::string &post_action_id) const {
    std::string q = simple_format("SELECT src_path, dst_path, state, src_uuid, dst_uuid, dst_url, md5 FROM export where (deleted=1) AND (actionid=?1)");

    try {
        SQLite::Statement query(*_db, q);
        SQLite::bind(query, post_action_id);
        json11::Json::array retVal{};
        while (query.executeStep()) {
            auto src_path = query.getColumn(0).getString();
            auto dst_path = query.getColumn(1).getString();
            auto state = query.getColumn(2).getString();
            auto src_uuid = query.getColumn(3).getString();
            auto dst_uuid = query.getColumn(4).getString();
            auto dst_url = query.getColumn(5).getString();
            auto md5 = query.getColumn("md5").getString();
            retVal.push_back(json11::Json::object{ { "src_path", src_path }, { "dst_path", dst_path }, { "state", state }, { "src_uuid", src_uuid }, { "dst_uuid", dst_uuid }, { "dst_url", dst_url }, { "src_hash", md5 } });
        }

        return json11::Json(retVal);
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
        return json11::Json();
    }
}

/* FD-5460: every file deleted on the report identified by report_uuid, across all
 * post actions recorded in the live db (cleared per boot/scan session — older
 * deletions are merged back in from the report files themselves). */
json11::Json PostActionDatabase::GetDeletedFilesForReport(const std::string &report_uuid) const {
    std::string q = "SELECT e.src_path, e.sha256, e.result FROM export e JOIN summary s ON e.actionid = s.actionid WHERE (e.deleted=1) AND (s.report_uuid=?1)";

    try {
        SQLite::Statement query(*_db, q);
        SQLite::bind(query, report_uuid);
        json11::Json::array retVal{};
        while (query.executeStep()) {
            auto src_path = query.getColumn(0).getString();
            auto sha256 = query.getColumn(1).getString();
            auto result = query.getColumn(2).getString();
            retVal.push_back(json11::Json::object{ { "src_path", src_path }, { "sha256", sha256 }, { "result", result } });
        }

        return json11::Json(retVal);
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
        return json11::Json();
    }
}

int PostActionDatabase::GetDeletedFilesTotal(const std::string &post_action_id) const {
    std::string q = simple_format("SELECT count(*) FROM export where (deleted=1) AND (actionid=?1)");

    try {
        SQLite::Statement query(*_db, q);
        SQLite::bind(query, post_action_id);
        json11::Json::array retVal{};
        if (query.executeStep()) {
            return query.getColumn(0);
        }
        return 0;
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
        return 0;
    }
}

json11::Json PostActionDatabase::GetSpecificZipInfoByFileID(const std::string &file_id) const {
    auto q = "SELECT DISTINCT zipname, pwd, total_files FROM summary where (file_id = ?1)";

    try {
        SQLite::Statement query(*_db, q);
        SQLite::bind(query, file_id);
        json11::Json::object retVal{};
        while (query.executeStep()) {
            retVal["zipname"] = query.getColumn(0).getString();
            retVal["pwd"] = query.getColumn(1).getString();
            retVal["total_files"] = query.getColumn(2).getInt();
        }
        return json11::Json(retVal);
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
        return json11::Json();
    }
}

void PostActionDatabase::Clear() const {
    ClearExport();
    ClearSummary();
}

DeleteRestoreDatabase &DeleteRestoreDatabase::Instance() {
    static DeleteRestoreDatabase instance;
    return instance;
}

std::string DeleteRestoreDatabase::GetReportPath(const std::string &actionid) const {
    namespace fs = std::filesystem;
    return (fs::current_path().string() + actionid + ".csv");
}

std::string DeleteRestoreDatabase::GetDatabaseFullPath() const {
    return _database_folder + _database_name;
}

json11::Json DeleteRestoreDatabase::GetAllFiles(const std::string &actionid) const {
    return GetAllFilesByState(actionid, { states[State::VERIFIED], states[State::FAILED] });
}

std::string DeleteRestoreDatabase::GetPostActionId() const {
    return _post_action_id;
}

void DeleteRestoreDatabase::SetPostActionId(const std::string &post_action_id) {
    _post_action_id = post_action_id;
}

std::string DeleteRestoreDatabase::GetBootSessionId() const {
    return _boot_session_id;
}

void DeleteRestoreDatabase::SetBootSessionId(const std::string &boot_session_id) {
    _boot_session_id = boot_session_id;
}

std::string DeleteRestoreDatabase::GetRptName() const {
    return _rpt_name;
}

void DeleteRestoreDatabase::SetRptName(const std::string &rpt_name) {
    _rpt_name = rpt_name;
}

DeleteRestoreDatabase::DeleteRestoreDatabase() :
        _database_folder{},
        _database_name("delete_restore.db3"),
        _boot_session_id{} {
    auto resetSchemaScript = R"SQL(
        DROP TABLE IF EXISTS export
        DROP TABLE IF EXISTS summary
        DROP TABLE IF EXISTS boot_summary
        DROP TABLE IF EXISTS scan_report

        CREATE TABLE IF NOT EXISTS export(actionid TEXT, src_path TEXT, dst_path TEXT, state TEXT, src_uuid TEXT, dst_uuid TEXT, dst_url TEXT, deleted INT, src_hash TEXT, file_size INT)
        CREATE TABLE IF NOT EXISTS summary(actionid TEXT, start_time INT, stop_time INT, zipname TEXT)
        CREATE TABLE IF NOT EXISTS boot_summary(boot_session_id TEXT, start_time INT, stop_time INT, machine_id TEXT)
        CREATE TABLE IF NOT EXISTS scan_report(boot_session_id TEXT, scan_report_name TEXT)
        CREATE UNIQUE INDEX summary_index ON summary(actionid)
        CREATE UNIQUE INDEX export_index ON export(actionid, src_path)
        CREATE UNIQUE INDEX boot_summary_index ON boot_summary(boot_session_id)
        CREATE UNIQUE INDEX scan_report_index ON scan_report(boot_session_id, scan_report_name)
    )SQL";

    logMessage("starting post actions db");
    try {
        _db = new SQLite::Database(_database_folder + _database_name, SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);

        // Drop table in between activations to make sure we can upgrade correctly, also previous scans should be cached
        // between same runs, but not between new runs. Previous reports should come from json.gz in /reports
        // Do not drop settings, those are persistent
        ExecNewLineScript(resetSchemaScript);
    } catch (std::exception &e) {
        alwaysLogAsError("Database:Could not initialize database", 0, e.what());
        throw;
    }
}

// Executes a string/script where each statement is delimitated by a new line. Someday maybe we parse for semicolons
// lines starting with -- are comments
void DeleteRestoreDatabase::ExecNewLineScript(std::string script) {
    stringstream ss(script);
    while (!ss.eof()) {
        string cmd;
        std::getline(ss, cmd);

        if (cmd.empty() || cmd.length() < 2 || cmd.substr(0, 2) == "--")
            continue;
        _db->exec(cmd);
    }
}

void DeleteRestoreDatabase::backup() {
    namespace fs = std::filesystem;
    auto ntfs_path = fs::path(mdd::DeviceLayout::Data("backup/delete_restore.db3"));
    fs::create_directories(mdd::DeviceLayout::Data("backup"));
    auto current_path = fs::current_path() / "delete_restore.db3";
    fs::rename(current_path, ntfs_path);
}

void DeleteRestoreDatabase::restore() {
    namespace fs = std::filesystem;
    auto ntfs_path = fs::path(mdd::DeviceLayout::Data("backup/delete_restore.db3"));
    auto current_path = fs::current_path() / "delete_restore.db3";
    if (!fs::exists(ntfs_path)) {
        fs::create_directory(mdd::DeviceLayout::Data("backup"));
    }

    fs::rename(ntfs_path, current_path);
}

/*
[input]:  post_action_id, export_files: vector of json object {src_path, dst_path, state, src_uuid, dst_uuid, dst_url}
[output]: none
*/
void DeleteRestoreDatabase::InsertFilesWithState(const std::string &post_action_id, const json11::Json &export_files) {
    logMessage("Inserting export files");

    if (export_files.array_items().empty()) {
        alwaysLogAsError("empty data insert", 0, {});
        return;
    }

    std::string src_path, dst_path, state, src_uuid, dst_uuid, dst_url, src_hash;
    auto q = "INSERT INTO export(actionid, src_path, dst_path, state, src_uuid, dst_uuid, dst_url, src_hash) VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8)";

    try {
        std::lock_guard<std::mutex> guard(_lockDatabaseTransaction);
        SQLite::Transaction transaction(*_db);
        SQLite::Statement query(*_db, q);

        for (const auto &ele : export_files.array_items()) {
            src_path = ele["src_path"].string_value();
            dst_path = ele["dst_path"].string_value();
            state = ele["state"].string_value();
            src_uuid = ele["src_uuid"].string_value();
            dst_uuid = ele["dst_uuid"].string_value();
            dst_url = ele["dst_url"].string_value();
            src_hash = ele["src_hash"].string_value();

            SQLite::bind(query, post_action_id, src_path, dst_path, state, src_uuid, dst_uuid, dst_url, src_hash);
            query.exec();
            query.reset();
        }

        transaction.commit();
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), Json(export_files).dump());
    }
}

int DeleteRestoreDatabase::GetTotalFilesByState(const std::string &post_action_id, const json11::Json::array &states, const std::string &prefix_path) const {
    std::stringstream prefix_ss;
    prefix_ss << prefix_path;
    prefix_ss << "%";
    std::string prefix_str = prefix_ss.str();

    std::string q = simple_format("SELECT DISTINCT COUNT(*) FROM export where (actionid=?1) AND (src_path like ?2)");
    if (!states.empty()) {
        std::string cmd;
        for (const auto &state : states) {
            cmd += simple_format("state='%' OR ", state.string_value());
        }
        cmd.erase(cmd.end() - 4, cmd.end());

        q += simple_format(" AND (%)", cmd);
    }

    int retVal{ 0 };

    try {
        SQLite::Statement query(*_db, q);
        SQLite::bind(query, post_action_id, prefix_str);
        while (query.executeStep()) {
            retVal = query.getColumn(0).getInt();
        }

        return retVal;
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
        return retVal;
    }
}

void DeleteRestoreDatabase::InsertSummaryInfo(const std::string &post_action_id, const int &start_time, const int &stop_time) {
    logMessage("Inserting export summary info");

    auto q = "INSERT INTO summary(actionid, start_time, stop_time) VALUES(?1, ?2, ?3)";

    try {
        std::lock_guard<std::mutex> guard(_lockDatabaseTransaction);
        SQLite::Transaction transaction(*_db);
        SQLite::Statement query(*_db, q);

        SQLite::bind(query, post_action_id, start_time, stop_time);
        query.exec();
        // query.reset();

        transaction.commit();
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
    }
}

void DeleteRestoreDatabase::InsertBootSummary(const std::string &boot_session_id, const int &start_time, const int &stop_time, const std::string &machine_id) {
    logMessage("Inserting boot summary info");

    auto q = "INSERT INTO boot_summary(boot_session_id, start_time, stop_time, machine_id) VALUES(?1, ?2, ?3, ?4)";

    try {
        std::lock_guard<std::mutex> guard(_lockDatabaseTransaction);
        SQLite::Transaction transaction(*_db);
        SQLite::Statement query(*_db, q);

        SQLite::bind(query, boot_session_id, start_time, stop_time, machine_id);
        query.exec();
        // query.reset();

        transaction.commit();
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
    }
}

void DeleteRestoreDatabase::InsertScanReportName(const std::string &boot_session_id, const std::string &scan_report_name) {
    logMessage("Inserting scan report name");

    auto q = "INSERT INTO scan_report(boot_session_id, scan_report_name) VALUES(?1, ?2)";

    try {
        std::lock_guard<std::mutex> guard(_lockDatabaseTransaction);
        SQLite::Transaction transaction(*_db);
        SQLite::Statement query(*_db, q);

        SQLite::bind(query, boot_session_id, scan_report_name);
        query.exec();
        // query.reset();

        transaction.commit();
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
    }
}

void DeleteRestoreDatabase::UpdateStoptime(const std::string &post_action_id, const int &stop_time) {
    logMessage("Updating export summary info");

    auto q = "UPDATE summary SET stop_time = ?1 WHERE actionid = ?2";

    try {
        std::lock_guard<std::mutex> guard(_lockDatabaseTransaction);
        SQLite::Transaction transaction(*_db);
        SQLite::Statement query(*_db, q);

        SQLite::bind(query, stop_time, post_action_id);
        query.exec();
        // query.reset();

        transaction.commit();
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
    }
}

void DeleteRestoreDatabase::UpdateStoptimeByBootSession(const std::string &boot_session_id, const int &stop_time) {
    logMessage("Updating boot summary info");

    auto q = "UPDATE boot_summary SET stop_time = ?1 WHERE boot_session_id = ?2";

    try {
        std::lock_guard<std::mutex> guard(_lockDatabaseTransaction);
        SQLite::Transaction transaction(*_db);
        SQLite::Statement query(*_db, q);

        SQLite::bind(query, stop_time, boot_session_id);
        query.exec();
        // query.reset();

        transaction.commit();
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
    }
}

void DeleteRestoreDatabase::UpdateZipName(const std::string &post_action_id, const std::string &zipname) {
    logMessage("Updating export summary info");

    auto q = "UPDATE summary SET zipname = ?1 WHERE actionid = ?2";

    try {
        std::lock_guard<std::mutex> guard(_lockDatabaseTransaction);
        SQLite::Transaction transaction(*_db);
        SQLite::Statement query(*_db, q);

        SQLite::bind(query, zipname, post_action_id);
        query.exec();
        // query.reset();

        transaction.commit();
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
    }
}

void DeleteRestoreDatabase::UpdateDeletedState(const std::string &post_action_id, const std::string &src_path, int deleted) {
    logMessage("Updating export summary info");
    auto q = simple_format("UPDATE export SET deleted = '%' WHERE (actionid = '%') AND (src_path = '%')", deleted, post_action_id, src_path);
    try {
        std::lock_guard<std::mutex> guard(_lockDatabaseTransaction);
        SQLite::Transaction transaction(*_db);
        SQLite::Statement query(*_db, q);

        // SQLite::bind(query);
        query.exec();
        // query.reset();

        transaction.commit();
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
    }
}

json11::Json DeleteRestoreDatabase::GetSummaryInfoBySession(const std::string &post_action_id) const {
    std::string q = simple_format("SELECT start_time, stop_time, zipname FROM summary where (actionid=?1)");
    try {
        SQLite::Statement query(*_db, q);
        SQLite::bind(query, post_action_id);
        json11::Json::array retVal{};
        while (query.executeStep()) {
            auto start_time = query.getColumn(0).getInt();
            auto stop_time = query.getColumn(1).getInt();
            auto zipname = query.getColumn(2).getString();
            retVal.push_back(json11::Json::object{ { "start_time", start_time }, { "stop_time", stop_time }, { "zipname", zipname } });
        }

        return json11::Json(retVal);
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
        return json11::Json();
    }
}

json11::Json DeleteRestoreDatabase::GetAllFilesByState(const std::string &post_action_id, const json11::Json::array &states, const std::string &prefix_path) const {
    std::stringstream prefix_ss;
    prefix_ss << prefix_path;
    prefix_ss << "%";
    std::string prefix_str = prefix_ss.str();

    std::string q = simple_format("SELECT src_path, dst_path, state, src_uuid, dst_uuid, dst_url, deleted, src_hash, file_size FROM export where (actionid=?1) AND (src_path like ?2)");
    if (!states.empty()) {
        std::string cmd;
        for (const auto &state : states) {
            cmd += simple_format("state='%' OR ", state.string_value());
        }
        cmd.erase(cmd.end() - 4, cmd.end());

        q += simple_format(" AND (%)", cmd);
    }

    try {
        SQLite::Statement query(*_db, q);
        SQLite::bind(query, post_action_id, prefix_str);
        json11::Json::array retVal{};
        while (query.executeStep()) {
            auto src_path = query.getColumn(0).getString();
            auto dst_path = query.getColumn(1).getString();
            auto state = query.getColumn(2).getString();
            auto src_uuid = query.getColumn(3).getString();
            auto dst_uuid = query.getColumn(4).getString();
            auto dst_url = query.getColumn(5).getString();
            auto deleted = query.getColumn(6).getInt();
            auto src_hash = query.getColumn(7).getString();
            auto file_size = query.getColumn(8).getInt();
            retVal.push_back(json11::Json::object{ { "src_path", src_path }, { "dst_path", dst_path }, { "state", state }, { "src_uuid", src_uuid }, { "dst_uuid", dst_uuid }, { "dst_url", dst_url }, { "deleted", deleted }, { "src_hash", src_hash }, { "file_size", file_size } });
        }

        return json11::Json(retVal);
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
        return json11::Json();
    }
}

void DeleteRestoreDatabase::ClearExport() const { Exec("DELETE FROM export"); }
void DeleteRestoreDatabase::ClearSummary() const { Exec("DELETE FROM summary"); }
void DeleteRestoreDatabase::ClearBootSummary() const { Exec("DELETE FROM boot_summary"); }
void DeleteRestoreDatabase::ClearScanReport() const { Exec("DELETE FROM scan_report"); }

void DeleteRestoreDatabase::Clear() const {
    ClearExport();
    ClearSummary();
    ClearBootSummary();
    ClearScanReport();
}

void HashDatabase::DiscardLegacySchema() const {
    try {
        // The pre-split table is identifiable by its scan_result column. Returns 0
        // rows -- so count 0 -- when `hashes` does not exist at all.
        bool legacy = false;
        {
            SQLite::Statement probe(*_db,
                    "SELECT count(*) FROM pragma_table_info('hashes') WHERE name = 'scan_result'");
            if (probe.executeStep()) {
                legacy = probe.getColumn(0).getInt() > 0;
            }
        }
        if (!legacy) {
            return;
        }

        int64_t rows = 0;
        {
            SQLite::Statement count(*_db, "SELECT count(*) FROM hashes");
            if (count.executeStep()) {
                rows = count.getColumn(0).getInt64();
            }
        }
        alwaysLogAsInfo(simple_format("HashDatabase: discarding % rows of pre-split hash cache at % "
                                      "(rebuilt by the next scans; migrating a multi-GB file on USB "
                                      "would cost more than one slower scan)",
                                std::to_string(rows), GetDatabaseFullPath()),
                0, {});
        _db->exec("DROP INDEX IF EXISTS hashes_timestamp_idx");
        _db->exec("DROP TABLE IF EXISTS hashes");
        _db->exec("DROP TABLE IF EXISTS scans");
    } catch (const SQLite::Exception &e) {
        // Leave it alone; the CREATE TABLE IF NOT EXISTS below will then fail loudly
        // rather than this silently writing into a schema it cannot read.
        alwaysLogAsError("HashDatabase::DiscardLegacySchema Exception:" << e.what(), e.getErrorCode(), {});
    }
}

void HashDatabase::FsyncDatabase() const {
    const std::string path = GetDatabaseFullPath();
    int fd = ::open(path.c_str(), O_RDONLY);
    if (fd >= 0) {
        if (::fsync(fd) != 0) {
            alwaysLogAsError("HashDatabase: fsync of the hash db failed", errno, path);
        }
        ::close(fd);
    }
    // The directory entry needs its own fsync, otherwise a newly created file can
    // still be missing after a power cut even though its contents were flushed.
    int dirFd = ::open(_database_folder.c_str(), O_RDONLY | O_DIRECTORY);
    if (dirFd >= 0) {
        ::fsync(dirFd);
        ::close(dirFd);
    }
}

HashDatabase::HashDatabase(const std::string &workflowId) :
        _database_folder("hash_cache/"),
        _database_name(simple_format(R"END(%.db3)END", workflowId)),
        _scan_timestamp(static_cast<int64_t>(std::time(nullptr))) {
    // Split schema. The big JSON lives in `hash_values`, a rowid table appended in
    // increasing-id order; `hashes` holds only the 32-byte digest, the value id and
    // the scan timestamp.
    //
    // Why: `hashes` is WITHOUT ROWID, an index b-tree keyed by a random digest.
    // Storing the ~1.6 KB result inline meant every insert was a random
    // read-modify-write AND exceeded the ~1000 B per-leaf cap at the old 4096-byte
    // page, spilling into a dedicated overflow page per row. Moving the payload out
    // leaves a ~48-byte row -- hundreds per page -- and puts the bulk of the bytes
    // in a table that grows sequentially.
    //
    // `timestamp` stays on `hashes`, not `hash_values`: retention
    // (RemoveEntriesOlderThanDays, KeepMostRecentScans), ReadBaselineInfo and
    // AtomicMergeFromFile's newer-wins conflict rule all key on the hash.
    //
    // `scans` records every distinct scan timestamp so KeepMostRecentScans reads the
    // N newest from a tiny table instead of GROUP BY-ing `hashes`.
    // hashes_timestamp_idx makes the retention DELETE an index range rather than a
    // full scan.
    //
    // `compression_dictionary` is created empty and unused: codec is kCodecStored
    // today. It exists so a zstd dictionary can be added later as a codec value
    // instead of another schema change.
    auto resetSchemaScript = R"SQL(
        CREATE TABLE IF NOT EXISTS hash_values(id INTEGER PRIMARY KEY, codec INTEGER NOT NULL, original_size INTEGER NOT NULL, json_blob BLOB NOT NULL)
        CREATE TABLE IF NOT EXISTS hashes(hash BLOB PRIMARY KEY CHECK (length(hash) = 32), value_id INTEGER NOT NULL, timestamp INTEGER NOT NULL) WITHOUT ROWID
        CREATE TABLE IF NOT EXISTS scans(timestamp INTEGER PRIMARY KEY)
        CREATE TABLE IF NOT EXISTS compression_dictionary(id INTEGER PRIMARY KEY CHECK (id = 1), zstd_dictionary_id INTEGER NOT NULL, compression_level INTEGER NOT NULL, dictionary_blob BLOB NOT NULL)
        CREATE TABLE IF NOT EXISTS archive_findings(id INTEGER PRIMARY KEY, hash BLOB NOT NULL, json_blob BLOB NOT NULL, timestamp INTEGER NOT NULL)
        CREATE UNIQUE INDEX IF NOT EXISTS archive_findings_hash_idx ON archive_findings(hash)
        DROP INDEX IF EXISTS hashes_index
        CREATE INDEX IF NOT EXISTS hashes_timestamp_idx ON hashes(timestamp)
    )SQL";

    logMessage("starting hash db");
    std::error_code ec;
    fs::create_directories(fs::path(_database_folder), ec);

    try {
        OpenAndInitialize(resetSchemaScript);
        // Defer commits on InsertHash. Safe to batch harder than database.db3:
        // nothing reads workflow.db3 mid-scan, and ~HashDatabase flushes before
        // DoneScan reopens the file in AtomicMergeFromFile.
        //
        // With no time bound, a scan producing fewer than 512 hashes keeps them
        // uncommitted until ~HashDatabase, so a scan killed mid-way loses them
        // rather than only the last second's worth. Acceptable: this cache is a
        // diff-scan optimisation, and a scan that never reaches DoneScan never
        // publishes to the lookup db anyway.
        SetInsertBatching(512);
        return;
    } catch (std::exception &e) {
        // The file on disk cannot be used. The common cause is a truncated
        // database left behind by a power loss or a kill mid-scan: the header
        // still claims more pages than the file actually holds, so sqlite
        // reports "database disk image is malformed" on every statement.
        //
        // The hash cache is a rebuildable optimisation, never a source of
        // truth, so the right response is to throw the file away and start
        // over. Propagating instead used to unwind out of the TriggerScan
        // websocket handler and block scanning on the device permanently --
        // every later scan hit the same file -- until it was deleted by hand.
        alwaysLogAsError("HashDatabase: unusable database, discarding and recreating", 0,
                GetDatabaseFullPath() + ": " + e.what());
    }

    DiscardDatabaseFile();

    try {
        OpenAndInitialize(resetSchemaScript);
        alwaysLogAsInfo("HashDatabase: recreated database after discarding unusable file", 0,
                GetDatabaseFullPath());
    } catch (std::exception &e) {
        // A second failure is not stale state -- the directory is unwritable,
        // the disk is full, or the media is failing. Nothing left to retry.
        alwaysLogAsError("HashDatabase:Could not initialize database", 0, e.what());
        throw;
    }
}

void HashDatabase::OpenAndInitialize(const std::string &reset_schema_script) {
    _db = new SQLite::Database(_database_folder + _database_name, SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
    // BEFORE the journal mode and before the first table -- see kPageSize.
    _db->exec(simple_format("PRAGMA page_size=%", std::to_string(kPageSize)));
    // MEMORY, not WAL, and not OFF.
    //
    // WAL was here so per-thread READONLY HashDbLookup connections could read
    // concurrently -- but they read hash_cache/<workflowId>.db3, a DIFFERENT
    // file (see session.cpp DoneScan). Nothing reads this per-scan file while
    // the scan runs, so WAL bought nothing and cost 3.93 KB written per row
    // against 2.12 measured for MEMORY, because WAL writes each page twice:
    // once to the -wal and again to the db at checkpoint. WAL also gives this
    // file -wal/-shm sidecars, which already caused the "database is locked"
    // bug worked around in WorkFlowApi_impl.h and AtomicMergeFromFile.
    //
    // MEMORY rather than OFF: identical write volume (2.12 KB/row measured),
    // but the rollback journal still exists, just in RAM -- so ROLLBACK and
    // ROLLBACK TO SAVEPOINT keep working. Under OFF they silently do nothing,
    // which would quietly break db_detail::SavePoint's per-call containment.
    //
    // What this gives up: the journal dies with the process, so an interrupted
    // scan can leave this file damaged. That is why ScanApi_impl.h's
    // RemoveStalePerScanHashDb deletes it at scan START -- a damaged leftover
    // must never be reused or merged into the published lookup db.
    _db->exec("PRAGMA journal_mode=MEMORY");
    _db->exec("PRAGMA synchronous=OFF");
    // Only this connection ever touches the per-scan file, so taking the lock
    // once avoids re-acquiring it on every transaction.
    _db->exec("PRAGMA locking_mode=EXCLUSIVE");
    _db->exec("PRAGMA temp_store=MEMORY");
    _db->setBusyTimeout(5000);
    // A file written by a pre-split build cannot be read by the statements
    // below; discard it before creating the current schema.
    DiscardLegacySchema();
    ExecNewLineScript(reset_schema_script);
    // Backfill `scans` from any rows already present in `hashes` (one-time
    // cost on the first open of an existing DB created before this change).
    // This walks the whole `hashes` table, so it doubles as the corruption
    // check for the payload pages -- no extra PRAGMA integrity_check needed,
    // which on a multi-hundred-MB cache would cost seconds on every scan.
    _db->exec("INSERT OR IGNORE INTO scans(timestamp) SELECT DISTINCT timestamp FROM hashes");
    // Record this scan once. Subsequent InsertHash/ImportFromScanDatabase
    // calls reuse _scan_timestamp; no per-row write to `scans` is needed.
    SQLite::Statement record(*_db, "INSERT OR IGNORE INTO scans(timestamp) VALUES (?)");
    record.bind(1, _scan_timestamp);
    record.exec();
}

void HashDatabase::DiscardDatabaseFile() {
    // Close before unlinking so sqlite cannot write pages back out of its cache
    // over the file we just removed.
    if (_db) {
        delete _db;
        _db = nullptr;
    }
    const std::string path = GetDatabaseFullPath();
    std::error_code ec;
    for (const auto *suffix : { "", "-wal", "-shm", "-journal" }) {
        fs::remove(path + suffix, ec);
    }
}

HashDatabase::~HashDatabase() {
    // Commit the batch here, NOT in ~DatabaseModel. DoneScan destroys this object
    // via SetHashDb(nullptr) and then reopens workflow.db3 on a fresh connection
    // in AtomicMergeFromFile; anything still uncommitted would be rolled back and
    // never reach the workflow-wide lookup db.
    {
        std::lock_guard<std::mutex> lock(_lockDatabaseTransaction);
        FlushInsertsLocked();
    }
    // Finalize before the connection closes: this SQLiteCpp closes with
    // sqlite3_close(), which returns SQLITE_BUSY -- leaking the connection -- while
    // any statement on it is still alive.
    _stmtInsertValue.Release();
    _stmtInsertHash.Release();
    _stmtInsertArchiveFindings.Release();
    // Close here rather than letting ~DatabaseModel do it, because the fsync has to
    // happen AFTER the close: nothing this connection wrote was synced
    // (journal_mode=MEMORY + synchronous=OFF). Nulling _db makes the base
    // destructor's own `delete` a no-op.
    if (_db) {
        delete _db;
        _db = nullptr;
        FsyncDatabase();
    }
}

void HashDatabase::ExecNewLineScript(std::string script) {
    std::stringstream ss(script);
    while (!ss.eof()) {
        std::string cmd;
        std::getline(ss, cmd);

        if (cmd.empty() || cmd.length() < 2 || cmd.substr(0, 2) == "--")
            continue;
        _db->exec(cmd);
    }
}

std::string HashDatabase::GetDatabaseFullPath() const {
    return _database_folder + _database_name;
}

void HashDatabase::InsertHash(const std::string &sha256, const json11::Json::object &scan_result) {
    // Strict: rejects an empty key and the literal "N/A" that ScanApi_impl.h stores
    // as the sha256 of a file it could not read, which used to become a row no
    // digest lookup could ever match.
    std::string key;
    if (!hash_util::sha256HexToBytes(sha256, key)) {
        return;
    }

    std::lock_guard<std::mutex> lock(_lockDatabaseTransaction);
    try {
        // Batched: this used to autocommit per scanned file. Nothing reads
        // workflow.db3 while the scan runs -- mdproxy's HashDbLookup reads
        // hash_cache/<workflowId>.db3, a different file, and these rows only reach
        // it via AtomicMergeFromFile in DoneScan, after this connection has flushed
        // and closed. So deferring the commit cannot hide a row from the lookup.
        _insertBatch.Begin(*_db);
        db_detail::SavePoint savepoint(*_db);

        const std::string json = json11::Json(scan_result).dump();
        // Append the value first; its rowid is what the hash will point at.
        {
            auto value = _stmtInsertValue.Acquire(*_db);
            value->bind(1, kCodecStored);
            value->bind(2, static_cast<int64_t>(json.size()));
            value->bind(3, json.data(), static_cast<int>(json.size()));
            value->exec();
        }
        const int64_t valueId = _db->getLastInsertRowid();

        // OR REPLACE: the same digest recurs often within one scan -- identical
        // content at several paths. Measured 15.3% duplicates across 3000 real rows
        // from a device capture, so this is the common case, not an edge case. The
        // superseded hash_values row is left behind; SweepOrphanedValuesLocked
        // reclaims them during retention.
        auto hashRow = _stmtInsertHash.Acquire(*_db);
        hashRow->bind(1, key.data(), static_cast<int>(key.size()));
        hashRow->bind(2, valueId);
        // One timestamp for every row of a scan, so retention can group by scan run.
        hashRow->bind(3, _scan_timestamp);
        hashRow->exec();

        savepoint.Release();
        _insertBatch.Account(1);
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("HashDatabase:InsertHash Exception:" << e.what(), e.getErrorCode(), sha256);
    }
    if (_insertBatch.Full()) {
        FlushInsertsLocked();
    }
}

bool HashDatabase::DoesHashExist(const std::string &sha256) const {
    std::string key;
    if (!hash_util::sha256HexToBytes(sha256, key)) {
        return false;
    }
    std::lock_guard<std::mutex> lock(_lockDatabaseTransaction);
    // Existence touches only the compact `hashes` table -- no value fetch.
    auto q = "SELECT 1 FROM hashes WHERE hash = ? LIMIT 1";
    try {
        SQLite::Statement query(*_db, q);
        query.bind(1, key.data(), static_cast<int>(key.size()));
        if (query.executeStep()) {
            return true;
        }
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("HashDatabase:" << q << " Exception:" << e.what(), e.getErrorCode(), sha256);
    }
    return false;
}

json11::Json::object HashDatabase::GetScanResultByHash(const std::string &sha256) const {
    std::string key;
    if (!hash_util::sha256HexToBytes(sha256, key)) {
        return {};
    }
    std::lock_guard<std::mutex> lock(_lockDatabaseTransaction);
    // Two index seeks: hash -> value_id on the WITHOUT ROWID primary key, then
    // value_id -> row on hash_values' INTEGER PRIMARY KEY, which IS its rowid.
    auto q = "SELECT v.codec, v.json_blob FROM hashes h "
             "JOIN hash_values v ON v.id = h.value_id WHERE h.hash = ? LIMIT 1";
    try {
        SQLite::Statement query(*_db, q);
        query.bind(1, key.data(), static_cast<int>(key.size()));
        if (query.executeStep()) {
            const int codec = query.getColumn(0).getInt();
            if (codec != kCodecStored) {
                alwaysLogAsError("HashDatabase: unknown codec in hash_values", codec, sha256);
                return {};
            }
            std::string raw(static_cast<const char *>(query.getColumn(1).getBlob()),
                    static_cast<size_t>(query.getColumn(1).getBytes()));
            std::string err;
            auto parsed = json11::Json::parse(raw, err);
            if (!err.empty()) {
                alwaysLogAsError("HashDatabase: failed to parse scan_result", 0, err);
                return {};
            }
            return parsed.object_items();
        }
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("HashDatabase:" << q << " Exception:" << e.what(), e.getErrorCode(), sha256);
    }
    return {};
}

// FD-7339: see the _stmtInsertArchiveFindings comment for why this is a separate table.
// Runs once per archive-with-findings at the end of a scan, not on the per-file path.
void HashDatabase::InsertArchiveFindings(const std::string &sha256, const json11::Json &findings) {
    std::string key;
    if (!hash_util::sha256HexToBytes(sha256, key)) {
        return;
    }
    if (findings.array_items().empty()) {
        return;
    }

    std::lock_guard<std::mutex> lock(_lockDatabaseTransaction);
    try {
        _insertBatch.Begin(*_db);
        db_detail::SavePoint savepoint(*_db);

        const std::string json = findings.dump();
        auto row = _stmtInsertArchiveFindings.Acquire(*_db);
        row->bind(1, key.data(), static_cast<int>(key.size()));
        row->bind(2, json.data(), static_cast<int>(json.size()));
        // Same scan timestamp as the hash rows, so retention groups them together.
        row->bind(3, _scan_timestamp);
        row->exec();

        savepoint.Release();
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << _stmtInsertArchiveFindings.Sql() << " Exception:" << e.what(), e.getErrorCode(), sha256);
    }
}

void HashDatabase::SweepOrphanedValuesLocked() const {
    // Deleting from `hashes` leaves its hash_values rows behind, and so does the
    // OR REPLACE in InsertHash when a digest recurs. Without this the value table
    // only ever grows. Run from the retention paths, which are already the
    // occasional-maintenance ones -- there is no index on hashes(value_id), so this
    // materialises the id set once rather than probing per row.
    try {
        _db->exec("DELETE FROM hash_values WHERE id NOT IN (SELECT value_id FROM hashes)");
        // FD-7339: findings are keyed by the archive's digest, so they age out exactly when
        // that digest does. Tolerated separately: a db published before this table existed
        // has no archive_findings, and that must not abort the hash_values sweep above.
        try {
            _db->exec("DELETE FROM archive_findings WHERE hash NOT IN (SELECT hash FROM hashes)");
        } catch (const SQLite::Exception &e) {
            alwaysLogAsTrace("HashDatabase: no archive_findings to sweep", e.getErrorCode(), {});
        }
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("HashDatabase::SweepOrphanedValues Exception:" << e.what(), e.getErrorCode(), {});
    }
}

void HashDatabase::RemoveEntriesOlderThanDays(int days) const {
    if (days < 0) {
        return;
    }
    std::lock_guard<std::mutex> lock(_lockDatabaseTransaction);
    // Maintenance DELETE: commit the batch first so it is not folded into it.
    FlushInsertsLocked();
    auto q = "DELETE FROM hashes WHERE timestamp < ?";
    try {
        const int64_t cutoff = static_cast<int64_t>(std::time(nullptr)) - static_cast<int64_t>(days) * 24 * 60 * 60;
        SQLite::Statement query(*_db, q);
        query.bind(1, cutoff);
        query.exec();
        SweepOrphanedValuesLocked();
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("HashDatabase:" << q << " Exception:" << e.what(), e.getErrorCode(), std::to_string(days));
    }
}

void HashDatabase::KeepMostRecentScans(int scans_to_keep) const {
    if (scans_to_keep <= 0) {
        return;
    }
    std::lock_guard<std::mutex> lock(_lockDatabaseTransaction);
    // Commit the batch before opening a transaction below: SQLite has no nested
    // BEGIN, so a still-open batch would make SQLite::Transaction throw.
    FlushInsertsLocked();
    // The subquery scans the tiny `scans` table only (one row per scan run),
    // not the potentially huge `hashes` table. hashes_timestamp_idx then lets
    // the outer DELETE walk by timestamp instead of doing a full scan.
    const char *delete_hashes_sql =
            "DELETE FROM hashes WHERE timestamp NOT IN "
            "(SELECT timestamp FROM scans ORDER BY timestamp DESC LIMIT ?)";
    const char *delete_scans_sql =
            "DELETE FROM scans WHERE timestamp NOT IN "
            "(SELECT timestamp FROM scans ORDER BY timestamp DESC LIMIT ?)";
    try {
        SQLite::Transaction transaction(*_db);
        SQLite::Statement delHashes(*_db, delete_hashes_sql);
        delHashes.bind(1, scans_to_keep);
        delHashes.exec();
        SQLite::Statement delScans(*_db, delete_scans_sql);
        delScans.bind(1, scans_to_keep);
        delScans.exec();
        SweepOrphanedValuesLocked();
        transaction.commit();
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("HashDatabase:KeepMostRecentScans Exception:" << e.what(), e.getErrorCode(), std::to_string(scans_to_keep));
    }
}

void HashDatabase::ImportFromScanDatabase(SQLite::Database &src) {
    auto importFromTable = [&](const char *table) {
        std::string select_sql = std::string("SELECT json FROM ") + table;
        try {
            SQLite::Statement select(src, select_sql);
            // Stamp every imported row of this scan with the per-instance
            // scan timestamp so KeepMostRecentScans treats them as one scan.
            const int64_t now = _scan_timestamp;
            std::lock_guard<std::mutex> lock(_lockDatabaseTransaction);
            // No nested BEGIN: commit any open InsertHash batch first.
            FlushInsertsLocked();
            SQLite::Transaction transaction(*_db);
            SQLite::Statement insertValue(*_db,
                    "INSERT INTO hash_values (codec, original_size, json_blob) VALUES (?, ?, ?)");
            SQLite::Statement insertHash(*_db,
                    "INSERT OR REPLACE INTO hashes (hash, value_id, timestamp) VALUES (?, ?, ?)");

            while (select.executeStep()) {
                std::string raw = select.getColumn(0).getString();
                if (raw.empty()) {
                    continue;
                }
                std::string err;
                auto parsed = json11::Json::parse(raw, err);
                if (!err.empty()) {
                    alwaysLogAsError("HashDatabase: failed to parse json from " << table, 0, err);
                    continue;
                }
                auto sha256 = parsed["file_info"]["sha256"].string_value();
                std::string key;
                if (!hash_util::sha256HexToBytes(sha256, key)) {
                    // Empty, or the "N/A" placeholder for an unreadable file.
                    continue;
                }
                insertValue.reset();
                insertValue.bind(1, kCodecStored);
                insertValue.bind(2, static_cast<int64_t>(raw.size()));
                insertValue.bind(3, raw.data(), static_cast<int>(raw.size()));
                insertValue.exec();
                insertHash.reset();
                insertHash.bind(1, key.data(), static_cast<int>(key.size()));
                insertHash.bind(2, _db->getLastInsertRowid());
                insertHash.bind(3, now);
                insertHash.exec();
            }

            transaction.commit();
        } catch (const SQLite::Exception &e) {
            alwaysLogAsError("HashDatabase: import from " << table << " Exception:" << e.what(), e.getErrorCode(), {});
        }
    };

    importFromTable("files");
    importFromTable("clean_files");
}

void HashDatabase::MergeFromHashDatabaseFile(const std::string &other_db_path) {
    std::error_code ec;
    if (!fs::exists(other_db_path, ec) || ec) {
        alwaysLogAsInfo("HashDatabase::MergeFromHashDatabaseFile: source not found", 0, other_db_path);
        return;
    }
    if (fs::equivalent(other_db_path, GetDatabaseFullPath(), ec)) {
        alwaysLogAsInfo("HashDatabase::MergeFromHashDatabaseFile: source equals destination, skip", 0, other_db_path);
        return;
    }

    try {
        SQLite::Database src(other_db_path, SQLite::OPEN_READONLY);
        // Join on the source side: value_ids are per-file rowids and cannot be
        // carried across, so each value is re-appended here and the hash is pointed
        // at its NEW id.
        SQLite::Statement select(src,
                "SELECT h.hash, h.timestamp, v.codec, v.original_size, v.json_blob "
                "FROM hashes h JOIN hash_values v ON v.id = h.value_id");

        std::lock_guard<std::mutex> lock(_lockDatabaseTransaction);
        // No nested BEGIN: commit any open InsertHash batch first.
        FlushInsertsLocked();
        SQLite::Transaction transaction(*_db);
        SQLite::Statement insertValue(*_db,
                "INSERT INTO hash_values (codec, original_size, json_blob) VALUES (?, ?, ?)");
        // Keep the row with the newer timestamp on hash conflict. When the incoming
        // row loses, the value just appended is orphaned -- swept by retention.
        SQLite::Statement insertHash(*_db,
                "INSERT INTO hashes (hash, value_id, timestamp) VALUES (?, ?, ?) "
                "ON CONFLICT(hash) DO UPDATE SET "
                "value_id = excluded.value_id, timestamp = excluded.timestamp "
                "WHERE excluded.timestamp > hashes.timestamp");
        SQLite::Statement recordScan(*_db, "INSERT OR IGNORE INTO scans(timestamp) VALUES (?)");

        int64_t merged = 0;
        while (select.executeStep()) {
            const int keyBytes = select.getColumn(0).getBytes();
            if (keyBytes != static_cast<int>(hash_util::SHA256_BYTES)) {
                continue;
            }
            const int64_t ts = static_cast<int64_t>(select.getColumn(1).getInt64());

            insertValue.reset();
            insertValue.bind(1, select.getColumn(2).getInt());
            insertValue.bind(2, select.getColumn(3).getInt64());
            insertValue.bind(3, select.getColumn(4).getBlob(), select.getColumn(4).getBytes());
            insertValue.exec();

            insertHash.reset();
            insertHash.bind(1, select.getColumn(0).getBlob(), keyBytes);
            insertHash.bind(2, _db->getLastInsertRowid());
            insertHash.bind(3, ts);
            insertHash.exec();

            recordScan.reset();
            recordScan.bind(1, ts);
            recordScan.exec();
            ++merged;
        }

        transaction.commit();
        alwaysLogAsInfo(simple_format("HashDatabase: merged % rows from %", std::to_string(merged), other_db_path), 0, {});
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("HashDatabase::MergeFromHashDatabaseFile Exception:" << e.what(), e.getErrorCode(), other_db_path);
    }
}

void HashDatabase::ClearHashes() const {
    Exec("DELETE FROM hashes");
    Exec("DELETE FROM hash_values");
    Exec("DELETE FROM scans");
}

json11::Json::object HashDatabase::ReadBaselineInfo(const std::string &workflowId) {
    if (workflowId.empty()) {
        return {};
    }

    namespace fs = std::filesystem;
    const std::string path = "hash_cache/" + workflowId + ".db3";
    std::error_code ec;
    if (!fs::exists(path, ec)) {
        // First diff scan for this workflow -- nothing to match against yet.
        alwaysLogAsInfo("HashDatabase::ReadBaselineInfo: no lookup db yet", 0, path);
        return {};
    }

    try {
        SQLite::Database db(path, SQLite::OPEN_READONLY);

        int64_t entries = 0;
        {
            SQLite::Statement q(db, "SELECT COUNT(*) FROM hashes");
            if (q.executeStep()) {
                entries = q.getColumn(0).getInt64();
            }
        }

        if (entries == 0) {
            return {};
        }

        // Prefer the lightweight `scans` sentinel table. It is backfilled when
        // the writer connection opens, but a lookup DB published by an older
        // build can still be missing rows -- fall back to `hashes` (covered by
        // hashes_timestamp_idx, so MIN/MAX stay index lookups).
        int64_t scans = 0, oldest = 0, newest = 0;
        {
            SQLite::Statement q(db, "SELECT COUNT(*), MIN(timestamp), MAX(timestamp) FROM scans");
            if (q.executeStep()) {
                scans = q.getColumn(0).getInt64();
                oldest = q.getColumn(1).getInt64();
                newest = q.getColumn(2).getInt64();
            }
        }
        if (scans == 0) {
            SQLite::Statement q(db, "SELECT COUNT(DISTINCT timestamp), MIN(timestamp), MAX(timestamp) FROM hashes");
            if (q.executeStep()) {
                scans = q.getColumn(0).getInt64();
                oldest = q.getColumn(1).getInt64();
                newest = q.getColumn(2).getInt64();
            }
        }

        json11::Json::object info{
            { "baseline_entries", static_cast<int>(entries) },
            { "baseline_scans", static_cast<int>(scans) },
            { "baseline_oldest", static_cast<int>(oldest) },
            { "baseline_newest", static_cast<int>(newest) }
        };
        alwaysLogAsInfo("HashDatabase::ReadBaselineInfo", 0, info);
        return info;
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("HashDatabase::ReadBaselineInfo Exception:" << e.what(), e.getErrorCode(), path);
        return {};
    }
}

bool HashDatabase::AtomicMergeFromFile(const std::string &workflowId,
        const std::string &src_path) {
    const std::string dir = "hash_cache/";
    const std::string dest = dir + workflowId + ".db3";
    const std::string tmp = dest + ".tmp";

    std::error_code ec;
    if (!fs::exists(src_path, ec) || ec) {
        alwaysLogAsInfo("HashDatabase::AtomicMergeFromFile: source not found", 0, src_path);
        return false;
    }

    fs::create_directories(dir, ec);

    // Clean any stale tmp + its sqlite siblings from a prior aborted run.
    for (const auto *suffix : { "", "-wal", "-shm", "-journal" }) {
        fs::remove(tmp + suffix, ec);
    }

    // Seed tmp with current destination contents (if any). copy_file is fine
    // because we are about to overwrite tmp anyway; sqlite will recover the
    // file from any pending WAL on first open.
    if (fs::exists(dest, ec)) {
        fs::copy_file(dest, tmp, fs::copy_options::overwrite_existing, ec);
        if (ec) {
            alwaysLogAsError("HashDatabase::AtomicMergeFromFile: copy_file failed",
                    0, ec.message());
            fs::remove(tmp, ec);
            return false;
        }
    }

    int64_t merged = 0;
    try {
        SQLite::Database tmpDb(tmp, SQLite::OPEN_READWRITE | SQLite::OPEN_CREATE);
        // DELETE journal: no -wal / -shm siblings on close, so rename publishes
        // a self-contained file that readonly readers can open cleanly.
        tmpDb.exec("PRAGMA journal_mode=DELETE");
        tmpDb.exec("PRAGMA synchronous=NORMAL");
        tmpDb.setBusyTimeout(5000);
        // A dest published by a pre-split build was copied into tmp above and cannot
        // be read by the statements below. Discard it -- same reasoning as
        // DiscardLegacySchema: rebuilding costs slower scans, converting a multi-GB
        // file on USB costs more.
        {
            bool legacy = false;
            SQLite::Statement probe(tmpDb,
                    "SELECT count(*) FROM pragma_table_info('hashes') WHERE name = 'scan_result'");
            if (probe.executeStep()) {
                legacy = probe.getColumn(0).getInt() > 0;
            }
            if (legacy) {
                alwaysLogAsInfo("HashDatabase::AtomicMergeFromFile: discarding pre-split lookup db", 0, dest);
                tmpDb.exec("DROP INDEX IF EXISTS hashes_timestamp_idx");
                tmpDb.exec("DROP TABLE IF EXISTS hashes");
                tmpDb.exec("DROP TABLE IF EXISTS scans");
            }
        }
        tmpDb.exec("CREATE TABLE IF NOT EXISTS hash_values("
                   "id INTEGER PRIMARY KEY, codec INTEGER NOT NULL, original_size INTEGER NOT NULL, json_blob BLOB NOT NULL)");
        tmpDb.exec("CREATE TABLE IF NOT EXISTS hashes("
                   "hash BLOB PRIMARY KEY CHECK (length(hash) = 32), value_id INTEGER NOT NULL, timestamp INTEGER NOT NULL) WITHOUT ROWID");
        tmpDb.exec("CREATE TABLE IF NOT EXISTS scans(timestamp INTEGER PRIMARY KEY)");
        tmpDb.exec("CREATE TABLE IF NOT EXISTS compression_dictionary("
                   "id INTEGER PRIMARY KEY CHECK (id = 1), zstd_dictionary_id INTEGER NOT NULL, compression_level INTEGER NOT NULL, dictionary_blob BLOB NOT NULL)");
        tmpDb.exec("DROP INDEX IF EXISTS hashes_index");
        tmpDb.exec("CREATE INDEX IF NOT EXISTS hashes_timestamp_idx ON hashes(timestamp)");
        // FD-7339: without this the findings stay in the per-scan file and mdproxy, which
        // reads only the published baseline, would answer every diff-scan hit with no files
        // inside the archive -- the feature would silently do nothing on the second scan.
        tmpDb.exec("CREATE TABLE IF NOT EXISTS archive_findings("
                   "id INTEGER PRIMARY KEY, hash BLOB NOT NULL, json_blob BLOB NOT NULL, timestamp INTEGER NOT NULL)");
        tmpDb.exec("CREATE UNIQUE INDEX IF NOT EXISTS archive_findings_hash_idx ON archive_findings(hash)");
        // Backfill scans from any pre-existing rows in tmp (seeded from dest).
        tmpDb.exec("INSERT OR IGNORE INTO scans(timestamp) SELECT DISTINCT timestamp FROM hashes");

        SQLite::Database srcDb(src_path, SQLite::OPEN_READONLY);
        // value_ids are per-file rowids, so join on the source and re-append each
        // value here, pointing the hash at its new id.
        SQLite::Statement select(srcDb,
                "SELECT h.hash, h.timestamp, v.codec, v.original_size, v.json_blob "
                "FROM hashes h JOIN hash_values v ON v.id = h.value_id");

        SQLite::Transaction txn(tmpDb);
        SQLite::Statement insertValue(tmpDb,
                "INSERT INTO hash_values (codec, original_size, json_blob) VALUES (?, ?, ?)");
        // Newer timestamp wins on hash conflict. A losing incoming row leaves the
        // value it just appended orphaned; retention sweeps those.
        SQLite::Statement insertHash(tmpDb,
                "INSERT INTO hashes (hash, value_id, timestamp) VALUES (?, ?, ?) "
                "ON CONFLICT(hash) DO UPDATE SET "
                "value_id = excluded.value_id, timestamp = excluded.timestamp "
                "WHERE excluded.timestamp > hashes.timestamp");
        SQLite::Statement recordScan(tmpDb, "INSERT OR IGNORE INTO scans(timestamp) VALUES (?)");

        while (select.executeStep()) {
            const int keyBytes = select.getColumn(0).getBytes();
            if (keyBytes != static_cast<int>(hash_util::SHA256_BYTES)) {
                continue;
            }
            const int64_t ts = static_cast<int64_t>(select.getColumn(1).getInt64());

            insertValue.reset();
            insertValue.bind(1, select.getColumn(2).getInt());
            insertValue.bind(2, select.getColumn(3).getInt64());
            insertValue.bind(3, select.getColumn(4).getBlob(), select.getColumn(4).getBytes());
            insertValue.exec();

            insertHash.reset();
            insertHash.bind(1, select.getColumn(0).getBlob(), keyBytes);
            insertHash.bind(2, tmpDb.getLastInsertRowid());
            insertHash.bind(3, ts);
            insertHash.exec();

            recordScan.reset();
            recordScan.bind(1, ts);
            recordScan.exec();
            ++merged;
        }

        // FD-7339: same newer-wins rule as `hashes`, keyed on the same digest, so a rescan
        // that found different contents replaces the old list rather than merging into it.
        // In its own try: a source written before this table existed simply has nothing to
        // contribute, and must not fail the hash merge that already succeeded above.
        try {
            SQLite::Statement selectFindings(srcDb,
                    "SELECT hash, json_blob, timestamp FROM archive_findings");
            SQLite::Statement insertFindings(tmpDb,
                    "INSERT INTO archive_findings (hash, json_blob, timestamp) VALUES (?, ?, ?) "
                    "ON CONFLICT(hash) DO UPDATE SET "
                    "json_blob = excluded.json_blob, timestamp = excluded.timestamp "
                    "WHERE excluded.timestamp > archive_findings.timestamp");

            while (selectFindings.executeStep()) {
                const int keyBytes = selectFindings.getColumn(0).getBytes();
                if (keyBytes != static_cast<int>(hash_util::SHA256_BYTES)) {
                    continue;
                }
                insertFindings.reset();
                insertFindings.bind(1, selectFindings.getColumn(0).getBlob(), keyBytes);
                insertFindings.bind(2, selectFindings.getColumn(1).getBlob(), selectFindings.getColumn(1).getBytes());
                insertFindings.bind(3, static_cast<int64_t>(selectFindings.getColumn(2).getInt64()));
                insertFindings.exec();
            }
        } catch (const SQLite::Exception &e) {
            alwaysLogAsTrace("HashDatabase::AtomicMergeFromFile: no archive findings in source",
                    e.getErrorCode(), src_path);
        }

        txn.commit();
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("HashDatabase::AtomicMergeFromFile SQLite Exception:" << e.what(),
                e.getErrorCode(), src_path);
        for (const auto *suffix : { "", "-wal", "-shm", "-journal" }) {
            fs::remove(tmp + suffix, ec);
        }
        return false;
    }

    // Atomic publish. POSIX rename(2) is atomic on the same filesystem; on
    // Windows callers must ensure no reader has dest open.
    fs::rename(tmp, dest, ec);
    if (ec) {
        alwaysLogAsError("HashDatabase::AtomicMergeFromFile: rename failed",
                0, ec.message());
        fs::remove(tmp, ec);
        return false;
    }

    // Drop any leftover -wal / -shm from a previous WAL-mode generation of the
    // destination. Without this, a readonly reader could still try to open a
    // stale -shm and fail with SQLITE_READONLY.
    for (const auto *suffix : { "-wal", "-shm", "-journal" }) {
        fs::remove(dest + suffix, ec);
    }

    alwaysLogAsInfo(simple_format("HashDatabase::AtomicMergeFromFile: merged % rows -> %",
                            std::to_string(merged), dest),
            0, {});
    return true;
}
