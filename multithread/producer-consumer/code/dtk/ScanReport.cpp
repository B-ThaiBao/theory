#include "ScanReport.h"
#include "sqlitedb.h"
#include "cached_reports.h"
#include "utils.h"
#include "StringUtils.h"
#include "../../xplat/utils/Logging.h"
#include <boost/asio/post.hpp>
#include <fstream>
extern std::atomic_bool g_should_keep_running;

ScanReport::ScanReport(std::string drive, std::string serial) : _drive{ drive }, _serial{ serial }, _reports{}, _small_rpt_worker(5), _large_rpt_worker(1), _interrupt{false} {
    _mpoint = _drive.substr(0, 1);
}
ScanReport::~ScanReport() {
    _small_rpt_worker.stop();
    _large_rpt_worker.stop();
    // FD-8633: GetInfo can now end in an exception (caught by ReportSummary) while reports it posted are still being
    // read. stop() does not wait for them, and the pools are members declared before _reports and _mResult, which are
    // destroyed first: wait here so a running ReadDB never adds to a gone _reports.
    _small_rpt_worker.join();
    _large_rpt_worker.join();
}

// will move to Utils later
std::time_t to_time_t(std::filesystem::file_time_type ftime) {
    SYSTEMTIME  stSystemTime;
    if (FileTimeToSystemTime((const FILETIME*)&ftime, &stSystemTime))
    {
        LARGE_INTEGER jan1970FT = { 0 };
        jan1970FT.QuadPart = 116444736000000000I64; // january 1st 1970
        LARGE_INTEGER utcFT = { 0 };
        SystemTimeToFileTime(&stSystemTime, (FILETIME *)&utcFT);

        unsigned __int64 utcDosTime = (utcFT.QuadPart - jan1970FT.QuadPart) / 10000000;
        return (time_t)utcDosTime;
    }

    return std::time(nullptr);
}

// FD-8633: the entries of `dir`, read with the error_code forms. GetInfo runs on a thread pool (ReportSummary), where an
// exception nothing catches stops the whole Toolkit, and the throwing forms threw when the drive went away while its
// reports were read (QA: "A device which does not exist was specified" while Windows found the drive again). A range-for
// over a directory_iterator throws from its increment even when the iterator was opened with an error_code. What cannot
// be listed is left out and logged, and false is returned; a folder that is not there holds nothing and is listed.
template <class Fn>
static bool ForEachEntry(const fs::path& dir, Fn&& fn) {
    std::error_code ec;
    fs::directory_iterator it(dir, ec);
    for (const fs::directory_iterator end; !ec && it != end; it.increment(ec))
        fn(*it);
    if (!ec || ec == std::errc::no_such_file_or_directory)
        return true;
    logError(simple_format("[ScanReport] cannot list %: %", dir.string(), ec.message()), 0);
    return false;
}

json11::Json ScanReport::ScanResultSummary(const json11::Json& report_info) {
	auto scan_object = report_info.object_items();
	if (!scan_object.empty()) {
		auto result = json11::Json::object{ {"infected", scan_object["infected"].int_value()},
										{"vulnerable", scan_object["vulnerable"].int_value()},
										{"dlp", scan_object["dlp"].int_value()},
										{"coo", scan_object["coo"].int_value()},
										{"total_files", scan_object["files"].int_value()} };
		if (scan_object.find("workflow_name") != scan_object.end()) {
			result["workflow_name"] = scan_object["workflow_name"].int_value();
		}

		return result;
	}
	return json11::Json::object{};
}


json11::Json ScanReport::ReadInSessionJson(const std::string& file_path) {
    std::ifstream ifs(file_path);
    if (!ifs.is_open()) {
        logError(simple_format(R"END([in_session_scan] failed to open %)END", file_path), 0);
        return json11::Json::object{};
    }

    std::string content((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    std::string parse_err;
    auto json = json11::Json::parse(content, parse_err);
    if (!parse_err.empty() || json.is_null()) {
        logError(simple_format(R"END([in_session_scan] parse error in %: %)END", file_path, parse_err), 0);
        return json11::Json::object{};
    }

    auto obj = json.object_items();
    if (obj["start_time"].is_null() || obj["uuid"].is_null()) {
        logError(simple_format(R"END([in_session_scan] missing required fields in %)END", file_path), 0);
        return json11::Json::object{};
    }

    const int infected  = obj["infected_total"].int_value();
    const int vuln      = obj["vulnerable_total"].int_value();
    const int dlp       = obj["dlp_total"].int_value();
    const int coo       = obj["coo_total"].int_value();
    const int skipped   = obj["skipped_total"].int_value();
    const int blocked   = obj["blocked_total"].int_value();
    const int files     = obj["files_total"].int_value();
    // `allowed` is a dict of files in the JSON, no allowed_total field — compute it
    const int allowed   = files - infected - vuln - dlp - coo - skipped - blocked;

    auto device_info = json11::Json::object{
        {"hostname",      obj["hostname"].string_value()},
        {"brand_name",    obj["brand_name"].string_value()},
        {"cpu",           obj["cpu"].string_value()},
        {"cpu_cores",     obj["cpu_cores"].string_value()},  // stored as string e.g. "24"
        {"memory",        obj["memory"].string_value()},     // stored as string e.g. "32G"
        {"mdd_version",   obj["mdd_version"].string_value()},
        {"serial_number", obj["serial_number"].string_value()},
        {"ip",            obj["ip"].string_value()},
        {"mac",           obj["mac"].string_value()},
    };

    auto result = json11::Json::object{
        {"name",         fs::path(file_path).stem().string()},
        {"files",        static_cast<double>(files)},
        {"infected",     static_cast<double>(infected)},
        {"vulnerable",   static_cast<double>(vuln)},
        {"dlp",          static_cast<double>(dlp)},
        {"coo",          static_cast<double>(coo)},
        {"allowed",      static_cast<double>(allowed)},
        {"skipped",      static_cast<double>(skipped)},
        {"start_time",   obj["start_time"].number_value()},
        {"stop_time",    obj["stop_time"].number_value()},
        {"uuid",         obj["uuid"].string_value()},
        {"workflow_name", obj["scan_type"].string_value().empty() ? std::string("In-Session Scan") : obj["scan_type"].string_value()},
        {"device_info",  json11::Json(device_info)},
        {"paths",        obj["paths"]},  // array of scanned path strings e.g. ["Memory"]
        {"issue_files",  static_cast<double>(infected + vuln + dlp + coo)},
    };
    return result;
}

std::string ScanReport::FindInSessionJsonPath(const std::string& report_name) const {
    const fs::path in_session_root = fs::path(_drive + "\\") / "reports" / "in_session_scan";
    std::error_code ec;
    if (!fs::is_directory(in_session_root, ec)) return {};

    for (const auto& session_dir : fs::directory_iterator(in_session_root, ec)) {
        if (!session_dir.is_directory()) continue;
        const fs::path candidate = session_dir.path() / (report_name + ".json");
        if (fs::exists(candidate)) return candidate.string();
    }
    return {};
}

// FD-8633: `listed`, when given, says whether the folder could be listed.
static std::string FindJsonInSessionDir(const fs::path& session_dir, bool* listed = nullptr) {
    std::string found;
    const bool ok = ForEachEntry(session_dir, [&found](const fs::directory_entry& file) {
        if (found.empty() && file.path().extension() == ".json")
            found = file.path().string();
    });
    if (listed)
        *listed = ok;
    return found;
}

// FD-8633: a task of the report thread pools: an exception that left it stopped the whole Toolkit. A report that cannot
// be read is left out ("Not all reports extracted") and logged.
void ScanReport::ReadDB(const std::string& file_path) {
    try {
        ReadOneReport(file_path);
    } catch (const std::exception& e) {
        logError(simple_format("[ScanReport] cannot read %: %", file_path, e.what()), 0);
    } catch (...) {
        logError(simple_format("[ScanReport] cannot read %", file_path), 0);
    }
}

void ScanReport::ReadOneReport(const std::string& file_path) {
    if (!g_should_keep_running) { /* DTK-261: try to stop runing thread when close UI */
        _small_rpt_worker.stop();
        _large_rpt_worker.stop();
        return;
    }

    if (_interrupt) {
        return;
    }
    auto ftime = fs::last_write_time(fs::path(file_path));
    auto file_name = fs::path(file_path).filename().string();
    json11::Json report_info = CachedReports::Instance().GetReport(file_name, ftime, _serial);
    if (report_info["invalid"].bool_value()) {
        return;
    }
    auto scan_info_obj = ScanResultSummary(report_info).object_items();
    if (!scan_info_obj.empty()) {
        {
            std::lock_guard<std::mutex> lg(_mResult);
            _reports.push_back({ftime , scan_info_obj});
        }
        return;
    }

    auto output_path = fs::current_path() / (_mpoint + fs::path(file_path).stem().string());
    std::string outdir = output_path.string();
    // outdir preparation
    Utils::RemoveAll(outdir);
    std::error_code ec;
    std::filesystem::create_directory(fs::path(outdir), ec);
    // FD-8633: removed however this ends. ReadDB now catches what is thrown below (a database that cannot be opened),
    // which used to skip the clean-up and leave the extracted report in the Toolkit's folder.
    struct RemoveOnExit {
        const std::string& dir;
        ~RemoveOnExit() { Utils::RemoveAll(dir); }
    } remove_outdir{ outdir };

    // extract
    auto cmd = simple_format(R"END(% x "-i!database.db3" "%" -o"%")END", Utils::QuotedAnsi(Utils::ToolkitProgram(R"(tools\7-Zip\7z.exe)")), file_path, outdir);
    auto retVal = Utils::SimpleSpawn(cmd);
    if (retVal.has_value()) { // extract successfully
        std::string db3_path = outdir + "\\database.db3";
        if (fs::exists(fs::path(db3_path))) {
            DatabaseModel reportdb(db3_path);
            auto report_obj = reportdb.ScanResultBrief().object_items();
            report_obj["name"] = fs::path(file_path).stem().string();
            auto scan_info_obj = ScanResultSummary(report_obj).object_items();
			{
                std::lock_guard<std::mutex> lg(_mResult);
                _reports.push_back({ ftime , scan_info_obj });
            }

            // cache
            CachedReports::Instance().InsertReport(file_name, ftime, _serial, report_obj);
        }
        else {
            // cache
            CachedReports::Instance().InsertReport(file_name, ftime, _serial, json11::Json::object{ {"invalid", true} });
            logError(simple_format(R"END(% is invalid report)END", file_path), 0);
        }
    }
    else {
        _interrupt = true;
        logError(simple_format(R"END([EXTRACT FAILED] % | alot of usb with many reports | slow bus rate usb detected | please remove one or more usb)END", file_path), 0);
        _small_rpt_worker.stop();
        _large_rpt_worker.stop();
    }
}

json11::Json ScanReport::SelectReport(const std::string& file_path) {
    auto ftime = fs::last_write_time(fs::path(file_path));
    auto file_name = fs::path(file_path).filename().string();
    auto report_obj = CachedReports::Instance().GetReport(file_name, ftime, _serial).object_items();
    if (!report_obj.empty()) {
        return report_obj;
    }

    auto output_path = fs::current_path() / (_mpoint + fs::path(file_path).stem().string());
    std::string outdir = output_path.string();
    // outdir preparation
    Utils::RemoveAll(outdir);
    std::filesystem::create_directory(fs::path(outdir));

    // extract
    auto cmd = simple_format(R"END(% x "-i!database.db3" "%" -o"%")END", Utils::QuotedAnsi(Utils::ToolkitProgram(R"(tools\7-Zip\7z.exe)")), file_path, outdir);

    auto retVal = Utils::SimpleSpawn(cmd);
    if (retVal.has_value()) { // extract successfully
        std::string db3_path = outdir + "\\database.db3";
        json11::Json::object report_obj{};
        if (fs::exists(fs::path(db3_path))) {
            DatabaseModel reportdb(db3_path);
            report_obj = reportdb.ScanResultBrief().object_items();
            report_obj["name"] = fs::path(file_path).stem().string();
            // cache
            CachedReports::Instance().InsertReport(file_name, ftime, _serial, report_obj);
        }
        else {
            logError(simple_format(R"END(% does not exist)END", db3_path), 0);
        }
        Utils::RemoveAll(outdir); // clean-up outdir
        return report_obj;
    }

    return json11::Json::object{};
}

json11::Json ScanReport::GetInfo() {
    json11::Json::array large_reports{};
    int cnt = 0;
    std::error_code ec;
    // FD-8633: a folder or an entry that cannot be looked at leaves the summary incomplete, as a report that cannot be
    // read does: it says so rather than show what it saw as everything.
    bool incomplete = !ForEachEntry(fs::path(_drive + "\\") / "reports", [&](const fs::directory_entry& dir_entry) {
        if (dir_entry.path().extension() == ".rpt") {
            cnt++;
            std::string file_path = dir_entry.path().root_path().string() + dir_entry.path().relative_path().string();
            std::error_code size_ec; // FD-8633: one that cannot be measured is counted, not read
            const auto size = fs::file_size(dir_entry.path(), size_ec);
            if (size_ec) {
                logError(simple_format("[ScanReport] cannot read the size of %: %", file_path, size_ec.message()), 0);
            }
            else if (size < 150 * 1024 * 1024) {
                if (!_interrupt && g_should_keep_running) {
                    boost::asio::post(_small_rpt_worker, std::bind(&ScanReport::ReadDB, this, file_path));
                }
            }
            else {
                large_reports.push_back(file_path);
            }
        }
    });

    _small_rpt_worker.join();

    /* process large reports */
    for (const auto& file_path : large_reports) {
        if (!_interrupt && g_should_keep_running) {
            boost::asio::post(_large_rpt_worker, std::bind(&ScanReport::ReadDB, this, file_path.string_value()));
        }
    }
    _large_rpt_worker.join();

    /* process in_session_scan reports — one JSON per session folder */
    const fs::path in_session_root = fs::path(_drive + "\\") / "reports" / "in_session_scan";
    const bool has_sessions = fs::is_directory(in_session_root, ec);
    if (ec && ec != std::errc::no_such_file_or_directory) { // FD-8633: there, but cannot be looked at
        logError(simple_format("[ScanReport] cannot look at %: %", in_session_root.string(), ec.message()), 0);
        incomplete = true;
    }
    if (has_sessions) {
        const bool sessions_listed = ForEachEntry(in_session_root, [&](const fs::directory_entry& session_dir) {
            std::error_code entry_ec;
            const bool is_dir = session_dir.is_directory(entry_ec);
            if (entry_ec) {
                logError(simple_format("[ScanReport] cannot look at %: %", session_dir.path().string(), entry_ec.message()), 0);
                incomplete = true;
                return;
            }
            if (!is_dir) return;
            bool listed = true;
            const auto json_path = FindJsonInSessionDir(session_dir.path(), &listed);
            if (!listed) incomplete = true;
            if (json_path.empty()) return;
            cnt++;
            auto report = ReadInSessionJson(json_path);
            if (report.object_items().empty()) return;
            auto scan_info = ScanResultSummary(report).object_items();
            if (scan_info.empty()) return;
            const auto ftime = fs::last_write_time(fs::path(json_path), entry_ec);
            if (entry_ec) return; // counted, not read
            std::lock_guard<std::mutex> lg(_mResult);
            _reports.push_back({ ftime, scan_info });
        });
        if (!sessions_listed)
            incomplete = true;
    }

    std::sort(_reports.begin(), _reports.end(), [](const auto& lhs, const auto& rhs)->bool {
        return (lhs.first > rhs.first);
        });

    auto retVal = Accumulate().object_items();
    retVal["total_scan"] = static_cast<double>(_reports.size());
    if (_reports.size() > 0) {
        retVal["last_scan"] = static_cast<double>(::to_time_t(_reports.begin()->first));
    }
    retVal["error"] = (cnt == _reports.size() && !incomplete) ? "" : "Not all reports extracted, see log for detail";
    return retVal;
}

json11::Json ScanReport::GetInfo(std::string report_name){
    for (auto const& dir_entry : std::filesystem::directory_iterator{ fs::path(_drive + "\\") / "reports" })
    {
        if ((dir_entry.path().extension() == ".rpt") && (dir_entry.path().stem().string() == report_name)) {
            std::string file_path = dir_entry.path().root_path().string() + dir_entry.path().relative_path().string();
            return SelectReport(file_path);
        }
    }

    const auto json_path = FindInSessionJsonPath(report_name);
    if (!json_path.empty()) {
        return ReadInSessionJson(json_path);
    }

    return json11::Json::object{};
}

json11::Json ScanReport::SelectDrive() {
    json11::Json::object retVal{};
    std::vector<std::pair<std::filesystem::file_time_type, std::string>> reports{};
    std::error_code ec;

    const fs::path reports_root = fs::path(_drive + "\\") / "reports";

    /* enumerate legacy .rpt reports */
    for (auto const& dir_entry : fs::directory_iterator{ reports_root, ec })
    {
        if (dir_entry.path().extension() == ".rpt") {
            auto ftime = fs::last_write_time(dir_entry.path());
            reports.push_back({ ftime, dir_entry.path().stem().string() });
        }
    }

    /* enumerate in_session_scan reports — one JSON per session folder */
    const fs::path in_session_root = reports_root / "in_session_scan";
    if (fs::is_directory(in_session_root, ec)) {
        for (const auto& session_dir : fs::directory_iterator(in_session_root, ec)) {
            if (!session_dir.is_directory()) continue;
            const auto json_path = FindJsonInSessionDir(session_dir.path());
            if (json_path.empty()) continue;
            const fs::path p(json_path);
            reports.push_back({ fs::last_write_time(p), p.stem().string() });
        }
    }

    std::sort(reports.begin(), reports.end(), [](const auto& lhs, const auto& rhs)->bool {
        return (lhs.first > rhs.first);
        });

    json11::Json::array report_lists{};
    for (const auto& ele : reports) {
        json11::Json select_report;
        const auto rpt_path = fs::path(_drive + "\\") / "reports" / (ele.second + ".rpt");
        if (fs::exists(rpt_path)) {
            select_report = SelectReport(rpt_path.string());
        } else {
            const auto json_path = FindInSessionJsonPath(ele.second);
            if (json_path.empty()) continue;
            select_report = ReadInSessionJson(json_path);
        }
        if (select_report.object_items().empty()) continue;
        double num_issues = select_report["issue_files"].number_value();
        report_lists.push_back(json11::Json::object{
            {"time", select_report["stop_time"].number_value()},
            {"name", ele.second},
            {"workflow_name", select_report["workflow_name"].string_value()},
            {"total_processed_files", select_report["files"].number_value()},
            {"issues_detected", num_issues}
            });
    }

    retVal["report_lists"] = report_lists;
    if (!report_lists.empty()) {
        const auto& first_name = (*report_lists.begin())["name"].string_value();
        const auto rpt_path = fs::path(_drive + "\\") / "reports" / (first_name + ".rpt");
        if (fs::exists(rpt_path)) {
            retVal["lastest_report"] = SelectReport(rpt_path.string());
        } else {
            const auto json_path = FindInSessionJsonPath(first_name);
            if (!json_path.empty()) {
                retVal["lastest_report"] = ReadInSessionJson(json_path);
            }
        }
    }

    return retVal;
}

json11::Json ScanReport::Accumulate() {
    int infected = 0;
    int vulnerable = 0;
    int dlp = 0;
    int coo = 0;
    int total_files = 0;
    for (const auto& ele : _reports) {
       infected += ele.second["infected"].int_value();
       vulnerable += ele.second["vulnerable"].int_value();
       dlp += ele.second["dlp"].int_value();
       coo += ele.second["coo"].int_value();
       total_files += ele.second["total_files"].int_value();
    };

    return json11::Json::object{ {"infected", infected},
                                 {"vulnerable", vulnerable},
                                 {"dlp", dlp},
                                 {"coo", coo},
                                 {"total_files", total_files} };
}