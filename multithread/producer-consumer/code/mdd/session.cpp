#include "session.h"
#include "../xplat/client/infection/BlockPath.h"
#include "CoreAvailabilityNotice.h"
#include "Engine.h"
#include "HashList/HashListDatabase.h"
#include "IntegrityCheck.h"
#include "MdCoreFuncs.h"
#include "MdCoreSppRunner.h"
#include "MddCoreApi/reports.h"
#include "MediaManager.h"
#include "MsgServer.h"
#include "NotificationCenter.h"
#include "Quarantine/ScanIntegration.h"
#include "TaskController.h"
#include "WorkFlow.h"
#include "bios_scanner/IBiosDump.h"
#include "database/ReportInstance.h"
#include "database/file_db.h"
#include "engine_guard/ScanEngineGuard.h"
#include "scan_activation/RequiredScanCoverage.h"
#include "scan_technology_flags.h"
#include "settings.h"
#include "settings/DiffScanBaseline.h"
#include "settings/configuration.h"
#include "smartscan/SmartScanProfile.h"
#include "telemetry/Telemetry.h"
#include "update/infrastructure/CorePackageMapper.h"
#include "utils/StringUtils.h"

#include "DeviceLayout.h"
#include <dirent.h>
#include <sys/stat.h>
#include <algorithm>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <iterator>
#include <limits>
#include <mutex>
#include <system_error>
#include <vector>

using namespace std::chrono;

#define NUM_PARSING_THREADS (uint(5))
extern json11::Json::object SetScanSetting(const json11::Json &options, const json11::Json &settings, const json11::Json &target_paths);
extern void GetEngineStatus(MsgServer::Message message);

struct BiosRead g_BiosRead;
namespace {
/* The walk Filesystem::FindFiles does (xplat Filesystem_unix.cpp: lstat each entry, recurse into
 * directories, count regular files only), with the size taken from that same lstat. countScanPath
 * used to stat every file twice -- FindFiles' lstat, then std::filesystem::file_size -- and every
 * directory twice, on the media being scanned, while MD Core reads the same media. */
void CountDirectory(const std::string &dirPath, ScanPathTotals &totals, LstatFn lstatFn) {
    DIR *dirp = ::opendir(dirPath.c_str());
    if (!dirp) {
        return;
    }
    while (struct dirent *entry = ::readdir(dirp)) {
        if (std::strcmp(entry->d_name, ".") == 0 || std::strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        const std::string filePath = dirPath + entry->d_name;
        struct stat st {};
        if (lstatFn(filePath.c_str(), &st) < 0) {
            continue;
        }
        if (S_ISDIR(st.st_mode)) {
            CountDirectory(Filesystem::EnsurePathEnding(filePath), totals, lstatFn);
        } else if (S_ISREG(st.st_mode)) {
            totals.files++;
            totals.bytes += static_cast<uint64_t>(st.st_size);
        }
    }
    ::closedir(dirp);
}
} // namespace

ScanPathTotals countScanPath(json11::Json::array paths, LstatFn lstatFn) {
    ScanPathTotals totals;

    for (auto path : paths) {
        if (path == "") {
            continue;
        }

        struct stat st {};
        if (lstatFn(path.string_value().c_str(), &st) < 0) {
            continue;
        }
        if (S_ISDIR(st.st_mode)) {
            CountDirectory(path.string_value(), totals, lstatFn);
        } else if (S_ISREG(st.st_mode)) {
            totals.files++;
            totals.bytes += static_cast<uint64_t>(st.st_size);
        }
    }

    return totals;
}

ScanPathTotals countScanPath(json11::Json::array paths) {
    return countScanPath(std::move(paths), ::lstat);
}

std::string ProcessBlockPath(std::string filename) {
    StringUtils::replace_all(filename, "//", "/");
    return filename;
}

ScanSession::ScanSession() :
        _sessionUuid(Utils::MakeUuid()),
        _jobId(),
        _reportName(),
        _baseReport(),
        _BIOSFile(),
        _numFiles{ 0 },
        _numBytes{ 0 },
        _processedBytes{ 0 },
        _scanPath(),
        _bootSectors(),
        _options(),
        _workflow(),
        _settings(),
        _scanCounts(),
        _jsonGenerator(nullptr),
        _blockedFiles{},
        _scanElapsedTime(),
        _copyFileSession(nullptr),
        _message{},
        _integrityData(nullptr),
        _isCanceled(false),
        _cancelReason(),
        _isPaused(false),
        _useCoo(false),
        _integrityCheck(false),
        _scanBootsector(false),
        _scanFirmware(false),
        _process(nullptr),
        _integrityJob(nullptr),
        _mountPointLabelMap(MediaManager::I().CreateMountPointLabelMap()),
        _hashDb(nullptr),
        _new_scan(false),
        _wf_lookup_id(),
        _cached_id(),
        _archive_passwords_revision() {}

// FD-7616: see CoreAvailabilityNotice.h. One instance for the process, because Core is one service.
static mdd::scan::CoreAvailabilityNotice &CoreNotice() {
    static mdd::scan::CoreAvailabilityNotice notice([](bool raise) {
        if (raise) {
            alwaysLogAsError("[FD-7616] MD Core is not reachable, raising the scan service notice", 0, {});
            FatalNotification(mdd::scan::CORE_UNAVAILABLE_NOTICE, false, true, mdd::scan::CORE_UNAVAILABLE_NOTICE_NAME).Action();
        } else {
            alwaysLogAsInfo("[FD-7616] MD Core answered again or the scan ended, clearing the scan service notice", 0, {});
            FatalNotification("", false, true, mdd::scan::CORE_UNAVAILABLE_NOTICE_NAME).Action();
        }
    });
    return notice;
}

std::shared_ptr<HashDatabase> ScanSession::GetHashDb() const {
    // Atomic load: safe to call concurrently with SetHashDb from any thread.
    // (Plain `return _hashDb;` would race with concurrent assignment.)
    return std::atomic_load_explicit(&_hashDb, std::memory_order_acquire);
}

void ScanSession::SetHashDb(std::shared_ptr<HashDatabase> hashDb) {
    std::atomic_store_explicit(&_hashDb, std::move(hashDb), std::memory_order_release);
}

void ScanSession::SetNewScan(bool new_scan) {
    _new_scan = new_scan;
}

bool ScanSession::IsNewScan() const {
    return _new_scan;
}

void ScanSession::SetWorkflowLookupId(const std::string &lookup_id) {
    _wf_lookup_id = lookup_id;
}

std::string ScanSession::GetWorkflowLookupId() const {
    return _wf_lookup_id;
}

void ScanSession::SetCachedId(const std::string &cached_id) {
    _cached_id = cached_id;
}

std::string ScanSession::GetCachedId() const {
    return _cached_id;
}

void ScanSession::SetArchivePasswordsRevision(const std::string &revision) {
    _archive_passwords_revision = revision;
}

std::optional<std::string> ScanSession::ArchivePasswordsRevision() const {
    return _archive_passwords_revision;
}

ScanSession::~ScanSession() {
    if (_copyFileSession) {
        delete _copyFileSession;
    }
    if (_jsonGenerator) {
        delete _jsonGenerator;
    }
    if (_process)
        delete _process;
}

bool ScanSession::IsCanceled() const {
    return _isCanceled;
}

std::string ScanSession::Uuid() const {
    return _sessionUuid;
}

void ScanSession::UpdateSkippedFile(double skipped_files) {
    _scanCounts.skipped += skipped_files;
    _scanCounts.files += skipped_files;
    mdd::telemetry::Telemetry::Instance().RecordUnreadable(static_cast<uint64_t>(skipped_files));
}

void ScanSession::UpdateSkippedFileToJon(const std::string &filepath, const json11::Json &result) {
    ExportJson json(result, filepath, _jsonGenerator);
    json.Process();
}

std::string ScanSession::ReportName() const {
    return _reportName;
}

std::string ScanSession::Hostname() const {
    return _hostname;
}

std::string ScanSession::HostOs() const {
    return _hostOs;
}

void ScanSession::SetReportName(std::string newReportName) {
    _reportName = newReportName;
}

std::string ScanSession::JobId() const {
    return _jobId;
}

void ScanSession::SetJobId(std::string id) {
    _jobId = id;
}

void ScanSession::SetStartTime(const int &start_time) {
    _start_time = start_time;
}
int ScanSession::GetStartTime() const {
    return _start_time;
}

json11::Json::array ScanSession::ScanPath() const {
    return _scanPath;
}

ScanSession *const CurrentScan() {
    return SessionManager::Instance().CurrentScan();
}

ScanTechnologyFlags ResolveScanTechnologyFlags(ScanMode scan_mode, const json11::Json &options,
        const json11::Json &settings) {
    const bool is_smart_scan = (scan_mode == ScanMode::SMART_SCAN);
    const bool is_custom_scan = (scan_mode == ScanMode::CUSTOM_SCAN);
    const bool dlp_pref = settings["dlp"]["enable"].bool_value();
    const bool vuln_pref = settings["vulnerability"]["enable"].bool_value();
    const bool coo_pref = settings["coo"]["enable"].bool_value();
    // FD-7308 Part 2 / FD-7299: the global Preferences are an immutable ceiling for every scan type.
    // A scan that carries an explicit per-scan technology intent — Smart Scan (profile), Custom Scan
    // (the Technologies Options checkboxes, FD-7372) or an accepted hardware recommendation (tier
    // subset) — is honored but still clamped by the ceiling. Full Scan carries no such intent: it
    // means "everything the Preferences allow", so it takes the Preference verbatim.
    const bool honor_scan_options =
            is_smart_scan || is_custom_scan || Configuration::Instance()->GetEngineBaseHw();
    ScanTechnologyFlags flags;
    flags.use_dlp = honor_scan_options ? (options["useDlp"].bool_value() && dlp_pref) : dlp_pref;
    flags.use_vulnerability = honor_scan_options ? (options["useVulnerability"].bool_value() && vuln_pref) : vuln_pref;
    flags.use_coo = honor_scan_options ? (options["useCOO"].bool_value() && coo_pref) : coo_pref;
    return flags;
}

void ScanSession::ProcessScanOptions() {
    //process scan options based on scan mode: quick, custom or workflow
    auto optionsObj = _options.object_items();

    auto scan_mode = ScanMode::FULL_SCAN;
    if (_options["customScan"].is_number())
        scan_mode = static_cast<ScanMode>(_options["customScan"].int_value());
    else if (_options["customScan"].is_bool())
        scan_mode = static_cast<ScanMode>(_options["customScan"].bool_value());

    // FD-7308: Archive/Vulnerability/DLP/COO are global, immutable Preferences for Full and
    // Custom scans; only Smart Scan carries its own per-profile technology options.
    const auto tech = ResolveScanTechnologyFlags(scan_mode, _options, _settings);
    optionsObj["useDlp"] = tech.use_dlp;
    optionsObj["useVulnerability"] = tech.use_vulnerability;
    optionsObj["useCOO"] = tech.use_coo;
    _useCoo = tech.use_coo;
    _options = optionsObj;
}

void ScanSession::PreprocessScanpath() {
    // bios and boot sector scan is enabled by default in FULLSCAN mode only, others are by user choice
    auto isFullScan = false;
    if (_options["customScan"].is_number())
        isFullScan = (_options["customScan"].int_value() == static_cast<int>(ScanMode::FULL_SCAN));
    else if (_options["customScan"].is_bool())
        isFullScan = !_options["customScan"].bool_value();
    auto useBootSector = _options["useBootSector"].bool_value();
    auto useFirmware = _options["useFirmware"].bool_value();
    if (isFullScan || useBootSector) {
        _scanBootsector = true;
        auto mpoints = Utils::GetMountPointFromPaths(_scanPath);
        alwaysLogAsInfo("mpoints: " + json11::Json(mpoints).dump(), 0, {});
        _bootSectors = MediaManager::GetBootSectorPath(mpoints);
        alwaysLogAsInfo("Boot sector paths: " + json11::Json(_bootSectors).dump(), 0, {});
    }

    // FD-8807: an unreadable BIOS does not stop the scan, but it is recorded so the report does not
    // present the missing firmware result as "No Detections".
    _firmwareCoverage = DecideFirmwareScanCoverage(isFullScan || useFirmware, !g_BiosRead._is_bios_protected);
    if (_firmwareCoverage == FirmwareScanCoverage::BiosUnreadable) {
        alwaysLogAsWarning("[FD-8807] The scan asked for the firmware, but the BIOS could not be read at boot; scanning without it", 0, {});
    }
    if (_firmwareCoverage == FirmwareScanCoverage::Included) {
        _BIOSFile = g_BiosRead.BIOS_DUMP_FILE;
        _scanFirmware = true;
    }
}

void ScanSession::SetOptionAndScanPath(const json11::Json &scan_path, const json11::Json &option) {
    this->SetOptions(option);
    this->SetScanPath(scan_path.array_items());
    this->PreprocessScanpath();
    this->ProcessScanOptions();
}

json11::Json::object ScanSession::TriggerScan() {
    return ::SetScanSetting(_options, _settings, this->ExtendedScanPath());
}

int ScanSession::TotalAvActiveEngine() const {
    return _av_engine_total;
}

void ScanSession::SetTotalAvEngine() {
    _av_engine_total = Engine::Instance()->GetActiveAvEngNo();
}

void ScanSession::SetEngineStatus(const json11::Json &engine_status) {
    _engine_status = engine_status;
}

json11::Json ScanSession::GetEngineStatus() const {
    // FD-8541: the selected coverage and what the engine guard did to it, saved as one record.
    return _engineGuard ? mdd::engine_guard::AnnotateEngineStatus(_engine_status, _engineGuard->Records()) : _engine_status;
}

json11::Json::array ScanSession::ExtendedScanPath() const {
    json11::Json::array paths;
    paths.insert(paths.end(), _bootSectors.begin(), _bootSectors.end());
    paths.insert(paths.end(), _scanPath.begin(), _scanPath.end());
    if (!_BIOSFile.empty()) {
        paths.push_back(_BIOSFile);
    }
    return paths;
}

void ScanSession::SetScanPath(const json11::Json::array &paths) {
    // Remove empty string in target_path
    for (const auto &path : paths) {
        if (!path.string_value().empty())
            _scanPath.push_back(path);
    }
}

json11::Json ScanSession::Options() const {
    return _options;
}

json11::Json ScanSession::Settings() const {
    return _settings;
}

void ScanSession::SetOptions(const json11::Json &options) {
    _options = options;
}

json11::Json ScanSession::Workflow() const {
    return _workflow;
}

void ScanSession::SetWorkflow(json11::Json workflow) {
    _workflow = workflow;
}

void ScanSession::SetSettings(const json11::Json &settings) {
    _settings = settings;
}
void ScanSession::SetWorkflowId(const std::string &workflow_id) {
    _workflow_id = workflow_id;
}
std::string ScanSession::GetWorkflowId() const {
    return _workflow_id;
}

void ScanSession::SetBaseReport(std::string base_report) {
    _baseReport = base_report;
}

std::string ScanSession::GetBaseReport() const {
    return _baseReport;
}

scan::ScanCounts &ScanSession::ScanCount() {
    return _scanCounts;
}

void ScanSession::Start() {
    _hostname = Utils::ScanHostname(_scanPath);
    _hostOs = Utils::ScanHostOs(_scanPath);
    _reportName = Utils::ReportSuggestedName(_scanPath, Configuration::Instance()->ScanMode(), _hostname);
    _integrityData = std::make_unique<IntegrityDataFilesWriter>(_sessionUuid);
    _uuidMntpnts = MediaManager::I().UuidMntPnts();
    {
        /* FD-2454: read live, not from _settings -- a workflow scan carries the settings it was
         * saved with, which predate this key. Quarantine is a post-scan action, like
         * shutdownAfter, and IsSameSettings ignores it for the same reason. */
        const json11::Json settings = MdSettingsProxy::Instance().Settings();
        _quarantineArmed = settings["quarantine"]["enable"].bool_value();
        {
            std::lock_guard<std::mutex> lock(_quarantineMutex);
            _quarantineResults.clear();
            // Beside the report's own temporary shards, which JsonGenerator removes with the folder.
            _deferred = _quarantineArmed ? std::make_shared<Quarantine::DeferredResults>(
                                                   mdd::DeviceLayout::Data("reports/tmp/quarantine_deferred_" + _sessionUuid + ".jsonl"), Quarantine::kQuarantinePromptRows)
                                         : nullptr;
        }
        std::vector<std::string> mounts;
        for (const auto &mount : MediaManager::I().GetMountedMedia())
            mounts.push_back(mount.string_value());
        _quarantineZipVerifier = std::make_unique<Quarantine::QuarantineZipVerifier>(std::move(mounts));
        alwaysLogAsInfo(simple_format("[FD-2454] quarantine armed: %", _quarantineArmed), 0, {});
    }
    CountFiles();
    _jsonGenerator = new JsonGenerator(Uuid(), ReportName());

    _integrityCheck = !_baseReport.empty(); // _options["integrityCheck"].bool_value();
    // FD-7220: snapshot the lookup DB now. DoneScan merges this scan's own
    // hashes into it, so reading it later would report this scan as its own
    // baseline. Both TriggerScan paths set the workflow ids before Start().
    _hashLookupCount.store(0);
    _diffScanBaseline.clear();
    if (IsDiffScanEnable()) {
        _diffScanBaseline = HashDatabase::ReadBaselineInfo(HashLookupDbId());
    }
    _scanElapsedTime.Start();
}

bool ScanSession::IsDiffScanEnable() const {
    return _settings["scan"]["diff_scan"].bool_value();
}

std::string ScanSession::HashLookupDbId() const {
    return _wf_lookup_id.empty() ? _workflow_id : _wf_lookup_id;
}

void ScanSession::CountHashLookup() {
    _hashLookupCount.fetch_add(1, std::memory_order_relaxed);
}

int ScanSession::HashLookupCount() const {
    return _hashLookupCount.load(std::memory_order_relaxed);
}

void ScanSession::SetHardwareProfile(const json11::Json &record) {
    std::lock_guard<std::mutex> lock(_hardwareProfileMutex);
    _hardwareProfile = record;
}

json11::Json ScanSession::HardwareProfile() const {
    std::lock_guard<std::mutex> lock(_hardwareProfileMutex);
    return _hardwareProfile;
}

json11::Json ScanSession::DiffScanInfo() const {
    if (!IsDiffScanEnable()) {
        return {};
    }

    // Always present, even with an empty baseline: the report still needs to
    // say "this was a diff scan" and that nothing was matched.
    json11::Json::object info = _diffScanBaseline;
    info["enabled"] = true;
    info["hash_lookup_total"] = HashLookupCount();
    return info;
}

void ScanSession::Pause() {
    _isPaused = true;
    _scanElapsedTime.Pause();
}

void ScanSession::UnPause() {
    _isPaused = false;
    _scanElapsedTime.Unpause();
}

bool ScanSession::IsPaused() {
    return _isPaused;
}

bool ScanSession::IsDoneScan() const {
    return _isDoneScan;
}

void ScanSession::Waiting() {
    _process->Waiting();
    /* FD-9033: every result is in, so no file is left to ask the Country of Origin tools about. */
    _cooInspector.ReleaseTools();
    /* FD-8541: every result is in, so the guard is done too. A cancel reaches here while the scan's
     * thread may still be stopping the guard (QueryScan); wait for that as well, so the engine_status
     * saved next has the guard's final record and its engines are switched back on. */
    StopEngineGuard();
}

void ScanSession::StopEngineGuard() {
    mdd::engine_guard::ScanEngineGuard *guard = nullptr;
    {
        std::lock_guard<std::mutex> lock(_engineGuardMutex);
        guard = _engineGuard.get();
    }
    if (guard)
        guard->Stop(); // never replaced once created, so the pointer stays valid; Stop() is thread-safe
}

void ScanSession::TakePendingAnswer() {
    if (_process != nullptr) {
        _process->TakePendingAnswer(JobId());
    }
}

bool ScanSession::IsQuarantineArmed() const {
    return _quarantineArmed;
}

std::shared_ptr<Quarantine::DeferredResults> ScanSession::QuarantineCandidates() const {
    std::lock_guard<std::mutex> lock(_quarantineMutex);
    return _deferred;
}

std::unique_lock<std::mutex> ScanSession::LockQuarantineFile() {
    return std::unique_lock<std::mutex>(_quarantineFileMutex);
}

void ScanSession::RecordQuarantineResult(const std::string &filename, const json11::Json &quarantine, const json11::Json &scan_result) {
    {
        std::lock_guard<std::mutex> lock(_quarantineMutex);
        _quarantineResults[filename] = quarantine;
    }
    if (Quarantine::IsQuarantinedReportEntry(quarantine)) {
        // The same predicates CountingResult counted it with, so exactly that is taken back out.
        const auto found = CountedFindings::Of(scan_result);
        _scanCounts.quarantined_infected += found.infected ? 1 : 0;
        _scanCounts.quarantined_vulnerable += found.vulnerable ? 1 : 0;
        _scanCounts.quarantined_dlp += found.dlp ? 1 : 0;
        _scanCounts.quarantined_coo += found.coo ? 1 : 0;
        _scanCounts.quarantined_skipped += (found.skipped && !found.operator_skipped) ? 1 : 0;
    }
    Database::Instance()->SetFileQuarantine(_sessionUuid, filename, quarantine);
}

void ScanSession::FlushDeferredExports() {
    /* FD-8320: after a CancelScan, the quarantine step may still be on a file. Wait for it:
     * the cancel undoes that file within one chunk, or it was already moved and is recorded
     * now -- either way the report below matches the volume. */
    const auto fileLock = LockQuarantineFile();
    std::shared_ptr<Quarantine::DeferredResults> pending;
    std::map<std::string, json11::Json> outcomes;
    {
        std::lock_guard<std::mutex> lock(_quarantineMutex);
        pending.swap(_deferred); // its file goes with the last reference
        outcomes = _quarantineResults;
    }
    if (!pending)
        return;
    const bool read = pending->ForEach([&](const std::string &filename, const json11::Json &result) {
        json11::Json entry = result;
        bool quarantined = false;
        if (const auto it = outcomes.find(filename); it != outcomes.end()) {
            auto obj = result.object_items();
            obj["quarantine"] = it->second;
            entry = obj;
            quarantined = Quarantine::IsQuarantinedReportEntry(it->second);
        }
        ExportJson json(entry, filename, _jsonGenerator);
        /* FD-8323: listed under every section its result puts it in (infected, vulnerable, dlp,
         * coo, skipped), as before FD-2454 -- the section totals count it there, and CM shows each
         * total above its list, so a quarantined EICAR read "Threats = 1" over an empty Threats
         * tab. The entry carries its "quarantine" object, which says it was moved. */
        json.Process();
        if (quarantined) {
            // And under "quarantined" too, for CM's Quarantine Files tab.
            json.ProcessToSection(DatabaseModel::FileSection::QUARANTINED);
        }
        return true;
    });
    if (!read) {
        // The rows are in the scan db; only the report's per-file entries are missing.
        alwaysLogAsError(simple_format("[FD-2454] could not read back % held-back detections from %", pending->Count(), pending->File()), 0, {});
    }
}

void ScanSession::Cancel() {
    _isCanceled = true;
}

void ScanSession::SetCancelReason(const std::string &reason) {
    _cancelReason = reason;
}

std::string ScanSession::GetCancelReason() const {
    return _cancelReason;
}

FirmwareScanCoverage ScanSession::FirmwareCoverage() const {
    return _firmwareCoverage;
}

void ScanSession::sync_scan_result() {
    alwaysLogAsInfo("[sync_scan_result] start", 0, {});
    Utils::copy_and_rename("scans.json", mdd::DeviceLayout::Efi("scans_tmp.json"), mdd::DeviceLayout::Efi("scans.json"));
    Utils::copy_and_rename("scans.json", mdd::DeviceLayout::Data("scans_tmp.json"), mdd::DeviceLayout::Data("scans.json"));
    alwaysLogAsInfo("[sync_scan_result] done", 0, {});
}

void ScanSession::NotifyUi() {
    MsgServer::Message msg;
    msg.connection = WaitingResponse::Instance().GetConnection();
    msg.type = "NotificationPopup";
    /*  WARNING: 1,
        DANGER: 0,
        INFO: 2, */
    msg.outPayload["type"] = 0;
    msg.outPayload["title"] = "Scan Error";
    msg.outPayload["content"] = "MetaDefender Drive failed to generate all report files. Some reports may be incomplete. Please remove unnecessary report files to free up disk space and try again.";
    msg.Send();
}

void ScanSession::DoneScan() {
    alwaysLogAsInfo("[ScanSession::DoneScan]", 0, {});
    /* FD-7674: drop any lingering in-progress rows once the scan ends. */
    ClearInprogressUiAtScanEnd();
    /* FD-7616: no result can clear the Core notice once the scan is over. */
    CoreNotice().Clear();
#ifndef MDD_DEBUG
    // Collecting MD Core support data tars all of /var/log/ometascan -- minutes on a
    // device with large engine logs. Run it as a background snapshot so scan
    // completion is not delayed; a user-requested support-package generation preempts
    // it instead of queueing behind it.
    MdCoreSppRunner::Instance().RunBackground();
#endif

    _isDoneScan = true;
    Database::Instance()->DumpScansToJson();
    sync_scan_result();

    // Close clean files database
    _integrityData->Close();

    std::optional<IntegritySummary> integrity;
    if (_integrityCheck && !_isCanceled) { /* FD-2802 | no need to run integrity check when cancel scan */
        integrity.emplace();
        auto task_id = Utils::now_string();
        // FD-8924: the comparison runs whenever the baseline report is mounted (the UI's report list,
        // which MountFilesReport consults, can be stale). When it cannot be, the comparison is saved
        // and reported as incomplete -- with the baseline unread -- rather than left out.
        auto rpt_instance_ptr = ReportManager::Instance().RptInstance(_baseReport, task_id);
        if (rpt_instance_ptr) {
            auto baseCleanFiles = ReportManager::Instance().GetFilesMountPointPath(ReportModel::MountPoint(_baseReport));
            auto baseline_stop_time = rpt_instance_ptr->GetStopTime();
            Database::Instance()->UpdateScansBaseLineStopTime(baseline_stop_time);
            _integrityJob = std::make_unique<IntegrityCheck>(this, baseCleanFiles, _sessionUuid);
            _integrityJob->Start();

            auto saveFileName = Database::Instance()->GetReportPath() + _reportName + ".data_integrity.json";
            _integrityJob->GetResultAndSaveToReport(saveFileName, [this, &integrity](const std::string &path, const json11::Json &result) {
                integrity->Count(result);
                _jsonGenerator->AddResourceToSection(DatabaseModel::FileSection::INTEGRITY, Resource(MediaManager::UuidPathToLabelPath(path, _uuidMntpnts, _mountPointLabelMap), result));
            });
            const auto completeness = _integrityJob->Completeness();
            integrity->complete = completeness.Complete();
            ReportIntegrityCompleteness(completeness);
            rpt_instance_ptr->RemoveTask(task_id);
        } else {
            alwaysLogAsError(simple_format("[IntegrityCheck] baseline report % could not be opened; the data integrity comparison did not run", _baseReport), 0, {});
            IntegrityCompleteness baselineUnread;
            baselineUnread.unreadDataFiles = 1;
            Utils::RemoveFile("./compared_report");
            FileComparison none;
            if (!none.Save("./compared_report", { baselineUnread.unreadDataFiles, 0, 0 })) {
                alwaysLogAsError("[IntegrityCheck] could not write compared_report", 0, {});
            }
            ReportIntegrityCompleteness(baselineUnread);
        }
    }

    if (_jsonGenerator) {
        // FD-2454: always, also after a cancel -- these entries are not in the report otherwise.
        FlushDeferredExports();
        // FD-7496: before anything reads the totals or writes a section -- both are derived
        // from state this changes.
        PropagateArchiveChildVerdicts();

        auto scan_result = Database::Instance()->GetScanById(Uuid());
        alwaysLogAsInfo(simple_format("Scan result from database: %", json11::Json(scan_result).dump()), 0, {});
        json11::Json::array paths;
        for (const auto &path : scan_result["paths"].array_items()) {
            paths.push_back(ConvertToLabelPath(path.string_value()));
        }
        scan_result["paths"] = paths;
        _jsonGenerator->AddScanResult(scan_result);
        _jsonGenerator->AddSArchiveSettings(Database::Instance()->ArchiveSettings(Uuid()).object_items());
        _jsonGenerator->AddScanResultSettings(Database::Instance()->GetScanResultsSettings(Uuid()).object_items());
        _jsonGenerator->AddWorkflow(_workflow);
        if (_integrityCheck) {
            _jsonGenerator->AddBaseline(_workflow["baseline_report"].string_value());
        }
        if (integrity) {
            _jsonGenerator->AddIntegritySummary(*integrity);
        }
        if (!_jsonGenerator->GenerateJson()) {
            alwaysLogAsError(simple_format("[DoneScan] failed to generate scan summary json for %", _reportName), 0, {});
            _gen_rpt_failed = true;
            NotifyUi();
        } else if (!_jsonGenerator->ConcateFiles()) {
            alwaysLogAsError(simple_format("[DoneScan] failed to finalize json report for %", _reportName), 0, {});
            _gen_rpt_failed = true;
            NotifyUi();
        }
        delete _jsonGenerator;
        _jsonGenerator = nullptr;
    }

    // FD-7339: before the report db is squashed (it is read here) and before DoneScan closes
    // the hash db writer below.
    CacheArchiveFindingsForDiffScan();

    //squashfs sqlite db as report
    // Commit any deferred inserts before mksquashfs reads database.db3 as a FILE.
    // Reads through Database::Instance() see an open batch, but a file copy does
    // not -- uncommitted rows live in the rollback journal, which is not packaged.
    Database::Instance()->FlushInserts();
    auto filename = ReportModel::GetReportPath(_reportName);
    std::vector<std::string> paths{ Database::Instance()->GetDatabaseFullPath(), _sessionUuid };
    if (Utils::FileExists("compared_report")) {
        paths.push_back("compared_report");
    }
    auto start = high_resolution_clock::now();
    auto ret = Utils::SquashDatabase(paths, filename);
    {
        if (!ret) {
            alwaysLogAsError(simple_format("[ScanSession::DoneScan] failed to squash database for %, error code: %", filename, ret), 0, {});
            std::error_code ec;
            fs::remove(filename, ec);
            if (ec) {
                alwaysLogAsError(simple_format("[ScanSession::DoneScan] failed to remove file % after squash database error, error code: %", filename, ec.value()), 0, ec.message());
            }
            NotifyUi();
        }
    }
    auto stop = high_resolution_clock::now();
    auto duration = duration_cast<milliseconds>(stop - start);
    alwaysLogAsInfo(simple_format("[ScanSession::DoneScan] Utils::SquashDatabase duration: % ms", std::to_string(duration.count())), 0, {});
    DeleteRestoreDatabase::Instance().InsertScanReportName(DeleteRestoreDatabase::Instance().GetBootSessionId(), _reportName);
    auto scan = Database::Instance()->GetScanById(_sessionUuid);
    alwaysLogAsInfo(simple_format("DoneScan report name: %", _reportName), 0, {});
    ReportManager::Instance().AddEntry(_reportName, scan["start_time"].number_value());

    // Remove clean files folder
    Utils::RemoveFileByCommand(_sessionUuid);
    Utils::RemoveFile("compared_report");
    alwaysLogAsInfo("reset hashdb", 0, {});
    CurrentScan()->SetHashDb(nullptr); /* FD-5529, reset hashdb to avoid potential issue caused by old hashdb, new scan will create new hashdb later */

    // Merge per-scan hash cache (hash_cache/workflow.db3, written by _hashDb during the scan)
    // into the workflow-wide lookup db (hash_cache/<workflowId>.db3) used by mdproxy.
    // Must run AFTER SetHashDb(nullptr) so the workflow.db3 writer connection is closed.
    const std::string per_scan_db = "hash_cache/workflow.db3";
    auto workflow_id = CurrentScan()->GetWorkflowId();
    if (!workflow_id.empty()) {
        // Atomic publish: merges into <workflowId>.db3.tmp (journal_mode=DELETE,
        // so the result has no -wal/-shm siblings) and renames over the
        // destination. Readers (mdproxy HashDbLookup, OPEN_READONLY) keep their
        // existing inode on POSIX until they next reopen.
        auto start = high_resolution_clock::now();
        workflow_id = CurrentScan()->GetWorkflowLookupId().empty() ? CurrentScan()->GetWorkflowId() : CurrentScan()->GetWorkflowLookupId();
        HashDatabase::AtomicMergeFromFile(workflow_id, per_scan_db);
        auto stop = high_resolution_clock::now();
        auto duration = duration_cast<milliseconds>(stop - start);
        alwaysLogAsInfo(simple_format("[AtomicMergeFromFile] duration: % ms", std::to_string(duration.count())), 0, {});

        // Remove the per-scan hash cache file (and its WAL/SHM siblings) so the
        // next scan starts fresh. Safe because:
        //  - SetHashDb(nullptr) above closed the writer connection on workflow.db3
        //  - the merge opened/closed a local READONLY connection on it
        //  - mdproxy's HashDbLookup reads <workflowId>.db3, NOT workflow.db3
        std::error_code ec;
        for (const auto *suffix : { "", "-wal", "-shm", "-journal" }) {
            fs::remove(per_scan_db + suffix, ec);
        }
    }
}

bool ScanSession::GenRptFailed() const {
    return _gen_rpt_failed;
}

void ScanSession::MarkReportsGenerated() {
    _reports_generated = true;
}

bool ScanSession::AreReportsGenerated() const {
    return _reports_generated;
}

void ScanSession::QueryScan(MsgServer::Message message, Mdproxy *proxy, const mdd::scan_activation::ScanActivationLease &lease) {
    if (nullptr == _process) {
        _process = new ScanFile(NUM_PARSING_THREADS, proxy, this);
    }
    _message = message;
    /* FD-8541: guard the selected engines while files go to MD Core. Stopped once the walk is over
     * (Start returns after the last result was pulled, or on cancel), which also switches back on any
     * engine it left off. */
    {
        std::lock_guard<std::mutex> lock(_engineGuardMutex);
        /* FD-8541: a restart pauses this scan's job in mdproxy, so files not yet sent wait for the
         * engine instead of reaching MD Core without its verdict. */
        auto pause = [proxy, job = JobId()](bool paused, std::chrono::milliseconds lease) {
            const auto reply = json11::Json(Oesis::PauseInfectionScanById(*proxy, job, paused, lease.count()))["result"];
            return reply["code"].int_value() == 0 && reply["error_msg"].is_null() && reply["paused"].bool_value() == paused;
        };
        /* FD-8541: before the restart's switch-off, the guard lets the engine finish this scan's files
         * in flight. MD Core's own result for each says which engines are done with it. A file whose
         * result cannot be read makes the whole round unread: no proof that it is done. */
        auto in_flight = [this, process = _process]() -> std::optional<std::vector<json11::Json>> {
            std::vector<json11::Json> results;
            for (const auto &data_id : process->InprogressDataIds()) {
                bool transport_failed = false;
                auto result = GetFileResult(data_id, &transport_failed);
                if (transport_failed || !result["scan_results"].is_object())
                    return std::nullopt;
                results.push_back(std::move(result));
            }
            return results;
        };
        _engineGuard = mdd::engine_guard::MakeScanEngineGuard(lease, _options["engine_list"].array_items(), _settings,
                std::move(pause), std::move(in_flight));
        if (_engineGuard)
            _engineGuard->Start();
    }
    _process->Start();
    StopEngineGuard();
}

json11::Json ScanSession::GetFileResult(std::string dataId, bool *transportFailed) {
    stringstream requestBody;
    stringstream resBody;
    Curl::headers_t headers;
    auto URL = simple_format(R"(http://localhost:8008/file/%)", dataId);
    const string METHOD = "GET";
    headers["apikey"] = RetrieveAPIKey(); // Require session id (apiKey)
    headers["content-type"] = "application/json; charset=utf-8";
    headers["accept"] = "application/json";
    headers["accept-charset"] = "utf-8, iso-8859-1";

    Curl::httpRequest httpReq = { METHOD, URL, requestBody, headers, resBody };
    httpReq.totalTimeoutSec = 5;
    httpReq.connectTimeoutSec = 2;

    Curl::CurlLib::getInstance()->Request(httpReq);
    if (transportFailed != nullptr) {
        *transportFailed = httpReq.errorCode != 0;
    }

    std::string parseErr;
    auto result = json11::Json::parse(resBody.str(), parseErr);
    if (!parseErr.empty() || !result.is_object()) {
        alwaysLogAsInfo(simple_format("[GetFileResult] return dataId=%, result=null (parse_err=%, curl_error=%)", dataId, parseErr, httpReq.errorCode), 0, {});
        return json11::Json();
    }
    return result;
}

/* FD-7632: lowercase, for keying the in-progress hash index. hash_list stores lowercase and
 * Core returns whatever case it likes, so both sides of the lookup are normalised here rather than
 * relying on them happening to agree. */
static std::string LowerHash(const std::string &value) {
    std::string result = value;
    std::transform(result.begin(), result.end(), result.begin(),
            [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return result;
}

static json11::Json::object BuildInprogressFileRow(const std::string &path, const json11::Json &result, int64_t now,
        int64_t firstSeen, int progressPercentage) {
    json11::Json::object scan_result;
    scan_result["file_name"] = fs::path(path).filename().string();
    scan_result["file_size"] = result["file_info"]["file_size"].number_value();
    scan_result["progress_percentage"] = progressPercentage >= 100 ? 99 : progressPercentage;
    scan_result["file_path"] = path;
    const auto sha256 = result["file_info"]["sha256"].string_value();
    if (Utils::is_usable_sha256(sha256)) {
        scan_result["sha256"] = sha256;
    }
    scan_result["elapsed_seconds"] = static_cast<double>(now - firstSeen);
    return scan_result;
}

void ScanSession::ParsingInprogressTask(const json11::Json::object &inprogress_tasks) {
    std::lock_guard<std::mutex> parsingLock(_parsingInprogressMutex);
    json11::Json::array inprogress_files;
    auto message = _message;
    message.type = "InprogressFiles";
    message.outPayload = json11::Json::object{};
    const auto now = static_cast<int64_t>(std::time(nullptr));

    /* Drop the files that have finished since the last tick, so a scan that walks millions of
     * files does not accumulate a row per file for the whole run. Done before the insert below so
     * a path that is still here keeps the timestamp it already had. */
    for (auto it = _inprogressRows.begin(); it != _inprogressRows.end();) {
        it = inprogress_tasks.count(it->first) > 0 ? std::next(it) : _inprogressRows.erase(it);
    }
    /* Same pruning for the hash index, and for the same reason -- a scan that walks millions of
     * files must not accumulate an entry per file for the whole run. A hash whose path has finished
     * is of no further use: the skip request that names it would have nothing to stop. */
    {
        std::lock_guard<std::mutex> lock(_inprogressPathByHashMutex);
        for (auto it = _inprogressPathByHash.begin(); it != _inprogressPathByHash.end();) {
            it = inprogress_tasks.count(it->second) > 0 ? std::next(it) : _inprogressPathByHash.erase(it);
        }
    }

    for (const auto &ele : inprogress_tasks) {
        /* FD-6260: ask Core about this file only while it is answering. Two requests in a row that fail (Core hung: each runs out
         * its 5 s) shut the gate for the cool-down, so the rest of the files are not asked one after another for 5 s each, which
         * kept the whole list, and the elapsed time in it, from reaching the UI for N x 5 s. One slow request alone does not. */
        json11::Json result;
        if (_inprogressQueryGate.MayQuery(InprogressQueryGate::Clock::now())) {
            bool transportFailed = false;
            result = GetFileResult(ele.second.string_value(), &transportFailed);
            /* Only a request that did not get through counts towards shutting the gate. Core answering with something that is not a
             * result (a file that finished between the snapshot and this request) says nothing about Core being hung: it
             * resets the count, and must not stop the progress of every other file for the cool-down. */
            if (transportFailed) {
                _inprogressQueryGate.Failed(InprogressQueryGate::Clock::now());
            } else {
                _inprogressQueryGate.Succeeded();
            }
            if (result.is_object()) {
                /* FD-7616: this is Core's own progress answer for a file it is still scanning, so it proves
                 * Core is back long before that file finishes -- a large file can take minutes. It can only
                 * clear the notice: a failed query comes back empty, which says nothing. */
                CoreNotice().Observe(result);
            }
        }
        auto &row = _inprogressRows.emplace(ele.first, InprogressRow{ now, 0 }).first->second;
        /* A file's size and hash do not change while it is scanned, so what Core said once is kept and shown when Core is not
         * asked, or does not answer. The progress is not kept this way: it simply holds its peak (FD-8024). */
        if (result["file_info"].is_object()) {
            /* What was known stays known: a later answer that has no size yet, or a hash that is still empty because Core has not
             * computed it, must not wipe it. */
            if (result["file_info"]["file_size"].is_number()) {
                row.fileSize = result["file_info"]["file_size"].number_value();
            }
            if (!result["file_info"]["sha256"].string_value().empty()) {
                row.sha256 = result["file_info"]["sha256"].string_value();
            }
        }
        const json11::Json known = result["file_info"].is_object()
                ? result
                : json11::Json(json11::Json::object{ { "file_info", json11::Json::object{ { "file_size", row.fileSize }, { "sha256", row.sha256 } } } });
        const auto progress_percentage = Utils::held_progress_percentage(row.peakProgress,
                result["scan_results"]["progress_percentage"].int_value());
        auto scan_result = BuildInprogressFileRow(ele.first, known, now, row.firstSeen, progress_percentage);

        /* FD-7632: path-by-hash index for skip-by-hash requests. */
        const auto sha256 = known["file_info"]["sha256"].string_value();
        if (Utils::is_usable_sha256(sha256)) {
            _inprogressPathByHash[LowerHash(sha256)] = ele.first;
        }

        inprogress_files.push_back(scan_result);
    }

    std::sort(inprogress_files.begin(), inprogress_files.end(), [](const json11::Json &a, const json11::Json &b) {
        return a["elapsed_seconds"].number_value() > b["elapsed_seconds"].number_value();
    });

    message.outPayload["inprogress_files"] = inprogress_files;
    message.Send();
    if (!IsPaused())
        SendUiMsg(std::string(), json11::Json(), true);
}

json11::Json ScanSession::SkipFileByHash(const std::string &hash, const std::string &reason) {
    /* FD-7632: the UI names a mid-scan file by its hash, so the path has to be looked up. The index
     * is built by ParsingInprogressTask, which sees both halves on every tick.
     *
     * An unknown hash is not an error: the file finished between the list the operator was looking
     * at and their click, and it keeps its real verdict. Reported as skipped:false, exactly like the
     * path-based path does for a path that is no longer in flight. */
    std::string path;
    {
        std::lock_guard<std::mutex> lock(_inprogressPathByHashMutex);
        const auto found = _inprogressPathByHash.find(LowerHash(hash));
        if (found != _inprogressPathByHash.end()) {
            path = found->second;
        }
    }

    if (path.empty()) {
        alwaysLogAsInfo("[ScanSession::SkipFileByHash] no in-progress file with this hash", 0, hash);
        return json11::Json::object{ { "skipped", false } };
    }

    return SkipFile(path, reason);
}

json11::Json ScanSession::SkipFile(const std::string &file_path, const std::string &reason) {
    if (_process == nullptr || IsDoneScan() || IsCanceled()) {
        /* No scan is running, so there is nothing in flight to skip. _process outlives the scan
         * that created it and keeps its last in-progress snapshot, so without this check a click
         * arriving just after the scan ended would be answered against stale data. */
        alwaysLogAsInfo("[ScanSession::SkipFile] no scan in progress", 0, file_path);
        return json11::Json::object{ { "skipped", false } };
    }

    return _process->SkipFile(file_path, reason);
}

void ScanSession::ClearInprogressUiAtScanEnd() {
    if (_process != nullptr) {
        _process->ResetInprogressPublishTracking();
    }
    auto message = _message;
    message.type = "InprogressFiles";
    message.outPayload = json11::Json::object{ { "inprogress_files", json11::Json::array{} } };
    message.Send();
    // FD-8951: a finished or cancelled scan asks nothing any more: the UI closes its archive password dialog
    PublishArchivePasswordRequests(json11::Json::array{});
}

void ScanSession::PublishArchivePasswordRequests(const json11::Json::array &requests) {
    auto message = _message;
    message.type = "ArchivePasswordRequests";
    message.outPayload = json11::Json::object{ { "requests", requests } };
    message.Send();
}

json11::Json ScanSession::AnswerArchivePassword(const std::string &request_id, const std::string &action, const std::string &archivepwd,
        bool remember) {
    if (_process == nullptr || IsDoneScan() || IsCanceled()) {
        // As SkipFile: _process outlives its scan, so a late answer is not sent against the last scan's job.
        alwaysLogAsInfo("[ScanSession::AnswerArchivePassword] no scan in progress", 0, request_id);
        return json11::Json::object{ { "answered", false } };
    }
    return _process->AnswerArchivePassword(request_id, action, archivepwd, remember);
}

bool ScanSession::IsBootSectorPath(const std::string &filename) const {
    return _scanBootsector && BlockPath::IsBlockPath(filename);
}

bool ScanSession::IsFirmwarePath(const std::string &filename) const {
    // An empty _BIOSFile means no firmware dump was taken, so nothing can match it.
    return _scanFirmware && !_BIOSFile.empty() && (filename == _BIOSFile);
}

// Fields MD Core returns that nothing in mdd-drive-backend, mdd-drive-ui or
// xplat ever reads back out of a stored scan result. Dropping them before the row
// is written shrinks database.db3 -- and with it the report squashfs DoneScan
// packages from that file -- by ~31%. Measured on a real 248k-file support-package
// database: 1565 -> 1080 bytes per clean_files row, 381 MB -> 263 MB of JSON.
//
// Verified unreferenced by name across all three repos:
//   filetype_info         152 B/row; in real data an all-"Not available"
//                         placeholder object, and neither is_file_type_mismatch
//                         nor any other member is read anywhere
//   coo_info, insightsti_info, opswatfilescan_info,
//   reputation_info, sbom_info, post_action
//                         always literally {} in real data -- the KEY NAMES are
//                         the actual cost, ~22 B each
//   file_info.file_type_id
//
// extraction_info is a different case: IncompleteExtraction (FD-8915) turns a clean
// verdict with an extraction error into "Extraction Failed", and DetectedEngine::Process
// (ScannedResult.cpp) folds extraction_info.err_description into scan_all_result_a. Both run BEFORE
// this trim, so the description survives inside scan_all_result_a and the raw
// field is dead weight from here on. Removing it also stops a hash-cache replay
// from appending the same description a second time on a later diff scan.
//
// Deliberately NOT dropped despite looking redundant -- mdd-drive-ui reads all of
// these: file_type, file_type_description, type_category, receive_data_timestamp,
// current_av_result_a, progress_percentage.
static void StripUnusedResultFields(json11::Json::object &result) {
    static const char *kUnusedTopLevel[] = {
        "filetype_info",
        "extraction_info",
        "coo_info",
        "insightsti_info",
        "opswatfilescan_info",
        "reputation_info",
        "sbom_info",
        "post_action"
    };
    for (const auto *key : kUnusedTopLevel) {
        result.erase(key);
    }

    auto fileInfo = result.find("file_info");
    if (fileInfo != result.end() && fileInfo->second.is_object()) {
        auto members = fileInfo->second.object_items();
        if (members.erase("file_type_id") > 0) {
            fileInfo->second = json11::Json(members);
        }
    }
}

// FD-7496: MD Core propagates an infected or a DLP verdict from an extracted file up to the
// archive that held it, which is why those two sections list the archive and can nest the
// files underneath it. It does not do that for vulnerabilities. A scan of data_100_Files.7z
// stored 7 children reading "Potentially Vulnerable File" while the archive itself carried no
// vulnerability verdict, so there was no Found Vulnerabilities section to list them in and
// Total Potentially Vulnerable Files read 0 -- the findings were collected and then dropped.
//
// Marking the archive here makes vulnerabilities behave exactly like the other two: the
// read-time totals count the archive as the one vulnerable file (it is the file that was
// submitted -- see ReportFileTotals), FileSelector lists it in that section, and the block of
// findings nests under that entry. Runs at the end of the scan because that is the first
// point at which every extracted file has arrived; MD Core reports them out of band and an
// archive is processed before the files inside it.
void ScanSession::PropagateArchiveChildVerdicts() {
    // Only vulnerabilities for now. Infected and DLP already arrive propagated, and country of
    // origin is a property of the file that was submitted rather than of what is inside it.
    static constexpr auto kSection = static_cast<int>(Database::FileSection::VULNERABLE);

    const auto archives = Database::Instance()->ArchivesMissingChildVerdict(_sessionUuid, kSection).object_items();
    for (const auto &archive : archives) {
        Database::Instance()->MarkFileWithChildVerdict(_sessionUuid, archive.first, kSection);

        // The report section is written from the json, not from the table, so the archive has
        // to be added there as well or the total would count an entry the report never prints.
        if (_jsonGenerator != nullptr) {
            ExportJson json(archive.second, archive.first, _jsonGenerator);
            json.ProcessToSection(Database::FileSection::VULNERABLE);
        }
    }

    if (!archives.empty()) {
        alwaysLogAsInfo(simple_format("[FD-7496] % archive(s) marked vulnerable from the files inside them",
                                std::to_string(archives.size())),
                0, {});
    }
}

// FD-7339: hand this scan's archive findings to the hash db, keyed by each archive's own
// digest. Runs once, at the end of the scan, over findings only -- the per-file insert path
// FD-7411 tuned is not touched. Must run while the hash db writer is still open, i.e. before
// DoneScan's SetHashDb(nullptr), and while the report db is still readable, i.e. before it is
// squashed.
void ScanSession::CacheArchiveFindingsForDiffScan() {
    if (!IsDiffScanEnable()) {
        return;
    }

    auto hashDb = GetHashDb();
    if (!hashDb) {
        return;
    }

    const auto grouped = Database::Instance()->ArchiveFindingsForCache(_sessionUuid).object_items();
    for (const auto &archive : grouped) {
        hashDb->InsertArchiveFindings(archive.first, archive.second);
    }

    if (!grouped.empty()) {
        alwaysLogAsInfo(simple_format("[FD-7339] cached findings for % archive(s) into the hash db",
                                std::to_string(grouped.size())),
                0, {});
    }
}

// FD-7339: a diff scan answered this archive from the hash db, so MD Core never saw it and no
// post action fired. mdproxy attached what the caching scan found inside it; write those rows
// into this report so it reads the same as a freshly scanned one. Paths were stored relative
// to the archive, so re-rooting them here is what makes the cache survive the same content
// turning up at a different mount point.
void ScanSession::ReplayCachedArchiveFindings(const std::string &filename, const json11::Json &fileRet) {
    const auto cached = fileRet[ARCHIVE_CHILDREN_KEY].array_items();
    if (cached.empty()) {
        return;
    }

    const auto rootLabel = ConvertToLabelPath(filename);
    json11::Json::object rows;
    for (const auto &child : cached) {
        auto childObj = child.object_items();
        const auto relative = childObj["label_filepath"].string_value();
        if (relative.empty()) {
            continue;
        }

        const auto fullPath = rootLabel + "/" + relative;
        childObj["label_filepath"] = fullPath;
        childObj[ARCHIVE_ROOT_PATH_KEY] = rootLabel;
        childObj[ARCHIVE_ROOT_SHA256_KEY] = fileRet["file_info"]["sha256"].string_value();
        // So the next scan can cache it again from this report, even if this archive is
        // answered from the hash db a second time.
        childObj[CHILD_INSIDE_ARCHIVE_KEY] = true;
        rows[fullPath] = json11::Json(childObj);
    }

    Database::Instance()->InsertArchiveChildren(_sessionUuid, json11::Json(rows));
}

// FD-7339: whether a file found inside an archive earns a row in the report. Keyed on the
// workflow rule's own Blocked decision rather than a list of verdict codes, so a verdict MD
// Core adds later is covered without a change here (MD Core's advice in LMS-49567); the
// finding flags are checked too, because they are what the report sections are built from.
static bool IsArchiveChildWorthReporting(const json11::Json &child) {
    if (child["process_info"]["result"].string_value() == "Blocked") {
        return true;
    }

    auto result_i = child["scan_results"]["scan_all_result_i"].int_value();
    return Utils::is_infected(result_i) ||
            Utils::is_vulnerable(child["vulnerability_info"]["verdict"].int_value()) ||
            child["dlp_info"]["verdict"].int_value() == 1 ||
            !child["coo"].is_null();
}

void ScanSession::ParsingResult(const std::string &filename, const json11::Json &fileResults) {
    auto fileResultsObj = fileResults.object_items();
    fileResultsObj["label_filepath"] = ConvertToLabelPath(filename);

    // FD-7339: a file extracted from an archive, reported out of band by an MD Core post
    // action. The archive containing it is the file that was submitted, so it -- not this --
    // is what gets counted: ProcessScannedResult is skipped deliberately, since CountingResult
    // lives there and would count this file as processed. It is still persisted and reported,
    // just to its own table and its own report section, nested under the archive it came out
    // of. DetectedEngine is pure enrichment (clean flag + "N out of M"), it neither counts nor
    // persists. See ReportFileTotals in database/IDatabase.h for why the totals stay apart.
    if (fileResults[CHILD_INSIDE_ARCHIVE_KEY].bool_value()) {
        // The archive is stored under the same label path the report prints for it, so the
        // report's nested block is a direct lookup rather than a path-prefix guess.
        auto childObj = fileResultsObj;
        childObj[ARCHIVE_ROOT_PATH_KEY] = ConvertToLabelPath(fileResults[ARCHIVE_ROOT_PATH_KEY].string_value());

        // FD-8915: a nested archive Core could not fully extract is a finding, like its root would be.
        IncompleteExtraction incomplete{ json11::Json(childObj) };
        incomplete.Process();

        DetectedEngine detected_engine{ incomplete.GetResult() };
        detected_engine.Process();
        auto childResult = detected_engine.GetResult();

        // Only the findings are kept. MD Core reports EVERY file it extracts, and the scan
        // this ticket came from turned one .rar into 8.36 million of them -- storing all of
        // those would bloat the .rpt without telling the user anything, since a clean file
        // inside an archive explains nothing about the archive's verdict. This is also what
        // MD Core recommended for the non-persistent mode this relies on (LMS-49567): keep
        // the blocked ones, release the rest, so the cost tracks findings rather than files.
        if (IsArchiveChildWorthReporting(childResult)) {
            Database::Instance()->InsertArchiveChildren(_sessionUuid, json11::Json::object{ { filename, childResult } });
            if (_jsonGenerator != nullptr) {
                ExportJson json(childResult, filename, _jsonGenerator);
                json.ProcessArchiveChild();
            }
        }

        SendUiMsg(filename, childResult);
        return;
    }

    auto fileRet = ProcessScannedResult(filename, fileResultsObj);
    {
        DetectedEngine detected_engine(fileRet);
        detected_engine.Process();
        fileRet = detected_engine.GetResult();
    }

    if (IsBootSectorPath(filename)) {
        Database::Instance()->InsertBootsectorResult(filename, fileRet);
        // Boot-sector results belong only to their dedicated table/report section. They are not
        // file-list entries, even when infected (FD-8826).
        // auto fixed_file_path = ProcessBlockPath(filename);
        // _integrityData->AddFile(fixed_file_path, fileResults["file_info"]["md5"].string_value());
        return;
    }
    if (IsFirmwarePath(filename)) {
        Database::Instance()->InsertFirmwareResult(filename, fileRet);
        // Temporary remove bios integrity
        // _integrityData->AddFile(filename, fileResults["file_info"]["md5"].string_value());
        return;
    }
    // FD-7895: counted after the boot sector / firmware returns, as countScanPath never sized those.
    // Core's size is untrusted: skip a value the uint64_t cast could not represent.
    const auto fileSize = fileRet["file_info"]["file_size"].number_value();
    if (fileSize > 0 && fileSize < static_cast<double>(std::numeric_limits<std::int64_t>::max())) {
        _processedBytes += static_cast<uint64_t>(fileSize);
    }
    // Drop the fields nothing reads back, before this result reaches the scan db,
    // the hash cache or the UI. Placed after the DetectedEngine block above --
    // it and IncompleteExtraction are the only consumers of extraction_info -- and after the bootsector /
    // firmware early returns, which write to their own single-row tables and are
    // left untouched. file_info.md5 below and everything reduced_file_info needs
    // (process_info.result, file_info.display_name, scan_results) all survive.
    {
        auto trimmed = fileRet.object_items();
        StripUnusedResultFields(trimmed);
        fileRet = json11::Json(trimmed);
    }

    _integrityData->AddFile(Utils::ReplaceMountPointWithUUID(filename, _uuidMntpnts.cbegin(), _uuidMntpnts.cend()), fileRet["file_info"]["md5"].string_value());

    // FD-7339: a hash-db hit carries the findings the caching scan saw inside this archive.
    // Replay them into this report, then drop the key: it has served its purpose and would
    // otherwise be stored on the archive's own row and pushed to the UI.
    if (!fileRet[ARCHIVE_CHILDREN_KEY].array_items().empty()) {
        ReplayCachedArchiveFindings(filename, fileRet);
        auto withoutCache = fileRet.object_items();
        withoutCache.erase(ARCHIVE_CHILDREN_KEY);
        fileRet = json11::Json(withoutCache);
    }

    fileRet = InsertDb(filename, fileRet);
    // FD-2454: a quarantine ZIP's Allowed is MDD's verdict, not MD Core's; never cache it.
    if (IsDiffScanEnable() && !fileRet["in_place_quarantine"].bool_value()) {
        if (fileRet["hash_lookup"].is_null()) {
            // FD-8951: nor a file the operator skipped (mdd::diff_scan::IsKeptForNextScan)
            if (auto hashDb = mdd::diff_scan::IsKeptForNextScan(fileRet) ? GetHashDb() : nullptr) {
                hashDb->InsertHash(fileRet["file_info"]["sha256"].string_value(), fileRet.object_items());
            }
        } else {
            // FD-7220: this result came from the hash DB rather than a fresh scan
            // (xplat FileScanWorker::Start sets `hash_lookup` on a lookup hit).
            CountHashLookup();
        }
    }

    SendUiMsg(filename, fileRet);
}

uint64_t ScanSession::CountFiles() {
    // FD-7525: boot sectors and the BIOS dump feed _scanCounts.files, so they belong in the
    // progress denominator too -- otherwise CalculateTimeProgressStats divides a numerator that
    // counts them by a total that does not, and progress runs ahead.
    auto extra_files = _bootSectors.size() + (_BIOSFile.empty() ? 0 : 1);
    std::thread([this, extra_files]() {
        auto totals = countScanPath(this->ScanPath());
        // Bytes first: a file total without its byte total would briefly fall back to the file-only ETA.
        this->_numBytes += totals.bytes;
        this->_numFiles += totals.files + extra_files;
        logMessage(simple_format("total file count is %, total bytes %", this->_numFiles.load(), this->_numBytes.load()));
    }).detach();
    return _numFiles.load();
}

json11::Json::object ScanSession::CalculateTimeProgressStats(std::string latestFile) {
    // ETA
    auto fileCount = _numFiles.load();
    const auto scanProg = _uiProgress.Read();
    const auto totalTime = _uiProgress.Elapsed(IsPaused(), [this] { return _scanElapsedTime.EslapsedTime(); });
    int processedFiles = 0;
    processedFiles = _scanCounts.files; //_scanCounts.allowed + _scanCounts.blocked + _scanCounts.skipped;
    const auto processedBytes = static_cast<double>(_processedBytes.load());
    double remainTime = -1;
    {
        std::lock_guard lock(_etaMutex);
        // FD-7895: one fit sample a second; this runs per file result, and busy seconds must not count more.
        if (0 < fileCount && totalTime != _lastEtaSampleSecond) {
            _etaSamples.Add(processedFiles, processedBytes, static_cast<double>(totalTime));
            _lastEtaSampleSecond = totalTime;
        }
        remainTime = scan::EstimateTimeOfArrival(static_cast<double>(fileCount), processedFiles, static_cast<double>(_numBytes.load()),
                processedBytes, static_cast<double>(totalTime), _etaSamples);
    }

    auto this_progress = 0.0;
    if (0.0 < fileCount) {
        this_progress = min(((processedFiles / (double)fileCount) * 100), 98.0); // Prevent progress from reaching 100%
    }
    this_progress = max(this_progress, min(scanProg.progress, 98.0));

    auto this_latest_file = (latestFile == "" ? scanProg.latestFile : latestFile);

    return json11::Json::object{
        { "progress", this_progress },
        { "latest_file", this_latest_file },
        { "total_files", (double)fileCount },
        { "time_elapsed", static_cast<double>(totalTime) },
        { "time_remaining", remainTime }
    };
}

void ScanSession::SendUiMsg(std::string filename, json11::Json fileRet, bool send_progress_only) {
    auto message = _message;
    constexpr int TX_UI_FREQ_CLEAN_FILE = 20;
    constexpr int TX_UI_FREQ_SKIPPED_FILE = 15;
    constexpr int TX_UI_FREQ_EVENT_LOG = 10;
    constexpr double NO_REDUCE_THRESHOLD = 100;
    if (send_progress_only) {
        auto time_progress_stats = CalculateTimeProgressStats(filename);
        message.type = "QueryScanElapsedTime";
        message.outPayload = json11::Json::object{ { "time_elapsed", time_progress_stats["time_elapsed"].number_value() },
            { "time_remaining", time_progress_stats["time_remaining"].number_value() } };
        message.Send();
        return;
    }

    json11::Json::object fileData;
    fileData[filename] = fileRet;

    auto single_json_reduced = scan::reduced_file_info(_scanCounts, _blockedFiles, json11::Json(fileData), false, false);
    auto time_progress_stats = CalculateTimeProgressStats(filename);
    single_json_reduced["progress"] = time_progress_stats["progress"].number_value();
    single_json_reduced["latest_file"] = time_progress_stats["latest_file"].string_value();
    single_json_reduced["total_files"] = time_progress_stats["total_files"].number_value();
    single_json_reduced["time_elapsed"] = time_progress_stats["time_elapsed"].number_value();
    single_json_reduced["time_remaining"] = time_progress_stats["time_remaining"].number_value();
    single_json_reduced["file_name"] = fs::path(filename).filename().string();
    /* FD-7674: details rows are finished; show 100 in QueryScan even when Core left a partial
     * progress_percentage on archive internals (e.g. 95). */
    single_json_reduced["progress_percentage"] = std::max(100, Utils::reported_progress_percentage(fileRet));
    single_json_reduced["file_size"] = fileRet["file_info"]["file_size"].number_value();
    single_json_reduced["coo"] = fileRet["coo"]["coo"].string_value();
    single_json_reduced["detected_engine"] = fileRet["detected_engine"].string_value();
    single_json_reduced["clean"] = fileRet["clean"].bool_value();
    single_json_reduced["md5"] = fileRet["file_info"]["md5"].string_value();
    single_json_reduced["sha1"] = fileRet["file_info"]["sha1"].string_value();
    single_json_reduced["sha256"] = fileRet["file_info"]["sha256"].string_value();

    // FD-7339: tell the UI this row is a file inside an archive, so it can present it as
    // such and leave it out of its own tallies - the backend counters never saw it.
    if (fileRet[CHILD_INSIDE_ARCHIVE_KEY].bool_value()) {
        single_json_reduced[CHILD_INSIDE_ARCHIVE_KEY] = true;
    }

    single_json_reduced["dlp"] = (fileRet["dlp_info"]["verdict"].int_value() == 1);
    bool is_vulnerable = Utils::is_vulnerable(fileRet["vulnerability_info"]["verdict"].int_value());
    single_json_reduced["vulnerable"] = is_vulnerable;
    auto result_i = fileRet["scan_results"]["scan_all_result_i"].int_value();
    auto result_a = fileRet["scan_results"]["scan_all_result_a"].string_value();
    single_json_reduced["infected"] = Utils::is_infected(result_i);
    auto isSkipped = Utils::is_skipped(result_i) && !is_vulnerable;
    if (result_a != "No Threat Detected" && isSkipped) {
        single_json_reduced["scan_all_result_a"] = result_a;
    }
    single_json_reduced["skipped"] = isSkipped;

    if (single_json_reduced["infected"].bool_value() && fileRet["scan_results"]["current_av_result_a"].string_value() == "No Threat Detected") {
        single_json_reduced["detected_engine"] = "Infected Files In Archive";
    }

    bool unsafe = (single_json_reduced["infected"].bool_value() ||
            (!single_json_reduced["coo"].string_value().empty()) ||
            (single_json_reduced["vulnerable"].bool_value()) ||
            (single_json_reduced["dlp"].bool_value()) ||
            (single_json_reduced["skipped"].bool_value() && _settings["scan_results_settings"]["skipped_files"].bool_value()));
    {
        std::lock_guard lock(_scan_result_mutex);
        if (_session_unsafe) {
            single_json_reduced["verdict"] = "Unsafe Device";
        } else if (unsafe) {
            _session_unsafe = true;
            single_json_reduced["verdict"] = "Unsafe Device";
        } else {
            single_json_reduced["verdict"] = "No Threats Found";
        }
    }

    message.outPayload = single_json_reduced;
    if (single_json_reduced["files_processed"].number_value() < NO_REDUCE_THRESHOLD) {
        message.Send();
    } else {
        if (fileRet["clean"].bool_value()) {
            if (_uiProgress.TakeTurn(scan::UiProgress::Stream::CleanFile, TX_UI_FREQ_CLEAN_FILE)) {
                message.Send();
            }
        } else if (fileRet["scan_results"]["scan_all_result_a"].string_value() == "Critical service not available to process scan.") { /* isSkipped && fileRet["scan_results"]["scan_all_result_a"].string_value() == "Critical service not available to process scan." */
            if (_uiProgress.TakeTurn(scan::UiProgress::Stream::SkippedFile, TX_UI_FREQ_SKIPPED_FILE)) {
                message.Send();
            }
        } else {
            message.Send();
        }
    }

    _uiProgress.Record(filename, time_progress_stats["progress"].number_value());

    if (_uiProgress.TakeTurn(scan::UiProgress::Stream::EventLog, TX_UI_FREQ_EVENT_LOG)) {
        GetLastEventLogs(message);
    }
};

void ScanSession::GetLastEventLogs(MsgServer::Message message) {
    json11::Json::array fileInfo;
    {
        auto &bfs = _blockedFiles.lock();
        for (auto &bf : bfs) {
            fileInfo.push_back(bf);
        }
        _blockedFiles.unlock();
    }

    message.type = "GetLastEventLogs";
    message.outPayload["file_info"] = fileInfo;
    message.Send();
}

json11::Json ScanSession::ProcessScannedResult(std::string filename, json11::Json result) {
    // Before TransformResult and ReduceResult: the first turns the error into a stub, and the
    // second erases the data id that proves Core answered.
    CoreNotice().Observe(result);

    if (!result["infect_error"].is_null() || !result["err"].is_null()) {
        TransformResult transform(result, filename);
        transform.Process();
        result = transform.GetResult();
    }

    {
        IncompleteExtraction incomplete(result);
        incomplete.Process();
        result = incomplete.GetResult();
    }

    /* FD-7602: MD Core labels an allowlisted file "Whitelisted" and does not return the comment the
       hash was stored with (verified against Core 5.15.2), so nothing downstream can connect the
       result to what the operator typed. Substitute the stored reason here -- one place, ahead of the
       database row, the reports and the UI, so all of them show the same text. Gated on the
       Whitelisted code, so an ordinary scan performs no lookups at all. */
    if (MddCoreScanResult::Whitelisted == result["scan_results"]["scan_all_result_i"].int_value()) {
        const auto sha256 = result["file_info"]["sha256"].string_value();
        if (Utils::is_usable_sha256(sha256)) {
            const auto reason = HashListDatabase::Instance().ReasonFor("sha256", sha256);
            /* FD-7659.5: only relabel a file that is ACTUALLY on the list.
             *
             * `first` is "the query ran", not "found" -- it is true for a miss too -- so testing it
             * alone relabelled every Whitelisted file, whether or not this list had anything to do
             * with it. Two things broke:
             *
             *  - a file matched on its SHA1 has no sha256 row, so the lookup missed and mdproxy's
             *    correct "Skipped by hash - <reason>" was overwritten with a bare
             *    "Skipped by hash" -- the operator's own words, thrown away on the one path that
             *    had them and nothing else;
             *  - a file MD Core whitelists for its own reasons was relabelled a hash skip, which
             *    said something untrue about why it had been skipped.
             *
             * A row that IS present with a blank reason still labels, as before: being on the list
             * is the fact worth reporting, and skip_by_hash_label handles the empty case. */
            if (reason.first && reason.second.has_value()) {
                auto scan_results = result["scan_results"].object_items();
                scan_results["scan_all_result_a"] = Utils::skip_by_hash_label(*reason.second);
                auto with_label = result.object_items();
                with_label["scan_results"] = scan_results;
                result = with_label;
            }
        }
    }

    if (result["infect_error"].is_null()) {
        ReduceResult reduceResult(result);
        reduceResult.Process();
        result = reduceResult.GetResult();
    }

    if (_useCoo && result["hash_lookup"].is_null()) {
        auto forbiddenList = _settings["coo"]["forbidden_list"].array_items();
        EvaluateCoo coo(result, filename, _scanCounts, Uuid(), forbiddenList, _cooInspector);
        coo.Process();
        result = coo.GetResult();
    }

    // Remove scan_results if no AV engines are active but other engines detected threats
    //
    // FD-5508/FD-6065: this is what keeps an AV-less scan (COO-only, DLP-only, vulnerability-only)
    // from filing every file under "Skipped" -- see the note on Utils::is_skipped_or_error. It also
    // discards every other field Core reported, progress_percentage among them, so anything reading
    // scan_results downstream has to cope with its absence: Utils::reported_progress_percentage for
    // the live per-file percentage, InsertDb's has_scan_results, and the `last_scanned` fallbacks in
    // database.cpp / ReportInstance.cpp.
    /* FD-7166: telemetry reports Core's overall result, so it is taken before MDD's own reshaping
     * below removes it for an AV-less scan. */
    const auto core_scan_results = result["scan_results"];
    result = mdd::scan_activation::RemoveNeutralAvlessState(result);

    // FD-7525: boot sector and firmware results count as processed artifacts. They remain in
    // the allowed/blocked/skipped counters, and a skipped boot sector is deliberately listed in
    // the Skipped section. They are not files, though: their infection/vulnerability findings
    // belong to their dedicated tables and must not inflate file totals or file verdict reasons
    // (FD-8826). See ReportFileTotals in database/IDatabase.h.
    const auto count_file_findings = !IsBootSectorPath(filename) && !IsFirmwarePath(filename);

    // FD-2454: "Valid quarantined ZIPs do not count as active threats on subsequent scans."
    // Verified lazily, the first time the scan meets the ZIP; matched on the exact path AND the
    // ZIP's own hash. Last before counting: nothing below may re-classify it.
    if (_quarantineZipVerifier && _quarantineZipVerifier->IsValidQuarantineZip(filename, result)) {
        result = Quarantine::AsQuarantineItemResult(result);
    }

    CountingResult counter(result, _scanCounts, count_file_findings);
    counter.Process();

    const auto found = CountedFindings::Of(result);
    mdd::telemetry::FileOutcome outcome;
    outcome.threat = found.infected;
    outcome.vulnerable = found.vulnerable;
    outcome.blocked = result["process_info"]["result"].string_value() == "Blocked";
    outcome.skipped = found.skipped;
    outcome.duration_ms = mdd::telemetry::ScanTimeOf(core_scan_results, result["operator_skipped"].bool_value());
    mdd::telemetry::Telemetry::Instance().RecordFile(outcome);

    return result;
}

json11::Json ScanSession::InsertDb(std::string filename, json11::Json result) {
    ExportJson json(result, filename, _jsonGenerator);
    auto overallRet = result["process_info"]["result"].string_value();

    bool has_scan_results = !result["scan_results"].is_null();
    int result_i = 0;
    bool is_skipped = false;
    bool infected = false;

    if (has_scan_results) {
        result_i = result["scan_results"]["scan_all_result_i"].int_value();
        is_skipped = Utils::is_skipped(result_i);
        infected = Utils::is_infected(result_i);
    }

    auto vulnerable = Utils::is_vulnerable(result["vulnerability_info"]["verdict"].int_value());
    auto dlp = result["dlp_info"]["verdict"].int_value() == 1 ? 1 : 0;
    auto retObjs = result.object_items();
    auto coo = retObjs.end() != retObjs.find("coo");

    bool hasThreats = infected || is_skipped || vulnerable || (dlp == 1) || coo;
    bool isCleanFile = !hasThreats && (overallRet == "Allowed" || !has_scan_results);
    if (!isCleanFile) {
        if (vulnerable) {
            SplitToVuln vuln(result, _sessionUuid);
            vuln.Process();
            result = vuln.GetResult();
        }

        if (result["dlp_info"]["verdict"].int_value() == 1) {
            SplitToDlp dlp(result, _sessionUuid);
            dlp.Process();
            result = dlp.GetResult();
        }

        InsertDatabase db(result, _sessionUuid, filename);
        db.Process();

        // FD-2454: a detection the quarantine step may act on reaches the report only after that
        // step, so its entry carries the outcome (FlushDeferredExports, from DoneScan).
        // If it cannot be held back (disk full), it is reported at once, without a quarantine
        // line -- and, not being held, it is not quarantined either.
        std::shared_ptr<Quarantine::DeferredResults> deferred;
        if (_quarantineArmed && Quarantine::IsQuarantineDetection(json.GetResult())) {
            std::lock_guard<std::mutex> lock(_quarantineMutex);
            deferred = _deferred;
        }
        if (!deferred || !deferred->Append(filename, json.GetResult())) {
            if (deferred) {
                alwaysLogAsError(simple_format("[FD-2454] cannot hold back % for quarantine; reported without it", filename), 0, {});
            }
            json.Process();
        }
        result = json.GetResult();
    } else {
        // json11::Json::object json{
        //     {"file_name", fs::path(filename).filename().string()},
        //     {"file_path", filename},
        //     {"file_size", result["file_info"]["file_size"].number_value()},
        //     //{"last_modified", Utils::modified_time(filename)},
        //     {"last_scanned", result["scan_results"]["start_time"].string_value()},
        //     {"sha256", result["file_info"]["sha256"].string_value()},
        //     {"sha1", result["file_info"]["sha1"].string_value()},
        //     {"md5", result["file_info"]["md5"].string_value()},
        //     {"clean", result["clean"].bool_value()},
        //     {"detected_engine", result["detected_engine"].string_value()},
        // };
        Database::Instance()->InsertCleanFiles(_sessionUuid, json11::Json::object{ { filename, result } });
        auto settings = MdSettingsProxy::Instance().Settings();
        if (settings["reports"]["formats"]["clean_file_report"].bool_value()) {
            json11::Json::object tmp{ { "sha256", result["file_info"]["sha256"].string_value() },
                { "label_filepath", result["label_filepath"].string_value() } };
            // FD-7220: the clean-file section is trimmed to two keys, which
            // dropped the diff-scan marker for exactly the files a diff scan
            // matches most. Carry it over (only when set, to keep the allowed
            // section -- by far the largest -- as small as possible).
            if (result["hash_lookup"].bool_value()) {
                tmp["hash_lookup"] = true;
            }
            ExportJson json(tmp, filename, _jsonGenerator);
            json.ProcessCleanFile();
        }
    }
    return result;
}

SessionManager::SessionManager() :
        _scanSessions() {}

SessionManager::~SessionManager() {
    for (auto &iter : _scanSessions) {
        if (iter)
            delete iter;
    }

    _scanSessions.clear();
}

SessionManager &SessionManager::Instance() {
    static SessionManager instance;
    return instance;
}

ScanSession *const SessionManager::CurrentScan() const {
    if (_scanSessions.size() > 0) {
        return _scanSessions.back();
    } else {
        return nullptr;
    }
}

void SessionManager::StartSession() {
    _scanSessions.push_back(new ScanSession());
}

void SessionManager::CancelSession() {
    delete _scanSessions.back();
    _scanSessions.pop_back();
}

ScanSession *SessionManager::GetScanSession(std::string reportNameOrUuid) {
    auto iter = std::find_if(_scanSessions.begin(), _scanSessions.end(), [reportNameOrUuid](auto &session) -> bool {
        return ((session->Uuid().compare(reportNameOrUuid) == 0) || (session->ReportName().compare(reportNameOrUuid) == 0));
    });
    return (iter != _scanSessions.end() ? *iter : nullptr);
}

std::string ScanSession::ConvertToLabelPath(const std::string &filepath) const {
    return MediaManager::ToLabelPath(filepath, _mountPointLabelMap);
}
