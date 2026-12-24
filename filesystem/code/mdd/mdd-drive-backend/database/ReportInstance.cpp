#pragma once
#include "ReportInstance.h"
#include "../../xplat/3rdparty/rapidjson/include/rapidjson/error/en.h"
#include "../../xplat/3rdparty/rapidjson/include/rapidjson/filereadstream.h"
#include "../../xplat/3rdparty/rapidjson/include/rapidjson/filewritestream.h"
#include "../../xplat/3rdparty/rapidjson/include/rapidjson/prettywriter.h"
#include "../../xplat/3rdparty/rapidjson/include/rapidjson/reader.h"
#include "../../xplat/3rdparty/rapidjson/include/rapidjson/stringbuffer.h"
#include "../../xplat/utils/Logging.h"
#include "../../xplat/utils/json11help.h"
#include "../JsonWrite.h"
#include "../MddCoreApi/reports.h"
#include "../MediaManager.h"
#include "../ReportFiles.h"
#include "../Utils.h"
#include "../WorkFlow.h"
#include "../session.h"

#include "../DeviceLayout.h"
#include <boost/asio/post.hpp>
#include <boost/asio/thread_pool.hpp>
#include <stack>

ReportModel::ReportModel() :
        DatabaseModel(),
        _comparedTree(nullptr),
        _mounted{ false } {
    _selected_container.selected_paths = json11::Json::object{};
    _selected_container.selected_size = 0;
    _selected_container.selected_number = 0;
    _selected_container.all_selected = false;
}

std::string ReportModel::GetReportPath(std::string uuid) {
    return Database::Instance()->GetReportPath() + uuid + ".rpt";
}

void ReportModel::InsertFileComparison() {
    this->_comparedTree = std::make_unique<FileComparison>();
    std::string line;
    auto sessionID = this->_comparedTree->StartSession();
    std::ifstream file;
    file.open(simple_format("%/compared_report", _mpoint));
    if (!file.is_open()) {
        this->_comparedTree->EndSession(sessionID);
        return;
    }
    std::getline(file, line); //read first line
    auto startPos = file.tellg();
    file.seekg(0, std::ios::end);
    char ch;
    while (ch != '\n') {
        file.seekg(-2, std::ios::cur);
        if (static_cast<int>(file.tellg()) <= 0) { //If passed the start of the file,
            file.seekg(0); //this is the start of the line
            break;
        }
        file.get(ch);
    }
    auto endPos = file.tellg();
    file.seekg(startPos);
    std::stack<int> invalidData;
    while ((file.tellg() != endPos) && std::getline(file, line)) {
        if ('U' == line[1]) {
            if (line.substr(sizeof("PUSH"), line.find(line, '\n')).empty()) {
                // PUSH empty folder, log it to skipped paired POP later and skipped it
                invalidData.push(1);
                continue;
            } else if (!invalidData.empty())
                invalidData.top()++;
            // push dir
            auto dirName = line.substr(5, line.find('\n', 5) - 5);
            this->_comparedTree->Push(sessionID, dirName);
        } else if ('O' == line[1]) {
            // pop dir
            if (!invalidData.empty()) {
                if (invalidData.top() == 1) {
                    //this POP is paired with PUSH empty folder, remove it from stack and skipped it
                    invalidData.pop();
                    continue;
                } else
                    invalidData.top()--;
            }
            this->_comparedTree->Pop(sessionID);
        } else if ('I' == line[1]) {
            // file name and hash
            std::string line_data = line.substr(5);
            {
                std::string err;
                auto parsedFileData = json11::Json::parse(line_data, err);

                if (err.size() > 0) {
                    alwaysLogAsError(simple_format("Could not parse file data %", line_data), 0, {});
                    return;
                }

                auto fileData = parsedFileData.object_items();
                this->_comparedTree->InsertFileAfterCompare(sessionID, fileData["name"].string_value(), fileData["old_hash"].string_value(), fileData["new_hash"].string_value(), fileData["state"].string_value());
            }
        }
    }
    file.close();
    this->_comparedTree->EndSession(sessionID);
}

bool ReportModel::SelectReport(std::string name, bool force) {
    alwaysLogAsInfo(simple_format("ReportModel::SelectReport name: %, force: %", name, force), 0, {});
    // Exclusive: blocks any reader (e.g. SelectReportPaging holding shared)
    // until they finish their SQLite::Statements on the current _db.
    std::unique_lock<std::shared_mutex> lck(_m_selected);
    if (_mounted) {
        if (!force) {
            return true;
        }
    }
    auto filepath = GetReportPath(name);
    if (!Utils::FileExists(filepath)) {
        alwaysLogAsError(simple_format("Could not find session report: %, aborting", filepath.c_str()), 0, {});
        return false;
    }
    _reportName = name;
    _mpoint = ReportModel::MountPoint(name);
    alwaysLogAsInfo(_mpoint, 0, name);

    if (_db) {
        // The inherited cached insert statements hold a raw sqlite3* into this
        // connection; finalize them before it is replaced below, and commit any
        // open batch first or its rows roll back with the transaction.
        FlushInserts();
        ReleaseCachedStatements();
        delete _db;
        _db = nullptr;
    }

    //remove existed mount point
    Utils::UnMount(_mpoint);
    std::error_code ec;
    if (!fs::create_directories(_mpoint, ec)) {
        alwaysLogAsInfo(simple_format("create directory: % return false with value: %, message: %", _mpoint, ec.value(), ec.message()), 0, {});
    }

    //replace with selected report db
    {
        /* FD-8570: no shell -- single quotes did not protect a report name holding a quote. */
        auto cmd = simple_format(R"END(mount '%' '%' -t squashfs -o loop)END", filepath.c_str(), _mpoint);
        string output;
        auto err = ReportFiles::RunCommand({ "mount", filepath, _mpoint, "-t", "squashfs", "-o", "loop" }, output);
        if (0 != err) {
            json11::Json::object tmp{
                { _mpoint, _reportName },
                { "output", output },
                { "err", err }
            };
            alwaysLogAsError(simple_format("Could not mount: %, aborting", cmd.c_str()), 0, tmp);
            return false;
        }
        _mounted = true;
    }

    // mount successfully, read compared_report and insert into FileComparison
    _comparedTree = nullptr;
    if (Utils::FileExists(simple_format("%/compared_report", _mpoint))) {
        InsertFileComparison();
    }

    _db = new SQLite::Database(simple_format("%/database.db3", _mpoint), SQLite::OPEN_READONLY);
    auto scans = GetAllScans();
    if (scans.size() > 0) { /* scans.size() = 1 always */
        for (auto &scan : scans) {
            _uuid = scan.first;
            _stop_time = scan.second["stop_time"].int_value();
            _device_info_brief = scan.second["device_info_brief"].object_items();
        }
    } else {
        alwaysLogAsError("Could not load scan", 0, {});
    }
    return true;
}

// 'ReportInstance query report' is separated with 'WorkFlowInstance query report'
// 2 action: 'ReportInstance query report' AND 'WorkFlowInstance query report' do not happen simultaneously
// WorkFlowInstance umount does not affect to ReportInstance's mount and vice versa
void ReportModel::Unmount() {
    std::unique_lock<std::shared_mutex> lck(_m_selected);
    if (_db) {
        FlushInserts();
        ReleaseCachedStatements();
        delete _db;
        _db = nullptr;
    }

    Utils::UnMount(_mpoint);
    _mounted = false;
    std::error_code ec;
    fs::remove_all(_mpoint, ec);
    auto err_msg = ec.message();
    if (err_msg != "Success") {
        json11::Json::object tmp_log{ { "mpoint", _mpoint }, { "name", _reportName }, { "error", ec.message() } };
        alwaysLogAsError("remove mpoint", 0, ec.message());
    }
}

std::string ReportModel::MountPoint(std::string rpt_name) {
    auto hash_str = std::hash<std::string>{}(rpt_name);
    return simple_format("/tmp/%", hash_str);
}

/* static std::string FileSelector(Database::FileSection fs, int resultLimit = 0, int position = -1)
{
    string query_string;

    if (fs == Database::FileSection::ALLOWED) {
        query_string += " AND result='Allowed'";
    } else if (fs == Database::FileSection::BLOCKED) {
        query_string += " AND result='Blocked'";
    } else if (fs == Database::FileSection::VULNERABLE) {
        query_string += " AND vulnerable=1";
    } else if (fs == Database::FileSection::INFECTED) {
        query_string += " AND infected=1";
    } else if (fs == Database::FileSection::DLP) {
        query_string += " AND dlp=1";
    } else if (fs == Database::FileSection::COO) {
        query_string += " AND coo=1";
    } else if (fs == Database::FileSection::SKIPPED) {
        query_string += " AND result !='Allowed' AND result != 'Blocked'";
    }

    if (resultLimit > 0) {
        query_string += simple_format(" LIMIT %", resultLimit);
    }

    if (position >= 0) {
        query_string += simple_format(" OFFSET %", position);
    }

    return query_string;
}
 */
static json11::Json::array MakeJsonPaths(std::string paths_string) {
    auto paths = JsonParse(paths_string);

    if (!paths.is_array()) { // error
        alwaysLogAsError("MakeJsonPaths", 0, paths);
        return {};
    }

    return paths.array_items();
}

json11::Json ReportModel::FullScanResults(bool include_allowed) {
    std::shared_lock<std::shared_mutex> lck(_m_selected);
    if (!_db) {
        alwaysLogAsError("FullScanResults: no report selected (_db is null)", 0, {});
        return json11::Json();
    }
    return DatabaseModel::FullScanResults(_uuid, include_allowed);
}

json11::Json::object ReportModel::FileResults(DatabaseModel::FileSection fs, int resultLimit) {
    std::shared_lock<std::shared_mutex> lck(_m_selected);
    if (!_db) {
        alwaysLogAsError("FileResults: no report selected (_db is null)", 0, {});
        return json11::Json::object{};
    }
    return DatabaseModel::FileResults(_uuid, fs, resultLimit);
}

bool ReportModel::DoesDlpExist(std::string dlp_uuid) {
    std::shared_lock<std::shared_mutex> lck(_m_selected);
    if (!_db) {
        return false;
    }
    return DatabaseModel::DoesDlpExist(dlp_uuid);
}

bool ReportModel::DoesVulnExist(std::string cve) {
    std::shared_lock<std::shared_mutex> lck(_m_selected);
    if (!_db) {
        return false;
    }
    return DatabaseModel::DoesVulnExist(cve);
}

json11::Json::object ReportModel::GetDlpByUuid(std::string dlp_uuid) {
    std::shared_lock<std::shared_mutex> lck(_m_selected);
    if (!_db) {
        return json11::Json::object{};
    }
    return DatabaseModel::GetDlpByUuid(dlp_uuid);
}

json11::Json ReportModel::GetVuln(std::string cve) {
    std::shared_lock<std::shared_mutex> lck(_m_selected);
    if (!_db) {
        return json11::Json();
    }
    return DatabaseModel::GetVuln(cve);
}

std::string ReportModel::GetUUID() const {
    return _uuid;
}

json11::Json ReportModel::GetDeviceInfoBrief() const {
    return _device_info_brief;
}

std::string ReportModel::GetMountPoint() const {
    return _mpoint;
}

std::string ReportModel::GetSelectedReportName() const {
    return _reportName;
}

std::string ReportModel::GetSelectedReportPath() const {
    return Database::Instance()->GetReportPath() + _reportName + ".rpt";
}

uint64_t ReportModel::GetCompromisedTotal() {
    if (_comparedTree) {
        _comparedTree->QueryAllFilesBelongFolderRoot(); // FD-2972 | make sure tree traverse at least 1 times before get total files
        return _comparedTree->GetCompromisedCount();
    }

    return 0;
}

double ReportModel::GetCompromisedSizeTotal(double &number_total, std::string prefix_path) {
    if (_comparedTree) {
        return _comparedTree->GetTotalSize(number_total, prefix_path);
    }

    return 0;
}

json11::Json::object ReportModel::GetCompromisedResult() {
    if (_comparedTree) {
        return _comparedTree->QueryAllFilesBelongFolderRoot();
    }

    return json11::Json::object{};
}

json11::Json::object ReportModel::GetDisplayCompromisedResult() {
    if (_comparedTree) {
        return _comparedTree->GetAllFilesBelongFolderRoot();
    }

    return json11::Json::object{};
}

json11::Json::object ReportModel::GetCompromisedFiles(std::string path) {
    json11::Json::object retObj;
    if (_comparedTree) {
        retObj["path"] = _comparedTree->GetDirectoryList(path);
    }
    return retObj;
}

json11::Json::object ReportModel::PrepareWorkflowData(const IDatabase *const database, const std::string &uuid) {
    if (uuid.empty()) {
        return {};
    }

    auto scan = database->GetScanById(uuid);
    auto workflow = database->GetWorkflow(uuid);
    if (workflow.object_items().empty()) {
        return {};
    }
    if (workflow["system_serial_number"].string_value() != Utils::GetDeviceId()) {
        return {};
    }

    // FD-6065: counted from the report tables, not the `scans` row -- see IDatabase.h.
    const auto totals = database->FileTotals(uuid);
    auto results = json11::Json::object{
        { "uuid", uuid },
        // {"start_time", start_time},
        { "stop_time", scan["stop_time"] },
        { "allowed_total", totals.allowed },
        { "clean_file_total", totals.clean },
        { "blocked_total", totals.blocked },
        { "infected_total", totals.infected },
        { "dlp_total", totals.dlp },
        { "vulnerable_total", totals.vulnerable },
        { "coo_total", totals.coo },
        { "files_total", totals.files },
        { "skipped_total", totals.skipped },
        { "workflow", json11::Json::object{ { "id", workflow["id"] }, { "name", workflow["name"] } } },
        { "rerun", Utils::GetDeviceId() == workflow["system_serial_number"].string_value() },
        { "integrity_database_exist", true }
    };
    return results;
}

bool ReportModel::InsertWorkflowToReport(std::string reportName, const json11::Json::object &profile) {
    //Unmount();
    //SelectReport(reportName);
    auto reportFullPath = GetReportPath(reportName);
    auto scan_uuid = GetUUID();

    std::string temp_dir = mdd::DeviceLayout::Install("temp");
    if (!Utils::FileExists(temp_dir)) {
        Filesystem::MakePath(temp_dir); // make unsquash dir
    }
    for (const auto &entry : fs::directory_iterator(temp_dir)) {
        Utils::RemoveFileByCommand(entry.path());
    }

    // report is mounted as read only in _mpoint so updating directly database.db3 in _mpoint is not possible --> copy _mpoint to temp dir and edit
    // unsquash *.rpt file may slower than copy, so here choose copy instead of unsquash
    std::error_code ec;
    fs::copy(_mpoint, temp_dir, fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
    if (ec) {
        alwaysLogAsError(simple_format("Failed to copy % to %, error: %", _mpoint, temp_dir, ec.message()), 0, {});
        return false;
    }
    auto tempDbPath = Filesystem::EnsurePathEnding(temp_dir) + "database.db3";
    Report report(tempDbPath, true);
    // Insert into temp_dir/database.db3
    if (!report.DoesWorkflowExist(scan_uuid))
        report.InsertWorkflow(scan_uuid, profile);
    else
        report.UpdateWorkflow(scan_uuid, profile);

    // remove current rpt file AND create new one
    Utils::RemoveFileByCommand(reportFullPath);
    std::vector<std::string> squashFiles;
    for (const auto &entry : fs::directory_iterator(temp_dir)) {
        squashFiles.push_back(entry.path());
    }
    auto success = Utils::SquashDatabase(squashFiles, reportFullPath);
    if (!success)
        return false;
    Utils::RemoveFileByCommand(temp_dir);

    return true;
}

bool ReportModel::InsertPostActionDbToRpt() {
    auto reportFullPath = GetReportPath(_reportName);
    auto scan_uuid = GetUUID();

    std::string temp_dir = mdd::DeviceLayout::Install("temp");
    if (!Utils::FileExists(temp_dir)) {
        Filesystem::MakePath(temp_dir); // make unsquash dir
    }
    for (const auto &entry : fs::directory_iterator(temp_dir)) {
        Utils::RemoveFileByCommand(entry.path());
    }

    // report is mounted as read only in _mpoint so updating directly database.db3 in _mpoint is not possible --> copy _mpoint to temp dir and edit
    // unsquash *.rpt file may slower than copy, so here choose copy instead of unsquash
    for (const auto &entry : fs::directory_iterator(_mpoint)) {
        auto entry_name = entry.path().filename().string();
        if (entry_name != "post_actions.db3") {
            std::error_code ec;
            auto dst = fs::path(temp_dir) / entry_name;
            fs::copy(entry.path(), dst, fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
            if (ec) {
                alwaysLogAsError(simple_format("Failed to copy % to %, error: %", _mpoint, temp_dir, ec.message()), 0, {});
                return false;
            }
        }
    }

    {
        std::error_code ec;
        fs::copy(mdd::DeviceLayout::Data("backup/post_actions.db3"), temp_dir, fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
    }

    // remove current rpt file AND create new one
    Utils::RemoveFileByCommand(reportFullPath);
    std::vector<std::string> squashFiles;
    for (const auto &entry : fs::directory_iterator(temp_dir)) {
        squashFiles.push_back(entry.path());
    }
    auto success = Utils::SquashDatabase(squashFiles, reportFullPath);
    if (!success)
        return false;
    Utils::RemoveFileByCommand(temp_dir);

    return true;
}

json11::Json ReportModel::GetAllDeletedFilesBrief(const std::string &post_action_id) const {
    auto post_action_db_path = simple_format("%/post_actions.db3", _mpoint);
    if (!fs::exists(post_action_db_path)) {
        alwaysLogAsInfo(simple_format("report: % has no post action db", _reportName), 0, post_action_db_path);
        return json11::Json::array{};
    }

    //SQLite::Database *post_action_db = new SQLite::Database(post_action_db_path, SQLite::OPEN_READONLY);
    SQLite::Database post_action_db(post_action_db_path, SQLite::OPEN_READONLY);
    // if(!post_action_db){
    //     return json11::Json::array{};
    // }

    //std::string q = simple_format("SELECT src_path FROM export where (deleted=1) AND (actionid=?1)");
    std::string q = simple_format("SELECT src_path FROM export where (deleted=1)");

    try {
        SQLite::Statement query(post_action_db, q);
        //SQLite::bind(query, post_action_id);
        json11::Json::object retVal;
        while (query.executeStep()) {
            auto src_path = query.getColumn(0).getString();
            auto src_path_hash = std::hash<std::string>{}(src_path);
            retVal.insert({ std::to_string(src_path_hash), src_path });
        }
        return retVal;
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
        return json11::Json::array{};
    }
}

double ReportModel::GetStopTime() const {
    return _stop_time;
}

int ReportModel::GetAllDeletedFilesNumber(Database::FileSection type) const {
    auto post_action_db_path = simple_format("%/post_actions.db3", _mpoint);
    if (!fs::exists(post_action_db_path)) {
        alwaysLogAsInfo(simple_format("report: % has no post action db", _reportName), 0, post_action_db_path);
        return 0;
    }

    //SQLite::Database *post_action_db = new SQLite::Database(post_action_db_path, SQLite::OPEN_READONLY);
    SQLite::Database post_action_db(post_action_db_path, SQLite::OPEN_READONLY);
    // if(!post_action_db){
    //     return json11::Json::array{};
    // }

    //std::string q = simple_format("SELECT src_path FROM export where (deleted=1) AND (actionid=?1)");
    auto colum_name = TypeToString(type);
    if (colum_name.empty()) {
        alwaysLogAsError("Cannot lookup type", 0, {});
        return 0;
    }
    std::string q = simple_format("SELECT sum(%) FROM summary", colum_name);

    try {
        SQLite::Statement query(post_action_db, q);
        //SQLite::bind(query, post_action_id);
        json11::Json::object retVal;
        if (query.executeStep()) {
            return query.getColumn(0);
        }
        return 0;
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
        return 0;
    }
}

double ReportModel::GetDeletedFilesNumber(Database::FileSection type, std::string prefix_path, std::string hash) const {
    auto post_action_db_path = simple_format("%/post_actions.db3", _mpoint);
    if (!fs::exists(post_action_db_path)) {
        alwaysLogAsInfo(simple_format("report: % has no post action db", _reportName), 0, post_action_db_path);
        return 0;
    }

    //SQLite::Database *post_action_db = new SQLite::Database(post_action_db_path, SQLite::OPEN_READONLY);
    SQLite::Database post_action_db(post_action_db_path, SQLite::OPEN_READONLY);
    // if(!post_action_db){
    //     return json11::Json::array{};
    // }

    //std::string q = simple_format("SELECT src_path FROM export where (deleted=1) AND (actionid=?1)");
    std::stringstream prefix_ss;
    prefix_ss << "%";
    prefix_ss << prefix_path;
    prefix_ss << "%";
    std::string prefix_str = prefix_ss.str();

    auto column_name = TypeToString(type);
    auto q = simple_format(R"END(SELECT count(*) FROM export where (src_path like '%') and (deleted=1) and (% = 1))END", prefix_str, column_name);
    if (type == Database::FileSection::SKIPPED) {
        column_name = "result";
        q = simple_format(R"END(SELECT count(*) FROM export where (src_path like '%') and (deleted=1) and (% = 'Skipped'))END", prefix_str, column_name);
    }

    if (!hash.empty()) {
        std::stringstream hash_ss;
        hash_ss << "%";
        hash_ss << hash;
        hash_ss << "%";
        std::string hash_str = hash_ss.str();
        q = simple_format(R"END(SELECT count(*) FROM export where (md5 like '%' or sha1 like '%' or sha256 like '%') and (deleted=1) and (% = 1))END", hash_str, hash_str, hash_str, column_name);
        if (type == Database::FileSection::SKIPPED) {
            column_name = "result";
            q = simple_format(R"END(SELECT count(*) FROM export where (md5 like '%' or sha1 like '%' or sha256 like '%') and (deleted=1) and (% = 'Skipped'))END", hash_str, hash_str, hash_str, column_name);
        }
    }

    try {
        SQLite::Statement query(post_action_db, q);
        //SQLite::bind(query, prefix_str, type_int);
        json11::Json::object retVal;
        if (query.executeStep()) {
            return query.getColumn(0);
        }
        return 0;
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
        return 0;
    }
}

double ReportModel::GetDeletedSize(Database::FileSection type, std::string prefix_path, std::string hash) const {
    auto post_action_db_path = simple_format("%/post_actions.db3", _mpoint);
    if (!fs::exists(post_action_db_path)) {
        alwaysLogAsInfo(simple_format("report: % has no post action db", _reportName), 0, post_action_db_path);
        return 0;
    }

    //SQLite::Database *post_action_db = new SQLite::Database(post_action_db_path, SQLite::OPEN_READONLY);
    SQLite::Database post_action_db(post_action_db_path, SQLite::OPEN_READONLY);
    // if(!post_action_db){
    //     return json11::Json::array{};
    // }

    //std::string q = simple_format("SELECT src_path FROM export where (deleted=1) AND (actionid=?1)");
    if (type == Database::FileSection::EVERYTHING) {
        alwaysLogAsError("GetDeletedSize, type is invalid", 0, {});
        return 0;
    }
    auto column_name = TypeToString(type);
    std::stringstream prefix_ss;
    prefix_ss << "%";
    prefix_ss << prefix_path;
    prefix_ss << "%";
    std::string prefix_str = prefix_ss.str();
    std::string q = simple_format(R"END(SELECT sum(file_size) FROM export where (src_path like '%') and (% = 1))END", prefix_str, column_name);
    if (type == Database::FileSection::SKIPPED) {
        column_name = "result";
        q = simple_format(R"END(SELECT sum(file_size) FROM export where (src_path like '%') and (% = 'Skipped'))END", prefix_str, column_name);
    }
    if (!hash.empty()) {
        std::stringstream hash_ss;
        hash_ss << "%";
        hash_ss << hash;
        hash_ss << "%";
        std::string hash_str = hash_ss.str();
        q = simple_format(R"END(SELECT sum(file_size) FROM export where (md5 like '%' or sha1 like '%' or sha256 like '%') and (% = 1))END", hash_str, hash_str, hash_str, column_name);
        if (type == Database::FileSection::SKIPPED) {
            column_name = "result";
            q = simple_format(R"END(SELECT sum(file_size) FROM export where (md5 like '%' or sha1 like '%' or sha256 like '%') and (% = 'Skipped'))END", hash_str, hash_str, hash_str, column_name);
        }
    }

    try {
        SQLite::Statement query(post_action_db, q);
        //SQLite::bind(query, prefix_str);
        json11::Json::object retVal;
        if (query.executeStep()) {
            return query.getColumn(0);
        }
        return 0;
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
        return 0;
    }
}

void ReportModel::AddSelectedPath(MsgServer::Message message) {
    bool select_all_check = false;
    // Lock order: _m_selected (shared) before _m_selected_paths, everywhere.
    // is_select_all_check() below queries _db.
    std::shared_lock<std::shared_mutex> lck(_m_selected);
    std::lock_guard<std::mutex> lg(_m_selected_paths);
    if (_selected_container.all_selected) { /* focus on unselected map */
        auto page = std::to_string(message.inPayload["page"].int_value());
        auto files = message.inPayload["files"].array_items();
        if (files.empty()) {
            select_all_check = is_select_all_check();
            auto payload = json11::Json::object{ { "selected_size", _selected_container.selected_size }, { "selected_number", _selected_container.selected_number }, { "select_all_check", select_all_check } };
            message.outPayload = payload;
            message.Send();
            return;
        }

        for (const auto &ele : files) {
            auto file = ele.object_items();
            auto file_path = file["file_path"].string_value();
            if (!file["checked"].bool_value()) {
                _selected_container.selected_size -= file["file_size"].number_value();
                _selected_container.selected_number--;
                if (_selected_container.unselected_paths.find(page) != _selected_container.unselected_paths.end()) {
                    auto page_obj = _selected_container.unselected_paths[page].object_items();
                    page_obj.insert({ file_path, "" });
                    _selected_container.unselected_paths[page] = page_obj;
                } else {
                    _selected_container.unselected_paths[page] = json11::Json::object{ { file_path, "" } };
                }
            } else {
                if (_selected_container.unselected_paths.find(page) != _selected_container.unselected_paths.end()) {
                    auto paths = _selected_container.unselected_paths.at(page).object_items();
                    if (paths.find(file_path) != paths.end()) {
                        _selected_container.selected_size += file["file_size"].number_value();
                        _selected_container.selected_number++;
                        paths.erase(file_path);
                        if (paths.empty()) {
                            _selected_container.unselected_paths.erase(page);
                        } else {
                            _selected_container.unselected_paths[page] = paths;
                        }
                    }
                }
            }
        }
    } else { /* focus on selected map */
        auto page = std::to_string(message.inPayload["page"].int_value());
        auto files = message.inPayload["files"].array_items();
        if (files.empty()) {
            select_all_check = is_select_all_check();
            auto payload = json11::Json::object{ { "selected_size", _selected_container.selected_size }, { "selected_number", _selected_container.selected_number }, { "select_all_check", select_all_check } };
            message.outPayload = payload;
            message.Send();
            return;
        }

        for (const auto &ele : files) {
            auto file = ele.object_items();
            auto file_path = file["file_path"].string_value();
            if (file["checked"].bool_value()) {
                _selected_container.selected_size += file["file_size"].number_value();
                _selected_container.selected_number++;
                if (_selected_container.selected_paths.find(page) != _selected_container.selected_paths.end()) {
                    auto paths = _selected_container.selected_paths.at(page).object_items();
                    paths.insert({ file_path, "" });
                    _selected_container.selected_paths[page] = paths;
                } else {
                    _selected_container.selected_paths[page] = json11::Json::object{ { file_path, "" } };
                }
            } else {
                if (_selected_container.selected_paths.find(page) != _selected_container.selected_paths.end()) {
                    auto paths = _selected_container.selected_paths.at(page).object_items();
                    if (paths.find(file_path) != paths.end()) {
                        _selected_container.selected_size -= file["file_size"].number_value();
                        _selected_container.selected_number--;
                        paths.erase(file_path);
                        _selected_container.selected_paths[page] = paths;
                    }
                }
            }
        }
    }

    select_all_check = is_select_all_check();
    auto payload = json11::Json::object{ { "selected_size", _selected_container.selected_size }, { "selected_number", _selected_container.selected_number }, { "select_all_check", select_all_check } };
    message.outPayload = payload;
    message.Send();
}

void ReportModel::SelectAll(MsgServer::Message message) {
    const auto type = static_cast<DatabaseModel::FileSection>(message.inPayload["type"].int_value());
    const auto select_all = message.inPayload["select_all"].bool_value();
    std::string prefix_path = message.inPayload["prefix"].string_value();
    std::string hash = "";
    if (!message.inPayload["hash"].is_null()) {
        hash = message.inPayload["hash"].string_value();
    }
    // Lock order: _m_selected (shared) before _m_selected_paths, everywhere.
    std::shared_lock<std::shared_mutex> lck(_m_selected);
    std::lock_guard<std::mutex> lg(_m_selected_paths);
    _selected_container.Clear();
    _selected_container.type = type;
    _selected_container.prefix = prefix_path;
    _selected_container.hash = hash;
    if (!select_all) {
        auto payload = json11::Json::object{ { "selected_size", _selected_container.selected_size }, { "selected_number", _selected_container.selected_number } };
        message.outPayload = payload;
        message.Send();
        return;
    }
    _selected_container.all_selected = true;

    if (!_db) {
        alwaysLogAsError("SelectAll: no report selected (_db is null)", 0, {});
    } else if (type == DatabaseModel::FileSection::CLEAN) {
        double clean_file_total = 0;
        _selected_container.selected_size = GetSizeAndNumberOfCleanFiles(clean_file_total, prefix_path, hash);
        _selected_container.selected_number = clean_file_total;
    } else if (type == DatabaseModel::FileSection::INTEGRITY) {
        double number_total = 0;
        _selected_container.selected_size = GetCompromisedSizeTotal(number_total, prefix_path);
        _selected_container.selected_number = number_total;
    } else if (type == DatabaseModel::FileSection::BOOTSECTOR) {
        auto boot_sectors = DatabaseModel::ShortenBootsectorResults(_uuid).array_items();
        double total_size = 0;
        for (const auto &ele : boot_sectors) {
            total_size += ele["file_size"].number_value();
        }
        _selected_container.selected_size = total_size;
        _selected_container.selected_number = boot_sectors.size();
    } else {
        double number_total = 0;
        _selected_container.selected_size = GetSize(number_total, type, prefix_path, hash) - GetDeletedSize(type, prefix_path, hash);
        _selected_container.selected_number = number_total - GetDeletedFilesNumber(type, prefix_path, hash);
        // FD-8328: quarantined files cannot be selected, so select-all does not count them.
        for (const auto &[file_path, file_size] : QuarantinedFilesLocked(type, prefix_path, hash, DeletedFilePaths())) {
            _selected_container.selected_size -= file_size;
            _selected_container.selected_number--;
        }
    }
    auto payload = json11::Json::object{ { "selected_size", _selected_container.selected_size }, { "selected_number", _selected_container.selected_number } };
    message.outPayload = payload;
    message.Send();
}

/* FD-7606: paths a post action has already removed from the media.
 *
 * "Remove Threats" deletes the file and records it in post_actions.db3 with deleted=1, but the
 * report's own tables still describe the scan as it was, so a select-all resolved from them keeps
 * naming files that are no longer there. The UI already skips deleted rows when the operator ticks
 * them one by one (handleCheckboxAll in ListDetailReportFiles); this is the same rule applied to the
 * select-all case, which only this side can resolve.
 *
 * Reads its own connection to the post-action database and tolerates its absence -- a report with no
 * post action simply has nothing to exclude. */
std::unordered_set<std::string> ReportModel::DeletedFilePaths() const {
    std::unordered_set<std::string> deleted;
    const auto post_action_db_path = simple_format("%/post_actions.db3", _mpoint);
    if (!fs::exists(post_action_db_path)) {
        return deleted; // no post action was run against this report
    }
    const std::string q = "SELECT src_path FROM export WHERE deleted=1";
    try {
        SQLite::Database post_action_db(post_action_db_path, SQLite::OPEN_READONLY);
        SQLite::Statement query(post_action_db, q);
        while (query.executeStep()) {
            deleted.insert(query.getColumn(0).getString());
        }
    } catch (const SQLite::Exception &e) {
        // Better to over-report the selection than to fail it outright, so fall through with
        // whatever was collected -- the caller still gets a usable list.
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
    }
    return deleted;
}

/* FD-8328: files the scan moved into OPSWAT_Quarantine.
 *
 * The original is gone from the media, so "Remove Threats" (and a transfer) has nothing to act on and
 * failed on it with an error. These are the same rule as FD-7606's deleted files, applied to the
 * selection: the UI disables the row, and every count and list resolved here leaves the file out.
 *
 * A file already in `deleted` is left out so that a caller subtracting both never subtracts it twice.
 * The quarantine outcome lives in files.json (`$.quarantine.quarantine_path`, set only when the file
 * WAS quarantined -- see SetFileQuarantine). */
std::unordered_map<std::string, double> ReportModel::QuarantinedFilesLocked(Database::FileSection type,
        const std::string &prefix_path, const std::string &hash, const std::unordered_set<std::string> &deleted) const {
    std::unordered_map<std::string, double> quarantined;
    if (!_db) {
        return quarantined;
    }
    const auto match = hash.empty()
            ? std::string{ "(filename LIKE ?1)" }
            : std::string{ "(json_extract(json, '$.file_info.md5') LIKE ?1 OR json_extract(json, '$.file_info.sha1') LIKE ?1 "
                           "OR json_extract(json, '$.file_info.sha256') LIKE ?1)" };
    const auto q = simple_format(R"END(SELECT filename, json_extract(json, '$.file_info.file_size') AS file_size FROM files WHERE % AND COALESCE(json_extract(json, '$.quarantine.quarantine_path'), '') != '' %)END",
            match, FileSelector(type, 0, -1));
    try {
        SQLite::Statement query(*_db, q);
        query.bind(1, "%" + (hash.empty() ? prefix_path : hash) + "%");
        while (query.executeStep()) {
            auto filename = query.getColumn("filename").getString();
            if (deleted.count(filename) == 0) {
                quarantined[filename] = query.getColumn("file_size").getDouble();
            }
        }
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
    }
    return quarantined;
}

double ReportModel::GetQuarantinedFilesNumber(Database::FileSection type, std::string prefix_path, std::string hash) const {
    std::shared_lock<std::shared_mutex> lck(_m_selected);
    return static_cast<double>(QuarantinedFilesLocked(type, prefix_path, hash, DeletedFilePaths()).size());
}

std::list<std::string> ReportModel::GetSelectedPath() const {
    // Lock order: _m_selected (shared) before _m_selected_paths, everywhere.
    // Keeps _db alive while the SELECT statements below run (FD-7377: a
    // concurrent SelectReport/Unmount deleted _db mid-query and crashed mdd).
    std::shared_lock<std::shared_mutex> lck(_m_selected);
    std::lock_guard<std::mutex> lg(_m_selected_paths);

    auto paths = CollectSelectedPathsLocked();

    /* FD-7606: drop anything a post action has since removed. Done here, on the one path every
       caller goes through, rather than in each of them -- it matters most for "Skip for future
       scans", where listing a removed file is not just confusing: adding a threat the operator just
       deleted to the skip list would stop a future copy of it being scanned at all. */
    const auto deleted = DeletedFilePaths();
    if (!deleted.empty()) {
        const auto before = paths.size();
        paths.remove_if([&deleted](const std::string &path) { return deleted.count(path) > 0; });
        if (before != paths.size()) {
            alwaysLogAsInfo(simple_format("GetSelectedPath: excluded % file(s) already removed by a post action",
                                    static_cast<int>(before - paths.size())),
                    0, {});
        }
    }

    /* FD-8328: and anything the scan quarantined -- the original is no longer where the report says,
       so "Remove Threats" failed on it with an error. A select-all is resolved from the report's own
       tables, which still list it; the UI cannot exclude it from that case. */
    const auto quarantined = QuarantinedFilesLocked(DatabaseModel::FileSection::EVERYTHING, "", "", deleted);
    if (!quarantined.empty()) {
        const auto before = paths.size();
        paths.remove_if([&quarantined](const std::string &path) { return quarantined.count(path) > 0; });
        if (before != paths.size()) {
            alwaysLogAsInfo(simple_format("GetSelectedPath: excluded % quarantined file(s)",
                                    static_cast<int>(before - paths.size())),
                    0, {});
        }
    }
    return paths;
}

std::list<std::string> ReportModel::CollectSelectedPathsLocked() const {
    std::list<std::string> ret_val;
    if (_selected_container.all_selected && !_db) {
        alwaysLogAsError("GetSelectedPath: no report selected (_db is null)", 0, {});
        return ret_val;
    }
    std::stringstream prefix_ss;
    prefix_ss << "%";
    prefix_ss << _selected_container.prefix;
    prefix_ss << "%";
    std::string prefix_str = prefix_ss.str();
    /* FD-3212 */
    std::stringstream hash_ss;
    hash_ss << "%";
    hash_ss << _selected_container.hash;
    hash_ss << "%";
    std::string hash_str = hash_ss.str();

    if (!_selected_container.all_selected) {
        for (const auto &[page, paths] : _selected_container.selected_paths) {
            for (const auto &[file_path, tmp] : paths.object_items()) {
                ret_val.push_back(file_path);
            }
        }
        return ret_val;
    } else if (_selected_container.all_selected && _selected_container.unselected_paths.empty()) {
        if (_selected_container.type == DatabaseModel::FileSection::CLEAN) {
            std::string q = _selected_container.hash.empty() ? simple_format(R"END(SELECT filepath FROM clean_files where (filepath like '%'))END", prefix_str) : simple_format(R"END(SELECT filepath FROM clean_files where (json_extract(json, '$.file_info.md5') like '%') or (json_extract(json, '$.file_info.sha1') like '%') or (json_extract(json, '$.file_info.sha256') like '%'))END", hash_str, hash_str, hash_str);
            try {
                SQLite::Statement query(*_db, q);
                //SQLite::bind(query, prefix_str);
                while (query.executeStep()) {
                    auto filepath = query.getColumn("filepath").getString();
                    ret_val.push_back(filepath);
                }
                return ret_val;
            } catch (const SQLite::Exception &e) {
                alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
                return std::list<std::string>{};
            }
        } else if (_selected_container.type == DatabaseModel::FileSection::EVERYTHING) {
            return {};
        } else {
            auto selector = FileSelector(_selected_container.type, 0, -1);
            std::string q = _selected_container.hash.empty() ? simple_format(R"END(SELECT filename FROM files where (filename like '%') %)END", prefix_str, selector) : simple_format(R"END(SELECT filename FROM files where (json_extract(json, '$.file_info.md5') like '%') or (json_extract(json, '$.file_info.sha1') like '%') or (json_extract(json, '$.file_info.sha256') like '%') %)END", hash_str, hash_str, hash_str, selector);
            try {
                SQLite::Statement query(*_db, q);
                //SQLite::bind(query, prefix_str);
                while (query.executeStep()) {
                    auto filepath = query.getColumn("filename").getString();
                    ret_val.push_back(filepath);
                }
                return ret_val;
            } catch (const SQLite::Exception &e) {
                alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
                return std::list<std::string>{};
            }
        }
    } else if (_selected_container.all_selected && !_selected_container.unselected_paths.empty()) {
        json11::Json::object flat_unselected_paths;
        for (const auto &[page, paths] : _selected_container.unselected_paths) {
            for (const auto &[file_path, tmp] : paths.object_items()) {
                flat_unselected_paths.insert({ file_path, "" });
            }
        }

        if (_selected_container.type == DatabaseModel::FileSection::CLEAN) {
            std::string q = _selected_container.hash.empty() ? simple_format(R"END(SELECT filepath FROM clean_files where (filepath like '%'))END", prefix_str) : simple_format(R"END(SELECT filepath FROM clean_files where (json_extract(json, '$.file_info.md5') like '%') or (json_extract(json, '$.file_info.sha1') like '%') or (json_extract(json, '$.file_info.sha256') like '%'))END", hash_str, hash_str, hash_str);
            try {
                SQLite::Statement query(*_db, q);
                //SQLite::bind(query, prefix_str);
                while (query.executeStep()) {
                    auto filepath = query.getColumn("filepath").getString();
                    if (flat_unselected_paths.find(filepath) == flat_unselected_paths.end()) {
                        ret_val.push_back(filepath);
                    }
                }
                return ret_val;
            } catch (const SQLite::Exception &e) {
                alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
                return std::list<std::string>{};
            }
        } else if (_selected_container.type == DatabaseModel::FileSection::EVERYTHING) {
            return {};
        } else {
            auto selector = FileSelector(_selected_container.type, 0, -1);
            std::string q = _selected_container.hash.empty() ? simple_format(R"END(SELECT filename FROM files where (filename like '%') %)END", prefix_str, selector) : simple_format(R"END(SELECT filename FROM files where (json_extract(json, '$.file_info.md5') like '%') or (json_extract(json, '$.file_info.sha1') like '%') or (json_extract(json, '$.file_info.sha256') like '%') %)END", hash_str, hash_str, hash_str, selector);
            try {
                SQLite::Statement query(*_db, q);
                //SQLite::bind(query, prefix_str);
                while (query.executeStep()) {
                    auto filepath = query.getColumn("filename").getString();
                    if (flat_unselected_paths.find(filepath) == flat_unselected_paths.end()) {
                        ret_val.push_back(filepath);
                    }
                }
                return ret_val;
            } catch (const SQLite::Exception &e) {
                alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
                return std::list<std::string>{};
            }
        }
    }
    alwaysLogAsError("GetSelectedPath unexpected _selected_container.all_selected", 0, _selected_container.all_selected);
    return std::list<std::string>{};
}

void ReportModel::ClearReportCache() {
    std::lock_guard<std::mutex> lg(_m_selected_paths);
    _selected_container.Clear();
}

void ReportModel::SetTypePrefixHash(const std::string &prefix, const std::string &hash, FileSection fs) {
    std::lock_guard<std::mutex> lg(_m_selected_paths);
    _selected_container.type = fs;
    _selected_container.prefix = prefix;
    _selected_container.hash = hash;
}

void ReportModel::UpdatePayload(json11::Json::object &payload) const {
    std::lock_guard<std::mutex> lg(_m_selected_paths);
    payload["selected_size"] = _selected_container.selected_size;
    payload["selected_number"] = _selected_container.selected_number;
}

json11::Json ReportModel::GetAllCleanFilesDetail(std::string uuid, int limit, int offset, std::string prefix, std::string hash) const {
    std::string page_str = "";
    std::stringstream prefix_ss;
    prefix_ss << "%";
    prefix_ss << prefix;
    prefix_ss << "%";
    std::string prefix_str = prefix_ss.str();

    // Lock order: _m_selected (shared) before _m_selected_paths, everywhere.
    std::shared_lock<std::shared_mutex> lck(_m_selected);
    std::lock_guard<std::mutex> lg(_m_selected_paths);
    if (!_db) {
        alwaysLogAsError("GetAllCleanFilesDetail: no report selected (_db is null)", 0, {});
        return json11::Json();
    }
    //auto q = "SELECT filename,hash FROM clean_files where uuid=?1";
    auto q = simple_format(R"END(SELECT filepath,json FROM clean_files where filepath like '%')END", prefix_str);
    if (!hash.empty()) {
        std::stringstream hash_ss;
        hash_ss << "%";
        hash_ss << hash;
        hash_ss << "%";
        std::string hash_str = hash_ss.str();
        q = simple_format(R"END(SELECT filepath,json FROM clean_files where (json_extract(json, '$.file_info.md5') like '%') or (json_extract(json, '$.file_info.sha1') like '%') or (json_extract(json, '$.file_info.sha256') like '%'))END", hash_str, hash_str, hash_str);
    }
    if (limit > 0) {
        q += simple_format(" LIMIT %", limit);
    }

    if (offset >= 0) {
        q += simple_format(" OFFSET %", offset);
        if (limit > 0) {
            page_str = std::to_string((offset / limit) + 1);
        }
    }
    try {
        SQLite::Statement query(*_db, q);
        //SQLite::bind(query, prefix_str);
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
            auto undefined_utf_8 = result["undefined_utf_8"].bool_value();

            auto checked = false;
            if (_selected_container.all_selected) {
                checked = true;
                if (_selected_container.unselected_paths.find(page_str) != _selected_container.unselected_paths.end()) {
                    auto unselected_paths_of_page = _selected_container.unselected_paths.at(page_str).object_items();
                    checked = !(unselected_paths_of_page.find(filepath) != unselected_paths_of_page.end());
                }
            } else {
                if (_selected_container.selected_paths.find(page_str) != _selected_container.selected_paths.end()) {
                    auto selected_paths_of_page = _selected_container.selected_paths.at(page_str).object_items();
                    checked = (selected_paths_of_page.find(filepath) != selected_paths_of_page.end());
                }
            }

            json11::Json::object tmp{
                { "file_name", file_name },
                { "file_path", filepath },
                { "file_size", file_size },
                { "last_scanned", last_scanned },
                { "sha256", sha256 },
                { "sha1", sha1 },
                { "md5", md5 },
                { "undefined_utf_8", undefined_utf_8 },
                { "clean", result["clean"].bool_value() },
                { "detected_engine", result["detected_engine"].string_value() },
                { "checked", checked }
            };

            auto file_path_hash = std::hash<std::string>{}(filepath);
            cleanFiles.insert({ std::to_string(file_path_hash), tmp });
        }

        return cleanFiles;
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
        return json11::Json();
    }
}

json11::Json ReportModel::GetAllBlockedFilesDetail(std::string uuid, FileSection fs, int limit, int offset, std::string prefix, std::string hash) const {
    std::string page_str = "";
    std::stringstream prefix_ss;
    prefix_ss << "%";
    prefix_ss << prefix;
    prefix_ss << "%";
    std::string prefix_str = prefix_ss.str();

    // Lock order: _m_selected (shared) before _m_selected_paths, everywhere.
    std::shared_lock<std::shared_mutex> lck(_m_selected);
    std::lock_guard<std::mutex> lg(_m_selected_paths);
    if (!_db) {
        alwaysLogAsError("GetAllBlockedFilesDetail: no report selected (_db is null)", 0, {});
        return json11::Json();
    }
    auto active_engines = GetEngineStatus().array_items();
    //auto q = "SELECT filename,json,infected,vulnerable,dlp,coo FROM files where uuid=?1 AND (infected=1 OR vulnerable=1 OR dlp=1 OR result=\"Skipped\")";
    //auto q = "SELECT filename,json,result,infected,vulnerable,dlp,coo FROM files where (infected=1 OR vulnerable=1 OR dlp=1 OR result=\"Skipped\")";
    auto selector = FileSelector(fs, limit, offset);
    auto q = simple_format(R"END(SELECT filename,json,result,infected,vulnerable,dlp FROM files where filename like '%' %)END", prefix_str, selector);
    if (!hash.empty()) {
        std::stringstream hash_ss;
        hash_ss << "%";
        hash_ss << hash;
        hash_ss << "%";
        std::string hash_str = hash_ss.str();
        q = simple_format(R"END(SELECT filename,json,result,infected,vulnerable,dlp FROM files where (json_extract(json, '$.file_info.md5') like '%') or (json_extract(json, '$.file_info.sha1') like '%') or (json_extract(json, '$.file_info.sha256') like '%') %)END", hash_str, hash_str, hash_str, selector);
    }
    if ((offset >= 0) && (limit > 0)) {
        page_str = std::to_string((offset / limit) + 1);
    }
    try {
        SQLite::Statement query(*_db, q);
        //SQLite::bind(query, prefix_str);
        json11::Json::object blockedFiles;
        while (query.executeStep()) {
            auto filename = query.getColumn("filename").getString();
            auto json_string = query.getColumn("json").getString();
            auto result = JsonParse(json_string).object_items();
            auto skipped = (query.getColumn("result").getString() == "Skipped");
            auto infected = (query.getColumn("infected").getInt64() == 1);
            auto vulnerable = (query.getColumn("vulnerable").getInt64() == 1);
            auto dlp = (query.getColumn("dlp").getInt64() == 1);
            //auto coo = (query.getColumn("coo").getInt64() == 1);

            auto checked = false;
            if (_selected_container.all_selected) {
                checked = true;
                if (_selected_container.unselected_paths.find(page_str) != _selected_container.unselected_paths.end()) {
                    auto unselected_paths_of_page = _selected_container.unselected_paths.at(page_str).object_items();
                    checked = !(unselected_paths_of_page.find(filename) != unselected_paths_of_page.end());
                }
            } else {
                if (_selected_container.selected_paths.find(page_str) != _selected_container.selected_paths.end()) {
                    auto selected_paths_of_page = _selected_container.selected_paths.at(page_str).object_items();
                    checked = (selected_paths_of_page.find(filename) != selected_paths_of_page.end());
                }
            }

            json11::Json::object tmp{
                { "file_name", fs::path(filename).filename().string() },
                { "file_path", filename },
                { "file_size", result["file_info"]["file_size"].number_value() },
                { "sha256", result["file_info"]["sha256"].string_value() },
                { "sha1", result["file_info"]["sha1"].string_value() },
                { "md5", result["file_info"]["md5"].string_value() },
                { "undefined_utf_8", result["undefined_utf_8"].bool_value() },
                //{"last_modified", result["last_modified"].string_value()},
                { "last_scanned", result["scan_results"]["start_time"].string_value() },
                { "skipped", skipped },
                { "infected", infected },
                { "vulnerable", vulnerable },
                { "dlp", dlp },
                { "coo", result["coo"]["coo"].string_value() },
                { "processing_time", result["process_info"]["processing_time"].int_value() },
                { "clean", result["clean"].bool_value() },
                { "detected_engine", result["detected_engine"].string_value() },
                { "scan_details", reduced_scan_detail(result["scan_results"]["scan_details"].object_items(), active_engines).array_items() },
                { "checked", checked }
            };

            std::string scan_all_result_a = result["scan_results"]["scan_all_result_a"].string_value();
            if (scan_all_result_a != "No Threat Detected" && skipped) {
                tmp["scan_all_result_a"] = scan_all_result_a;
            }

            if (result.find("vulnerability_info") != result.end()) {
                tmp["vulnerability_info"] = result["vulnerability_info"]["result"]["detected_product"]["vulnerabilities"].array_items();
            }
            if (result.find("dlp_info") != result.end()) {
                tmp["dlp_info_hits"] = result["dlp_info"]["hits"].object_items();
            }
            // FD-2454: the in-place quarantine outcome ({result, quarantine_path, quarantined_sha256}),
            // for the report's Quarantine column. Absent when quarantine did not apply to the file.
            if (const auto quarantine = result.find("quarantine"); quarantine != result.end()) {
                tmp["quarantine"] = quarantine->second;
                // FD-8328: never selectable -- GetSelectedPath and SelectAll leave it out too.
                if (!quarantine->second["quarantine_path"].string_value().empty()) {
                    tmp["checked"] = false;
                }
            }
            if (infected == true && result["scan_results"]["current_av_result_a"].string_value() == "No Threat Detected") {
                tmp["detected_engine"] = "Infected Files In Archive";
            }
            if (dlp == true && tmp["dlp_info_hits"].object_items().empty()) {
                tmp["detected_dlp"] = "Files Inside Archive Contain Sensitive Data";
            }
            // FD-7644: the same case for vulnerabilities. An archive is flagged vulnerable
            // because a file INSIDE it is, and that file's CVEs are its own -- the archive
            // carries none -- so the detail panel had nothing to show and fell through to
            // "No Vulnerabilities Report" next to a red Vulnerabilities Found badge.
            if (vulnerable == true && tmp["vulnerability_info"].array_items().empty()) {
                tmp["detected_vulnerability"] = "Files Inside Archive Are Vulnerable";
            }
            auto file_path_hash = std::hash<std::string>{}(filename);
            blockedFiles.insert({ std::to_string(file_path_hash), tmp });
        }

        // FD-6065: a boot sector that could not be scanned belongs in the Skipped section, but
        // it has no row in `files` for the query above to find -- that gap is what made the
        // skipped total disagree with this list. Append it here, on the first page only so it
        // is not repeated on every page, and only for an unfiltered listing: these rows carry
        // no hashes to match a hash search against.
        if (fs == FileSection::SKIPPED && offset <= 0 && hash.empty()) {
            for (const auto &row : SkippedBootSectorRows(uuid)) {
                const auto device = row["file_path"].string_value();
                if (device.find(prefix) == std::string::npos) {
                    continue;
                }
                blockedFiles.insert({ std::to_string(std::hash<std::string>{}(device)), row });
            }
        }

        return blockedFiles;
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
        return json11::Json();
    }
}

json11::Json ReportModel::GetDataIntegrityFilesDetail(std::string uuid, double &total_file, int limit, int offset, std::string prefix) {
    if (prefix.empty()) {
        auto all_compromised_result = GetCompromisedResult();
        if (all_compromised_result.empty() || (offset >= all_compromised_result.size())) {
            return json11::Json::object{};
        }
        total_file = all_compromised_result.size();

        auto start = all_compromised_result.begin();
        if (offset >= 0) {
            std::advance(start, offset); // Move the iterator to the nth element
        }

        auto end = all_compromised_result.begin();
        if ((offset + limit) < all_compromised_result.size()) {
            std::advance(end, offset + limit);
        } else {
            end = all_compromised_result.end();
        }
        json11::Json::object compromised_result(start, end);

        auto uuidMntpnts = MediaManager::I().NonStandardUuidMntPnts();
        json11::Json::array retval;
        std::mutex m_retval;
        boost::asio::thread_pool local_worker(5);
        bool found = true;
        if (!compromised_result.empty()) {
            auto item = *compromised_result.begin(); // Get the first item
            auto file_path = item.first;
            Utils::ReplaceUUIDWithMountPoint1(file_path, uuidMntpnts.cbegin(), uuidMntpnts.cend(), found);
        }

        auto p1 = high_resolution_clock::now();
        if (found) {
            for (const auto &item : compromised_result) {
                auto func = [this, &item, &uuidMntpnts, &m_retval, &retval]() {
                    auto file_path = item.first;
                    file_path = Utils::ReplaceUUIDWithMountPoint(file_path, uuidMntpnts.cbegin(), uuidMntpnts.cend());
                    json11::Json::object db_scan_result = GetFileResultDetail(file_path).object_items();
                    if (!db_scan_result.empty()) {
                        db_scan_result["integrity_state"] = item.second["integrity_state"].string_value();
                        db_scan_result["old_hash"] = item.second["old_hash"].string_value();
                        db_scan_result["new_hash"] = item.second["new_hash"].string_value();
                        std::lock_guard<std::mutex> lg(m_retval);
                        retval.push_back(db_scan_result);
                    } else {
                        json11::Json::object tmp{ { "file_name", fs::path(file_path).filename().string() }, { "file_path", file_path }, { "integrity_state", item.second["integrity_state"].string_value() }, { "old_hash", item.second["old_hash"].string_value() }, { "new_hash", item.second["new_hash"].string_value() } };
                        {
                            std::lock_guard<std::mutex> lg(m_retval);
                            retval.push_back(tmp);
                        }
                    }
                };
                boost::asio::post(local_worker, func);
            }
        } else {
            json11::Json::object tmp{ { "report_name", _reportName }, { "device_id", Utils::GetDeviceId() } };
            alwaysLogAsInfo("data integrity is not run on native host", 0, tmp);
        }

        local_worker.join();
        auto p2 = high_resolution_clock::now();
        auto d1 = std::to_string(duration_cast<milliseconds>(p2 - p1).count());
        alwaysLogAsInfo("GetDataIntegrityFilesDetail milliseconds", 0, d1);
        return retval;
    } else {
        auto all_compromised_result = GetDisplayCompromisedResult();
        if (all_compromised_result.empty() || (offset >= all_compromised_result.size())) {
            return json11::Json::object{};
        }
        /* remove base on prefix */
        for (auto it = all_compromised_result.begin(); it != all_compromised_result.end();) {
            if (it->first.find(prefix) == std::string::npos) {
                it = all_compromised_result.erase(it);
            } else {
                ++it;
            }
        }
        total_file = all_compromised_result.size();

        auto start = all_compromised_result.begin();
        if (offset >= 0) {
            std::advance(start, offset); // Move the iterator to the nth element
        }

        auto end = all_compromised_result.begin();
        if ((offset + limit) < all_compromised_result.size()) {
            std::advance(end, offset + limit);
        } else {
            end = all_compromised_result.end();
        }
        json11::Json::object compromised_result(start, end);

        auto uuidMntpnts = MediaManager::I().NonStandardUuidMntPnts();
        json11::Json::array retval;
        std::mutex m_retval;
        boost::asio::thread_pool local_worker(5);
        bool found = true;
        if (!compromised_result.empty()) {
            auto item = *compromised_result.begin(); // Get the first item
            auto file_path = item.first;
            Utils::ReplaceUUIDWithMountPoint1(file_path, uuidMntpnts.cbegin(), uuidMntpnts.cend(), found);
        }

        auto p1 = high_resolution_clock::now();
        if (found) {
            for (const auto &item : compromised_result) {
                auto func = [this, &item, &retval, &m_retval]() {
                    auto file_path = item.first;
                    //file_path = Utils::ReplaceUUIDWithMountPoint(file_path, uuidMntpnts.cbegin(), uuidMntpnts.cend());
                    json11::Json::object db_scan_result = GetFileResultDetail(file_path).object_items();
                    if (!db_scan_result.empty()) {
                        db_scan_result["integrity_state"] = item.second["integrity_state"].string_value();
                        db_scan_result["old_hash"] = item.second["old_hash"].string_value();
                        db_scan_result["new_hash"] = item.second["new_hash"].string_value();
                        std::lock_guard<std::mutex> lg(m_retval);
                        retval.push_back(db_scan_result);
                    } else {
                        json11::Json::object tmp{ { "file_name", fs::path(file_path).filename().string() }, { "file_path", file_path }, { "integrity_state", item.second["integrity_state"].string_value() }, { "old_hash", item.second["old_hash"].string_value() }, { "new_hash", item.second["new_hash"].string_value() } };
                        {
                            std::lock_guard<std::mutex> lg(m_retval);
                            retval.push_back(tmp);
                        }
                    }
                };
                boost::asio::post(local_worker, func);
            }
        } else {
            json11::Json::object tmp{ { "report_name", _reportName }, { "device_id", Utils::GetDeviceId() } };
            alwaysLogAsInfo("data integrity is not run on native host", 0, tmp);
        }

        local_worker.join();
        auto p2 = high_resolution_clock::now();
        auto d1 = std::to_string(duration_cast<milliseconds>(p2 - p1).count());
        alwaysLogAsInfo("GetDataIntegrityFilesDetail milliseconds", 0, d1);
        return retval;
    }
}

json11::Json ReportModel::GetBlockedFilesDetail(const std::string &filepath) const {
    static auto active_engines = GetEngineStatus().array_items();
    auto q = "SELECT filename,json,result,infected,vulnerable,dlp FROM files where filename=?1";
    try {
        SQLite::Statement query(*_db, q);
        SQLite::bind(query, filepath);
        if (query.executeStep()) {
            auto filename = query.getColumn("filename").getString();
            auto json_string = query.getColumn("json").getString();
            auto result = JsonParse(json_string).object_items();
            auto skipped = (query.getColumn("result").getString() == "Skipped");
            auto infected = (query.getColumn("infected").getInt64() == 1);
            auto vulnerable = (query.getColumn("vulnerable").getInt64() == 1);
            auto dlp = (query.getColumn("dlp").getInt64() == 1);
            //auto coo = (query.getColumn("coo").getInt64() == 1);

            json11::Json::object tmp{
                { "file_name", fs::path(filename).filename().string() },
                { "file_path", filename },
                { "file_size", result["file_info"]["file_size"].number_value() },
                { "sha256", result["file_info"]["sha256"].string_value() },
                { "sha1", result["file_info"]["sha1"].string_value() },
                { "md5", result["file_info"]["md5"].string_value() },
                //{"last_modified", result["last_modified"].string_value()},
                { "last_scanned", result["scan_results"]["start_time"].string_value() },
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
            if (result.find("vulnerability_info") != result.end()) {
                tmp["vulnerability_info"] = result["vulnerability_info"]["result"]["detected_product"]["vulnerabilities"].array_items();
            }
            if (result.find("dlp_info") != result.end()) {
                tmp["dlp_info_hits"] = result["dlp_info"]["hits"].object_items();
            }
            return tmp;
        }
        return json11::Json();

    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
        return json11::Json();
    }
}

json11::Json ReportModel::GetCleanFilesDetail(const std::string &filepath) const {
    auto q = "SELECT filepath,json FROM clean_files where filepath=?1";
    try {
        SQLite::Statement query(*_db, q);
        SQLite::bind(query, filepath);
        if (query.executeStep()) {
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
                { "clean", result["clean"].bool_value() },
                { "detected_engine", result["detected_engine"].string_value() },
                { "checked", false } /* hard code for UI */
            };
            if (scan_all_result_a != "No Threat Detected") {
                tmp["scan_all_result_a"] = scan_all_result_a;
            }
            return tmp;
        }
        return json11::Json();
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), {});
        return json11::Json();
    }
}

std::string ReportModel::TypeToString(Database::FileSection type) const {
    if (type == Database::FileSection::INFECTED) {
        return "infected";
    } else if (type == Database::FileSection::VULNERABLE) {
        return "vulnerable";
    } else if (type == Database::FileSection::DLP) {
        return "dlp";
    } else if (type == Database::FileSection::SKIPPED) {
        return "skipped";
    } else if (type == Database::FileSection::COO) {
        return "coo";
    }
    return "";
}

bool ReportModel::is_select_all_check() const {
    // Callers (AddSelectedPath/SelectAll) hold _m_selected shared; do not
    // re-lock here (shared_mutex is not recursive).
    if (!_db) {
        return false;
    }
    if (_selected_container.all_selected) {
        return _selected_container.unselected_paths.empty();
    } else if (!_selected_container.all_selected) {
        if (_selected_container.type == DatabaseModel::FileSection::CLEAN) {
            return _selected_container.selected_number == TotalCleanFile(_uuid, _selected_container.prefix);
        } else if (_selected_container.type == DatabaseModel::FileSection::EVERYTHING) {
            return false;
        } else {
            // FD-8328: quarantined files cannot be ticked, so "all" means all the others.
            const auto quarantined = QuarantinedFilesLocked(_selected_container.type, _selected_container.prefix, "", DeletedFilePaths()).size();
            return _selected_container.selected_number == (GetAllNOTCleanFiles(_selected_container.type, _selected_container.prefix) - GetDeletedFilesNumber(_selected_container.type, _selected_container.prefix) - static_cast<double>(quarantined));
        }
    }
    return false;
}

json11::Json ReportModel::GetFileResultDetail(const std::string &filepath) const {
    // Sole lock site for GetBlockedFilesDetail/GetCleanFilesDetail — they must
    // not lock _m_selected themselves (shared_mutex is not recursive).
    std::shared_lock<std::shared_mutex> lck(_m_selected);
    if (!_db) {
        alwaysLogAsError("GetFileResultDetail: no report selected (_db is null)", 0, {});
        return json11::Json::object{};
    }
    auto retval = GetBlockedFilesDetail(filepath).object_items();
    if (retval.empty()) {
        retval = GetCleanFilesDetail(filepath).object_items();
    }
    return retval;
}

/* FD-5460: display path ("Disk2/var/log/...") of a scanned file, used by the
 * deleted-files report section. Falls back to the raw filepath when the report
 * has no entry for it (e.g. the report db predates label_filepath). */
std::string ReportModel::GetLabelPathByFile(const std::string &filepath) const {
    std::shared_lock<std::shared_mutex> lck(_m_selected);
    if (!_db) {
        alwaysLogAsError("GetLabelPathByFile: no report selected (_db is null)", 0, {});
        return filepath;
    }

    auto q = "SELECT json_extract(json, '$.label_filepath') FROM files WHERE filename=?1";
    try {
        SQLite::Statement query(*_db, q);
        SQLite::bind(query, filepath);
        if (query.executeStep() && !query.getColumn(0).isNull()) {
            auto label = query.getColumn(0).getString();
            if (!label.empty()) {
                return label;
            }
        }
    } catch (const SQLite::Exception &e) {
        alwaysLogAsError("Database:" << q << " Exception:" << e.what(), e.getErrorCode(), filepath);
    }
    return filepath;
}

void ReportModel::AddTask(const std::string &task_id) {
    std::lock_guard<std::mutex> lg(_m_inprogress_tasks);
    _inprogress_tasks[task_id] = "";
}

void ReportModel::RemoveTask(const std::string &task_id) {
    std::lock_guard<std::mutex> lg(_m_inprogress_tasks);
    _inprogress_tasks.erase(task_id);
    if (_inprogress_tasks.empty()) {
        Unmount();
    }
}

bool ReportModel::IsIdle() const {
    std::lock_guard<std::mutex> lg(_m_inprogress_tasks);
    return _inprogress_tasks.empty();
}
