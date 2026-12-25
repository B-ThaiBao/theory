#pragma once

#include "../DeviceLayout.h"
#include "../DiskCleanup.h"
#include "FileDetailVerdict.h"
#include "../DiskSpaceShortage.h"
#include "../DiskUsage.h"
#include "../Engine.h"
#include "../FSM/CancelledScan.h"
#include "../HardwareProfileChoice.h"
#include "../HardwareScanRecommendation.h"
#include "../HashList/HashListDatabase.h"
#include "../HashList/MdCoreSkipByHashAdapter.h"
#include "../IntegrityCheck.h"
#include "../MddLogTrim.h"
#include "../OCM/settings/ArchivePasswords.h"
#include "../OCM/settings/LocalConfiguration.h"
#include "../PendingAborts.h"
#include "../ReportFiles.h"
#include "../ScanDiskBudget.h"
#include "../ScanScratch.h"
#include "../UpdateService.h"
#include "../WorkFlow.h"
#include "../scan_activation/PendingEngineInstallation.h"
#include "../scan_activation/RunScanEngineActivation.h"
#include "../scan_activation/ScanActivationEventLog.h"
#include "../scan_activation/ScanActivationLease.h"
#include "../scan_activation/ScanEngineReadiness.h"
#include "../scan_activation/ScanEngineSelection.h"
#include "../scan_activation/ScanRefusal.h"
#include "../settings/DiffScanBaseline.h"
#include "../settings/DiffScanRetention.h"
#include "../settings/FiletypeAnalysis.h"
#include "../settings/configuration.h"
#include "../smartscan/SmartScanProfile.h"
#include "../telemetry/Telemetry.h"
#include "../update/infrastructure/CorePackageMapper.h"
#include "../update/ports/CancellationToken.h"
#include "ArchivePasswordAnswer.h"

extern Mdproxy *mdproxy;
extern std::mutex _mReportList;
Json::object GetScanInfo(string uuid);
extern json11::Json ShortenEngineStatus();
extern void GetSettings(MsgServer::Message message);
extern void CreateWorkFlowInternal(MsgServer::Message message);
std::string DriveDbPath();
void QuerySingleVuln(MsgServer::Message message) {
    auto cve = message.inPayload["cve"].string_value();
    auto vuln_record = ReportManager::Instance().CurrentReport()->GetVuln(cve);

    json11::Json::object vulnPayload = { { "cve", cve },
        { "result", vuln_record } };
    message.outPayload = vulnPayload;
    message.Send();
}

void QueryVuln(MsgServer::Message message) {
    auto cveIds = message.inPayload["cves"].array_items();
    auto uuid = message.inPayload["uuid"].string_value();
    json11::Json::object cves;

    for (const auto &cveId : cveIds) {
        if (ReportManager::Instance().CurrentReport()->DoesVulnExist(cveId.string_value())) {
            auto results = ReportManager::Instance().CurrentReport()->GetVuln(cveId.string_value()).object_items();
            for (const auto &cve : results) {
                cves.insert(cve);
            }
        } else {
            alwaysLogAsError(simple_format("% or % does not match!", cveId.string_value(), uuid), 1, {});
        }
    }

    json11::Json::object vulnPayload = { { "cves", cves } };
    message.outPayload = vulnPayload;
    message.Send();
}

void QueryDLP(MsgServer::Message message) {
    auto dlp_uuids = message.inPayload["dlp_uuids"].array_items();
    auto scan_uuid = message.inPayload["scan_uuid"].string_value();
    json11::Json::object final_dlps;

    for (const auto &dlp_id : dlp_uuids) {
        if (ReportManager::Instance().CurrentReport()->DoesDlpExist(dlp_id.string_value())) {
            auto results = ReportManager::Instance().CurrentReport()->GetDlpByUuid(dlp_id.string_value());
            for (const auto &dlp : results) {
                final_dlps.insert(dlp);
            }
        } else {
            alwaysLogAsError(simple_format("% or % does not match!", dlp_id.string_value(), scan_uuid), 1, {});
        }
    }

    json11::Json::object vulnPayload = { { "dlps", final_dlps } };
    message.outPayload = vulnPayload;
    message.Send();
}

void QueryFileDetail(MsgServer::Message message) {
    // FD-7754 (Unit 515 F-011): this handler dereferenced the selected report
    // unconditionally (SIGSEGV when none is selected) and stat'ed whatever
    // file_path the caller sent, report or not.
    const auto report = ReportManager::Instance().CurrentReport();
    if (!report) {
        alwaysLogAsError("[QueryFileDetail] no report is selected", 0, message.inPayload);
        message.outPayload = json11::Json::object{ { "success", false }, { "error", "No report is selected" } };
        message.Send();
        return;
    }
    // Only a path the report database knows is stat'ed: an empty lookup result means
    // the caller asked about a file this report never scanned.
    auto FileInfoWithModifiedTime = [](json11::Json::object file_info, const std::string &file_path) {
        if (file_info.empty()) {
            return json11::Json(file_info);
        }
        file_info["modified_time"] = Utils::modified_time(file_path);
        return json11::Json(file_info);
    };

    // FD-6070: Change from abbreviation to full group name for type category (vector of strings), it may not exist
    auto FileInfoWithClarifiedTypeCategory = [](json11::Json::object file_info) {
        // Mapping from abbreviation to full group name
        static const std::unordered_map<std::string, std::string> type_category_map = {
            { "A", "Archive File" },
            { "G", "Image File" },
            { "T", "Text File" },
            { "AP", "Application File" },
            { "I", "Disk Image File" },
            { "Z", "Email File" },
            { "D", "Office Document" },
            { "M", "Media File" },
            { "O", "Other" },
            { "D_ENC", "Encrypted Document" },
            { "OPENSSL_ENC", "OpenSSL Encrypted File" },
            { "E", "Executable File" },
            { "P", "Adobe File" }
        };

        if (file_info.count("type_category") > 0 && file_info["type_category"].is_array()) {
            json11::Json::array clarified_categories;
            for (const auto &cat : file_info["type_category"].array_items()) {
                auto cat_name = cat.string_value();
                clarified_categories.push_back(type_category_map.count(cat_name) ? type_category_map.at(cat_name) : cat_name);
            }
            file_info["type_category"] = json11::Json(std::move(clarified_categories));
        }
        return json11::Json(file_info);
    };

    if (message.inPayload["clean"].bool_value()) { /* file info */
        auto file_path = message.inPayload["file_path"].string_value();
        auto result = report->GetCleanFileInfo(file_path).object_items();
        message.outPayload["file_info"] = FileInfoWithModifiedTime(result["file_info"].object_items(), file_path);
        message.outPayload["file_info"] = FileInfoWithClarifiedTypeCategory(message.outPayload["file_info"].object_items());
        message.outPayload["processing_time"] = result["process_info"]["processing_time"].int_value();
        auto detected_engine_str = result["detected_engine"].string_value();
        if (detected_engine_str.size() > 2) {
            int detected_engine_number = std::stoi(detected_engine_str.substr(0, 1));
            int detected_engine_total = std::stoi(detected_engine_str.substr(detected_engine_str.size() - 1, 1));
            message.outPayload["detected_engine_number"] = detected_engine_number;
            message.outPayload["detected_engine_total"] = detected_engine_total;
        }

        message.Send();
        return;
    }
    if (message.inPayload["boot_sector"].bool_value()) { /* file info */
        auto file_path = message.inPayload["file_path"].string_value();
        auto result = report->GetBootSectorInfo(file_path).object_items();
        message.outPayload["file_info"] = result["file_info"].object_items();
        message.outPayload["file_info"] = FileInfoWithClarifiedTypeCategory(message.outPayload["file_info"].object_items());
        message.outPayload["processing_time"] = result["process_info"]["processing_time"].int_value();
        auto detected_engine_str = result["detected_engine"].string_value();
        if (detected_engine_str.size() > 2) {
            int detected_engine_number = std::stoi(detected_engine_str.substr(0, 1));
            int detected_engine_total = std::stoi(detected_engine_str.substr(detected_engine_str.size() - 1, 1));
            message.outPayload["detected_engine_number"] = detected_engine_number;
            message.outPayload["detected_engine_total"] = detected_engine_total;
        }

        message.Send();
        return;
    }
    json11::Json::object cves;
    json11::Json::object final_dlps;
    { /* vuln */
        auto cveIds = message.inPayload["cves"].array_items();
        auto uuid = message.inPayload["uuid"].string_value();
        for (auto cveId : cveIds) {
            if (report->DoesVulnExist(cveId.string_value())) {
                auto results = report->GetVuln(cveId.string_value()).object_items();
                for (auto cve : results) {
                    cves.insert(cve);
                }
            } else {
                alwaysLogAsError(simple_format("% or % does not match!", cveId.string_value(), uuid), 1, {});
            }
        }
    }

    { /* dlp */
        auto dlp_uuids = message.inPayload["dlp_uuids"].array_items();
        auto scan_uuid = message.inPayload["uuid"].string_value(); //message.inPayload["scan_uuid"].string_value();
        for (auto dlp_id : dlp_uuids) {
            if (report->DoesDlpExist(dlp_id.string_value())) {
                auto results = report->GetDlpByUuid(dlp_id.string_value());
                for (auto dlp : results) {
                    final_dlps.insert(dlp);
                }
            } else {
                alwaysLogAsError(simple_format("% or % does not match!", dlp_id.string_value(), scan_uuid), 1, {});
            }
        }
    }

    json11::Json::object payload;
    payload["cves"] = cves;
    payload["dlps"] = final_dlps;
    std::string boot_loader_finding;
    { /* file info */
        auto file_path = message.inPayload["file_path"].string_value();
        auto uuid = report->GetUUID();
        auto result = report->GetFileInfo(uuid, file_path).object_items();
        boot_loader_finding = BootLoaderFindingOf(json11::Json(result));
        payload["file_info"] = FileInfoWithModifiedTime(result["file_info"].object_items(), file_path);
        payload["file_info"] = FileInfoWithClarifiedTypeCategory(payload["file_info"].object_items());
        payload["scan_all_result_a"] = result["scan_results"]["scan_all_result_a"].string_value();
        payload["processing_time"] = result["process_info"]["processing_time"].int_value();
        int detected_engine_number = 0;
        int detected_engine_total = 0;
        if (Utils::parse_detected_engine(result["detected_engine"].string_value(), detected_engine_number, detected_engine_total)) {
            payload["detected_engine_number"] = detected_engine_number;
            payload["detected_engine_total"] = detected_engine_total;
        } else {
            // FD-7608: the archive marker carries no count -- nothing flagged the archive itself.
            // Keep the number at 0 so the check below still names the threat's real location.
            payload["detected_engine_number"] = 0;
        }
    }
    if (const auto verdict = FileDetailVerdict(payload["scan_all_result_a"].string_value(), payload["detected_engine_number"].int_value(), boot_loader_finding); !verdict.empty()) {
        payload["current_av_result_a"] = verdict;
    }
    message.outPayload = payload;
    message.Send();
}

FILE *OpenReportFileForRead(string file) {
    FILE *fp;
    FILE *fpStdin;
    FILE *fpStderr;
    auto gunzip = Utils::Spawn("", "gunzip", { "--stdout", file.c_str() }, fpStdin, fp, fpStderr);

    logTraceOrError("OpenReportFileForRead", fp == nullptr, file);
    if (fp != nullptr) {
        fclose(fpStdin);
        fclose(fpStderr);
    }

    return fp;
}

void GenerateReportsUi(MsgServer::Message message) {
    message.outPayload = Json::object{ {} };
    message.Send();
}

bool RemoveHashDb(const ScanExclusion &exclusion) {
    const auto removal = ScanScratch::DiscardHashCache(exclusion, "hash_cache");
    if (!removal.Succeeded()) {
        alwaysLogAsError("[ResetHashDb_caller] could not empty hash_cache", 0, json11::Json(removal.failures));
    }
    return removal.Succeeded();
}

/* FD-7784: the retention window the operator actually set.
 *
 * Read from the payload being saved rather than from MdSettingsProxy: SetSettings fires
 * ResetHashDb on a detached thread *before* it commits the new settings, so the proxy is still
 * holding the previous value when we get here. A partial save -- the forensic collection form
 * sends `forensic_collection` and nothing else -- carries no `scan.days`, and there the stored
 * value is both correct and the only thing available, so that is the fallback. */
int DiffScanRetentionDays(const json11::Json::object &payload) {
    const auto scan_it = payload.find("scan");
    if (scan_it != payload.end() && scan_it->second.is_object()) {
        const auto &scan = scan_it->second.object_items();
        const auto days_it = scan.find("days");
        if (days_it != scan.end() && days_it->second.is_number()) {
            return mdd::diff_scan::ClampRetentionDays(days_it->second.int_value());
        }
    }
    return mdd::diff_scan::ClampRetentionDays(
            MdSettingsProxy::Instance().Settings()["scan"]["days"].int_value());
}

/* Applies the Baseline Hash Valid Period to one workflow's published baseline,
 * hash_cache/<workflowId>.db3. The caller checks the file exists: HashDatabase's ctor creates it. */
void PruneHashDb(const std::string &workflow_id, int days) {
    /* The same 64 GB line Utils::get_device_type() draws, asked of the same helper. This used to
     * recompute it here against `64LL * 1024 * 1024` -- megabytes compared to a megabyte count
     * meaning 64 TB -- so the "spacious" test was false on every device ever shipped and the
     * 30-day branch was unreachable. That is why raising the form's max alone would have changed
     * nothing on any unit in the field. */
    const bool lcd_device = (Utils::get_device_type() == "lcd");
    constexpr int kKeepMostRecentScans = 3;

    HashDatabase db(workflow_id);
    db.RemoveEntriesOlderThanDays(days);
    if (!lcd_device) {
        /* A USB unit keeps the scan-count ceiling on top of the day window. The window is
         * what the operator asked for; this is the disk not letting them have it. */
        db.KeepMostRecentScans(kKeepMostRecentScans);
    }
}

void RetentionHashDb(int days) {
    std::error_code ec;
    const fs::path hash_cache_dir{ "hash_cache/" };
    if (!fs::exists(hash_cache_dir, ec)) {
        return;
    }
    for (const auto &entry : fs::directory_iterator(hash_cache_dir, ec)) {
        if (!entry.is_regular_file()) {
            continue;
        }
        if (entry.path().extension() != ".db3") {
            continue;
        }
        const auto workflow_id = entry.path().stem().string();
        try {
            PruneHashDb(workflow_id, days);
        } catch (const std::exception &e) {
            alwaysLogAsError("[RetentionHashDb] failed to prune entries", 0,
                    entry.path().string() + ": " + e.what());
        }
    }
    if (ec) {
        alwaysLogAsError("[RetentionHashDb] iterate hash_cache not successful", 0, ec.message());
    }
}

/* FD-7679: the operator's Skip by Hash list goes away with the setting that produces it.
 *
 * Same bargain the diff-scan baseline above strikes: a store that exists only to serve a feature is
 * not kept once the feature is off. These rows are a standing instruction to not scan a file, so
 * leaving them on disk through a Reset to Defaults would mean a device the operator believes is
 * back to factory state still silently skipping whatever was on the list -- and Reset to Defaults is
 * exactly what someone reaches for when they no longer trust the configuration.
 *
 * Gated on the key being PRESENT, not merely falsy. SetSettings takes partial saves -- the forensic
 * collection form sends `forensic_collection` and nothing else -- and `["scan"]["operator_skip_files"]`
 * reads false on a payload that never mentioned scanning at all. For the hash cache above that
 * misreading costs a rebuild; here it would destroy a list specified to hold millions of rows that
 * nobody asked to touch. RevertSettings sends the full default settings, so its `false` is real and
 * still lands here. */
static bool AsksToDropSkipByHashList(const json11::Json::object &payload) {
    const auto scan_it = payload.find("scan");
    if (scan_it == payload.end() || !scan_it->second.is_object()) {
        return false;
    }
    const auto &scan = scan_it->second.object_items();
    const auto flag_it = scan.find("operator_skip_files");
    if (flag_it == scan.end()) {
        return false;
    }
    return !flag_it->second.bool_value();
}

/* FD-8368: a settings save passes the flag to the check above only when the save turns operator skip OFF.
 *
 * Every Preferences card saves by resending the whole settings object with one field changed, so
 * `scan.operator_skip_files` rides along in all of them -- and on a drive where the switch was never
 * turned on it is `false` in every one. Read as "turn it off", that let saving In-Place Quarantine or
 * Auto Actions delete a Skip by Hash list nobody touched. The list is consulted at scan time without
 * looking at this flag, so only the change from on to off asks for it to go.
 *
 * `was_on` is the stored value, read before the save is written. */
static MsgServer::Message KeepSkipByHashListUnlessTurnedOff(MsgServer::Message message, bool was_on) {
    if (was_on) {
        return message;
    }
    const auto scan_it = message.inPayload.find("scan");
    if (scan_it == message.inPayload.end() || !scan_it->second.is_object()) {
        return message;
    }
    auto scan = scan_it->second.object_items();
    scan.erase("operator_skip_files");
    message.inPayload["scan"] = json11::Json(scan);
    return message;
}

void RemoveSkipByHashDb() {
    if (!HashListDatabase::Instance().Reset()) {
        alwaysLogAsError("[ResetHashDb_caller] could not remove the skip-by-hash list", 0, {});
    }
}

/* The cleanup itself, on whatever thread the caller of the moment provides: drop the per-workflow
 * baselines (or prune them to the retention window when diff scan stays on), and drop the
 * skip-by-hash list when the settings being written ask the feature that owns it to go. Runs only
 * under the HashDatabaseCleanup activity -- see ResetHashDbInBackground. */
void RunHashDatabaseCleanup(const json11::Json &settings, const ScanExclusion &exclusion) {
    if (!settings["scan"]["diff_scan"].bool_value()) { /* remove hashdb */
        RemoveHashDb(exclusion);
    } else {
        RetentionHashDb(DiffScanRetentionDays(settings.object_items()));
    }
    if (AsksToDropSkipByHashList(settings.object_items())) {
        RemoveSkipByHashDb();
    }
}

/* FD-8683: the hash-database cleanup a settings save or revert fires in the background. It is
 * background hygiene, not part of the answer the operator's request already received: FD-7754
 * ruled out answering it under the request's own msg_type, and FD-8445's wiring broke exactly
 * that rule -- the RevertSettings handler applies any payload that does not say success:false as
 * the settings document, so the refusal reply was applied as the settings and the renderer died
 * reading coo.forbidden_list (QA's white window). The settings themselves were already reverted;
 * a cleanup that cannot run now warns the operator through NotificationCenter and answers nothing.
 * No reply exists to misread.
 *
 * QA's retest (v4.4.12.16227) then rejected the refusal itself, for engine updates: the cleanup
 * clears hash_cache/ and the skip-by-hash list -- databases no engine update reads or writes --
 * so deferring it behind the FSM's state was a gate protecting data the update never touches.
 * The cleanup is an activity beside the machine now (FD-8590's shape, the forensic collection's):
 * it begins under IDLE or UPDATE_ENGINE, an update may begin and end while it runs, and only what
 * leaves those states -- a scan, a transfer, a restore -- is refused until it ends. Reset to
 * Default during an engine update clears the lists as it does when idle, with no message. */
void ResetHashDbInBackground(json11::Json settings) {
    const bool held = HoldDriveForHashDatabaseCleanup(DriveFSM::Instance(),
            [&](const ScanExclusion &exclusion) { RunHashDatabaseCleanup(settings, exclusion); });
    if (!held) {
        alwaysLogAsError("[ResetHashDb] refused while the drive is busy; the scan history and skip-by-hash lists keep their contents until the next reset or save", 0, {});
        WarningNotification("Settings were reset, but the scan history and skip-by-hash lists could not be cleared while other work holds the drive. Reset to default again once it finishes.").Action();
        return;
    }
}

void ResetHashDb_caller(MsgServer::Message message) {
    alwaysLogAsInfo("[ResetHashDb_caller]", 0, {});
    const bool held = HoldDriveForHashDatabaseCleanup(DriveFSM::Instance(),
            [&](const ScanExclusion &exclusion) { RunHashDatabaseCleanup(message.inPayload, exclusion); });
    if (!held) {
        message.outPayload = json11::Json::object{ { "error", "Could not reset the hash databases while other work holds the drive" } };
        message.Send();
    }
}

void ResetHashDb(MsgServer::Message message) {
    static RequestController<MsgServer::Message> controller(ResetHashDb_caller);
    controller.Exec(message);
}

json11::Json::object CreateErrorMsg(std::string error_msg) {
    return json11::Json::object{
        { "errors", error_msg }
    };
}

void SendReportErrorMsg(MsgServer::Message message, std::string error_msg) {
    message.outPayload = CreateErrorMsg(error_msg);
    message.Send();
}

void ExitApp(MsgServer::Message message);

Json::object GetScanInfo(string uuid) {
    auto scanInfo = Database::Instance()->GetScanById(uuid);
    scanInfo["deployment_id"] = Utils::GetDeploymentId();

    // Network info
    auto networkStatus = NetworkManager::GetNetworkConnections();
    json11::Json::array ips;
    json11::Json::array macs;

    for (const auto &connection : networkStatus["connections"].array_items()) {
        bool is_wifi_direct = connection["name"].string_value().find("p2p") != std::string::npos;
        if (!is_wifi_direct) {
            ips.push_back(trim(connection["ip"].string_value()));
            auto conn = connection.object_items();
            NetworkManager::GetNetworkMac(conn);
            macs.push_back(trim(conn["mac"].string_value()));
        }
    }
    scanInfo.try_emplace("ips", ips);
    scanInfo.try_emplace("macs", macs);

    return scanInfo;
}

bool GenerateReports(MsgServer::Message message) {
    alwaysLogAsInfo("generating reports", 0, "start");
    if (CurrentScan()->GenRptFailed()) {
        alwaysLogAsInfo("Failed to generate reports", 0, {});
        return true;
    }

    auto settings = MdSettingsProxy::Instance().Settings();
    auto generatePdf = settings["reports"]["formats"]["pdf"].bool_value();
    auto generateTxt = settings["reports"]["formats"]["text"].bool_value();
    auto ignoreAllowed = !settings["reports"]["formats"]["clean_file_report"].bool_value();

    std::string uuid = CurrentScan()->Uuid();
    if (generateTxt || generatePdf) {
        // auto filename = Database::Instance()->GetReportPath() + uuid;
        auto filename = MdSettingsProxy::Instance().GetReportPath() + CurrentScan()->ReportName();
        auto jsonFile = simple_format("%.json.gz", filename);
        auto fp = OpenReportFileForRead(jsonFile);
        if (fp == nullptr) {
            SendReportErrorMsg(message, "Could not import report ID: % " + uuid);
            return false; // should report info to user
        }

        auto txt_report = filename + ".txt";
        auto pdf_out = filename + ".pdf";
        alwaysLogAsTrace("generating report", 0, txt_report);

        TxtReport::WriteTextReport(uuid, fp, filename, GetScanInfo(uuid), ignoreAllowed);
        fclose(fp);

        auto start = high_resolution_clock::now();
        if (generatePdf) {
            alwaysLogAsTrace("generating report", 0, pdf_out);
            PdfReport::generatePDF(txt_report.c_str(), pdf_out.c_str());

            if (!ignoreAllowed) {
                txt_report = filename + "_clean_file.txt";
                pdf_out = filename + "_clean_file.pdf";
                alwaysLogAsTrace("generating report", 0, pdf_out);
                PdfReport::generatePDF(txt_report.c_str(), pdf_out.c_str());
            }
        }
        auto stop = high_resolution_clock::now();
        auto duration = duration_cast<seconds>(stop - start);
        alwaysLogAsInfo(simple_format("generatePdf duration: % s", std::to_string(duration.count())), 0, {});

        if (!generateTxt) {
            /* FD-8570: removed without a shell -- a renamed session's report name may hold
             * shell characters (IsValidReportName allows them). */
            string error;
            if (!ReportFiles::RemoveArtifact(txt_report, error)) {
                alwaysLogAsError("Error deleting txt reports", 0, txt_report);
            }
        }
    }

    if (CurrentScan()->Options()["shutdownAfter"].bool_value()) {
        message.outPayload = Json::object{ {} };
        message.Send();
        ExitApp(message);
    }

    return true;
}

//FD-3406 Get Media Mount Information ["mount"], ["devNode"], ["Size"], ["total_scanned_files"]
json11::Json GetScanMountInfo(const json11::Json &paths, const json11::Json &disks) {
    json11::Json::array ret_val{};

    for (const auto &mount_path : paths.array_items()) {
        auto iter = std::find_if(disks.array_items().cbegin(), disks.array_items().cend(), [&](auto &disk) -> bool {
            return mount_path.string_value().find(disk["mountpoint"].string_value()) == 0;
        });
        if (iter != disks.array_items().cend()) {
            double clean_file_total = 0;
            double not_clean_file_total = 0;
            auto size_of_scanned_files = Database::Instance()->GetSize(not_clean_file_total, FileSection::EVERYTHING, mount_path.string_value(), "") + Database::Instance()->GetSizeAndNumberOfCleanFiles(clean_file_total, mount_path.string_value(), "");
            json11::Json::object temp{
                { "mount", mount_path.string_value() },
                { "devNode", (*iter)["devNode"].string_value() },
                { "size", static_cast<double>(size_of_scanned_files) },
                { "total_scanned_files", static_cast<double>(clean_file_total + not_clean_file_total) }
            };
            ret_val.push_back(temp);
        }
    }
    return ret_val;
}

void UpdateExternalSkippedFiles() {
    /* FD-3670, 3689 | update db with error reading file report from mdproxy */
    std::error_code ec;
    if (!fs::exists("mdproxy_db", ec)) {
        alwaysLogAsInfo("mdproxy_db does not exists", 0, ec.message());
        return;
    }

    std::vector<fs::path> file_paths;
    std::ifstream in_stream;
    in_stream.open("mdproxy_db");
    std::string line;
    if (!in_stream.good()) {
        alwaysLogAsError("Cannot open mdproxy_db", 0, {});
        in_stream.close();
        return;
    }
    while (std::getline(in_stream, line)) {
        file_paths.push_back(line);
    }
    in_stream.close();
    //Database::Instance()->InsertErrorReadingFiles(CurrentScan()->Uuid(), file_paths);
    //////
    auto uuid = CurrentScan()->Uuid();
    alwaysLogAsTrace("Inserting error reading files", 0, {});
    auto start_time = Utils::format_utc_time_from_seconds(CurrentScan()->GetStartTime());
    for (const auto &file : file_paths) {
        std::error_code ec;
        double file_size = static_cast<double>(fs::file_size(file, ec));
        json11::Json::object json;
        auto display_name = fs::path(file).filename().string();
        auto result = json11::Json::object{
            { "scan_results", json11::Json::object{ { "scan_all_result_i", 5000 }, /* make sure, Utils::is_skipped(int scan_result) return true */
                                      { "scan_all_result_a", "Error reading files" }, { "start_time", start_time } } },
            { "file_info", json11::Json::object{ { "display_name", display_name }, { "file_size", file_size }, { "sha256", "N/A" } } },
        };
        json[file] = result;
        Database::Instance()->InsertFiles(uuid, json);
        CurrentScan()->UpdateSkippedFileToJon(file, result);
    }
    //////
    CurrentScan()->UpdateSkippedFile(static_cast<double>(file_paths.size()));
}

/* `lease` is the trigger's engine-mutation lease: the scan holds it until its last result is in, and the
 * scan's engine guard (FD-8541) changes engines under it. */
void QueryScan(MsgServer::Message message, const mdd::scan_activation::ScanActivationLease &lease) {
    alwaysLogAsInfo("starting query scan", 0, {});
    auto start_time = duration_cast<seconds>(system_clock::now().time_since_epoch()).count();
    CurrentScan()->SetStartTime(static_cast<int>(start_time));
    mdd::telemetry::Telemetry::Instance().ScanStarted(); // FD-7166

    CurrentScan()->QueryScan(message, mdproxy, lease);

    /* FD-2454: every result is in once the workers drain (Waiting() is idempotent -- the
     * DoneScan lambda calls it again), and the report is not written yet: the one window in
     * which quarantining can still change what the report says. Outside the FSM lock on
     * purpose, see RunInPlaceQuarantineAfterScan. */
    CurrentScan()->Waiting();
    RunInPlaceQuarantineAfterScan(message);

    DriveFSM::Instance().Request<void>("DoneScan", [start_time, message]() mutable {
        json11::Json::object device_info;
        GetDeviceInfo(device_info, CurrentScan()->FirmwareCoverage()); // FD-8807
        device_info["hostname"] = CurrentScan()->Hostname(); // FD-8513: the scanned machine, as in the report name
        device_info["host_os"] = CurrentScan()->HostOs();
        device_info["hardware_profile"] = CurrentScan()->HardwareProfile(); // FD-8994
        device_info["boot_integrity"] = CurrentScan()->BootIntegrity(); // FD-9142
        CurrentScan()->Waiting();
        auto stop_time = duration_cast<seconds>(system_clock::now().time_since_epoch()).count();
        auto disks = MediaManager::I().GetMediaStatusBrief().array_items();

        /* FD-3094 */
        UpdateEngineStat();
        UpdateEngineStatusWhileScanning(message);
        Database::Instance()->InsertScans(CurrentScan()->GetStartTime(), static_cast<int>(stop_time), CurrentScan()->ScanPath(), CurrentScan()->ScanCount(), device_info, CurrentScan()->Uuid(), false, "", CurrentScan()->GetEngineStatus(), Configuration::Instance()->ScanMode(), disks, GetScanMountInfo(CurrentScan()->ScanPath(), disks), CurrentScan()->DiffScanInfo());
        mdd::telemetry::Telemetry::Instance().ScanFinished(CurrentScan()->GetStartTime(), stop_time, "completed"); // FD-7166
        message.outPayload = json11::Json::object{};
        CurrentScan()->DoneScan();

        auto start = high_resolution_clock::now();
        if (message.type != "ScanError" && GenerateReports(message)) {
            message.outPayload["uuid"] = CurrentScan()->ReportName();
            message.type = "ScanFinished";
        }
        CurrentScan()->MarkReportsGenerated(); // FD-8014: from here a selective delete may take this report
        ReportManager::Instance().SetSelectReportPagingSent(false);
        auto stop = high_resolution_clock::now();
        auto duration = duration_cast<seconds>(stop - start);
        alwaysLogAsInfo(simple_format("GenerateReports duration: % s", std::to_string(duration.count())), 0, {});
        message.outPayload["scan_info"] = GetScanInfo(CurrentScan()->Uuid());
        message.Send();
        { /* FD-3890 | auto send report to Fusion */
            if (mdd::ocm::IsEnrolledWithCentralManagement()) {
                if (OcmSettings::CentralMgmtSettings()["auto_sync_report_after_scan"].bool_value()) {
                    message.inPayload["silent_sync"] = true;
                    message.inPayload["listReports"] = json11::Json::array{ CurrentScan()->ReportName() };
                    OcmHandler::CentralManagementSyncReports(message);
                }
            }
        }

        alwaysLogAsInfo("Finish query scan", 0, {});
    });
}

void ResetScan(const ScanExclusion &exclusion) {
#ifndef MDD_DEBUG
    CleanupMDCoreCache();
#endif
    // is_cancelled = false;
    alwaysLogAsInfo("clear database before scan", 0, {});
    if (const auto removal = ScanScratch::RemoveAbandoned(exclusion, fs::current_path()); !removal.Succeeded()) {
        alwaysLogAsError("[ResetScan] could not remove every abandoned scan folder", 0, json11::Json(removal.failures));
    }
    Database::Instance()->Clear();
    PostActionDatabase::Instance().Clear();
    std::error_code ec;
    Utils::RemoveFile("mdproxy_db", ec);
    /* FD-4786 */
    Utils::RemoveFile(mdd::DeviceLayout::Efi("scans.json"), ec);
    alwaysLogAsInfo("rm /efi/scans.json", 0, ec.message());
    Utils::sync_dir(mdd::DeviceLayout::Efi());

    Utils::RemoveFile(mdd::DeviceLayout::Data("scans.json"), ec);
    alwaysLogAsInfo("rm /data/scans.json", 0, ec.message());
    Utils::sync_dir(mdd::DeviceLayout::Data());

    alwaysLogAsInfo("rm /efi/scans.json & /data/scans.json done", 0, {});
    if (ReportManager::Instance().CurrentReport()) {
        ReportManager::Instance().CurrentReport()->Unmount();
    }
    alwaysLogAsInfo("ResetScan done", 0, {});
}

// hash_cache/workflow.db3 is per-scan scratch: DoneScan merges it into
// hash_cache/<workflowId>.db3 and then deletes it, and CancelScan deletes it.
// A copy still on disk when a scan starts can therefore only have been left by
// a run that died before reaching either cleanup -- a crash or a power loss
// mid-scan. Its contents are stale by definition, and if the process died
// while sqlite still had pages in its WAL the file is also truncated, which
// makes every later attempt to open it fail. Drop it before every scan.
void RemoveStalePerScanHashDb() {
    const std::string per_scan_db = "hash_cache/workflow.db3";
    std::error_code ec;
    if (!fs::exists(per_scan_db, ec) || ec) {
        return;
    }
    alwaysLogAsInfo("[PreTriggerScan] removing stale per-scan hash db left by a previous run", 0,
            per_scan_db);
    for (const auto *suffix : { "", "-wal", "-shm", "-journal" }) {
        fs::remove(per_scan_db + suffix, ec);
    }
}

// Attach the per-scan hash cache to the current scan.
//
// The cache only feeds hash reuse; it is an optimisation, never a source of
// truth, so failing to build one must degrade to "scan without hash reuse"
// rather than abort. Before this, the exception propagated out of the
// TriggerScan handler into MsgServer, which turned a bad cache file into
// "Internal error. Please generate support package!" and no scan at all.
void AttachPerScanHashDb() {
    // FD-7411: the HashDatabase ctor creates hash_cache/workflow.db3 (plus its
    // WAL/SHM siblings). Only build it when diff scan is on, otherwise the scan
    // leaves a hash db behind even though nothing is ever written to it. Both
    // callers set the scan's settings first, so IsDiffScanEnable() is valid here.
    if (!CurrentScan()->IsDiffScanEnable()) {
        CurrentScan()->SetHashDb(nullptr);
        return;
    }
    try {
        CurrentScan()->SetHashDb(std::make_shared<HashDatabase>("workflow"));
    } catch (const std::exception &e) {
        // GetHashDb() is null-checked at its only call site (ScanSession::
        // InsertDb), so a null cache simply skips the InsertHash step.
        alwaysLogAsError("[TriggerScan] per-scan hash cache unavailable, scanning without hash reuse",
                0, std::string(e.what()));
        CurrentScan()->SetHashDb(nullptr);
    }
}

/* FD-7941: enforce the Baseline Hash Valid Period on the baseline this scan is about to read.
 *
 * RetentionHashDb runs only from SetSettings, and neither lookup -- mdproxy's HashDbLookup nor
 * GetScanResultByHash -- filters on age. So an operator who never reopened Settings kept reusing
 * results however far past the period they were. Pruning here, before TriggerScan hands the job to
 * mdproxy, is what makes the period hold for every scan. The settings are committed by now, so the
 * proxy is the right source here, unlike inside SetSettings (see DiffScanRetentionDays). */
void PruneExpiredBaseline() {
    if (!CurrentScan()->IsDiffScanEnable()) {
        return;
    }
    const std::string lookup_id = CurrentScan()->HashLookupDbId();
    if (lookup_id.empty()) {
        return;
    }
    std::error_code ec;
    if (!fs::exists(fs::path("hash_cache") / (lookup_id + ".db3"), ec)) {
        return;
    }
    const int days = mdd::diff_scan::ClampRetentionDays(
            MdSettingsProxy::Instance().Settings()["scan"]["days"].int_value());
    try {
        PruneHashDb(lookup_id, days);
    } catch (const std::exception &e) {
        alwaysLogAsError("[PruneExpiredBaseline] failed to prune baseline", 0, lookup_id + ": " + e.what());
    }
}

/* FD-8619: the archive passwords MD Core is about to get for the scan being started (SetMdCoreConfigurations). */
std::string CurrentArchivePasswordsRevision() {
    return mdd::ocm::ArchivePasswordsBaselineRevisionAt(ARCHIVE_PASSWORDS());
}

/* FD-8619: whether `workflow`'s baseline may serve a scan under `revision`. One built under other passwords may hold a
 * file as protected that now opens, or the reverse: it starts anew, and `workflow` comes back as now stored. */
bool BaselineServesArchivePasswords(json11::Json &workflow, const std::string &revision) {
    if (mdd::diff_scan::BuiltUnderArchivePasswords(workflow, revision)) {
        return true;
    }
    const auto id = workflow["id"].string_value();
    if (revision == mdd::ocm::kArchivePasswordsUnknownRevision) {
        alwaysLogAsWarning("[TriggerScanWithWorkflow] the archive password list cannot be read; this scan reads and keeps "
                           "no baseline",
                0, id);
        return false;
    }
    const auto db = (fs::path("hash_cache") / (id + ".db3")).string();
    for (const auto *suffix : { "", "-wal", "-shm", "-journal" }) { // a journal left behind would roll back onto the new db
        std::error_code ec;
        fs::remove(db + suffix, ec);
        if (ec) {
            alwaysLogAsError("[TriggerScanWithWorkflow] cannot start anew a baseline built under other archive passwords; "
                             "this scan reads and keeps none",
                    0, db + suffix + ": " + ec.message());
            return false;
        }
    }
    // Synced even when nothing was removed now: an earlier attempt may have removed it and failed to sync.
    // No hash_cache at all (e.g. made with Diff Scan off): nothing for a power cut to bring back.
    std::error_code absent_ec;
    const bool has_cache = fs::exists("hash_cache", absent_ec) || absent_ec;
    if (has_cache && !Utils::sync_dir("hash_cache")) {
        // A power cut could bring the old database back next to a profile naming the new list.
        alwaysLogAsError("[TriggerScanWithWorkflow] the removed baseline is not on disk yet; this scan reads and keeps none",
                0, id);
        return false;
    }
    auto &store = ScannedWorkFlow::Instance();
    // Applied to the profiles as stored now, under the store's lock: a rename made meanwhile is kept, not overwritten.
    const bool written = store.ChangeProfiles([&id, &revision](const json11::Json &profile) -> std::optional<json11::Json::object> {
        if (profile["id"].string_value() == id) {
            return mdd::diff_scan::RestartedUnderArchivePasswords(profile.object_items(), revision);
        }
        if (mdd::diff_scan::SharesBaselineOf(profile, id)) {
            return mdd::diff_scan::Unshared(profile.object_items());
        }
        return std::nullopt;
    });
    if (!written) {
        // The old database is gone; the profiles keep the old revision, so the next scan tries again.
        alwaysLogAsError("[TriggerScanWithWorkflow] cannot record the restarted baseline in workflows.json; this scan "
                         "reads and keeps none",
                0, id);
        return false;
    }
    const auto stored = store.GetProfile(id);
    if (!stored) {
        return false; // deleted meanwhile: no database is fed for a workflow that is gone
    }
    workflow = *stored;
    alwaysLogAsInfo("[TriggerScanWithWorkflow] archive passwords changed since this workflow's baseline was built; it "
                    "starts anew",
            0, id);
    return true;
}

void PreTriggerScan(const ScanExclusion &exclusion) {
    ResetScan(exclusion);
    RemoveStalePerScanHashDb();
    /* FD-5533: no longer pushes the Skip by Hash list to MD Core.
     *
     * FD-5532 moved the matching into mdproxy, which answers a listed file from its own snapshot
     * before the file is ever uploaded -- so Core's copy of the list had nothing left to do that
     * was not already done earlier and more cheaply. Syncing it also meant a REST round trip per
     * list type on every single scan trigger, reading Core's current contents back before it could
     * diff anything.
     *
     * Two things a reader of this function will want to know, because neither is visible here:
     *
     *  - mdproxy matches sha256 rows ONLY (SkipByHashLookup, and see its header for why). Any md5 or
     *    sha1 row in the list used to be covered by Core and now is not covered by anything.
     *  - Core keeps whatever was pushed to it by earlier builds. Nothing here removes it, so on a
     *    device that has run a previous version those hashes stay in Core's lists and keep being
     *    applied even after the operator deletes them here.
     *
     * Both are called out in FD-5533's commit message with the options for closing them. */
}

std::string PreCheckBaselineReport(const std::string &workflowUuid) {
    return Configuration::Instance()->GetBaseLineRptOfWorkflow(workflowUuid);
}

void GetPathInfo(const std::string &path) {
    string count{};
    Utils::SimpleSpawn(simple_format("find % -type f | wc -l", path), count);

    string size{};
    Utils::SimpleSpawn(simple_format("du -sh % | awk '{print $1}'", path), size);

    alwaysLogAsInfo(simple_format("path: %, total file: %, size: %", path, count, size), 0, {});
}

void LogScanPathsInfo(const json11::Json::array &paths) {
    return; /* FD-2305 */
    for (const auto &path : paths) {
        GetPathInfo(path.string_value());
    }
}

void check_rw(const json11::Json::array &scan_paths) {
    std::vector<std::string> paths;
    for (const auto &ele : scan_paths) {
        paths.push_back(ele.string_value());
    }
    auto mpoints = Utils::GetUniqueDiskScanPaths(paths);
    for (const auto &mpoint : mpoints) {
        std::string err;
        auto rw_mountable = MediaManager::I().ValidateMountAsWritable(mpoint, err);
        if (!rw_mountable) {
            { /* debug log */
                auto cmd = simple_format(R"END(fuser -m '%' | awk '{print $2}' | xargs -I {} ps -p {} -o pid,command)END", mpoint);
                std::string output;
                auto ret = Utils::SimpleSpawn(cmd, output);
                if (ret == 0) {
                    alwaysLogAsInfo(cmd, 0, output);
                } else {
                    alwaysLogAsError(simple_format("% failed: %", cmd, ret), 0, output);
                }
            }
            WarningNotification(simple_format("% is unable to be mounted Read/Write. Subsequently, any identified threat will not be removed.", mpoint)).Action();
            alwaysLogAsError(simple_format("Cannot mount rw path: %, error: %", mpoint, err), 0, {});
            {
                std::string jsonText;
                const std::string lsblkCMD = "lsblk -o MOUNTPOINT,UUID,PTUUID,LABEL,RO,TYPE -J";
                Utils::SimpleSpawn(lsblkCMD, jsonText);

                std::string parsedErr;
                auto parsed = json11::Json::parse(jsonText, parsedErr);
                if (parsedErr.size() > 0) {
                    alwaysLogAsError(simple_format("Failed to parse json, cmd %, output: %", lsblkCMD, jsonText), 0, {});
                }
                alwaysLogAsInfo(simple_format("cmd: %", lsblkCMD), 0, parsed);
            }
        }
    }
}

/* FD-8213: the name the UI shows for a volume (its "driveLabel": the filesystem label, else a
 * name like "Disk3"), or "" when no attached volume has this UUID. */
std::string VolumeLabelForUuid(const std::string &uuid) {
    auto volume = MediaManager::I().GetVolumeForUuid(uuid); // FD-8212: BitLocker is keyed by its filesystem UUID
    if (volume.IsEmpty()) {
        return {};
    }
    return volume.GetVolumeInfo()["driveLabel"].string_value();
}

/* FD-8213: saved with the scan settings (and so in every workflow made from them), because a
 * workflow's volumes are named by UUID and an unplugged volume can no longer be asked its label. */
json11::Json::object VolumeLabelsForUuids(const json11::Json::object &uuid_target_path) {
    json11::Json::object labels;
    for (const auto &e : uuid_target_path) {
        const auto label = VolumeLabelForUuid(e.first);
        if (!label.empty()) {
            labels[e.first] = label;
        }
    }
    return labels;
}

/* FD-8117: the saved paths of a workflow rebuilt against the volumes mounted now, plus why
 * each one that could not be rebuilt was dropped, so the error can tell the user what to fix
 * (unlock or connect a volume, or a file that is gone) instead of a bare "cannot be found". */
struct WorkflowScanPaths {
    json11::Json::array paths;
    std::vector<std::string> unavailable; // a volume not connected, locked, or a saved path that is not valid
    std::vector<std::string> gone_paths; // FD-8212: rebuilt paths that no longer exist, listed apart by the UI
};

std::vector<std::string> WorkflowPathsReasons(const std::vector<std::string> &unavailable, const std::vector<std::string> &gone_paths) {
    auto reasons = unavailable;
    for (const auto &path : gone_paths) {
        reasons.push_back(simple_format("% no longer exists", path));
    }
    return reasons;
}

WorkflowScanPaths RebuildWorkflowScanPaths(const json11::Json &workflow) {
    WorkflowScanPaths result;
    auto current_uuid_mpoint = ::GetAllUuidMountPoint();
    /* FD-8213: name a volume by its label rather than its UUID -- the label saved with the workflow,
       else (older workflows) the label of the volume if it is still attached, e.g. locked. */
    const auto saved_labels = workflow["uuid_volume_label"].object_items();
    const auto volume_name = [&saved_labels](const std::string &uuid) {
        const auto it = saved_labels.find(uuid);
        auto label = (it != saved_labels.end()) ? it->second.string_value() : std::string{};
        if (label.empty()) {
            label = VolumeLabelForUuid(uuid);
        }
        return label.empty() ? uuid : simple_format("\"%\"", label);
    };

    for (const auto &e : workflow["uuid_target_path"].object_items()) {
        auto &uuidWorkflow = e.first;
        auto paths = e.second.array_items();
        if (paths.empty()) {
            continue;
        }
        auto iter = std::find_if(current_uuid_mpoint.begin(), current_uuid_mpoint.end(), [&uuidWorkflow](auto &ele) {
            return uuidWorkflow == ele.first;
        });
        if (current_uuid_mpoint.end() == iter) {
            // not mounted now: unplugged, or an encrypted volume that is still locked
            result.unavailable.push_back(simple_format("volume % is not connected or still locked", volume_name(uuidWorkflow)));
            continue;
        }
        const auto &uuid = iter->first;
        const auto &mpoint = iter->second;
        /* FD-8117: the UUID map is never pruned, so a volume unplugged since boot still maps to its
           old /media/DiskN -- left behind as an empty directory that FileExists accepts. The re-run
           then "succeeded" while scanning no file at all (only the boot sectors). */
        if (!Utils::IsDirectoryMounted(Utils::RemoveTrailingSlash(mpoint))) {
            result.unavailable.push_back(simple_format("volume % is not connected or still locked", volume_name(uuidWorkflow)));
            continue;
        }
        /* FD-8213: a disk pulled while mounted stays in /proc/mounts -- ntfs-3g keeps the fuseblk
           mount of the vanished /dev/sdX1 -- so the check above passes and the mount point still
           "exists", but reading it fails with EIO: the re-run scanned 0 files and reported clean. */
        std::error_code read_ec;
        fs::directory_iterator probe(mpoint, read_ec);
        if (read_ec) {
            alwaysLogAsError(simple_format("[Workflow] mount point % is not readable: %", mpoint, read_ec.message()), 0, {});
            result.unavailable.push_back(simple_format("volume % is not connected or still locked", volume_name(uuidWorkflow)));
            continue;
        }
        // FD-1589: For FileVault, only TriggerScanWithWorkflow after decrypt
        if (MediaManager::I().GetVolume(uuid).GetDriveState() == Volume::driveState::failed) {
            result.unavailable.push_back(simple_format("volume % is locked", volume_name(uuid)));
            continue;
        }
        for (const auto &ele : paths) {
            // FD-7754: fs::path's operator/ replaces the mount for an absolute remainder, so the
            // stored remainder must be relative and dot-free, and the rebuilt path must stay
            // under this workflow's own mount (not merely somewhere under /media/).
            const auto remainder = Utils::NormalizeStoredScanRemainder(ele.string_value()); // FD-7754 R1: directory remainders end in "/"
            auto path = (fs::path(mpoint) / fs::path(remainder)).string();
            alwaysLogAsInfo("Workflow check paths", 0, path);
            const bool remainder_contained = remainder.empty() || remainder == "." || Utils::IsContainedRelativePath(remainder);
            const auto mount_prefix = Utils::AddTrailingSlash(fs::path(mpoint).lexically_normal().string());
            const bool under_mount = Utils::AddTrailingSlash(fs::path(path).lexically_normal().string()).compare(0, mount_prefix.size(), mount_prefix) == 0;
            if (!remainder_contained || !under_mount || !Utils::IsScanTargetUnderMediaRoot(path)) {
                alwaysLogAsError("[Workflow] rejected stored scan path outside its mount", 0, path);
                result.unavailable.push_back(simple_format("% is not a valid saved path", path));
            } else if (Utils::FileExists(path)) {
                result.paths.push_back(path);
            } else {
                result.gone_paths.push_back(path);
            }
        }
    }
    return result;
}

/* One line, at most three reasons: for a reader of "error" alone (the log, a UI without "missing"). */
std::string WorkflowPathsErrorMessage(const std::vector<std::string> &missing) {
    constexpr size_t kMaxListed = 3;
    std::string msg = "The paths saved in the selected workflow cannot be found";
    if (!missing.empty()) {
        msg += ": ";
        for (size_t i = 0; i < std::min(missing.size(), kMaxListed); ++i) {
            msg += (i > 0 ? "; " : "") + missing[i];
        }
        if (missing.size() > kMaxListed) {
            msg += simple_format("; and % more", missing.size() - kMaxListed);
        }
    }
    return msg + ". Please double check";
}

/* FD-8212: the refusal of a workflow whose saved paths cannot all be rebuilt. The UI's Workflow Error
 * lists "missing_paths" (files gone since the baseline) in full in a scrolling box, with "unavailable"
 * (volumes not connected or locked) beside it; with no file gone it shows "error" as one line (QA: a long
 * list was cut at three, centred in one line). */
void SetWorkflowPathsRefusal(json11::Json::object &payload, const std::vector<std::string> &unavailable,
        const std::vector<std::string> &gone_paths) {
    payload["success"] = false;
    payload["error"] = WorkflowPathsErrorMessage(WorkflowPathsReasons(unavailable, gone_paths));
    payload["missing_paths"] = json11::Json::array(gone_paths.begin(), gone_paths.end());
    payload["unavailable"] = json11::Json::array(unavailable.begin(), unavailable.end());
}

void LogWorkflowPathsMismatch(const json11::Json &workflow, const WorkflowScanPaths &rebuilt) {
    alwaysLogAsError("Workflow paths: " + workflow["target_path"].dump(), 0, {});
    alwaysLogAsError("Rebuild paths: " + Json(rebuilt.paths).dump(), 0, {});
    const auto reasons = WorkflowPathsReasons(rebuilt.unavailable, rebuilt.gone_paths);
    alwaysLogAsError("Workflow missing paths", 0, json11::Json::array(reasons.begin(), reasons.end()));
}

int TriggerScanWithWorkflow_caller(MsgServer::Message message, const ScanExclusion &exclusion,
        const std::optional<json11::Json::object> &tier_narrowed_options) {
    if (!RestrictionCheckPassed(message, "WFScan"))
        return 0;
    int isTriggerScanSuccess = 0;
    PreTriggerScan(exclusion);
    auto maybeWorkflow = ScannedWorkFlow::Instance().GetProfile(message.inPayload["workflow"]["id"].string_value());
    if (!maybeWorkflow.has_value() || Utils::GetDeviceId() != maybeWorkflow.value()["system_serial_number"].string_value()) {
        message.outPayload["success"] = false;
        message.outPayload["error"] = "Cannot find any suitable workflows for this device";
        message.Send(); // FD-8619: deleted from the same popup while the scan starts, it used to throw below
        return 0;
    }
    auto workflow = maybeWorkflow.value();
    // Create paths to scan
    const auto rebuilt = RebuildWorkflowScanPaths(workflow);
    const auto &scan_path = rebuilt.paths;

    LogScanPathsInfo(scan_path);

    // Check workflow conditions
    if (scan_path.size() != workflow["target_path"].array_items().size()) {
        SetWorkflowPathsRefusal(message.outPayload, rebuilt.unavailable, rebuilt.gone_paths);
        LogWorkflowPathsMismatch(workflow, rebuilt);
        isTriggerScanSuccess = 0;
    } else {
        const auto session = ScanSessionConfigurationFor({ workflow["settings"], workflow["options"] }, tier_narrowed_options);
        CurrentScan()->SetSettings(session.settings);
        // Normalizes the options against the settings and the tier (ProcessScanOptions): what the session runs.
        CurrentScan()->SetOptionAndScanPath(Utils::MDProxyPathFormat(scan_path), session.options);
        const auto archive_passwords_revision = CurrentArchivePasswordsRevision();
        CurrentScan()->SetArchivePasswordsRevision(archive_passwords_revision);
        // With Diff Scan off nothing reads or feeds the baseline, so it is left as it is.
        const bool diff_scan = CurrentScan()->IsDiffScanEnable();
        /* FD-8994: the baseline replays verdicts as if the workflow's saved options produced them (WorkflowBaselineServesCoverage).
         * A scan whose session runs anything else -- narrowed to another tier, or an Automatic run of a workflow made from a
         * narrowed Full Scan, which restores COO/DLP/vulnerability -- reads and feeds none; its archive passwords are still the
         * list MD Core holds. */
        const bool serves_coverage = WorkflowBaselineServesCoverage(workflow["options"], CurrentScan()->Options());
        if (diff_scan && !serves_coverage) {
            alwaysLogAsInfo("[TriggerScanWithWorkflow] this scan runs other options or engines than the workflow saved; it "
                            "reads and keeps no Diff Scan baseline",
                    0, workflow["id"].string_value());
        }
        bool reads_baseline = !diff_scan;
        if (diff_scan && serves_coverage) {
            reads_baseline = BaselineServesArchivePasswords(workflow, archive_passwords_revision);
            if (!reads_baseline) {
                // Detaches the per-scan writer too (KeepBaselineOnlyUnderHeldPasswords) and names no list in the report.
                CurrentScan()->SetArchivePasswordsRevision(mdd::ocm::kArchivePasswordsUnknownRevision);
            }
        }
        auto baseReport = PreCheckBaselineReport(message.inPayload["workflow"]["id"].string_value());
        if (baseReport.size() > 0) {
            auto task_id = Utils::now_string();
            auto rpt_instance_ptr = ReportManager::Instance().RptInstance(baseReport, task_id);
            // notify user if report has no file data folder
            if (ReportManager::Instance().MountFilesReport(baseReport) && ReportManager::Instance().GetFilesMountPointPath(ReportModel::MountPoint(baseReport)).empty()) {
                alwaysLogAsInfo(simple_format("The selected report % has no file db folder", baseReport), 0, {});
                WarningNotification("The selected report has no saved clean files! Please select other baseline!").Action();
            }
            alwaysLogAsInfo("Trigger scan with workflow with integrity check, base report: " + baseReport, 0, {});
            CurrentScan()->SetBaseReport(baseReport);
            // save baseline report uuid to database
            const auto baselineUuid = ReportManager::ScanUuidOfReport(baseReport);
            // FD-8933: no instance when the baseline was renamed, deleted or could not be mounted.
            if (rpt_instance_ptr) {
                rpt_instance_ptr->RemoveTask(task_id);
            }
            auto editWorkflow = workflow.object_items();
            editWorkflow["baseline_report"] = baselineUuid;
            workflow = editWorkflow;
        }

        alwaysLogAsInfo("[TriggerScanWithWorkflow] scan path: " + Json(CurrentScan()->ScanPath()).dump(), 0, {});
        alwaysLogAsInfo("Trigger scan with workflow, options: ", 0, CurrentScan()->Options());
        json11::Json::object settings;
        /* FD-8994: what this scan ran (a tier narrows it, ScanSessionConfigurationFor); the saved workflow stays as it is. A
         * workflow made from this report runs it again, with the baseline it produced. */
        settings["settings"] = CurrentScan()->Settings();
        settings["options"] = CurrentScan()->Options();
        settings["target_path"] = workflow["target_path"];
        // settings["engine_list"] = Engine::Instance()->GetAllEngines();
        settings["engine_list"] = workflow["engine_list"];
        settings["uuid_target_path"] = workflow["uuid_target_path"];
        settings["system_serial_number"] = workflow["system_serial_number"];
        Database::Instance()->InsertWorkflow(CurrentScan()->Uuid(), workflow);

        /* write scan_mode + engine_list, used for enable/resume in smart scan */
        auto scan_mode = static_cast<int>(ScanMode::CUSTOM_SCAN);
        if (workflow["options"]["customScan"].is_number())
            scan_mode = workflow["options"]["customScan"].int_value();
        else if (workflow["options"]["customScan"].is_bool())
            scan_mode = workflow["options"]["customScan"].bool_value();
        Configuration::Instance()->SetScanMode(scan_mode);
        //CurrentScan()->ToggleSeletiveEngine();
        CurrentScan()->SetEngineStatus(ShortenEngineStatus());
        CurrentScan()->SetTotalAvEngine();
        CurrentScan()->SetWorkflow(workflow);
        if (reads_baseline) {
            CurrentScan()->SetWorkflowId(workflow["id"].string_value());
            CurrentScan()->SetWorkflowLookupId(workflow["wf_lookup_id"].string_value());
        }
        AttachPerScanHashDb();
        PruneExpiredBaseline();

        message.outPayload = CurrentScan()->TriggerScan();
        // What MD Core held, now the rule is written (KeepBaselineOnlyUnderHeldPasswords), as TriggerScanImpl records it.
        mdd::diff_scan::RecordArchivePasswordsRevision(
                settings, CurrentScan()->ArchivePasswordsRevision().value_or(archive_passwords_revision));
        Database::Instance()->InsertScanSettings(CurrentScan()->Uuid(), settings);
        message.outPayload["success"] = true;
        message.outPayload["engine_status"] = CurrentScan()->GetEngineStatus();
        message.outPayload["scan_mode"] = Configuration::Instance()->ScanMode();
        message.outPayload["hardware_profile"] = CurrentScan()->HardwareProfile(); // FD-8994: the UI shows it while the scan runs
        CurrentScan()->SetJobId(message.outPayload["result"]["job_id"].string_value());
        CurrentScan()->Start();
        isTriggerScanSuccess = 1;
        std::thread(std::bind(&WaitingEngine, message, true)).detach();
    }
    message.Send();
    return isTriggerScanSuccess;
}

bool IsSmartScanOtpBlocked(const std::string &serial, const json11::Json::object &smart_scan_settings) {
    const bool admin_locked = DTKOTPDatabase::Instance(DriveDbPath()).AdminModeRequired(serial) && !OTPDatabase::Instance().AdminModeOn();
    return admin_locked && !IsSmartScanProfileLocked(smart_scan_settings);
}

/* FD-8667 -- ENGINES THAT ARE NOT READY ARE THE OPERATOR'S CALL, AS IN 4.4.11. FD-5461 turned this question
 * into a refusal ("No confirmation may waive a missing required engine"), so a drive whose update had failed --
 * QA's 0.9 GB drive -- could not scan at all. The 4.4.11 question is back: when a selected engine is not ready,
 * "Engine Update Warning" asks whether to scan anyway; Yes scans with the engines that are, No backs out. */
bool ShouldPopUpWarningCustomScan(const json11::Json &options) {
    auto useDlp = options["useDlp"].bool_value();
    auto useVulnerability = options["useVulnerability"].bool_value();
    auto isVulnActive = Engine::Instance()->IsEngineKindActive(mdd::update::EngineKind::Vulnerability);
    auto isDlpActive = Engine::Instance()->IsEngineKindActive(mdd::update::EngineKind::DataLossPrevention);

    const json11::Json engine_list = Configuration::Instance()->GetEngineList();
    const auto packages = Engine::Instance()->GetAllEngines();
    const bool selective_ready = mdd::scan_activation::ScanEnginesReadyFromSelection(engine_list.array_items(), packages);
    return !selective_ready || (useVulnerability && !isVulnActive) || (useDlp && !isDlpActive);
}

bool ShouldPopUpWarningSmartScan(bool bypass_popup) {
    /* FD-6289: same bypass as full scan once a hardware profile narrowed the scan (SetEngineBaseHw). */
    if (bypass_popup || Configuration::Instance()->GetEngineBaseHw()) {
        return false;
    }
    /* Check readiness against the ceiling-clamped engine list (SmartScanEngineList), not the raw stored
     * profile: engines disabled by a global Preference (archive/DLP/Vulnerability) will not run, so a
     * profile that still lists them must not raise a false "engines not ready" warning. */
    const auto engine_list = SmartScanEngineList().array_items();
    return !mdd::scan_activation::ScanEnginesReadyFromSelection(engine_list, UpdateEngineStat().array_items());
}

bool ShouldPopUpWarningFullScan(const json11::Json &settings, bool bypass_popup) {
    if (bypass_popup || Configuration::Instance()->GetEngineBaseHw()) {
        return false;
    }
    auto useDlp = settings["dlp"]["enable"].bool_value();
    auto useVulnerability = settings["vulnerability"]["enable"].bool_value();

    auto isVulnActive = Engine::Instance()->IsEngineKindActive(mdd::update::EngineKind::Vulnerability);
    auto isDlpActive = Engine::Instance()->IsEngineKindActive(mdd::update::EngineKind::DataLossPrevention);
    auto isallAvEngActive = Engine::Instance()->IsAllAvEngineActive();
    return !isallAvEngActive || (useVulnerability && !isVulnActive) || (useDlp && !isDlpActive);
}

bool ShouldPopUpWarning(MsgServer::Message message) {
    json11::Json options;
    json11::Json settings;
    if (!message.inPayload["workflow"]["id"].is_null()) {
        auto maybeWorkflow = ScannedWorkFlow::Instance().GetProfile(message.inPayload["workflow"]["id"].string_value());
        if (!maybeWorkflow.has_value()) {
            return false;
        }
        auto workflow = maybeWorkflow.value();
        options = workflow["options"].object_items();
        settings = workflow["settings"].object_items();
    } else {
        options = message.inPayload["options"].object_items();
        settings = MdSettingsProxy::Instance().Settings();
    }

    // process scan options based on scan mode: custom or workflow (full scan default)
    auto scan_mode = ScanMode::FULL_SCAN;
    if (options["customScan"].is_number())
        scan_mode = static_cast<ScanMode>(options["customScan"].int_value());
    else if (options["customScan"].is_bool())
        scan_mode = static_cast<ScanMode>(options["customScan"].bool_value());

    switch (scan_mode) {
        case ScanMode::CUSTOM_SCAN:
            return ShouldPopUpWarningCustomScan(options);
        case ScanMode::SMART_SCAN: {
            auto bypass_popup = message.inPayload["bypass_popup"].is_null() ? false : message.inPayload["bypass_popup"].bool_value();
            return ShouldPopUpWarningSmartScan(bypass_popup);
        }
        case ScanMode::FULL_SCAN: {
            auto bypass_popup = message.inPayload["bypass_popup"].is_null() ? false : message.inPayload["bypass_popup"].bool_value();
            return ShouldPopUpWarningFullScan(settings, bypass_popup);
        }

        default:
            return false;
    }
}

/* FD-7341: "Some engines are not ready" named no engine, so every support investigation began by
 * hand-diffing the engine list out of the logs. Name the selected engines MD Core gave up on. */
std::string PermanentlyFailedEngineNames(const json11::Json::array &packages) {
    std::vector<std::string> names;
    /* GetEngineList() returns a Json by value and array_items() hands back a reference into it; hold the
     * Json in a named local for the duration of the loop. */
    const json11::Json engine_list = Configuration::Instance()->GetEngineList();
    for (const auto &engine : engine_list.array_items()) {
        if (!engine["selective"].bool_value()) {
            continue;
        }
        const auto engine_id = engine["eng_id"].string_value();
        if (engine_id.empty() || EngineIsAbandonedInPackages(packages, engine_id)) {
            continue;
        }
        /* Only engines MD Core gave up on; one still loading is not broken. The engine row's name is
         * the one the UI shows (MD Core names the database row differently). */
        std::string engine_row_name;
        std::string any_row_name;
        bool permanently_failed = false;
        for (const auto &pkg : packages) {
            if (pkg["eng_id"].string_value() != engine_id) {
                continue;
            }
            if (mdd::update::infra::PackageIsPermanentlyFailed(pkg.object_items())) {
                permanently_failed = true;
            }
            const auto pkg_name = pkg["eng_name"].string_value();
            if (pkg_name.empty()) {
                continue;
            }
            if (pkg["type"].string_value() == "engine" && engine_row_name.empty()) {
                engine_row_name = pkg_name;
            }
            if (any_row_name.empty()) {
                any_row_name = pkg_name;
            }
        }
        if (!permanently_failed) {
            continue;
        }
        std::string name = engine_row_name;
        if (name.empty()) {
            name = any_row_name;
        }
        if (name.empty()) {
            name = engine["eng_name"].string_value();
        }
        if (name.empty()) {
            name = engine_id;
        }
        if (std::find(names.begin(), names.end(), name) == names.end()) {
            names.push_back(name);
        }
    }

    std::string joined;
    for (const auto &name : names) {
        joined += (joined.empty() ? "" : ", ") + name;
    }
    return joined;
}

/* FD-8919: a Boot or Offline update is running -- the Smart Touch packages on the drive are newer than what
 * MD Core runs until it ends. Also what Autorun waits for (mdd.cpp). */
bool LocalEngineUpdateInstalling() {
    const auto operation = UpdateService::Instance().Manager().CurrentOperation();
    return operation.has_value() && mdd::update::IsLocalSource(operation->source);
}

bool ValidateEngineStatusBeforeScan(MsgServer::Message message, bool useCOO) {
    const auto packages = UpdateEngineStat().array_items();
    if (!useCOO && packages.empty()) {
        mdd::scan_activation::WriteScanRefusal(message.outPayload, mdd::scan_activation::EnginesNotActiveRefusal());
        message.Send();
        return false;
    }

    // if not all engines are ready, or a local update is still installing, ask user if they want to proceed
    json11::Json::object resp{ { "continue", true } };
    /* FD-8919: a question is only worth asking of somebody who is there to answer it. ShouldPopUpWarning
     * applies bypass_popup and the chosen hardware profile itself; the local-update question is asked
     * beside it rather than inside it, so it needs the same guard. Autorun marks its own requests
     * bypass_popup and the LCD marks its scans unattended -- WaitingResponse::Waiting() would block such a
     * scan forever. Autorun has its own answer to this race: it waits the local update out before it asks
     * for a scan at all (mdd.cpp). */
    const bool local_update_installing = LocalEngineUpdateInstalling();
    const bool without_operator = IsScanStartedWithoutOperator(message.inPayload);
    const bool engines_not_ready = ShouldPopUpWarning(message);
    const auto failed = engines_not_ready ? PermanentlyFailedEngineNames(packages) : std::string();
    /* FD-8919: every admission is logged, not only the ones a question follows. A decision that leaves
     * a trace only when it says "ask" cannot be told apart from one that never ran -- and a scan that
     * started silently during a local engine update is exactly the case a support package has to
     * explain. The inputs are logged with the outcome, so the answer is readable without the code. */
    alwaysLogAsInfo(simple_format("[ValidateEngineStatusBeforeScan] local update installing: %, started without an operator: %, "
                                  "engines not ready: %, engines permanently failed: %",
                            local_update_installing ? "yes" : "no", without_operator ? "yes" : "no",
                            engines_not_ready ? "yes" : "no", failed.empty() ? std::string("<none identified>") : failed),
            0, {});
    if (const auto question = mdd::scan_activation::EngineUpdateWarningQuestion(
                local_update_installing, without_operator, engines_not_ready, failed)) {
        WaitingResponse::Instance().SetConnection(message.connection);
        resp = WaitingResponse::Instance().Waiting("SomeEnginesUpdateFailed", json11::Json::object{ { "msg", *question } });
    }
    auto shouldScan = resp["continue"].bool_value();
    if (!shouldScan) {
        message.outPayload["success"] = false;
        message.outPayload["error"] = "";
        message.outPayload["bypass"] = true;
        message.Send();
        return false;
    }
    return true;
}

/* FD-7444: identical Preferences are not enough to call two scans "the same". The per-scan
 * options carry the technology selection (DLP / Vulnerability / COO / multiscan / archive
 * handling), so a stored workflow may only be reused when its options match the current scan's
 * too -- `options` is the resolved CurrentScan()->Options(), i.e. exactly what
 * InsertScanSettings persists into the workflow profile. FD-8619: and only a baseline built under the same archive
 * passwords, `archive_passwords_revision` (CurrentArchivePasswordsRevision). FD-8994: `settings` is what the scan's session
 * ran, CurrentScan()->Settings(), which InsertScanSettings persists too: a scan narrowed to a hardware tier runs archive
 * handling as the tier says, not as the Preferences say. A scan narrowed to a tier also needs the same selected engines
 * (WorkflowMatchesNarrowedEngines), which the options comparison ignores with engine_list. */
bool IsSameSettings(json11::Json::object &workflow_info, const json11::Json &settings, const json11::Json &options,
        const std::string &archive_passwords_revision) {
    alwaysLogAsInfo("[IsSameSettings] Check if there is same settings workflow, settings: ", 0, settings);
    json11::Json::array workflows = ScannedWorkFlow::Instance().GetAllProfiles().array_items();

    // Strip fields that should be ignored when comparing settings.
    auto StripIgnoredFields = [](json11::Json::object obj) {
        auto strip = [&obj](const std::string &section, const std::string &field) {
            auto it = obj.find(section);
            if (it == obj.end() || !it->second.is_object())
                return;
            auto inner = it->second.object_items();
            if (inner.erase(field) > 0) {
                obj[section] = inner;
            }
        };
        strip("scan", "limit_max_file_size");
        strip("scan", "device_type");
        strip("scan", "days");
        strip("scan", "diff_scan");
        /* FD-8994: which profiles the page offers, not what the scan ran: a narrowed scan's tier is in its
         * options (hardware_recommendation_tier), its engines and its session's settings, all compared here. */
        strip("scan", "lighter_hardware_profiles");
        strip("archive_handling", "limit_max_file_size");
        strip("smart_scan", "buttonLabel");
        strip("smart_scan", "description");
        strip("smart_scan", "paths");
        strip("smart_scan", "profileLocked");
        strip("smart_scan", "useAllSystemDisk");
        strip("smart_scan", "useBootSector");
        strip("smart_scan", "useCOO");
        strip("smart_scan", "useFirmware");

        // Drop whole sections that should never participate in the
        // "same settings" comparison (device-state / per-install values).
        obj.erase("storage");
        obj.erase("general");
        obj.erase("central_mgmt");
        obj.erase("forensic_collection");
        // FD-2454: a post-scan action, like shutdownAfter -- it changes nothing about what is
        // scanned or how, so toggling it must not make every earlier workflow look different.
        obj.erase("quarantine");

        /* Two OTP markers are written straight into the settings blob as *top-level* keys whose
         * names are computed at runtime, so the static strip() calls above can never reach them:
         *
         *   - the admin-mode enrollment marker (DTKOTPDatabase::AdminModeRequired,
         *     otp/dtkotpdb.cpp), keyed by the deployment id -- every deployment id carries the
         *     OcmSettings::kDeploymentIdKeyPrefix ("MSCL") prefix;
         *   - the in-session-scan marker, keyed by OcmSettings::OtpMarkerKey(), i.e.
         *     UPPERCASE(md5(kOtpMarkerSecret + md5(driveSerial))).
         *
         * Both are device state, not scan settings, and both flip value as the drive's OTP state
         * changes -- so leaving them in the comparison makes every workflow profile stored before
         * that flip mismatch forever: IsSameSettings returns DIFFERENT on every scan, the scan
         * runs with an empty workflow_id, and diff scan / hash reuse never kicks in. Reuse
         * OcmSettings::StripDeploymentMarkers so the prefix match also covers profiles written
         * under a *previous* deployment id. */
        OcmSettings::StripDeploymentMarkers(obj);
        return obj;
    };

    /* Options that must not take part in the comparison:
     *   customScan          -- the scan mode itself; the settings identity is what the scan does,
     *                          not which button started it.
     *   engine_list         -- engine rows carry volatile per-engine state (db_ver, download_time,
     *                          active, outdated, ...) that changes on every engine update.
     *   shutdownAfter       -- a post-scan action, not a scan setting.
     *   useBootSector / useDeviceIntegrity / useFirmware -- target selection, not scan settings. */
    auto StripIgnoredOptions = [](json11::Json::object obj) {
        for (const auto &field : { "customScan", "engine_list", "shutdownAfter", "useBootSector",
                     "useDeviceIntegrity", "useFirmware" }) {
            obj.erase(field);
        }
        return obj;
    };

    auto settings_cmp = StripIgnoredFields(settings.object_items());
    auto options_cmp = StripIgnoredOptions(options.object_items());
    alwaysLogAsInfo("[IsSameSettings] Check if there is same settings workflow, options after StripIgnoredOptions: ", 0, options_cmp);
    for (const auto &workflow : workflows) {
        alwaysLogAsInfo("[IsSameSettings] Check if there is same settings workflow, settings of workflow before StripIgnoredFields: ", 0, workflow["settings"].object_items());
        if (StripIgnoredFields(workflow["settings"].object_items()) != settings_cmp) {
            continue;
        }
        auto workflow_options_cmp = StripIgnoredOptions(workflow["options"].object_items());
        if (workflow_options_cmp != options_cmp) {
            alwaysLogAsInfo("[IsSameSettings] same settings but DIFFERENT options, workflow: ", 0, workflow["id"].string_value());
            alwaysLogAsInfo("[IsSameSettings] options of workflow after StripIgnoredOptions: ", 0, workflow_options_cmp);
            continue;
        }
        // FD-8994: a tier-narrowed scan ran only the engines the tier kept of its selection.
        if (!WorkflowMatchesNarrowedEngines(workflow["options"], options)) {
            alwaysLogAsInfo("[IsSameSettings] same settings and options but other engines under a hardware tier, workflow: ", 0,
                    workflow["id"].string_value());
            continue;
        }
        if (!mdd::diff_scan::BuiltUnderArchivePasswords(workflow, archive_passwords_revision)) {
            alwaysLogAsInfo("[IsSameSettings] same settings and options but other archive passwords, workflow: ", 0,
                    workflow["id"].string_value());
            continue;
        }
        alwaysLogAsInfo("[IsSameSettings] Check if there is same settings workflow, workflow [SAME]: ", 0, workflow["id"].string_value());
        workflow_info["workflow_id"] = workflow["id"].string_value();
        return true;
    }
    alwaysLogAsInfo("[IsSameSettings] Check if there is same settings workflow, workflow [DIFFERENT]: ", 0, {});

    return false;
}

json11::Json::object CreateUniqueScanPaths(json11::Json::array scanPaths);
int TriggerScanImpl(MsgServer::Message message, const ScanExclusion &exclusion, const std::optional<json11::Json::object> &tier_narrowed_options) {
    // FD-7754 (Unit 515 F-014/F-018): the peer chooses these paths and the full-scan
    // mode has no admin gate, so only mounted removable media may be scanned. The UI
    // and the autorun path forward every media entry's mount point, and a volume that
    // is not mounted yet (still encrypted) carries an empty one: skip those, they never
    // had anything to scan, and reject only a real path outside the media root.
    json11::Json::array paths;
    for (const auto &path : message.inPayload["target_path"].array_items()) {
        const auto &target = path.string_value();
        if (target.empty()) {
            alwaysLogAsInfo("[TriggerScan] skipping a media entry without a mount point", 0, {});
            continue;
        }
        if (!Utils::IsScanTargetUnderMediaRoot(target)) {
#ifdef MDD_DEBUG
            alwaysLogAsError("[TriggerScan] scan target outside the media root (allowed in debug builds only)", 0, path);
#else
            alwaysLogAsError("[TriggerScan] rejected scan target outside the media root", 0, path);
            message.outPayload = json11::Json::object{};
            mdd::scan_activation::WriteScanRefusal(message.outPayload, mdd::scan_activation::TargetsNotMountedRefusal());
            message.Send();
            return 0;
#endif
        }
        paths.push_back(path);
    }
    PreTriggerScan(exclusion);

    alwaysLogAsInfo("[TriggerScan] scan path: " + Json(paths).dump(), 0, {});

    LogScanPathsInfo(paths);

    const auto session = ScanSessionConfigurationFor({ MdSettingsProxy::Instance().Settings(), message.inPayload["options"] },
            tier_narrowed_options);
    CurrentScan()->SetSettings(session.settings);
    CurrentScan()->SetOptionAndScanPath(Utils::MDProxyPathFormat(paths), session.options);
    const auto archive_passwords_revision = CurrentArchivePasswordsRevision();
    CurrentScan()->SetArchivePasswordsRevision(archive_passwords_revision);
    json11::Json::object workflow_info;
    if (IsSameSettings(workflow_info, CurrentScan()->Settings(), CurrentScan()->Options(), archive_passwords_revision)) {
        CurrentScan()->SetWorkflowId(workflow_info["workflow_id"].string_value());
    }
    AttachPerScanHashDb();
    PruneExpiredBaseline();
    CurrentScan()->SetNewScan(true);

    //CurrentScan()->ToggleSeletiveEngine();
    // static std::once_flag hashdb_check_flag;
    // auto func1 = []() {
    //     while (true) {
    //         std::error_code ec;
    //         alwaysLogAsInfo("++++++++++++++++checking hashdb existence", 0, {});
    //         if (fs::exists("hashdb", ec)) {
    //             ReportManager::Instance().Umount();
    //             alwaysLogAsInfo("+++++++++++++++remove hashdb done", 0, {});
    //             return;
    //         }
    //         std::this_thread::sleep_for(std::chrono::seconds(1));
    //     }
    // };
    // std::call_once(hashdb_check_flag, func1);
    CurrentScan()->SetEngineStatus(ShortenEngineStatus());
    CurrentScan()->SetTotalAvEngine();
    message.outPayload = CurrentScan()->TriggerScan();
    message.outPayload["success"] = true;
    message.outPayload["engine_status"] = CurrentScan()->GetEngineStatus();
    message.outPayload["scan_mode"] = Configuration::Instance()->ScanMode();
    message.outPayload["hardware_profile"] = CurrentScan()->HardwareProfile(); // FD-8994: the UI shows it while the scan runs
    message.Send();

    CurrentScan()->SetJobId(message.outPayload["result"]["job_id"].string_value());

    json11::Json::object extended_settings{};
    extended_settings["settings"] = CurrentScan()->Settings(); // FD-8994: what the session ran, as IsSameSettings compares
    extended_settings["options"] = CurrentScan()->Options();
    extended_settings["target_path"] = CurrentScan()->ScanPath();
    extended_settings["engine_list"] = Engine::Instance()->GetActiveEnginesIdList();
    const auto uuid_target_path = CreateUniqueScanPaths(CurrentScan()->ScanPath());
    extended_settings["uuid_target_path"] = uuid_target_path;
    extended_settings["uuid_volume_label"] = VolumeLabelsForUuids(uuid_target_path); // FD-8213
    extended_settings["system_serial_number"] = Utils::GetDeviceId();
    // What MD Core held, now the rule is written (KeepBaselineOnlyUnderHeldPasswords).
    mdd::diff_scan::RecordArchivePasswordsRevision(
            extended_settings, CurrentScan()->ArchivePasswordsRevision().value_or(archive_passwords_revision));

    Database::Instance()->InsertScanSettings(CurrentScan()->Uuid(), extended_settings);

    alwaysLogAsInfo("Trigger scan, options: ", 0, CurrentScan()->Options());
    CurrentScan()->Start();
    std::thread(std::bind(&WaitingEngine, message, true)).detach();
    return 1;
}

/* FD-6356: a scan needs at least one mounted volume to walk. When every attached disk is unformatted
 * (or otherwise not mountable) a Full/Smart scan used to run BIOS-only and leave the user with a report
 * they never asked for, while Custom opened an empty tree. Every scan entry point now refuses up front
 * with this message (scan_activation/ScanRefusal.h); the LCD matches on the same text. */

/* True when at least one MediaManager::GetMediaStatus()["mediaStatus"] entry carries a mount point —
 * the same criterion the Full/Smart target list is built from. */
bool HasMountedScanTarget(const json11::Json::array &media_list) {
    for (const auto &media : media_list) {
        if (!media["mount"].string_value().empty()) {
            return true;
        }
    }
    return false;
}

/* FD-7925: an update that is still delivering engines leaves the drive IDLE, and MD Core lists
 * nothing for the engines it has not been handed yet -- so nothing after this would notice that the
 * scan is about to run with a fraction of the set. Answers the UI and returns true when the scan must
 * not start. */
bool RefuseScanWhileEnginesInstall(MsgServer::Message &message, const json11::Json::array &engine_states) {
    std::vector<std::string> planned_engine_ids;
    for (const auto &engine : UpdateService::Instance().Manager().PlannedEngines()) {
        planned_engine_ids.push_back(engine.Value());
    }
    if (message.type == "TriggerScan") {
        const auto scan_mode = static_cast<ScanMode>(message.inPayload["options"]["customScan"].int_value());
        const auto technologies = ResolveScanTechnologyFlags(scan_mode, message.inPayload["options"],
                MdSettingsProxy::Instance().Settings());
        planned_engine_ids = mdd::scan_activation::PlannedEnginesTheScanRuns(planned_engine_ids, technologies);
    }
    const auto installation = mdd::scan_activation::EvaluatePendingEngineInstallation(planned_engine_ids, engine_states);
    if (!installation.BlocksScan()) {
        return false;
    }
    json11::Json::array pending;
    for (const auto &id : installation.pending) {
        pending.push_back(id);
    }
    alwaysLogAsInfo(simple_format("FD-7925 scan refused: % of % planned engine(s) still installing",
                            installation.pending.size(), installation.planned),
            0, pending);
    mdd::scan_activation::WriteScanRefusal(message.outPayload, mdd::scan_activation::PendingEngineInstallationWarning(installation));
    if (message.inPayload["options"]["customScan"].int_value() == static_cast<int>(ScanMode::SMART_SCAN)) {
        message.outPayload["is_smartscan"] = true;
    }
    message.Send();
    return true;
}

/* FD-6260: how long a Cancel waits for the scan service to confirm the abort of the job before it goes on without it. */
constexpr std::chrono::milliseconds CancelAbortTimeout{ 10000 };

/* FD-6260: a Cancel that gave up waiting for the scan service leaves the abort of its job pending (PendingAborts). A new scan
 * would start on a service that has not answered that abort, and would hang behind it. FD-7094: so does a cancelled scan whose
 * own threads have not stopped (UnfinishedCancel), and it still owns the scan database. Fills `answer` and returns true when the
 * scan must not start; touches nothing else (no session, no flag, no connection). */
bool ScanRefusedWhileAbortPending(const json11::Json::object &request, json11::Json::object &answer) {
    const auto pending_jobs = PendingAborts::Instance().PendingJobs();
    const bool unfinished = DriveFSM::Instance().ActivityRunning(aUnfinishedCancel);
    if (pending_jobs.empty() && !unfinished) {
        return false;
    }
    json11::Json::array pending;
    for (const auto &job_id : pending_jobs) {
        pending.push_back(job_id);
    }
    alwaysLogAsInfo(simple_format("FD-6260 scan refused: the abort of % job(s) is not confirmed yet%", pending_jobs.size(),
                            unfinished ? ", and the cancelled scan has not stopped" : ""),
            0,
            pending);
    mdd::scan_activation::WriteScanRefusal(answer, mdd::scan_activation::AbortPendingRefusal());
    const auto options = request.find("options");
    if (options != request.end() && options->second["customScan"].int_value() == static_cast<int>(ScanMode::SMART_SCAN)) {
        answer["is_smartscan"] = true;
    }
    return true;
}

/* Answers the UI and returns true when the scan must not start. */
bool RefuseScanWhileAbortPending(MsgServer::Message &message) {
    if (!ScanRefusedWhileAbortPending(message.inPayload, message.outPayload)) {
        return false;
    }
    message.Send();
    return true;
}

constexpr size_t WaitForUpdateEngineSeconds = 120;
/* FD-7094: how long a scan start waits for the operation holding the drive (an engine update, a Clean-up, a
 * cancelled scan finalizing) before it is refused. */
constexpr size_t WaitForSettlingDriveSeconds = WaitForUpdateEngineSeconds;

/* Whether the operator took the start back (CancelReadyToScan) before it became a scan. A start has no session of its own yet
 * (FD-7094: the session is created with the scan), so CurrentScan() is the scan before this one: a cancelled one says nothing
 * about this start. */
bool ScanStartInterrupted() {
    return Configuration::Instance()->ReadyToScanInterrupted();
}

/* FD-8994: blocks until the operator has answered the hardware recommendation page of this scan in the UI -- CONTINUE with a profile,
 * or Proceed to Standard Mode -- or nullopt when the answer is neither (DecisionForOperatorAnswer) or the start is interrupted
 * (ScanStartInterrupted) before an answer comes. The question is re-sent under one msg_id until
 * answered, as for a UI that reconnects, so a lost question or reply does not park the start. The LCD is told to hold its keypad
 * while the question is on the screen. */
std::optional<ScanHardwareProfileDecision> AskOperatorForHardwareProfile(ScanHardwareTier detected, ScanHardwareTier lightest,
        const ScanSelection &selection, const json11::Json::array &host_rows) {
    {
        MsgServer::Message request;
        request.type = "EngineRecommendationRequested";
        request.Send();
    }
    json11::Json received;
    const auto decision = AskOperatorForProfile(detected, lightest, selection, host_rows,
            [&received](const json11::Json::object &question) {
                const auto answer = WaitingResponse::Instance().WaitingUntil("ChooseHardwareProfile", question, ScanStartInterrupted);
                received = answer ? json11::Json(*answer) : json11::Json();
                return answer;
            });
    {
        MsgServer::Message provided;
        provided.type = "EngineRecommendationProvided";
        provided.Send();
    }
    std::string outcome;
    if (decision && decision->standard_mode) {
        outcome = "[HardwareProfile] standard mode (recommendation declined)";
    } else if (decision && decision->source == HardwareProfileSource::Detected) {
        outcome = simple_format("[HardwareProfile] the operator continued with the detected Tier % (no lighter profile offered)",
                ScanHardwareTierValue(decision->tier));
    } else if (decision) {
        outcome = simple_format("[HardwareProfile] the operator chose Tier %", ScanHardwareTierValue(decision->tier));
    } else if (received.is_null()) {
        outcome = "[HardwareProfile] the scan start was interrupted before the operator answered";
    } else {
        outcome = simple_format("[HardwareProfile] refused an answer that is neither Standard Mode offered to this host nor a Tier from 1 "
                                "to the detected Tier %: no scan started -- %",
                ScanHardwareTierValue(detected), received.dump().substr(0, 200));
    }
    alwaysLogAsInfo(outcome, 0, {});
    return decision;
}

void TriggerScanInterface(MsgServer::Message message) {
    /* Before StartSession: a refused scan must not open a session or reset the readiness flags of the one that is ending. */
    if (RefuseScanWhileAbortPending(message)) {
        return;
    }
    Configuration::Instance()->InterruptReadyToScan(false); /* reset */
    Configuration::Instance()->SetEngineBaseHw(false); /* reset */
    /* 0: fullscan
       1: custom scan
       2: quick scan */
    auto scan_mode = message.inPayload["options"]["customScan"].int_value();
    if (scan_mode == 1) {
        if (!RestrictionCheckPassed(message, "CustScan"))
            return;
    }
    if (scan_mode == static_cast<int>(ScanMode::SMART_SCAN)) {
        auto saved_settings = MdSettingsProxy::Instance().GetSmartScanSettings().object_items();
        if (IsSmartScanOtpBlocked(Utils::GetDriveSerialNumberAndMpoint().first, saved_settings)) {
            mdd::scan_activation::WriteScanRefusal(message.outPayload, mdd::scan_activation::SmartScanProfileUncheckedRefusal());
            message.outPayload["is_smartscan"] = true;
            message.Send();
            return;
        }
        auto options = message.inPayload["options"].object_items();
        auto prefs = MdSettingsProxy::Instance().Settings();
        auto merged_options = MergeSmartScanTriggerOptions(saved_settings, options, prefs);
        /* FD-7308 Part 2 / FD-8124: the flag means "archive OR filetype", and each engine is capped by its own
         * global Preference, so the profile cannot re-enable one the Preferences disabled. */
        const bool archive_allowed = IsSmartScanEngineKindEnabled(saved_settings, mdd::update::EngineKind::Archive) && prefs["archive_handling"]["enable"].bool_value();
        const bool filetype_allowed = IsSmartScanEngineKindEnabled(saved_settings, mdd::update::EngineKind::FileType) && mdd::IsFiletypeAnalysisEnabled(prefs);
        merged_options["archive_handling_enable"] = merged_options["archive_handling_enable"].bool_value() && (archive_allowed || filetype_allowed);
        message.inPayload["options"] = merged_options;
        bool use_boot_sector = saved_settings["useBootSector"].bool_value();
        bool use_coo = merged_options["useCOO"].bool_value(); /* capped at the COO Preference: a COO that cannot run is no engine */
        bool use_firmware = saved_settings["useFirmware"].bool_value();
        bool other_engines_enabled = use_boot_sector || use_coo || use_firmware;
        if (GetSmartScanEnabledAvEngineIds(saved_settings).empty() && !other_engines_enabled) {
            mdd::scan_activation::WriteScanRefusal(message.outPayload, mdd::scan_activation::SmartScanNoEngineRefusal());
            message.outPayload["is_smartscan"] = true;
            message.Send();
            return;
        }
    }
    if (message.type == "TriggerScanWithWorkflow") {
        if (!RestrictionCheckPassed(message, "WFScan"))
            return;
    }
    auto engine_states = UpdateEngineStat().array_items();
    auto msg_inPayload = message.inPayload;
    msg_inPayload["engine_states"] = engine_states;
    alwaysLogAsInfo("TriggerScanInterface", 0, msg_inPayload);
    const auto media_list = MediaManager::I().GetMediaStatus()["mediaStatus"].array_items();
    {
        json11::Json::array mpoints;
        for (const auto &ele : media_list) {
            mpoints.push_back(ele["mount"].string_value());
        }
        alwaysLogAsInfo("TriggerScanInterface mount point", 0, mpoints);
        alwaysLogAsInfo("TriggerScanInterface media", 0, media_list);
    }
    /* FD-6356: nothing mounted means nothing to scan. Refuse before any side effect (SetTriggeredScan,
     * HW modal, engine activation) instead of running a BIOS-only scan that produces a report the
     * user never asked for. Applies to Full, Smart and Workflow scans alike. */
    if (!HasMountedScanTarget(media_list)) {
        alwaysLogAsError("TriggerScanInterface: no mounted media, scan refused", 0, {});
        mdd::scan_activation::WriteScanRefusal(message.outPayload, mdd::scan_activation::NoMountedMediaRefusal());
        if (scan_mode == static_cast<int>(ScanMode::SMART_SCAN)) {
            message.outPayload["is_smartscan"] = true;
        }
        message.Send();
        return;
    }
    if (RefuseScanWhileEnginesInstall(message, engine_states)) {
        return;
    }
    const bool default_full_scan = message.inPayload["options"]["engine_selection"].string_value() == "default_installed" &&
            message.inPayload["workflow"]["id"].is_null();
    if (default_full_scan) {
        if (scan_mode != static_cast<int>(ScanMode::FULL_SCAN)) {
            mdd::scan_activation::WriteScanRefusal(message.outPayload, mdd::scan_activation::DefaultCoverageFullScanOnlyRefusal());
            message.Send();
            return;
        }
        const auto packages = UpdateService::Instance().EngineStatus().FetchPackages();
        if (packages.IsErr()) {
            mdd::scan_activation::WriteScanRefusal(message.outPayload, mdd::scan_activation::ScanServiceUnavailableRefusal());
            message.Send();
            return;
        }
        const auto coverage = mdd::scan_activation::ResolveScanCoverageSelection(
                message.inPayload["options"]["engine_list"].array_items(), packages.Value(), true);
        if (coverage.IsErr()) {
            mdd::scan_activation::WriteScanRefusal(message.outPayload, coverage.Error());
            message.Send();
            return;
        }
        auto options = message.inPayload["options"].object_items();
        options["engine_list"] = coverage.Value();
        message.inPayload["options"] = options;
    }

    // NTFS sources a forensic collection left mounted with show_sys_files go back to
    // plain read-only before the scan walks them.
    MediaManager::I().RemountShowSysFilesVolumesPlainRo("TriggerScan");
    Configuration::Instance()->SetTriggeredScan(true);
    if (!ResourceMonitor::IsSufficientMemory()) {
        alwaysLogAsError("Insufficient memory. This system does not meet our minimum requirements.", 0, {});
        FatalNotification("Insufficient memory. This system does not meet our minimum requirements.", false).Action();
    }

    /* FD-8653: say how full each partition is and what fills the short one; "insufficient disk
     * space" alone left support guessing between /os and /data and gave the operator nothing to
     * remove. */
    if (const auto report = mdd::disk_space::InspectDiskSpace(mdd::disk_space::ScanPartitions()); report.AnyShort()) {
        const auto details = mdd::disk_space::ToJson(report);
        alwaysLogAsError("Start scan fail due to insufficient free space", 0, details);
        mdd::scan_activation::WriteScanRefusal(message.outPayload, mdd::scan_activation::InsufficientDiskSpaceRefusal());
        message.outPayload["disk_space"] = details;
        message.Send();
        return;
    }

    Configuration::Instance()->SetScanMode(scan_mode);

    { /* FD-5382 / FD-7015 Smart Scan path resolution */
        if (Configuration::Instance()->IsSmartScan()) {
            message.outPayload["is_smartscan"] = true;
            const auto resolution = ResolveSmartScanTargetPaths(message.inPayload["options"].object_items(),
                    message.inPayload["target_path"].array_items());
            if (!resolution.error.code.empty()) {
                mdd::scan_activation::WriteScanRefusal(message.outPayload, resolution.error);
                message.Send();
                return;
            }
            message.inPayload["target_path"] = resolution.paths;
        }
    }

    /* =========================================================================
     * Resolve the scan's engine list and options in one linear pass.
     *
     * The engine_list `selective` flags are the single source of truth for which
     * engines run (SetEngineList + ToggleSeletiveEngine consume them directly):
     *   1. base    — the engine list the scan mode would use on its own
     *                  Full   -> all installed engines (UI sends every AV selective)
     *                  Custom -> the user's per-scan selection
     *                  Smart  -> the saved profile (already Preference-bounded)
     *                  Workflow -> the workflow's saved engine list
     *   2. ceiling — clamp technologies to the immutable global Preferences
     *                (Full/Custom only; Smart/Workflow builders already clamp)
     *   3. profile — the hardware profile of this scan (the policy's, the operator's answer
     *                or the detected tier) narrows the base set to the tier's lightest engines.
     *                The candidate pool is the engines the user selected in step 1
     *                (ApplyScanTierToOptions maps them through kAvEnginePriorityOrder and caps
     *                to the tier's AV count); engines the user did not select are never pulled in.
     * ========================================================================= */
    const bool is_workflow_scan = !message.inPayload["workflow"]["id"].is_null();
    const bool is_smart_scan = Configuration::Instance()->IsSmartScan();

    json11::Json::object settings_local = MdSettingsProxy::Instance().Settings();
    json11::Json::object options_local = message.inPayload["options"].object_items();
    const json11::Json::object requested_options = options_local;
    json11::Json::array engine_list;
    json11::Json saved_workflow; /* FD-9107: its saved hardware profile decides the profile of this run */

    if (is_workflow_scan) {
        auto maybeWorkflow = ScannedWorkFlow::Instance().GetProfile(message.inPayload["workflow"]["id"].string_value());
        if (!maybeWorkflow.has_value()) {
            return;
        }
        auto workflow = maybeWorkflow.value();
        saved_workflow = workflow;
        engine_list = workflow["options"]["engine_list"].array_items();
        { /* FD-5382: rebuild and validate the scan paths saved in the workflow */
            const auto rebuilt = RebuildWorkflowScanPaths(workflow);
            if (rebuilt.paths.size() != workflow["target_path"].array_items().size()) {
                SetWorkflowPathsRefusal(message.outPayload, rebuilt.unavailable, rebuilt.gone_paths);
                alwaysLogAsError(message.outPayload["error"].string_value(), 0, {});
                LogWorkflowPathsMismatch(workflow, rebuilt);
                message.Send();
                return;
            }
        }
        if (Utils::GetDeviceId() != workflow["system_serial_number"].string_value()) {
            alwaysLogAsError("[TriggerScanWithWorkflow] cannot find workflow [1]", 0, {});
        } else {
            settings_local = workflow["settings"].object_items();
            options_local = workflow["options"].object_items();
        }
    } else if (is_smart_scan) {
        engine_list = SmartScanEngineList().array_items(); /* saved profile, already Preference-bounded */
    } else {
        engine_list = options_local["engine_list"].array_items(); /* Full: all; Custom: user selection */
        mdd::scan_activation::ClampTechnologiesToPreferences(engine_list, options_local, settings_local,
                scan_mode == static_cast<int>(ScanMode::CUSTOM_SCAN));
    }

    /* -------------------------------------------------------------------------
     * Hardware profile — single decision point (HardwareProfileChoice.h).
     * The operator's answer to a blocking chooser for an attended start (offering the profiles the
     * Scan Settings checkbox lighter_hardware_profiles allows), else the detected tier. The outcome
     * is one decision that drives the narrowing below;
     * its `narrow` is also published to Configuration::EngineBaseHw for the downstream consumers
     * (ToggleSeletiveEngine, ResolveScanTechnologyFlags, engine-policy checks).
     * ------------------------------------------------------------------------- */
    const ScanHardwareRuntime runtime = DetectHostScanRuntime(); /* FD-7593: one gatherer, shared with the update path's tier provider */
    /* The host's tier is the hardware recommendation's (RecommendScanTier), decided inside ResolveScanHardwareProfile. */
    /* FD-9107: a workflow runs the profile its scan ran and asks nobody, whoever starts it (FD-8994 product decision). */
    auto profile = ResolveScanStartHardwareProfile(runtime, LighterHardwareProfilesOffered(MdSettingsProxy::Instance().Settings()["scan"]),
            message.inPayload, saved_workflow);
    const ScanHardwareTier detected_tier = profile.detected;
    alwaysLogAsInfo(simple_format("[HardwareProfile] cpu_cores=%, cpu_model=%, usb3=%, ram_gb=%, ram_source=%, detected_tier=%, workflow=%, ask_operator=%, tier=%, standard_mode=%, narrow=%",
                            runtime.cpu_cores, runtime.cpu_model, runtime.usb3, runtime.ram_gb, runtime.ram_source, ScanHardwareTierValue(detected_tier),
                            is_workflow_scan, profile.ask_operator, ScanHardwareTierValue(profile.tier), profile.standard_mode, profile.narrow),
            0, {});
    /* Smart Scan merges archive + filetype into a single archive_handling_enable (= archive OR
     * filetype) and never emits filetype_engine_enable, which would put a phantom "archive" into the
     * recommendation pool and crowd out lower-priority technologies (e.g. DLP). Its engine list is what it
     * runs unnarrowed (SmartScanEngineList: the profile, the Preference ceilings, Archive selecting FileType,
     * a COO-only profile selecting FileType), so both flags are read from that list: a narrowed scan narrows
     * what the profile's engines can run, and the chooser's table (FD-8994.3) shows what each answer runs. */
    const json11::Json::object narrowing_options = is_smart_scan
            ? mdd::scan_activation::WithArchiveFiletypeOfEngineList(options_local, engine_list)
            : options_local;
    if (profile.ask_operator) {
        const auto answer = AskOperatorForHardwareProfile(detected_tier, profile.lightest, ScanSelection{ engine_list, narrowing_options },
                HostSpecificationRows(runtime, Configuration::Instance()->ScanMode()));
        if (!answer) {
            mdd::scan_activation::WriteScanRefusal(message.outPayload, mdd::scan_activation::ProfileChoiceCancelledRefusal());
            message.Send();
            return;
        }
        profile = *answer;
    }
    Configuration::Instance()->SetEngineBaseHw(profile.narrow);

    if (profile.narrow) {
        options_local = narrowing_options;
        /* The recommendation narrows the user's selected engines (the mode's base engine_list) to the
         * tier's lightest set — it does not pull in engines the user did not select. */
        if (!ApplyScanTierToOptions(profile.tier, engine_list, options_local)) {
            mdd::scan_activation::WriteScanRefusal(message.outPayload, mdd::scan_activation::NoSelectedAvAvailableRefusal());
            message.Send();
            return;
        }
    }

    if (is_smart_scan) {
        ApplySmartScanSessionSettings(settings_local, MdSettingsProxy::Instance().GetSmartScanSettings().object_items());
    }
    if (profile.narrow) {
        settings_local = SettingsNarrowedToOptions(settings_local, options_local);
    }

    mdd::scan_activation::MergeArchiveFiletypeIntoSelection(engine_list, options_local, is_smart_scan,
            Configuration::Instance()->GetEngineBaseHw());
    json11::Json hardware_profile_record;
    std::optional<json11::Json::object> tier_narrowed_options;
    const auto publish_selection = [&] {
        mdd::scan_activation::LogCanonicalScanEngineSelection(engine_list);
        /* FD-8994: what the report says about the profile -- the anti-malware engines the final selection kept, not the tier's
         * ceiling. Unnarrowed scans keep the detected tier; a Standard Mode scan is recorded as Standard Mode with the engines it runs
         * (FD-8994.3 D3). */
        hardware_profile_record = HardwareProfileRecordFor(profile,
                static_cast<int>(std::count_if(engine_list.begin(), engine_list.end(), [](const json11::Json &engine) {
                    return engine["engine_type"].string_value() == "av" && engine["selective"].bool_value();
                })));
        options_local["engine_list"] = engine_list;
        /* Workflow scans carry their own saved options downstream (TriggerScanWithWorkflow_caller);
         * only publish the resolved options back to the message for Full/Custom/Smart scans. */
        if (!is_workflow_scan) {
            message.inPayload["options"] = options_local;
        }
        /* FD-8994: a scan narrowed to a tier runs the narrowed options and archive handling in its session and MD Core's rule, as the
         * report's tier says -- a workflow too, whose saved workflow stays as it is (ScanSessionConfigurationFor). */
        tier_narrowed_options = profile.narrow ? std::optional<json11::Json::object>(options_local) : std::nullopt;
        Configuration::Instance()->SetEngineList(engine_list);
    };
    publish_selection();

    class ScanTriggerCancellationToken final : public mdd::update::CancellationToken {
    public:
        bool IsCancelled() const override { return Configuration::Instance()->ReadyToScanInterrupted(); }
    } activation_cancellation;

    const auto answer_interrupted_start = [] {
        MsgServer::Message interrupt_msg;
        interrupt_msg.connection = WaitingResponse::Instance().GetConnection();
        interrupt_msg.type = "CancelReadyToScan";
        interrupt_msg.Send();
    };

    auto lease_result = mdd::scan_activation::ScanActivationLease::Acquire();
    const bool engines_were_held = lease_result.IsErr();
    if (engines_were_held) {
        /* FD-8667: v4.4.11 (FD-7821) waited out an engine update that held the drive -- the same
         * 120 s budget as the FSM-level wait below -- and then re-asked, so a START pressed
         * during an update began the scan when the update let go. The FD-7593 rework moved this
         * refusal to the activation lease, where no wait existed, and the operator was left a
         * dead-end "please wait" they had to press START through again. The wait is restored at
         * this layer: a holder that lets go starts the scan.
         * FD-9163: the wait said nothing for two minutes and then refused the scan. It now shows what
         * scan preparation shows -- "Initializing Engines", with the engines' states and Cancel -- from
         * the first second, and lasts as long as the update does. Any other holder keeps the budget. */
        alwaysLogAsError(std::string("FD-7593 scan activation rejected: ") + mdd::scan_activation::DescribeScanActivationFailure(lease_result.Error()) + "; FD-8667 waiting for the holder to let go", 0, {});
        // From the cached engine list, which the update's own polling keeps current: asking MD Core here could stall
        // behind the import and hold up Cancel.
        SendReadyToScan(engine_list);
        int steps = 0;
        lease_result = mdd::scan_activation::ScanActivationLease::AcquireWaiting(
                std::chrono::seconds(WaitForUpdateEngineSeconds), activation_cancellation,
                [&] {
                    std::this_thread::sleep_for(std::chrono::seconds(1));
                    if (++steps % 3 == 0)
                        SendReadyToScan(engine_list); // the engines change while they update, and a reloaded UI shows the wait again
                },
                mdd::scan_activation::ScanActivationLease::UpdateWait::Unlimited);
        alwaysLogAsInfo("FD-8667 scan activation wait finished", 0,
                json11::Json(json11::Json::object{ { "released", lease_result.IsOk() } }));
    }
    if (lease_result.IsErr() && ScanStartInterrupted()) {
        alwaysLogAsInfo("User interrupt while waiting for the engine update", 0, {});
        answer_interrupted_start();
        return;
    }
    if (lease_result.IsErr()) {
        alwaysLogAsError(std::string("FD-7593 scan activation rejected: ") + mdd::scan_activation::DescribeScanActivationFailure(lease_result.Error()), 0, {});
        mdd::scan_activation::WriteScanRefusal(message.outPayload, mdd::scan_activation::EnginesPreparingRefusal());
        message.Send();
        return;
    }
    mdd::scan_activation::ScanActivationLease activation_lease = std::move(lease_result).TakeValue();

    if (engines_were_held && default_full_scan) {
        // The holder may have replaced engines since START: take the pool again, now that this scan holds them.
        const auto packages = UpdateService::Instance().EngineStatus().FetchPackages();
        auto selection = packages.IsErr()
                ? mdd::update::Result<mdd::scan_activation::ResolvedScanSelection, mdd::scan_activation::ScanRefusal>::Err(
                          mdd::scan_activation::ScanServiceUnavailableRefusal())
                : mdd::scan_activation::ResolveDefaultFullScan(packages.Value(), requested_options, MdSettingsProxy::Instance().Settings(), profile);
        if (selection.IsErr()) {
            mdd::scan_activation::WriteScanRefusal(message.outPayload, selection.Error());
            message.Send();
            return;
        }
        auto resolved = std::move(selection).TakeValue();
        engine_list = std::move(resolved.engine_list);
        options_local = std::move(resolved.options);
        settings_local = std::move(resolved.settings);
        publish_selection();
    }

    mdd::scan_activation::ScanEngineActivationRequest activation_request;
    activation_request.engine_list = engine_list;
    activation_request.settings_local = settings_local;
    activation_request.options_local = options_local;
    activation_request.is_smart_scan = is_smart_scan;
    activation_request.engine_base_hw = Configuration::Instance()->GetEngineBaseHw();
    mdd::scan_activation::ScanRefusal activation_error;
    activation_request.activation_error = &activation_error;

    if (!mdd::scan_activation::RunScanEngineActivation(activation_lease, activation_request, activation_cancellation)) {
        if (Configuration::Instance()->ReadyToScanInterrupted()) {
            alwaysLogAsInfo("User interrupt during engine activation", 0, {});
            answer_interrupted_start();
            return;
        }
        alwaysLogAsError("FD-7593 scan engine activation failed", 0, {});
        mdd::scan_activation::WriteScanRefusal(message.outPayload,
                activation_error.text.empty() ? mdd::scan_activation::EnginesNotActiveRefusal() : activation_error);
        message.Send();
        return;
    }

    UpdateEngineStat();
    {
        const auto readiness = mdd::scan_activation::EvaluateScanEngineReadiness(
                engine_list, Engine::Instance()->GetAllEngines());
        if (!readiness.ready) {
            const auto reason = mdd::scan_activation::DescribeScanEngineReadinessFailure(readiness);
            json11::Json::array readiness_log;
            for (const auto &engine : engine_list) {
                readiness_log.push_back(json11::Json::object{ { "eng_id", engine["eng_id"].string_value() },
                        { "selective", engine["selective"].bool_value() } });
            }
            json11::Json::array selected_not_ready;
            for (const auto &id : readiness.selected_not_ready) {
                selected_not_ready.push_back(id);
            }
            json11::Json::array non_selected_still_active;
            for (const auto &id : readiness.non_selected_still_active) {
                non_selected_still_active.push_back(id);
            }
            const json11::Json readiness_payload = json11::Json::object{ { "engine_selection", readiness_log },
                { "selected_not_ready", selected_not_ready },
                { "non_selected_still_active", non_selected_still_active } };
            alwaysLogAsError(simple_format("FD-7776 post-activation readiness failed: %", reason), 0, readiness_payload);
            mdd::scan_activation::WriteScanRefusal(message.outPayload, mdd::scan_activation::EnginesNotActiveRefusal());
            message.Send();
            return;
        }
        alwaysLogAsInfo("FD-7776 post-activation readiness succeeded", 0, {});
    }

    if (Configuration::Instance()->ReadyToScanInterrupted()) {
        alwaysLogAsInfo("User interrupt ready to scan", 0, {});
        answer_interrupted_start();
        return;
    }
    Configuration::Instance()->SetScanOptions(json11::Json::object{ { "useBootSector", message.inPayload["options"]["useBootSector"].bool_value() }, { "useCOO", message.inPayload["options"]["useCOO"].bool_value() }, { "useFirmware", message.inPayload["options"]["useFirmware"].bool_value() } });
    mdd::scan_activation::ScanActivationEventLog::Instance().Record(
            mdd::scan_activation::ScanActivationEventKind::FinalValidation);
    if (!ValidateEngineStatusBeforeScan(message, options_local["useCOO"].bool_value())) {
        return;
    }
    /* FD-2928 */
    {
        auto settings = MdSettingsProxy::Instance().Settings();
        if (!message.inPayload["workflow"]["id"].is_null()) {
            auto maybeWorkflow = ScannedWorkFlow::Instance().GetProfile(message.inPayload["workflow"]["id"].string_value());
            if (!maybeWorkflow.has_value() || Utils::GetDeviceId() != maybeWorkflow.value()["system_serial_number"].string_value()) {
                alwaysLogAsError("[TriggerScanWithWorkflow] cannot find workflow [2]", 0, {});
                return;
            }
            auto workflow = maybeWorkflow.value();
            settings = workflow["settings"].object_items();
            if (workflow["options"]["customScan"].is_number())
                scan_mode = workflow["options"]["customScan"].int_value();
            else if (workflow["options"]["customScan"].is_bool())
                scan_mode = workflow["options"]["customScan"].bool_value();
        }
        int8_t outdated_count = 0, outdated_threshold = 0;
        const bool explicitly_required = !message.inPayload["workflow"]["id"].is_null() ||
                options_local["engine_selection"].string_value() != "default_installed";
        if (should_be_lock(static_cast<ScanMode>(scan_mode), settings, outdated_count, outdated_threshold,
                    explicitly_required)) {
            alwaysLogAsInfo("Cannot start scan because of violating engine policy.", 0, {});
            message.type = "EnginePolicyCheck";
            message.outPayload["success"] = false;
            message.outPayload["error"] = simple_format("% % have been outdated for over % days. Please update them to continue, or cancel to select a different scan type allowed by policy.", static_cast<int16_t>(outdated_count), outdated_count <= 1 ? "engine" : "engines", static_cast<int16_t>(outdated_threshold));
            message.outPayload["should_be_lock"] = true;
            message.Send();
            return;
        }
    }

    // FD-1735
    // auto isFullScan = false;
    // if (!message.inPayload["workflow"]["id"].is_null()) {
    //     auto maybeWorkflow = ScannedWorkFlow::Instance().GetProfile(message.inPayload["workflow"]["id"].string_value());
    //     if (!maybeWorkflow.has_value()) {
    //         return;
    //     }
    //     auto workflow = maybeWorkflow.value();
    //     auto options = workflow["options"].object_items();
    //     auto scan_mode = ScanMode::FULL_SCAN;
    //     if (options["customScan"].is_number())
    //         scan_mode = static_cast<ScanMode>(options["customScan"].int_value());
    //     else if (options["customScan"].is_bool())
    //         scan_mode = static_cast<ScanMode>(options["customScan"].bool_value());
    //
    //     isFullScan = (scan_mode == ScanMode::FULL_SCAN);
    // } else {
    //     isFullScan = (message.inPayload["options"]["customScan"].int_value() == static_cast<int>(ScanMode::FULL_SCAN));
    // }
    // if ((isFullScan || Configuration::Instance()->IsSmartScan()) && g_BiosRead._is_bios_protected) {
    //     InfoNotification("Cannot retrieve current system information, please contact OPSWAT and provide your system information.").Action();
    // }

    { /* notify LCD */
        auto tmp_msg = message;
        tmp_msg.type = "TriggerScanInterface_early";
        tmp_msg.Send();
    }
    int trigger_success = 0;

    auto convert_output = [](int input) -> std::string {
        return std::to_string(input);
    };

    auto func = [&message, &trigger_success, &tier_narrowed_options, &hardware_profile_record](const ScanExclusion &exclusion) -> int {
        /* FD-7094: the new session becomes CurrentScan() here, inside the IDLE -> SCAN transition.
         * Created any earlier, a start refused (or waiting) while a scan runs or a cancelled scan
         * finalizes would swap CurrentScan() out from under that scan. The same transition is what
         * lets PreTriggerScan remove abandoned scan folders: `exclusion`. */
        SessionManager::Instance().StartSession();
        // The profile was resolved before the session existed; it belongs to this session's report.
        CurrentScan()->SetHardwareProfile(hardware_profile_record);
        if (message.type == "TriggerScan")
            trigger_success = TriggerScanImpl(message, exclusion, tier_narrowed_options);
        else if (message.type == "TriggerScanWithWorkflow")
            trigger_success = TriggerScanWithWorkflow_caller(message, exclusion, tier_narrowed_options);
        else {
            mdd::scan_activation::WriteScanRefusal(message.outPayload, mdd::scan_activation::UnknownScanTypeRefusal());
            message.Send();
        }
        return trigger_success;
    };

    // get core configurations
    {
        auto configs = GetConfigurations();
        auto time_point = duration_cast<seconds>(high_resolution_clock::now().time_since_epoch()).count();
        auto file_name = "core_conf_" + std::to_string(time_point);
        std::ofstream stream;
        stream.open(file_name, std::ofstream::trunc | std::ofstream::out);
        stream << json11::Json(configs).dump();
        stream.close();
        alwaysLogAsInfo("core configurations", 0, file_name);
    }

    mdd::scan_activation::ScanActivationEventLog::Instance().Record(
            mdd::scan_activation::ScanActivationEventKind::FsmScan);
    /* FD-7821 / FD-7094: an engine update, a Clean-up or a cancelled scan's finalization holds the
     * drive for a while. A scan asked for meanwhile waits for it rather than failing. FD-7925: an
     * engine update plans its deliveries while it holds the drive, so once the hold ends the scan is
     * re-admitted against the engines still installing before it is asked for again. */
    bool refused_for_pending_engines = false;
    auto req_success = RequestWhenSettled(
            DriveFSM::Instance(), [&]() { return DriveFSM::Instance().RequestFromIdle<int>(message.type, func, std::function<std::string(int)>(convert_output)); },
            std::chrono::seconds(WaitForSettlingDriveSeconds),
            [&]() {
                refused_for_pending_engines = RefuseScanWhileEnginesInstall(message, UpdateEngineStat().array_items());
                return !refused_for_pending_engines;
            });
    if (refused_for_pending_engines)
        return;

    if (!req_success || (trigger_success == 0)) {
        auto engine_states = UpdateEngineStat().array_items();
        json11::Json::object tmp{ { "req_success", req_success }, { "trigger_success", trigger_success }, { "engine_states", engine_states } };
        alwaysLogAsInfo("TriggerScanInterface not success", 0, tmp);
        if (!req_success) { /* only send to UI when req_success = false; trigger_success = 0 send UI already */
            mdd::scan_activation::WriteScanRefusal(message.outPayload,
                    IsSettlingDriveState(DriveFSM::Instance().CurrentState()) ? mdd::scan_activation::DriveBusyRefusal()
                                                                              : mdd::scan_activation::FiletypeArchiveNotReadyRefusal());
            message.outPayload["engine_state"] = engine_states;
            message.Send();
        }

        return;
    }

    /* FD-7094: held from here, where the drive is in SCAN, until the workflow below is saved. DoneScan returns the drive to
     * IDLE first, and a Clean-up that is short of space would empty hash_cache/ with this scan's baseline in it. */
    const DriveActivityLease baseline_pending(DriveFSM::Instance(), aScanBaselinePending);
    message.type = "QueryScan";
    QueryScan(message, activation_lease);
    /* FD-5529 | new scan & different settings -> auto create workflow */
    if (!CurrentScan()->IsCanceled()) {
        json11::Json::object workflow_info;
        const auto archive_passwords_revision = CurrentScan()->ArchivePasswordsRevision().value_or("");
        auto is_same_settings = IsSameSettings(workflow_info, CurrentScan()->Settings(), CurrentScan()->Options(), archive_passwords_revision);
        // FD-7586: a workflow only earns its keep when diff scan is on -- it is what
        // gives a later scan a stable hash-lookup db and baseline report (see
        // ScanSession::HashLookupDbId and PreCheckBaselineReport). With diff scan off
        // FD-7411 already skips both the per-scan hash db (AttachPerScanHashDb) and
        // the workflow.db3 publish (CreateWorkFlow_caller), so an auto-created
        // workflow would carry nothing but settings and just clutter workflows.json.
        // Creating one by hand from the report is unaffected.
        const bool diff_scan_enabled = CurrentScan()->IsDiffScanEnable();
        if (CurrentScan()->IsNewScan() && !is_same_settings && !diff_scan_enabled) {
            alwaysLogAsInfo("new scan but DIFFERENT settings, diff scan is off -> skip auto create workflow", 0, {});
        } else if (CurrentScan()->IsNewScan() && !is_same_settings &&
                archive_passwords_revision == mdd::ocm::kArchivePasswordsUnknownRevision) {
            // FD-8619: its answers were given under a password list nobody can name, so they make no baseline.
            alwaysLogAsInfo("new scan under an unknown archive password list -> skip auto create workflow", 0, {});
        } else if (CurrentScan()->IsNewScan() && !is_same_settings) {
            alwaysLogAsInfo("new scan but DIFFERENT settings", 0, {});
            MsgServer::Message message;
            message.inPayload["uuid"] = CurrentScan()->ReportName();
            message.inPayload["rename_workflow_db"] = true;
            message.inPayload["workflow_name"] = "WF_" + Utils::ReportSuggestedName(CurrentScan()->ScanPath(), Configuration::Instance()->ScanMode(), CurrentScan()->Hostname());
            ReportManager::Instance().WaitSelectReportPagingSent();
            auto start = high_resolution_clock::now();
            /* FD-8825: the ungated variant. This is the system's own follow-up to a scan the
             * operator was already allowed to run, not an operator request. Through the gated
             * CreateWorkFlow, an OTP-locked drive refused it silently: no workflow was ever stored,
             * IsSameSettings stayed DIFFERENT on every later scan, and the per-scan hash db was
             * deleted when the next scan started -- so diff scan never reused a single result. */
            CreateWorkFlowInternal(message);
            auto stop = high_resolution_clock::now();
            auto duration = duration_cast<milliseconds>(stop - start);
            alwaysLogAsInfo(simple_format("[CreateWorkFlow] duration: % ms", std::to_string(duration.count())), 0, {});
        } else if (CurrentScan()->IsNewScan() && is_same_settings) {
            alwaysLogAsInfo("new scan but SAME settings, workflow_id: ", 0, workflow_info["workflow_id"].string_value());
            CurrentScan()->SetCachedId(workflow_info["workflow_id"].string_value());
        }
    }
}

// void UpdateStatusTime()
// {
//     static std::mutex lock;
//     std::lock_guard<std::mutex> guard(lock);
//     _stopScanInterval = chrono::steady_clock::now();
//     _totalInterval += _stopScanInterval - _startScanInterval;
//     _startScanInterval = _stopScanInterval;
// }

// json11::Json::object CalculateTimeProgressStats(std::string latestFile, scan::ScanCounts& scanCounts, std::uint64_t count,
//                                                 bool finished, double prev_progress, string prev_latest_file, int totalTime) {
//     // ETA
//     double remainTime = 0;
//     int processedFiles = 0;
//     if(!finished) {
//         processedFiles += scanCounts.allowed + scanCounts.blocked + scanCounts.skipped;
//         remainTime = scan::EstimateTimeOfArrival(count, processedFiles, totalTime);
//     }

//     auto this_progress = 0.0;
//     if(0.0 < count) {
//         this_progress = min(((processedFiles / (double)count) * 100), 98.0); // Prevent progress from reaching 100%
//     }
//     this_progress = max(this_progress, min(prev_progress, 98.0));

//     auto this_latest_file = latestFile == ""
//                                 ? prev_latest_file
//                                 : latestFile;

//     double time_elapsed = totalTime;

//     return json11::Json::object{
//         { "progress", this_progress },
//         { "latest_file", this_latest_file },
//         { "total_files", (double)count },
//         { "time_elapsed", time_elapsed },
//         { "time_remaining", remainTime }
//     };
// }

json11::Json TransformErrorResult(json11::Json result) {
    // Mdproxy error, we need to stub data so UI / Reports has something to show user
    auto error_msg = result["infect_error"]["error_msg"].string_value();

    // Real Result Example
    //  "file_info":{
    //     "display_name":"Triton.gz",
    //     "file_size":10728,
    //     "file_type":"application/gzip",
    //     "file_type_description":"GNU Zipped Archive",
    //     "md5":"9ae8416e979b0fb34e0f726e4aec9eb5",
    //     "sha1":"bf686d6e0732e37020031aa495ca063b15d2c4ef",
    //     "sha256":"7de323fafb0c3ca6b81f116b85fb80fa4808bcfa203b08f451d38b2e274acdf2",
    //     "upload_timestamp":"2020-04-29T18:44:26.043Z"
    //     },

    auto file_info = json11::Json::object({ { "display_name", "" },
            { "file_size", 0 },
            { "file_type", "Not Determined" },
            { "file_type_description", "Not Determined" },
            { "md5", "Not Calculated" },
            { "sha1", "Not Calculated" },
            { "sha256", "Not Calculated" },
            { "upload_timestamp", "" } });

    // Real Result Example
    // "scan_results":{
    //     "data_id":"a85d3dff0df14d41b0019c8bd78a40db",
    //     "last_file_scanned":"[Content]",
    //     "progress_percentage":100,
    //     "scan_all_result_a":"Infected",
    //     "scan_all_result_i":1,
    //     "scan_details":{
    //     }
    // },

    auto scan_results = json11::Json::object({ { "data_id", "N/A" },
            { "last_file_scanned", "N/A" },
            { "progress_percentage", 0 },
            { "scan_all_result_a", simple_format("%", error_msg) },
            { "scan_all_result_i", 1000 },
            { "scan_details", json11::Json::object({}) } });

    auto process_info = json11::Json::object({ { "result", "mdproxy_error" } });

    return json11::Json(json11::Json::object({ { "scan_results", scan_results },
            { "infect_error", result["infect_error"].object_items() },
            { "file_info", file_info },
            { "process_info", process_info } }));
}

// json11::Json ProcessScannedResult(std::string filename, json11::Json result, std::shared_ptr<JsonGenerator> generator, bool useCoo, std::string scan_uuid) {
//     if (!result["infect_error"].is_null()) {
//         TransformResult transform(result, filename);
//         transform.Process();
//         result = transform.GetResult();
//     }

//     ModifyResult modification(result);
//     modification.Process();
//     result = modification.GetResult();

//     static std::mutex lockDatabase;

//     if(useCoo) {
//         EvaluateCoo coo(result, filename, CurrentScan()->ScanCount(), scan_uuid, {});
//         coo.Process();
//         result = coo.GetResult();
//     }

//     CountingResult counter(result, CurrentScan()->ScanCount());
//     counter.Process();

//     {
//         auto overallRet = result["process_info"]["result"].string_value();
//         auto infected = result["scan_results"]["scan_all_result_i"].int_value() == 1 ? 1 : 0;
//         auto vulnerable = result["vulnerability_info"]["verdict"].int_value();
//         auto dlp = result["dlp_info"]["verdict"].int_value() == 1 ? 1 : 0;
//         auto retObjs = result.object_items();
//         auto coo = retObjs.end() != retObjs.find("coo");
//         auto isCleanFile = (!dlp && !vulnerable && !infected && !coo && (overallRet == "Allowed"));
//         std::string uuid = CurrentScan()->Uuid();
//         if(!isCleanFile) {
//             {
//                 if(result["vulnerability_info"]["verdict"].int_value()) {
//                     std::lock_guard<std::mutex> lock(lockDatabase);
//                     SplitToVuln vuln(result, uuid);
//                     vuln.Process();
//                     result = vuln.GetResult();
//                 }

//                 if(result["dlp_info"]["verdict"].int_value() == 1) {
//                     std::lock_guard<std::mutex> lock(lockDatabase);
//                     SplitToDlp dlp(result, uuid);
//                     dlp.Process();
//                     result = dlp.GetResult();
//                 }
//             }
//             std::lock_guard<std::mutex> lock(lockDatabase);
//             InsertDatabase db(result, uuid, filename);
//             db.Process();

//             ExportJson json(result, filename, generator.get());
//             json.Process();
//             result = json.GetResult();
//         }
//     }

//     return result;
// }

void IntegrityDirs(MsgServer::Message message);
json11::Json::object GetReportFullScanResults(const std::string &reportName, Database::FileSection section = Database::FileSection::GROUPED) {
    json11::Json::object results;
    auto success = ReportManager::Instance().SelectReport(reportName);
    if (!success) {
        WarningNotification(simple_format("Report % is corrupted!", reportName)).Action();
        return fakeResults;
    }
    auto task_id = Utils::now_string();
    // FD-8924: the requested report, held for the whole answer: another request (SelectReportPaging)
    // can change the current selection meanwhile, and its totals would label this report.
    const auto report = ReportManager::Instance().RptInstance(reportName, task_id);
    if (!report) {
        WarningNotification(simple_format("Report % is corrupted!", reportName)).Action();
        return fakeResults;
    }
    report->ClearReportCache();
    if (section == Database::FileSection::GROUPED) {
        results = report->FullScanResults(false).object_items();
    } else {
        results = report->FileResults(section);
    }
    ScannedWorkFlow::Instance().CheckWorkflow(results);
    auto serial = results["device_info"]["serial_number"].string_value();

    const auto integrity = report->GetIntegritySummary(); // one snapshot, released before RemoveTask (which may unmount)
    results["compromised_total"] = static_cast<int>(integrity.compromisedTotal);
    results["integrity_complete"] = integrity.complete;
    report->RemoveTask(task_id);
    results["is_latest_report"] = (SessionManager::Instance().GetScanSession(reportName) != nullptr);
    results["can_create_wf"] = (!serial.empty() && serial == Utils::GetDeviceId());
    return results;
}

void Results_caller(MsgServer::Message message) {
    logMessage("sending results");
    auto start = high_resolution_clock::now();
    auto reports = ReportManager::Instance().GetAllReportsFromFileSystem(false, message);
    auto stop = high_resolution_clock::now();
    auto duration = duration_cast<seconds>(stop - start);
    alwaysLogAsInfo("Results_caller, seconds", 0, std::to_string(duration.count()));
    auto section = (Database::FileSection)message.inPayload["FileSection"].int_value();

    auto uuid_reports = reports["reportList"].array_items();
    message.Send(); // For message.type = "Result"
    message.type = "ReportList";
    message.outPayload = reports.object_items();
    message.Send();
}

void ReportNameList_caller(MsgServer::Message message) {
    message.outPayload["report_name_list"] = ReportManager::Instance().GetAllRptNameFromFs().array_items();
    message.Send();
}

void Results(MsgServer::Message message) {
    static RequestController<MsgServer::Message> controller(Results_caller);
    controller.Exec(message);
}

void ReportNameList(MsgServer::Message message) {
    static RequestController<MsgServer::Message> controller(ReportNameList_caller);
    controller.Exec(message);
}

json11::Json UpdateFilesLabel(const json11::Json &in_files, const ReportModel &report) {
    auto files = in_files.array_items();
    const auto disks = report.ScannedDisks().array_items();

    for (int i = 0; i != files.size(); ++i) {
        auto filepath = files[i]["file_path"].string_value();
        if (files[i]["undefined_utf_8"].bool_value()) {
            filepath = Utils::urlDecode(filepath);
        }
        for (const auto &disk : disks) {
            auto mountpoint = Filesystem::EnsurePathEnding(disk["mountpoint"].string_value());
            auto label = disk["label"].string_value();
            auto pos = filepath.find(mountpoint);
            if (pos == 0 && !mountpoint.empty() && !label.empty()) {
                json11::Json::object result(files[i].object_items());
                std::string new_filepath = filepath.replace(pos, mountpoint.length() - 1, label);
                result["path_label"] = new_filepath;
                if (files[i]["undefined_utf_8"].bool_value()) {
                    result["path_label"] = Utils::urlEncode(new_filepath);
                }
                files[i] = result;
                break;
            }
        }
    }
    return files;
}

void SelectReport(MsgServer::Message message) {
    static RequestController<MsgServer::Message> controller([](MsgServer::Message msg) {
        const auto selectedName = msg.inPayload["uuid"].string_value();
        alwaysLogAsInfo(simple_format("SelectReport from UI name: %", selectedName), 0, {});
        auto payload = GetReportFullScanResults(selectedName);
        msg.outPayload = payload;
        msg.outPayload["clean_file_total"] = msg.outPayload["clean_file_total"].number_value(); // + ReportManager::Instance().CurrentReport()->clean_bootsector_total();
        msg.outPayload["uuid"] = selectedName;
        msg.Send();

        msg.type = "IntegrityDirs";
        IntegrityDirs(msg);
    });

    controller.Exec(message);
}

/* FD-8926: no report is selected in this mdd (it was deleted, or mdd restarted under an open report):
 * the reply is an empty selection, in every field the UI reads from that request's normal reply.
 * AddSelectedPath's reply sets the "select all" checkbox, so it clears it explicitly. */
json11::Json::object NoSelectedReportPayload(const std::string &handler) {
    json11::Json::object payload{ { "selected_size", 0.0 }, { "selected_number", 0.0 } };
    if (handler == "AddSelectedPath") {
        payload["select_all_check"] = false;
    }
    return payload;
}

static void SendNoSelectedReport(MsgServer::Message message, const char *handler) {
    alwaysLogAsError(simple_format("%: no report is selected", handler), 0, {});
    message.outPayload = NoSelectedReportPayload(handler);
    message.Send();
}

void AddSelectedPath_caller(MsgServer::Message message) {
    alwaysLogAsInfo("AddSelectedPath_caller", 0, {});
    const auto report = ReportManager::Instance().CurrentReport();
    if (!report) {
        return SendNoSelectedReport(message, "AddSelectedPath");
    }
    report->AddSelectedPath(message);
}

void AddSelectedPath(MsgServer::Message message) {
    static RequestController<MsgServer::Message> controller(AddSelectedPath_caller);
    controller.Exec(message);
}

/* FD-7551 / FD-7577: the Skip by Hash websocket protocol.
 *
 * Contract owned by the frontend (FD-7551 comment "Skip by Hash - WebSocket protocol for BE"). Rules
 * that apply to all four messages below:
 *   - the response reuses the request's msg_type verbatim; the UI dispatches on it;
 *   - `request_id` is opaque and MUST be echoed back exactly. The socket is fire-and-forget and
 *     several requests are in flight at once, so a response without it is silently dropped by the UI
 *     and the request hangs until its 15 s timeout;
 *   - the list is specified to reach 5,000,000 rows, so nothing here ever sends or materializes the
 *     whole list -- reads are paged and searched in SQL.
 */
/* FD-7632 lowered this from 5,000,000. The modal shows the operator how close the list is to the
 * ceiling and the Preferences card counts toward it, so the number the backend enforces has to be
 * the number the UI is counting to -- MAX_SKIP_BY_HASH_ENTRIES in skipByHashSource.js. A backend
 * ceiling above the UI's would let the list past a limit the operator was told existed.
 *
 * FD-7810: the figure itself now lives on HashListDatabase, because the boot-time allowlist import
 * enforces the same ceiling without going through any handler here. Two copies of a limit is how one
 * of them ends up wrong. */
constexpr int64_t kSkipByHashMaxEntries = HashListDatabase::kMaxEntries;

/* FD-7662: why an add was refused, as the sentence the operator reads.
 *
 * AddSkipByHash used to answer with a CODE -- LIMIT_REACHED, WRITE_FAILED -- and the modal printed
 * it as it stood: "Add hash failed: LIMIT_REACHED", which is a sentence for whoever wrote this file
 * and for nobody standing at the drive. The reason travels as the sentence itself, so the UI picks
 * it up and shows it without keeping a table of codes in step with this one.
 *
 * They read as the tail of "Add hash failed: ...", which is the modal's own label -- hence the
 * lower-case opening and the full stop.
 *
 * Only AddSkipByHash speaks this way. The other messages here still answer with codes, because the
 * UI branches on those: SkipFileWhileProcessing's ALREADY_SCANNED decides which of two popups the
 * Skip button shows, and GetSkipByHashSnapshot's too_large decides whether the dialog pages. A code
 * that is only ever shown to a person is the one thing worth turning into a sentence. */
namespace SkipByHashRefusal {
constexpr const char *kNoFiles = "the request carried no hash.";
constexpr const char *kReadFailed = "the list could not be read, so nothing was added.";
constexpr const char *kInvalidHash = "that is not a valid SHA1 or SHA256 hash.";
constexpr const char *kUnsupportedHashType = "only SHA1 and SHA256 hashes can be skipped.";
/* FD-7627: while Central Management owns the list, this end does not write to it.
 *
 * A sentence rather than a code for the same reason the ones above are: this is the only account
 * the person standing at the drive gets, and the modal prints it as the tail of its own label. */
constexpr const char *kManagedByCm =
        "the skip list is managed by Central Management and cannot be changed on this device.";

/* The ceiling is not written out: it is kSkipByHashMaxEntries, the same figure this file enforces
 * and the same one the modal counts up to on screen. A sentence naming a different number would
 * tell the operator the limit is somewhere it is not. */
inline std::string LimitReached() {
    return simple_format("the list already holds its maximum of % hashes. Remove one before adding another.",
            static_cast<int>(kSkipByHashMaxEntries));
}

/* The store says which way the write failed; this is that answer in words. Anything it has no
 * sentence for falls back to the general one -- the log still carries SQLite's own message and
 * code for whoever is reading a support package. */
inline std::string ForWriteError(const std::string &code) {
    if (code == HashListDatabase::kWriteDiskFull) {
        return "there is no space left on the device to save it.";
    }
    if (code == HashListDatabase::kWriteBusy) {
        return "the list is being written by something else. Try again in a moment.";
    }
    if (code == HashListDatabase::kWriteRejected) {
        return "the list refused the entry. Check the hash and the reason.";
    }
    return "the hash could not be saved to the database.";
}
} // namespace SkipByHashRefusal

/* Echo the correlation id and keep the msg_type the UI sent. */
static MsgServer::Message SkipByHashReply(const MsgServer::Message &request, const char *type, Json::object payload) {
    auto reply = request;
    reply.type = type;
    payload["request_id"] = request.inPayload.count("request_id")
            ? request.inPayload.at("request_id")
            : json11::Json("");
    reply.outPayload = payload;
    return reply;
}

/* FD-7658: SkipFileWhileProcessing's refusals, in words rather than as a code.
 *
 * Every other handler in this file answers with a CODE, and that stays -- a code is what a program
 * branches on and what survives translation. This one is different only because mdd-drive-ui prints
 * its `error` straight into the popup the operator is looking at, so the line read
 *
 *     File cannot be skipped:  (ALREADY_SCANNED)
 *
 * and FD-7658 asked for a sentence there without touching the UI.
 *
 * The code is still LOGGED, which is where a support engineer greps for it, so the machine-readable
 * half is not lost -- only the half that was being shown to the wrong audience.
 *
 * TWO THINGS THIS CANNOT DO, both because they live in mdd-drive-ui:
 *
 *  - Processing.jsx wraps `error` in brackets, after two spaces, so the line still reads
 *    "File cannot be skipped:  (File was processed)". Losing the brackets needs a change there.
 *  - These sentences are English inside C++ and there is no translation on this side, so a
 *    localised build shows them as they are. The UI has i18n keys for exactly this; answering here
 *    trades that away, which is the cost of keeping the UI unchanged. */
static constexpr const char *kSkipRefusedAlreadyScanned = "File was processed";
static constexpr const char *kSkipRefusedPartially = "Some of the files were already processed";
static constexpr const char *kSkipRefusedDisabled = "Skipping files is turned off in Scan Settings";
static constexpr const char *kSkipRefusedNoFile = "The request named no file";
static constexpr const char *kSkipRefusedBadHash = "The file's hash is not valid";

/* Answers one refusal: the sentence goes on the wire, the code goes in the log.
 *
 * `fault` picks the level, and the distinction is worth keeping: a request that could not be
 * honoured at all is a fault, while a file that finished between the operator's last tick and their
 * click is a race nobody did anything wrong in. */
static void SendSkipFileRefusal(const MsgServer::Message &request, const char *code,
        const char *sentence, bool fault) {
    const auto line = simple_format("[SkipFileWhileProcessing] refused: %", code);
    if (fault) {
        alwaysLogAsError(line, 0, {});
    } else {
        alwaysLogAsInfo(line, 0, {});
    }
    SkipByHashReply(request, "SkipFileWhileProcessing",
            Json::object{ { "ok", false }, { "error", sentence } })
            .Send();
}

static void SendSkipByHashError(const MsgServer::Message &request, const char *type, const std::string &error) {
    alwaysLogAsError(simple_format("[%] %", type, error), 0, {});
    SkipByHashReply(request, type, Json::object{ { "ok", false }, { "error", error } }).Send();
}

/* FD-7627 -- CENTRAL MANAGEMENT OWNS THE LIST, SO THIS END STOPS WRITING TO IT.
 *
 * The list is published to CM once, at enrollment, and from then on CM serves it back and the
 * device MIRRORS what it is served. A row written locally after that is therefore a row CM does
 * not have, and the next mirror deletes it -- silently, at the next poll, with the operator having
 * been told the add succeeded.
 *
 * Refusing is the honest half of that. The other half is the UI not offering the controls at all;
 * this stays as the backstop, because the websocket is reachable whether or not a button is drawn.
 *
 * It is also what keeps the mirror simple. If local writes were allowed to survive, the device
 * would have to tell "CM never had this row" apart from "CM had it and deleted it" -- which needs
 * provenance on every row, which needs a schema version the installed base would have to migrate
 * through. Read-only while managed removes the question instead of answering it.
 *
 * Ownership, not the live connection status (CentralManagementOwnsConfiguration, the predicate every
 * local write of OCM-owned configuration is judged by): a drive whose CM is unreachable is still a
 * managed drive, and letting the list be edited whenever the network drops is how the two copies
 * diverge. */
static bool RefuseSkipByHashEditWhenManaged(
        const MsgServer::Message &request, const char *type, const std::string &error) {
    if (!mdd::ocm::CentralManagementOwnsConfiguration()) {
        return false;
    }
    SendSkipByHashError(request, type, error);
    return true;
}

/* The code the three code-speaking handlers answer with; AddSkipByHash answers with the sentence
 * above. The split is the established one -- see SkipByHashRefusal. */
constexpr const char *kManagedByCmCode = mdd::ocm::kManagedByCentralManagementCode;

/* FD-5536: the only digest a NEW row may be keyed on.
 *
 * mdproxy matches this list before a file is uploaded (SkipByHashLookup), and to keep that check
 * free it uses the sha256 the scanner already computes for every file -- an md5 or sha1 row would
 * need a second and third full read of every file on the drive. Since the list stopped being pushed
 * to MD Core, nothing else covers those rows either, so accepting one would write a row that
 * matches nothing and says so nowhere.
 *
 * Rows already in the table under another type are NOT touched: they still read back, still show in
 * the dialog and can still be removed. Hiding a row the operator then cannot delete would be worse
 * than showing one that no longer matches. Nor is the schema's CHECK narrowed, for the same reason
 * -- it still has to accept what is already stored. */
static bool IsSupportedSkipByHashType(const std::string &hash_type) {
    /* FD-5537 taught mdproxy to match sha1 as well, so the sha256-only rule FD-5536 introduced is
     * obsolete -- and the UI's field accepts both (HASH_LENGTHS in hashInput.js). md5 stays out:
     * mdproxy never matches it, so a row would do nothing, and the field refuses it too. */
    return hash_type == "sha256" || hash_type == "sha1";
}

/* FD-7632: what a skipped file is reported as, and it is NOT per row.
 *
 * The Scan Results setting "Operator Skipped Files" -- the tick box that says whether they count
 * toward an Unsafe Device verdict -- is the whole rule: ticked means a matching file is reported
 * BLOCKED (unsafe), unticked means ALLOWED (safe). The Skip by Hash UI has no per-row control and
 * never sends one, because there is nothing per-row to decide: every entry on this list is there
 * because an operator put it there, so one policy covers all of them.
 *
 * Read live, once per scan, not frozen into the row when it was added. The tick box is presented as
 * a policy, so changing it has to change how the list is reported -- an operator who unticks it and
 * still sees files reported blocked would be right to call that broken. mdproxy is handed the answer
 * in the job payload and applies it to every match; see SetCoreAndMdproxy.
 *
 * The `action` column is written with the same value, so a row is never inconsistent with the policy
 * that was in force when it was created -- which is what a support package needs in order to explain
 * an old report. Nothing READS it any more: the live setting governs.
 */
static std::string SkipByHashActionFromSettings(const json11::Json &settings) {
    return settings["scan_results_settings"]["operator_skipped_files"].bool_value()
            ? HashListDatabase::kActionUnsafe
            : HashListDatabase::kActionSafe;
}

/* FD-5531: the two counts the Preferences card shows, and nothing else.
 *
 * Its own message rather than a GetSkipByHashList with limit 0: the card is drawn every time the
 * Preferences tab opens, and it needs no rows at all. */
void GetSkipByHashCounts(MsgServer::Message message) {
    auto [ok, counts] = HashListDatabase::Instance().CountByAction();
    if (!ok) {
        return SendSkipByHashError(message, "GetSkipByHashCounts", "READ_FAILED");
    }
    SkipByHashReply(message, "GetSkipByHashCounts",
            Json::object{ { "ok", true },
                    { "safe", static_cast<double>(counts.safe) },
                    { "unsafe", static_cast<double>(counts.unsafe) } })
            .Send();
}

/* FD-5531: the whole list in one read, for the Skip by Hash dialog.
 *
 * The dialog edits a snapshot and commits it on Save, so it needs every row up front rather than a
 * page. That is only possible while the list is small, which in the field it is -- but the list is
 * specified to reach 5,000,000 rows, so the read is refused past HashListDatabase's cap and the
 * reply says so with `too_large`. That is not an error: the UI falls back to the paged reads
 * GetSkipByHashList already serves, and `total` tells it how many rows it is dealing with.
 *
 * Rows carry their action, so the dialog can split them into its two groups without a second read. */
void GetSkipByHashSnapshot(MsgServer::Message message) {
    auto &hash_list = HashListDatabase::Instance();

    auto [count_ok, total] = hash_list.Count("");
    if (!count_ok) {
        return SendSkipByHashError(message, "GetSkipByHashSnapshot", "READ_FAILED");
    }

    auto [ok, entries] = hash_list.Snapshot();
    if (!ok) {
        if (total > HashListDatabase::kSnapshotMaxEntries) {
            alwaysLogAsInfo(simple_format("[GetSkipByHashSnapshot] % rows is past the snapshot cap, UI must page", static_cast<int>(total)), 0, {});
            SkipByHashReply(message, "GetSkipByHashSnapshot",
                    Json::object{ { "ok", true }, { "too_large", true },
                            { "total", static_cast<double>(total) },
                            { "rows", Json::array{} } })
                    .Send();
            return;
        }
        return SendSkipByHashError(message, "GetSkipByHashSnapshot", "READ_FAILED");
    }

    Json::array rows;
    rows.reserve(entries.size());
    for (const auto &entry : entries) {
        rows.push_back(SkipByHashRow(entry));
    }

    alwaysLogAsInfo(simple_format("[GetSkipByHashSnapshot] returning % rows", static_cast<int>(rows.size())), 0, {});
    SkipByHashReply(message, "GetSkipByHashSnapshot",
            Json::object{ { "ok", true }, { "too_large", false },
                    { "total", static_cast<double>(total) }, { "rows", rows } })
            .Send();
}

/* FD-5531: commit one dialog's worth of edits -- what Save does.
 *
 * Takes the deltas, not the snapshot: `add` is the rows the operator entered, `remove` is the ids
 * they ticked. Sending the whole snapshot back would silently delete anything that appeared while
 * the dialog was open -- a scan's auto-skip, a report's "skip for future scans", another session --
 * because those rows were not in it. Deltas cannot do that.
 *
 * The ids are the same `hash_type:hash` strings GetSkipByHashSnapshot handed out, so the UI never
 * has to know how a row is keyed.
 *
 * One transaction: a half-applied Save would leave the operator looking at a list that is neither
 * what they had nor what they asked for. The ceiling is checked against what the list would BECOME,
 * so a Save that both removes and adds is not refused for a limit it does not actually cross. */
void SaveSkipByHashList(MsgServer::Message message) {
    if (RefuseSkipByHashEditWhenManaged(message, "SaveSkipByHashList", kManagedByCmCode)) {
        return;
    }

    auto &hash_list = HashListDatabase::Instance();

    std::vector<std::pair<std::string, std::string>> to_remove;
    for (const auto &id : message.inPayload["remove"].array_items()) {
        const auto value = id.string_value();
        const auto colon = value.find(':');
        if (colon == std::string::npos || colon == 0 || colon + 1 >= value.size()) {
            return SendSkipByHashError(message, "SaveSkipByHashList", "INVALID_REQUEST");
        }
        to_remove.emplace_back(value.substr(0, colon), value.substr(colon + 1));
    }

    std::vector<HashListDatabase::Entry> to_add;
    for (const auto &row : message.inPayload["add"].array_items()) {
        HashListDatabase::Entry entry;
        entry.hash = row["hash"].string_value();
        entry.hash_type = Utils::hash_type_for_hash(entry.hash);
        if (entry.hash_type.empty()) {
            return SendSkipByHashError(message, "SaveSkipByHashList", "INVALID_HASH");
        }
        /* FD-5536: refuses the whole Save, unlike AddSkipByHash which reports per entry. This path
           is transactional by design -- a partly applied Save leaves the operator looking at a list
           that is neither what they had nor what they asked for -- so one unusable row stops it. */
        if (!IsSupportedSkipByHashType(entry.hash_type)) {
            return SendSkipByHashError(message, "SaveSkipByHashList", "UNSUPPORTED_HASH_TYPE");
        }
        entry.file_name = row["file_name"].string_value();
        entry.reason = row["reason"].string_value();
        if (entry.reason.size() > 255) {
            entry.reason.resize(255); // hash_list rejects anything longer
        }
        entry.action = SkipByHashActionFromSettings(MdSettingsProxy::Instance().Settings());
        to_add.push_back(std::move(entry));
    }

    auto [count_ok, total] = hash_list.Count("");
    if (!count_ok) {
        return SendSkipByHashError(message, "SaveSkipByHashList", "READ_FAILED");
    }
    /* An upper bound, not the exact figure: an `add` that overwrites an existing row does not grow
     * the list, and a `remove` of a row that is already gone does not shrink it. Erring high is the
     * safe direction -- it can refuse a Save that would have just fitted, which is recoverable,
     * whereas erring low would let the list past a ceiling the rest of the system relies on. */
    const int64_t projected = total - static_cast<int64_t>(to_remove.size()) + static_cast<int64_t>(to_add.size());
    if (projected > kSkipByHashMaxEntries) {
        return SendSkipByHashError(message, "SaveSkipByHashList", "LIMIT_REACHED");
    }

    if (!hash_list.ApplyBatch(to_add, to_remove)) {
        return SendSkipByHashError(message, "SaveSkipByHashList", "WRITE_FAILED");
    }

    auto [counts_ok, counts] = hash_list.CountByAction();
    alwaysLogAsInfo(simple_format("[SaveSkipByHashList] added=%, removed=%, now safe=%, unsafe=%",
                            static_cast<int>(to_add.size()), static_cast<int>(to_remove.size()),
                            static_cast<int>(counts.safe), static_cast<int>(counts.unsafe)),
            0, {});

    /* The new counts ride back on the reply so the Preferences card behind the dialog updates
     * without a second round trip. `counts_ok` false only costs the card its refresh -- the Save
     * itself has already landed, so it is not reported as a failure. */
    SkipByHashReply(message, "SaveSkipByHashList",
            Json::object{ { "ok", true },
                    { "safe", static_cast<double>(counts_ok ? counts.safe : 0) },
                    { "unsafe", static_cast<double>(counts_ok ? counts.unsafe : 0) } })
            .Send();
}

/* Deliberately NOT wrapped in RequestController, unlike the neighbouring handlers.
 *
 * RequestController::Exec drops a call outright when one is already running -- it logs and returns
 * without answering. MsgServer dispatches every message on its own thread, and the UI keeps 1 to 3
 * of these in flight at once: one scroll jump alone sends two GetSkipByHashList pages together. A
 * dropped call sends no response, so the request_id it is waiting on never settles and the tab hangs
 * until its 15 s timeout and shows a load error. These are correlated request/response messages, so
 * concurrency is the normal case rather than something to serialize away.
 *
 * Safe to run concurrently: HashListDatabase guards every method with its own mutex, and ReportModel
 * holds _m_selected / _m_selected_paths for the selection reads. */
// FD-7551 section 2: read one page of the filtered list.
void GetSkipByHashList_caller(MsgServer::Message message) {
    const auto search = message.inPayload["search"].string_value();
    const auto offset = static_cast<int64_t>(message.inPayload["offset"].number_value());
    /* "BE must honour whatever arrives" -- no clamping to the UI's usual 100. */
    const auto limit = static_cast<int64_t>(message.inPayload["limit"].number_value());

    auto &hash_list = HashListDatabase::Instance();
    auto [count_ok, total] = hash_list.Count(search);
    if (!count_ok) {
        return SendSkipByHashError(message, "GetSkipByHashList", "READ_FAILED");
    }
    auto [page_ok, entries] = hash_list.Page(search, offset, limit);
    if (!page_ok) {
        return SendSkipByHashError(message, "GetSkipByHashList", "READ_FAILED");
    }

    Json::array rows;
    rows.reserve(entries.size());
    for (const auto &entry : entries) {
        rows.push_back(SkipByHashRow(entry));
    }

    alwaysLogAsInfo(simple_format("[GetSkipByHashList] search='%', offset=%, limit=%, total=%, rows=%",
                            search, static_cast<double>(offset), static_cast<double>(limit),
                            static_cast<double>(total), static_cast<int>(rows.size())),
            0, {});

    SkipByHashReply(message, "GetSkipByHashList",
            Json::object{
                    { "ok", true },
                    /* Count matching `search`, NOT the table size -- the UI sizes its scrollbar and
                       its "Total" label from this. */
                    { "total", static_cast<double>(total) },
                    { "rows", rows },
            })
            .Send();
}

void GetSkipByHashList(MsgServer::Message message) {
    GetSkipByHashList_caller(message);
}

// FD-7551 section 3: add one or more entries. The payload is always a list, even for a single hash.
void AddSkipByHash_caller(MsgServer::Message message) {
    if (RefuseSkipByHashEditWhenManaged(message, "AddSkipByHash", SkipByHashRefusal::kManagedByCm)) {
        return;
    }

    const auto files = message.inPayload["files"].array_items();
    if (files.empty()) {
        return SendSkipByHashError(message, "AddSkipByHash", SkipByHashRefusal::kNoFiles);
    }

    auto &hash_list = HashListDatabase::Instance();
    auto [count_ok, total] = hash_list.Count("");
    if (!count_ok) {
        return SendSkipByHashError(message, "AddSkipByHash", SkipByHashRefusal::kReadFailed);
    }

    Json::array results;
    bool all_ok = true;
    for (const auto &file : files) {
        const auto hash = file["hash"].string_value();
        const auto hash_type = Utils::hash_type_for_hash(hash);

        Json::object entry_result{ { "hash", hash } };
        if (hash_type.empty()) {
            entry_result["ok"] = false;
            entry_result["error"] = SkipByHashRefusal::kInvalidHash;
            all_ok = false;
            results.push_back(entry_result);
            continue;
        }
        /* FD-5536: its own sentence rather than the malformed-hash one, because the hash is
           perfectly valid -- it is the wrong KIND, and that is what the operator has to be told. */
        if (!IsSupportedSkipByHashType(hash_type)) {
            entry_result["ok"] = false;
            entry_result["error"] = SkipByHashRefusal::kUnsupportedHashType;
            all_ok = false;
            results.push_back(entry_result);
            continue;
        }

        /* Whether this overwrites decides both the UI's wording and whether the row counts against
           the ceiling -- an overwrite does not grow the list. */
        auto [exists_ok, exists] = hash_list.Exists(hash_type, hash);
        if (!exists_ok) {
            /* FD-7662: the READ sentence, not the write one -- nothing has been written at this
               point, and a reply that says otherwise sends the operator looking at the wrong
               thing. */
            entry_result["ok"] = false;
            entry_result["error"] = SkipByHashRefusal::kReadFailed;
            all_ok = false;
            results.push_back(entry_result);
            continue;
        }

        /* Ceiling evaluated per entry: a batch that crosses it partly succeeds rather than rolling
           back, so entries before the limit still land. */
        if (!exists && total >= kSkipByHashMaxEntries) {
            entry_result["ok"] = false;
            entry_result["error"] = SkipByHashRefusal::LimitReached();
            all_ok = false;
            results.push_back(entry_result);
            continue;
        }

        /* FD-7662: the store's own account of the failure rather than one flat "could not save".
           A full disk, a database another process is holding and an entry the schema refused are
           three different things to be told, and this reply is the operator's only account of any
           of them -- the SQLite message itself goes to the log, which they are not reading. */
        const auto write_error = hash_list.UpsertOrError(hash_type, hash, file["reason"].string_value(),
                HashListDatabase::kSourceUi,
                SkipByHashActionFromSettings(MdSettingsProxy::Instance().Settings()),
                file["file_name"].string_value());
        if (write_error.empty()) {
            entry_result["ok"] = true;
            entry_result["overwritten"] = exists;
            if (!exists) {
                ++total;
            }
        } else {
            entry_result["ok"] = false;
            entry_result["error"] = SkipByHashRefusal::ForWriteError(write_error);
            all_ok = false;
        }
        results.push_back(entry_result);
    }

    alwaysLogAsInfo(simple_format("[AddSkipByHash] files=%, ok=%, total=%",
                            static_cast<int>(files.size()), all_ok, static_cast<double>(total)),
            0, {});

    SkipByHashReply(message, "AddSkipByHash",
            Json::object{
                    { "ok", all_ok },
                    { "results", results },
                    { "total", static_cast<double>(total) },
            })
            .Send();
}

void AddSkipByHash(MsgServer::Message message) {
    AddSkipByHash_caller(message);
}

/* FD-7551 section 5: read the report's current selection, one page at a time.
 *
 * Backs the "Skip for future scans" confirm modal, which lists the files about to be skipped before
 * the operator commits. That list can be the entire report -- thousands of files, or a select-all the
 * UI never paged through -- so it is read from here rather than assembled client-side, exactly like
 * the skip list itself.
 *
 * Three requirements from the contract, all load-bearing:
 *   - READ-ONLY. It must not disturb the selection; the operator can still cancel the modal.
 *   - STABLE ORDER across requests, or the modal shows some files twice and hides others. Sorted by
 *     path here: GetSelectedPath()'s select-all branch is a SELECT with no ORDER BY, so its order is
 *     not guaranteed to repeat.
 *   - `total` is the SELECTION size, not the report size -- the modal sizes its scrollbar from it.
 *     Taken from the same resolved list the rows come from, so the two can never disagree.
 */
void GetSelectedFilesList_caller(MsgServer::Message message) {
    const auto uuid = message.inPayload["uuid"].string_value();
    const auto offset = static_cast<int64_t>(message.inPayload["offset"].number_value());
    const auto limit = static_cast<int64_t>(message.inPayload["limit"].number_value());

    auto report = ReportManager::Instance().CurrentReport();
    if (nullptr == report) {
        return SendSkipByHashError(message, "GetSelectedFilesList", "NO_REPORT_SELECTED");
    }
    if (!uuid.empty() && report->GetUUID() != uuid && report->GetSelectedReportName() != uuid) {
        return SendSkipByHashError(message, "GetSelectedFilesList", "REPORT_NOT_SELECTED");
    }

    auto selected = report->GetSelectedPath();
    std::vector<std::string> paths(selected.begin(), selected.end());
    std::sort(paths.begin(), paths.end());

    Json::array rows;
    const auto [first, last] = Utils::page_window(static_cast<int64_t>(paths.size()), offset, limit);
    for (int64_t i = first; i < last; ++i) {
        const auto &file_path = paths[static_cast<size_t>(i)];
        const auto detail = report->GetFileResultDetail(file_path);

        /* The report row already carries name and size; fall back to the path itself so a file the
           report has no row for still lists rather than showing a blank line. */
        auto file_name = detail["file_name"].string_value();
        if (file_name.empty()) {
            file_name = fs::path(file_path).filename().string();
        }
        Json::object row{
            { "file_name", file_name },
            { "file_path", file_path },
            { "file_size", detail["file_size"].number_value() },
        };
        // Optional: the modal's "Report Location" column prefers it and falls back to file_path.
        const auto label = report->GetLabelPathByFile(file_path);
        if (!label.empty() && label != file_path) {
            row["path_label"] = label;
        }
        rows.push_back(row);
    }

    alwaysLogAsInfo(simple_format("[GetSelectedFilesList] report=%, total=%, offset=%, limit=%, rows=%",
                            report->GetSelectedReportName(), static_cast<int>(paths.size()),
                            static_cast<double>(offset), static_cast<double>(limit), static_cast<int>(rows.size())),
            0, {});

    SkipByHashReply(message, "GetSelectedFilesList",
            Json::object{
                    { "ok", true },
                    { "total", static_cast<double>(paths.size()) },
                    { "rows", rows },
            })
            .Send();
}

void GetSelectedFilesList(MsgServer::Message message) {
    GetSelectedFilesList_caller(message);
}

/* FD-7551 section 4 (FD-7577's feature): skip the report's current selection on future scans.
 *
 * The payload names the report and nothing else -- the UI cannot build a hash list here, because the
 * report rows carry no hash and the selection lives on this side (AddSelectedPath / SelectAll).
 * GetSelectedPath() already resolves the explicit, select-all and select-all-minus-exceptions cases.
 *
 * There is deliberately no `type` in the payload, and none is needed: ReportModel keeps a single
 * _selected_container per report and SetTypePrefixHash overwrites its `type` in place, so a report
 * has exactly one selection and the uuid identifies it unambiguously.
 *
 * Idempotent by contract: re-sending must not duplicate anything, and `added: 0, existing: 12` is a
 * success. That is why each hash is probed before the write -- Upsert alone would overwrite and
 * report every re-add as new. */
void AddSkipByHashFromReport_caller(MsgServer::Message message) {
    if (RefuseSkipByHashEditWhenManaged(message, "AddSkipByHashFromReport", SkipByHashRefusal::kManagedByCm)) {
        return;
    }

    const auto uuid = message.inPayload["uuid"].string_value();

    auto report = ReportManager::Instance().CurrentReport(); // shared_ptr<ReportModel>
    if (nullptr == report) {
        return SendSkipByHashError(message, "AddSkipByHashFromReport", "NO_REPORT_SELECTED");
    }
    /* The selection lives on whichever report is currently open. If the UI names a different one we
       would be skipping files the operator never selected, so refuse rather than guess. */
    if (!uuid.empty() && report->GetUUID() != uuid && report->GetSelectedReportName() != uuid) {
        return SendSkipByHashError(message, "AddSkipByHashFromReport", "REPORT_NOT_SELECTED");
    }

    const auto reportName = report->GetSelectedReportName();
    const auto selected = report->GetSelectedPath();
    /* Free text the operator typed into the confirm modal. Optional -- see its use below. */
    const auto operator_reason = message.inPayload["reason"].string_value();

    auto &hash_list = HashListDatabase::Instance();
    auto [count_ok, total] = hash_list.Count("");
    if (!count_ok) {
        return SendSkipByHashError(message, "AddSkipByHashFromReport", "READ_FAILED");
    }

    int added = 0; // hashes new to the list
    int existing = 0; // selected files already on it
    int no_hash = 0; // selected but the report stored no usable digest
    int failed = 0; // the store rejected the write
    bool limit_reached = false;
    std::set<std::string> seen; // one content can be selected under several paths

    for (const auto &file_path : selected) {
        const auto detail = report->GetFileResultDetail(file_path);
        const auto sha256 = Utils::sha256_from_report_row(detail);
        if (!Utils::is_usable_sha256(sha256)) {
            ++no_hash;
            continue;
        }

        auto dedup_key = sha256;
        std::transform(dedup_key.begin(), dedup_key.end(), dedup_key.begin(), ::tolower);
        if (!seen.insert(dedup_key).second) {
            continue;
        }

        auto [exists_ok, exists] = hash_list.Exists("sha256", sha256);
        if (!exists_ok) {
            ++failed;
            continue;
        }
        /* FD-7603: a hash already on the list is OVERWRITTEN, not left alone. The UI promises exactly
           that -- "Any duplicated hash will be overwritten by the new one with the new skip reason if
           any" -- and AddSkipByHash already behaved this way; this path did not, so re-skipping a
           file silently kept its old reason. Writing unconditionally also names a row that had no
           file_name (one added through the Add Hash modal, which has no name field).

           `existing` still counts it, per FD-7551: `added` means new to the list, and an overwrite
           does not grow it. */
        if (!exists && total >= kSkipByHashMaxEntries) {
            limit_reached = true; // write what fits, do not roll back what already landed
            break;
        }

        /* The operator's own words when the confirm modal supplied them -- stored verbatim, because
           it is what the settings tab shows back as skip_reason. The field is optional in the UI, so
           when it is blank fall back to something traceable rather than storing nothing. The verdict
           goes to the log either way, so allowlisting a file that was found infected always leaves a
           trace even when the operator typed a reason of their own. */
        auto reason = operator_reason.empty()
                ? simple_format("Skipped by user from report %; verdict at the time: %",
                          reportName, Utils::verdict_from_report_row(detail))
                : operator_reason;
        if (reason.size() > 255) {
            reason.resize(255); // hash_list rejects anything longer
        }
        if (detail["infected"].bool_value()) {
            alwaysLogAsInfo(simple_format("[AddSkipByHashFromReport] allowlisting a file reported infected: %", file_path), 0, {});
        }

        /* The report row is where a file name actually exists, so this is the path that populates
           the settings tab's File Name column and makes its search useful. */
        /* FD-5531: a report's "skip for future scans" is always `safe`. It means "do not look at
           this again", which is Core's whitelist -- and it is what these rows already were before
           the column existed. Marking them unsafe would turn a file the operator chose to allow
           into one reported as Blacklisted. */
        if (hash_list.Upsert("sha256", sha256, reason, HashListDatabase::kSourceUi,
                    HashListDatabase::kActionSafe, detail["file_name"].string_value())) {
            if (exists) {
                ++existing; // reason refreshed; the list did not grow
            } else {
                ++added;
                ++total;
            }
        } else {
            ++failed;
        }
    }

    alwaysLogAsInfo(simple_format("[AddSkipByHashFromReport] report=%, selected=%, added=%, existing=%, no_hash=%, failed=%",
                            reportName, static_cast<int>(selected.size()), added, existing, no_hash, failed),
            0, {});

    Json::object payload{
        { "ok", failed == 0 },
        { "added", static_cast<double>(added) },
        { "existing", static_cast<double>(existing) },
        { "total", static_cast<double>(total) },
    };
    if (limit_reached) {
        payload["error"] = "LIMIT_REACHED";
    } else if (failed > 0) {
        payload["error"] = "WRITE_FAILED";
    }
    /* Not in the contract, but the UI would otherwise report "0 added" with no explanation when the
       report holds no usable digests -- which is exactly how this feature first looked broken. */
    if (no_hash > 0) {
        payload["no_hash"] = static_cast<double>(no_hash);
    }
    SkipByHashReply(message, "AddSkipByHashFromReport", payload).Send();
}

/* FD-5530: the fixed set of reasons the Skip dialog offers, and whether the feature is on at all.
 *
 * Checked here rather than trusted from the request. The UI builds its dropdown from these same
 * settings, so in normal use the reason always matches -- but the socket is reachable by anything,
 * and a skip reason is written verbatim into a scan report that is later signed and synced to
 * Fusion. Free text arriving from a client that decided not to use the dropdown would make the
 * report say whatever that client wanted it to say. */
static bool IsOperatorSkipEnabled(const json11::Json &settings) {
    return settings["scan"]["operator_skip_files"].bool_value();
}

static bool IsConfiguredSkipReason(const json11::Json &settings, const std::string &reason) {
    for (const auto &configured : settings["scan"]["operator_skip_reasons"].array_items()) {
        const auto value = configured.string_value();
        if (!value.empty() && value == reason) {
            return true;
        }
    }
    return false;
}

/* Skip one or more files that are holding the scan up, without giving up on the scan.
 *
 * The operator picks the file out of the live in-progress list (the `InprogressFiles` message,
 * which carries elapsed_seconds so a slow file is identifiable), picks a reason from the
 * configured set, confirms, and this runs: mdproxy stops waiting on the file and asks MD Core to
 * cancel its data id, and the file is reported in THIS scan as skipped, carrying the operator's
 * reason -- never as clean; see FileScanWorker::SetOperatorSkippedResult.
 *
 * That is the whole of it. Nothing is stored and no later scan is affected: the same file met
 * again on the next scan is scanned again. Whether these files make the device Unsafe is a
 * separate, explicit choice -- scan_results_settings.operator_skipped_files.
 *
 * `file_paths` is an array so one confirmation can cover a selection; the reply counts what
 * happened rather than reporting per file, because the dialog states one outcome for the whole
 * action. A path that is no longer in flight is counted under `not_found`, not as a failure: it
 * finished on its own between the list being drawn and the click, and it keeps its real verdict.
 *
 * Not wrapped in RequestController, for the same reason as the skip-by-hash handlers above: this
 * is a correlated request/response and a dropped call would leave the UI waiting on a request_id
 * that never settles -- which is also why it answers through SkipByHashReply despite not being a
 * skip-by-hash message: that helper's whole job is echoing request_id back, and it is generic. */
void SkipFileScan(MsgServer::Message message) {
    const auto settings = MdSettingsProxy::Instance().Settings();

    if (!IsOperatorSkipEnabled(settings)) {
        /* Turned off in Scan Settings since the dialog was drawn, or never on. Refused rather than
         * honoured: the setting is the authorisation for weakening a scan. */
        return SendSkipByHashError(message, "SkipFileScan", "DISABLED");
    }

    auto paths = message.inPayload["file_paths"].array_items();
    const auto reason = message.inPayload["reason"].string_value();

    if (paths.empty() || !IsConfiguredSkipReason(settings, reason)) {
        return SendSkipByHashError(message, "SkipFileScan", "INVALID_REQUEST");
    }

    // FD-8925: no scan session yet (none since mdd started): nothing is in flight, so every path is not_found.
    auto *const scan = CurrentScan();
    int skipped = 0;
    int not_found = 0;
    for (const auto &entry : paths) {
        const auto file_path = entry.string_value();
        if (file_path.empty() || scan == nullptr) {
            ++not_found;
            continue;
        }
        const auto result = scan->SkipFile(file_path, reason);
        if (result["skipped"].bool_value()) {
            ++skipped;
        } else {
            ++not_found;
        }
    }

    alwaysLogAsInfo(simple_format("[SkipFileScan] requested=%, skipped=%, not_found=%, reason='%'",
                            static_cast<int>(paths.size()), skipped, not_found, reason),
            0, {});

    SkipByHashReply(message, "SkipFileScan",
            Json::object{ { "ok", true },
                    { "skipped", static_cast<double>(skipped) },
                    { "not_found", static_cast<double>(not_found) } })
            .Send();
}

/* FD-7632: stop scanning one file, at the operator's request. The Skip action in the processing
 * list.
 *
 *   in   { request_id, files: [{ file_name, hash, reason }] }
 *   out  { request_id, ok, error? }
 *
 * IT DOES NOT ADD ANYTHING TO THE SKIP BY HASH LIST. That was the first version of this handler and
 * it was wrong: skipping a file mid-scan is a decision about THIS scan -- the file is taking too
 * long, or the operator does not want to wait for it -- and turning that into a permanent list entry
 * would silently change how the same content is treated on every later scan, without the operator
 * having asked for that. The list is filled by hand, in the Skip by Hash dialog, and only there.
 *
 * Addressed by HASH rather than path, because that is what the in-progress row carries and therefore
 * what the UI has (ParsingInprogressTask reads it out of Core's partial result).
 * ScanSession::SkipFileByHash turns it back into the file.
 *
 * A file that is no longer in flight is not a failure: it finished between the list the operator was
 * looking at and their click, and it keeps its real verdict. `ok` still comes back true -- there is
 * nothing for them to retry or fix -- and the count goes to the log.
 *
 * Not wrapped in RequestController, like its neighbours: this is a correlated request/response and a
 * dropped call would leave the UI waiting on a request_id that never settles. */
void SkipFileWhileProcessing(MsgServer::Message message) {
    const auto settings = MdSettingsProxy::Instance().Settings();
    if (!IsOperatorSkipEnabled(settings)) {
        // The setting is the authorisation for weakening a scan; a request arriving after it was
        // turned off is refused rather than honoured.
        return SendSkipFileRefusal(message, "DISABLED", kSkipRefusedDisabled, true);
    }

    const auto files = message.inPayload["files"].array_items();
    if (files.empty()) {
        return SendSkipFileRefusal(message, "INVALID_REQUEST", kSkipRefusedNoFile, true);
    }

    // FD-8925: no scan session yet (none since mdd started): nothing is in flight, so every file is not_found.
    auto *const scan = CurrentScan();
    int stopped = 0;
    int not_found = 0;
    for (const auto &file : files) {
        const auto hash = file["hash"].string_value();
        /* Still validated, even though nothing is stored: the hash is how the in-progress file is
         * found, so a malformed one is a request that cannot be carried out -- better said than
         * silently answered as "that file is no longer being scanned". */
        if (Utils::hash_type_for_hash(hash).empty()) {
            return SendSkipFileRefusal(message, "INVALID_HASH", kSkipRefusedBadHash, true);
        }

        auto reason = file["reason"].string_value();
        if (reason.size() > 255) {
            reason.resize(255); // the reason is printed in the report; keep it to one column's worth
        }

        if (scan != nullptr && scan->SkipFileByHash(hash, reason)["skipped"].bool_value()) {
            ++stopped;
        } else {
            ++not_found;
        }
    }

    alwaysLogAsInfo(simple_format("[SkipFileWhileProcessing] requested=%, stopped=%, not_found=%",
                            static_cast<int>(files.size()), stopped, not_found),
            0, {});

    /* A file that was not stopped is answered as a failure, not as a success.
     *
     * `not_found` is the file finishing between the tick the operator was looking at and their
     * click -- a race the UI cannot close on its own, since it guards on the last progress it was
     * sent and scanning does not pause while the modal is open. Answering ok:true there told the
     * operator "Stopped scanning this file" about a file that had already finished and kept its
     * real verdict, which is the one thing this reply must never say.
     *
     * ALREADY_SCANNED covers every way a hash fails to resolve to something in flight -- finished,
     * never in flight, or the whole scan already over (ScanSession::SkipFile) -- because they are
     * one sentence to the operator: that file is no longer being scanned. PARTIALLY_SKIPPED exists
     * only because `files` is a list; today the UI sends one at a time, and a mixed batch must not
     * be reported by whichever half reads better. Both carry the counts, so a caller that does send
     * a batch can say how it split.
     *
     * Logged as info rather than through SendSkipByHashError: SkipFileByHash has already recorded
     * the miss, and losing this race is routine -- it is not a fault for someone to find in a log. */
    Json::object reply{ { "ok", not_found == 0 },
        { "stopped", static_cast<double>(stopped) },
        { "not_found", static_cast<double>(not_found) } };
    if (not_found > 0) {
        /* The code in the log, the sentence on the wire -- see SendSkipFileRefusal. Not routed
         * through it, because this reply also carries the counts. */
        const char *code = stopped == 0 ? "ALREADY_SCANNED" : "PARTIALLY_SKIPPED";
        alwaysLogAsInfo(simple_format("[SkipFileWhileProcessing] refused: %", code), 0, {});
        reply["error"] = stopped == 0 ? kSkipRefusedAlreadyScanned : kSkipRefusedPartially;
    }
    SkipByHashReply(message, "SkipFileWhileProcessing", reply).Send();
}

std::string PercentEncodedArchivePassword(const SecretText &password); // SettingApi_impl.h

/* FD-8951: the operator's answer to an archive password prompt of the scan in progress (ArchivePasswordRequests).
 *
 *   in   { request_id, action: "open" | "skip" | "skip_all", archivePassword (open only), remember (open only) }
 *   out  { request_id, ok, answered, error? }
 *
 * Open sends that one file to MD Core again with the password, which this request alone holds: it is lifted out of the
 * frame (MsgServer kPayloadSecretMembers), handed to mdproxy for that file's new scan and kept nowhere, and no log line
 * names it. `answered` is false, with ok true, when the prompt is not waiting any more (answered from another screen, or
 * the scan ended): nothing for the operator to fix. Not wrapped in RequestController, like SkipFileScan: a correlated
 * request/response. */
void AnswerArchivePassword(MsgServer::Message message) {
    const auto password = std::move(message.archivePassword);
    const auto request_id = message.inPayload["request_id"].string_value();
    const auto action = message.inPayload["action"].string_value();
    const auto problem = mdd::archive_password_answer::Problem(message.inPayload, password.get());
    const bool remember = mdd::archive_password_answer::Remembers(message.inPayload);
    if (!problem.empty()) {
        return SendSkipByHashError(message, "AnswerArchivePassword", problem);
    }
    auto *const scan = CurrentScan();
    const auto reply = scan == nullptr
            ? json11::Json(json11::Json::object{ { "answered", false } })
            : scan->AnswerArchivePassword(request_id, action, action == "open" ? PercentEncodedArchivePassword(*password) : "",
                      remember);
    const bool answered = reply["answered"].bool_value();
    alwaysLogAsInfo(simple_format("[AnswerArchivePassword] request_id=%, action=%, remember=%, answered=%", request_id, action,
                            remember, answered),
            0, {});
    SkipByHashReply(message, "AnswerArchivePassword", Json::object{ { "ok", true }, { "answered", answered } }).Send();
}

void AddSkipByHashFromReport(MsgServer::Message message) {
    AddSkipByHashFromReport_caller(message);
}

/* FD-7551 section 5: delete a selection. Two shapes, both required:
 *   (a) explicit  { hashes: [...] }
 *   (b) select-all { select_all: true, search, excluded_hashes: [...] }
 * (b) exists because "select all" over millions of rows must not travel as millions of hashes. It
 * resolves through the same search predicate as GetSkipByHashList, so both sides agree on what
 * "all" meant -- otherwise the operator deletes rows they never saw. */
void DeleteSkipByHash_caller(MsgServer::Message message) {
    if (RefuseSkipByHashEditWhenManaged(message, "DeleteSkipByHash", kManagedByCmCode)) {
        return;
    }

    auto &hash_list = HashListDatabase::Instance();

    // The UI sends bare hashes; the algorithm comes from the length.
    auto to_pairs = [](const Json::array &hashes, std::vector<std::pair<std::string, std::string>> &out) {
        for (const auto &item : hashes) {
            const auto hash = item.string_value();
            const auto hash_type = Utils::hash_type_for_hash(hash);
            if (!hash_type.empty()) {
                out.emplace_back(hash_type, hash);
            }
        }
    };

    bool ok = false;
    int64_t deleted = 0;
    if (message.inPayload["select_all"].bool_value()) {
        std::vector<std::pair<std::string, std::string>> excluded;
        to_pairs(message.inPayload["excluded_hashes"].array_items(), excluded);
        std::tie(ok, deleted) = hash_list.DeleteMatching(message.inPayload["search"].string_value(), excluded);
    } else {
        std::vector<std::pair<std::string, std::string>> entries;
        to_pairs(message.inPayload["hashes"].array_items(), entries);
        if (entries.empty()) {
            return SendSkipByHashError(message, "DeleteSkipByHash", "NO_HASHES");
        }
        std::tie(ok, deleted) = hash_list.DeleteMany(entries);
    }

    if (!ok) {
        return SendSkipByHashError(message, "DeleteSkipByHash", "DELETE_FAILED");
    }

    auto [count_ok, total] = hash_list.Count("");
    Json::object payload{
        { "ok", true },
        { "deleted", static_cast<double>(deleted) },
    };
    if (count_ok) {
        payload["total"] = static_cast<double>(total);
    }
    alwaysLogAsInfo(simple_format("[DeleteSkipByHash] select_all=%, deleted=%",
                            message.inPayload["select_all"].bool_value(), static_cast<double>(deleted)),
            0, {});
    SkipByHashReply(message, "DeleteSkipByHash", payload).Send();
}

void DeleteSkipByHash(MsgServer::Message message) {
    DeleteSkipByHash_caller(message);
}

void SelectAll_caller(MsgServer::Message message) {
    alwaysLogAsInfo("SelectAll_caller", 0, {});
    const auto report = ReportManager::Instance().CurrentReport();
    if (!report) {
        return SendNoSelectedReport(message, "SelectAll");
    }
    report->SelectAll(message);
}

void SelectAll(MsgServer::Message message) {
    static RequestController<MsgServer::Message> controller(SelectAll_caller);
    controller.Exec(message);
}

void SelectReportPaging_caller(MsgServer::Message message) {
    alwaysLogAsInfo("SelectReportPaging_caller", 0, {});
    const auto selectedName = message.inPayload["uuid"].string_value();
    const auto type = static_cast<DatabaseModel::FileSection>(message.inPayload["type"].int_value());
    const auto limit = message.inPayload["limit"].int_value();
    const auto prefix = message.inPayload["prefix"].string_value();
    std::string hash = "";
    if (!message.inPayload["hash"].is_null()) {
        hash = message.inPayload["hash"].string_value();
    }
    const auto clear_cache = message.inPayload["clear_cache"].bool_value();
    const auto page = message.inPayload["page_number"].int_value();
    const auto offset = limit * (page - 1);
    bool can_select_all = true;
    // FD-9135: one report, held for the whole page: another request opening or closing a report meanwhile
    // used to unmount it between two queries.
    auto report = ReportManager::Instance().SelectAndHoldReport(selectedName);
    if (!report) {
        WarningNotification(simple_format("Report % is corrupted!", selectedName)).Action();
        message.outPayload["files"] = json11::Json::array{};
        message.outPayload["uuid"] = selectedName;
        message.Send();
        return;
    }

    if (clear_cache) { /* switch tab || new search -> change type */
        report->ClearReportCache();
        report->SetTypePrefixHash(prefix, hash, type);
    }
    auto uuid = report->GetUUID();
    message.outPayload["uuid"] = selectedName;
    if (type == DatabaseModel::FileSection::CLEAN) {
        auto clean_file_map = report->GetAllCleanFilesDetail(uuid, limit, offset, prefix, hash).object_items();
        json11::Json::array clean_file_vector;
        for (const auto &[file_path_hash, file_object] : clean_file_map) {
            clean_file_vector.push_back(file_object.object_items());
        }
        message.outPayload["files"] = clean_file_vector;
        if (limit > 0) {
            auto page_total = ((double)report->CleanFilesTotal(prefix, hash) / (double)limit);
            message.outPayload["page_total"] = std::ceil(page_total);
        }
    } else if (type == DatabaseModel::FileSection::INTEGRITY) {
        can_select_all = false;
        double total_file = 0;
        auto integrity_file_vector = report->GetDataIntegrityFilesDetail(uuid, total_file, limit, offset, prefix).array_items();
        message.outPayload["files"] = integrity_file_vector;
        if (limit > 0) {
            auto page_total = (total_file / (double)limit);
            message.outPayload["page_total"] = std::ceil(page_total);
        }
    } else if (type == DatabaseModel::FileSection::BOOTSECTOR) {
        auto boot_sectors = report->BootSectorRows().array_items();
        message.outPayload["files"] = boot_sectors;
    } else {
        auto not_clean_file_map = report->GetAllBlockedFilesDetail(uuid, type, limit, offset, prefix, hash).object_items();
        {
            std::string action_id = "";
            auto deleted_files = report->GetAllDeletedFilesBrief(action_id).object_items();
            if (deleted_files.size() > 0) {
                for (const auto &[file_path_hash, file_path] : deleted_files) {
                    if (not_clean_file_map.find(file_path_hash) != not_clean_file_map.end()) {
                        auto iter_obj = not_clean_file_map[file_path_hash].object_items();
                        iter_obj["deleted"] = true;
                        iter_obj["checked"] = false;
                        not_clean_file_map[file_path_hash] = iter_obj;
                    }
                }
            }
        }
        json11::Json::array not_clean_file_vector;
        for (const auto &[file_path_hash, file_object] : not_clean_file_map) {
            not_clean_file_vector.push_back(file_object.object_items());
        }
        message.outPayload["files"] = not_clean_file_vector;
        if (limit > 0) {
            auto page_total = ((double)report->NotCleanFilesTotal(type, prefix, hash) / (double)limit);
            message.outPayload["page_total"] = std::ceil(page_total);
        }
        int posible_not_clean_total = report->NotCleanFilesTotal(type, prefix, hash);
        int deleted_not_clean_total = report->DeletedFilesTotal(type, prefix, hash);
        // FD-8328: quarantined files are not selectable either.
        int quarantined_not_clean_total = report->GetQuarantinedFilesNumber(type, prefix, hash);
        json11::Json::object tmp_log{ { "posible_not_clean_total", posible_not_clean_total }, { "deleted_not_clean_total", deleted_not_clean_total }, { "quarantined_not_clean_total", quarantined_not_clean_total }, { "type", message.inPayload["type"].int_value() } };
        alwaysLogAsInfo("can_select_all", 0, tmp_log);
        can_select_all = (deleted_not_clean_total + quarantined_not_clean_total < posible_not_clean_total);
    }
    message.outPayload["page_number"] = page;
    message.outPayload["limit"] = limit;
    message.outPayload["can_select_all"] = can_select_all;
    message.type = "SelectReportPaging";
    report->UpdatePayload(message.outPayload);

    auto files = message.outPayload["files"].array_items();
    message.outPayload["files"] = UpdateFilesLabel(files, *report).array_items();
    message.Send();
    report.reset();
    ReportManager::Instance().SetSelectReportPagingSent(true);
}

void SelectReportPaging(MsgServer::Message message) {
    static RequestController<MsgServer::Message> controller(SelectReportPaging_caller);
    controller.Exec(message);
}

void DeleteCrowdStrike_caller(MsgServer::Message message) {
    auto crowd_strike_paths = MediaManager::I().GetCrowdStrikePath().array_items();
    if (crowd_strike_paths.empty()) {
        message.outPayload["success"] = false;
        message.outPayload["err"] = "no CrowdStrike file found";
        message.Send();
        return;
    }
    // get corresponding mpoint
    std::vector<std::string> paths;
    for (const auto &ele : crowd_strike_paths) {
        paths.push_back(ele.string_value());
    }
    auto mpoints = Utils::GetUniqueDiskScanPaths(paths);
    // mount rw
    std::string err;
    std::list<std::string> mpoints_list(mpoints.begin(), mpoints.end());
    MediaManager::I().SetMountRwFlag(true);
    auto ret = MediaManager::I().RemountVolumesOfSelectedPaths(mpoints_list, err, false);
    if (!ret) {
        message.outPayload["success"] = false;
        message.outPayload["err"] = err;
        message.Send();
        return;
    }
    for (const auto &path : paths) {
        std::error_code ec;
        auto ret = Utils::RemoveFile(path, ec);
        json11::Json::object tmp_log{ { "path", path }, { "ret", ret }, { "output", ec.message() } };
        alwaysLogAsInfo("del crowdstrike", 0, tmp_log);
    }
    // mount ro
    MediaManager::I().SetMountRwFlag(false);
    //std::this_thread::sleep_for(1s);
    auto func = [mpoints_list]() -> bool {
        for (auto ele : mpoints_list) {
            auto cmd = simple_format("fuser -m '%'", ele);
            std::string output;
            auto ret = Utils::SimpleSpawn(cmd, output);
            json11::Json::object tmp_log{ { "cmd", cmd }, { "ret", ret }, { "output", output } };
            alwaysLogAsInfo("fuser -m", 0, tmp_log);
            if (!output.empty()) {
                return false;
            }
        }
        return true;
    };
    auto start = high_resolution_clock::now();
    auto gnome_shell_waiting_duration = 5;
    if (WaitFor(gnome_shell_waiting_duration, 1, func).Wait() == false) {
        alwaysLogAsError(simple_format("[NOT OK] DeleteCrowdStrike_caller monitor, timeout duration: % s", gnome_shell_waiting_duration), 0, {});
        {
            auto cmd = "kill -9 $(pidof gnome-shell-hotplug-sniffer)";
            std::string output;
            auto ret = Utils::SimpleSpawn(cmd, output);
            json11::Json::object tmp_log{ { "cmd", cmd }, { "ret", ret }, { "output", output } };
            alwaysLogAsInfo("gnome-shell-hotplug-sniffer", 0, tmp_log);
        }
    } else {
        auto stop = high_resolution_clock::now();
        auto duration = duration_cast<seconds>(stop - start);
        alwaysLogAsInfo(simple_format("[OK] DeleteCrowdStrike_caller monitor, waiting duration: % s", std::to_string(duration.count())), 0, {});
    }

    ret = MediaManager::I().RemountVolumesOfSelectedPaths(mpoints_list, err, true);
    if (!ret) {
        message.outPayload["success"] = true;
        message.outPayload["err"] = err;
        message.Send();
        return;
    }
    MediaManager::I().CrowdStrikeCleanCache();
    message.outPayload["success"] = true;
    message.Send();
}

void DeleteCrowdStrike(MsgServer::Message message) {
    static RequestController<MsgServer::Message> controller(DeleteCrowdStrike_caller);
    controller.Exec(message);
}

void SendSession(MsgServer::Message message, string apiKey);
void DeleteReports(MsgServer::Message message) {
    message.type = "DeleteReports";
    if (!RestrictionCheckPassed(message, "DeleteReport")) {
        // FD-8014: answer instead of leaving the request hanging, same shape as RenameReport.
        message.outPayload["success"] = false;
        message.outPayload["result"] = "Admin mode is not set";
        message.Send();
        return;
    }
    // FD-8014: a `uuids` list deletes only those reports; only the legacy
    // payload WITHOUT the key (Settings > Delete Reports) wipes everything. A
    // `uuids` of any other shape -- an explicit null included, which
    // `inPayload["uuids"]` would read the same as a missing key -- is
    // malformed and deletes nothing.
    const auto uuidsIt = message.inPayload.find("uuids");
    if (uuidsIt != message.inPayload.end()) {
        const auto &uuidsJson = uuidsIt->second;
        if (!uuidsJson.is_array()) {
            alwaysLogAsError("DeleteReports: `uuids` is not an array; nothing deleted", 0, uuidsJson);
            message.outPayload["success"] = false;
            message.outPayload["selected"] = true;
            message.outPayload["result"] = "uuids must be an array of report names";
            message.Send();
            return;
        }
        std::vector<std::string> names;
        for (const auto &uuid : uuidsJson.array_items()) {
            if (uuid.is_string()) {
                names.push_back(uuid.string_value());
            }
        }
        alwaysLogAsInfo("DeleteReports (selected)", 0, json11::Json(names));
        auto result = ReportManager::Instance().DeleteSelectedReports(names);
        message.outPayload = result.object_items();
        message.outPayload["selected"] = true;
        message.outPayload["success"] = result["failed"].array_items().empty();
        message.Send();
        return;
    }
    Database::Instance()->ClearScans();
    message.type = "DeleteReports";
    message.outPayload["success"] = ReportManager::Instance().DeleteReports();
    message.Send();

    // Update settings panel
    if (true == message.outPayload["success"].bool_value()) {
        message.type = "GetSettings";
        GetSettings(message);
    }
}

namespace {

// The device side of DiskCleanup::Ports. See DiskCleanup.h for what each step owns.
class DeviceCleanupPorts final : public DiskCleanup::Ports {
public:
    ScanDiskBudget::Headroom Measure() override {
        return ScanDiskBudget::Measure();
    }

    bool CleanSystemFiles() override {
        //FD-3783: logs, crash dumps and package caches of the OS and MD Core. Bounded by timeout(1)
        // as well as by the script's own design, so a wedged filesystem cannot hold the reply.
        const int status = system("timeout 300 /os/prod-scripts/cleanup_drive.sh CLEAN_UP_TOTALLY");
        const bool cleaned = status != -1 && WIFEXITED(status) && WEXITSTATUS(status) == 0;
        if (!cleaned) {
            alwaysLogAsError("[CleanupDrive] cleanup_drive.sh did not complete", 0,
                    (json11::Json::object{ { "exit_code", (status != -1 && WIFEXITED(status)) ? WEXITSTATUS(status) : -1 } }));
        }
        return cleaned;
    }

    bool TrimMddLogs() override {
        const auto trim = MddLogTrim::Trim(MddLogTrim::kLogDirectory);
        if (!trim.Succeeded()) {
            alwaysLogAsError("[CleanupDrive] MDD log trim failed", 0, json11::Json(trim.failures));
        }
        return trim.Succeeded();
    }

    bool HoldDrive(const std::function<void(const ScanExclusion &)> &destructive) override {
        return HoldDriveForScanData(DriveFSM::Instance(), destructive);
    }

    bool RemoveAbandonedScanFolders(const ScanExclusion &exclusion) override {
        const auto removal = ScanScratch::RemoveAbandoned(exclusion, fs::current_path());
        if (!removal.Succeeded()) {
            alwaysLogAsError("[CleanupDrive] could not remove every abandoned scan folder", 0, json11::Json(removal.failures));
        }
        return removal.Succeeded();
    }

    bool DiscardHashCache(const ScanExclusion &exclusion) override {
        return RemoveHashDb(exclusion);
    }

    json11::Json::object Usage() override {
        return DiskUsage::Report(DiskUsage::Measure(DiskUsage::DeviceCategories({ "/", fs::current_path() })));
    }

    bool IsCentrallyManaged() override {
        return mdd::ocm::IsEnrolledWithCentralManagement();
    }
};

} // namespace

/* FD-7094: see DiskCleanup.h. One Clean-up at a time. A request made while one runs is answered by that run: Send()
 * goes to every connection, so a UI that reloaded meanwhile and asked again receives the result too. */
void CleanupDrive(MsgServer::Message message) {
    if (!RestrictionCheckPassed(message, "CleanupDrive"))
        return;
    static std::mutex running;
    json11::Json::object payload;
    {
        /* Held for the run only. The answer goes out after it is released: a Send() that blocks on the UI must
         * not keep every later Clean-up request answering "already running" until it returns. */
        std::unique_lock<std::mutex> only_one(running, std::try_to_lock);
        if (!only_one.owns_lock()) {
            alwaysLogAsInfo("[CleanupDrive] already running, this request is answered by that run", 0, {});
            return;
        }
        try {
            DeviceCleanupPorts ports;
            payload = DiskCleanup::ToPayload(DiskCleanup::Run(ports));
        } catch (const std::exception &e) {
            alwaysLogAsError("[CleanupDrive] stopped on an unexpected error", 0, std::string(e.what()));
            payload = DiskCleanup::FailedPayload();
        }
    }
    // The one record of this Clean-up: the response itself.
    alwaysLogAsInfo("[CleanupDrive] result", 0, payload);

    message.outPayload = payload;
    message.type = "CleanupDrive";
    message.Send();
    message.type = "GetSettings";
    GetSettings(message); //Update Settings panel
}

void PauseScan(MsgServer::Message message) {
    DriveFSM::Instance().Request<void>("PauseScan", []() { CurrentScan()->Pause(); });
    message.outPayload = Json::object{ {} };
    message.Send();
}

void UnpauseScan(MsgServer::Message message) {
    DriveFSM::Instance().Request<void>("UnpauseScan", []() { CurrentScan()->UnPause(); });
    message.outPayload = Json::object{ {} };
    message.Send();
}

void CancelScanImpl(MsgServer::Message message) {
    alwaysLogAsInfo("[CancelScanImpl]", 0, {});
    /* FD-6260: the abort is a blocking call with no limit of its own, and the FSM lock is held here. When the scan service does not
     * answer within the bound the Cancel goes on without it and the abort stays pending (a new scan is refused until it returns). */
    const std::string job_id = CurrentScan()->JobId();
    const auto abort_job = [job_id]() {
        try {
            Oesis::AbortInfectionScanById(*mdproxy, job_id);
        } catch (const std::exception &e) {
            /* it runs on a thread of its own, after the bound perhaps: nobody is left to throw to, so say it here */
            alwaysLogAsError(simple_format("FD-6260 the abort of the scan job failed: %", e.what()), 0,
                    json11::Json(json11::Json::object{ { "job_id", job_id } }));
        }
    };
    const auto abort_outcome = PendingAborts::Instance().Run(job_id, abort_job, CancelAbortTimeout);
    if (abort_outcome == PendingAborts::Outcome::TimedOut) {
        alwaysLogAsError(simple_format("FD-6260 the scan service did not confirm the abort within % s, cancelling locally",
                                 std::chrono::duration_cast<std::chrono::seconds>(CancelAbortTimeout).count()),
                0, json11::Json(json11::Json::object{ { "job_id", job_id } }));
    } else if (abort_outcome == PendingAborts::Outcome::AlreadyPending) {
        alwaysLogAsError("FD-6260 an abort of this job is pending already (the scan service has not confirmed it), cancelling locally",
                0, json11::Json(json11::Json::object{ { "job_id", job_id } }));
    } else if (abort_outcome == PendingAborts::Outcome::NotStarted) {
        alwaysLogAsError("FD-6260 the abort could not be started (no thread), cancelling locally; the job may still run in the scan service",
                0, json11::Json(json11::Json::object{ { "job_id", job_id } }));
    }
    /* FD-6260: the scan status answer Core gave before the abort and nobody has read yet holds the files that finished since
     * the last poll, and Core will not hand them over again. Hand them to the workers now: the FSM lock is held and no QueryScan
     * is in flight, and the cancel flag below is not set yet, so the workers go on until they have processed them. */
    CurrentScan()->TakePendingAnswer();
    /* FD-2802 | export report once cancel scan */
    CurrentScan()->Cancel();
}

/* FD-7094: how long a cancelled scan may hold the drive while its threads stop. An ordinary cancel needs seconds; the
 * longest bounded step is the engine guard switching an engine back on. A scan start waits as long for the drive. */
constexpr std::chrono::seconds CancelFinalizationLimit{ WaitForSettlingDriveSeconds };

enum class CancelOutcome {
    Finished, // the scan is over and its report is written
    NoScan, // there was no running scan to cancel
    InProgress, // another cancel is already at work
    Overdue, // the scan did not stop in time: no report yet, and no new scan until it does
};

CancelOutcome CancelScanAndReport(MsgServer::Message message) {
    static std::atomic_bool is_busy = false;
    if (is_busy.exchange(true)) {
        alwaysLogAsInfo("CancelScan is in progress", 0, {});
        return CancelOutcome::InProgress;
    }
    alwaysLogAsInfo("[CancelScan]", 0, {});
    struct BusyGuard {
        std::atomic_bool &flag;
        ~BusyGuard() {
            flag.store(false, std::memory_order_release);
        }
    } guard{ is_busy };
    {
        auto tmp_msg = message;
        tmp_msg.type = "InitiateCancelScan";
        tmp_msg.Send();
    }
    if (CurrentScan() && CurrentScan()->GetCancelReason().empty()) {
        CurrentScan()->SetCancelReason("Scan was cancelled by user's request.");
    }
    auto success = DriveFSM::Instance().Request<void>("CancelScan", std::bind(CancelScanImpl, message));
    if (!success) {
        message.type = "CancelScan";
        message.outPayload = json11::Json::object{ { "error", "There is no running scan" } };
        message.Send();
        return CancelOutcome::NoScan;
    }

    /* FD-7094: CancelScan leaves SCAN for SCAN_FINALIZING, not IDLE. Until FinalizeCancelledScan gives the drive back,
     * this scan still owns its session folder and hash_cache/workflow.db3 -- a scan started or a Clean-up run in
     * between would share them with it. No scan starts before this one is finished, so CurrentScan() stays it. */
    CancelledScanSteps steps;
    /* Outside the FSM lock to avoid deadlock: the pulling thread (PullData) also acquires the FSM lock for QueryScan, so
     * it could not proceed, and Waiting() could not complete until it exits. */
    steps.stop = [] { CurrentScan()->Waiting(); };
    steps.finish = [message] {
        json11::Json::object device_info;
        GetDeviceInfo(device_info, CurrentScan()->FirmwareCoverage()); // FD-8807
        device_info["hostname"] = CurrentScan()->Hostname(); // FD-8513: the scanned machine, as in the report name
        device_info["host_os"] = CurrentScan()->HostOs();
        device_info["hardware_profile"] = CurrentScan()->HardwareProfile(); // FD-8994
        device_info["boot_integrity"] = CurrentScan()->BootIntegrity(); // FD-9142
        auto stop_time = duration_cast<seconds>(system_clock::now().time_since_epoch()).count();
        auto disks = MediaManager::I().GetMediaStatusBrief().array_items();
        Database::Instance()->InsertScans(CurrentScan()->GetStartTime(), static_cast<int>(stop_time), CurrentScan()->ScanPath(), CurrentScan()->ScanCount(), device_info, CurrentScan()->Uuid(), true, CurrentScan()->GetCancelReason(), CurrentScan()->GetEngineStatus(), Configuration::Instance()->ScanMode(), disks, GetScanMountInfo(CurrentScan()->ScanPath(), disks), CurrentScan()->DiffScanInfo());
        mdd::telemetry::Telemetry::Instance().ScanFinished(CurrentScan()->GetStartTime(), stop_time, "cancelled"); // FD-7166: a cancelled scan's files were scanned too
        CurrentScan()->DoneScan();
        {
            std::error_code ec;
            fs::remove("hash_cache/workflow.db3", ec);
            if (ec) {
                alwaysLogAsError("[CancelScan] Failed to remove workflow.db3", 0, ec.message());
            }
        }

        auto clone_message = message;
        if (GenerateReports(clone_message)) {
            alwaysLogAsInfo("generate report when cancel scan ok", 0, {});
        }
        CurrentScan()->MarkReportsGenerated(); // FD-8014
    };
    steps.overdue = [message]() mutable {
        alwaysLogAsError(simple_format("[CancelScan] the scan did not stop within % s: the drive is released, a new scan is refused until it does",
                                 CancelFinalizationLimit.count()),
                0, {});
        // Ends the UI's "cancelling" screen; there is no report to go to.
        mdd::scan_activation::WriteScanRefusal(message.outPayload, mdd::scan_activation::AbortPendingRefusal());
        message.outPayload["navigate_to_report"] = false;
        message.Send();
        WarningNotification(mdd::scan_activation::kScanRefusedWhileAbortPendingError).Action();
    };
    steps.finished_late = [] {
        alwaysLogAsInfo("[CancelScan] the overdue scan has stopped and its report is written", 0, {});
        ReportList();
    };
    if (!FinalizeCancelledScan(DriveFSM::Instance(), steps, CancelFinalizationLimit))
        return CancelOutcome::Overdue;

    message.outPayload["navigate_to_report"] = message.inPayload["navigate_to_report"].bool_value();
    message.Send();
    return CancelOutcome::Finished;
}

void CancelScan(MsgServer::Message message) {
    CancelScanAndReport(message);
}

void CancelReadyToScan(MsgServer::Message message) {
    Configuration::Instance()->InterruptReadyToScan(true);
}

bool RestrictionCheckPassed(MsgServer::Message message, std::string activity) {
    if (!DTKOTPDatabase::Instance(DriveDbPath()).AdminModeRequired(Utils::GetDriveSerialNumberAndMpoint().first)) {
        return true;
    }

    if ((activity == "SmartScan" || activity == "SetSmartScanSettings") && !IsSmartScanProfileLocked(MdSettingsProxy::Instance().GetSmartScanSettings().object_items())) {
        return true;
    }

    if (OTPDatabase::Instance().AdminModeOn()) {
        return true;
    }
    /* FD-8825: most callers return on a refusal without a word, so the log was the only place one
     * could ever show up -- and it did not. A post-scan workflow auto-create refused here left no
     * trace at all, and diff scan silently never worked on that drive. */
    alwaysLogAsInfo(simple_format("[RestrictionCheckPassed] % refused: the drive is OTP-locked and admin mode is off (request %)", activity, message.type), 0, {});
    return false;
}
