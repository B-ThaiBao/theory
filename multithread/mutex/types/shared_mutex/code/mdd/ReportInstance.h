#pragma once

#include "../../xplat/3rdparty/json11/json11.hpp"
#include "../MsgServer.h"
#include "../Trie.h"
#include "SQLiteCpp/SQLiteCpp.h"
#include "SQLiteCpp/VariadicBind.h"
#include "database.h"

#include <iostream>
#include <memory>
#include <shared_mutex>
#include <sstream>
#include <string>

class ReportModel : public DatabaseModel {
private:
    std::unique_ptr<FileComparison> _comparedTree;
    void InsertFileComparison();
    json11::Json GetBlockedFilesDetail(const std::string &filepath) const;
    json11::Json GetCleanFilesDetail(const std::string &filepath) const;
    std::string TypeToString(Database::FileSection type) const;
    bool is_select_all_check() const;
    /* FD-3131 | un-mount handle */
    mutable std::mutex _m_inprogress_tasks;
    json11::Json::object _inprogress_tasks;

protected:
    std::string _uuid;
    double _stop_time;
    json11::Json::object _device_info_brief;
    std::string _reportName;
    std::string _mpoint;
    // Reader/writer lock that protects _db lifetime against concurrent
    // SelectReport(force=true)/Unmount (writers: tear down _db and re-mount)
    // vs. pagination/query callers (readers: hold live SQLite::Statement on
    // _db). Writers hold it exclusively; every public ReportModel method that
    // dereferences _db takes the shared side and null-checks _db (FD-7377: a
    // reader hit _db == nullptr during SelectReport's teardown window and
    // segfaulted mdd). Not recursive — inner helpers rely on the caller's
    // lock. Lock order: _m_selected before _m_selected_paths.
    mutable std::shared_mutex _m_selected;
    bool _mounted;

    /* FD-3045 SelectReport paging */
    struct SeletedContainer {
        json11::Json::object selected_paths;
        double selected_size;
        int selected_number;
        bool all_selected; /* all_selected = true ? check unselected_paths : selected_paths */
        DatabaseModel::FileSection type;
        std::string prefix;
        std::string hash;
        json11::Json::object unselected_paths;
        void Clear() {
            selected_paths.clear();
            selected_size = 0;
            selected_number = 0;
            all_selected = false;
            type = DatabaseModel::FileSection::EVERYTHING;
            prefix = "";
            hash = "";
            unselected_paths.clear();
        }
    };
    SeletedContainer _selected_container;
    mutable std::mutex _m_selected_paths;

public:
    ReportModel();
    virtual ~ReportModel() = default;

    bool SelectReport(std::string name, bool force = false);
    void Unmount();

    json11::Json FullScanResults(bool include_allowed = true);
    json11::Json::object FileResults(DatabaseModel::FileSection fs, int resultLimit = 0);
    bool DoesDlpExist(std::string dlp_uuid);
    bool DoesVulnExist(std::string cve);
    json11::Json::object GetDlpByUuid(std::string dlp_uuid);
    json11::Json GetVuln(std::string cve);
    std::string GetUUID() const;
    json11::Json GetDeviceInfoBrief() const;
    std::string GetMountPoint() const;
    std::string GetSelectedReportName() const;
    std::string GetSelectedReportPath() const;
    uint64_t GetCompromisedTotal();
    double GetCompromisedSizeTotal(double &number_total, std::string prefix_path = "");
    json11::Json::object GetCompromisedResult();
    json11::Json::object GetDisplayCompromisedResult(); /* GetCompromisedResult -> replace uuid by mount point */
    json11::Json::object GetCompromisedFiles(std::string path);
    bool InsertWorkflowToReport(std::string reportName, const json11::Json::object &profile);
    bool InsertPostActionDbToRpt();
    json11::Json GetAllDeletedFilesBrief(const std::string &post_action_id) const;
    double GetStopTime() const;
    int GetAllDeletedFilesNumber(Database::FileSection type) const;
    double GetDeletedFilesNumber(Database::FileSection type, std::string prefix_path = "", std::string hash = "") const;
    double GetDeletedSize(Database::FileSection type, std::string prefix_path = "", std::string hash = "") const;
    // FD-8328: quarantined files in the section that a post action has not already removed.
    double GetQuarantinedFilesNumber(Database::FileSection type, std::string prefix_path = "", std::string hash = "") const;
    /* FD-3045 SelectReport paging */
    void AddSelectedPath(MsgServer::Message message);
    void SelectAll(MsgServer::Message message);
    // Excludes files a post action has already removed (FD-7606) and quarantined files (FD-8328).
    std::list<std::string> GetSelectedPath() const;
    void ClearReportCache();
    void SetTypePrefixHash(const std::string &prefix, const std::string &hash, FileSection fs = FileSection::EVERYTHING);
    void UpdatePayload(json11::Json::object &payload) const;
    json11::Json GetAllCleanFilesDetail(std::string uuid, int limit = 0, int offset = -1, std::string prefix = "", std::string hash = "") const;
    json11::Json GetAllBlockedFilesDetail(std::string uuid, FileSection fs = FileSection::EVERYTHING, int limit = 0, int offset = -1, std::string prefix = "", std::string hash = "") const;
    json11::Json GetDataIntegrityFilesDetail(std::string uuid, double &total_file, int limit = 0, int offset = -1, std::string prefix = "");
    json11::Json GetFileResultDetail(const std::string &filepath) const;
    std::string GetLabelPathByFile(const std::string &filepath) const; //FD-5460
    /* FD-3131 | un-mount handle */
    void AddTask(const std::string &task_id);
    void RemoveTask(const std::string &task_id);
    bool IsIdle() const;
    // Exposed so query call sites (e.g. SelectReportPaging) can take a shared
    // lock spanning their _db reads, blocking force-reselect during queries.
    std::shared_mutex &MSelected() const { return _m_selected; }

private:
    /* FD-7606: GetSelectedPath's original body -- resolves the explicit, select-all and
       select-all-minus-exceptions cases. Callers must already hold _m_selected and
       _m_selected_paths; GetSelectedPath takes both, calls this, then filters the result. */
    std::list<std::string> CollectSelectedPathsLocked() const;

    // Paths a post action has already removed from the media (post_actions.db3, deleted=1).
    std::unordered_set<std::string> DeletedFilePaths() const;

    /* FD-8328: filename -> file size of the quarantined files in a section, minus those already in
       `deleted`. Callers must already hold _m_selected. */
    std::unordered_map<std::string, double> QuarantinedFilesLocked(Database::FileSection type,
            const std::string &prefix_path, const std::string &hash,
            const std::unordered_set<std::string> &deleted) const;

public:
    static std::string GetReportPath(std::string uuid);
    static json11::Json::object PrepareWorkflowData(const IDatabase *const database, const std::string &uuid);
    static std::string MountPoint(std::string rpt_name);
};

// class ReportInstance : public ReportModel {
//     ReportInstance(){}
//     ~ReportInstance(){}
// public:
//     ReportInstance(const ReportInstance&) = delete;
//     ReportInstance(ReportInstance&&) = delete;
//     const ReportInstance& operator=(ReportInstance) = delete;

//     static ReportInstance* Instance() {
//         static ReportInstance* instance = new ReportInstance();
//         return instance;
//     }
// };

class Report : public DatabaseModel {
public:
    Report(const std::string &database, bool readWrite = false) {
        auto mode = readWrite ? SQLite::OPEN_READWRITE : SQLite::OPEN_READONLY;
        _db = new SQLite::Database(database, mode);
    }
};

// class WorkFlowInstance : public ReportModel {
// public:
//     WorkFlowInstance(){}
//     ~WorkFlowInstance(){}
//     void Init(std::string report_name, std::string unsquashPath);
// };

inline void RenameOldReport() {
    const string SEARCH_PATH = "/data/reports/*.squash";
    json11::Json::array final_paths;
    vector<string> found_paths;

    if (Filesystem::FindFilesForSearchPattern(SEARCH_PATH, found_paths, false)) {
        for (auto entry : found_paths) {
            auto path = entry.substr(0, entry.length() - 6);
            path += "rpt";
            auto cmd = simple_format("mv '%' '%'", "/data/reports/" + entry, "/data/reports/" + path);
            std::string output;
            if (0 != Utils::SimpleSpawn(cmd, output)) {
                alwaysLogAsError("Could not rename the file: " + cmd + ". ouput: " + output, 0, {});
            }
        }
    }
}
