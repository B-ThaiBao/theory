#include <precomp.h>
#include <cstdint>
#include <set>
#include <sstream>

#include "../Utils.h"
using namespace Utils;

#include "../../xplat/client/Retry.h"
#include "../DeviceInfo.h"
#include "../Engine.h"
#include "../FSM/DriveFSM.h"
#include "../Forensics/Forensics.h"
#include "../GenSupportPackage.h"
#include "../GenerateJson.h"
#include "../GetRAID.h"
#include "../IgnitionConfig.h"
#include "../MdCoreFuncs.h"
#include "../MdCoreSppRunner.h"
#include "../MediaManager.h"
#include "../MsgServer.h"
#include "../NetworkManager.h"
#include "../NotificationCenter.h"
#include "../OCM/OcmApi.h"
#include "../OCM/OcmConnectivityView.h"
#include "../OCM/OcmConstants.h"
#include "../OCM/service/OcmService.h"
#include "../PdfReport.h"
#include "../PowerSource.h"
#include "../RequestController.h"
#include "../ResourceMonitor.h"
#include "../ScannedResult.h"
#include "../Security.h"
#include "../TaskController.h"
#include "../TxtReport.h"
#include "../UpdateService.h"
#include "../Upgrade.h"
#include "../Utils.h"
#include "../WaitingResponse.h"
#include "../WhitelistImport.h"
#include "../bios_scanner/IBiosDump.h"
#include "../coo/coo.h"
#include "../database/ReportInstance.h"
#include "../database/database.h"
#include "../database/file_db.h"
#include "../otp/dtkotpdb.h"
#include "../otp/otp.h"
#include "../scan.h"
#include "../session.h"
#include "../settings/ignition_ini.h"
#include "../utils/ErrorReason.h"
#include "../utils/file_utilities.h"
#include "../vault/Vault.h"
#include "../vault/VaultStatusMonitor.h"

#include "../WorkFlow.h"

const json11::Json::object fakeResults = json11::Json::object{
    { "skipped", 0 },
    { "vulnerable", 0 },
    { "infected", 0 },
    { "dlp", 0 },
    { "coo", 0 },
    { "uuid", "00000000-0000-0000-0000-00000000" },
    { "start_time", "00/00/0000 00:00:00" },
    { "stop_time", "00/00/0000 00:00:00" },
    { "paths", "" },
    { "allowed_total", 0 },
    { "blocked_total", 0 },
    { "infected_total", 0 },
    { "dlp_total", 0 },
    { "vulnerable_total", 0 },
    { "coo_total", 0 },
    { "files_total", 0 },
    { "skipped_total", 0 },
    { "boot_sector_infected_total", 0 },
    { "clean_file_total", 0 },
    { "device_info", "" },
    { "bios_info", {} },
    { "bios_scan", {} },
    { "deployment_id", "" },
    { "workflow", "" },
    { "rerun", false },
    { "canceled", false },
    { "engine_status", json11::Json::array{} },
    { "scan_mode", "" },
    { "compromised", json11::Json::object{} },
    { "compromised_total", 0 },
    { "bootsector", {} },
    { "is_latest_report", false }
};

bool ReportList();

#include "AuthorizationGate.h"
#include "EngineApi_impl.h"
#include "RestorationApi_impl.h"
#include "ScanApi_impl.h"
#include "SettingApi_impl.h"
#include "TransferApi_impl.h"
#include "WorkFlowApi_impl.h"
#include "reports.h"

#if defined(__linux__)
#include <sys/resource.h>
#include <cerrno>
#include <cstring>
#endif

#define UPDATE_FREQUENCY 100
#define NUM_PARSING_RETS 5

Mdproxy *mdproxy;
const std::string g_driveDbPath = "/data/settings/drive.db3";
auto constexpr g_quickPath = "/data/configuration/quick_paths";

// struct QueryResultInProgress {
//     QueryResultInProgress() {
//         is_query_result = true;
//     }

//     ~QueryResultInProgress() {
//         is_query_result = false;
//     }
// };

MediaManager::MediaDictionary GetAllUuidMountPoint() {
#ifdef MDD_DEBUG
    auto mnts = MediaManager::I().NonStandardUuidMntPnts();
    auto iter = mnts.find("/");
    if (iter != mnts.end())
        mnts.erase(iter);
    return mnts;
#else
    return MediaManager::I().NonStandardUuidMntPnts();
#endif
}
// void ExitApp(MsgServer::Message message) {
//     message.type = "DeleteCrowdStrike_caller";
//     static RequestController<MsgServer::Message> controller(DeleteCrowdStrike_caller);
//     controller.Exec(message);
// }
void ExitApp(MsgServer::Message message) {
    mdd::ocm::OcmService::Instance().RequestShutdown();
    std::error_code ec;
    Utils::RemoveFile("/efi/scans.json");
    alwaysLogAsInfo("remove file: /efi/scans.json", 0, ec.message());
    Utils::RemoveFile("/data/scans.json");
    alwaysLogAsInfo("remove file: /data/scans.json", 0, ec.message());
    Utils::RemoveFile("/data/.opswat_status");
    alwaysLogAsInfo("remove file: /data/.opswat_status", 0, ec.message());

#ifdef MDD_DEBUG
    cout << "System shutdown was requested, but we're in debug mode" << endl;
#else
    string out;
    message.Send();
    Utils::SimpleSpawn("/os/prod-scripts/shutdown.sh", out);
#endif
}

void SetEpochTime(MsgServer::Message message) {
    std::string epoch = message.inPayload["epoch"].string_value();
    if (epoch.empty() || epoch.find_first_not_of("0123456789") != std::string::npos) {
        logError(simple_format("[SetEpochTime] Error: Invalid epoch %", epoch), 0);
        return;
    }
    std::string out;
    Utils::SimpleSpawn("date -s @" + epoch, out);
    alwaysLogAsInfo(simple_format("[SetEpochTime] Set epoch %", epoch), 0, {});
}

void SetTimeZone(MsgServer::Message message) {
    std::string tz = message.inPayload["timezone"].string_value();
    if (tz.empty()) {
        logError("[SetTimeZone] Error: Empty timezone", 0);
        return;
    }
    for (char c : tz) {
        bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                (c >= '0' && c <= '9') || c == '/' || c == '_' || c == '+' || c == '-';
        if (!ok) {
            logError(simple_format("[SetTimeZone] Error: Invalid timezone %", tz), 0);
            return;
        }
    }
    if (!Utils::FileExists("/usr/share/zoneinfo/" + tz)) {
        logError(simple_format("[SetTimeZone] Error: Unknown timezone %", tz), 0);
        return;
    }
    std::string out;
    if (0 != Utils::SimpleSpawn("timedatectl set-timezone '" + tz + "'", out)) {
        logError(simple_format("[SetTimeZone] Error: Failed to apply timezone %: %", tz, out), 0);
        return;
    }
    alwaysLogAsInfo(simple_format("[SetTimeZone] Set timezone %", tz), 0, {});
    MsgServer::SendToAllConnection("TimeZoneChanged",
            json11::Json::object{ { "timezone", Utils::GetSystemTimeZone() } });
}

json11::Json PerformCurlRequest(const string &method, const string &url, Curl::headers_t &header, istream &reqBody, LogLevel level, bool attachReason) {
    alwaysLogAsTrace("sending curl request to ", 0, url);
    Json retVal; // Null

    stringstream resBody;
    Curl::httpRequest httpReq = { method, url, reqBody, header, resBody };

    string response;
    uint32_t iteration = 0;
    while (true) {
        if (!CurlRetry::ShouldRetryCurl(
                    CurlRetry::CallOrigin::getServerConnectionStatus, httpReq,
                    iteration)) {
            break;
        }

        //logWrite(level, 0, simple_format("Sending request to url: % method: ", url), method);
        Curl::CurlLib::getInstance()->Request(httpReq);
        auto curl_error_code = httpReq.errorCode;
        auto http_code = httpReq.respCode;

        if (http_code == 403) {
            RetrieveAPIKey(); // Reacquire APIKey
        }

        response = resBody.str();
        //alwaysLogAsInfo(simple_format("url: %, curl_error_code : %, http_code %", url, curl_error_code, http_code), curl_error_code, response);
    }

    // Check server connection status
    auto error = CurlRetry::ShouldReportError(CurlRetry::CallOrigin::getServerConnectionStatus, httpReq, response);
    if (error != nullptr) {
        auto errMsg = "getServerConnectionStatus error";
        logWrite(LogLevel::error, 0, errMsg, *error);
        alwaysLogAsInfo(simple_format("url: %, curl_error_code : %, http_code %, native curl error text: %, totaltimeout: %, connect timeout: %", url, httpReq.errorCode, httpReq.respCode, httpReq.error, httpReq.totalTimeoutSec, httpReq.connectTimeoutSec), 0, {});
        retVal = CurlRetry::CreateErrorJson(httpReq.respCode, httpReq.errorCode, errMsg);
        if (attachReason) {
            // FD-7762: keep the reason Core gave ({"err": "Invalid license"}) instead of the status code alone
            retVal = Utils::WithErrorReason(retVal, response);
        }
        // FD-2231: Add more log as much as possible when the curl request is failed
        logWrite(LogLevel::error, 0, "Native Curl Error: ", httpReq.ToString().c_str());
    } else {
        // Check parsing error
        auto parsedResponse = CurlRetry::ShouldReportParseError(CurlRetry::CallOrigin::getServerConnectionStatus, response);
        if (parsedResponse.first) {
            auto errMsg = "GetServerConnectionStatus parse error";
            logWrite(LogLevel::error, 0, errMsg, *parsedResponse.second);
            retVal = CurlRetry::CreateErrorJson(httpReq.respCode, httpReq.errorCode, errMsg);
        } else // Parsed OK
        {
            retVal = *parsedResponse.second;
        }
    }

    return retVal;
}

bool is_mdd_version_outdated() {
    auto settings = MdSettingsProxy::Instance().Settings();
    bool is_policy_enabled = settings["system_policy"]["version_outdated"]["enable"].bool_value();
    int32_t days = settings["system_policy"]["version_outdated"]["days"].int_value();

    const char *path = "/opt/ometadefender-drive/mdd";
    struct stat info;

    if (stat(path, &info) != 0) {
        alwaysLogAsError("stat error", 0, {});
        return false;
    }
    time_t now = time(nullptr);
    time_t last_modified = info.st_mtime;
    return (is_policy_enabled && ((now - last_modified) > (days * 24 * 60 * 60)));
}

void MDDVersionOutdated(MsgServer::Message message) {
    message.type = "MDDVersionOutdated";
    json11::Json::object payload;
    auto settings = MdSettingsProxy::Instance().Settings();
    int32_t days = settings["system_policy"]["version_outdated"]["days"].int_value();
    if (is_mdd_version_outdated()) {
        payload["outdated"] = true;
        payload["days"] = days;
        alwaysLogAsInfo("Application version is outdated", 0, {});
    } else {
        payload["outdated"] = false;
        payload["days"] = days;
        alwaysLogAsInfo("Application version is not outdated", 0, {});
    }

    MsgServer::SendToAllConnection("MDDVersionOutdated", payload);
}

void CheckExistingBaselineReport() {
    auto baselineRpts = Configuration::Instance()->GetWorkflowBaseline().object_items();
    json11::Json::object new_baseline_rpt{};
    for (const auto &[workflowUuid, reportName] : baselineRpts) {
        auto reportFullpath = MdSettingsProxy::Instance().GetReportPath() + reportName.string_value() + ".rpt";
        if (!Utils::FileExists(reportFullpath)) {
            alwaysLogAsError(simple_format(R"END(Baseline report '%' does not exist, remove its from configuration)END", reportFullpath), 0, {});
        } else {
            new_baseline_rpt[workflowUuid] = reportName;
        }
    }
    Configuration::Instance()->SaveWorkflowBaseline(new_baseline_rpt);
}

void SetBaseLine(MsgServer::Message message) {
    std::string profile_id = message.inPayload["profile_id"].string_value();
    std::string report_uuid = message.inPayload["uuid"].string_value();

    Configuration::Instance()->SaveWorkflowBaseline(profile_id, report_uuid);

    message.outPayload["success"] = true;
    message.Send();
}

void IntegrityDirs(MsgServer::Message message) {
    auto path = message.inPayload["path"].string_value();
    if (ReportManager::Instance().CurrentReport()) {
        message.outPayload = ReportManager::Instance().CurrentReport()->GetCompromisedFiles(path);
        message.outPayload["report_uuid"] = ReportManager::Instance().CurrentReport()->GetSelectedReportName();
    }

    message.Send();
}

void SelectReport(MsgServer::Message message);
void RenameReport(MsgServer::Message message) {
    if (!RestrictionCheckPassed(message, "RenameReport")) {
        message.outPayload["success"] = false;
        message.outPayload["result"] = "Admin mode is not set";
        message.outPayload["old_name"] = message.inPayload["old_name"].string_value();
        message.Send();
        return;
    }
    auto rename_rpt_payload = message.inPayload;
    alwaysLogAsInfo("RenameReport", 0, rename_rpt_payload);
    std::string oldName = message.inPayload["old_name"].string_value();
    std::string newName = message.inPayload["name"].string_value();

    if (oldName.empty() || newName.empty()) {
        message.outPayload["success"] = false;
        message.outPayload["result"] = "Name must not be empty";
        message.outPayload["old_name"] = oldName;
        message.Send();
        return;
    }

    auto reportPath = MdSettingsProxy::Instance().GetReportPath();
    auto oldPath = reportPath + oldName;
    auto newPath = reportPath + newName;
    std::map<std::string, std::string> files{
        { oldPath + ".json.gz", newPath + ".json.gz" },
        { oldPath + ".pdf", newPath + ".pdf" },
        { oldPath + ".rpt", newPath + ".rpt" },
        { oldPath + ".txt", newPath + ".txt" },
        { oldPath + "_csv.zip", newPath + "_csv.zip" },
        { oldPath + "_clean_file.txt", newPath + "_clean_file.txt" },
        { oldPath + "_clean_file.pdf", newPath + "_clean_file.pdf" },
        { oldPath + ".data_integrity.json", newPath + ".data_integrity.json" }
    };

    for (auto &file : files) {
        if (Utils::FileExists(file.second)) {
            message.outPayload["success"] = false;
            message.outPayload["message"] = "Filename is existing";
            message.outPayload["old_name"] = oldName;
            message.Send();
            return;
        }
    }

    if (!ReportManager::Instance().RenameReport(message, files, oldName, newName)) {
        return;
    }

    message.outPayload["success"] = true;
    message.Send();

    // Update lates_report
    auto maybeScanSession = SessionManager::Instance().GetScanSession(oldName);
    if (maybeScanSession) {
        maybeScanSession->SetReportName(newName);
    }

    // reload reports
    alwaysLogAsInfo("RenameReport ReportList gettings", 0, rename_rpt_payload);
    ReportList();
    alwaysLogAsInfo("RenameReport ReportList done, run SelectReport", 0, rename_rpt_payload);
    SelectReport({ message.connection, "SelectReport", { { "uuid", newName } }, {} });
    alwaysLogAsInfo("RenameReport done", 0, rename_rpt_payload);
}

void HostMediaStatus(MsgServer::Message message) {
    message.outPayload = MediaManager::I().GetMediaStatus();
    message.Send();
}

json11::Json::object CreateUniqueScanPaths(json11::Json::array scanPaths) {
    auto uuidMntPntMap = ::GetAllUuidMountPoint();
    alwaysLogAsInfo("GetAllUuidMountPoint", 0, uuidMntPntMap);
    json11::Json::object uuidTargetPaths;
    for (auto &ele : scanPaths) {
        auto path = ele.string_value();
        for (auto iter = uuidMntPntMap.begin(); iter != uuidMntPntMap.end(); iter++) {
            auto [uuid, mpoint] = *iter;
            mpoint = Filesystem::EnsurePathEnding(mpoint);
            if ("/" == mpoint)
                continue;

            if (path.substr(0, mpoint.size()) == mpoint) {
                auto normalize_path = path.replace(0, mpoint.size(), "");
                auto arrItems = uuidTargetPaths[uuid].array_items();
                arrItems.push_back(normalize_path);
                uuidTargetPaths[uuid] = arrItems;
                break;
            } else if (mpoint.substr(0, path.size()) == path) {
                // handle case: path: /media/DiskX, filevault mpoint: /media/DiskX/volume-0
                auto arrItems = uuidTargetPaths[uuid].array_items();
                arrItems.push_back("");
                uuidTargetPaths[uuid] = arrItems;
                // break;
            }
        }
    }
    return uuidTargetPaths;
}

bool ReportList() {
    if (MsgServer::Instance().get_connections().size() == 0)
        return true;
    alwaysLogAsInfo("get ReportList from file system", 0, {});
    auto reports = ReportManager::Instance().GetAllReportsFromFileSystem();
    MsgServer::SendToAllConnection("ReportList", reports.object_items());
    return true;
}

bool SendNetworkStatus(bool forceSend = false, const std::function<void(bool)> &func = nullptr) {
    using namespace NetworkManager;

    static json11::Json::object prevNetworkConn;
    auto devices = GetNetworkConnections(func);

    /* FD-7592: the OCM supervisor retries with a backoff that reaches two minutes, so a device
     * whose link has just come back would otherwise sit idle for up to that long before noticing.
     * This poller is already the thing that knows the moment connectivity returns -- reusing its
     * edge rather than adding a second network watcher -- so it nudges the supervisor to retry
     * now. It is strictly an optimisation on top of the retry loop: nothing here decides that OCM
     * is reachable, only that it is worth asking again; if OCM is still down the normal schedule
     * continues untouched.
     *
     * Evaluated ABOVE the early return below because OCM reconnection must not depend on a UI
     * client being attached, which that return requires. */
    static bool prevLinkUp = false;
    const auto &connections = devices["connections"].array_items();
    const bool linkUp = !connections.empty() && connections[0]["connected"].bool_value();
    if (linkUp && !prevLinkUp) {
        alwaysLogAsInfo("[Network] host link restored, nudging OCM supervisor to retry now", 0, {});
        mdd::ocm::OcmService::Instance().OnNetworkAvailable();
    } else if (!linkUp && prevLinkUp) {
        alwaysLogAsInfo("[Network] host link lost, notifying OCM supervisor of connectivity loss", 0, {});
        mdd::ocm::OcmService::Instance().OnNetworkLost();
    }
    prevLinkUp = linkUp;

    if (MsgServer::Instance().get_connections().empty())
        return true;

    /* FD-7994: the ignition Wi-Fi join ran before any UI existed, so its warning waited for this --
     * the first poll with a client attached, or the forced send when a Session starts. */
    if (const auto warning = NetworkManager::TakePendingIgnitionWifiWarning(); !warning.empty()) {
        alwaysLogAsInfo("[Network] showing the ignition Wi-Fi warning", 0, (json11::Json::object{ { "content", warning } }));
        WarningNotification(warning, NetworkManager::kIgnitionWifiNotificationName).Action();
    }

    if (!forceSend && (devices == prevNetworkConn))
        return true;

    // if (devices != prevNetworkConn) {
    prevNetworkConn = devices;
    MsgServer::SendToAllConnection("NetworkConnection", devices);

    // Close the Wifi Setting if network turning from OFF -> ON
    static bool prevStatus = false;
    static std::string prevIf = "";

    // Fetch active network (index 0 from the list)
    bool currStatus = false;
    std::string currIf = "";
    if (devices["connections"].array_items().size() > 0) {
        currStatus = devices["connections"].array_items()[0]["connected"].bool_value();
        currIf = devices["connections"].array_items()[0]["name"].string_value();
    }

    if (currIf != prevIf) { // Different networks changing
        alwaysLogAsTrace("Network has changed!", 0, {});

        prevIf = currIf;
        prevStatus = currStatus;

        if (currStatus) { // Connected to new network interface
            alwaysLogAsTrace("Network is connected, closing the Network Manager", 0, {});
            // EngineUpdateRestRequest();
            CloseNetworkSettings();
        }
    } else { // Same network but status switches ON -> OFF -> ON or OFF -> ON
        if (prevStatus != currStatus) { // Status switched
            alwaysLogAsTrace("Network status has switched!", 0, {});

            prevStatus = currStatus;

            if (currStatus) {
                // EngineUpdateRestRequest();
                alwaysLogAsTrace("Network status has switched, closing the Network Manager", 0, {});

                CloseNetworkSettings();
            }
        }
    }
    // }
    return true;
}

void PeriodicUpdateNetworkStatus(uint32_t interval, const std::function<void(bool)> &func = nullptr) {
    logMessage("Start of Network status periodic update!");
    Timer networkUpdateTimer(interval, false, &SendNetworkStatus, false, func);
}

void SocketMonitoring(uint32_t interval) {
    // Pipe (UI, Backend) Monitor
    logMessage("Start of pipe monitor!");
    Timer socketMonitor(interval, false, []() -> bool {
        MsgServer::SendToAllConnection("HeartBeat", json11::Json::object());
        return true;
    });
}

void PeriodicResourceUtilization(uint32_t interval) {
    logMessage("Start of ResourceUtilization!");
    Timer resource_utilization(interval, false, []() -> bool {
        json11::Json::object payload;
        json11::Json::object device_info;
        GetDeviceInfo(device_info);
        device_info.erase("attached_disks");
        device_info.erase("memory");
        device_info.erase("ip");
        device_info.erase("mac");
        payload.insert(device_info.begin(), device_info.end());

        payload["cpu_usage"] = Utils::execute_script();
        auto mem_info = get_memory_brief().object_items();
        payload.insert(mem_info.begin(), mem_info.end());

        auto batter_info = BatterySource::Instance().QueryState();
        payload.insert(batter_info.begin(), batter_info.end());

        auto disks = MediaManager::I().GetMediaStatusBrief().array_items();

        // FD-6137: Only disk in scan path
        if (CurrentScan() && !CurrentScan()->ScanPath().empty() && !CurrentScan()->IsDoneScan()) {
            json11::Json::array current_scan_path = CurrentScan()->ScanPath();
            std::vector<std::string> scan_paths;
            scan_paths.reserve(current_scan_path.size());
            for (const auto &path : current_scan_path)
                scan_paths.push_back(path.string_value());
            scan_paths = Utils::GetUniqueDiskScanPaths(scan_paths);

            // Use std::unordered_set for faster search
            std::unordered_set<std::string> disk_set;
            for (const auto &path : scan_paths)
                disk_set.insert(Filesystem::EnsurePathEnding(path));

            // Erase unscan disk
            disks.erase(
                    std::remove_if(disks.begin(), disks.end(),
                            [&disk_set](const auto &disk) {
                                const auto &mpoint = disk["mountpoint"].string_value();
                                return disk_set.find(Filesystem::EnsurePathEnding(mpoint)) == disk_set.end();
                            }),
                    disks.end());
        }

        for (auto &disk : disks) {
            auto mpoint = disk["mountpoint"].string_value();
            auto disk_state = ResourceMonitor::get_disk_state(mpoint).object_items();
            auto tmp_disk = disk.object_items();
            tmp_disk.insert(disk_state.begin(), disk_state.end());
            std::string device;
            auto devNode = tmp_disk["devNode"].string_value();
            auto pos = devNode.rfind('/');
            if (pos != std::string::npos) {
                device = devNode.substr(pos + 1);
            }
            auto disk_io_statistics = ResourceMonitor::get_disk_io_statistics(device).object_items();
            tmp_disk.insert(disk_io_statistics.begin(), disk_io_statistics.end());
            disk = tmp_disk;
        }
        disks.erase(std::remove_if(disks.begin(), disks.end(),
                            [](const auto &ele) { return ((ele["fstype"].string_value() == "crypto_LUKS") && (ele["used"].is_null())); }),
                disks.end());
        payload["disk"] = disks;
        payload["uptime"] = Utils::uptime();

        payload["OS_io"] = ResourceMonitor::OS_io_disk_statistics().array_items();

        payload["usb"] = Utils::GetUSBInterface().object_items();

        MsgServer::SendToAllConnection("ResourceUtilization", payload);
#ifdef MDD_DEBUG
        auto system_temperature = ResourceMonitor::get_pch_cannonlake_temperature().object_items();
        payload.insert(system_temperature.begin(), system_temperature.end());
#endif
        return true;
    });
}

bool DiskSpaceUsageMonitor() {
    static int current_used = 0;
    int usedPcent = Utils::GetUsedSpace();
    UpdateStorageSpace();
    if (current_used != usedPcent) {
        current_used = usedPcent;
        if (Utils::IsUsedSpaceReachLimit("/os", 1.5) && CurrentScan()) {
            // If available space is less than minimum requirement, cancel the scan
            std::string content = "Scan was cancelled due to insufficient disk space on MetaDefender Drive. Please use the Clean-up option on the Settings page under the Preferences tab, or reflash the drive using MetaDefender Drive Toolkit.";
            alwaysLogAsError(content, 0, {});
            static string rpt_name = "";
            if (rpt_name != CurrentScan()->ReportName()) {
                rpt_name = CurrentScan()->ReportName();
                MsgServer::Message message;
                alwaysLogAsError("CancelScanFullDisk", 0, {});
                message.type = "CancelScanFullDisk";
                message.outPayload["error"] = content;
                message.Send();
                message.type = "CancelScan";
                message.inPayload["navigate_to_report"] = true;
                CurrentScan()->SetCancelReason("Scan was cancelled due to insufficient disk space.");
                CancelScan(message);
                ReportList();
                message.type = "SelectReport";
                message.inPayload["uuid"] = CurrentScan()->ReportName();
                SelectReport(message);
            }
        }

        else if (usedPcent >= DiskSpaceUsage::CRITICAL_THRESHOLD) {
            std::string content = "MetaDefender Drive may become inoperable if the disk is full";
            alwaysLogAsInfo(content, 0, {});
            MsgServer::SendToAllConnection("NotificationPopup", json11::Json::object{
                                                                        { "type", 0 },
                                                                        { "title", "Insufficient Disk Space" },
                                                                        { "content", content },
                                                                        { "modal", "full_disk" },
                                                                });
        } else if (usedPcent >= DiskSpaceUsage::MEDIUM_THRESHOLD) {
            // std::string content = simple_format("Disk is almost full. Used: %", usedPcent) + "%";
            // alwaysLogAsInfo(content, 0, {});
            // std::string name = "full_disk";
            // WarningNotification(content, name).Action();
            std::string content = "MetaDefender Drive may become inoperable if the disk is full";
            alwaysLogAsInfo(content, 0, {});
            MsgServer::SendToAllConnection("NotificationPopup", json11::Json::object{
                                                                        { "type", 1 },
                                                                        { "title", "Insufficient Disk Space" },
                                                                        { "content", content },
                                                                        { "modal", "full_disk" },
                                                                });
        }
    }

    static uint64_t current_data_available = 0;
    uint64_t data_available = Utils::GetAvailableSpaceMB("/data");
    if (current_data_available != data_available) {
        current_data_available = data_available;
        if (Utils::IsUsedSpaceReachLimit("/data", 0.6)) {
            // std::string content = simple_format("Data partition is almost full. Available: %", Utils::GetAvailableSpaceMB("/data")) + " MB";
            // alwaysLogAsInfo(content, 0, {});
            // std::string name = "full_disk";
            // WarningNotification(content, name).Action();
            std::string content = "MetaDefender Drive may become inoperable if the disk is full";
            alwaysLogAsInfo(content, 0, {});
            MsgServer::SendToAllConnection("NotificationPopup", json11::Json::object{
                                                                        { "type", 0 },
                                                                        { "title", "Insufficient Disk Space" },
                                                                        { "content", content },
                                                                        { "modal", "full_disk" },
                                                                });
        }
    }

    return true;
}

void DiskUsageMonitoring(uint32_t interval) {
    Timer diskSpaceUsageMonitor(interval, false, &DiskSpaceUsageMonitor); // 5 mins
}

bool BatteryState(bool forceSend = false) {
    static PowerData memory;
    PowerData currStatus;
    auto data = BatterySource::Instance().QueryState();
    if (data.end() != data.find("powerAC")) {
        currStatus.isPowerAC = data["powerAC"]["online"].bool_value();
    }
    if (data.end() != data.find("battery")) {
        currStatus.batteryPercentage = std::to_string(data["battery"]["percentage"].number_value()).append("%");
        currStatus.batteryPresent = data["battery"]["present"].bool_value();
        currStatus.batteryStatus = data["battery"]["state"].string_value();
    }

    if ((MsgServer::Instance().get_connections().empty()) || (!forceSend && (memory == currStatus)))
        return true;

    memory = currStatus;
    MsgServer::SendToAllConnection("BatteryState", BatterySource::Instance().QueryState());

    return true;
}

void PeriodicUpdateBatteryStatus(uint32_t interval) {
    logMessage("Start of network status periodic update!");
    Timer sendBatteryStatus(interval, false, &BatteryState, false);
}

void PeriodicUpdateReportListStatus(uint32_t interval) {
    logMessage("Start of Report List periodic update!");
    Timer reportListUpdateTimer(interval, false, &ReportList);
}

/* The device's own facts and nothing else: settings writes merge, so each section carries only the
 * field this writes. Writing back a snapshot of the whole document would also write every
 * OCM-owned section as it stood at the read (FD-8193). */
void InitMdDriveDatabase(const std::string &apiKey) {
    const auto isCooDlpVulnActive = Utils::License::LicenseContainsCOO();
    MdSettingsProxy::Instance().SetSettings(json11::Json::object{
            { "license", GetLicenseInfo(apiKey) },
            { "coo", json11::Json::object{ { "active", isCooDlpVulnActive } } },
            { "dlp", json11::Json::object{ { "active", isCooDlpVulnActive } } },
            { "vulnerability", json11::Json::object{ { "active", isCooDlpVulnActive } } },
            { "storage", GetStorageSpace() },
            { "general", json11::Json::object{ { "version", Utils::GetMddVersion() } } },
    });
}

inline bool IsValidDrive() {
#ifdef MDD_DEBUG
    return true;
#endif
    auto drive_info = GetDriveSerialNumberAndMpoint();
    auto serial = drive_info.first;

    alwaysLogAsInfo(simple_format("serial: %", serial), 0, {});
    return true;
}

void SendSession(MsgServer::Message message, std::string apiKey) {
    InitMdDriveDatabase(apiKey);
    // EnableNonProductionEngines();
    auto product_type = Utils::License::GetProductType();

    message.type = "Session";
    bool is_license_active = IsLicenseActive(apiKey) && IsValidDrive();
    auto adminRequired = DTKOTPDatabase::Instance(g_driveDbPath).AdminModeRequired(Utils::GetDriveSerialNumberAndMpoint().first);
    message.outPayload = Json::object{
        { "license_active", is_license_active },
        { "license_days_left", GetLicenseDayLefts(apiKey) },
        { "product_type", static_cast<int>(product_type) },
        { "mdd_version", Utils::GetMddVersion() },
        { "skipped_eula", Configuration::Instance()->GetSkippedEula() },
        { "low_hardware", Configuration::Instance()->IsLowHardware() },
        { "adminRequired", adminRequired },
        { "timezone", Utils::GetSystemTimeZone() },
    };
    alwaysLogAsInfo("[otp] adminRequired", 0, json11::Json(json11::Json::object{
                                                      { "adminRequired", adminRequired },
                                              }));
    auto settings = MdSettingsProxy::Instance().Settings();
    settings["central_mgmt"] = mdd::ocm::CentralMgmtForUi();
    settings[mdd::vault::kVaultServersKey] = Configuration::Instance()->GetVaultServers();
    settings.erase(kLegacyQuickScanSettingsKey);
    settings[kSmartScanSettingsKey] = BuildSmartScanSettingsPayload();
    settings["auto_pilot"] = Configuration::Instance()->GetAutopilot();
    settings[mdd::kLogLevelSettingsKey] = Configuration::Instance()->GetLogLevel();
    // FD-1735
    settings["firmware"] = json11::Json::object{
        { "active", !g_BiosRead._is_bios_protected }
    };
    message.outPayload["initial_settings"] = settings;
    message.Send();
}

void ToggleAllEngines(bool enable = true);
json11::Json AttemptActivateOnBoot(bool skip = false);
void UpdateEngineOnBootWrapper(const char *trigger); // fsm request for update enginee
void InitPhase(MsgServer::Message message) {
    // Init one time only
    logWrite(LogLevel::info, 0, "Starting wait until /version comes online...", 0);
    if (false == WaitFor(600, 1, IsHttpOnline).Wait()) {
        // notif to UI
        alwaysLogAsError("Cannot start MD Core", 0, {});
        FatalNotification("Cannot start the scan service").Action();
    }

    logWrite(LogLevel::info, 0, "Starting wait until /login comes online...", 0);
    if (false == WaitFor(600, 1, IsLoginValid).Wait()) {
        // notif to UI
        alwaysLogAsError("Cannot login MD Core", 0, {});
        FatalNotification("Cannot log in to the scan service").Action();
    }

    logWrite(LogLevel::info, 0, "Starting wait until /license comes online...", 0);
    if (false == WaitFor(600, 1, IsLicenseUp).Wait()) {
        // notif to UI
        alwaysLogAsError("Cannot verify license", 0, {});
        FatalNotification("Cannot verify license").Action();
    }

#ifndef MDD_DEBUG
    CleanupMDCoreCache();
#endif
    SetSessionTimeout();

    /* FD-7593: MD Core's RESTING update configuration, established once, here.
     *
     * This replaces the FD-7593 note that used to sit in this spot -- "boot no longer forces MD
     * Core's update mode... a boot-time default would only be a second owner disagreeing with the
     * first" -- which deleted SetManualEngineUpdate() on a premise that does not hold. The lease is
     * a transient owner: it writes when a publication starts and restores when it ends, and owns
     * nothing in between. Removing the boot pin left the resting state unowned rather than moving
     * it, so a factory-imaged drive kept `source: internet` and MD Core fetched its own engines
     * three milliseconds after the license was activated. Proven on a fresh drive against Core's
     * own log; see update/application/CoreUpdateBaseline.h for the evidence.
     *
     * Placed after /license is up and before any session can exist, so it cannot race a live
     * publication's captured configuration. */
    UpdateService::Instance().EstablishCoreUpdateBaseline();

    if (false == Configuration::Instance()->IsLowHardware()) {
        if (!IsOmetascanActive()) {
            StartOmetascan();
        }
    }
}

Json::object RetrieveUpdateInfo(string apiKey);

bool ShouldUpdateFromCm();
void CheckLicenseInfoOnBoot(std::string apikey) {
    bool licenseFound = FileExists("/data/license/license.yml");
    if (!IsLicenseActive(apikey) || licenseFound) {
        if (DriveFSM::Instance().Request<void>("DeactivateLicense")) {
            // try auto activate
            DriveFSM::Instance().Request<void>("AttemptActivateLicense", []() {
                auto ret = AttemptActivateOnBoot(true);
            });
        }
    }
}

void AutorunWrapper(MsgServer::Message message);
void PeriodicCheckLicenseStatus(std::string apikey, MsgServer::Message message) {
    alwaysLogAsInfo("Start waiting license info up in 5s", 0, {});
    auto isLicenseUp = WaitFor(5, 1, IsLicenseActive, std::move(apikey)).Wait();
    if (isLicenseUp) {
        DriveFSM::Instance().Request<void>("ActivatedLicense");
        alwaysLogAsInfo("Sucessfully get license info", 0, {});
        if (!message.inPayload["skip_pin_archive"].bool_value()) {
            AutorunWrapper(message);
        }
    } else {
        alwaysLogAsError("Failed to get license info", 0, {});
    }
}

void StartBackgroundThreads() {
    // FD-2374: cannot debug step by step with current source code. debugger not stopping at breakpoints
    // Timers used in some background thread actually causes interrupt to the debugger.
    // So, just lengthen those timer in dev environment to keeps the interrupt long time to occur again
    // This solution cause huge delay to update status to UI, for example if network is down, user cannot
    // see it immediately on the drive UI. To facilitate for dev, still keep this solution
    bool devMode = false;
#ifdef MDD_DEBUG
    devMode = true;
#endif
    // Network status never ends so put on thread
    std::thread([&devMode] { PeriodicUpdateNetworkStatus(devMode ? 1000 * 60 * 60 : 2000); }).detach();
    std::thread([&devMode] { PeriodicUpdateBatteryStatus(devMode ? 1000 * 60 * 60 : 5000); }).detach();
    // Continous update the report list based on file system, adding it because gzip takes a while
    // so more important to update as reports become available. If scan is large it could be a while after.
    //std::thread([&devMode] { PeriodicUpdateReportListStatus(devMode ? 1000 * 60 * 60 : 15000); }).detach();
    std::thread([&devMode] { DiskUsageMonitoring(devMode ? 1000 * 60 * 60 : 15000); }).detach();
    std::thread([&devMode] { SocketMonitoring(devMode ? 1000 * 60 * 60 : 30000); }).detach();
    std::thread(std::bind(&PeriodicResourceUtilization, 8000)).detach();

    // Push ForensicsMedia on USB partition add/remove.
    // Event-driven via DiskMonitor::ListenForever — zero CPU between events,
    // independent thread that cannot be stopped by ClearHandlers().
    DiskMonitor::ListenForever([](DiskMonitor::EventData event) {
        if (DriveFSM::Instance().CurrentState() != "IDLE")
            return;
        bool isAdd = (event["ACTION"] == "add");
        // On remove: immediately lazy-umount the FUSE mount for the removed
        // device so /proc/mounts is clean before the delayed check runs.
        // On this system udev removes /dev/sdX during block-device teardown even
        // while the ntfs-3g FUSE daemon still holds an open fd, so /proc/mounts
        // is the only reliable indicator of an active mount. Clearing it here
        // prevents stale entries accumulating across plug/unplug cycles (the
        // kernel assigns new names sdd→sde→sdf on each re-plug; without cleanup
        // every old entry blocks detection of the real current device).
        if (!isAdd) {
            const auto devName = event.count("DEVNAME") ? event.at("DEVNAME") : std::string{};
            if (!devName.empty()) {
                std::string mpLine;
                if (Utils::SimpleSpawn(
                            simple_format(
                                    R"END(awk '$1=="/dev/%" {print $2}' /proc/mounts | head -1)END",
                                    devName),
                            mpLine) == 0 &&
                        !trim(mpLine).empty()) {
                    std::string unused;
                    Utils::SimpleSpawn(simple_format("umount -l '%'", trim(mpLine)), unused);
                    alwaysLogAsInfo("ForensicsMedia: lazily unmounted stale FUSE on remove",
                            0,
                            (json11::Json::object{ { "devName", devName },
                                    { "mountPoint", trim(mpLine) } }));
                }
            }
        }
        // "add": 800 ms lets the new FUSE mount settle before refreshing.
        // "remove": 3 s guards against rapid re-plug within the teardown window
        //           (the lazy umount above already cleaned /proc/mounts).
        std::this_thread::sleep_for(std::chrono::milliseconds(isAdd ? 800 : 3000));
        // Refresh _volumes on both add and remove so GetMountedMedia() sees
        // an accurate list on the next call.
        MediaManager::I().UpdateObjectModel();
        auto media = Forensics::GetAvailableExternalMedia();
        MsgServer::SendToAllConnection("ForensicsAutoDetected",
                json11::Json::object{ { "media", json11::Json(media) } });
        alwaysLogAsInfo("ForensicsAutoDetected: pushed on USB event",
                0, (json11::Json::object{ { "action", event["ACTION"] } }));
    });
}

bool prediction(size_t count_down) {
    if (is_mdd_version_outdated()) {
        return true;
    }

    const auto scan_type = Configuration::Instance()->GetAutorunScanType();
    std::string scan_name = "Full Scan";
    if (scan_type == AutorunScanTypeSmart) {
        scan_name = MdSettingsProxy::Instance().GetSmartScanSettings()["buttonLabel"].string_value();
        if (scan_name.empty()) {
            scan_name = "Smart Scan";
        }
    }
    std::string unit = "seconds";
    if (count_down == 1) {
        unit = "second";
    }
    InfoNotification(simple_format("Auto % starts in % %. Interact with the device to cancel.", scan_name, count_down, unit), "auto_pilot", true, 1000, false).Action();
    {
        MsgServer::SendToAllConnection("AutoRunCountdown", json11::Json::object{ { "count_down", static_cast<double>(count_down) }, { "scan_type", scan_type } });
    }

    bool skipAutoRun = Configuration::Instance()->GetNavigation();
    return skipAutoRun;
}

void check_rw_wrapper(const json11::Json::array &scan_paths, MsgServer::Message message) {
#ifdef MDD_DEBUG
    return;
#endif
    check_rw(scan_paths);
    // Send list of drives
    message.type = "HostMediaStatus";
    message.outPayload = MediaManager::I().GetMediaStatus();
    alwaysLogAsInfo("GetMediaStatus list of drives after check_rw", 0, message.outPayload);
    message.Send();
}

void TriggerSmartScanAutorun(MsgServer::Message message) {
    auto saved = MdSettingsProxy::Instance().GetSmartScanSettings().object_items();
    json11::Json::array target_path{};
    if (JsonBoolValue(saved, "useAllSystemDisk", true)) {
        auto media_list = MediaManager::I().GetMediaStatus()["mediaStatus"].array_items();
        for (const auto &ele : media_list) {
            target_path.push_back(ele["mount"].string_value());
        }
    } else {
        target_path = SelectedSmartScanPathIds(saved["paths"].array_items());
    }

    MsgServer::Message msg;
    msg.type = "TriggerScan";
    msg.connection = message.connection;
    msg.inPayload = json11::Json::object{
        { "options", json11::Json::object{ { "customScan", static_cast<int>(ScanMode::SMART_SCAN) }, { "shutdownAfter", false } } },
        { "server", "http://localhost:8008/" },
        { "target_path", target_path },
        { "bypass_popup", true }
    };
    alwaysLogAsInfo("Autorun trigger smart scan", 0, msg.inPayload);
    TriggerScanInterface(msg);
}

void Autorun(MsgServer::Message message) {
    // run monitor thread, expect all things are ready, state: IDLE
    alwaysLogAsInfo(simple_format("Autorun, current FSM state: %", DriveFSM::Instance().CurrentState()), 0, {});
    /* FD-2902 check rw when boot instead of scan */
    // std::thread([message](){
    //     auto mpoints = MediaManager::I().GetMountPoints().array_items();
    //     alwaysLogAsInfo("check rw mount point", 0, mpoints);
    //     if(!mpoints.empty()){
    //         auto ret = DriveFSM::Instance().Request<void>(eRWCheck, std::bind(&check_rw_wrapper, mpoints, message));
    //         if(!ret){
    //             alwaysLogAsError("FSM trigger check rw failed, state", 0, DriveFSM::Instance().CurrentState());
    //         }
    //     } })
    //     .detach();
    /* FD-3326 | wait for CrowdStrike done before start AutoRun */
    auto crowd_strike_duration = 3600;
    auto start = high_resolution_clock::now();
    if (false == WaitFor(crowd_strike_duration, 2, []() -> bool { return MediaManager::I().is_crowd_strike_done(); }).Wait()) {
        alwaysLogAsError(simple_format("[NOT OK] is_crowd_strike_done, timeout duration: % s", crowd_strike_duration), 0, {});
        return;
    } else {
        auto stop = high_resolution_clock::now();
        auto duration = duration_cast<seconds>(stop - start);
        alwaysLogAsInfo(simple_format("[OK] is_crowd_strike_done, waiting duration: % s", std::to_string(duration.count())), 0, {});
    }

    { /* FD-2902 check rw when boot instead of scan, after engines fully loaded.*/
        auto mpoints = MediaManager::I().GetMountPoints().array_items();
        alwaysLogAsInfo("check rw mount point", 0, mpoints);
        if (!mpoints.empty()) {
            auto ret = DriveFSM::Instance().Request<void>(eRWCheck, std::bind(&check_rw_wrapper, mpoints, message));
            if (!ret) {
                alwaysLogAsError("FSM trigger check rw failed, state", 0, DriveFSM::Instance().CurrentState());
            }
        }
    }

    if (!Configuration::Instance()->IsAutomationEnable()) {
        return;
    }

    if (Configuration::Instance()->GetTriggeredScan() || Configuration::Instance()->GetNavigation()) {
        return;
    }

    const auto serial = Utils::GetDriveSerialNumberAndMpoint().first;
    auto stop_if_smart_scan_blocked = [&serial]() -> bool {
        if (!Configuration::Instance()->IsSmartScanAutorun()) {
            return false;
        }
        if (!IsSmartScanOtpBlocked(serial, MdSettingsProxy::Instance().GetSmartScanSettings().object_items())) {
            return false;
        }
        Configuration::Instance()->SetNavigation(true);
        alwaysLogAsInfo("Autorun smart scan stopped: Smart Scan requires OTP", 0, {});
        return true;
    };

    if (stop_if_smart_scan_blocked()) {
        return;
    }

    auto duration = Configuration::Instance()->GetDuration() * 60;
    /* FD-2928 */
    auto settings = MdSettingsProxy::Instance().Settings();
    int8_t outdated_count = 0, outdated_threshold = 0;
    /* Notify LCD */
    {
        MsgServer::Message msg;
        msg.type = "NotifyLcdOnUiEnginesPage";
        msg.connection = WaitingResponse::Instance().GetConnection();
        msg.outPayload["trace_msg"] = "countdown start";
        msg.Send();
    }

    if (false == WaitFor1<std::chrono::seconds>(duration, 1, [&stop_if_smart_scan_blocked](size_t count_down) -> bool {
            if (stop_if_smart_scan_blocked()) {
                return true;
            }
            return prediction(count_down);
        }).Wait()) {
        if (false == WaitFor1<std::chrono::milliseconds>(500, 100, [&stop_if_smart_scan_blocked](size_t milisec) -> bool {
                return Configuration::Instance()->GetNavigation() || stop_if_smart_scan_blocked();
            }).Wait()) {
            if (Configuration::Instance()->IsSmartScanAutorun()) {
                TriggerSmartScanAutorun(message);
                return;
            }
            auto engine_list = FullScanEngineList().array_items();
            alwaysLogAsInfo("ToggleLightMode happen, do not trigger fullscan 11", 0, engine_list);
            if (Configuration::Instance()->IsLowHardware()) {
                // for low hardware, only run avira engine to save resource
                for (auto &engine : engine_list) {
                    auto engine_obj = engine.object_items();
                    auto engine_type = engine_obj["engine_type"].string_value();
                    auto engine_id = engine_obj["eng_id"].string_value();
                    if (engine_type == "av" && !mdd::update::SameEngine(engine_id, kSmartScanAviraEngine)) {
                        engine_obj["selective"] = false;
                        engine = engine_obj;
                    }
                }
            }
            alwaysLogAsInfo("ToggleLightMode happen, do not trigger fullscan 22", 0, engine_list);

            // trigger fullscan
            auto settings = MdSettingsProxy::Instance().Settings();
            MsgServer::Message msg;
            msg.type = "TriggerScan";
            msg.connection = message.connection;
            msg.inPayload = json11::Json::object{
                { "options", json11::Json::object{ { "customScan", 0 }, { "engine_list", engine_list }, { "shutdownAfter", false }, { "useBootSector", true }, { "useCOO", settings["coo"]["enable"].bool_value() }, { "useDeviceIntegrity", true }, { "useFirmware", true }, { "useMultiscan", true }, { "useDlp", settings["dlp"]["enable"].bool_value() }, { "useVulnerability", settings["vulnerability"]["enable"].bool_value() } } },
                { "server", "http://localhost:8008/" },
                { "target_path", json11::Json::array{} }
            };

            json11::Json::array mpoints{};
            auto media_list = MediaManager::I().GetMediaStatus()["mediaStatus"].array_items();
            for (const auto &ele : media_list) {
                mpoints.push_back(ele["mount"].string_value());
            }
            msg.inPayload["target_path"] = mpoints;
            msg.inPayload["bypass_popup"] = true;
            alwaysLogAsInfo("Autorun trigger fullscan", 0, msg.inPayload);
            TriggerScanInterface(msg);
        } else {
            alwaysLogAsInfo("ToggleLightMode happen, do not trigger fullscan", 0, {});
        }
    }
}

std::once_flag autorun_once;
void AutorunWrapper(MsgServer::Message message) {
    std::thread([&autorun_once, message]() {
        std::call_once(autorun_once, std::bind(&Autorun, message));
    }).detach();
}

// Human-readable meaning of an HTTP status code returned by MD Core, used when reporting a
// definitive set_permanent_apikey failure.
static std::string HttpCodeMeaning(uint16_t httpCode) {
    switch (httpCode) {
        case 400:
            return "Bad Request";
        case 401:
            return "Unauthorized";
        case 403:
            return "Forbidden (access denied)";
        case 404:
            return "Not Found";
        case 405:
            return "Method Not Allowed";
        case 408:
            return "Request Timeout";
        case 409:
            return "Conflict";
        case 429:
            return "Too Many Requests";
        case 500:
            return "Internal Server Error";
        case 501:
            return "Not Implemented";
        case 502:
            return "Bad Gateway";
        case 503:
            return "Service Unavailable";
        case 504:
            return "Gateway Timeout";
        default:
            return "Unexpected HTTP status";
    }
}

// Operator-facing explanation of a failed permanent-apikey registration, grouped by what
// can actually be done about it. The UI renders notification content verbatim, so this
// stays plain language while HttpCodeMeaning() carries the protocol wording into the log.
static std::string ApiKeyFailureReason(uint16_t httpCode) {
    switch (httpCode) {
        case 401:
        case 403:
            return "Scan service refused the admin credentials -- its admin password may have been changed.";
        case 404:
            return "The scan service admin API was not found -- the installed scan service version may be incompatible.";
        case 400:
        case 405:
        case 409:
            return "Scan service rejected the request -- its admin account may be in an unexpected state.";
        case 408:
        case 504:
            return "Scan service did not respond in time -- it may still be starting up or be overloaded.";
        case 429:
            return "Scan service is too busy to accept requests.";
        case 500:
        case 501:
        case 502:
        case 503:
            return "Scan service reported an internal error and is not ready to scan.";
        default:
            return "Scan service returned an unexpected response.";
    }
}

void Session(MsgServer::Message message) {
    {
        // A browser reload re-sends Session, and every message is handled on its own
        // detached thread, so this one-time boot work must be both once-only and
        // race-free. Late callers block here until the first one has finished.
        static std::once_flag coreBootFlag;
        std::call_once(coreBootFlag, [] {
            auto start = high_resolution_clock::now();
            uint16_t httpCode = 0;
            bool serviceChecked = false;
            bool serviceMissing = false;
            ApiKeySetupDiag diag;
            std::string lastDiag;
            uint32_t attempts = 0;
            while (true) {
                ++attempts;
                httpCode = set_permanent_apikey(&diag);
                if (200 == httpCode) {
                    break; // success
                }
                if (0 == httpCode) {
                    // This retries once a second for as long as Core takes to come up, so
                    // only log the reason when it changes or every 30th attempt -- enough to
                    // see a stuck cause without burying the log in identical lines.
                    auto reason = diag.ToString();
                    if (reason != lastDiag || 0 == attempts % 30) {
                        lastDiag = reason;
                        alwaysLogAsInfo(simple_format("[WAIT] MD Core not ready after % attempt(s): %", attempts, reason), 0, {});
                    }
                    // MD Core has not answered yet -- before waiting on it forever, make
                    // sure its service exists at all, and give it a nudge if it is stopped.
                    if (!serviceChecked) {
                        serviceChecked = true;
                        std::string output;
                        // Ask systemd whether it knows the unit rather than probing one unit
                        // path: this covers /etc, /run and /usr/lib, and still succeeds for a
                        // unit that is installed but disabled.
                        if (0 != Utils::SimpleSpawn("systemctl cat ometascan.service >/dev/null 2>&1", output)) {
                            serviceMissing = true;
                            FatalNotification("Scan service is not installed on this device!", false).Action();
                            alwaysLogAsError("ometascan.service is not installed -- MD Core can never come up", 0, {});
                            break;
                        }
                        if (!IsOmetascanActive()) {
                            alwaysLogAsInfo("ometascan.service is not running, starting it", 0, {});
                            StartOmetascan();
                        }
                    }
                    std::this_thread::sleep_for(std::chrono::seconds(1));
                    continue;
                }
                break; // definitive HTTP error from MD Core
            }

            if (200 == httpCode) {
                auto stop = high_resolution_clock::now();
                auto duration = duration_cast<seconds>(stop - start);
                alwaysLogAsInfo(simple_format("[OK] set_permanent_apikey, waiting duration: % s", std::to_string(duration.count())), 0, {});
#ifndef MDD_DEBUG
                SwitchEnginesToStandby();
#endif
                /* FD-7386 / FD-7810: merge the DTK-provisioned allowlist into the local skip-by-hash
                   database. Writes only to that database -- mdproxy snapshots it at the start of
                   every job -- so it needs nothing from Core and no thread of its own (at most 1000
                   rows). Kept on this once-per-boot path so it always runs before the first scan. */
                ImportWhitelistIfNeeded();
            } else if (!serviceMissing) {
                // The missing-service case already raised its own, more specific notification.
                // Keep the HTTP code in the text: it is often read off a screenshot by support.
                FatalNotification(simple_format("Cannot configure the scan service! % (HTTP %)", ApiKeyFailureReason(httpCode), httpCode), false).Action();
                alwaysLogAsError(simple_format("[NOT OK] Cannot set_permanent_apikey after % attempt(s), http code: % (%) -- %",
                                         attempts, httpCode, HttpCodeMeaning(httpCode), diag.ToString()),
                        0, {});
            }

            if (Configuration::Instance()->IsLowHardware()) {
                alwaysLogAsInfo("low hw disable all engine", 0, {});
                ToggleAllEngines(false);
            }
            mdd::ApplyLogLevel(Configuration::Instance()->GetLogLevel());
            // SendSession waits on this call_once block, and collecting MD Core support
            // data tars all of /var/log/ometascan -- minutes on a device with large
            // engine logs. Run it as a background snapshot so the UI is not held on
            // the loading screen; a user-requested support-package generation preempts
            // it instead of queueing behind it.
            MdCoreSppRunner::Instance().RunBackground();
        });
    }
    // kill ui when mdd removed
    alwaysLogAsInfo("start mdd removed handler", 0, {});
    system("/os/prod-scripts/killui-when-mdd-removed.sh &");

    WaitingResponse::Instance().SetConnection(message.connection);
    std::thread([]() { MediaManager::I().GetCrowdStrikeAndNotify(); }).detach();
    alwaysLogAsInfo("[Session]", 0, {});
    InitPhase(message);
    // hang until we get an apikey as proof core is up
    string apikey = RetrieveAPIKey();
    logMessage("recieved an apikey from core");
    CheckLicenseInfoOnBoot(apikey);
    message.inPayload["skip_pin_archive"] = true;
    std::thread(std::bind(&PeriodicCheckLicenseStatus, apikey, message)).detach();

    // Session properties
    SendSession(message, apikey);
    message.type = "CanUpdateEngine";
    /* FD-7244: the hardware gate only. The full answer includes whether a download source can be
     * reached, and probing one here would charge an air-gapped drive a connect timeout on the path
     * that brings its UI up. The Engines page requests the full answer when it mounts.
     *
     * The decision is logged by the callee. It used to be logged here, from `message.outPayload`
     * after the call -- but Message is taken BY VALUE, so this scope's copy was never written and
     * the line printed `{}` on every boot for as long as it existed. */
    SendEngineDeploymentGate(message);
    if (!IsValidDrive()) {
        alwaysLogAsError("This is not an OPSWAT authentic device. You may be a victim of software counterfeiting.", 0, {});
        DriveFSM::Instance().Request<void>("WrongDrive");
        FatalNotification("This is not an OPSWAT authentic device. You may be a victim of software counterfeiting.").Action();
    }

    if (!ResourceMonitor::IsSufficientMemory()) {
        alwaysLogAsError("Insufficient memory. This system does not meet our minimum requirements.", 0, {});
        FatalNotification("Insufficient memory. This system does not meet our minimum requirements.", false, true, "insufficient_memory", NotifyPriority::INDEX_INSUFFICIENT_MEMORY).Action();
    }

    // Send list of drives
    message.type = "HostMediaStatus";
    message.outPayload = MediaManager::I().GetMediaStatus();
    message.Send();

    alwaysLogAsInfo("Session GetMediaStatus list of drives", 0, message.outPayload);

    // Send list of Encryption types
    message.type = "HostMediaEncTypes";
    message.outPayload = MediaManager::I().GetMediaEncTypes();
    message.Send();
    alwaysLogAsInfo("Session GetMediaEncTypes list of drives", 0, message.outPayload);

    SendNetworkStatus(true);
    BatteryState(true);
    MDDVersionOutdated(message);
    Configuration::Instance()->SetOutdated(is_mdd_version_outdated());

    //#ifndef MDD_DEBUG
    if (IsLicenseActive(apikey)) {
        alwaysLogAsInfo("[Session] update engine", 0, {});
        std::thread(&UpdateEngineOnBootWrapper, "session_established").detach();
        AutorunWrapper(message);
    }
    //#endif

    // Preconfiguration
    if (IgnitionConfig::Instance().IsActive()) {
        IgnitionConfig::Instance().Process(message);
    }

    // if (MVPUI::Instance().MonitorAvailable() && MVPUI::Instance().CurrentState() == MDDScenarior::NetworkConnection) {
    //     MVPUI::Instance().ChangeState(MDDScenarior::BackendStartup, {});
    // }
    /* FD-7929: before OCM, so a profile applied on the first sync already has someone to connect to
     * the MFT integrations it brings. */
    mdd::vault::VaultStatusMonitor::Instance().Start();

    //Connect OMC
    std::thread(std::bind([](const MsgServer::Message &message) {
        mdd::ocm::OcmService::Instance().OnBoot(message);
        Utils::CopyConfigurationAndSettings();
        /* FD-7569: last, so an unreachable CM in the ignition file cannot delay the boot work
         * above, and only after OnBoot has restored an existing enrollment -- a drive that is
         * already managed must ignore the file rather than re-enroll on every boot. */
        OcmHandler::AutoEnrollFromIgnitionFile(message);

        /* FD-7569: the ignition file has now been read by every consumer -- OTP and Wi-Fi from
         * RunMdd, the licence key from CheckLicenseInfoOnBoot above, Central Management on the line
         * before this one -- so it is deleted here, and NOWHERE EARLIER. Anything that moves this
         * call up strands a later consumer with a file that is already gone.
         *
         * It carries the CM registration code, the licence activation key and the Wi-Fi password
         * in cleartext on a partition any Windows machine can read, and none of them has a reason
         * to outlive the boot that consumed them.
         *
         * Deleting unconditionally, not only on success, is the deliberate part: a drive whose
         * enrollment failed does NOT retry from the file on the next boot. Leaving the credentials
         * behind for an automatic retry would mean a drive that could not reach its CM keeps a
         * readable copy of the code indefinitely. */
        const auto removed = ignition::Ini::Remove();
        alwaysLogAsInfo("[Ignition] ignition file consumed", 0,
                (json11::Json::object{ { "path", std::string{ ignition::kIgnitionFilePath } },
                        { "removed", removed } }));
    },
                        message))
            .detach();

    std::thread([]() {
        ReportManager::Instance().GetAllReport();
    }).detach();
    std::thread([]() {
        json11::Json::object device_info;
        GetDeviceInfo(device_info);
        alwaysLogAsInfo("device_info", 0, device_info);
    }).detach();
}

void SetActiveLanguage(MsgServer::Message message) {
    if (!RestrictionCheckPassed(message, "SetActiveLanguage"))
        return;
    auto lang = message.inPayload;
    if (lang["language"].string_value().empty()) {
        logError("Set language failed, language is empty", 1);
        message.outPayload = Json::object{ { "success", false } };
    } else {
        /* FD-8195: the language is Central Management's to set on a drive it owns (the vPack's
         * Preferences tab), so this goes through the same boundary as every settings save. */
        mdd::ocm::LocalConfigurationChange change;
        change.settings_merge = json11::Json::object{
            { "general", json11::Json::object{ { "language", lang["language"].string_value() } } },
        };
        if (const auto written = mdd::ocm::LocalConfigurationWriter::Instance().Write(change); written.Refused()) {
            RefuseManagedSettingsWrite(message, written);
            return;
        }

        logMessage("Set language successfully");
        message.outPayload = Json::object{ { "success", true } };
    }

    message.Send();
}

void OpenNetworkSettings(MsgServer::Message message) {
    message.Send(); /* notify to LCD */
    NetworkManager::OpenNetworkSettings();
}

/* void GetLastEventLogs(MsgServer::Message message) {
    json11::Json::array fileInfo;
    {
        auto& bfs = scan::blockedFiles.lock();
        for(auto& bf : bfs) {
            fileInfo.push_back(bf);
        }
        scan::blockedFiles.unlock();
    }

    message.type = "GetLastEventLogs";
    message.outPayload["file_info"] = fileInfo;
    message.Send();
} */

void QueryScan(MsgServer::Message message);

// bool QueryResult(MsgServer::Message message) {
//     auto mdproxy_result = Oesis::QueryInfectionScanStatusById(*mdproxy, CurrentScan()->JobId());

//     CurrentScan()->ParsingResult(message, mdproxy_result["result"]["details"].object_items());
//     return mdproxy_result["result"]["processing_finished"].bool_value();
// }

void StartMediaUnlockStatus(MsgServer::Message message) {
    auto pVol = MediaManager::I().GetVolume(message.inPayload["driveID"].string_value());
    if (pVol.IsEmpty()) {
        logError(simple_format("Received invalid driveId={%}", message.inPayload["driveID"].string_value()), 1);
        message.type = "StartMediaUnlockStatus";
        message.outPayload = Json::object{ { "success", false },
            { "message", "Invalid Drive ID" } };
        message.Send();
        return;
    }

    pVol._password = message.inPayload["drivePassword"].string_value();
    pVol.SetKey(message.inPayload["driveKey"].string_value());
    logWrite(LogLevel::info, 0, simple_format("Start media unlock: driveID={%}, encType={%}, password={%}, key={%}", pVol.GetDriveId(), pVol.GetMediaTypeStr(), pVol._password.empty() ? "" : "censored", message.inPayload["driveKey"].string_value().empty() ? "" : "censored"), 0);

    // Overwrite auto detect decryption by user's choice
    if (message.inPayload["encryptionType"].string_value() != pVol.GetMediaTypeStr()) {
        logWrite(LogLevel::info, 0, simple_format("User changed enc type from {%} to {%}", pVol.GetMediaTypeStr(), message.inPayload["encryptionType"].string_value()), 0);
        pVol.SetMediaType(message.inPayload["encryptionType"].string_value());
    }

    MediaManager::I().DecryptAndMount(pVol);
    pVol = MediaManager::I().GetVolume(pVol.GetDriveId());

    if (pVol.GetDecryptFailureUiMsg().empty()) { // Successfully
        logWrite(LogLevel::info, 0, "Decrypt and mount successfully! Response success to UI.", 0);
        // Response
        message.type = "StartMediaUnlockStatus";
        message.outPayload = Json::object{ { "success", true } };
        message.Send();

        // Refresh drives status
        message.type = "HostMediaStatus";
        message.outPayload = MediaManager::I().GetMediaStatus();
        message.Send();
        if (pVol.GetFsTypeInfo() == "BitLocker") {
            std::string mpoint = pVol.GetMountPoint();
            message.type = "CrowdStrikeDetectBegin";
            message.outPayload.clear();
            message.outPayload["mpoint"] = mpoint;
            message.Send();
            MediaManager::I().CrowdStrikeFinding(mpoint, true);
        }

        alwaysLogAsInfo("StartMediaUnlock, success, GetMediaStatus Drives", 0, message.outPayload);
        // check if mounted volume is a OS volume, if true, get it system OS version and hostname
        Utils::GetSystemOSName(true, pVol.GetMountPoint());
        Utils::GetSystemHostname(true, pVol.GetMountPoint());
    } else { // Failed
        logError("Decrypt and mount failed! Response failed to UI.", 0);
        // Response
        message.type = "StartMediaUnlockStatus";
        message.outPayload = Json::object{ { "success", false },
            { "message", pVol.GetDecryptFailureUiMsg() } };
        message.Send();
    }
}

void StopMediaUnlockStatus(MsgServer::Message message) {
    auto pVol = MediaManager::I().GetVolume(message.inPayload["driveID"].string_value());
    if (pVol.IsEmpty()) {
        logError(simple_format("Received invalid driveId={%}", message.inPayload["driveID"].string_value()), 1);
        message.type = "StopMediaUnlockStatus";
        message.outPayload = Json::object{ { "success", false },
            { "message", "Invalid Drive ID" } };
        message.Send();
        return;
    }

    logWrite(LogLevel::info, 0, simple_format("Stop media unlock: driveID={%}, encType={%}", pVol.GetDriveId(), pVol.GetMediaTypeStr()), 0);

    // Stop decrypting
    MediaManager::I().Unmount(pVol);

    // Update all drives status
    message.type = "StopMediaUnlockStatus";
    message.outPayload = Json::object{ {} };
    message.Send();
}

std::string GetMinCMVersionFromYml(const std::string &mddYmlPath) {
    namespace fs = std::filesystem;
    std::string minCMVersion;
    if (!fs::exists(mddYmlPath)) {
        return minCMVersion;
    }
    std::ifstream stream(mddYmlPath);
    if (!stream.is_open()) {
        alwaysLogAsError("Could not find yml package file" + mddYmlPath, 0, {});
        return minCMVersion;
    }
    std::stringstream ymlStream;
    ymlStream << stream.rdbuf();
    stream.close();
    std::string ymlContent = ymlStream.str();
    auto pos = ymlContent.find("min_cm_ver:", 0);
    if (pos == std::string::npos) {
        alwaysLogAsError("Could not find min_cm_ver info in drive yml package", 0, {});
        return minCMVersion;
    }
    pos += std::string{ "min_cm_ver:" }.size();
    minCMVersion = ymlContent.substr(pos, ymlContent.find('\n', pos) - pos);
    minCMVersion.erase(std::remove_if(minCMVersion.begin(), minCMVersion.end(), [](unsigned char c) {
        return !(std::isdigit(c) || (c == '.'));
    }),
            minCMVersion.end());
    return minCMVersion;
}

void SetMinCentralManagementVersion(void) {
    auto minVersion = GetMinCMVersionFromYml("/data/updates/upgrades/" + GetYmlPackageName());
    mdd::ocm::OcmService::Instance().UpdateMinCmVersionFromPackage(minVersion);
}

void CheckLowHardwareCondition() {
    uint64_t lightmodeMemCondition = (uint64_t)4 * (uint64_t)1024 * (uint64_t)1024 * (uint64_t)1024;
    if (ResourceMonitor::GetTotalRam() <= lightmodeMemCondition) {
        alwaysLogAsInfo("CheckLowHardwareCondition - low hw", 0, {});
        Configuration::Instance()->SetLowHardware(true);
    } else {
        Configuration::Instance()->SetLowHardware(false);
    }
}

json11::Json OfflineLicense(string apiKey) {
    logWrite(LogLevel::info, 0, "Attempting offline license activation using /data/license/license.yml", 0);
    string method = "POST";
    string url = R"END(http://localhost:8008/admin/license)END";
    Curl::headers_t headers;
    ifstream licenseFile("/data/license/license.yml");

    if (!licenseFile || !licenseFile.is_open() || licenseFile.fail()) {
        logWrite(LogLevel::info, 0, "COULD NOT OPEN /data/license/license.yml FAILING", 0);
        return {};
    }

    std::stringstream buffer;
    buffer << licenseFile.rdbuf();
    licenseFile.close();

    auto licenseFileDebug = buffer.str();
    logWrite(LogLevel::info, 0, simple_format("/data/license/license.yml contents: %", licenseFileDebug), 0);

    buffer.seekg(0, std::ios::beg);

    headers["apikey"] = apiKey;
    headers["content-type"] = "application/json; charset=utf-8";
    headers["accept"] = "application/json";
    headers["accept-charset"] = "utf-8, iso-8859-1";
    json11::Json res = PerformCurlRequest(method, url, headers, buffer, LogLevel::info, true);

    alwaysLogAsInfo("Offline activation dump", 0, res);

    licenseFile.close();
    return res.object_items();
}

json11::Json::object WriteYamlLicense(std::string yaml) {
    alwaysLogAsInfo("[WriteYamlLicense]", 0, {});
    std::error_code ec;
    fs::create_directories("/data/license", ec);

    /* FD-7958: the previous licence is COPIED aside and the new one replaces it atomically. It used
     * to be moved away first and the new file written in place, so for that window there was no
     * licence at all, then a partial one -- and every reader in between (the licensed engine
     * inventory, Smart Scan, the OCM licence push) saw a drive entitled to nothing. */
    if (FileExists("/data/license/license.yml")) {
        fs::copy_file("/data/license/license.yml", "/data/license/prev_license.yml", fs::copy_options::overwrite_existing, ec);
        if (ec) {
            alwaysLogAsError("Could not keep the previous license file", 0, ec.message());
        } else {
            logWrite(LogLevel::info, 0, "New license file generated, previous has been kept.", 0);
        }
    }
    if (!Utils::WriteFileDurably("/data/license/license.yml", yaml)) {
        alwaysLogAsError("Could not write the license file", 0, {});
    }

    return {};
}

void SendWsLicenseMsg(MsgServer::Message message, json11::Json::object payload) {
    message.type = "ActivateLicense";

    // FD-7762: the text in this payload is MD Core's or the Activation Server's own words. Every license result goes
    // out through here, so it is made plain (valid UTF-8, one line, short) in this one place before it reaches the UI.
    payload = Utils::PlainLicenseErrorPayload(std::move(payload));

    bool success = payload["success"].bool_value();
    if (success) {
        // Carry the freshly-activated license type back with the result so the
        // UI can refresh the license panel immediately, without waiting on the
        // follow-up Session message.
        payload["product_type"] = static_cast<int>(Utils::License::GetProductType());
    }

    message.outPayload = payload;
    message.Send();
    alwaysLogAsInfo("Sending ActivateLicense - payload", 0, payload);

    logWrite(success ? LogLevel::info : LogLevel::error, 0, "activation result", message.outPayload);

    if (success) { // Notify settings changed
        UpdateLicenseSettings();
        SendSession(message, RetrieveAPIKey());
        // A new license means a new engine set, and CM only ever saw the one from
        // enrollment. Detached because the POST goes to a remote CM and must not
        // hold the activation request open on a slow or unreachable server.
        std::thread([]() { mdd::ocm::OcmService::Instance().PushLicenseIfConnected(); }).detach();
    }
}

std::string RunActivation(string url, Curl::httpRequest &httpReq) {
    alwaysLogAsInfo("[RunActivation]", 0, {});
    uint32_t iteration = 0;
    while (true) {
        if (!CurlRetry::ShouldRetryCurl(CurlRetry::CallOrigin::getServerConnectionStatus, httpReq, iteration)) {
            break;
        }
        Curl::CurlLib::getInstance()->Request(httpReq);
    }

    std::stringstream stream;
    stream << httpReq.response.rdbuf();
    std::string retVal = stream.str();

    return retVal;
}

void HandleActivationErrorIfPresent(MsgServer::Message message, Curl::httpRequest httpReq, std::string response) {
    alwaysLogAsInfo("[HandleActivationErrorIfPresent]", 0, {});
    using namespace json11;

    // Core returns a 200 for error cases with a json body with error: key at root
    // retVal["error"] is displayed in UI

    auto reportErr = [&message, &httpReq, &response](string logErr, string userErr = "", Json j = Json::object{}) {
        logWrite(LogLevel::error, 0, logErr, j);
        // FD-7762: the reason the Activation Server gave travels with the status code, so the UI can show it
        auto retVal = Utils::WithErrorReason(CurlRetry::CreateErrorJson(httpReq.respCode, httpReq.errorCode, logErr), response).object_items();
        retVal["error"] = userErr.empty() ? logErr : userErr;
        SendWsLicenseMsg(message, retVal);
    };

    auto curlError = CurlRetry::ShouldReportError(CurlRetry::CallOrigin::getServerConnectionStatus, httpReq, response);
    if (curlError != nullptr) {
        reportErr("getServerConnectionStatus error");
        return;
    }

    // Check if it parses to JSON and error: key is present
    std::string err;
    auto parsedResponse = Json::parse(response, err);

    if (!parsedResponse["error"].is_null()) {
        reportErr(simple_format("Activation Server Error: %", parsedResponse["error"].string_value()), "", parsedResponse);
        return;
    }

    using namespace Utils::License;
    using namespace std;

    stringstream ss;
    ss.str(response);
    auto lic = ExtractProductId(ParseYaml(ss));

    if (lic["valid_for_mdd"].bool_value()) // only write license file for MDD product sku
        WriteYamlLicense(response);

    auto retVal = OfflineLicense(RetrieveAPIKey()).object_items();
    SendWsLicenseMsg(message, retVal);
}

bool KeyActivation(MsgServer::Message message) {
    alwaysLogAsInfo("[KeyActivation]", 0, {});
    string deploymentId = Utils::GetDeploymentId();
    const string activKey = message.inPayload["activation_key"].string_value();

    // FD-7423: the Deployment ID is not printed anywhere on the device, but the drive's
    // serial number is (on the box, on the frame). Send it as the activation comment so
    // support can tell from the AS console which physical drive to deactivate. AS trims
    // the value and refreshes it on re-activation (AS-1929, AS 1.18.6). The param is
    // absent when the serial is unknown -- an empty comment would blank out whatever the
    // previous activation recorded.
    string comment;
    const auto driveSerial = Utils::GetDriveSerialNumberAndMpoint().first;
    if (!driveSerial.empty()) {
        comment = simple_format("&comment=%", Utils::urlEncode(driveSerial));
    } else {
        alwaysLogAsError("[KeyActivation] drive serial number unavailable, activating without a comment", 0, {});
    }

    // Production server
    string url = simple_format("https://activation.dl.opswat.com/activation?key=%&deployment=%&quantity=1&drive=true%", activKey, deploymentId, comment);

    // Dev server
    // string url = simple_format("http://54.184.210.62:8038/activation?key=%&deployment=%&quantity=1&drive=true%", activKey, deploymentId, comment);

    string method = "GET";
    Curl::headers_t headers;
    stringstream reqBody;
    stringstream resBody;
    Curl::httpRequest httpReq = { method, url, reqBody, headers, resBody };

    auto response = RunActivation(url, httpReq);
    HandleActivationErrorIfPresent(message, httpReq, response);
    return (httpReq.respCode == 200);
}

json11::Json DeactivateLicense();
void ActivateLicense_caller(MsgServer::Message message) {
    if (!IsValidDrive()) {
        alwaysLogAsError("This is not an OPSWAT authentic device. You may be a victim of software counterfeiting.", 0, {});
        FatalNotification("This is not an OPSWAT authentic device. You may be a victim of software counterfeiting.").Action();
        return;
    }

    if (IsLicenseActive(RetrieveAPIKey())) {
        // Deactivate license
        bool deactivatedSuccess = false;
        if (!DriveFSM::Instance().Request<void>("DeactivateLicense", [&message, &deactivatedSuccess]() {
                auto response = DeactivateLicense();
                deactivatedSuccess = response["success"].bool_value();

                logWrite(LogLevel::debug, 0, "deactivation result", response);
            })) {
            return;
        }
    }
    bool api_req = true;
    auto reqSuccess = DriveFSM::Instance().Request<void>("AttemptActivateLicense", [&message, &api_req]() {
        api_req = KeyActivation(message);
    });
    if (!reqSuccess) {
        message.outPayload = json11::Json::object{
            { "error", "Cannot activate license" }
        };
        message.Send();
        return;
    }
    alwaysLogAsInfo("[ActivateLicense_caller] http request result", 0, api_req);
    if (api_req) {
        PeriodicCheckLicenseStatus(RetrieveAPIKey(), message);
    }

    if (!IsLicenseActive(RetrieveAPIKey())) { // restore previous license when apply new license failed
        DriveFSM::Instance().Request<void>("AttemptActivateLicense", [&message]() {
            auto apikey = RetrieveAPIKey();
            OfflineLicense(apikey);
        });
        PeriodicCheckLicenseStatus(RetrieveAPIKey(), message);
    } else {
        alwaysLogAsInfo("[ActivateLicense_caller] update engine", 0, {});
        std::thread(&UpdateEngineOnBootWrapper, "license_activation_callback").detach();
    }
}

void ActivateLicense(MsgServer::Message message) {
    if (!RestrictionCheckPassed(message, "ActivateLicense"))
        return;
    alwaysLogAsInfo("[ActivateLicense] key input", 0, {});
    static RequestController<MsgServer::Message> controller(ActivateLicense_caller);
    controller.Exec(message);
}

std::string DeploymentIdActivation(int &curl_error_code, int &http_code, bool &deploymentIdActivationError) { // Attempt to see if this deployment ID is registered already for drive. If so retrieve license and
    // activate with it.
    // http://54.184.210.62:8038/drive/activation?deployment=<deploymentid>

    logMessage("Attempting Activation based on USB Deployment ID");

    string deploymentId = Utils::GetDeploymentId();
    logWrite(LogLevel::info, 0, simple_format("Deployment ID retrieved: %", deploymentId), 0);

    // Production server
    string url = simple_format("https://activation.dl.opswat.com/drive/activation?deployment=%", deploymentId);

    // Dev server
    // string url = simple_format("http://54.184.210.62:8038/drive/activation?deployment=%", deploymentId);

    string method = "GET";
    Curl::headers_t headers;
    stringstream reqBody;
    stringstream resBody;
    Curl::httpRequest httpReq = { method, url, reqBody, headers, resBody };

    auto response = RunActivation(url, httpReq);
    curl_error_code = httpReq.errorCode;
    http_code = httpReq.respCode;

    // Check for "error": key as shortcut to avoid parsing as JSON. Stupid AS is returning a 200 with an error in their pattern
    // but if it finds the deployment_id then it returns a YAML. This would require a bunch of logic on parsing two types, so shortcut
    // is just a .find("\""error\":") , may want to fix later
    // deploymentIdActivationError = response.find("\"error\":") != string::npos;
    // if (!deploymentIdActivationError) {
    //     EngineUpdateRestRequest(); // Succesful activation, send engine update
    // }

    return response; // Can be used directly if we want to handle error ourselves and not within UI response context
}

/* FD-7569 -- activation from a key the admin wrote into the ignition file.
 *
 * Deliberately a sibling of DeploymentIdActivation rather than a caller of KeyActivation: that one
 * takes a MsgServer::Message so it can push the Activation Server's error text into a UI dialog the
 * operator is looking at. On an unattended boot there is no dialog and nobody reading it, so the
 * same failure has to become a log line instead. The URL, the quantity and the FD-7423 serial
 * comment are identical -- the Activation Server cannot tell the two apart, and should not.
 */
std::string IgnitionKeyActivation(const std::string &activationKey, int &curl_error_code, int &http_code) {
    const auto deploymentId = Utils::GetDeploymentId();

    std::string comment;
    const auto driveSerial = Utils::GetDriveSerialNumberAndMpoint().first;
    if (!driveSerial.empty()) {
        comment = simple_format("&comment=%", Utils::urlEncode(driveSerial));
    } else {
        alwaysLogAsError("[IgnitionKeyActivation] drive serial unavailable, activating without a comment", 0, {});
    }

    const auto url = simple_format("https://activation.dl.opswat.com/activation?key=%&deployment=%&quantity=1&drive=true%",
            activationKey, deploymentId, comment);

    std::string method = "GET";
    Curl::headers_t headers;
    std::stringstream reqBody;
    std::stringstream resBody;
    Curl::httpRequest httpReq = { method, url, reqBody, headers, resBody };

    /* The key is a credential on a partition anyone can read. Its length is the most that may be
     * logged -- and the URL carries it, so the URL must not be logged either. */
    alwaysLogAsInfo("[IgnitionKeyActivation] activating from the ignition file", 0,
            (json11::Json::object{ { "deployment_id", deploymentId }, { "key_length", static_cast<int>(activationKey.size()) } }));

    auto response = RunActivation(url, httpReq);
    curl_error_code = httpReq.errorCode;
    http_code = httpReq.respCode;
    return response;
}

/* Empty when the ignition file is absent or carries no [LICENSE] key -- both the ordinary case. */
std::string IgnitionActivationKey() {
    const auto ini = ignition::Ini::Read();
    if (!ini) {
        return {};
    }
    auto key = ini->Value(ignition::kSectionLicense, "activation_key");
    if (key.empty()) {
        key = ini->Value(ignition::kSectionLicense, "key");
    }
    return key;
}

json11::Json DeactivateLicense() {
    logWrite(LogLevel::info, 0, "Starting DeactivateLicense().", 0);
    stringstream requestBody;
    Curl::headers_t headers;
    auto apiKey = RetrieveAPIKey();
    headers["apikey"] = apiKey;
    headers["content-type"] = "application/json; charset=utf-8";
    headers["accept"] = "application/json";
    headers["accept-charset"] = "utf-8, iso-8859-1";

    string url = R"(http://localhost:8008/admin/license/deactivation)";
    string method = "POST";

    // Request
    return PerformCurlRequest(method, url, headers, requestBody);
}

void DeactivateLicense(MsgServer::Message message) {
    if (true == Configuration::Instance()->IsLowHardware()) {
        WarningNotification("License deactivation is not available when booting from low spec hardware").Action();
        return;
    }
    logWrite(LogLevel::info, 0, "DeactivateLicense() initiated from UI.", 0);
    auto deactivatedSuccess = false;

    if (!DriveFSM::Instance().Request<void>("DeactivateLicense", [&message, &deactivatedSuccess]() {
            auto response = DeactivateLicense();
            deactivatedSuccess = response["success"].bool_value();

            // Response result
            logWrite(LogLevel::debug, 0, "deactivation result", response);
            message.type = "DeactivateLicense";
            message.outPayload = response.object_items();
            message.Send();
        })) {
        return;
    }

    if (!deactivatedSuccess) {
        DriveFSM::Instance().Request<void>("ActivatedLicense");
    }
}

void GenerateSupportPackage(MsgServer::Message message) {
    { /*early response to notify LCD */
        auto tmp_msg = message;
        tmp_msg.type = "GenerateSupportPackage_early";
        tmp_msg.Send();
    }

    int res = GenerateSupportPackageCaller(message);
    message.type = "GenerateSupportPackage";
    // res: 0 = generated, positive = canceled by the user, negative = failed to start.
    // Cancel is reported separately so the UI does not show a failure for a user decision.
    message.outPayload = Json::object{ { "success", res == 0 }, { "canceled", res > 0 } };
    message.Send();
}

void CancelGenerateSupportPackage(MsgServer::Message message) {
    int res = CancelGenerateSupportPackage();
    message.outPayload = Json::object{ { "success", res == 0 ? true : false } };
    message.Send();
}

void Response(MsgServer::Message message) {
    { /* send to LCD wsclient */
        auto tmp_msg = message;
        tmp_msg.type = "Response_early";
        tmp_msg.outPayload = tmp_msg.inPayload;
        tmp_msg.Send();
    }
    if (message.inPayload["idle"].bool_value()) {
        return;
    }
    std::string msg_id = message.inPayload["msg_id"].string_value();
    WaitingResponse::Instance().UpdateElement(msg_id, message.inPayload);
}

void SetEulaSampleSharing(MsgServer::Message message) {
    auto payload = message.inPayload;
    auto sample_sharing = payload["sampleSharing"].bool_value();
    auto eula_accepted = payload["eulaAccepted"].bool_value();
    Configuration::Instance()->SetSkippedEula(true);

    /* The device's fields, never OCM-owned -- still written through the one boundary every operator
     * settings write uses, so there is no handler that writes settings around it. */
    mdd::ocm::LocalConfigurationChange change;
    change.settings_merge = json11::Json::object{
        { "general", json11::Json::object{ { "sample_sharing", sample_sharing }, { "eula_accepted", eula_accepted } } },
    };
    if (const auto written = mdd::ocm::LocalConfigurationWriter::Instance().Write(change); written.Refused()) {
        RefuseManagedSettingsWrite(message, written);
        return;
    }
    message.outPayload = Json::object{ {} };
    message.Send();
}

json11::Json AttemptActivateOnBoot(bool skip) {
    logWrite(LogLevel::info, 0, "Starting License Activate On Boot.", 0);
    auto apikey = RetrieveAPIKey();
    json11::Json retVal;
    int curl_error_code = 0;
    int http_code = 0;
    bool success = false;

    if (!skip) {
        auto licenseInfo = RetrieveLicenseInfo(apikey);
        alwaysLogAsInfo("On Boot CURRENT LICENSE DETAILS", 0, licenseInfo);
        if (licenseInfo["days_left"].number_value() > 0) {
            logWrite(LogLevel::info, 0, "On Boot License ALREADY ACTIVE, ending.", 0);
            UpdateLicenseSettings();
            return json11::Json(json11::Json::object({ { "success", true } }));
        }
    }

    // Does license file exist?
    bool licenseFound = FileExists("/data/license/license.yml");
    if (licenseFound) {
        logWrite(LogLevel::info, 0, "On Boot FOUND existing license key.", 0);
        auto isLicenseValid = VerifyGenericYamlFile(License::UserLocation(), ASPublicKey());
        if (!isLicenseValid) {
            logWrite(LogLevel::error, 0, "Failed to verify license file", 0);
            FatalNotification("The product remains activated, but the license file could not be applied due to an issue with its contents.").Action();
            return json11::Json::object{
                { "success", true },
                { "error_msg", "invalid license" }
            };
        }

        // Deactivate first, activations have to be paired so insure Core is ready for a new activation.
        // Disregard response.
        if (!skip) {
            DeactivateLicense();
        }

        // Bug in core not accepting license sometimes, try it 5 times just to make sure
        int retryCount = 0;
        logWrite(LogLevel::info, 0, "Beginning offline activation loop 5 times", 0);
        while (!success && retryCount < 5) {
            logWrite(LogLevel::info, 0, simple_format("Offline activation retry count: %", retryCount), 0);
            retVal = OfflineLicense(apikey);
            success = retVal["success"].bool_value();
            logWrite(LogLevel::info, 0, simple_format("Offline license activate success value: %", success), 0);
            if (!success) {
                curl_error_code = retVal["infect_error"]["curl_error_code"].number_value();
                http_code = retVal["infect_error"]["http_code"].number_value();
                logWrite(LogLevel::info, 0, simple_format("Offline license activate failed, curl_error: %, http_code: %", curl_error_code, http_code), 0);
                this_thread::sleep_for(1s);
            } else {
                // If we just reactivated a license then trigger an engine update
                UpdateLicenseSettings();
                // EngineUpdateRestRequest();
            }

            retryCount++;
        }
    } else
        logWrite(LogLevel::info, 0, "On Boot DID NOT find existing license key.", 0);

    // auto debug = Json(retVal).dump();

    // Sample bad response
    // "{\"infect_error\": {\"curl_error_code\": 0, \"error_msg\": \"getServerConnectionStatus error\", \"http_code\": 400}}"

    // Adjusting, to trust http response code, there is a bug here where the DB doesn't get updated in time for a IsLicenseActive call
    // Don't want to deal with waiting for it to update since its non-deterministic.
    if ((!licenseFound) || (!success)) {
        bool deploymentIdActivateError = false;
        std::string response;

        /* FD-7569: an activation key in the ignition file is tried FIRST, and the deployment-id
         * lookup below stays as the fallback. Order matters in one direction only -- a drive whose
         * deployment is already registered would activate either way, but a drive that is NOT
         * registered has nothing except the key the admin wrote, and asking the Activation Server
         * about an unknown deployment first only costs a round trip before the same answer. */
        const auto ignitionKey = IgnitionActivationKey();
        bool ignitionKeyUsed = false;
        if (!ignitionKey.empty()) {
            response = IgnitionKeyActivation(ignitionKey, curl_error_code, http_code);
            ignitionKeyUsed = (curl_error_code == 0 && http_code == 200);
            if (!ignitionKeyUsed) {
                alwaysLogAsError(simple_format("[AttemptActivateOnBoot] ignition activation key rejected, curl_error: %, http_code: %",
                                         curl_error_code, http_code),
                        0, {});
                WarningNotification("The activation key in the configuration file on this drive was not accepted",
                        "license_ignition_key")
                        .Action();
            }
        }

        if (!ignitionKeyUsed) {
            response = DeploymentIdActivation(curl_error_code, http_code, deploymentIdActivateError);
        }

        if (!deploymentIdActivateError && curl_error_code == 0 && http_code == 200) { // Success
            logWrite(LogLevel::info, 0, simple_format("Deployment ID Activation SUCCESS, retrieve license.yml, curl_error: %, http_code: %", curl_error_code, http_code), 0);

            auto ignored = WriteYamlLicense(response);
            retVal = OfflineLicense(apikey);

            curl_error_code = retVal["infect_error"]["curl_error_code"].number_value();
            http_code = retVal["infect_error"]["http_code"].number_value();
            logWrite(LogLevel::info, 0, simple_format("Deployment ID Activation, post license.yml, OfflineLicense status, curl_error: %, http_code: %", curl_error_code, http_code), 0);

            if (http_code == 200) {
                // Insure that IsLicenseActive shows as correct, we know it was accepted, so try 5 times for 5s until it shows good
                // before moving on and starting UI session

                auto retryCount = 0;
                while (retryCount < 5) {
                    auto licenseActive = IsLicenseActive(apikey);
                    if (licenseActive)
                        break;

                    this_thread::sleep_for(1s);
                    retryCount++;
                }
            }

            // We just accepted a new license to update the engine, they are on manual now
            UpdateLicenseSettings();
            // EngineUpdateRestRequest();
        } else {
            logWrite(LogLevel::info, 0, simple_format("Deployment ID Activation FAILED, retrieve license.yml, curl_error: %, http_code: %, response: %", curl_error_code, http_code, response), 0);
            // FD-7762: this used to send the UI an empty reply (or nothing), so "Check for License" could not say
            // whether the Activation Server was unreachable, refused the request, or gave a reason. Unless MD Core
            // already refused the license on file above (its reason is in retVal), report what the server answered.
            if (retVal.is_null()) {
                retVal = Utils::WithErrorReason(CurlRetry::CreateErrorJson(http_code, curl_error_code, "getServerConnectionStatus error"), response);
            }
        }
    }
    // If license fails on startup its okay, Drive displays UI screen for user to enter Activation Key and remediate.

    return retVal;
}

void StartAutoLicense(MsgServer::Message message) {
    if (!RestrictionCheckPassed(message, "StartAutoLicense"))
        return;
    if (!IsValidDrive()) {
        alwaysLogAsError("This is not an OPSWAT authentic device. You may be a victim of software counterfeiting.", 0, {});
        FatalNotification("This is not an OPSWAT authentic device. You may be a victim of software counterfeiting.").Action();
        return;
    }
    logWrite(LogLevel::info, 0, "Starting auto activate license", 0);
    DriveFSM::Instance().Request<void>("AttemptActivateLicense", [&message]() {
        auto ret = AttemptActivateOnBoot();
        SendWsLicenseMsg(message, ret.object_items());
    });
    PeriodicCheckLicenseStatus(RetrieveAPIKey(), message);
}

void ExceptionHandler(json11::Json errorMsg) {
    // errorMsg carries the msg_type that failed and the exception text (see
    // MsgServer::OnJsonMessage). Naming the request in the popup is the
    // difference between a support package that has to be reverse engineered
    // and one where the failing operation is visible to the user reporting it.
    const auto msg_type = errorMsg["msg_type"].string_value();
    if (msg_type.empty()) {
        WarningNotification("Internal error. Please generate support package!").Action();
        return;
    }
    const auto banner = simple_format("Internal error while handling %. Please generate support package!", msg_type);
    WarningNotification(banner).Action();
}

void BootSessionRecord() {
    auto boot_session_id = Utils::MakeUuid();
    DeleteRestoreDatabase::Instance().SetBootSessionId(boot_session_id);
    auto start_time = duration_cast<seconds>(system_clock::now().time_since_epoch()).count();
    std::string machine_id = Utils::GetDeviceId();
    DeleteRestoreDatabase::Instance().InsertBootSummary(boot_session_id, start_time, start_time, machine_id);
}

static void RemoveFolderCaseInsensitive(const std::string &data_path, std::string target_name = "$recycle.bin") {
    std::transform(target_name.begin(), target_name.end(), target_name.begin(), ::tolower);
    try {
        for (const auto &entry : fs::directory_iterator(data_path, fs::directory_options::skip_permission_denied)) {
            try {
                if (!entry.is_directory()) {
                    continue;
                }

                auto folder_name = entry.path().filename().string();
                std::string lower_folder_name(folder_name);
                std::transform(lower_folder_name.begin(), lower_folder_name.end(), lower_folder_name.begin(), ::tolower);

                if (lower_folder_name != target_name) {
                    continue;
                }

                std::error_code ec;
                auto recycle_bin_path = entry.path().string();
                Utils::RemoveFolder(recycle_bin_path, ec);
                alwaysLogAsInfo("remove", 0, recycle_bin_path);
                if (ec) {
                    alwaysLogAsError(recycle_bin_path, 0, ec.message());
                }
            } catch (const fs::filesystem_error &e) {
                alwaysLogAsError("Error accessing", 0, e.what());
            }
        }
    } catch (const std::exception &e) {
        alwaysLogAsError("RemoveFolderCaseInsensitive failed", 0, e.what());
    }
}

void cleanup_drive_data() {
    constexpr uint8_t MAX_RETRIES = 3;
    uint8_t attempts = 0;

    while (attempts < MAX_RETRIES) {
        try {
            std::string data_path = "/data";

            RemoveFolderCaseInsensitive(data_path, "$recycle.bin");

            for (const auto &entry : fs::recursive_directory_iterator(data_path, fs::directory_options::skip_permission_denied)) {
                try {
                    if (!entry.is_regular_file()) {
                        continue;
                    }

                    auto file_path = entry.path().string();
                    if (Utils::should_be_removed(file_path)) {
                        std::error_code ec;
                        Utils::RemoveFile(file_path, ec);
                        alwaysLogAsInfo("remove", 0, file_path);
                        if (ec) {
                            alwaysLogAsError(file_path, 0, ec.message());
                        }
                    }
                } catch (const fs::filesystem_error &e) {
                    alwaysLogAsError("Error accessing", 0, e.what());
                }
            }

            return;

        } catch (const std::exception &e) {
            alwaysLogAsError("cleanup_drive_data failed", 0, e.what());
            ++attempts;
        }
    }

    alwaysLogAsError("cleanup_drive_data permanently failed", 0, "Max retries reached");
}

void cleanup_drive() {
    //system("/os/prod-scripts/cleanup_drive.sh");
    cleanup_drive_data();
}

void CreateOTPDatabase() {
    auto dbfolder = g_driveDbPath.substr(0, g_driveDbPath.find_last_of("/"));
    if (!fs::exists(dbfolder)) {
        system(simple_format("mkdir -p %", dbfolder).c_str());
    }
    if (!fs::exists(g_driveDbPath)) {
        auto serial = Utils::GetDriveSerialNumberAndMpoint().first;
        logWrite(LogLevel::info, 0, "Serial", json11::Json(json11::Json::object{ { "serial", serial } }));
        if (!DTKOTPDatabase::Instance(g_driveDbPath).SetOTPDB(serial)) {
            logWrite(LogLevel::error, 0, "failed to setup otp db during upgrading a non-otp version", {});
        }
    }
}

void StartUpMDD() {
#ifndef MDD_DEBUG
    alwaysLogAsInfo("starting mdd-init", 0, {});
    system("/os/prod-scripts/mdd-init.sh");
    alwaysLogAsInfo("finished mdd-init", 0, {});
#ifdef QA_BUILD
    // FD-7943: only a QA package installs this (umbrella CMakeLists.txt, QA_BUILD).
    alwaysLogAsInfo("running qa-init", 0, {});
    system("/opt/ometadefender-drive/qa/qa-init.sh");
#endif
    {
        std::string cmd = "systemctl status NetworkManager";
        std::string output;
        int ret = Utils::SimpleSpawn(cmd, output);
        json11::Json::object tmp{ { "ret", ret }, { "output", output } };
        alwaysLogAsInfo(cmd, 0, tmp);
    }
    {
        std::string cmd = "systemctl restart NetworkManager";
        std::string output;
        int ret = Utils::SimpleSpawn(cmd, output);
        json11::Json::object tmp{ { "ret", ret }, { "output", output } };
        alwaysLogAsInfo(cmd, 0, tmp);
    }
    {
        std::string cmd = "systemctl status NetworkManager";
        std::string output;
        int ret = Utils::SimpleSpawn(cmd, output);
        json11::Json::object tmp{ { "ret", ret }, { "output", output } };
        alwaysLogAsInfo(cmd, 0, tmp);
    }
    {
        std::string cmd = "ps -aux | grep nm-applet";
        std::string output;
        int ret = Utils::SimpleSpawn(cmd, output);
        json11::Json::object tmp{ { "ret", ret }, { "output", output } };
        alwaysLogAsInfo(cmd, 0, tmp);
    }
    // {
    //     std::string cmd = "nm-applet & ";
    //     std::string output;
    //     int ret = Utils::SimpleSpawn(cmd, output);
    //     json11::Json::object tmp{ { "ret", ret }, { "output", output } };
    //     alwaysLogAsInfo(cmd, 0, tmp);
    // }
    // {
    //     std::string cmd = "ps -aux | grep nm-applet";
    //     std::string output;
    //     int ret = Utils::SimpleSpawn(cmd, output);
    //     json11::Json::object tmp{ { "ret", ret }, { "output", output } };
    //     alwaysLogAsInfo(cmd, 0, tmp);
    // }

    alwaysLogAsInfo("starting create 2G /swapfile", 0, {});
    system("/os/prod-scripts/create_swap.sh 2G /os/rw/swapfile");
    alwaysLogAsInfo("finished 2G create_swap", 0, {});

    alwaysLogAsInfo("starting create 6G /swapfile2 for memory use of engines", 0, {});
    system("/os/prod-scripts/create_swap.sh 6G /os/rw/swapfile2");
    alwaysLogAsInfo("finished 6G create_swap", 0, {});

    alwaysLogAsInfo("starting create 4G /swapfile3 for memory use of old computer", 0, {});
    system("/os/prod-scripts/create_swap.sh 4G /os/rw/swapfile3");
    alwaysLogAsInfo("finished 4G create_swap", 0, {});

    // system("/os/prod-scripts/clean-up-trash.sh");
    // alwaysLogAsInfo("finished clean-up-trash", 0, {});
#endif

    {
        std::string cmd = "ulimit -n";
        std::string output;
        int ret = Utils::SimpleSpawn(cmd, output);
        json11::Json::object tmp{ { "ret", ret }, { "output", output } };
        alwaysLogAsInfo(cmd, 0, tmp);
    }
    {
        std::string cmd = "ulimit -Hn";
        std::string output;
        int ret = Utils::SimpleSpawn(cmd, output);
        json11::Json::object tmp{ { "ret", ret }, { "output", output } };
        alwaysLogAsInfo(cmd, 0, tmp);
    }
    {
        std::string cmd = "prlimit -p $(pidof mdd) --nofile=65535:65535";
        std::string output;
        int ret = Utils::SimpleSpawn(cmd, output);
        json11::Json::object tmp{ { "ret", ret }, { "output", output } };
        alwaysLogAsInfo(cmd, 0, tmp);
    }
    {
        std::string cmd = "ulimit -n";
        std::string output;
        int ret = Utils::SimpleSpawn(cmd, output);
        json11::Json::object tmp{ { "ret", ret }, { "output", output } };
        alwaysLogAsInfo(cmd, 0, tmp);
    }
    {
        std::string cmd = "ulimit -Hn";
        std::string output;
        int ret = Utils::SimpleSpawn(cmd, output);
        json11::Json::object tmp{ { "ret", ret }, { "output", output } };
        alwaysLogAsInfo(cmd, 0, tmp);
    }

    {
        std::string cmd = "zfs list";
        std::string output;
        int ret = Utils::SimpleSpawn(cmd, output);
        json11::Json::object tmp{ { "ret", ret }, { "output", output } };
        alwaysLogAsInfo(cmd, 0, tmp);
    }

    {
        std::string cmd = "sudo udevadm trigger";
        std::string output;
        int ret = Utils::SimpleSpawn(cmd, output);
        json11::Json::object tmp{ { "ret", ret }, { "output", output } };
        alwaysLogAsInfo(cmd, 0, tmp);
    }
    std::error_code ec;
    RenameOldReport();
    //Configuration::Instance()->Init(); // load config before init new database
    Configuration::Instance()->SetNavigation(false);
    Configuration::Instance()->SetTriggeredScan(false);
    ScannedWorkFlow::Instance().Init();
    CheckLowHardwareCondition();
    DTKOTPDatabase::Instance(g_driveDbPath).SetExistSettingsBefore(Utils::FileExists("/data/settings/settings.json"));
    SettingsV2::GlobalSettings()->LoadSettings();

    alwaysLogAsInfo("clear database when startup", 0, {});
    Utils::RemoveFile("/opt/ometadefender-drive/database.db3", ec);
    alwaysLogAsInfo("remove file: /opt/ometadefender-drive/database.db3", 0, ec.message());
#ifdef MDD_DEBUG
    Utils::RemoveFile("database.db3", ec);
    alwaysLogAsInfo("remove file: database.db3", 0, ec.message());
#endif
    Utils::RemoveFile("/data/backup/post_actions.db3", ec);
    alwaysLogAsInfo("remove file: /data/backup/post_actions.db3", 0, ec.message());

    Utils::RemoveFile("/efi/scans.json", ec);
    alwaysLogAsInfo("remove file: /efi/scans.json", 0, ec.message());
    Utils::RemoveFile("/data/scans.json", ec);
    alwaysLogAsInfo("remove file: /data/scans.json", 0, ec.message());
    ScannedWorkFlow::Instance().SetDiffScanDetectedWorkflowId("");
    PostActionDatabase::Instance().Clear();
    //PostActionDatabase::Instance().restore();
    DeleteRestoreDatabase::Instance().Clear();
    BootSessionRecord();

    DriveFSM::Instance().Init();
    DTKOTPDatabase::Instance(g_driveDbPath).Init(g_driveDbPath);

    SetMinCentralManagementVersion();

    MediaManager::I().UpdateObjectModel();
    Forensics::InitBootUsbSnapshot();
    /* FD-3326 */
    MediaManager::I().CrowdStrikeCleanCache();
    std::thread([]() { MediaManager::I().CrowdStrikeFinding(""); }).detach();
    ReportManager::Instance().Init();
    fs::remove_all("hashdb", ec);
    alwaysLogAsInfo("remove file: hashdb", 0, ec.message());

    mdproxy = Mdproxy::makeInstance("", json11::Json::object{ { "logfile", "/opt/ometadefender-drive/Log/mdproxy" } });

    Security::Instance().Init();
    if (Utils::FileExists(Security::Instance().GetMergedCertPath())) {
        Curl::CurlLib::SetCertLocation(Security::Instance().GetMergedCertPath());
    }
#ifdef MDD_DEBUG
    std::thread(std::bind(&PeriodicResourceUtilization, 8000)).detach();
#endif
#ifndef MDD_DEBUG
    StartBackgroundThreads();
#endif
    CheckExistingBaselineReport();
    {
        MsgServer::Message msg;
        msg.inPayload["is_on"] = true;
        SetAccelerometerDetection(msg);
    }

    Utils::GetSystemOSName();
    Utils::GetSystemHostname();

    g_BiosRead.read();
}

void LCDModalTrigerScanErrorClosed(MsgServer::Message message) {
    message.Send();
}

void NotifyLcdOnUiDashboard(MsgServer::Message message) {
    message.Send();
}

void NotifyLcdOnUiSettings(MsgServer::Message message) {
    message.Send();
}

void NotifyLcdOnUiEnginesPage(MsgServer::Message message) {
    GetEngineStatusHelper(); // to update GetActiveAvEngNo()
    message.Send();
}

void NotifyLcdOnUiDisksPage(MsgServer::Message message) {
    message.Send();
}

void NotifyLcdLeavingUiSettings(MsgServer::Message message) {
    message.Send();
}

void NotifyLcdUiSelectScanMode(MsgServer::Message message) {
    // auto payload = message.inPayload;
    // MVPUI::Instance().LockKeyPad(payload["scanmode"].string_value() == "CustomScan" ? true : false);
}

void NotifyLcdLeavingUiDashboard(MsgServer::Message message) {
    //MVPUI::Instance().LockKeyPad(false);
}

void ForwardMessage(MsgServer::Message message) {
    message.Send();
}

void GetActiveAvEngNo(MsgServer::Message message) {
    message.outPayload["active_av_engine"] = Engine::Instance()->GetActiveAvEngNo();
    message.outPayload["msg_id"] = message.inPayload["msg_id"].string_value();
    message.type = "Response";
    message.Send();
}

void MDDEngineStatus(MsgServer::Message message) {
    UpdateEngineStat();
    // {
    //     GetEngineStatus(message);
    // }
    message.outPayload["all_av_engine_active"] = Engine::Instance()->IsAllAvEngineActive();
    message.outPayload["is_all_engine_active"] = (Engine::Instance()->GetDisabledEngNo() == 0);
    message.outPayload["is_low_hardware"] = Configuration::Instance()->IsLowHardware();
    message.outPayload["is_automation_enable"] = Configuration::Instance()->IsAutomationEnable();
    message.outPayload["navigation"] = Configuration::Instance()->GetNavigation();
    message.outPayload["duration"] = Configuration::Instance()->GetDuration();
    message.outPayload["autorun_scan_type"] = Configuration::Instance()->GetAutorunScanType();

    message.outPayload["msg_id"] = message.inPayload["msg_id"].string_value();
    message.type = "Response";
    message.Send();
}

void GetEngine(MsgServer::Message message) {
    UpdateEngineStat();
    message.outPayload = GetEngineStatusHelper();
    message.outPayload["msg_id"] = message.inPayload["msg_id"].string_value();
    message.Send();
}

void CurrentScanOption(MsgServer::Message message) {
    if (CurrentScan()) {
        message.outPayload = CurrentScan()->Options().object_items();
    }
    message.outPayload["msg_id"] = message.inPayload["msg_id"].string_value();
    message.type = "Response";
    message.Send();
}

void Enterprise(MsgServer::Message message) {
    UpdateEngineStat();
    message.outPayload["is_enterprise"] = Utils::License::GetProductType() == Utils::License::LicenseType::Enterprise;
    message.outPayload["license_type"] = static_cast<int>(Utils::License::GetProductType());
    message.outPayload["msg_id"] = message.inPayload["msg_id"].string_value();
    message.outPayload["total_engine"] = Engine::Instance()->GetTotalEngNo();
    message.outPayload["active_engine"] = Engine::Instance()->GetActiveEngNo();
    message.type = "Response";
    message.Send();
}

void OnBootInfo(MsgServer::Message message) {
    message.outPayload["raid_enable"] = DetectRaidController()["raidExists"].bool_value();
    message.outPayload["is_license_active"] = IsLicenseActive(RetrieveAPIKey());
    message.outPayload["msg_id"] = message.inPayload["msg_id"].string_value();
    message.type = "Response";
    message.Send();
}

void CheckEnginesOutdated(MsgServer::Message message) {
    json11::Json::object settings = MdSettingsProxy::Instance().Settings();
    message.outPayload["msg_id"] = message.inPayload["msg_id"].string_value();
    message.type = "Response";

    int8_t outdated_count = 0, outdated_threshold = 0;
    message.outPayload["should_be_lock"] = should_be_lock(ScanMode::FULL_SCAN, settings, outdated_count, outdated_threshold);
    message.Send();
}

void GetForensicsMedia(MsgServer::Message message) {
    message.outPayload["media"] = Forensics::GetAvailableExternalMedia();
    message.type = "ForensicsMedia";
    message.Send();
}

void GetForensicsDestinations(MsgServer::Message message) {
    namespace fs = std::filesystem;
    auto devNode = message.inPayload["devNode"].string_value();
    auto mountPoint = message.inPayload["mountPoint"].string_value();

    auto mp = mountPoint;
    if (!mp.empty() && mp.back() == '/')
        mp.pop_back();

    auto vol = MediaManager::I().GetVolumeByDev(devNode);
    auto volMp = vol.GetMountPoint();
    if (!volMp.empty() && volMp.back() == '/')
        volMp.pop_back();

    bool isRootExpansion = (mp == volMp);

    auto subfolders = ListTopLevelEntries(mountPoint);

    json11::Json::array tree;
    if (isRootExpansion) {
        // Always wrap the initial load in a root node representing the USB mount
        // point (e.g. "Disk1" for /media/Disk1).  Subfolders are pre-populated as
        // children so no second expand request is needed for the root itself.
        // This gives a consistent tree regardless of whether the USB is empty.
        auto label = vol.GetLabel();
        if (label.empty())
            label = fs::path(mp).filename().string();
        tree = json11::Json::array{ json11::Json::object{
                { "id", mp },
                { "label", label.empty() ? mp : label },
                { "isDir", true },
                { "children", subfolders },
                { "state", json11::Json::object{ { "status", 0 } } } } };
    } else {
        // Subfolder expansion: return the sub-entries directly so the UI can
        // merge them as children of the expanded node.
        tree = subfolders;
    }

    message.outPayload = json11::Json::object{
        { "devNode", devNode },
        { "mountPoint", mountPoint },
        { "tree", tree },
    };
    message.type = "ForensicsDestinations";
    message.Send();
}

// FD-6905 | Create a new destination folder on the selected USB for Forensic
// Collection. Payload: { devNode, parentPath, folderName }. Replies with the
// created tree node so the UI can insert it without re-listing the parent.
void CreateForensicsFolderHandler(MsgServer::Message message) {
    namespace fs = std::filesystem;
    auto devNode = message.inPayload["devNode"].string_value();
    auto parentPath = message.inPayload["parentPath"].string_value();
    auto folderName = message.inPayload["folderName"].string_value();

    message.type = "CreateForensicsFolder";
    auto fail = [&message, &parentPath, &folderName](const std::string &err) {
        message.outPayload = json11::Json::object{
            { "success", false },
            { "error", err },
            { "parentPath", parentPath },
            { "folderName", folderName },
        };
        message.Send();
    };

    if (folderName.empty() || folderName == "." || folderName == ".." ||
            folderName.find_first_of("/\\") != std::string::npos) {
        fail("Invalid folder name.");
        return;
    }

    auto vol = MediaManager::I().GetVolumeByDev(devNode);
    auto volMp = vol.GetMountPoint();
    if (!volMp.empty() && volMp.back() == '/')
        volMp.pop_back();
    if (volMp.empty()) {
        fail("Storage device is not mounted.");
        return;
    }

    // Volumes are mounted read-only while browsing destinations, so a plain
    // create_directory fails with EROFS. Remount the USB read-write first —
    // the same path StartForensicCollectionHandler takes before writing.
    if (!vol.IsReadWriteMode()) {
        auto rwMountPoint = MountUsbForWrite(devNode);
        if (rwMountPoint.empty()) {
            fail("Could not mount the storage device for writing. "
                 "Try unplugging and replugging the USB, then refresh.");
            return;
        }
        volMp = Utils::RemoveTrailingSlash(rwMountPoint);
    }

    auto parent = parentPath.empty() ? volMp : parentPath;
    if (parent.size() > 1 && parent.back() == '/')
        parent.pop_back();

    // The parent must resolve inside the selected USB mount point — a
    // client-supplied path must not escape onto another filesystem.
    std::error_code ec;
    auto canonicalParent = fs::weakly_canonical(parent, ec).string();
    bool underMount = canonicalParent == volMp ||
            canonicalParent.rfind(volMp + "/", 0) == 0;
    if (ec || !underMount || !fs::is_directory(canonicalParent)) {
        fail("Destination folder is not accessible. "
             "Refresh the device list and try again.");
        return;
    }

    auto target = fs::path(canonicalParent) / folderName;
    if (fs::exists(target)) {
        fail("A folder with this name already exists.");
        return;
    }
    if (!fs::create_directory(target, ec)) {
        alwaysLogAsError("CreateForensicsFolder: create_directory failed", 0,
                (json11::Json::object{ { "path", target.string() },
                        { "err", ec.message() } }));
        fail("Could not create the folder.");
        return;
    }

    alwaysLogAsInfo("CreateForensicsFolder: created", 0, target.string());
    message.outPayload = json11::Json::object{
        { "success", true },
        { "parentPath", canonicalParent },
        { "folderName", folderName },
        { "node", json11::Json::object{ { "id", target.string() }, { "label", folderName }, { "isDir", true }, { "children", json11::Json::array{} }, { "state", json11::Json::object{ { "status", 0 } } } } },
    };
    message.Send();
}

// Guard against concurrent EvaluateForensicSelection threads: if one is already
// running, skip the new request — the result will arrive shortly anyway.
static std::atomic<bool> g_evaluating{ false };

void EvaluateForensicSelectionHandler(MsgServer::Message message) {
    auto devNode = message.inPayload["devNode"].string_value();

    if (g_evaluating.exchange(true)) {
        alwaysLogAsInfo("EvaluateForensicSelection: already running, skipping duplicate", 0, devNode);
        return;
    }

    MsgServer::SendToAllConnection("ForensicCalculatingSpace", { { "devNode", devNode } });

    // Read enabled artifact flags BEFORE launching the thread (settings are cheap).
    auto savedSettings = MdSettingsProxy::Instance().Settings();
    auto artifactFlags = savedSettings["forensic_collection"]["artifacts"].object_items();
    auto shouldCount = [artifactFlags](const std::string &id) -> bool {
        auto it = artifactFlags.find(id);
        return it == artifactFlags.end() || it->second.bool_value();
    };

    // Read and expand target directory paths the same way StartForensicCollectionHandler does.
    // "target" is not stored in artifactFlags — it is a synthetic artifact derived from
    // target_directories, so shouldCount("target") always returns false. We bypass it here.
    // Only populate when selected_directories is explicitly true.
    strings targetDirRelsForEstimate;
    {
        if (savedSettings["forensic_collection"]["artifacts"]["selected_directories"].bool_value()) {
            for (const auto &d :
                    savedSettings["forensic_collection"]["target_directories"].array_items())
                targetDirRelsForEstimate.push_back(d.string_value());
            if (!targetDirRelsForEstimate.empty()) {
                auto predefined = Configuration::Instance()->GetPredefinedPathsData();
                std::map<std::string, strings> groupChildren;
                for (const auto &group : predefined.array_items()) {
                    auto gid = group["id"].string_value();
                    if (gid.empty())
                        continue;
                    strings children;
                    for (const auto &child : group["children"].array_items()) {
                        auto cid = child["id"].string_value();
                        if (!cid.empty())
                            children.push_back(cid);
                    }
                    groupChildren[gid] = children;
                }
                strings expanded;
                for (const auto &rel : targetDirRelsForEstimate) {
                    auto it = groupChildren.find(rel);
                    if (it != groupChildren.end())
                        for (const auto &child : it->second)
                            expanded.push_back(child);
                    else
                        expanded.push_back(rel);
                }
                targetDirRelsForEstimate = expanded;
            }
        } // end if (selected_directories)
    }

    std::thread([devNode, shouldCount, targetDirRelsForEstimate]() {
        // Use already-mounted volumes directly — no show_sys_files remount needed
        // for the size estimate. Initialize() is expensive (mounts NTFS sources
        // with show_sys_files via fuser+umount+mount) and conflicts with concurrent
        // UpdateObjectModel calls, making the calculation take minutes.
        //
        // Most artifact files (event logs, registry, prefetch, browser history)
        // are regular files accessible on the existing plain-ro mounts. Only the
        // ntfs artifact ($MFT etc.) needs show_sys_files, but we use a fixed
        // estimate for those to avoid the expensive mount cycle.
        // Mirror the collection's source volume list exactly: use GetNtfsDevnodes()
        // (same lsblk-based NTFS detection + locked-volume filter the collection
        // uses) rather than GetMountedMedia() (all in-clear volumes, which includes
        // non-NTFS partitions that would never be collected from).
        // Exclude the destination devnode from the estimate.
        struct NtfsSource {
            std::string devNode;
            std::string mountPoint;
        };
        std::vector<NtfsSource> ntfsSources;
        for (const auto &ntfsDev : GetNtfsDevnodes()) {
            if (ntfsDev == devNode) {
                alwaysLogAsInfo("EvaluateForensicSelection: skipping destination devnode", 0,
                        (json11::Json::object{ { "devNode", ntfsDev } }));
                continue;
            }
            auto vol = MediaManager::I().GetVolumeByDev(ntfsDev);
            // Skip USB devices that were hot-plugged after boot. Sources must be
            // stable (always present) so the estimate stays consistent across
            // EvaluateForensicSelection calls. Boot-time USB disks ARE included —
            // they were part of the machine's initial state.
            if (IsUsbVolume(vol)) {
                if (!MediaManager::I().IsBootUsbVolume(vol)) {
                    alwaysLogAsInfo("EvaluateForensicSelection: skipping hot-plugged USB source",
                            0,
                            (json11::Json::object{ { "devNode", ntfsDev } }));
                    continue;
                }
            }
            auto mp = vol.GetMountPoint();
            if (mp.empty())
                continue;
            if (!mp.empty() && mp.back() == '/')
                mp.pop_back();
            ntfsSources.push_back({ ntfsDev, mp });
        }
        strings accessibleMounts;
        for (const auto &src : ntfsSources)
            accessibleMounts.push_back(src.mountPoint);
        {
            json11::Json::array arr;
            for (const auto &m : accessibleMounts)
                arr.push_back(m);
            alwaysLogAsInfo("EvaluateForensicSelection: accessible source mounts", 0,
                    (json11::Json::object{ { "mounts", json11::Json(arr) } }));
        }

        int64_t required = 0;
        if (shouldCount("ntfs")) {
            namespace fs = std::filesystem;
            // Files copied via ForceCopyFile through the show_sys_files FUSE mount.
            // Matches GetNtfsMftFiles() exactly plus $MFT (extracted separately via
            // ntfscat but still needs to be sized).
            static const std::vector<std::string> kNtfsSysFiles = {
                "$AttrDef",
                "$MFTMirr",
                "$LogFile",
                "$Volume",
                "$Bitmap",
                "$Boot",
                "$BadClus",
                "$Secure",
                "$UpCase",
                "$InUse",
                "$MFT",
            };
            // $Extend entries extracted via ntfscat named streams.
            static const std::vector<std::string> kNtfsExtendFiles = {
                "$Extend/$ObjId",
                "$Extend/$Quota",
                "$Extend/$Reparse",
                "$Extend/$UsnJrnl",
            };
            for (const auto &src : ntfsSources) {
                // Remount with show_sys_files so every NTFS system file ($MFT,
                // $LogFile, $Bitmap, …) appears as a regular file and can be
                // measured with fs::file_size(). RemountNtfsDevnodeShowSysFiles
                // is cache-aware: if the collection already remounted this volume
                // it returns the existing mount point immediately.
                auto sfResult = MediaManager::I().RemountNtfsDevnodeShowSysFiles(src.devNode);
                auto sfMp = sfResult.second;
                if (!sfMp.empty() && sfMp.back() == '/')
                    sfMp.pop_back();

                int64_t contribution = -1;
                if (!sfMp.empty()) {
                    int64_t total = 0;
                    for (const auto &fname : kNtfsSysFiles) {
                        auto path = sfMp + "/" + fname;
                        try {
                            if (fs::exists(path) && fs::is_regular_file(path))
                                total += static_cast<int64_t>(fs::file_size(path));
                        } catch (...) {
                        }
                    }
                    for (const auto &fname : kNtfsExtendFiles) {
                        auto path = sfMp + "/" + fname;
                        try {
                            if (fs::exists(path) && fs::is_regular_file(path))
                                total += static_cast<int64_t>(fs::file_size(path));
                        } catch (...) {
                        }
                    }
                    if (total > 0)
                        contribution = total;
                }

                if (contribution < 0) {
                    // Fallback: show_sys_files remount failed. Formula estimate.
                    struct statvfs sv {};
                    int64_t volBytes = 0;
                    if (::statvfs(src.mountPoint.c_str(), &sv) == 0)
                        volBytes =
                                static_cast<int64_t>(sv.f_blocks) * static_cast<int64_t>(sv.f_frsize);
                    int64_t bitmapEst = (volBytes > 0) ? volBytes / 32768 : (4LL * 1024 * 1024);
                    int64_t logFileEst =
                            (volBytes > 0) ? std::min((int64_t)(64LL * 1024 * 1024),
                                                     std::max((int64_t)(2LL * 1024 * 1024),
                                                             volBytes / 256))
                                           : (4LL * 1024 * 1024);
                    contribution = bitmapEst + logFileEst + 10LL * 1024 * 1024;
                }

                alwaysLogAsInfo("EvaluateForensicSelection: ntfs estimate per volume", 0,
                        (json11::Json::object{ { "devNode", src.devNode },
                                { "sfMount", sfMp },
                                { "mount", src.mountPoint },
                                { "contribution", (double)contribution } }));
                required += contribution;
            }
        }
        if (shouldCount("eventLogs"))
            required += TotalFileSize(GetEventLogs(accessibleMounts));
        if (shouldCount("prefetch"))
            required += TotalFileSize(GetPrefetchFiles(accessibleMounts));
        if (shouldCount("registry"))
            required += TotalFileSize(GetRegistryFiles(accessibleMounts));
        if (shouldCount("jumpLists"))
            required += TotalFileSize(GetJumpLists(accessibleMounts));
        if (shouldCount("recycleBin"))
            required += TotalFileSize(GetRecycleBin(accessibleMounts));
        if (shouldCount("browserHistory"))
            required += TotalFileSize(GetBrowserHistory(accessibleMounts));
        if (!targetDirRelsForEstimate.empty()) {
            auto targetFiles =
                    Forensics::ResolveTargetDirectoryFiles(accessibleMounts, targetDirRelsForEstimate);
            required += TotalFileSize(targetFiles);
        }

        alwaysLogAsInfo("EvaluateForensicSelection: total required space",
                0, (json11::Json::object{ { "requiredBytes", (double)required } }));
        json11::Json::object payload{
            { "devNode", devNode },
            { "requiredSpace", (double)required },
        };
        MsgServer::SendToAllConnection("ForensicRequiredSpace", payload);
        g_evaluating = false;
    }).detach();
}

void StartForensicCollectionHandler(MsgServer::Message message) {
    Forensics::g_cancelForensicCollection = false;

    // Transition FSM: IDLE → FORENSIC_COLLECTION. If the request fails the
    // FSM is not in IDLE (e.g. a scan is running), so we abort.
    if (!DriveFSM::Instance().Request<void>("StartForensicCollection")) {
        alwaysLogAsError("StartForensicCollection: FSM transition failed, current state",
                0,
                DriveFSM::Instance().CurrentState());
        MsgServer::SendToAllConnection("ForensicCollectionCompleted",
                {
                        { "summary", json11::Json::object{ { "totalFiles", 0 }, { "totalSize", 0 }, { "totalSpeed", "00:00:00" } } },
                        { "artifacts", json11::Json::array{} },
                        { "cancelled", false },
                        { "error", "Forensic collection could not start — another operation is in progress." },
                        { "pathsNotFound", json11::Json::array{} },
                });
        return;
    }
    // Guard: always return FSM to IDLE when this handler exits.
    struct FsmGuard {
        ~FsmGuard() {
            DriveFSM::Instance().Request<void>("DoneForensicCollection");
        }
    } fsmGuard;

    auto devNode = message.inPayload["devNode"].string_value();
    auto destination = message.inPayload["destination"].string_value();

    auto savedSettings = MdSettingsProxy::Instance().Settings();
    const bool selectedDirectoriesEnabled =
            savedSettings["forensic_collection"]["artifacts"]["selected_directories"].bool_value();

    // Optional filter: collect only the listed artifact IDs; empty = collect all.
    // "target" is only honoured when selected_directories is explicitly enabled —
    // ignore it unconditionally otherwise, regardless of what the UI requests.
    std::set<std::string> requestedIds;
    for (const auto &a : message.inPayload["artifacts"].array_items()) {
        const auto id = a.string_value();
        if (id == "target" && !selectedDirectoriesEnabled)
            continue;
        requestedIds.insert(id);
    }

    alwaysLogAsInfo("ForensicCollection START",
            0,
            (json11::Json::object{
                    { "devNode", devNode },
                    { "destination", destination.empty() ? "(FORENSICS subfolder)" : destination },
                    { "artifacts", json11::Json(json11::Json::array{ requestedIds.begin(), requestedIds.end() }) },
                    { "target_directories", message.inPayload["target_directories"] },
            }));
    alwaysLogAsInfo("StartForensicCollection: requested artifacts",
            0,
            requestedIds.empty() ? json11::Json("(none)") : json11::Json(json11::Json::array{ requestedIds.begin(), requestedIds.end() }));
    // Empty list means the user unchecked everything — collect nothing.
    // (The UI sends [] explicitly; it is not a "no filter" sentinel.)
    auto shouldCollect = [&](const std::string &id) {
        return requestedIds.count(id) > 0;
    };

    auto now = std::time(nullptr);
    char dateBuf[16];
    std::strftime(dateBuf, sizeof(dateBuf), "%Y-%m-%d", std::gmtime(&now));
    std::string collectionName = std::string("Forensic Collection ") + dateBuf;

    auto mountedUsb = MountUsbForWrite(devNode);
    if (mountedUsb.empty()) {
        alwaysLogAsError("StartForensicCollection: mount failed", 0, devNode);
        MsgServer::SendToAllConnection("ForensicCollectionCompleted",
                {
                        { "summary", json11::Json::object{ { "totalFiles", 0 }, { "totalSize", 0 }, { "totalSpeed", "00:00:00" } } },
                        { "artifacts", json11::Json::array{} },
                        { "collectionName", collectionName },
                        { "cancelled", false },
                        { "error", "Could not mount the destination USB for writing. "
                                   "The device may be busy, disconnected, or have a dirty filesystem. "
                                   "Try unplugging and replugging the USB, then start again." },
                });
        return;
    }
    std::string destBase = destination.empty() ? mountedUsb + "/FORENSICS" : destination;

    Forensics::WindowsForensicsData data;
    // Exclude the destination USB devnode so it is never treated as a forensic
    // source. Without this, GetNtfsDevnodes() includes it (it is an NTFS volume),
    // causing copies from the destination back to itself and 0-byte results.
    data.Initialize(devNode);

    json11::Json::array pathsNotFound; // populated after targetDirRels is built

    // Only include artifacts the user actually requested — the UI renders a
    // progress bar for each entry so unchecked artifact types must be absent.
    struct ArtifactDef {
        const char *id;
        const char *label;
    };
    static const ArtifactDef ARTIFACT_DEFS[] = {
        { "ntfs", "NTFS filesystem" },
        { "eventLogs", "Event logs" },
        { "prefetch", "Prefetch Files" },
        { "registry", "Registry Files" },
        { "jumpLists", "Jump Lists and Links" },
        { "recycleBin", "Recycle Bin" },
        { "browserHistory", "Browser History" },
        { "target", "Target Directories" },
    };
    std::vector<Forensics::ArtifactStat> artifacts;
    artifacts.reserve(8);
    for (const auto &def : ARTIFACT_DEFS) {
        if (shouldCollect(def.id))
            artifacts.push_back({ def.id, def.label });
    }

    // Lookup helper — safe since we only call it for IDs that are in the vector.
    auto getStat = [&](const std::string &id) -> Forensics::ArtifactStat & {
        auto it = std::find_if(artifacts.begin(), artifacts.end(),
                [&id](const Forensics::ArtifactStat &a) { return a.id == id; });
        return *it;
    };

    int64_t totalFilesDone = 0;
    int64_t totalBytesDone = 0;
    std::string lastFileCopied;
    auto startTime = std::chrono::steady_clock::now();

    auto elapsedStr = [&]() {
        auto secs = std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::steady_clock::now() - startTime)
                            .count();
        return FormatElapsedSecs(secs);
    };

    auto pushProgress = [&]() {
        MsgServer::SendToAllConnection("ForensicCollectionProgress", {
                                                                             { "summary", json11::Json::object{
                                                                                                  { "totalFiles", (double)totalFilesDone },
                                                                                                  { "totalSize", (double)totalBytesDone },
                                                                                                  { "totalSpeed", elapsedStr() },
                                                                                          } },
                                                                             { "artifacts", Forensics::ArtifactsToJson(artifacts) },
                                                                             { "currentFile", lastFileCopied },
                                                                             { "collectionName", collectionName },
                                                                     });
    };

    // Flush the destination filesystem's dirty pages to the USB incrementally.
    // Runs on a detached background thread so the copy thread stays free to
    // send progress updates. The next artifact waits for the previous syncfs
    // to finish before starting its own — this pipelines copy I/O with flush I/O.
    std::future<bool> pendingSyncfs;

    // Cancel-aware wait: polls every 200ms so the collection thread stays responsive.
    // Returns true if syncfs succeeded (or there was nothing to wait for), false on error.
    auto waitFuture = [](std::future<bool> &fut) -> bool {
        if (!fut.valid())
            return true;
        while (fut.wait_for(std::chrono::milliseconds(200)) != std::future_status::ready) {
            if (Forensics::g_cancelForensicCollection.load())
                return true; // cancelled — not a write error
        }
        return fut.get(); // consumes the future; returns false if syncfs failed
    };

    auto syncDest = [&destBase, &pendingSyncfs, &waitFuture](const std::string &label) {
        // Wait for the previous artifact's syncfs (result already checked by caller).
        waitFuture(pendingSyncfs);
        if (Forensics::g_cancelForensicCollection.load())
            return;
        // Use packaged_task + detached thread instead of std::async so that
        // pendingSyncfs's destructor does NOT block on cancel. std::async futures
        // block in their destructor until the task completes; a packaged_task future
        // does not — the detached thread owns the shared state and runs to completion
        // independently, so StartForensicCollection can return (FSM → IDLE) without
        // waiting up to 205 s for a syncfs on a dead ntfs-3g FUSE daemon.
        std::packaged_task<bool()> task([destBase, label]() -> bool {
            int fd = ::open(destBase.c_str(), O_RDONLY);
            if (fd < 0)
                return false;
            auto t0 = std::chrono::steady_clock::now();
            int ret = ::syncfs(fd);
            int savedErrno = errno;
            ::close(fd);
            auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - t0)
                              .count();
            if (ret != 0)
                alwaysLogAsError("forensic syncfs failed",
                        0,
                        (json11::Json::object{ { "label", label },
                                { "ms", (double)ms },
                                { "err", std::string(strerror(savedErrno)) } }));
            else
                alwaysLogAsInfo("forensic syncfs",
                        0,
                        (json11::Json::object{ { "label", label }, { "ms", (double)ms } }));
            return ret == 0;
        });
        pendingSyncfs = task.get_future();
        std::thread(std::move(task)).detach();
    };
    // Wait for the last artifact's syncfs before the flush phase — cancel-aware.
    auto drainSyncfs = [&pendingSyncfs, &waitFuture]() { waitFuture(pendingSyncfs); };

    bool hasWriteError = false;
    std::string writeErrorMessage;

    auto processArtifact = [&](Forensics::ArtifactStat &stat, const strings &files) {
        if (Forensics::g_cancelForensicCollection || hasWriteError)
            return;
        alwaysLogAsInfo("forensic artifact start", 0, stat.id);
        if (files.empty()) {
            // No matching files exist on any NTFS source (e.g. a bare disk with
            // no event logs / prefetch / registry). Collection itself works —
            // the artifact just isn't there — so report "not_found" (UI shows
            // "Artifact not found") instead of a misleading 100 % "completed".
            stat.status = "not_found";
            stat.errorMessage = "Artifact not found";
            pushProgress();
            alwaysLogAsInfo("forensic artifact not found", 0, stat.id);
            return;
        }
        Forensics::CopyArtifactFiles(files, destBase, stat,
                lastFileCopied, totalFilesDone, totalBytesDone,
                pushProgress);
        if (stat.status == "error") {
            hasWriteError = true;
            writeErrorMessage = stat.errorMessage;
            pushProgress();
            alwaysLogAsInfo("forensic artifact write error — aborting collection", 0, stat.id);
            return;
        }
        // Start this artifact's syncfs (also waits for the previous artifact's
        // syncfs to finish first), then wait for it to complete before marking
        // the progress bar done — guarantees data is on USB when UI shows 100%.
        if (!Forensics::g_cancelForensicCollection)
            syncDest(stat.id);
        bool syncOk = waitFuture(pendingSyncfs);
        if (!Forensics::g_cancelForensicCollection) {
            if (syncOk) {
                stat.status = "completed";
                stat.progress = 100;
            } else {
                hasWriteError = true;
                writeErrorMessage = "Sync to USB failed — USB may have been disconnected";
                stat.status = "error";
                stat.errorMessage = writeErrorMessage;
                alwaysLogAsInfo("forensic artifact write error — aborting collection", 0, stat.id);
            }
        }
        pushProgress();
        alwaysLogAsInfo("forensic artifact done", 0, stat.id);
    };

    // Target directories come from saved settings (forensic_collection.target_directories).
    // Entries are tree-node IDs from the auto-detected tree (relative paths like
    // "Program Files" or "Windows/System32") plus optional absolute manual paths.
    // Resolve each against the NTFS mount points and walk recursively, otherwise
    // ForceCopyFile would treat directory IDs as files and fail silently.
    // Only populate when selected_directories is explicitly enabled.
    strings targetDirRels;
    if (selectedDirectoriesEnabled) {
        for (const auto &d : savedSettings["forensic_collection"]["target_directories"].array_items())
            targetDirRels.push_back(d.string_value());
    }
    alwaysLogAsInfo("forensic target_directories (saved)", 0, targetDirRels);

    // Expand virtual group IDs (e.g. "system_group", "programs_group", "users_group")
    // to their children's real relative paths from the predefined tree.
    // Group IDs are not filesystem paths — only leaf node IDs are real paths.
    {
        auto predefined = Configuration::Instance()->GetPredefinedPathsData();
        // Build a map: group_id → list of children ids
        std::map<std::string, strings> groupChildren;
        for (const auto &group : predefined.array_items()) {
            auto gid = group["id"].string_value();
            if (gid.empty())
                continue;
            strings children;
            for (const auto &child : group["children"].array_items()) {
                auto cid = child["id"].string_value();
                if (!cid.empty())
                    children.push_back(cid);
            }
            groupChildren[gid] = children;
        }
        strings expanded;
        for (const auto &rel : targetDirRels) {
            auto it = groupChildren.find(rel);
            if (it != groupChildren.end()) {
                // Replace group ID with its children
                for (const auto &child : it->second)
                    expanded.push_back(child);
            } else {
                expanded.push_back(rel);
            }
        }
        if (expanded != targetDirRels) {
            alwaysLogAsInfo("forensic target_directories (expanded)", 0, expanded);
            targetDirRels = expanded;
        }
    }
    alwaysLogAsInfo("forensic mount points for resolution", 0, data.GetMountPoints());
    auto targetDirFiles = Forensics::ResolveTargetDirectoryFiles(
            data.GetMountPoints(), targetDirRels);
    alwaysLogAsInfo("forensic target_directories resolved files", 0, (int)targetDirFiles.size());

    // Check selected target_directories against NTFS volumes and notify if any
    // are missing. Only runs when the user actually selected paths — never fires
    // for unselected predefined paths.
    if (!targetDirRels.empty()) {
        auto mountPoints = data.GetMountPoints();
        for (const auto &id : targetDirRels) {
            if (id.empty() || (id.size() >= 6 && id.rfind("_group") == id.size() - 6))
                continue;
            bool found = false;
            for (const auto &mp : mountPoints) {
                auto base = mp;
                if (!base.empty() && base.back() == '/')
                    base.pop_back();
                std::string cur = base, remaining = id;
                bool resolved = true;
                while (!remaining.empty()) {
                    auto slash = remaining.find('/');
                    std::string seg = (slash == std::string::npos) ? remaining : remaining.substr(0, slash);
                    remaining = (slash == std::string::npos) ? "" : remaining.substr(slash + 1);
                    if (seg.empty())
                        continue;
                    auto [name, type] = Utils::FileExists(cur + "/", seg, true);
                    if (name.empty()) {
                        resolved = false;
                        break;
                    }
                    cur += "/" + name;
                }
                if (resolved) {
                    found = true;
                    break;
                }
            }
            if (!found)
                pathsNotFound.push_back(id);
        }
        if (!pathsNotFound.empty()) {
            alwaysLogAsInfo("forensic auto-detected paths not found on any NTFS volume",
                    0,
                    pathsNotFound);
            InfoNotification("Some of specified paths not found.").Action();
        }
    }

    if (shouldCollect("ntfs") && data.GetMountPoints().empty()) {
        // No NTFS volume found among the sources — none of the three NTFS
        // phases has anything to extract. Report "not_found" (UI shows
        // "Artifact not found") instead of a misleading 100 % "completed".
        auto &ntfsStat = getStat("ntfs");
        ntfsStat.status = "not_found";
        ntfsStat.errorMessage = "Artifact not found";
        pushProgress();
        alwaysLogAsInfo("forensic artifact not found", 0, ntfsStat.id);
    } else if (shouldCollect("ntfs")) {
        auto &ntfsStat = getStat("ntfs");
        // Pre-compute a byte estimate covering all three NTFS phases so the
        // progress percentage moves proportionally throughout. Uses actual
        // metafile sizes + 1 % of partition size (capped at 1 GB) per disk as
        // a rough $MFT budget; falls back to 300 MB per disk without sysfs.
        const int64_t ntfsTotalExpected = data.EstimateTotalNtfsBytes();
        alwaysLogAsInfo("forensic ntfs total expected bytes", 0, (double)ntfsTotalExpected);
        if (!Forensics::g_cancelForensicCollection && !hasWriteError) {
            alwaysLogAsInfo("forensic artifact start", 0, ntfsStat.id);
            // Phase 1: copy regular NTFS metafiles from all disks combined.
            // Pass ntfsTotalExpected so progress covers the full pipeline (0-99 %
            // is NOT consumed here alone — Phases 2+3 contribute the remaining bytes).
            Forensics::CopyArtifactFiles(data.ntfs, destBase, ntfsStat,
                    lastFileCopied, totalFilesDone, totalBytesDone, pushProgress,
                    ntfsTotalExpected);
            if (ntfsStat.status == "error") {
                hasWriteError = true;
                writeErrorMessage = ntfsStat.errorMessage;
                pushProgress();
                alwaysLogAsInfo("forensic artifact write error — aborting collection", 0, ntfsStat.id);
            }
        }
        if (!Forensics::g_cancelForensicCollection && !hasWriteError &&
                ntfsStat.status != "error") {
            // Phase 2: extract raw $MFT per disk via ntfscat (one disk at a time).
            // stat.progress is updated per disk using the same ntfsTotalExpected.
            data.ExtractMftFiles(destBase, ntfsStat,
                    lastFileCopied, totalFilesDone, totalBytesDone, pushProgress,
                    ntfsTotalExpected);
            if (ntfsStat.status == "error") {
                hasWriteError = true;
                writeErrorMessage = ntfsStat.errorMessage;
            }
        }
        if (!Forensics::g_cancelForensicCollection && !hasWriteError &&
                ntfsStat.status != "error") {
            // Phase 3: extract $Extend streams per disk via ntfscat.
            data.ExtractNtfsExtendFiles(destBase, ntfsStat,
                    lastFileCopied, totalFilesDone, totalBytesDone, pushProgress,
                    ntfsTotalExpected);
            // Start syncfs (waits for any previous sync first), then wait for
            // it to complete before marking the bar done.
            syncDest("ntfs");
            bool ntfsSyncOk = waitFuture(pendingSyncfs);
            if (ntfsSyncOk) {
                ntfsStat.status = "completed";
                ntfsStat.progress = 100;
            } else {
                hasWriteError = true;
                writeErrorMessage = "Sync to USB failed — USB may have been disconnected";
                ntfsStat.status = "error";
                ntfsStat.errorMessage = writeErrorMessage;
                alwaysLogAsInfo("forensic artifact write error — aborting collection", 0, ntfsStat.id);
            }
            pushProgress();
            alwaysLogAsInfo("forensic artifact done", 0, ntfsStat.id);
        }
    }
    if (shouldCollect("eventLogs"))
        processArtifact(getStat("eventLogs"), data.eventLogs);
    if (shouldCollect("prefetch"))
        processArtifact(getStat("prefetch"), data.prefetchFiles);
    if (shouldCollect("registry"))
        processArtifact(getStat("registry"), data.registry);
    if (shouldCollect("jumpLists"))
        processArtifact(getStat("jumpLists"), data.jumpLists);
    if (shouldCollect("recycleBin"))
        processArtifact(getStat("recycleBin"), data.recycleBin);
    if (shouldCollect("browserHistory"))
        processArtifact(getStat("browserHistory"), data.browserHistory);
    if (shouldCollect("target"))
        processArtifact(getStat("target"), targetDirFiles);

    // Signal UI immediately after the last copy. Covers both drainSyncfs() (~5-30s)
    // and the remount,ro flush (~80s) so the "Saving to USB..." footer and the
    // suppressed Done button are visible throughout — not just during the flush.
    // Without this, all artifact rows show 100%/"completed" with an empty footer
    // during drainSyncfs, which looks like the collection finished prematurely.
    if (!Forensics::g_cancelForensicCollection.load()) {
        MsgServer::SendToAllConnection("ForensicCollectionProgress",
                {
                        { "summary",
                                json11::Json::object{
                                        { "totalFiles", (double)totalFilesDone },
                                        { "totalSize", (double)totalBytesDone },
                                        { "totalSpeed", elapsedStr() },
                                } },
                        { "artifacts", Forensics::ArtifactsToJson(artifacts) },
                        { "currentFile", "" },
                        { "collectionName", collectionName },
                        { "flushing", true },
                });
    }

    // Wait for the last async syncfs to finish before moving to the flush phase.
    drainSyncfs();

    bool cancelled = Forensics::g_cancelForensicCollection.load();

    // After all syncfs calls complete, verify the backing device node still exists.
    // ntfs-3g (FUSE) may silently absorb USB transport errors and return syncfs==0
    // even when the USB was physically removed — the kernel page cache absorbs writes
    // and ntfs-3g pretends success after a lengthy retry (~96 s observed in the field).
    // The kernel removes the device node within milliseconds of USB removal, so
    // this check reliably catches the unplug even when syncfs returned 0.
    if (!cancelled && !hasWriteError && !mountedUsb.empty()) {
        auto probeMp = mountedUsb;
        if (!probeMp.empty() && probeMp.back() == '/')
            probeMp.pop_back();
        std::string probeDevNode;
        {
            std::ifstream procMounts("/proc/mounts");
            std::string line;
            while (std::getline(procMounts, line)) {
                std::istringstream iss(line);
                std::string dev, mnt;
                iss >> dev >> mnt;
                if (mnt == probeMp) {
                    probeDevNode = dev;
                    break;
                }
            }
        }
        if (!probeDevNode.empty() && ::access(probeDevNode.c_str(), F_OK) != 0) {
            hasWriteError = true;
            writeErrorMessage = "USB device removed during collection — data may not have been written";
            alwaysLogAsInfo(
                    "StartForensicCollection: USB device node gone after syncfs — unplug detected",
                    0,
                    (json11::Json::object{ { "devNode", probeDevNode }, { "mp", probeMp } }));
            for (auto &a : artifacts)
                if (a.status == "completed") {
                    a.status = "error";
                    a.errorMessage = writeErrorMessage;
                }
        }
    }

    data.targetDirFiles = targetDirFiles;
    // Pass empty USB path when write error: the FUSE daemon may be dead after
    // USB unplug, and EnsureReportDirectory on a dead FUSE mount blocks ~60 s,
    // which delays ForensicCollectionCompleted and leaves the FSM stuck.
    // The local report copy is still written regardless.
    // Only include artifacts that actually completed in the report.
    std::set<std::string> completedArtifacts;
    for (const auto &a : artifacts)
        if (a.status == "completed")
            completedArtifacts.insert(a.id);

    // Skip USB report on cancel too: if the FUSE daemon is unresponsive (e.g. after
    // a large write-back cache from Phase 1), EnsureReportDirectory blocks ~60 s.
    // The local report copy is still written. The USB is about to be unmounted anyway.
    const auto reportUsbPath = (hasWriteError || cancelled) ? "" : destBase;
    if (!data.SaveReportFile(reportUsbPath, completedArtifacts))
        alwaysLogAsError("StartForensicCollection: failed to save forensic report", 0, destBase);
    else
        alwaysLogAsInfo("StartForensicCollection: forensic report saved", 0, destBase);

    if (cancelled) {
        for (auto &a : artifacts)
            if (a.status == "running") {
                a.status = "error";
                a.errorMessage = "Cancelled";
            }
        // Partial files are intentionally kept in destBase so the user retains
        // whatever data was collected before cancellation. The UI shows
        // "filesKeptAt" to inform the user where the partial data lives.
        alwaysLogAsInfo("StartForensicCollection: cancelled — partial files kept in destination",
                0,
                destBase);

        std::string cancelDevNode;
        std::string cancelMp;
        if (!mountedUsb.empty()) {
            cancelMp = mountedUsb;
            if (!cancelMp.empty() && cancelMp.back() == '/')
                cancelMp.pop_back();
            {
                std::ifstream procMounts("/proc/mounts");
                std::string line;
                while (std::getline(procMounts, line)) {
                    std::istringstream iss(line);
                    std::string dev, mnt;
                    iss >> dev >> mnt;
                    if (mnt == cancelMp) {
                        cancelDevNode = dev;
                        break;
                    }
                }
            }
        }
        if (!cancelMp.empty()) {
            // Kill ntfs-3g by mount path via pkill (reads /proc/PID/cmdline, NOT
            // /proc/PID/fd). This avoids the ~2 min block that fuser causes when it
            // tries to resolve an fd symlink on a FUSE mount while a background
            // syncfs is holding the fd open under I/O pressure.
            // Killing ntfs-3g also causes the in-flight syncfs(fd) in the background
            // thread to receive EIO from the broken FUSE connection and return quickly
            // — no need to flush dirty pages on cancel.
            std::string out;
            Utils::SimpleSpawn(
                    simple_format("pkill -9 -f 'ntfs-3g.*%' 2>/dev/null", cancelMp), out);
        }
        // Wait for the background syncfs thread to exit after ntfs-3g dies.
        // syncfs(fd) returns EIO almost immediately once the FUSE connection breaks,
        // so this wait is typically <100 ms. The 5 s ceiling is a safety net.
        if (pendingSyncfs.valid()) {
            pendingSyncfs.wait_for(std::chrono::seconds(5));
        }
        if (!cancelDevNode.empty()) {
            std::string out;
            // Do NOT run fuser here. After pkill ntfs-3g, the kernel FUSE driver
            // enters an ~90 s "abort" state. fuser scans /proc/PID/fd symlinks that
            // point into the FUSE mount, and those readlink() calls block for the
            // full abort period — causing a ~97 s delay before ForensicsAutoDetected.
            // fuser is redundant: ntfs-3g is the only process with /dev/sddX open,
            // and pkill already killed it. umount -l works regardless of open fds.
            // Use lazy unmount (-l) not force unmount (-f).
            // umount -f on a FUSE filesystem with a large dirty page cache blocks
            // for minutes while the kernel attempts to write each dirty page to the
            // now-dead ntfs-3g daemon and times out per-page.
            // umount -l detaches the filesystem from the VFS namespace immediately
            // and returns in milliseconds; the kernel drops dirty pages in the
            // background when the last reference is gone.
            Utils::SimpleSpawn(simple_format("umount -l % 2>/dev/null", cancelMp), out);
            alwaysLogAsInfo(
                    "StartForensicCollection: cancelled — dirty pages dropped (lazy-unmounted)",
                    0,
                    (json11::Json::object{
                            { "devNode", cancelDevNode }, { "mp", cancelMp } }));
        }
        // After SIGKILL + lazy-unmount, ntfs-3g exited uncleanly and left the
        // NTFS dirty flag set on the destination. The next mount would trigger
        // ntfs-3g journal replay (~205 s) while holding _volumes mutex, blocking
        // GetAvailableExternalMedia and delaying ForensicsAutoDetected by 3+ min.
        // The destination is a write target — its NTFS consistency does not affect
        // forensic correctness (which depends on the source). ntfsfix -d clears
        // the dirty bit (~1 s) so the remount skips journal replay entirely.
        if (!cancelDevNode.empty()) {
            std::string ntfsfixOut;
            Utils::SimpleSpawn(
                    simple_format("ntfsfix -d % 2>/dev/null", cancelDevNode), ntfsfixOut);
        }
        MediaManager::I().UpdateObjectModel();
        auto remountMedia = Forensics::GetAvailableExternalMedia();
        MsgServer::SendToAllConnection("ForensicsAutoDetected",
                json11::Json::object{ { "media", json11::Json(remountMedia) } });
    }

    // Write error cleanup: kill the FUSE process, lazy-unmount, clear the NTFS dirty
    // bit, and refresh the media list — mirrors the cancel cleanup path.
    // Without this the broken FUSE mount persists and the next collection immediately
    // hits EIO because the stale ntfs-3g process still holds the device open.
    if (!cancelled && hasWriteError && !mountedUsb.empty()) {
        auto weMp = mountedUsb;
        if (!weMp.empty() && weMp.back() == '/')
            weMp.pop_back();
        std::string weDevNode;
        {
            std::ifstream procMounts("/proc/mounts");
            std::string line;
            while (std::getline(procMounts, line)) {
                std::istringstream iss(line);
                std::string dev, mnt;
                iss >> dev >> mnt;
                if (mnt == weMp) {
                    weDevNode = dev;
                    break;
                }
            }
        }
        std::string out;
        // pkill reads /proc/PID/cmdline (not fd symlinks) — no FUSE fd block
        Utils::SimpleSpawn(
                simple_format("pkill -9 -f 'ntfs-3g.*%' 2>/dev/null", weMp), out);
        // Wait for any still-running syncfs to get EIO after ntfs-3g dies (~<100 ms)
        if (pendingSyncfs.valid())
            pendingSyncfs.wait_for(std::chrono::seconds(5));
        if (!weDevNode.empty()) {
            // No fuser: same ~90 s FUSE-abort block as the cancel path.
            // pkill (above) already killed ntfs-3g; umount -l needs no zero users.
            Utils::SimpleSpawn(simple_format("umount -l % 2>/dev/null", weMp), out);
            alwaysLogAsInfo(
                    "StartForensicCollection: write error — lazy-unmounted",
                    0,
                    (json11::Json::object{ { "devNode", weDevNode }, { "mp", weMp } }));
        }
        if (!weDevNode.empty()) {
            std::string ntfsfixOut;
            Utils::SimpleSpawn(
                    simple_format("ntfsfix -d % 2>/dev/null", weDevNode), ntfsfixOut);
        }
        MediaManager::I().UpdateObjectModel();
        auto weRemountMedia = Forensics::GetAvailableExternalMedia();
        MsgServer::SendToAllConnection("ForensicsAutoDetected",
                json11::Json::object{ { "media", json11::Json(weRemountMedia) } });
    }

    // Flush write-back cache and downgrade USB to read-only.
    // mount -o remount,ro blocks for up to ~80 s on slow USB drives while the
    // kernel writes buffered pages to disk. To keep Cancel responsive DURING
    // the flush we run it on a background thread and poll the cancel flag at
    // 200 ms intervals. On cancel we force-unmount (umount -f) to unblock the
    // remount syscall immediately; unflushed data is intentionally discarded
    // since the user explicitly cancelled a partial collection.
    cancelled = Forensics::g_cancelForensicCollection.load();
    if (!cancelled && !hasWriteError) {
        auto mp = mountedUsb;
        if (!mp.empty() && mp.back() == '/')
            mp.pop_back();

        std::atomic<bool> flushDone{ false };
        std::string flushOutput;
        std::atomic<int> flushErr{ 0 };
        std::thread flushThread([mp, &flushOutput, &flushErr, &flushDone]() {
            auto cmd = simple_format("mount -o remount,ro % 2>&1", mp);
            std::string out;
            flushErr = Utils::SimpleSpawn(cmd, out);
            flushOutput = out;
            flushDone = true;
        });

        // Helper: SIGKILL ntfs-3g then lazy-unmount to abort the flush immediately.
        // umount -l detaches the filesystem from the VFS namespace in milliseconds.
        // The kernel drops dirty pages in the background; the mount point is free
        // for the next collection's MountUsbForWrite right away.
        auto abortFlush = [&mp]() {
            // Find device node for this mount point via /proc/mounts.
            std::string devNode;
            {
                std::ifstream procMounts("/proc/mounts");
                std::string line;
                while (std::getline(procMounts, line)) {
                    std::istringstream iss(line);
                    std::string dev, mnt;
                    iss >> dev >> mnt;
                    if (mnt == mp) {
                        devNode = dev;
                        break;
                    }
                }
            }
            std::string out;
            // pkill ntfs-3g (reads /proc/PID/cmdline — no FUSE fd block).
            // Do NOT use fuser: same ~90 s FUSE-abort block as the cancel path.
            // umount -l detaches immediately; no zero-fd-holder requirement.
            if (!devNode.empty())
                Utils::SimpleSpawn(
                        simple_format("pkill -9 -f 'ntfs-3g.*%' 2>/dev/null", mp), out);
            Utils::SimpleSpawn(simple_format("umount -l % 2>/dev/null", mp), out);
        };

        while (!flushDone.load()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            if (Forensics::g_cancelForensicCollection.load()) {
                cancelled = true;
                alwaysLogAsInfo(
                        "StartForensicCollection: flush aborted by cancel (force-unmounted)", 0, {});
                abortFlush();
                break;
            }
        }
        flushThread.join();

        if (!cancelled && flushErr != 0)
            alwaysLogAsInfo("StartForensicCollection: remount RO best-effort failed",
                    0,
                    (json11::Json::object{ { "mp", mp }, { "err", flushErr.load() }, { "output", flushOutput } }));

        // After a successful flush, the same ntfs-3g process stays alive in RO mode
        // but its statfs() returns stale free-space data (nr_free_clusters not updated
        // after remount,ro — observed: two 543MB collections both report same availMb).
        // Fresh-mount the destination so the next ForensicsMedia call sees correct space.
        if (!cancelled) {
            std::string devNode;
            {
                std::ifstream procMounts("/proc/mounts");
                std::string line;
                while (std::getline(procMounts, line)) {
                    std::istringstream iss(line);
                    std::string dev, mnt;
                    iss >> dev >> mnt;
                    if (mnt == mp) {
                        devNode = dev;
                        break;
                    }
                }
            }
            if (!devNode.empty()) {
                std::string out;
                // Use clean umount (SIGTERM to ntfs-3g) rather than
                // fuser -k -9 (SIGKILL). After remount,ro there are no open
                // file handles, so umount returns immediately. SIGKILL leaves
                // the NTFS dirty bit set; the next collection's MountUsbForWrite
                // then finds an unclean filesystem, runs ntfsfix, and the repeated
                // kill/remount cycles degrade the NTFS journal to a state where
                // ntfsfix can no longer repair it — causing writes to fail even
                // after ntfsfix reports success.
                Utils::SimpleSpawn(simple_format("umount % 2>/dev/null", mp), out);
                Utils::SimpleSpawn(
                        simple_format("mount -o ro,iocharset=utf8 % % 2>/dev/null", devNode, mp), out);
                alwaysLogAsInfo("StartForensicCollection: destination fresh-remounted for accurate space",
                        0,
                        (json11::Json::object{ { "devNode", devNode }, { "mp", mp } }));
            }
        }
    }

    alwaysLogAsInfo("ForensicCollection END",
            0,
            (json11::Json::object{
                    { "collectionName", collectionName },
                    { "totalFiles", (double)totalFilesDone },
                    { "totalSizeBytes", (double)totalBytesDone },
                    { "elapsed", elapsedStr() },
                    { "cancelled", cancelled },
                    { "pathsNotFound", json11::Json(pathsNotFound) },
            }));

    MsgServer::SendToAllConnection("ForensicCollectionCompleted",
            {
                    { "summary",
                            json11::Json::object{
                                    { "totalFiles", (double)totalFilesDone },
                                    { "totalSize", (double)totalBytesDone },
                                    { "totalSpeed", elapsedStr() },
                            } },
                    { "artifacts", Forensics::ArtifactsToJson(artifacts) },
                    { "collectionName", collectionName },
                    { "cancelled", cancelled },
                    { "writeError", hasWriteError },
                    { "error", hasWriteError ? writeErrorMessage : "" },
                    // When cancelled or write error, partial files are kept — tell the UI where.
                    { "filesKeptAt", (cancelled || hasWriteError) ? destBase : "" },
                    // Predefined auto-detected paths that were not found on any
                    // NTFS volume. UI shows "Some of specified paths not found."
                    { "pathsNotFound", json11::Json(pathsNotFound) },
            });
}

void CancelForensicCollectionHandler(MsgServer::Message message) {
    Forensics::g_cancelForensicCollection = true;
    alwaysLogAsInfo("CancelForensicCollection: flag set", 0, {});

    // The collection thread drives ntfscat via SimpleSpawn (popen/pclose), which
    // blocks in pclose until the subprocess exits.  Setting the cancel flag alone
    // is not enough: the thread cannot check the flag while it is waiting inside
    // pclose.  Kill any running ntfscat so pclose returns immediately and the
    // thread can reach the flag check and exit cleanly.
    {
        std::string out;
        auto ret = Utils::SimpleSpawn("pkill -SIGKILL -x ntfscat 2>/dev/null", out);
        alwaysLogAsInfo("CancelForensicCollection: killed ntfscat", 0,
                (json11::Json::object{ { "ret", ret } }));
    }

    // Wait for ForensicCollectionCompleted to be dispatched before sending this ACK.
    // The collection loop checks the flag every ~200 ms and exits quickly; the
    // FsmGuard at the end of StartForensicCollectionHandler transitions the FSM
    // FORENSIC_COLLECTION → IDLE only AFTER ForensicCollectionCompleted is sent,
    // so polling for that transition guarantees message ordering.
    // 30-second timeout is a safety valve; normal cancellation takes ~2 seconds.
    const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (DriveFSM::Instance().CurrentState() == "FORENSIC_COLLECTION" &&
            std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }

    message.outPayload = json11::Json::object{ { "cancelled", true } };
    message.Send();
}

void VerifyManualPathsHandler(MsgServer::Message message) {
    namespace fs = std::filesystem;
    auto paths = message.inPayload["paths"].array_items();
    bool valid = true;
    for (const auto &p : paths) {
        auto path = p.string_value();
        std::error_code ec;
        if (!fs::exists(path, ec) || !fs::is_directory(path, ec)) {
            valid = false;
            break;
        }
        // Check readable by attempting to open the directory
        try {
            fs::directory_iterator it(path, ec);
            if (ec) {
                valid = false;
                break;
            }
        } catch (...) {
            valid = false;
            break;
        }
    }
    message.outPayload = { { "valid", valid }, { "paths", message.inPayload["paths"] } };
    message.type = "VerifyManualPaths";
    message.Send();
}

void DoVaultDeputy(MsgServer::Message message);
/* FD-7569 -- bring the link up from [NETWORK] in the ignition file, before anything needs it.
 *
 * Runs from RunMdd rather than from Session because everything light-touch does afterwards is
 * useless without a network: Session calls CheckLicenseInfoOnBoot as soon as Core answers, and the
 * Central Management auto-enrollment follows it. By the time either runs, the decision to join a
 * network has to be finished, not queued.
 *
 * It therefore BLOCKS, bounded by nmcli's --wait. There are no notifications here on purpose: the
 * WebSocket server has not started, so NotificationCenter would broadcast to nobody. The log is the
 * only channel that exists this early, which is exactly why every outcome writes one.
 */
/* FD-7569 -- enroll this drive for OTP from the [OTP] section of the ignition file.
 *
 * This is the enrollment the Toolkit performs over USB (FlashManager::NewEnrollment), moved onto
 * the drive so a fleet can be provisioned without plugging every stick into a Windows machine.
 *
 * It runs at the TOP of RunMdd, before StartUpMDD, because OTP is a GATE: RestrictionCheckPassed
 * consults it on scans, file copies, report deletion and licence activation from the UI. A drive
 * that finishes enrolling after the first handler has already answered would have let exactly one
 * request through un-gated, and which request that is would depend on timing.
 */
void ApplyIgnitionOtp() {
    const auto ini = ignition::Ini::Read();
    if (!ini) {
        return; // no ignition file -- the ordinary, unconfigured case
    }

    /* `enroll` is what decides, and it is a separate key from `approver` on purpose. The approver
     * is a label; making the presence of a label mean "turn on an access gate" hides the decision
     * inside a field nobody reads as a switch, and leaves no way to write the file with the name
     * filled in and the feature off. */
    if (!ini->Bool(ignition::kSectionOtp, "enroll")) {
        if (ini->HasSection(ignition::kSectionOtp)) {
            alwaysLogAsInfo("[ApplyIgnitionOtp] ignition [OTP] enroll is not set, not enrolling", 0,
                    (json11::Json::object{ { "enroll_stated", ini->Has(ignition::kSectionOtp, "enroll") } }));
        }
        return;
    }

    /* OTP from the ignition file requires a Central Management that WORKS, and refusing without one
     * is the difference between a drive that ends up managed and one that ends up merely locked.
     *
     * The secret this enrollment creates is generated on the drive, so nobody holds it yet -- the
     * approver's authenticator is filled in later, by Central Management pushing a real approver
     * and secret (ApplyCentralManagementEnrollment). With no CM to do that, the drive would raise
     * the gate and then demand a one-time password that no one on earth can produce: scans, file
     * copies and report deletion blocked for good, with no way back short of re-flashing it.
     *
     * So the check is a real round trip, not a "is the key present" test. A typo in the url or a
     * revoked registration code would pass the latter and still leave the drive locked, which is
     * precisely the outcome that has to be impossible. */
    if (!OcmHandler::IsIgnitionCentralManagementUsable()) {
        alwaysLogAsError("[ApplyIgnitionOtp] ignition Central Management is not usable, refusing to enroll for OTP",
                0, {});
        return;
    }

    const auto serial = Utils::GetDriveSerialNumberAndMpoint().first;
    if (serial.empty()) {
        /* Every marker and every row is keyed by the serial. Enrolling without one would write a
         * database this drive can never match against itself, which reads as tampering and locks
         * the drive with no way to unlock it. */
        alwaysLogAsError("[ApplyIgnitionOtp] drive serial unavailable, refusing to enroll", 0, {});
        return;
    }

    /* The approver is optional. Naming one is useful when a person owns the drive, but a fleet
     * enrolled from a file usually has no such person, and the alternative to a default is an
     * empty approver -- which AdminModeRequired reads as a FAKE approver, i.e. as the drive NOT
     * being enrolled at all. "MDD: <serial>" is the drive naming itself, and it is per-drive, so
     * an approver list stays readable rather than filling with identical placeholders. */
    auto approver = ini->Value(ignition::kSectionOtp, "approver");
    if (approver.empty()) {
        approver = simple_format("MDD: %", serial);
        alwaysLogAsInfo("[ApplyIgnitionOtp] no approver named, defaulting to the drive's own name", 0,
                (json11::Json::object{ { "approver", approver } }));
    }

    DTKOTPDatabase::Instance(g_driveDbPath).EnrollFromIgnition(serial, Utils::GetDeploymentId(), approver);
}

void ApplyIgnitionNetwork() {
    const auto ini = ignition::Ini::Read();
    if (!ini) {
        return; // no ignition file -- the ordinary, unconfigured case
    }

    const auto ssid = ini->Value(ignition::kSectionNetwork, "ssid");
    if (ssid.empty()) {
        if (ini->HasSection(ignition::kSectionNetwork)) {
            alwaysLogAsError("[ApplyIgnitionNetwork] ignition [NETWORK] has no ssid, nothing to join", 0, {});
        }
        return;
    }

    /* NO "am I already connected?" CHECK, deliberately.
     *
     * There used to be one, on the theory that an admin naming a network was saying "here is how to
     * get online if you need to" rather than "prefer this". The field disagreed: a drive with an
     * Ethernet cable plugged in silently ignored a perfectly good [NETWORK] section, and an ssid
     * that was written and then never joined reads as a broken feature, not as a policy.
     *
     * Joining anyway is also the harmless direction. NetworkManager keeps both links and routes by
     * metric, where a wired connection already outranks Wi-Fi -- so the cable stays in charge while
     * the drive additionally has the network it was told about, which is what matters when the
     * cable is pulled or was never the route to Central Management in the first place. */
    const auto password = ini->Value(ignition::kSectionNetwork, "password");
    auto identity = ini->Value(ignition::kSectionNetwork, "identity");
    if (identity.empty()) {
        identity = ini->Value(ignition::kSectionNetwork, "username"); // the SMC's Wi-Fi page calls it Username
    }
    const bool hidden = ini->Bool(ignition::kSectionNetwork, "hidden");
    const auto security = NetworkManager::ResolveWifiSecurity(ini->Value(ignition::kSectionNetwork, "security"), identity,
            password, hidden);

    /* Credentials are never logged -- only whether they were given, which is what tells a missing
     * key from a rejected one. */
    alwaysLogAsInfo("[ApplyIgnitionNetwork] joining Wi-Fi from the ignition file", 0,
            (json11::Json::object{ { "ssid", ssid }, { "security", security.empty() ? "auto" : security }, { "hidden", hidden },
                    { "password_length", static_cast<int>(password.size()) }, { "has_identity", !identity.empty() } }));

    if (security.empty()) {
        if (const auto result = NetworkManager::ConnectWifi(ssid, password); result != NetworkManager::WifiJoinResult::Connected) {
            alwaysLogAsError("[ApplyIgnitionNetwork] could not join the Wi-Fi network named in the ignition file", 0,
                    (json11::Json::object{ { "ssid", ssid }, { "reason", NetworkManager::WifiJoinResultName(result) } }));
            NetworkManager::SetPendingIgnitionWifiWarning(NetworkManager::IgnitionWifiWarning(result, ssid));
        }
        return;
    }

    NetworkManager::WifiProfile profile;
    profile.ssid = ssid;
    profile.security = security;
    profile.password = password;
    profile.hidden = hidden;
    profile.autoconnect = ini->Bool(ignition::kSectionNetwork, "autoconnect", true);
    profile.identity = identity;
    const auto eap = ini->Value(ignition::kSectionNetwork, "eap");
    profile.eap = eap.empty() ? "peap" : NetworkManager::LowerAscii(eap);
    const auto phase2 = ini->Value(ignition::kSectionNetwork, "phase2");
    profile.phase2 = phase2.empty() ? "mschapv2" : NetworkManager::LowerAscii(phase2);
    profile.anonymousIdentity = ini->Value(ignition::kSectionNetwork, "anonymous_identity");
    profile.domain = ini->Value(ignition::kSectionNetwork, "domain");

    /* The CA certificate is staged BEFORE the profile is written, and a certificate that was named
     * but cannot be used stops the join outright. Carrying on without it would quietly turn a
     * validated enterprise connection into an unvalidated one -- handing the password to whichever
     * RADIUS server answers -- which is precisely what the admin named a CA to prevent. */
    const auto caCert = ini->Value(ignition::kSectionNetwork, "ca_cert");
    if (!caCert.empty()) {
        if (security != "wpa-eap") {
            alwaysLogAsError("[ApplyIgnitionNetwork] ca_cert is only used by wpa-eap, ignored", 0,
                    (json11::Json::object{ { "ssid", ssid }, { "security", security } }));
        } else {
            std::string error;
            profile.caCert = NetworkManager::StageWifiCaCert(
                    std::filesystem::path(ignition::kIgnitionFilePath).parent_path().string(), caCert,
                    NetworkManager::kWifiCaCertDir, ssid, error);
            if (profile.caCert.empty()) {
                alwaysLogAsError("[ApplyIgnitionNetwork] CA certificate unusable, Wi-Fi not configured", 0,
                        (json11::Json::object{ { "ssid", ssid }, { "reason", error } }));
                return;
            }
        }
    } else if (security == "wpa-eap") {
        alwaysLogAsInfo("[ApplyIgnitionNetwork] no ca_cert: the RADIUS server's certificate will not be validated", 0,
                (json11::Json::object{ { "ssid", ssid } }));
    }

    if (const auto result = NetworkManager::ConnectWifiProfile(profile); result != NetworkManager::WifiJoinResult::Connected) {
        alwaysLogAsError("[ApplyIgnitionNetwork] could not join the Wi-Fi network named in the ignition file", 0,
                (json11::Json::object{ { "ssid", ssid }, { "security", security },
                        { "reason", NetworkManager::WifiJoinResultName(result) } }));
        /* FD-7994: the operator is told on screen once the UI connects (SendNetworkStatus). */
        NetworkManager::SetPendingIgnitionWifiWarning(NetworkManager::IgnitionWifiWarning(result, ssid));
    }
}

int RunMdd(int argc, const std::vector<std::string> &argv) {
    auto loglevel = std::getenv("MDD_LOG_LEVEL");
    if (loglevel != nullptr)
        SetLogLevel(loglevel);
    else
        SetLogLevel(LogLevel::info);
    string log_dir = "/opt/ometadefender-drive/Log/";
    Filesystem::MakePath(log_dir);
    std::string log_file = "/opt/ometadefender-drive/Log/mdd_" + FormatGmtLogTime();
    auto log_stream = std::ofstream(log_file, std::ofstream::out | std::ofstream::app);
    SetLogStream(log_stream);

    if (!log_stream.is_open()) {
        cerr << "failed to open logfile. exitting..." << endl;
        return -1;
    }

    alwaysLogAsInfo("mdd started", 0, {});

    ////??????????????????????????????????//////////////////////////????????????????????????/////////////
    ///
    ///            Do Not put anything in RunMdd above logging. We need to log stuff or exit
    ///
    ////??????????????????????????????????//////////////////////////????????????????????????/////////////
    alwaysLogAsInfo("cleanup drive, before core start -> before run mdd-init.sh", 0, {});
#ifndef MDD_DEBUG
    cleanup_drive();
#endif
#if defined(__linux__)
    {
        constexpr int32_t mdd_target_nice = -4;
        if (setpriority(PRIO_PROCESS, 0, mdd_target_nice) != 0) {
            alwaysLogAsInfo(simple_format("setpriority(nice %): % (MDD may lack CAP_SYS_NICE or sufficient privileges)", std::to_string(mdd_target_nice), std::strerror(errno)), 0, {});
        } else {
            alwaysLogAsInfo(simple_format("MDD process nice set to %", std::to_string(mdd_target_nice)), 0, {});
        }
    }
#endif
    /* FD-7569: both before StartUpMDD, and in THIS order.
     *
     * The network first, because OTP enrollment now proves the Central Management in the ignition
     * file actually answers before it raises the gate -- a probe that cannot reach the network
     * always says no, so a Wi-Fi-only drive would never enroll. It also has to be up before
     * StartUpMDD for its own reasons: Session activates the licence as soon as Core answers, and
     * Central Management enrollment follows.
     *
     * OTP second, but still ahead of StartUpMDD, because OTP is a gate that RestrictionCheckPassed
     * consults -- including on the scan Session starts by itself through AutorunWrapper. A drive
     * that finished enrolling after that had fired would have let exactly one scan through
     * un-gated, and which one would depend on timing. */
    ApplyIgnitionNetwork();
    ApplyIgnitionOtp();

    MsgServer::Instance().AddHandlers(
            {
                    { "SetEpochTime", &SetEpochTime },
                    { "SetTimeZone", &SetTimeZone },
            });
    StartUpMDD();

    // Start Server and UI
    MsgServer::Instance().InitExceptionHandler(ExceptionHandler);
    MsgServer::Instance().AddHandlers(
            {
                    { "Session", &Session },
                    { "MDDVersionOutdated", &MDDVersionOutdated },
                    { "SetActiveLanguage", &SetActiveLanguage },
                    { "ExitApp", &ExitApp },

                    // Network Management
                    { "OpenWifiSetting", &OpenNetworkSettings }, /* the UI/LCD message name predates wired support */

                    // File Picker
                    { "GetDirectoryChildren", &GetDirectoryChildren },

                    // Set EULA / Sample Sharing
                    { "SetEulaSampleSharing", &SetEulaSampleSharing },

                    // Engine
                    { "CanUpdateEngine", &CanUpdateEngine },
                    { "InitEngineStatus", &InitEngineStatus },
                    { "EngineStatus", &GetEngineStatus },
                    { "TriggerOnlineEngineUpdate", &TriggerOnlineEngineUpdate },
                    { "TriggerOfflineEngineUpdate", &AuthorizationGate::Require<&TriggerOfflineEngineUpdate, AuthorizationGate::kEngineControl> },
                    { "TriggerEnableNonProductionEngines", &TriggerEnableNonProductionEngines },
                    { "ToggleEngine", &AuthorizationGate::Require<&ToggleEngine, AuthorizationGate::kEngineControl> },
                    { "ListEngines", &GetListEngines },

                    // CM
                    { "CentralManagementManage", &AuthorizationGate::Require<&OcmHandler::CentralManagementManage, AuthorizationGate::kCentralManagement> },
                    { "CentralManagementCheckSettings", &AuthorizationGate::Require<&OcmHandler::CentralManagementCheckSettings, AuthorizationGate::kCentralManagement> },
                    { "CentralManagementUnManage", &AuthorizationGate::Require<&OcmHandler::CentralManagementUnManage, AuthorizationGate::kCentralManagement> },
                    { "CentralManagementSyncReports", &OcmHandler::CentralManagementSyncReports },

                    // Upgrade
                    { "DownloadUpdate", &DownloadUpgrade },
                    { "StopDownloadUpdate", &StopDownloadUpgrade },
                    { "CheckForUpdate", &CheckForUpgrade },
                    { "RestartToUpdate", &RestartToUpgrade },
                    { "CheckReleaseNotes", &CheckReleaseNotes },

                    // Media Unlock
                    { "StartMediaUnlockStatus", &StartMediaUnlockStatus },
                    { "StopMediaUnlockStatus", &StopMediaUnlockStatus },

                    // Scan
                    { "QuerySingleVuln", &QuerySingleVuln },
                    { "QueryVuln", &QueryVuln },
                    { "QueryDLP", &QueryDLP },
                    { "QueryFileDetail", &QueryFileDetail },
                    { "TriggerScan", &TriggerScanInterface },
                    { "TriggerScanWithWorkflow", &TriggerScanInterface },
                    { "TriggerCustomScan", &TriggerCustomScan },
                    { "Results", &Results },
                    { "ReportNameList", &ReportNameList },
                    { "SelectReport", &SelectReport },
                    { "GenerateReports", &GenerateReportsUi },
                    { "DeleteReports", &DeleteReports },
                    { "CleanupDrive", &CleanupDrive },
                    { "PauseScan", &PauseScan },
                    { "UnpauseScan", &UnpauseScan },
                    { "CancelScan", &CancelScan },
                    { "CancelReadyToScan", &CancelReadyToScan },

                    // Differential Scan
                    { "ResetHashDb", &ResetHashDb },

                    // License
                    { "ActivateLicense", &ActivateLicense },
                    //{ "DeactivateLicense", DeactivateLicense },
                    { "StartAutoLicense", &StartAutoLicense },

                    // Settings and configs
                    { "GetSettings", &GetSettings },
                    { "SetSettings", &SetSettings },
                    { "RevertSettings", &RevertSettings },
                    { "UpdateVaultServer", &AuthorizationGate::Require<&UpdateVaultServer, AuthorizationGate::kVaultServer> },
                    { "GetListVault", &GetListVault },
                    { "SetAccelerometerDetection", &SetAccelerometerDetection },

                    // Support package
                    { "GenerateSupportPackage", &GenerateSupportPackage },
                    { "CancelGenerateSupportPackage", &CancelGenerateSupportPackage },

                    // Copy clean files
                    { "QuerySubFoldersDest", &QuerySubFolderOfDest },
                    { "QuerySubFoldersAndFileSrc", &QuerySubFoldersAndFilesOfSrc },
                    { "DoCopyFile", &DoCopyFile },
                    { "TriggerCopyFile", &TriggerCopyFile },
                    { "CancelCopyFile", &CancelCopyFile },
                    { "PauseCopyFile", &PauseCopyFile },
                    { "ResumeCopyFile", &ResumeCopyFile },
                    { "Response", &Response },
                    { "DecryptAndMountDevice", &DecryptAndMountDevice },
                    { "SelectUSB", &SelectUSB },
                    { "SelectVault", &SelectVault },
                    { "RefreshMediaList", &RefreshMediaList },
                    { "SelectTransferType", &SelectTransferType },

                    // Restoration
                    { "TriggerRestoration", &AuthorizationGate::Require<&TriggerRestoration, AuthorizationGate::kRestoration> },
                    { "DoRestoration", &AuthorizationGate::Require<&DoRestoration, AuthorizationGate::kRestoration> },
                    { "CancelRestoration", &AuthorizationGate::Require<&CancelRestoration, AuthorizationGate::kRestoration> },

                    // RAID Info
                    { "GetRaidData", &GetRaidData },
                    { "RebootDevice", &RebootDevice },

                    // Report
                    { "RenameReport", &RenameReport },
                    { "HostMediaStatus", &HostMediaStatus },

                    // WorkFlow
                    { "CreateWorkFlow", &CreateWorkFlow },
                    { "ChangeWorkFlowName", &ChangeWorkFlowName },
                    { "DeleteWorkFlow", &DeleteWorkFlow },
                    { "GetAllWorkFlow", &GetAllWorkFlow },
                    { "ReportOfWorkFlow", &ReportOfWorkFlow },
                    { "WorkflowSuggestedName", &WorkflowSuggestedName },

                    // Data Integrity
                    { "SetBaseLine", &AuthorizationGate::Require<&SetBaseLine, AuthorizationGate::kWorkflowBaseline> },
                    { "IntegrityDirs", &IntegrityDirs },

                    // Vault Deputy
                    { "ProcessVaultDeputy", &DoVaultDeputy },

                    // LCD stuff
                    { "ModalTrigerScanErrorClosed", &LCDModalTrigerScanErrorClosed },
                    { "NotifyLcdOnUiDashboard", &NotifyLcdOnUiDashboard },
                    { "NotifyLcdOnUiSettings", &NotifyLcdOnUiSettings },
                    { "NotifyLcdOnUiEnginesPage", &NotifyLcdOnUiEnginesPage },
                    { "NotifyLcdOnUiDisksPage", &NotifyLcdOnUiDisksPage },
                    { "NotifyLcdLeavingUiSettings", &NotifyLcdLeavingUiSettings },
                    { "NotifyLcdUiSelectScanMode", &NotifyLcdUiSelectScanMode },
                    { "NotifyLcdLeavingUiDashboard", &NotifyLcdLeavingUiDashboard },
                    { "NotifyLcdShowSetupModal", &ForwardMessage },
                    { "NotifyLcdCloseSetupModal", &ForwardMessage },
                    { "NotifyLcdBackToReport", &ForwardMessage },
                    { "LCDForensicCollection", &ForwardMessage },
                    { "NotifyLcdWorkflowTriggerScanError", &ForwardMessage },
                    { "NotifyLcdReportWorkflowTriggerScanError", &ForwardMessage },
                    { "CancelEnteringAdminCode", &ForwardMessage },
                    { "NotifyLcdCancelEnginePolicyModal", &ForwardMessage },
                    { "NotifyLcdUpdateEnginePolicyModal", &ForwardMessage },
                    { "NotifyLcdMDDVersionOutdated", &ForwardMessage },

                    // LCD request via UI
                    { "LCDSmartScan", &ForwardMessage },
                    { "LCDFullScan", &ForwardMessage },
                    { "LCDShutdownDrive", &ForwardMessage },
                    { "LCDClosesUISmartScanError", &ForwardMessage },
                    { "LCDEnginesInactiveNo", &ForwardMessage },
                    { "LCDEnginesInactiveYes", &ForwardMessage },
                    { "LCDNecessaryEnginesNotReady", &ForwardMessage },
                    { "LCDWFPathNotFound", &ForwardMessage },
                    { "LCDSelectScanMode", &ForwardMessage },
                    { "LCDCustomScan", &ForwardMessage },
                    { "LCDSkipNetworkConn", &ForwardMessage },
                    { "LCDCancelScan", &ForwardMessage },
                    { "LCDCancelEnginePolicyModal", &ForwardMessage },
                    { "LCDUpdateEnginePolicyModal", &ForwardMessage },
                    // LCD get info from backend
                    { "GetActiveAvEngNo", &GetActiveAvEngNo },
                    { "MDDEngineStatus", &MDDEngineStatus },
                    { "GetEngine", &GetEngine },
                    { "CurrentScanOption", &CurrentScanOption },
                    { "Enterprise", &Enterprise },
                    { "OnBootInfo", &OnBootInfo },
                    { "CheckEnginesOutdated", &CheckEnginesOutdated },
                    // Paging SelectReport
                    { "AddSelectedPath", &AddSelectedPath },
                    { "SelectAll", &SelectAll },
                    // FD-7551 Skip by Hash protocol (FD-7577 owns AddSkipByHashFromReport)
                    { "GetSkipByHashList", &GetSkipByHashList },
                    { "AddSkipByHash", &AddSkipByHash },
                    { "AddSkipByHashFromReport", &AddSkipByHashFromReport },
                    { "GetSelectedFilesList", &GetSelectedFilesList },
                    { "DeleteSkipByHash", &DeleteSkipByHash },
                    // FD-5531 Skip by Hash dialog: counts for the card, snapshot + batched Save
                    { "GetSkipByHashCounts", &GetSkipByHashCounts },
                    { "GetSkipByHashSnapshot", &GetSkipByHashSnapshot },
                    { "SaveSkipByHashList", &SaveSkipByHashList },
                    // FD-5530: drop one long-running file from the scan in progress
                    { "SkipFileScan", &SkipFileScan },
                    // FD-7632: stop scanning one file and put its hash on the skip list
                    { "SkipFileWhileProcessing", &SkipFileWhileProcessing },
                    { "SelectReportPaging", &SelectReportPaging },
                    // FD-3326 | CrowdStrike
                    { "DeleteCrowdStrike", &DeleteCrowdStrike },
                    // challenge response
                    { "SetAdminMode", &SetAdminMode },
                    { "GenerateQRLink", &GenerateQRLink },

                    // Forensics (FD-6394)
                    { "ForensicsMedia", &GetForensicsMedia },
                    { "ForensicsDestinations", &GetForensicsDestinations },
                    { "CreateForensicsFolder", &CreateForensicsFolderHandler },
                    { "EvaluateForensicSelection", &EvaluateForensicSelectionHandler },
                    { "StartForensicCollection", &StartForensicCollectionHandler },
                    { "CancelForensicCollection", &CancelForensicCollectionHandler },
                    { "VerifyManualPaths", &VerifyManualPathsHandler },

                    // Notice: newly added messages should be considered to add into exclude_msg as following:
                    // File: MsgServer.h
                    //     void OnJsonMessage(pConnection connection, json11::Json jsonIn) {
                    //     std::vector<std::string> exclude_msg{"Session",
                    //                                          "ListEngines",
                    //                                          "IntelRaidData",
                    //                                          "SetEulaSampleSharing",
                    //                                          "CheckForUpdate",
                    //                                          "EngineStatus",
                    //                                          "ExitApp",
                    //                                          "MDDEngineStatus",
                    //                                          "NotifyLcdShowSetupModal",
                    //                                          "NotifyLcdOnUiEnginesPage",
                    //                                          "Enterprise",
                    //                                          "CheckEnginesOutdated",
                    //                                          "GetListLocalTimezone"
            });

    std::thread ui_thread([]() {
#ifdef MDD_DEBUG
        // in MDD_DEBUG mode, DesktopUI and MVP work together
        cout << "Launching ui, but we're in debug mode" << endl;
        system("/os/prod-scripts/setup-guest-network.sh");
#elif defined(QA_BUILD)
        // QA build: launch with remote debugging enabled for CDP, and DevTools (electron.js, ELECTRON_ENV)
        alwaysLogAsInfo("start UI app [QA]", 0, {});
        cout << "Launching ui, QA mode with remote debugging" << endl;
        system("ELECTRON_ENV=development nice -n -5 ./ui/ui --no-sandbox --disable-gpu --remote-debugging-port=9222");
        alwaysLogAsInfo("start UI app [QA done]", 0, {});
#else
        alwaysLogAsInfo("start UI app [1]", 0, {});
        cout << "Launching ui, we're in release mode" << endl;
        system("nice -n -5 ./ui/ui --no-sandbox --disable-gpu");
        alwaysLogAsInfo("start UI app [2]", 0, {});
#endif
    });

    MsgServer::Instance().WaitOnServerQuit();
    {
        //PostActionDatabase::Instance().backup();
        auto stop_time = duration_cast<seconds>(system_clock::now().time_since_epoch()).count();
        DeleteRestoreDatabase::Instance().UpdateStoptimeByBootSession(DeleteRestoreDatabase::Instance().GetBootSessionId(), stop_time);
    }
    ui_thread.join();

    return 0;
}
