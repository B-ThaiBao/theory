#pragma once
#include "precomp.h"
#include "USBProcess.h"
#include "Activation.h"
#include "CopyEngineProcess.h"
#include "NullProcess.h"
#include "LogicalDisk.h"
#include "utils.h"
#include "EnrollAttemptLogic.h"
#include <filesystem>

USBProcess::USBProcess(MDDrivePhysicalDisk usb)
    : _state(State::IDLE),
    _usb(usb),
    _process(std::make_unique<NullProcess>())
{
    //To make sure that when USB is injected, the NTFS partition is mounted.
    //LogicalDrive::Instance().MountAllNTFSPartitions();
}

USBProcess::~USBProcess()
{
    /* FD-8142: members are destroyed pool first (see the declaration), and the pool waits for what is
     * running on it. SendReport polls this flag and aborts its upload within about a second. The
     * heartbeat thread is joined by ~ProcessReport, which would also stop it. */
    _process_rpt.StopSendReport();
    _process_rpt.StopSyncSettings();
}

json11::Json USBProcess::FlashImage(std::unique_ptr<IFlashImage> flash_method)
{
    StopSendReport();
    StopSyncSettingsCM();
    static std::unordered_map<State, State> transition = {
        {State::IDLE, State::FLASHING},
        {State::FLASHING, State::IDLE}
    };
    TransitionResult output = TransitionTo(transition, State::FLASHING);
    if (!output.first) {
        return output.second;
    }
    SetProcess(std::move(flash_method));
    boost::asio::post(_worker, [this, transition_ptr = &transition]() {
        auto flash = static_cast<IFlashImage*>(_process.get());
        auto success = flash->FormatImage(&_usb);
        TransitionTo(*transition_ptr, State::IDLE);
        // FD-8142: after IDLE, so what the callback starts finds the drive free.
        if (success && _onFlashed) {
            _onFlashed();
        }
    });
    return output.second;
}

json11::Json USBProcess::SetFlashBackupDecision(bool proceed)
{
    {
        std::lock_guard<std::mutex> lock(_mState);
        if (_state != State::FLASHING) {
            return json11::Json::object{ {"error", "no flashing operation in progress"} };
        }
    }
    auto flash = dynamic_cast<IFlashImage*>(_process.get());
    if (flash == nullptr) {
        return json11::Json::object{ {"error", "no flashing operation in progress"} };
    }
    flash->SetBackupDecision(proceed);
    return json11::Json::object{ {"success", true} };
}

json11::Json USBProcess::SendReport() {
	static std::unordered_map<State, State> transition = {
		{ State::IDLE, State::SENDING_REPORT },
		{ State::GETTING_ENGINES, State::SENDING_REPORT },
		{ State::SENDING_REPORT, State::IDLE }
	};

    _process_rpt.SetMDDrivePhysicalDisk(_usb);
	TransitionResult output = TransitionTo(transition, State::SENDING_REPORT);
    if (!output.first) {
		return output.second;
	}
	boost::asio::post(_worker, [this, transition_ptr = &transition]() {
		_process_rpt.SendReport();
		TransitionTo(*transition_ptr, State::IDLE);
	});
	return output.second;
}

json11::Json USBProcess::SendReportStatus() {
	return _process_rpt.GetProgress();
}

json11::Json USBProcess::SendStandardReportStatus() {
	return _process_rpt.GetStandardStatus();
}

void USBProcess::SetProcessReportReady() {
	_process_rpt.StartNewSession();
}

std::pair<bool, json11::Json> USBProcess::Activate(const std::string& license_key)
{
    static std::unordered_map<State, State> transition = {
        {State::IDLE, State::ACTIVATING},
        {State::ACTIVATING, State::IDLE}
    };
    TransitionResult output = TransitionTo(transition, State::ACTIVATING);
    if (!output.first) {
        return { false, output.second };
    }
    auto result = _usb.Activate(license_key);
    output = TransitionTo(transition, State::IDLE);
    if (!output.first) {
        return { false, output.second };
    }
    return result;
}

bool USBProcess::PushLicenseIfEnrolled(std::string &error) {
    return _process_rpt.PushLicenseIfEnrolled(error);
}

bool USBProcess::PushSettingsIfEnrolled(std::string &error) {
    _process_rpt.SetMDDrivePhysicalDisk(_usb);
    return _process_rpt.PushSettingsIfEnrolled(error);
}

json11::Json USBProcess::CopyEngines(std::unique_ptr<CopyEngineProcess> copy_process)
{
    static std::unordered_map<State, State> transition = {
		{ State::IDLE, State::GETTING_ENGINES },
		{ State::SENDING_REPORT, State::GETTING_ENGINES },
		{ State::GETTING_ENGINES, State::IDLE }
    };
    TransitionResult output = TransitionTo(transition, State::GETTING_ENGINES);
    if (!output.first) {
        return output.second;
    }
    auto retStatus = copy_process->IsValidForCopy(_usb);
    copy_process->IsWindowsAVValidForCopy(_usb);

    auto serial = _usb.to_json()["serial"].string_value();
    copy_process->SetCopyInstallStatus(retStatus);
    SetProcess(std::move(copy_process));
    if (!retStatus.first) {
        TransitionTo(transition, State::IDLE);
        json11::Json::object tmp{ {"error", retStatus.second},{"serial", serial} };
        logWrite(LogLevel::error, 0, "Internal error, failed casting", tmp);
        return json11::Json::object{ {"error", retStatus.second} };
    }
    logWrite(LogLevel::info, 0, "CopyEngines start", serial);
    boost::asio::post(_worker, [this, transition_ptr = &transition, serial]() {
        auto copy_process = dynamic_cast<CopyEngineProcess*>(_process.get());
        if (copy_process == nullptr) {
            logWrite(LogLevel::error, 0, "Internal error, failed casting", serial);
            TransitionTo(*transition_ptr, State::IDLE);
            return;
        }

        copy_process->CopyWindowsAvDatabases(_usb);
        copy_process->CopyEngines(_usb);

        TransitionTo(*transition_ptr, State::IDLE);
    });
    logWrite(LogLevel::info, 0, "CopyEngines done", serial);
    return output.second;
}

json11::Json USBProcess::GetStatus() const
{

    return _process->GetStatus();
}

std::set<std::string> USBProcess::GetLicensedEngineRegex() const
{
    return _usb.GetLicensedEngineRegex();
}

json11::Json::object USBProcess::GetLicenseStatus() const
{
    return _usb.GetLicenseStatus();
}

std::pair<bool, json11::Json> USBProcess::GetBitlockerRocoverKey()
{
    static std::unordered_map<State, State> transition = {
        {State::IDLE, State::GET_BL_RECOVERKEY},
        {State::GET_BL_RECOVERKEY, State::IDLE}
    };
    TransitionResult output = TransitionTo(transition, State::GET_BL_RECOVERKEY);
    if (!output.first) {
        return { false, output.second };
    }
    bool success = _usb.GetBitlockerRocoverKey();
    output = TransitionTo(transition, State::IDLE);
    if (!output.first) {
        return { false, output.second };
    }

    return { success, {} };
}

json11::Json USBProcess::GetUSBInfo() const
{
    return _usb.to_json();
}

json11::Json USBProcess::GetEnrollmentInfo() const {
	return _usb.GetEnrollmentInfo();
}

bool USBProcess::SetEnrollmentFlags(bool enrolled) {
	const auto flags = Utils::MakeEnrollmentFlags(_usb.GetDeploymentID(), _usb.GetSerialNumber(), enrolled);
	if (flags.empty()) {
		return false;
	}

	logWrite(LogLevel::info, 0,
			 simple_format("[SetEnrollmentFlags] % -> %", _usb.GetSerialNumber(), enrolled ? "enrolled" : "unenrolled"),
			 {});
	const bool saved = _usb.MergeSettingsJson(json11::Json(flags));
	/* FD-7665: the OTP enrollment marker is per-device state SMC reads back to decide whether the
	   drive is approved. An enrollment/unenrollment is an operation boundary the operator can
	   unplug straight after, and the setters no longer flush (see SetSettingsJson), so commit it
	   here. */
	if (saved) Utils::FlushDriveVolume(_usb.GetDosDrive(), "set-enrollment-flags");
	return saved;
}

json11::Json USBProcess::FusionPreConfig(const json11::Json& central_mgmt, const std::atomic<bool>* cancel) {
    auto mdd_version = _usb.GetDriveCurrentVersion();
    auto dos_drive = _usb.GetDosDrive();
    try {
        std::error_code ec;
        if (!fs::exists(_usb.GetDosDrive(), ec)) {
            logWrite(LogLevel::error, 0, "", _usb.GetDriveStatus());
			return cm_enroll::EnrollDriveResult::Failure("Drive not found", mdd_version, dos_drive).ToJson();
        }
        auto uiCentralMgmt = central_mgmt.object_items();
		_process_rpt.SetMDDrivePhysicalDisk(_usb);
		_process_rpt.StopSyncSettings();
		return _process_rpt.EnrollDrive(uiCentralMgmt, cancel);
    }
    catch (const std::exception& ec) {
        logWrite(LogLevel::error, 0, "", ec.what());
        return cm_enroll::EnrollDriveResult::Failure(ec.what(), mdd_version, dos_drive).ToJson();
    }
}

ProcessReport::ReconnectResult USBProcess::ReconnectCmAfterUpgrade(const std::atomic<bool>* cancel) {
    // Stopped first: SetMDDrivePhysicalDisk replaces what a running heartbeat reads.
    _process_rpt.StopSyncSettings();
    _process_rpt.SetMDDrivePhysicalDisk(_usb);
    return _process_rpt.ReconnectAfterUpgrade(cancel);
}

void USBProcess::SetDosDriveForUSB(const json11::Json& disk_info) {
    _usb.SetDosDrive(disk_info);
}

void USBProcess::SetErrorMessageForUSB(const std::string &error_message) {
	_usb.SetErrorMessage(error_message);
}

MDDrivePhysicalDisk::WhitelistWriteResult USBProcess::WriteWhitelist(const std::string &csv, int64_t rows) {
	return _usb.WriteWhitelist(csv, rows);
}

MDDrivePhysicalDisk::WhitelistStatus USBProcess::GetWhitelistStatus() const {
	return _usb.GetWhitelistStatus();
}

std::string USBProcess::StateToString(State state) const
{
    return state2str.at(state);
}

std::optional<std::string> USBProcess::BusyWith()
{
    std::lock_guard<std::mutex> guard(_mState);
    if (_state == State::IDLE || _state == State::SENDING_REPORT) {
        return std::nullopt;
    }
    return StateToString(_state);
}

USBProcess::TransitionResult USBProcess::TransitionTo(const std::unordered_map<State, State>& transition_map, State next_state)
{
    std::lock_guard<std::mutex> guard(_mState);
    json11::Json::object output;
    auto next_state_iter = transition_map.find(_state);
    if (next_state_iter == transition_map.end()) {
        output["error"] = simple_format("Cannot find state % in transition_map", StateToString(_state));
        logWrite(LogLevel::info, 0, "", output);
        return { false, output };
    }
    auto candidate_state = next_state_iter->second;
    if (candidate_state != next_state) {
        output["error"] = simple_format("Cannot transite from state % to %", StateToString(_state), StateToString(next_state));
        logWrite(LogLevel::info, 0, "", output);
        return { false, output };
    }
    output["success"] = simple_format("Change from state % to %", StateToString(_state), StateToString(next_state));
    _state = next_state;
    return { true, output };
}

void USBProcess::SetProcess(std::unique_ptr<IProcess> process)
{
    _process = std::move(process);
}

// Initialize regex list with ECMAScript flag
inline const std::vector<std::regex>& getRegexList() {
    static const std::vector<std::regex> regexList = [] {
        constexpr std::string_view regexStrings[] = {
            R"(backup/post_actions\.db3)",
            R"(certificates/cert.*\.cert)",
            R"(configuration/configuration\.json)",
            R"(configuration/default_lightmode_settings\.json)",
            R"(configuration/default_settings\.json)",
            R"(configuration/predefined_quick_paths\.json)",
            // FD-7569: the Auto CM enrollment ignition file the admin drops on the drive
            // (<drive>:\configuration\mdd_ignition.ini), read on boot by the backend's
            // AutoEnrollFromIgnitionFile. Without this entry cleanup_drive_data() deletes it on
            // the next USB device-change event, so a drive reinserted between writing the file
            // and booting it would come up unenrolled with no trace of why.
            R"(configuration/mdd_ignition\.ini)",
            // FD-7569: the Wi-Fi CA certificate the ignition file names in ca_cert, placed beside
            // it (<drive>:\configuration\corp-ca.pem). The backend keeps the same five extensions
            // in its own boot cleanup (Utils.h getRegexList); without this entry the DTK deletes
            // the certificate first and the drive, finding ca_cert missing, configures no Wi-Fi.
            R"(configuration/[^/]+\.([Pp][Ee][Mm]|[Cc][Rr][Tt]|[Cc][Ee][Rr][Tt]?|[Dd][Ee][Rr]))",
			// FD-8478: CM's config slot 5 (the archive password). A .tmp left by a cut write goes; the next beat writes again.
			R"(configuration/archive_passwords\.json)",
			// FD-6399/FD-7625: RestoreHashdbWinTempToNtfsBackup() writes the staged ext4 hashdb
			// to <ntfs>\backup\hash_cache. should_be_removed() strips the drive letter, so the
			// path tested here is "backup/hash_cache/<name>.db3" -- the original "/data/" prefix
			// (the Linux mount point) never appeared and the pattern matched nothing, so cleanup
			// deleted the cache again right after the flash restored it.
			R"(backup/hash_cache/[^/]+\.db3)",
			// FD-7625: same for RestoreLogWinTempToNtfsBackup(), which restores the Drive's
			// ext4 logs into <ntfs>\backup\log. ".*" spans "/" so the nested Log/, ometascan/
			// and crash/ subtrees are covered too.
			R"(backup/log/.*)",
            R"(deployment_id\.txt)",
            // FD-7631: Kiosk/DTK integration's own session artifacts (see
            // .OPSWAT\.SESSION_ID, .OPSWAT\.TOKEN in FlashManager.cpp) -- without
            // this, cleanup_drive_data() deletes them on the next USB
            // device-change event.
            R"(\.OPSWAT/.*\.yml)",
            R"(mdcore/ometascan_\d+\.\d+\.\d+-\d+_amd64\.deb)",
            R"(opswat-support)",
            R"(settings/settings\.json)",
            R"(settings/drive\.db3)",
            // FD-7625: the Drive's scan hash cache. cleanup_drive_data() deletes every
            // NTFS file missing from this list on each device-change event, which wiped
            // hashes.db3 before BackupData() could stage it and again right after
            // RestoreBackupData() put it back -- so it never survived a flash.
            //
            R"(settings/hashes\.db3.*)",
            // FD-5805 / FD-7838: the customer's Skip by Hash import, written by the DTK for the
            // MDD backend to pick up on boot. Same story as hashes.db3 above: without this entry
            // cleanup_drive_data() removes it on the next device-change event, before the drive
            // ever boots with it. The wildcard also keeps the whitelist.csv.tmp the write
            // goes through for the moment before it is renamed into place.
            R"(settings/whitelist\.csv.*)",
			R"(MetaDefender\ Drive\ In-Session\ Scan\.exe)",
            R"(tools/CTR/.*)",
            R"(tools/state/.*)",
            // FD-7631: DTK-Kiosk integration tooling.
            R"(tools/KioskIntegration/.*)",
            R"(tools/apfs/apfs-fuse)",
            R"(tools/apfs/apfsutil)",
            R"(tools/bitlocker/README\.txt)",
            R"(tools/bitlocker/unlock_bitlocker\.bat)",
            R"(tools/bitlocker/unlock_bitlocker\.ps1)",
            R"(tools/bitlocker/bitlocker\.key)",
            R"(tools/bitlocker/BitLocker.*\.TXT)",
            R"(tools/bitlocker/BitLocker.*\.txt)",
            R"(tools/opswat-support-generator)",
            R"(updates/ometadefender-drive-\d+\.\d+\.\d+\.\d+-Linux\.deb)",
            R"(updates/upgrades/mdd-pkg\.yml)",
            R"(updates/upgrades/mdd-pkg\.tgz)",
            R"(workflows/[^/]+/workflows\.json)",
            R"(updates/defs/.*\.yml)",
            R"(updates/defs/.*\.zip)",
            R"(updates/defs/metadescriptor)",
            R"(updates/wins_defs/.*\.yml)",
            R"(updates/wins_defs/.*\.zip)",
            R"(upgrade_url)",
            R"(qa\.sh)",
            R"(reports/.*_csv\.zip)",
            R"(reports/.*\.json\.gz)",
            R"(reports/.*\.pdf)",
            R"(reports/.*\.rpt)",
            R"(reports/.*\.txt)",
            R"(reports/tmp/.*)",
            R"(reports/.*\.sign)",
			R"(reports/in_session_scan/.*\.csv)",
			R"(reports/in_session_scan/.*\.json)",
			// FD-8185: the MDD backend's restore action logs (<drive>:\reports\action_logs\
			// <action_id>.json) -- the drive's record of each quarantine restore, kept until Central
			// Management has it. The backend keeps the same pattern in its own boot cleanup (Utils.h
			// getRegexList); without this entry the DTK deletes them on the next USB device-change
			// event. Only finished, UUID-named entries: a .<action_id>.json.tmp is a write that was
			// cut short and still goes.
			R"(reports/action_logs/[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}\.json)",
			R"(reports/device_info/.*\.json)",
			R"(reports/device_info/tmp/.*)",
			R"(reports/forensics/.*\.json)",
			R"(reports/forensics/.*\.csv)",
			R"(reports/forensics/.*\.txt)",
            R"(license/license\.yml)",
            R"(.*SupportPackage.*)",
            R"(MetaDefender/.*)",
            // FD-6787: SMC's own diagnostics tar, pushed onto this NTFS partition root by
            // mdd-drive-smc (MddSync::MddWriter::writeFile) on every SPP generation and PC
            // disconnect. Without this entry cleanup_drive_data() deletes it on the very
            // next USB device-change event -- before GenerateSupportPackage ever runs.
            R"(smc_diagnostics\.tar\.gz)"
        };
        std::vector<std::regex> compiledRegexes;
        for (const auto& regexStr : regexStrings) {
            compiledRegexes.emplace_back(regexStr.data(), std::regex_constants::ECMAScript);
        }
        return compiledRegexes;
    }();
    return regexList;
}

// Check if a file path matches any regex in the list
inline bool matchesRegexList(const std::string& file_path) {
    const auto& regexList = getRegexList();
    for (const auto& re : regexList) {
        if (std::regex_match(file_path, re)) {
            return true;
        }
    }
    return false;
}

std::string wstring_to_utf8(const std::wstring& wstr) {
    std::wstring_convert<std::codecvt_utf8_utf16<wchar_t>> converter;
    return converter.to_bytes(wstr);
}

std::wstring utf8_to_wstring(const std::string& str) {
    std::wstring_convert<std::codecvt_utf8_utf16<wchar_t>> converter;
    return converter.from_bytes(str);
}

//std::string normalizePath(const std::string& file_path) {
//    return std::regex_replace(file_path, std::regex(R"(\\)"), "/");
//}
// Overload for std::wstring
std::wstring normalizePath(const std::wstring& file_path) {
    return std::regex_replace(file_path, std::wregex(LR"(\\)"), L"/");
}

bool USBProcess::should_be_removed(const std::wstring& file_path) {
    // Convert _usb.GetDosDrive() to std::wstring if needed
    std::wstring dos_drive = utf8_to_wstring(_usb.GetDosDrive()); // Assuming this is already wstring

    // Remove the drive prefix
    auto file_path_without_dos_drive = normalizePath(file_path.substr(dos_drive.size()));

    // Convert file_path_without_dos_drive to std::string if matchesRegexList requires it
    std::string normalized_path = wstring_to_utf8(file_path_without_dos_drive);

    // Check against regex list
    return !matchesRegexList(normalized_path);
}

void USBProcess::cleanup_drive_data() {
    auto data_path = _usb.GetDosDrive();
    if (data_path.empty()) {
        //logWrite(LogLevel::error, 0, "no DOS drive", _usb.GetPhysicalName());
        return;
    }
    {
        std::error_code ec;
        auto drive_exists = fs::exists(data_path, ec);
        if (ec) {
            //logWrite(LogLevel::error, 0, data_path, ec.message());
        }
        if (!drive_exists) {
            //logWrite(LogLevel::error, 0, "DOS drive not exist", data_path);
            return;
        }
    }
	std::error_code erc;
	for (auto it : fs::recursive_directory_iterator(data_path, fs::directory_options::skip_permission_denied, erc)) {
		try {
			if (!it.is_regular_file()) {
				continue;
			}
			auto file_path = it.path().wstring();
			if (should_be_removed(file_path)) {
				std::error_code ec;
				fs::remove(file_path, ec);
				//std::wcout << "remove: " << file_path << std::endl;
				//std::cout << " ec.message(): " << ec.message() << std::endl;
				//auto ret = Utils::SimpleSpawn(simple_format("del /F /Q %", file_path));
				if (ec) {
					//logWrite(LogLevel::error, 0, file_path, ec.message());
				}
			}
		} catch (const fs::filesystem_error &e) {
			// Handle specific entry errors (e.g., accessing a file/folder)
			//logWrite(LogLevel::error, 0, "Error accessing", e.what());
		}
	}
}

void USBProcess::create_faked_db(const std::string &presetSecretKey){
	_usb.SetDriveCreationInfoDB(presetSecretKey);
}

void USBProcess::Save(const std::string& saved_path, const json11::Json& data) const
{
    // write to settings.json file
    auto path = fs::path(saved_path);
    std::error_code err;
    fs::create_directories(path.parent_path(), err);
    if (err) {
        logWrite(LogLevel::error, 0, "", err.message());
    }
    std::ofstream stream;
    stream.open(saved_path, std::ofstream::trunc | std::ofstream::out);
    stream << data.dump();
    stream.close();
}

json11::Json USBProcess::Load(std::string path, std::string& error)
{
    std::ifstream stream(path);
    std::stringstream buffer;
    buffer << stream.rdbuf();
    auto data = json11::Json::parse(buffer.str(), error);
    stream.close();
    return error.empty() ? std::move(data) : json11::Json::object{};
}

std::pair<bool, std::string> USBProcess::IsDriveEnrolledCM(ProcessReport::CheckEnroll_t type) {
    _process_rpt.SetMDDrivePhysicalDisk(_usb);
	return _process_rpt.IsEnrolledCM(type);
}

void USBProcess::StartSyncSettingsCM() {
	_process_rpt.SetMDDrivePhysicalDisk(_usb);
    _process_rpt.StartSyncSettings();
}

void USBProcess::StopSyncSettingsCM() {
	_process_rpt.StopSyncSettings();
}

bool USBProcess::IsHeartbeatRunning() const {
    return _process_rpt.IsHeartbeatRunning();
}

void USBProcess::StopSendReport() {
	_process_rpt.StopSendReport();
	{
		// FD-8236: called on every eject (and at shutdown) whether or not a report is being sent; nothing to move then,
		// and IDLE -> IDLE is not in the map, which logged an error each time.
		std::lock_guard<std::mutex> guard(_mState);
		if (_state != State::SENDING_REPORT) {
			return;
		}
	}
	static std::unordered_map<State, State> transition = {
		{ State::SENDING_REPORT, State::IDLE }
	};
	TransitionResult output = TransitionTo(transition, State::IDLE);
	if (!output.first) {
		logError(output.second.dump(), 0);
	}
}

void USBProcess::ResetProcess() {
	_process = std::make_unique<NullProcess>();
	_process_rpt.ResetProgress();
}

void USBProcess::ensureFileExists(const fs::path& filePath) {
    // Check if the file already exists
    if (!fs::exists(filePath)) {
        // Create the directories leading to the file, if they don't exist
        fs::create_directories(filePath.parent_path());

        // Create an empty file
        std::ofstream(filePath).close();
        logWrite(LogLevel::info, 0, "File created: ", filePath.string());
    } else {
        logWrite(LogLevel::info, 0, "File already exists: ", filePath.string());
    }
}
