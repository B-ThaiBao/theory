#include <zlib.h>

#include <algorithm>
#include <chrono>
#include <thread>
#include <sstream>
#include <filesystem>
#include <string>
#include <array>
#include <cctype>
#include <cstring>
#include <ctime>
#include <iomanip>
#include <regex>

#include "Fusion.h"
#include "Logging.h"
#include "sqlitedb.h"
#include "utils.h"
#include "DriveAPI.h"
#include "USBUtils.h"
#include "CertificateManager.h"
#include "Retry.h"
#include "CmSlotLogic.h"
#include "url.hpp"
#include "NetworkMonitor.h"
#include "DriveHashList.h"
#include "OtpDbChangeLogic.h"
#include <unordered_set>
using namespace HCurl;
namespace fs = std::filesystem;

extern std::atomic_bool g_should_keep_running;
#include "FusionInternal.h"

using namespace fusion_internal;

json11::Json ProcessReport::GetProgress() const {
    json11::Json::object ret_val{
        { "percent", _send_rpt_progress }, { "finish", _finish.load() }, { "error", _error }, { "failed_rpt_list", _send_failed_rpt }, { "processed", _processed_rpt }, { "total", _total_rpt }
    };
    return ret_val;
}

json11::Json ProcessReport::GetStandardStatus() {
    using namespace dtkapi;

    Task task;
    // name
    task._name = TaskNames::sync_report;
    // status
    task._state._estatus = _finish ? (_send_failed_rpt.empty() ? dtkapi::State::EStatus::WAITING_FOR_REMOVE : dtkapi::State::EStatus::FAILED) : dtkapi::State::EStatus::PROCESSING;
    // percentage
    task._state._percentage = _send_rpt_progress;
    // message
    if (!_finish) {
        task._state._message = "";
    } else if (!_error.empty()) {
        task._state._estatus = dtkapi::State::EStatus::FAILED;
        task._state._message = _error;
    } else {
        task._state._message = "Report synchronization completed.";
    }
    task._state._step = TaskSteps::sync_report;
    return task.GetJson();
}

unsigned int ProcessReport::UpdateTotalReport() {
    auto directory = Utils::DriveRelativePath(_dos_drive, "reports"); // Target directory
    unsigned int count = 0;

    try {
		for (const auto &entry : fs::recursive_directory_iterator(directory)) {
			if (!entry.is_regular_file()) {
				continue;
			}
			const auto ext = entry.path().extension().string();
			if (ext == ".gz") {
				++count;
			}
		}
    } catch (const fs::filesystem_error &e) {
        driveLog(LogLevel::error, 0, "[UpdateTotalReport]", e.what());
    }
    return count;
}

bool ProcessReport::SendReportCheck() {
	auto central = _usb.GetEnrollmentInfo();
	if (central.is_object() && (central["auto_sync_report_after_scan"].is_null() || !central["auto_sync_report_after_scan"].bool_value())) {
		driveLog(LogLevel::error, 0, "[SendReport] In ui mode, require auto_sync_report_after_scan to be true", {});
		return false;
	}

	/* FD-6681: nothing about the drive or its enrollment is read again here. It is loaded once by whatever gave the
	 * enrollment verdict: the check on plug-in and after a flash (RunAutoCMTasksImpl), or EnrollDrive; with no verdict
	 * yet, IsEnrolledCM below loads it itself. Reading settings.json again here put the raw registration code back under
	 * the `api-key` header an OCM 8 console had converted it for, and CM refused the reports and every heartbeat after. */
	if (auto [enrolled, message] = IsEnrolledCM(CheckEnroll_t::Cached); !enrolled) {
		driveLog(LogLevel::error, 0, "[SendReport] Drive has been not enrolled yet", {});
        return false;
    }

    if (_url.empty() || _workingRegCode.empty() || _deployment_id.empty()) {
		driveLog(LogLevel::error, 0, simple_format("[SendReport] Missing url, regCode, or deployment_id"), json11::Json::object({ { "url", _url }, { "credential_set", !_workingRegCode.empty() }, { "deployment_id", _deployment_id } }));
	}

    ProcessInSessionScanJsonFiles();
	ProcessDeviceInfoJsonFiles();
    _total_rpt = UpdateTotalReport();
    if (_total_rpt == 0) {
        driveLog(LogLevel::info, 0, "[SendReport] No necessary reports found", {});
    }
    return true;
}

void ProcessReport::ProcessInSessionScanJsonFiles() {
	const fs::path reports_dir = Utils::DriveRelativePath(_dos_drive, "reports");
	const fs::path in_session_root = reports_dir / "in_session_scan";
	std::error_code ec;
	if (!fs::exists(in_session_root, ec) || !fs::is_directory(in_session_root, ec)) {
		return;
	}

	unsigned session_dir_count = 0;
	unsigned json_seen = 0;
	unsigned json_ok = 0;

	for (const auto &dir : fs::directory_iterator(in_session_root, ec)) {
		if (ec || !dir.is_directory()) {
			continue;
		}
		++session_dir_count;
		for (const auto &file : fs::directory_iterator(dir.path(), ec)) {
			if (ec || !file.is_regular_file()) {
				continue;
			}
			if (file.path().extension() != ".json") {
				continue;
			}

			const std::string base = ExtractReportBaseFromJson(file.path());
			if (base.empty()) {
				driveLog(LogLevel::info, 0, "[ProcessInSessionScanJsonFiles] skipping non-main JSON", file.path().string());
				continue;
			}

			++json_seen;
			std::ifstream f(file.path(), std::ios::binary);
			if (!f) {
				driveLog(LogLevel::error, 0, "[ProcessInSessionScanJsonFiles] failed to open JSON", file.path().string());
				continue;
			}
			std::string content((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
			std::string parse_err;
			const json11::Json report = json11::Json::parse(content, parse_err);
			if (!parse_err.empty()) {
				json11::Json::object log{ { "path", file.path().string() }, { "err", parse_err } };
				driveLog(LogLevel::error, 0, "[ProcessInSessionScanJsonFiles] JSON parse failed", log);
				continue;
			}
			if (!report.is_object()) {
				driveLog(LogLevel::error, 0, "[ProcessInSessionScanJsonFiles] JSON root is not object", file.path().string());
				continue;
			}
			if (report["start_time"].number_value() <= 0.0) {
				driveLog(LogLevel::error, 0, "[ProcessInSessionScanJsonFiles] invalid start_time", file.path().string());
				continue;
			}
			const std::string uuid = report["uuid"].string_value();
			if (uuid.empty()) {
				driveLog(LogLevel::error, 0, "[ProcessInSessionScanJsonFiles] empty uuid", file.path().string());
				continue;
			}

			const fs::path out_path = file.path().parent_path() / (base + ".json.gz");
			const fs::path txt_path = file.path().parent_path() / (base + ".txt");
			if (!WriteGzipFile(out_path, content)) {
				driveLog(LogLevel::error, 0, "[ProcessInSessionScanJsonFiles] gzip failed", out_path.string());
				continue;
			}

			{
				std::ofstream txt_out(txt_path, std::ios::binary);
				if (!txt_out) {
					driveLog(LogLevel::error, 0, "[ProcessInSessionScanJsonFiles] failed to write txt", txt_path.string());
				} else {
					txt_out << InSessionMddScanReportTxt(report);
					driveLog(LogLevel::info, 0, "[ProcessInSessionScanJsonFiles] wrote txt report", txt_path.string());
				}
			}
			driveLog(LogLevel::info, 0, "[ProcessInSessionScanJsonFiles] wrote gzip report", out_path.string());
			++json_ok;
		}
	}

	const json11::Json done_info = json11::Json::object{
		{ "session_dirs", static_cast<int>(session_dir_count) },
		{ "json_seen", static_cast<int>(json_seen) },
		{ "json_processed", static_cast<int>(json_ok) }
	};
	driveLog(LogLevel::info, 0, "[ProcessInSessionScanJsonFiles] done", done_info);
}

void ProcessReport::ProcessDeviceInfoJsonFiles() {
	const fs::path device_info_root = Utils::DriveRelativePath(_dos_drive, fs::path("reports") / "device_info");

	std::error_code root_ec;
	if (!fs::exists(device_info_root, root_ec) || !fs::is_directory(device_info_root, root_ec)) {
		return;
	}

	const constexpr size_t info_json_max = 100;
	unsigned json_seen = 0;

	// FD-7092: dedup ACROSS every report collected this run BEFORE chunking, not per-chunk -
	// otherwise a chunk's 100-report capacity is wasted on stale duplicates instead of being spent
	// on distinct machines. E.g. 112 raw reports containing 2 duplicate machines must produce a
	// 100 + 10 split, not two under-full summaries.
	std::vector<fs::path> loaded_paths;
	json11::Json::array all_reports;
	for (const auto &path : FusionUtils::CollectDeviceInfoReportFiles(device_info_root)) {
		++json_seen;
		json11::Json report;
		if (!FusionUtils::LoadValidatedDeviceInfoReport(path, report)) {
			continue;
		}
		loaded_paths.push_back(path);
		all_reports.push_back(std::move(report));
	}

	json11::Json::array deduped = FusionUtils::DeduplicateDeviceInfoReports(all_reports);

	// FD-7267: sort oldest-to-newest by scan "timestamp" before chunking, so the overflow chunk(s)
	// end up with the most recently scanned devices instead of an arbitrary split. Must happen here,
	// after dedup - DeduplicateDeviceInfoReports iterates a std::map keyed by (machine_uuid,
	// serial_number), so its output order has no relation to timestamp regardless of input order,
	// and only the deduped/winning timestamp per device is meaningful to sort by.
	std::sort(deduped.begin(), deduped.end(), [](const json11::Json &a, const json11::Json &b) {
		return a["timestamp"].number_value() < b["timestamp"].number_value();
	});

	unsigned json_ok = 0;
	bool all_chunks_ok = true;
	for (size_t offset = 0; offset < deduped.size(); offset += info_json_max) {
		const auto begin = deduped.begin() + offset;
		const auto end = deduped.begin() + (std::min)(offset + info_json_max, deduped.size()); // parenthesised: windows.h may define min
		if (FusionUtils::WriteDeviceInfoSummary(device_info_root, json11::Json::array(begin, end))) {
			++json_ok;
		} else {
			all_chunks_ok = false;
		}
	}

	// FD-7092: keep the originals; only mark them processed (winners and superseded duplicates
	// alike) once every chunk derived from this run succeeded, so CollectDeviceInfoReportFiles
	// skips all of them next time. If any chunk failed, leave all of them unmarked so the whole
	// run - including its duplicates - is retried, rather than letting a stale duplicate resurface
	// later without the newer report that had superseded it.
	if (all_chunks_ok) {
		for (const auto &path : loaded_paths) {
			FusionUtils::MarkDeviceInfoReportProcessed(device_info_root, path);
		}
	}

	const json11::Json done_info = json11::Json::object{
		{ "json_seen", static_cast<int>(json_seen) },
		{ "json_processed", static_cast<int>(json_ok) }
	};
	driveLog(LogLevel::info, 0, "[ProcessDeviceInfoJsonFiles] done", done_info);
}

void ProcessReport::ResetProgress() {
	if (!_finish) {
		return;
	}
	_stopSendReport = false;
	_processed_rpt = 0;
	_total_rpt = 0;
    _send_rpt_progress = 0;
    _error.clear();
    _send_failed_rpt.clear();
    //_finish = false; Do not reset this state to prevent reprocess
}

void ProcessReport::StartNewSession() {
	ResetProgress();
	_finish = false;
}

void ProcessReport::StopSendReport() {
    _stopSendReport = true;
}

std::unique_lock<std::timed_mutex> ProcessReport::HoldReports() {
	std::unique_lock<std::timed_mutex> hold(_mReportRun, std::defer_lock);
	// Stopped again on every wait: a send that was waiting for the lock re-arms the signal when it starts.
	do {
		_stopSendReport = true;
	} while (!hold.try_lock_for(std::chrono::milliseconds(100)));
	return hold;
}

std::string ProcessReport::UploadGzAndCompanions(const std::string &rel_str,
                                                  const fs::path &gz_path,
                                                  const fs::path &reports_dir,
                                                  const std::function<void(const std::string &)> &on_progress)
{
    // Skip the upload if the report already exists on the server; upload it if it does not.
    auto [exists, checkErr] = CheckScanReportExists(rel_str);
    if (!checkErr.empty()) {
        return checkErr;
    }
    if (!exists) {
        auto [uploaded, uploadErr] = UploadScanReport(rel_str);
        if (!uploaded) {
            return uploadErr;
        }
    }
    if (on_progress) on_progress(gz_path.string());

    bool companion_failed = false;
    const std::string cm_version = EffectiveCmVersion();

    if (!ShouldIncludePdfTxt(cm_version)) {
        driveLog(LogLevel::info, 0, "[UploadGzAndCompanions] Skipping companions: OCM version below minimum", _cmVersion);
    } else {
        const std::string base_name = Utils::GetFileNameWithoutExtension(gz_path.filename().string());
        for (const auto &comp_ext : { std::string(".txt"), std::string(".pdf") }) {
            if (_stopSendReport) {
                driveLog(LogLevel::info, 0, "[UploadGzAndCompanions] Stopping companion upload due to stop signal", {});
                break;
            }
            const auto companion_path = gz_path.parent_path() / (base_name + comp_ext);
            std::error_code ec;
            if (!fs::exists(companion_path, ec) || ec) {
                driveLog(LogLevel::info, 0, "[UploadGzAndCompanions] companion not found", companion_path.string());
                continue;
            }
            const fs::path companion_rel = fs::relative(companion_path, reports_dir, ec);
            if (ec) {
                driveLog(LogLevel::error, 0, "[UploadGzAndCompanions] relative path for companion failed", companion_path.string());
                companion_failed = true;
                continue;
            }
            const std::string companion_rel_str = companion_rel.generic_string();
            if (!IsReportFileExist(rel_str, comp_ext.substr(1))) {
                int32_t http_code = UploadReportFile(companion_rel_str, rel_str);
                for (int retry = 0; retry < 3 && !_stopSendReport && (http_code == 503 || http_code == 429); ++retry)
                    http_code = UploadReportFile(companion_rel_str, rel_str);
                if (http_code < 200 || http_code >= 300) {
                    driveLog(LogLevel::error, 0, "[UploadGzAndCompanions] companion upload failed", companion_path.string());
                    companion_failed = true;
                    continue;
                }
            }
        }
    }

    if (!_stopSendReport && !companion_failed && ShouldRemoveReportAfterSync()) {
        if (cm_version.empty()) {
            driveLog(LogLevel::error, 0, "[UploadGzAndCompanions] kept on the drive: the OCM version could not be read", rel_str);
        } else {
            DeleteReportFiles(gz_path, reports_dir);
        }
    }
    return {};
}

// Paths (relative to reports_dir, forward-slash-normalized, no leading
// "reports/") that UploadReportsIn is willing to upload from:
//   reports/*                                  -- root-level report files
//   reports/in_session_scan/session_*/**       -- everything in a session folder
//   reports/device_info/*                      -- root-level device-info files
//   reports/forensics/**                       -- forensics reports
// Anything else under reports/ (stray future subfolders, etc.) is left alone
// here -- add a pattern explicitly rather than falling through. Forensics is
// matched at any depth, mirroring the cleanup keep-list in USBProcess.cpp, so
// a nested layout does not silently stop syncing; a "tmp" folder appearing
// under it is still excluded by IsUnderTmpFolder below.
const std::vector<std::regex> &UploadReportsIncludePatterns() {
	static const std::vector<std::regex> patterns = {
		std::regex(R"(^[^/]+$)"),
		std::regex(R"(^in_session_scan/session_[^/]+/.*$)"),
		std::regex(R"(^device_info/[^/]+$)"),
		std::regex(R"(^forensics/.*$)"),
	};
	return patterns;
}

// A "tmp" folder can appear at any depth (reports/tmp, but also nested inside
// a session folder -- reports/in_session_scan/session_<id>/tmp/ -- both are
// staging areas for in-progress writes, never anything finished enough to
// upload). Matches "tmp" as a whole path segment, anywhere in the path, so it
// excludes even if a future include pattern would otherwise have matched.
bool IsUnderTmpFolder(const std::string &relPath) {
	static const std::regex tmpExclude(R"(^(.*/)?tmp(/.*)?$)");
	return std::regex_match(relPath, tmpExclude);
}

void ProcessReport::UploadReportsIn(const fs::path &dir,
                                     const std::function<bool(const fs::path &)> &shouldSkip,
                                     const std::function<void(const std::string &)> &onProgress,
                                     const std::function<void(const std::string &)> &onFailure,
                                     bool &stopped) {
	const auto reports_dir = Utils::DriveRelativePath(_dos_drive, "reports");
	std::vector<std::pair<fs::path, std::string>> reports;
	std::error_code erc;
	auto dir_it = fs::recursive_directory_iterator(dir, fs::directory_options::skip_permission_denied, erc);
	const auto dir_end = fs::recursive_directory_iterator();
	for (; dir_it != dir_end; ++dir_it) {
		const auto& dir_entry = *dir_it;
		if (!g_should_keep_running.load() || _stopSendReport) {
			driveLog(LogLevel::info, 0, "[UploadReportsIn] Stopping report sending due to stop signal", {});
			stopped = true;
			return;
		}
		if (!NetworkMonitor::IsInternetAvailable()) {
			throw FusionUtils::NetworkUnavailableError("Network Failed");
		}
		// Don't even descend into a "tmp" folder -- IsUnderTmpFolder below
		// would exclude every file under it anyway, but skipping the whole
		// subtree here avoids iterating it at all.
		if (dir_entry.is_directory()) {
			// FD-8185: the action log outbox holds no report, and its entries are being removed on another thread meanwhile.
			if (dir_entry.path().filename() == "tmp" || dir_entry.path().filename() == kActionLogsDir) {
				dir_it.disable_recursion_pending();
			}
			continue;
		}
		if (!dir_entry.is_regular_file() || erc) {
			continue;
		}
		const auto path = dir_entry.path();
		if (shouldSkip && shouldSkip(path)) {
			continue;
		}
		std::error_code rel_ec;
		const fs::path rel_to_reports = fs::relative(path, reports_dir, rel_ec);
		if (rel_ec) {
			continue;
		}
		const std::string rel_str = rel_to_reports.generic_string();
		if (IsUnderTmpFolder(rel_str)) {
			continue;
		}
		const auto &includePatterns = UploadReportsIncludePatterns();
		const bool included = std::any_of(includePatterns.begin(), includePatterns.end(),
				[&rel_str](const std::regex &pattern) { return std::regex_match(rel_str, pattern); });
		if (!included) {
			continue;
		}
		const std::string ext = path.extension().string();
		if (ext != ".gz") {
			continue;
		}
		reports.emplace_back(path, rel_str);
	}
	for (const auto &[path, rel_str] : reports) {
		if (!g_should_keep_running.load() || _stopSendReport) {
			driveLog(LogLevel::info, 0, "[UploadReportsIn] Stopping report sending due to stop signal", {});
			stopped = true;
			return;
		}
		if (!NetworkMonitor::IsInternetAvailable()) {
			throw FusionUtils::NetworkUnavailableError("Network Failed");
		}
		auto err = UploadGzAndCompanions(rel_str, path, reports_dir, onProgress);
		if (!err.empty()) {
			_error = err;
			_send_failed_rpt.push_back(rel_str);
			if (onFailure) onFailure(path.string());
		}
	}
}

void ProcessReport::SendReport() {
    // FD-8596 (Copilot review): released last, after the action log thread is joined and the volume flushed.
    const std::lock_guard<std::timed_mutex> running(_mReportRun);
    _finish = false;
    _stopSendReport = false; // re-arm the cancel signal for this send
    _processed_rpt = 0;
    _error.clear();
    _send_failed_rpt.clear();
    _send_rpt_progress = 0;

    if (!SendReportCheck()) {
		_finish = true;
        return;
    }

    /* FD-7665: DeleteReportFiles removes each uploaded report from the drive when
       remove_report_after_sync is on, and fs::remove is unflushed directory metadata -- on an
       RMB=0 drive those deletions can still be cached when the operator unplugs, so reports the
       UI called synced-and-removed come back. Guarded rather than flushed at the end because the
       body below returns and throws from several places, and a sync that stopped half way has
       still deleted whatever it got through. Placed AFTER the SendReportCheck early return: that
       path writes nothing, so it should not pay for a cache commit. */
    Utils::DriveVolumeFlushGuard flush_guard{ [this] { return _dos_drive; }, "sync-reports" };
    _baseline_reports = ReadBaselineReports();
    driveLog(LogLevel::info, 0, simple_format("[SendReport] remove after sync: %", ShouldRemoveReportAfterSync() ? "on" : "off"), nullptr);

    /* FD-8185: the restore action log outbox goes up alongside the reports, not after them: its entries are a few
       hundred bytes each and must neither wait behind a long report upload nor be skipped when that upload stops or
       throws. It is safe beside the report thread -- its own curl handles, its own folder (reports\action_logs, which
       UploadReportsIn does not enter) and read-only use of the credential -- and it is joined below, so the drive
       stays in SENDING_REPORT and under the flush guard until both are done. */
    std::thread action_logs([this] {
        try {
            SendPendingActionLogs();
        } catch (const std::exception &e) {
            driveLog(LogLevel::error, 0, simple_format("[SendPendingActionLogs] pass failed: %", e.what()), nullptr);
        } catch (...) {
            driveLog(LogLevel::error, 0, "[SendPendingActionLogs] pass failed", nullptr);
        }
    });
    // Joined on every way out of this function, a throw below included: a joinable std::thread going out of scope
    // would end the whole Toolkit, not just this sync.
    struct JoinOnExit {
        std::thread &thread;
        ~JoinOnExit() {
            if (thread.joinable()) {
                thread.join();
            }
        }
    } join_action_logs{ action_logs };

    const auto reports_dir = Utils::DriveRelativePath(_dos_drive, "reports");
    const auto device_info_dir = reports_dir / "device_info";

    auto log_progress = [&](const std::string &file) {
        _send_rpt_progress = 100.0 * _processed_rpt / _total_rpt;
        auto log = json11::Json::object{
            { "progress", _send_rpt_progress },
            { "sent", _processed_rpt },
            { "total", _total_rpt },
            { "file", file }
        };
        driveLog(LogLevel::info, 0, "[SendReport] status", log);
    };
    auto on_progress = [&](const std::string &file) {
        ++_processed_rpt;
        log_progress(file);
    };
    // A failed upload is still logged for live progress polling, but must not count towards
    // _processed_rpt/_send_rpt_progress the way a successful one does.
    auto on_failure = [&](const std::string &file) {
        log_progress(file);
    };

	bool stopped = false;
	try {
		// FD-7092: device-info summaries must sync before any other report type.
		std::error_code dir_ec;
		if (fs::exists(device_info_dir, dir_ec) && fs::is_directory(device_info_dir, dir_ec)) {
			UploadReportsIn(device_info_dir, nullptr, on_progress, on_failure, stopped);
		}
		if (!stopped) {
			UploadReportsIn(reports_dir, [&](const fs::path &path) {
				return FusionUtils::IsUnderDirectory(path, device_info_dir);
			}, on_progress, on_failure, stopped);
		}
		if (!stopped && !_stopSendReport && ShouldRemoveReportAfterSync()) {
			if (EffectiveCmVersion().empty()) {
				driveLog(LogLevel::error, 0, "[RemoveSyncedDeviceInfoSources] nothing removed: the OCM version could not be read", nullptr);
			} else {
				RemoveSyncedDeviceInfoSources(reports_dir);
			}
		}
	} catch (FusionUtils::NetworkUnavailableError &e) {
		driveLog(LogLevel::error, 0, simple_format("Error: %", e.what()), nullptr);
		_error = e.what();
	} catch (std::filesystem::filesystem_error &e) {
		{
			auto err = json11::Json::object{
				{ "Error", e.what() }, { "Error_Code", e.code().value() }, { "Error_Message", e.code().message() }
			};
			driveLog(LogLevel::error, 0, "Error", err);
		}
		_error = "Unexpected filesystem error.";
	} catch (const ::std::exception &e) {
		driveLog(LogLevel::error, 0, simple_format("Error: %", e.what()), nullptr);
		_error = "Unexpected error.";
	}
	// FD-8185: the sync is over once the outbox pass has returned too; it ends on its own (stop flag, timeout).
	action_logs.join();

	/* FD-7665: a sync with remove_report_after_sync on deletes each report from the drive once it
	   is uploaded (DeleteReportFiles), and those fs::remove calls are directory-metadata writes
	   with no flush of their own. On an RMB=0 drive the deletions can still be in the OS cache
	   when the operator unplugs, so reports the UI reported as synced-and-removed come back.
	   Flush once here rather than per report -- a volume flush inside the upload loop would cost
	   a full cache commit per file. Runs on every exit path, including the catch blocks, because
	   a sync that stopped half way has still deleted whatever it got through. */
	_finish = true;

	ResetProgress();
}

bool ProcessReport::ShouldIncludePdfTxt(const std::string &CMVersion) {
	constexpr int32_t MINIMUM_MAJOR_REQUIRED = 10;
	constexpr int32_t MINIMUM_MINOR_REQUIRED = 3;
	constexpr int32_t MINIMUM_PATCH_REQUIRED = 2511;

	std::stringstream ss(CMVersion);

	int32_t major = 0;
	int32_t minor = 0;
	int32_t patch = 0;
	int8_t dot = 0;
	ss >> major >> dot >> minor >> dot >> patch;

	return (std::tie(MINIMUM_MAJOR_REQUIRED, MINIMUM_MINOR_REQUIRED, MINIMUM_PATCH_REQUIRED) <= std::tie(major, minor, patch));
}

std::pair<bool, std::string> ProcessReport::CheckScanReportExists(const std::string &reportId) const {
	const std::string ocmReportId = ReportIdForOcmHttp(reportId);
	std::string url = simple_format(R"(%/console/%/report/scan/%)", _url, _deployment_id, ocmReportId);
    url = std::regex_replace(url, std::regex(" "), "%20");
    const std::string METHOD = "HEAD";

    std::stringstream resBody;
    std::string response;
    Easy curl;
    curl.set_default_options();
    curl.setopt<uint32_t>(CURLOPT_SSL_VERIFYPEER, 0);
    curl.setopt<uint32_t>(CURLOPT_SSL_VERIFYHOST, 0);
    curl.setopt<uint32_t>(CURLOPT_TIMEOUT, 30L); // Full request timeout
    curl.setopt<uint32_t>(CURLOPT_CONNECTTIMEOUT, 30L); // Connection timeout
    curl.setopt<std::ostream *>(CURLOPT_WRITEDATA, &resBody);
    curl.setopt<const char *>(CURLOPT_URL, url.c_str());
    curl.setopt<const char *>(CURLOPT_CUSTOMREQUEST, METHOD.c_str());
    curl.setopt<uint32_t>(CURLOPT_NOBODY, 1L); // Perform HEAD request

    // Create a linked list for headers
    struct curl_slist *headers = NULL;
    headers = curl_slist_append(headers, (simple_format("%: %", _apiKey, _workingRegCode)).c_str());
    headers = curl_slist_append(headers, (simple_format("%: %", "version", _mddVersion)).c_str());
    headers = curl_slist_append(headers, (simple_format("%: %", "Accept", "*/*")).c_str());
    headers = curl_slist_append(headers, (simple_format("%: %", "User-Agent", "MD_Drive/3.0")).c_str());
    headers = curl_slist_append(headers, "Content-Type: application/json; charset=utf-8");
    headers = curl_slist_append(headers, "Accept-Charset: utf-8, iso-8859-1");
    curl.setopt<curl_slist *>(CURLOPT_HTTPHEADER, headers);
    auto [curl_code, http_code] = curl.request();
    curl_slist_free_all(headers); // the request is done with the header list

    response = resBody.str();
    driveLog(LogLevel::info, 0, simple_format("[CheckScanReportExists] http code: %, curl code: %, body: %", http_code, curl_code, response), url);
    std::string err;
    json11::Json body;
    if (!response.empty()) {
        body = json11::Json::parse(response, err);
        if (!err.empty()) {
            driveLog(LogLevel::error, 0, err, response);
        }
    }

    if (curl_code != CURLE_OK) {
        driveLog(LogLevel::error, 0, "[CheckScanReportExists] transfer failed", curl_easy_strerror(curl_code));
        return { false, HCurl::curlErrorMessage(curl_code) };
    }

    switch (static_cast<int>(http_code)) {
        case 200:
            return { true, {} }; // report already exists on the server
        case 404:
            return { false, {} }; // not found -> caller should upload
        case 401:
            driveLog(LogLevel::error, 0, "[CheckScanReportExists] invalid registration code", url);
            return { false, "Invalid registration code." };
        case 409:
            driveLog(LogLevel::info, 0, "[CheckScanReportExists] report already submitted under a different reg code", url);
			return { true, {} };
        default:
            if (std::string msg = HCurl::httpErrorMessage(static_cast<long>(http_code)); !msg.empty()) {
                driveLog(LogLevel::error, 0, "[CheckScanReportExists] server returned error", std::to_string(static_cast<int>(http_code)));
                return { false, msg };
            }
			driveLog(LogLevel::error, 0, "[CheckScanReportExists] unexpected server status", std::to_string(static_cast<int>(http_code)));
			return { false, "Unexpected server response." };
    }
}

bool ProcessReport::IsReportFileExist(const std::string &parentReportId, const std::string &type) const {
    // FD-6681: the parent's id as UploadReportFile sends it -- the only one CM finds the companion by (product.my-staging.us).
    const std::string reportId = ReportIdForOcmHttp(parentReportId);
    const std::string &ext = type;
    std::string url = simple_format(R"(%/file-manager/file)", _url);
    const std::string METHOD = "GET";

    std::stringstream resBody;
    std::string response;
    Easy curl;
    curl.set_default_options();
    curl.setopt<uint32_t>(CURLOPT_SSL_VERIFYPEER, 0);
    curl.setopt<uint32_t>(CURLOPT_SSL_VERIFYHOST, 0);
    curl.setopt<uint32_t>(CURLOPT_TIMEOUT, 30L); // Full request timeout
    curl.setopt<uint32_t>(CURLOPT_CONNECTTIMEOUT, 30L); // Connection timeout
    curl.setopt<std::ostream *>(CURLOPT_WRITEDATA, &resBody);
    curl.setopt<const char *>(CURLOPT_URL, url.c_str());
    curl.setopt<const char *>(CURLOPT_CUSTOMREQUEST, METHOD.c_str());

    // Create a linked list for headers
    struct curl_slist *headers = NULL;
    headers = curl_slist_append(headers, (simple_format("api_key: %", _workingRegCode)).c_str());
    headers = curl_slist_append(headers, simple_format("Content-Type: %", "application/zip").c_str());
    headers = curl_slist_append(headers, simple_format("XF-Report-ID: %", reportId).c_str());
    headers = curl_slist_append(headers, simple_format("XF-Deployment-ID: %", _deployment_id).c_str());
    headers = curl_slist_append(headers, simple_format("XF-Report-Type: %", ext).c_str());
    headers = curl_slist_append(headers, "XF-Product-Type: MDD");
    curl.setopt<curl_slist *>(CURLOPT_HTTPHEADER, headers);
    auto [curl_code, http_code] = curl.request();
    curl_slist_free_all(headers); // the request is done with the header list

    response = resBody.str();
    driveLog(LogLevel::info, 0, simple_format("[IsReportFileExist] http code: %, curl code: %, body: %", http_code, curl_code, response), url);
    std::string err;
    if (!response.empty()) {
        auto parsedResponse = json11::Json::parse(response, err);
        if (!err.empty()) {
            driveLog(LogLevel::error, 0, err, response);
        }
        if (http_code == 200) {
            const json11::Json::object &obj = parsedResponse.object_items();
            const auto url_it = obj.find("url");
            if (url_it != obj.end()) {
                return !url_it->second.string_value().empty();
            }
        }
    }

    return false;
}

// FD-6743: curl xferinfo callback that aborts an in-flight report upload as soon as report
// sending is stopped (StopSendReport sets _stopSendReport) or the app is shutting down. Unlike
// HCurl::Easy::progress_callback (which ignores uploads because dltotal is 0), this fires in
// both directions, so an active PUT/POST is cancelled within ~1s instead of blocking up to
// the 900s request timeout.
int fusion_internal::AbortUploadIfStopped(void *clientp, curl_off_t /*dltotal*/, curl_off_t /*dlnow*/,
                                curl_off_t /*ultotal*/, curl_off_t /*ulnow*/) {
	const auto *stop = static_cast<const std::atomic<bool> *>(clientp);
	if (!g_should_keep_running.load(std::memory_order_relaxed) || (stop && stop->load())) {
		return 1; // non-zero -> CURLE_ABORTED_BY_CALLBACK
	}
	return 0;
}

std::pair<bool, std::string> ProcessReport::UploadScanReport(const std::string &reportId) const {
	const std::string ocmReportId = ReportIdForOcmHttp(reportId);
	std::string url = simple_format(R"(%/console/%/report/scan/%)", _url, _deployment_id, ocmReportId);
    url = std::regex_replace(url, std::regex(" "), "%20");
    const fs::path reportPath = Utils::DriveRelativePath(_dos_drive, fs::path("reports") / reportId);
    std::error_code fsec;
    const auto report_bytes = fs::file_size(reportPath, fsec);
    if (!fsec && report_bytes == 0) {
        driveLog(LogLevel::info, 0, "[UploadScanReport] Skipping zero-size report", reportId);
        return { false, "Report file is empty." };
    }
    std::ifstream file(reportPath, std::ios::binary);
    if (!file) {
        driveLog(LogLevel::fatal, 0, "[UploadScanReport] FILE NOT FOUND: ", reportId);
        return { false, "Report file not found." };
    }
    std::ostringstream buffer;
    buffer << file.rdbuf(); // Read file into buffer
    std::string fileContent = buffer.str();
    if (fileContent.empty()) {
        driveLog(LogLevel::info, 0, "[UploadScanReport] Skipping empty report", reportId);
        return { false, "Report file is empty." };
    }

    const std::string METHOD = "PUT";
    std::stringstream resBody;
    std::string response;
    Easy curl;
    curl.set_default_options();
    curl.setopt<uint32_t>(CURLOPT_SSL_VERIFYPEER, 0);
    curl.setopt<uint32_t>(CURLOPT_SSL_VERIFYHOST, 0);
    curl.setopt<uint32_t>(CURLOPT_TIMEOUT, 900L); // Full request timeout
    curl.setopt<uint32_t>(CURLOPT_CONNECTTIMEOUT, 30L);// Connection timeout
    // FD-6743: cancel the in-flight upload promptly when sending is stopped / shutting down.
    curl.setopt<curl_xferinfo_callback>(CURLOPT_XFERINFOFUNCTION, AbortUploadIfStopped);
    curl.setopt<void *>(CURLOPT_XFERINFODATA, (void *)&_stopSendReport);
    curl.setopt<bool>(CURLOPT_NOPROGRESS, false);
    curl.setopt<std::ostream *>(CURLOPT_WRITEDATA, &resBody);
    curl.setopt<const char *>(CURLOPT_URL, url.c_str());
    curl.setopt<const char *>(CURLOPT_CUSTOMREQUEST, METHOD.c_str());
    curl.setopt<uint32_t>(CURLOPT_POST, 1L);
    curl.setopt<const char *>(CURLOPT_POSTFIELDS, fileContent.c_str());
    curl.setopt<uint32_t>(CURLOPT_POSTFIELDSIZE, fileContent.size());

    char errbuf[CURL_ERROR_SIZE];
    curl.setopt<char*>(CURLOPT_ERRORBUFFER, errbuf);
    /* set the error buffer as empty before performing a request */
    errbuf[0] = 0;

    // Create a linked list for headers
    struct curl_slist *headers = nullptr;
    headers = curl_slist_append(headers, (simple_format("%: %", _apiKey, _workingRegCode)).c_str());
    headers = curl_slist_append(headers, "Content-Type: application/x-gzip");
    headers = curl_slist_append(headers, "Accept: application/json");
    headers = curl_slist_append(headers, "Accept-Charset: utf-8, iso-8859-1");
    headers = curl_slist_append(headers, (simple_format("%: %", "version", _mddVersion)).c_str());
    headers = curl_slist_append(headers, (simple_format("%: %", "serial_number", _usb.GetSerialNumber())).c_str());
    headers = curl_slist_append(headers, (simple_format("%: %", "Accept", "*/*")).c_str());
    headers = curl_slist_append(headers, (simple_format("%: %", "User-Agent", "MD_Drive/3.0")).c_str());
    headers = curl_slist_append(headers, "XF-Report-Type: pdf,txt");
    // FD-7092: tag device-info report uploads so CM records them as scanned-host-only.
    if (FusionUtils::IsDeviceInfoReport(reportId)) {
        headers = curl_slist_append(headers, "XF-Report-Kind: scanned_host_only");
    }
    curl.setopt<curl_slist *>(CURLOPT_HTTPHEADER, headers);

    auto start_time = std::chrono::high_resolution_clock::now();

    auto [curl_code, http_code] = curl.request();
    curl_slist_free_all(headers); // the request is done with the header list

    auto end_time = std::chrono::high_resolution_clock::now();
    auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(end_time - start_time).count();
    driveLog(LogLevel::info, 0,
            simple_format("[UploadScanReport] Upload of % took % ms", ocmReportId, duration),
            {});

    size_t len = strlen(errbuf);
    if (len)
        driveLog(LogLevel::error, 0, simple_format("[UploadReportFile] CURL error %", errbuf), nullptr);
    else
        driveLog(LogLevel::error, 0, simple_format("[UploadReportFile] CURL error %s", curl_easy_strerror(curl_code)), nullptr);

    response = resBody.str();
    driveLog(LogLevel::info, 0, simple_format("[UploadScanReport] http code: %, curl code: %, body: %", http_code, curl_code, response), url);
    std::string err;
	json11::Json parsedResponse;
    if (!response.empty()) {
        parsedResponse = json11::Json::parse(response, err);
        if (!err.empty()) {
            driveLog(LogLevel::error, 0, err, response);
        }
    }

    if (curl_code != CURLE_OK) {
        return { false, HCurl::curlErrorMessage(curl_code) };
    }
    if (http_code != 200) {
		switch (static_cast<int>(http_code)) {
			case 400: {
				driveLog(LogLevel::error, 0, "[UploadScanReport] bad request", url);
				const bool is_processing = parsedResponse["message"].string_value().find("report is already processing") != std::string::npos;
				return { is_processing, is_processing ? "Report is already processing." : "Bad request." };
			}
			case 401:
				driveLog(LogLevel::error, 0, "[UploadScanReport] invalid registration code", url);
				return { false, "Invalid registration code." };
			case 409:
				driveLog(LogLevel::info, 0, "[UploadScanReport] report already submitted under a different reg code", url);
				return { true, {} };
			default:
				driveLog(LogLevel::error, 0, "[UploadScanReport] server returned error", std::to_string(static_cast<int>(http_code)));
				break;
        }

        std::string msg = HCurl::httpErrorMessage(static_cast<long>(http_code));
		if (msg.empty()) {
			auto message = parsedResponse["message"].string_value();
			auto desc = parsedResponse["desc"].string_value();
			msg = !message.empty() ? message : ( !desc.empty() ? desc : std::string("Some reports failed to upload.") );
        }
        return { false, msg };
    }
    return { true, {} };
}

int32_t ProcessReport::UploadReportFile(const std::string &companion_file, const std::string &report_id) const {
    std::string url = simple_format("%/file-manager/upload", _url.c_str());
    std::map<std::string, std::string> content_type{
        { "pdf", "application/pdf" },
        { "txt", "text/plain" }
    };

    const fs::path filePath = Utils::DriveRelativePath(_dos_drive, fs::path("reports") / companion_file);
    std::error_code fsec;
    const auto companion_bytes = fs::file_size(filePath, fsec);
    if (!fsec && companion_bytes == 0) {
        driveLog(LogLevel::info, 0, "[UploadReportFile] Skipping zero-size file", companion_file);
        return 200;
    }
    const std::string parent_ocm_id = ReportIdForOcmHttp(report_id);
    std::ifstream file(filePath, std::ios::binary);
    if (!file) {
        driveLog(LogLevel::fatal, 0, "[UploadReportFile] FILE NOT FOUND: ", filePath.string());
        return false;
    }

    std::ostringstream fileBuffer;
    fileBuffer << file.rdbuf();
    const std::string fileContent = fileBuffer.str();
    if (fileContent.empty()) {
        driveLog(LogLevel::info, 0, "[UploadReportFile] Skipping empty file", companion_file);
        return 200;
    }

    const std::string METHOD = "POST";
    Easy curl;
    curl.set_default_options();
    curl.setopt<uint32_t>(CURLOPT_SSL_VERIFYPEER, 0);
    curl.setopt<uint32_t>(CURLOPT_SSL_VERIFYHOST, 0);
    curl.setopt<uint32_t>(CURLOPT_TIMEOUT, 900L); // Full request timeout
    curl.setopt<uint32_t>(CURLOPT_CONNECTTIMEOUT, 30L); // Connection timeout
    // FD-6743: cancel the in-flight upload promptly when sending is stopped / shutting down.
    curl.setopt<curl_xferinfo_callback>(CURLOPT_XFERINFOFUNCTION, AbortUploadIfStopped);
    curl.setopt<void *>(CURLOPT_XFERINFODATA, (void *)&_stopSendReport);
    curl.setopt<bool>(CURLOPT_NOPROGRESS, false);

    std::stringstream resBody;
    curl.setopt<std::ostream *>(CURLOPT_WRITEDATA, &resBody);
    curl.setopt<const char *>(CURLOPT_URL, url.c_str());
    curl.setopt<const char *>(CURLOPT_CUSTOMREQUEST, METHOD.c_str());

    curl.setopt<const char *>(CURLOPT_POSTFIELDS, fileContent.data());
    curl.setopt<uint32_t>(CURLOPT_POSTFIELDSIZE, fileContent.size());

    char errbuf[CURL_ERROR_SIZE];
    curl.setopt<char *>(CURLOPT_ERRORBUFFER, errbuf);
    /* set the error buffer as empty before performing a request */
    errbuf[0] = 0;

    std::string file_extension = Utils::GetFileExtension(companion_file).substr(1); // Remove the dot
    struct curl_slist *headers = nullptr;
    headers = curl_slist_append(headers, (simple_format("api_key: %", _workingRegCode)).c_str());
    headers = curl_slist_append(headers, simple_format("Content-Type: %", content_type[file_extension]).c_str());
    headers = curl_slist_append(headers, "Accept-Charset: utf-8, iso-8859-1");
    headers = curl_slist_append(headers, (simple_format("%: %", "Accept", "*/*")).c_str());
    headers = curl_slist_append(headers, simple_format("XF-Report-ID: %", parent_ocm_id).c_str());
    headers = curl_slist_append(headers, "XF-Product-Type: MDD");
    headers = curl_slist_append(headers, simple_format("XF-Deployment-ID: %", _deployment_id).c_str());
    headers = curl_slist_append(headers, simple_format("XF-Report-Type: %", file_extension).c_str());
    curl.setopt<curl_slist *>(CURLOPT_HTTPHEADER, headers);

    using namespace std::chrono;
    auto start = high_resolution_clock::now();

    auto [curl_code, http_code] = curl.request();

    auto end = high_resolution_clock::now();
    auto duration = duration_cast<milliseconds>(end - start).count();
    driveLog(LogLevel::info, 0,
            simple_format("[UploadReportFile] Upload of % took % ms", companion_file, duration),
            {});

    std::string response = resBody.str();

    curl_slist_free_all(headers);

    driveLog(LogLevel::info, 0,
            simple_format("[UploadReportFile] http code: %, curl code: %, response bytes: %, url: %",
                    http_code, curl_code, response.size(), url),
            {});

    size_t len = strlen(errbuf);
    if (len)
        driveLog(LogLevel::error, 0, simple_format("[UploadReportFile] CURL error % %", errbuf), nullptr);
    else
        driveLog(LogLevel::error, 0, simple_format("[UploadReportFile] CURL error %s", curl_easy_strerror(curl_code)), nullptr);

    if (!response.empty()) {
        driveLog(LogLevel::info, 0, "[UploadReportFile] response", response);
        std::string err;
        auto parsed = json11::Json::parse(response, err);
        if (!err.empty()) {
            driveLog(LogLevel::error, 0, "[UploadReportFile] JSON parse error", err);
        }
    }

    return http_code;
}
