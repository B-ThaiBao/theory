#include "precomp.h"
#include "FlashManager.h"
#include "USBUtils.h"
#include "DDFlash.h"
#include "middleware.h"
#include "CopyEngineProcess.h"
#include "utils.h"
#include "LogicalDisk.h"
#include "utils.h"
#include "EngineManager.h"
#include "MonitorUsbEvent.h"
#include "Upgrade.h"
#include "EnrollAttemptLogic.h"
#include "ScanReport.h"
#include "ToolkitUpgrade.h"
#include "RegistryData.h"
#include "settings.h"
#include "sqlitedb.h"
#include "DriveAPI.h"
#include "SignYaml.h"
#include "PublicKey.h"

#include "../mdd-license/StringUtils.h"
#include <execution>
#include "CopyWithProgress.h"
#include "Encryption.h"
#include <regex>
#include <vector>
#include <memory>
#include <charconv>

#include "DTKWebConsole.h"
#include "GRPCServer.h"
#include "NetworkMonitor.h"
#include "HCurl.h"
#include "WhitelistCsv.h"
#include "SupportPackageLogic.h"
#include "UpdateCheckLogic.h"
#include "CmUpdatePreferenceLogic.h"

extern std::mutex g_mPhysicalDrives;
extern json11::Json::array g_physicalDrives;
extern std::string g_toolkitUpgradePath;
extern json11::Json g_cachedToolkitInfo;
extern bool g_no_ui;
extern std::atomic_bool g_should_keep_running;

class GenerateSupportPackageProcess : public enable_shared_from_this<GenerateSupportPackageProcess>{
public:
	GenerateSupportPackageProcess() = default;
	~GenerateSupportPackageProcess() {
		logMessage("Cleaning up remaining data in registry after support package has been generated");

		std::string running_processes;
		RegistryData::Singleton().Load(RegistryData::RUNNING_PROCESS, running_processes);

		std::string removing(" " + std::to_string(process_id_7z));
		size_t pos = 0;
		while ((pos = running_processes.find(removing, pos)) != std::wstring::npos) {
			running_processes.erase(pos, removing.length());
		}

		RegistryData::Singleton().Save(RegistryData::RUNNING_PROCESS, running_processes);
	}

	GenerateSupportPackageProcess(json11::Json::object usb_info, std::string destination, std::vector<std::string> to_copy, std::vector<std::string> to_exclude,
		std::vector<std::string> cleanup_paths_after = {}, std::vector<std::string> cleanup_paths_on_success = {})
		: usb_info(usb_info), destination_folder(destination), path_to_copy(to_copy), path_to_exclude(to_exclude),
		  cleanup_paths_after(std::move(cleanup_paths_after)), cleanup_paths_on_success(std::move(cleanup_paths_on_success)) {
		state = "Initializing";

		std::string ext4_drive_letter = DriveUtils::GetExt4DriveLetter(usb_info["physical_name"].string_value());
		std::vector<std::string> force_includes = {
			ext4_drive_letter  + "/rw/opt/ometadefender-drive/ometascan*.gz",
		};

		std::string copy = FixFormating(force_includes, [](const std::string &p_path) { return "-i!"; }) + FixFormating(to_copy);
        std::vector<std::string> always_exclude = {
			"*.desktop",
			"*.h",
			"*.py",
			"*.pyc",
			"*.pyi",
			"*.sh",
			"*.service",
			"*.bmp",
			"*.svg",
			"*.so",
			"*.so.*",
			"*.dll",
			"*.txt",
			"*.marisa",
			"*.pak",
			"*.deb",
			"*.woff2",
			"*.cff",
			"*\doc\*",
			"*\\terminfo\*",
			"*\\fonts\*",
			"*\engines\*",
			"*\lib/ometascan\*",
			"*\site-packages\*",
			"*.exe",
			// swapfile, swapfile2, swapfile3 under /os/rw (mdd-drive-backend MddCoreApi/mdd.cpp)
			"*\\swapfile*"
		};

        std::string default_exclude = FixFormating(always_exclude, [](const std::string &p_path) { return "-xr!"; });
		std::string exclude = default_exclude + FixFormating(to_exclude, [](const std::string &p_path) {
			std::error_code ec;
            return std::filesystem::is_directory(p_path, ec) ? "-xr!" : "-x!";
        });

		// FD-7555.1: build the archive on this PC first, under support\<serial>\, and copy it to
		// the drive afterwards. 7z used to write straight onto the drive, so the space it needed
		// could only be guessed beforehand -- the old estimate summed raw bytes and ignored
		// compression, over-reserving by more than 10x on a log-heavy drive. Staging locally makes
		// the real size knowable before anything is written to the drive.
		const std::string serial = usb_info["serial"].string_value();
		staging_dir = (fs::path("support") / (serial.empty() ? std::string("drive") : serial)).string();
		staging_path = (fs::path(staging_dir) / "SupportPackage.zip").string();
		std::error_code stage_ec;
		fs::create_directories(staging_dir, stage_ec);
		if (stage_ec) {
			logWrite(LogLevel::error, 0, simple_format("[GenerateSupportPackage] could not create staging folder %: %",
				staging_dir, stage_ec.message()), {});
		}
		const std::string quoted_staging = FixFormating(std::vector{ staging_path });

		cmd = simple_format(R"(tools\7-Zip\7z.exe a -tzip -mx=1 -y -bsp1 -spf2 % % %)", quoted_staging, copy, exclude);
		std::error_code ec;
		// Drop a stale archive left by an earlier run, so a failed 7z cannot be mistaken for a
		// fresh one when the size is measured below.
		if (fs::exists(staging_path, ec)) {
			Utils::SimpleSpawn(simple_format("del /F /Q %", quoted_staging));
		}
	}

	// FD-7555: 7-Zip reports why it failed on its own output ("ERROR: ... There is not enough space
	// on the disk"), and the reason never reached the user: this callback parsed out the progress
	// percentage and discarded every other line, then reported failures as ec.message(). On a disk-full
	// failure the PROCESS runs fine -- only 7z's exit code is non-zero -- so ec is clear and
	// ec.message() renders as empty or "The operation completed successfully", which is what surfaced in
	// the UI tooltip (failed_detail_reason) as an error with no explanation. Keep the lines so the
	// failure can name itself.
	void RememberErrorLine(const std::string &line) {
		if (line.empty()) {
			return;
		}
		static const std::regex error_line_regex(R"((ERROR|WARNING|Cannot|cannot).*)");
		std::smatch error_match;
		if (!std::regex_search(line, error_match, error_line_regex)) {
			return;
		}
		const std::string captured = error_match.str(0);
		// Keep the first real diagnostic; later lines are usually the generic summary.
		if (zip_error_output.empty()) {
			zip_error_output = captured;
		}
		static const std::regex disk_full_regex(R"((not enough space|disk full|ENOSPC))",
			std::regex_constants::icase);
		if (std::regex_search(captured, disk_full_regex)) {
			zip_disk_full = true;
		}
	}

	// Why the archive failed, in plain words. Prefers 7z's own diagnostic over the process
	// error_code, and special-cases a full disk so the user is told what to do about it.
	std::string BuildFailureMessage() const {
		if (zip_disk_full) {
			// FD-7555.1: 7z only ever writes to the staging folder on this PC now, so a disk-full
			// from it names this machine -- pointing the user at the drive would send them to the
			// wrong disk. Running out of room on the drive is reported by DeliverToDrive instead.
			return "Not enough free space on this PC to build SupportPackage.zip. "
			       "Free up space on the toolkit's disk and generate the support package again.";
		}
		if (ec) {
			return ec.message();
		}
		if (!zip_error_output.empty()) {
			return simple_format("7-Zip failed: % (exit code %)", zip_error_output, zip_return_code);
		}
		return simple_format("7-Zip failed with exit code %.", zip_return_code);
	}

	bool CaptureZipOutput(const std::string & line) {
		std::smatch match;
		std::regex percentage_regex("(\\d+)%");

		RememberErrorLine(line);

		if (std::regex_search(line, match, percentage_regex))
		{
			if (match.size() > 1)
			{
				int captured_value = std::stoi(match.str(1));
				// FD-7555.1: compressing is only the first 70% of the job now, so 7z's own 0-100
				// is scaled into that band; measuring, checking and copying own the rest.
				const int scaled = captured_value * kCompressDone / 100;
				if (overall_progress < scaled) {
					overall_progress = scaled;
				}
			}
		}
		// Only failure is settled here. A clean exit no longer means the job is done: the archive
		// still has to be measured, checked against the drive and copied, so the worker decides
		// "Completed" once those have run.
		if (ec || (zip_return_code != UNUSED_ERROR_CODE && !ZipSucceeded())) {
			if (ec.value() == static_cast<int>(std::errc::operation_canceled)) {
				state = "Cancelled";
				error_message = BuildFailureMessage();
			} else {
				const std::string reason = BuildFailureMessage();
				SetFailure(reason, reason);
			}
		}

		return cancel || IsDone();
	}

	// FD-7555.1: a failure is published in several parts because it is read in two places that want
	// different things. The drive row's tooltip shows one drive's reason on its own, so it needs a
	// self-contained sentence. The end-of-run dialog lists several drives at once, where a shared
	// preamble and a shared piece of advice repeated under every bullet is just noise -- it takes
	// the bare per-drive fact and renders the advice once underneath.
	//
	// "kind" is what that shared advice is ABOUT, rather than the advice itself: the wording has to
	// agree in number with however many drives failed, and only the dialog knows that count. A hint
	// composed here would always read "the drive" even when the dialog is listing four of them.
	void SetFailure(const std::string &full, const std::string &summary, const std::string &hint = "",
			const std::string &kind = "") {
		state = "Error";
		error_message = full;
		failure_summary = summary;
		failure_hint = hint;
		failure_kind = kind;
	}

	bool ZipSucceeded() const {
		return !ec && (zip_return_code == ZIP_NO_ERROR || zip_return_code == ZIP_WARNING);
	}

	// FD-7555.1: phases 2-4. The archive exists on this PC, so its size is a measurement rather
	// than an estimate -- no payload guess, no compression assumption, no 1 GB floor.
	void DeliverToDrive() {
		std::error_code size_ec;
		const uintmax_t archive_bytes = fs::file_size(staging_path, size_ec);
		if (size_ec) {
			const std::string reason = simple_format("Could not measure the support package built on this PC: %", size_ec.message());
			SetFailure(reason, reason);
			return;
		}
		overall_progress = kMeasureDone;

		const auto free_bytes = Utils::GetFreeSpaceBytes(fs::path(destination_folder).parent_path());
		if (!free_bytes.has_value()) {
			const std::string reason = "Could not determine the free space on the MetaDefender Drive NTFS volume.";
			SetFailure(reason, reason);
			return;
		}
		if (free_bytes.value() < archive_bytes) {
			const std::string summary = simple_format("% is required, % available",
				Utils::FormatBytes(archive_bytes), Utils::FormatBytes(free_bytes.value()));
			// Singular here is correct: this sentence is only ever shown for this one drive, in its
			// row's tooltip. The dialog uses "kind" instead and writes its own plural-correct line.
			const std::string hint = "Free space on the drive and generate the support package again.";
			SetFailure(simple_format("Not enough free space on the MetaDefender Drive NTFS volume to write SupportPackage.zip: %. %",
				summary, hint), summary, hint, "insufficient_space");
			return;
		}
		overall_progress = kCheckDone;

		logWrite(LogLevel::info, 0, simple_format(
			"[GenerateSupportPackage] staged % at %; copying to % (free %)",
			Utils::FormatBytes(archive_bytes), staging_path, destination_folder,
			Utils::FormatBytes(free_bytes.value())), {});

		uint64_t transferred = 0;
		const bool copied = CopyWithProgress::CopyFileDiskProgress(
			staging_path, destination_folder, transferred, copy_running,
			[this, archive_bytes](uint64_t bytes) {
				if (archive_bytes == 0) {
					return;
				}
				const int scaled = kCheckDone +
					static_cast<int>((bytes * (100 - kCheckDone)) / archive_bytes);
				// 100 belongs to "Completed" alone: after the last chunk the file is still closed and
				// the staged archive removed, and a UI that sees 100 alongside "Generating" may stop
				// polling before the state turns.
				if (overall_progress < scaled) {
					overall_progress = (scaled > 99) ? 99 : scaled;
				}
			});
		// CopyFileDiskProgress cannot tell a source read error from end-of-file: its loop ends on
		// either -- `while (ReadFile(...) && bytesRead > 0)` -- and returns true both ways, so a
		// read that fails part-way leaves a truncated file and still reports success. The byte
		// count is the only thing that distinguishes them, and it also catches a short WriteFile.
		if (!copied || transferred != archive_bytes) {
			if (cancel) {
				state = "Cancelled";
			} else if (!copied) {
				const std::string reason = "Failed to copy SupportPackage.zip onto the MetaDefender Drive.";
				SetFailure(reason, reason);
			} else {
				const std::string reason = simple_format(
					"SupportPackage.zip was only partly copied onto the MetaDefender Drive: % of % written.",
					Utils::FormatBytes(transferred), Utils::FormatBytes(archive_bytes));
				SetFailure(reason, reason);
			}
			// A partial file on the drive is worse than none -- it looks like a usable package.
			std::error_code rm_ec;
			fs::remove(destination_folder, rm_ec);
		}
	}

	// The staged archive is ours, never the customer's -- drop it whatever the outcome.
	void RemoveStagedArchive() {
		if (staging_dir.empty()) {
			return;
		}
		std::error_code rm_ec;
		fs::remove_all(staging_dir, rm_ec);
		if (rm_ec) {
			logWrite(LogLevel::warn, 0, simple_format("[GenerateSupportPackage] could not remove staging %: %",
				staging_dir, rm_ec.message()), {});
		}
	}

	void Trigger() {
		// Avoid the object from being deleted while the callback is being invoked on this object.
		std::shared_ptr<GenerateSupportPackageProcess> self = shared_from_this();
		state = "Generating";
		std::string destination = destination_folder;
		logMessage(simple_format("generating support package with command: %", cmd));

		std::thread worker([&, self, destination]() {
			Utils::ExecuteCommand(cmd, [&](const std::string & line) {return self->CaptureZipOutput(line); }, process_id_7z, zip_return_code, ec);

			CaptureZipOutput("");
			if (cancel && state != "Error") {
				state = "Cancelled";
			}

			// FD-7555.1: compression only got us to 70. Measure the staged archive, check the
			// drive can hold it, then copy -- each reports its own failure, so a problem in
			// either half reaches the user rather than being swallowed.
			if (state != "Error" && state != "Cancelled" && ZipSucceeded()) {
				DeliverToDrive();
			}
			if (state == "Cancelled") {
				while (Utils::IsFileInUse(destination))
				{
					std::this_thread::sleep_for(std::chrono::milliseconds(10));
				}
				Utils::SimpleSpawn(simple_format("del /F /Q %", FixFormating(std::vector{ destination })));
			}
			// Built on this PC, so it is ours to clean up whether we finished, failed or stopped.
			// This has to happen BEFORE the state is published: support\<serial>\ is reused by
			// every run for the same drive, and the UI can start the next one the moment it sees
			// Completed -- cleaning up afterwards would delete that run's archive out from under
			// 7z while it is writing.
			RemoveStagedArchive();

			if (state != "Error" && state != "Cancelled") {
				overall_progress = 100;
				state = "Completed";
			}

			// Always remove the staging folder we created on the USB drive for the host
			// DTK log, regardless of whether the archive completed, errored, or was
			// cancelled - otherwise it would be left behind on the customer's drive.
			// Failure here is non-fatal: it only leaves a stray folder.
			for (const std::string& cleanup_path : cleanup_paths_after) {
				std::error_code rm_ec;
				fs::remove_all(cleanup_path, rm_ec);
				if (rm_ec) {
					logWrite(LogLevel::warn, 0,
						simple_format("[GenerateSupportPackage] cleanup staging % failed: %",
							cleanup_path, rm_ec.message()), {});
				}
			}

			// FD-6787.1: unlike cleanup_paths_after above (DTK's own staging copies, which are
			// safe to discard regardless of outcome), these are ORIGINAL source files collected
			// as-is (e.g. SMC's smc_diagnostics.tar.gz) -- only remove them once the archive
			// actually completed, so an Error/Cancelled run doesn't destroy data that never made
			// it into the SPP.
			if (state == "Completed") {
				for (const std::string& cleanup_path : cleanup_paths_on_success) {
					std::error_code rm_ec;
					fs::remove_all(cleanup_path, rm_ec);
					if (rm_ec) {
						logWrite(LogLevel::warn, 0,
							simple_format("[GenerateSupportPackage] cleanup collected source % failed: %",
								cleanup_path, rm_ec.message()), {});
					}
				}
			}
			std::error_code ec_check_support_package_path;
			std::string support_package_path = destination_folder;
			if (!fs::exists(destination_folder, ec_check_support_package_path)) {
				support_package_path = "doesn't exist";
			}
			logMessage(simple_format("Generate support package completed at % with state %, zip return code %, overall error code %, check support package path error code %", support_package_path, state, zip_return_code, ec, ec_check_support_package_path));
		});

		while (process_id_7z == 0) {
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
		}

		std::string running_processes;
		RegistryData::Singleton().Load(RegistryData::RUNNING_PROCESS, running_processes);
		running_processes += " " + std::to_string(process_id_7z);
		RegistryData::Singleton().Save(RegistryData::RUNNING_PROCESS, running_processes);
		worker.detach();
	}

	void Stop() {
		if (IsDone()) {
			return;
		}
		cancel = true;
		// FD-7555.1: a cancel during the copy phase has no 7z process to kill -- CopyFileDiskProgress
		// polls this flag, so clearing it is what actually stops the transfer.
		copy_running = false;
		state = "Cancelling";
	}

	json11::Json GetStatus() const {
		json11::Json::object result(usb_info);
		json11::Json::object status;
		status["failed_detail_reason"] = error_message;
		// FD-7555.1: the per-drive fact and the shared advice, so a dialog listing several drives
		// can show the advice once instead of repeating it under every bullet.
		status["failure_summary"] = failure_summary.empty() ? error_message : failure_summary;
		status["failure_hint"] = failure_hint;
		status["failure_kind"] = failure_kind;
		status["percent"] = overall_progress;
		status["state"] = state;
		result.insert({ "generating", status });
		return result;
	}

	bool IsDone() const { return state == "Completed" || state == "Error" || state == "Cancelled"; }
private:

	std::string FixFormating(const std::vector<std::string> &paths, std::function<std::string(const std::string &p_path)> get_prefix_callback = nullptr) {
		return support_package::FormatPathArgs(paths, get_prefix_callback);
	}

	const int UNUSED_ERROR_CODE = INT_MIN;
	const int ZIP_NO_ERROR = 0;
	const int ZIP_WARNING = 1;
	// FD-7555.1: progress bands. Compressing runs 0-70, measuring the staged archive lands at 75,
	// the free-space check at 80, and the copy to the drive fills 80-100. Measuring and checking
	// are near-instant, so they read as steps rather than a moving bar.
	static constexpr int kCompressDone = 70;
	static constexpr int kMeasureDone = 75;
	static constexpr int kCheckDone = 80;
	json11::Json::object usb_info;
	std::error_code ec;
	uint64_t process_id_7z{ 0 };
	int overall_progress{ 0 };
	std::string cmd{ "" };
	std::atomic<bool> cancel{ false };
	std::string error_message{ "" };
	std::string failure_summary{ "" };
	std::string failure_hint{ "" };
	std::string failure_kind{ "" };
	// FD-7555: 7z's own first diagnostic line, and whether it named a full disk.
	std::string zip_error_output{ "" };
	bool zip_disk_full{ false };
	int64_t zip_return_code{ UNUSED_ERROR_CODE };
	std::string state{ "" };
	std::string destination_folder;
	// Where the archive is built before it is copied onto the drive.
	std::string staging_dir;
	std::string staging_path;
	std::atomic_bool copy_running{ true };
	std::vector<std::string> path_to_copy;
	std::vector<std::string> path_to_exclude;
	std::vector<std::string> cleanup_paths_after;
	std::vector<std::string> cleanup_paths_on_success;
};

FlashManager::FlashManager():
    _usbs_process(),
    _engine_updater(),
    _selectedDrivesSerial(),
    _enginesInfo(),
    _workers(_maxWorkers)
{
    //InitProcess();
}

FlashManager::~FlashManager()
{
		_workers.join();
		// FD-8142: the USB callback is stopped (and its thread joined) first, so nothing is still reading the drives.
		UsbEvent::UnregisterCallbackFunction();
		// _usbs_process is declared before _workers, so it would be destroyed AFTER the pool. A flash that
		// finishes during that destruction calls ScheduleTask, which posts to the pool. Clearing the drives here
		// destroys them while the (joined, so discarding) pool still exists.
		_usbs_process.clear();
}

void FlashManager::InitProcess(bool no_ui)
{
	if (!no_ui) {
		_engine_updater.Init();
	}
	Utils::RemoveAll(Utils::GetToolkitUsbWorkspaceRoot());
	auto usb_list = DriveUtils::GetDriveInfo();
	for (const auto &usb : usb_list) {
		MDDrivePhysicalDisk physical_device(usb);
		std::string serial = physical_device.GetSerialNumber();
		std::string dos_drive = physical_device.GetDosDrive();
		if (auto [it, inserted] = _usbs_process.try_emplace(serial, physical_device); inserted) {
			AttachFlashedCallback(it->second, serial);
		}

		if (dos_drive.empty()) {
			continue;
		}

		std::filesystem::path database_path = Utils::DriveRelativePath(dos_drive, DriveUtils::DRIVE_OTP_DATABASE_PATH);
		std::filesystem::path temp_path = DriveUtils::get_database_path(serial);

		Utils::CopyOTPDatabase(database_path, temp_path);

		// FD-7252: drives that were already plugged in when DTK started never
		// reach the UpdateAvailUsbs write path below (g_physicalDrives is still
		// empty at that point); write the marker here so SMC sees them from
		// the very first tick instead of waiting for the next USB event.
		Utils::WriteDtkStatusOnDrive(physical_device.GetMetadata(), /*running=*/true);
	}

	/* FD-3883 | cleanup unwanted files in NTFS partition */
	/* FD-5668 | catch exception when cleanup corrupted Drive*/
	CleanupDrive();

	UsbEvent::RegisterCallbackFunction(std::bind(&FlashManager::UpdatePhysicalDevice, this));
	{
		std::error_code ec;
		std::filesystem::create_directory(_engine_updater.GetLinuxEngineFolder(), ec);
	}
	UpdateAvailUsbs(true);
	if (!g_no_ui) {
		logWrite(LogLevel::info, 0, "Initialization completed, start to auto CM tasks", {});
		ScheduleTask([this]() {
			RunAutoCMTasks();
		});
	}
}

void FlashManager::UpgradeFallback(const std::string &content, std::string_view remove_item) {
	_upgrade.SetState(Upgrade::State::failed);
	_upgrade.SetTitle(content);

	if (_upgrade.IsStopped()) {
		logWrite(LogLevel::info, 0, "The update process is stopped by user", {});
	}

	if (!remove_item.empty()) {
		std::error_code ec;
		std::filesystem::remove_all(fs::path(remove_item), ec);
		if (ec) {
			logWrite(LogLevel::info, 0, simple_format("[UpgradeFallback] Removing % has error message %", remove_item, ec.message()), {});
		}
	}
}

void FlashManager::CheckSoftwareUpdate()
{
    // do not call these functions in ctor due to global initialization order
    Upgrade::LogIfManifestStale(CheckImageManifest(), "CheckSoftwareUpdate");
    ToolkitUpgrade::Init();
    ToolkitUpgrade::CheckToolkitUpdate();
}

void FlashManager::Initialize(bool no_ui)
{
	if(no_ui){
		logWrite(LogLevel::info, 0, "[Initialize] no-ui", no_ui);
		return;
	}
	Utils::SetServiceStartupType("ParagonLinuxFSMounter", StartupType::Manual);
	Utils::StopParagonMounterIfUnused();
	CheckEngineUpdate();
	json11::Json::object system_info;
	std::string err;
	json11::Json computer_info = json11::Json::parse(Utils::PowerShell("Get-ComputerInfo | ConvertTo-Json -Depth 2").value_or(""), err);
	json11::Json::object computer_info_obj = computer_info.object_items();
	computer_info_obj["CsNetworkAdapters"] = "";
	system_info["Computer info"] = computer_info_obj;
	system_info["Ip Config"] = json11::Json::parse(Utils::PowerShell("Get-NetIPInterface | Select-Object InterfaceAlias, InterfaceIndex, AddressFamily, ConnectionState, InterfaceMetric | ConvertTo-Json").value_or(""), err);

	system_info["Processor Info"] = json11::Json::parse(
		Utils::PowerShell("Get-CimInstance Win32_Processor | Select-Object Name, NumberOfCores, NumberOfLogicalProcessors | ConvertTo-Json").value_or(""), err);

	system_info["RAM Info"] = json11::Json::parse(
		Utils::PowerShell("Get-CimInstance Win32_PhysicalMemory | Select-Object Capacity, Manufacturer, PartNumber, Speed | ConvertTo-Json").value_or(""), err);

	system_info["Motherboard Info"] = json11::Json::parse(
		Utils::PowerShell("Get-CimInstance Win32_BaseBoard | Select-Object Product, Manufacturer, SerialNumber | ConvertTo-Json").value_or(""), err);

	system_info["BIOS Info"] = json11::Json::parse(
		Utils::PowerShell("Get-CimInstance Win32_BIOS | Select-Object Manufacturer, SMBIOSBIOSVersion, Version | ConvertTo-Json").value_or(""), err);

	system_info["GPU Info"] = json11::Json::parse(
		Utils::PowerShell("Get-CimInstance Win32_VideoController | Select-Object Name | ConvertTo-Json").value_or(""), err);
	system_info["Kiosk installed"] = Utils::GetMetadefenderKioskInfo();
	logWrite(LogLevel::info, 0, "[Initialize] hardware information", system_info);
}

void FlashManager::CheckEngineUpdate()
{
	_engine_updater.GetMetadescriptor();
}

void FlashManager::UpdateEngineStatus() {
	static std::mutex mtx;
	std::lock_guard<std::mutex> lock(mtx);
	auto linux_engines_info = EngineManager::GetDownloadedEngineStatus(_engine_updater.GetLinuxEngineFolder(), EngineManager::VerifyMode::SYNC);
	auto windows_engines_info = EngineManager::GetDownloadedEngineStatus(_engine_updater.GetWindowsAvDatabaseFolder(), EngineManager::VerifyMode::SYNC);
	_enginesInfo.clear();
	_enginesInfo.insert(linux_engines_info.begin(), linux_engines_info.end());
	_enginesInfo.insert(windows_engines_info.begin(), windows_engines_info.end());
}

void FlashManager::StopAllTasks() {
	_networkMonitor.Stop();
	_workers.stop();
	_workers.wait();
}

void FlashManager::Shutdown() {
	// While main's locals (the log stream among them) are still alive: a heartbeat left running logs into a stream that is gone.
	{
		std::lock_guard<std::mutex> lock(_mUsbProcess);
		for (auto &entry : _usbs_process) {
			entry.second.StopSendReport();
			if (entry.second.IsHeartbeatRunning()) {
				entry.second.StopSyncSettingsCM();
			}
		}
	}
	UsbEvent::UnregisterCallbackFunction(); // joins the USB window thread; ~FlashManager repeats it harmlessly
}

void FlashManager::UpdatePhysicalDevice()
{
	logWrite(LogLevel::info, 0, "[callback calling] add/remove device detection", {});
	std::set<std::string> seen_serials;
	{
		std::lock_guard<std::mutex> lock(_mUsbProcess);
		for (auto &[serial, process] : _usbs_process) {
			seen_serials.insert(serial);
		}
	}

	LogicalDrive::Instance().UpdateLogicalDisksInfo();

	std::lock_guard<std::mutex> lock(g_mPhysicalDrives);
	g_physicalDrives = DriveUtils::GetDriveInfo(seen_serials);

	this->UpdateUsbProcess();

	if (!g_no_ui) {
		std::set<std::string> new_serials;
		{
			std::lock_guard<std::mutex> lock(_mUsbProcess);
			for (auto &[serial, process] : _usbs_process) {
				if (std::find_if(seen_serials.begin(), seen_serials.end(), [serial](const std::string &s) { return s == serial; }) == seen_serials.end()) {
					new_serials.insert(serial);
				}
			}
		}
		for (const auto &serial : new_serials) {
			logWrite(LogLevel::info, 0, simple_format("[UpdatePhysicalDevice] Detected new drive with serial %", serial), {});
			ScheduleTask([this, serial]() {
				RunAutoCMTasksImpl(serial);
			});
		}
	}

	std::vector<std::string> log_copy_serials;
	{
		std::lock_guard<std::mutex> lock(_mUsbProcess);
		for (auto &[serial, process] : _usbs_process) {
			if (_logCopiedSerials.find(serial) == _logCopiedSerials.end()) {
				log_copy_serials.push_back(serial);
			}
		}
	}
	for (const auto &serial : log_copy_serials) {
		ScheduleTask([this, serial]() {
			CopyToolkitLogToDrive(serial);
		});
	}
	// only verify smart touch when Kiosk installed, must run asap because time sensitive
	if (Utils::IsMetadefenderKioskInstalled()) {
		auto ss = USBUtils::SimpleSpawn(R"(powershell -NoProfile -Command "& { Get-CimInstance Win32_DiskDrive | ForEach-Object { $d=$_; $lds=Get-CimAssociatedInstance -InputObject $d -Association Win32_DiskDriveToDiskPartition | Get-CimAssociatedInstance -Association Win32_LogicalDiskToPartition | Select-Object -Expand DeviceID; [PSCustomObject]@{ SystemName=$d.SystemName; DeviceID=$d.DeviceID; MediaType=$d.MediaType; Model=$d.Model; Partitions=$d.Partitions; LogicalDrives=$lds } } | ConvertTo-Json -Depth 4 -Compress }")");
		auto jso = json11::JsonParse(ss.str()).array_items();
		for (const auto &ele : jso) {
			if (ele["Model"].string_value() == "MD Stora ge USB Device" && ele["Partitions"].int_value() == 1) {
				std::string smc_drive = ele["LogicalDrives"].string_value() + "\\";
				VerifySmartTouch(smc_drive);
			}
		}
	}

	CleanupDrive();
}
void FlashManager::CopyToolkitLogToDrive(const std::string &serial)
{
	std::string dos_drive;
	{
		std::lock_guard<std::mutex> lock(_mUsbProcess);
		if (_logCopiedSerials.find(serial) != _logCopiedSerials.end()) {
			return;
		}
		auto it = _usbs_process.find(serial);
		if (it == _usbs_process.end()) {
			return;
		}
		auto usb_info = it->second.GetUSBInfo().object_items();
		dos_drive = usb_info["dos_drive"].string_value();
		auto partition_count = usb_info["partition_count"].string_value();
		if (dos_drive.empty() || partition_count != std::to_string(3)) {
			return;
		}
	}

	std::error_code ec;
	fs::path src_log = Utils::GetToolkitLogFilePath();
	if (!fs::exists(src_log, ec)) {
		logWrite(LogLevel::warn, 0,
			simple_format("[CopyToolkitLogToDrive] DTK log not copied (exists=%, serial='%', ec=%)",
				fs::exists(src_log, ec), serial, ec.message()), {});
		return;
	}

	fs::path log_dir = fs::path(dos_drive + "\\") / "MetaDefender" / "MetaDefenderDriveToolkit" / "Log";
	std::error_code mk_ec;
	fs::create_directories(log_dir, mk_ec);
	fs::path dest_log = log_dir / src_log.filename();
	std::error_code copy_ec;
	fs::copy_file(src_log, dest_log, fs::copy_options::overwrite_existing, copy_ec);
	if (!mk_ec && !copy_ec) {
		{
			std::lock_guard<std::mutex> lock(_mUsbProcess);
			_logCopiedSerials.insert(serial);
		}
		logMessage(simple_format("[CopyToolkitLogToDrive] Copied DTK log % -> %", src_log.string(), dest_log.string()));
	}
	else {
		logWrite(LogLevel::warn, 0,
			simple_format("[CopyToolkitLogToDrive] Failed to copy DTK log % onto %: mk=%, copy=%",
				src_log.string(), log_dir.string(), mk_ec.message(), copy_ec.message()), {});
	}
}
void FlashManager::RemoveNonAvailVolumes(bool preventMultiAccess) {
	auto usb_list = g_physicalDrives;
	if (preventMultiAccess) {
		_mUsbProcess.lock();
	}
	for (auto iter = _usbs_process.begin(); iter != _usbs_process.end();) {
		auto serial = iter->first;
		auto& process = iter->second;
		auto match = std::find_if(usb_list.begin(), usb_list.end(), [serial](json11::Json& element) {
			return (element["SerialNumber"].string_value() == serial);
			});
		if (match == usb_list.end()) {
			if (g_no_ui) { // only for kiosk
				webconsole::SetUserAction(DTKWebConsole::UserAction::DriveRemoved);
				webconsole::NotifyUserAction();
				const bool upgradeTargetsRemoval = !g_should_keep_running || _upgrade.IsDownloadDriveImageRunning() || (!_mdd_upgrade_active_serial.empty() && serial == _mdd_upgrade_active_serial);
				if (upgradeTargetsRemoval) {
					_upgrade.Stop();
					logWrite(LogLevel::info, 0, simple_format("[RemoveNonAvailVolumes] Stop mdd upgrade package flow because drive % was removed", serial), {});
				}
				_upgrade.ClearProgress();
				_upgrade.SetState(Upgrade::State::idle);
				logWrite(LogLevel::info, 0, simple_format("[RemoveNonAvailVolumes] Stop engine updater because drive % was removed", serial), {});
				_engine_updater.StopDownload();
				_engine_updater.WaitDownload();
				_engine_updater.SetError("");
				_sync_engines_running = std::nullopt; // Should update this flag when Drive removing is detected
				iter->second.ResetProcess();
			}
			// FD-6683: if an OCM enrollment is in flight for this drive, ask it to cancel and
			// wait until it stops using the USBProcess before destroying it. The enrollment
			// signals completion via the guard's own mutex/cv, so waiting here (while holding
			// _mUsbProcess) does not deadlock. FD-6501: also abort any in-flight bulk SendReport
			// (StopSendReport -> FD-6743 xferinfo callback cancels within ~1s); otherwise this
			// wait would last the full report upload, not one OCM request. Enrollment itself
			// polls `cancel` between attempts.
			if (auto inFlight = _driveOps.RequestCancel(serial)) {
				logWrite(LogLevel::info, 0, simple_format("[RemoveNonAvailVolumes] Cancelling in-flight enrollment for removed drive %", serial), {});
				process.StopSendReport();
				_driveOps.WaitReleased(inFlight);
			}
			_logCopiedSerials.erase(serial);
			iter = _usbs_process.erase(iter); //remove non existing volumes
			if (g_no_ui) {
				logWrite(LogLevel::info, 0, simple_format("[RemoveNonAvailVolumes] Set webconsole in non-session because drive % was removed", serial), {});
				webconsole::SetInSession(false); // Drive removed is also a signal for Canvas to prepare for new session
			}
            continue;
        }
        iter++;
    }
    if (preventMultiAccess) {
        _mUsbProcess.unlock();
    }
}
json11::Json FlashManager::CopyEnginesToUSBImpl(const std::set<std::string> &selected_drives) {
	json11::Json::array response;
	for (auto &serial : selected_drives) {
		if (_usbs_process.find(serial) == _usbs_process.end()) {
			continue;
		}
		try {
			auto copyProgress = std::make_unique<CopyEngineProcess>(_engine_updater.GetLinuxEngineFolder(), _engine_updater.GetWindowsAvDatabaseFolder());
			auto result = _usbs_process.at(serial).CopyEngines(std::move(copyProgress)).object_items();
			result["serial"] = serial;
			response.push_back(result);
		} catch (const std::exception &e) {
			logWrite(LogLevel::error, 0, simple_format("Copy engines to USB at serial %, error %", serial, e.what()), nullptr);
		}
	}
	return json11::Json(response);
}
void FlashManager::UpdateUsbProcess()
{
	try {
		std::lock_guard<std::mutex> lock(_mUsbProcess);
		RemoveNonAvailVolumes(false);
		{
			auto usb_list = g_physicalDrives;
			for (const auto &usb : usb_list) {
				MDDrivePhysicalDisk physical_device(usb);
				std::string serial = physical_device.GetSerialNumber();
				std::string dos_drive = physical_device.GetDosDrive();
				/*std::regex pattern(R"(\d+)");
				std::smatch match;
				auto drive_number = USBUtils::get_physical_drive_number_fast(usb["DeviceID"].string_value());
				if (drive_number < 0) {
					continue;
				}
				Utils::PowerShell(simple_format("Set-Disk -Number % -IsOffline $false", drive_number));*/

				if (dos_drive.empty()) {
					continue;
				}
				std::filesystem::path database_path = Utils::DriveRelativePath(dos_drive, DriveUtils::DRIVE_OTP_DATABASE_PATH);
				std::filesystem::path temp_path = DriveUtils::get_database_path(serial);
				Utils::CopyOTPDatabase(database_path, temp_path);
			}
		}
		UpdateAvailUsbs(false);

		const fs::path usbWorkspace = Utils::GetToolkitUsbWorkspaceRoot();
		std::error_code ec;
		if (!fs::exists(usbWorkspace, ec)) {
			logError(simple_format("USB workspace directory missing: %, error: %, message: %", Utils::ToString(usbWorkspace.wstring()), ec.value(), ec.message()), 0);
			return;
		}
		for (const auto &entry : fs::directory_iterator(usbWorkspace)) {
			std::string entry_name = entry.path().filename().string();
			if (_usbs_process.find(entry_name) == _usbs_process.end()) {
				DriveUtils::delete_local_database(entry_name);
			}
		}
	} catch (const std::filesystem::filesystem_error &fe) {
		logWrite(LogLevel::error, 0, "[Filesystem Error] UpdateUsbProcess", fe.what());
	} catch (std::exception& ec) {
		logWrite(LogLevel::error, 0, "[Exception] UpdateUsbProcess", ec.what());
	}
}

/* FD-8117: a drive with the MDD layout (3 partitions) but no NTFS letter is one Windows did not
   mount -- automount off, partition offline, or a USB storage policy -- not a corrupted one, and
   "Please reflash" there would erase the logs a support package is meant to collect. The UI
   (DriveSimple, AdminCodeController) matches this text, so keep the two in sync. */
static const std::string kDataPartitionNotMountedWarning =
		"MetaDefender Drive data partition is not mounted by Windows. Assign it a drive letter in Disk Management, then refresh";

static bool IsDataPartitionNotMounted(const std::string &dos_drive, const std::string &status, const std::string &partition_count) {
	return status == StatusNotInstalled && dos_drive.empty() && partition_count == "3";
}

std::string ComputeOtpWarning(const std::string &dos_drive, const std::string &serial,
		const std::string &deployment_id, const std::string &version,
		const std::string &status, const std::filesystem::path &temp_path) {
	static const std::string warningMsg = "MetaDefender Drive is corrupted. Please unenroll to reset Centralized Scanning Profile";
	if (status == StatusNotInstalled)
		return "MetaDefender Drive is corrupted. Please reflash";

	std::error_code ec;
	if (!dos_drive.empty() &&
		Utils::CheckOtpDatabase(std::filesystem::path(dos_drive) / DriveUtils::DRIVE_OTP_DATABASE_PATH) == Utils::OtpDbState::Corrupt)
		return warningMsg;

	const bool hasDb = std::filesystem::exists(temp_path, ec);

	const auto settings_path = Utils::DriveRelativePath(dos_drive, fs::path("settings") / "settings.json");
	const bool hasSettings = std::filesystem::exists(settings_path, ec);
	bool hasFlag = false;
	std::string flagValue;
	if (hasSettings && !deployment_id.empty()) {
		auto parsed = Utils::ReadJsonFromFile(settings_path);
		if (parsed.has_value()) {
			const auto &items = parsed->object_items();
			auto it = items.find(deployment_id);
			if (it != items.end()) {
				hasFlag = true;
				flagValue = it->second.string_value();
			}
		}
	}
	const std::string notEnrolledVal = deployment_id.empty() ? "" : Utils::Sha256Hex(deployment_id + Utils::Sha256Hex(deployment_id));
	const std::string enrolledVal = deployment_id.empty() ? "" : Utils::Sha256Hex(deployment_id + Utils::Sha256Hex(serial));

	if (!hasDb) {
		if (!hasSettings)
			return warningMsg;
		if (hasFlag)
			return (flagValue != notEnrolledVal) ? warningMsg : "";
		return Utils::IsNewer(version, OTPDatabase::OLD_DATABASE_MDD_IMAGE, false) ? "" : warningMsg;
	}

	if (!DriveUtils::GetDTKOTPDatabase().IsDatabaseValid(temp_path.string()))
		return warningMsg;

	int total = 0, fakeCount = 0;
	bool hasCol = false;
	{
		OTPDatabase drive_db(temp_path, false);
		hasCol = drive_db.HasDeploymentIdColumn();
		for (auto &a : drive_db.GetDriveEnrollmentInfo(serial)) {
			++total;
			if (a["dtkAdmin"].string_value().empty())
				++fakeCount;
		}
	}
	const int realApprovers = total - fakeCount;
	const bool isOldDb = (!hasCol && total >= 3 && fakeCount >= 2);
	const bool isNewDb = (hasCol && total == 1);
	if (!isOldDb && !isNewDb)
		return warningMsg;

	if (hasFlag && isNewDb) {
		if (flagValue == enrolledVal)
			return (realApprovers != 1) ? warningMsg : "";
		if (flagValue == notEnrolledVal)
			return (realApprovers != 0) ? warningMsg : "";
		return warningMsg;
	}

	if (!Utils::IsNewer(version, OTPDatabase::OLD_DATABASE_MDD_IMAGE, false) || isOldDb)
		return "";
	return warningMsg;
}

void FlashManager::RefreshOtpDrivesIfChanged()
{
	/* FD-8023: the OTP list (otp_drives) is built from the toolkit copy of each drive settings\drive.db3,
	   and that copy is only taken on a USB event. A drive enrolled from Central Management gets
	   drive.db3 rewritten by its own heartbeat while it stays plugged in, so the list kept saying
	   "not enrolled" until the drive was unplugged and plugged again. The Lock screen polls this list,
	   so each poll checks whether the file changed and, if so, takes the copy again and rebuilds.
	   Caller holds _mUsbProcess, so nothing here may wait on a drive for long, and nothing here may
	   write to a drive: the rebuild runs without the write-back, so a copy that could not be taken
	   (the drive is mid-write) never lets an older copy overwrite the newer file on the drive. */
	for (auto &[serial, process] : _usbs_process) {
		if (process.GetStatus()["state"].string_value() == "Flashing") {
			return; // UpdateAvailUsbs stops while a flash runs; leave everything for the next poll
		}
	}
	constexpr int kCopyAttempts = 5; // 200 ms apart: about one second at most per drive
	std::vector<std::pair<std::string, std::string>> taken; // serial, signature of what was copied
	for (auto &[serial, process] : _usbs_process) {
		const auto dos_drive = process.GetUSBInfo()["dos_drive"].string_value();
		if (dos_drive.empty()) {
			continue;
		}
		const auto database_path = Utils::DriveRelativePath(dos_drive, DriveUtils::DRIVE_OTP_DATABASE_PATH);
		const auto signature = otp_db::FileSignature(database_path);
		if (!_otpDbChanges.HasChanged(serial, signature)) {
			continue;
		}
		if (signature == otp_db::kAbsentSignature) {
			/* FD-8023: drive.db3 was deleted while the drive stayed plugged in (Central Management
			   unenrolled it). Nothing to copy: whoever deleted it also removes the toolkit copy
			   (ApplyOtpFromCm), and the rebuild then shows the drive as not enrolled. A copy still here
			   is kept -- it is what a flash restores the drive's OTP from -- and looked at again next poll. */
			std::error_code ec;
			if (!std::filesystem::exists(DriveUtils::get_database_path(serial), ec) && !ec) {
				taken.emplace_back(serial, signature);
			}
			continue;
		}
		if (Utils::CopyOTPDatabase(database_path, DriveUtils::get_database_path(serial), kCopyAttempts)) {
			taken.emplace_back(serial, signature);
		}
		else {
			logWrite(LogLevel::warn, 0, simple_format("[RefreshOtpDrivesIfChanged] [%] could not copy the changed OTP database, will try again", serial), {});
		}
	}
	if (taken.empty()) {
		return;
	}
	logWrite(LogLevel::info, 0, "[RefreshOtpDrivesIfChanged] a drive OTP database changed, rebuilding the OTP list", {});
	UpdateAvailUsbs(false, /*writeBackOtpDb=*/false);
	for (const auto &[serial, signature] : taken) {
		_otpDbChanges.Record(serial, signature);
	}
}

void FlashManager::UpdateAvailUsbs(bool preventMultiAccess, bool writeBackOtpDb)
{
    auto usb_list = g_physicalDrives;
    if (preventMultiAccess) {
        _mUsbProcess.lock();
    }
    for (const auto& usb : usb_list) {
        auto serial = usb["SerialNumber"].string_value();

        if (_usbs_process.count(serial) > 0) {
            auto& process = _usbs_process.at(serial);
            auto usb_info = process.GetUSBInfo().object_items();
            auto dos_drive = usb_info["dos_drive"].string_value();
            auto partition_count = usb_info["partition_count"].string_value();
            auto new_dos_drive = DriveUtils::GetNtfsDriveLetter(LogicalDrive::Instance().GetLogicalDiskInfo(), usb["LogicalDrives"].string_value());
            auto new_partition_count = usb["Partitions"].string_value();
            if (dos_drive != new_dos_drive || partition_count != new_partition_count) {
                process.SetDosDriveForUSB(usb);
            }
        }
        else {
            if (auto [it, inserted] = _usbs_process.try_emplace(serial, MDDrivePhysicalDisk(usb)); inserted) {
                AttachFlashedCallback(it->second, serial);
            }
        }
        auto &proc = _usbs_process.at(serial);
        Utils::WriteDtkStatusOnDrive(proc.GetUSBInfo(), /*running=*/true);
    }
    otp_drives = {};
	for (auto iter = _usbs_process.begin(); iter != _usbs_process.end();iter++) {
		auto serial = iter->first;
		auto &process = iter->second;
		auto usb_status = process.GetStatus().object_items();
		if (usb_status["state"].string_value() == "Flashing") {
			logWrite(LogLevel::info, 0, simple_format("[UpdateAvailUsbs] the flashing is in progress", serial), {});
			if (preventMultiAccess) {
				_mUsbProcess.unlock();
			}
			return;
		}
	}

    for (auto iter = _usbs_process.begin(); iter != _usbs_process.end(); iter++) {
        auto serial = iter->first;
        auto& process = iter->second;
        auto usbGeneralInfo = process.GetUSBInfo().object_items();
        auto dos_drive = usbGeneralInfo["dos_drive"].string_value();
        std::filesystem::path database_path = Utils::DriveRelativePath(dos_drive, DriveUtils::DRIVE_OTP_DATABASE_PATH);
		std::filesystem::path temp_path = DriveUtils::get_database_path(usbGeneralInfo["serial"].string_value());

		std::error_code ec;
        if (!dos_drive.empty() && std::filesystem::exists(temp_path, ec)) {
            /* FD-7254 | a db error here must not escape: this runs on the service main
               thread at startup and an uncaught SQLite exception aborts the process */
            try {
                OTPDatabase drive_otp_databse(temp_path, false);
                auto adminModeRequired = drive_otp_databse.AdminModeRequired(serial);
                auto drvAdmInfo = drive_otp_databse.GetCreatedDrivesInfo(serial);
                json11::Json::array fakeEnrollInfo{};
                if (!adminModeRequired) {
                    // fake db, do not display approverName
                    for (auto fakeInfo : drive_otp_databse.GetDriveEnrollmentInfo(serial)) {
                        fakeEnrollInfo.push_back(json11::Json::object{
                            {"dtkAdmin", fakeInfo["dtkAdmin"].string_value() },
                            {"secretKey", fakeInfo["secretKey"].string_value()},
                            {"approver", ""},
                            {"lastUpdatedTime", fakeInfo["lastUpdatedTime"].string_value()},
                            });
                    }
                }
                if (!drvAdmInfo.empty()) {
                    usbGeneralInfo.insert({
                        { "dtkAdmin" , drvAdmInfo[0]["dtkAdmin"].string_value() },
                        { "enrollInfo" , adminModeRequired ? drive_otp_databse.GetDriveEnrollmentInfo(serial) : fakeEnrollInfo},
                        { "createdTime" , drvAdmInfo[0]["createdTime"].string_value() },
                        });
                }
            }
            catch (const std::exception &e) {
                logWrite(LogLevel::error, 0, simple_format("[OTP][%] failed to read drive OTP database, skipping", serial), e.what());
            }
        }
        auto otpWarning = IsDataPartitionNotMounted(dos_drive, usbGeneralInfo["status"].string_value(), usbGeneralInfo["partition_count"].string_value())
                ? kDataPartitionNotMountedWarning
                : ComputeOtpWarning(dos_drive, serial, usbGeneralInfo["deployment_id"].string_value(), usbGeneralInfo["current_version"].string_value(), usbGeneralInfo["status"].string_value(), temp_path);
        if (!otpWarning.empty())
            usbGeneralInfo["otp_warning"] = otpWarning;
        otp_drives.push_back(usbGeneralInfo);
    }
    // list of unplgged drives recorded in DTK DB
    OTPDatabase& dtk_otp_database = DriveUtils::GetDTKOTPDatabase();
    auto allCreated = dtk_otp_database.GetCreatedDrivesInfo();

    // update DriveAdmin DB table if the inserted drive is not existing in the table
	for (auto iter = _usbs_process.begin(); iter != _usbs_process.end(); iter++) {
        auto serial = iter->first;
        auto& process = iter->second;
        auto usbGeneralInfo = process.GetUSBInfo().object_items();
        auto dos_drive = usbGeneralInfo["dos_drive"].string_value();
        std::filesystem::path database_path = Utils::DriveRelativePath(dos_drive, DriveUtils::DRIVE_OTP_DATABASE_PATH);
		std::filesystem::path temp_path = DriveUtils::get_database_path(usbGeneralInfo["serial"].string_value());

		// if the db existing, this must be an otp db as of now
		if (!dos_drive.empty() && std::filesystem::exists(temp_path)) {
			/* FD-7254 | a db error here must not escape: this runs on the service main
			   thread at startup and an uncaught SQLite exception aborts the process */
			try {
				OTPDatabase drive_otp_databse(temp_path, false);

				auto secretKeys = drive_otp_databse.GetSecretKeys(serial);
				auto drvAdmInfo = drive_otp_databse.GetCreatedDrivesInfo(serial);
				std::string dtkAdmin = trim(Utils::SimpleSpawn("whoami").value());
				std::string timedate = trim(Utils::SimpleSpawn("date /t").value()) + " " + trim(Utils::SimpleSpawn("time /t").value());
				if (!drvAdmInfo.empty()) {
					dtkAdmin = drvAdmInfo[0]["dtkAdmin"].string_value();
					timedate = drvAdmInfo[0]["createdTime"].string_value();
				}
				OTPDatabase &dtk_otp_database = DriveUtils::GetDTKOTPDatabase();
				dtk_otp_database.NewDriveMade(dtkAdmin, secretKeys, timedate, process.GetUSBInfo().object_items());
				auto enrollInfo = drive_otp_databse.GetDriveEnrollmentInfo(serial);
				for (auto enroll : enrollInfo) {
					if (!enroll["approver"].string_value().empty()) {
						dtk_otp_database.NewEnrollment(dtkAdmin, enroll["secretKey"].string_value(), enroll["approver"].string_value(), enroll["lastUpdatedTime"].string_value());
					}
				}
			}
			catch (const std::exception &e) {
				logWrite(LogLevel::error, 0, simple_format("[OTP][%] failed to sync drive OTP database into DTK database, skipping", serial), e.what());
			}
		}
		else if (!dos_drive.empty() && !std::filesystem::exists(database_path)) {
			DriveUtils::GetDTKOTPDatabase().UnEnroll(serial);
		}
        if (writeBackOtpDb) {
            Utils::CopyOTPDatabase(temp_path, database_path);
        }
    }

    // list of unplgged drives recorded in DTK DB
    for (auto& created : allCreated) {
        auto serialFound = false;
        for (auto iter = _usbs_process.begin(); iter != _usbs_process.end();) {
			json11::Json::object usbGeneralInfo = iter->second.GetUSBInfo().object_items();
			std::string dos_drive = usbGeneralInfo["dos_drive"].string_value();
            std::filesystem::path temp_path = DriveUtils::get_database_path(usbGeneralInfo["serial"].string_value());
			bool exist = !dos_drive.empty();
			if (created["serial"].string_value() == iter->first && exist) {
                serialFound = true;
                break;
            }
            iter++;
        }
        if (!serialFound) {
            if (_usbs_process.find(created["serial"].string_value()) != _usbs_process.end())
                continue;
            // this serial drive might contain fake enroll info, modify approve name to ""
            auto this_serial_adminModeRequired = dtk_otp_database.AdminModeRequired(created["serial"].string_value());
            auto this_serial_drvAdmInfo = dtk_otp_database.GetCreatedDrivesInfo(created["serial"].string_value());
            json11::Json::array this_serial_fakeEnrollInfo{};
            if (!this_serial_adminModeRequired) {
                // fake db, do not display approverName
                for (auto this_serial_fakeInfo : dtk_otp_database.GetDriveEnrollmentInfo(created["serial"].string_value())) {
                    this_serial_fakeEnrollInfo.push_back(json11::Json::object{
                        {"dtkAdmin", this_serial_fakeInfo["dtkAdmin"].string_value() },
                        {"secretKey", this_serial_fakeInfo["secretKey"].string_value()},
                        {"approver", ""},
                        {"lastUpdatedTime", this_serial_fakeInfo["lastUpdatedTime"].string_value()},
                        });
                }
            }
            otp_drives.push_back(json11::Json::object{
                {"dtkAdmin", created["dtkAdmin"] },
                {"serial", created["serial"] },
                {"createdTime", created["createdTime"] },
                {"model", created["model"] },
                {"physical_name", created["physical_name"] },
                {"media_type", created["media_type"] },
                {"dos_drive", created["dos_drive"] },
                {"capacity", created["capacity"] },
                {"status", created["status"] },
                {"current_version", created["current_version"] },
                {"interface_type", created["interface_type"] },
                {"partition_count", created["partition_count"] },
                {"licenseStatus", created["licenseStatus"] },
                {"licenseTier", created["licenseTier"] },
                {"enrollInfo", this_serial_adminModeRequired ? dtk_otp_database.GetDriveEnrollmentInfo(created["serial"].string_value()) : this_serial_fakeEnrollInfo },
                });
        }
    }
    if (preventMultiAccess) {
        _mUsbProcess.unlock();
    }
}

json11::Json::object FlashManager::GetEngineUpdaterStatus()
{
    return _engine_updater.GetStatus().object_items();
}

json11::Json::object FlashManager::GetFilesystemEngineInfo()
{
    auto tmp = _enginesInfo;
    return tmp;
}

bool FlashManager::GetDashboardInfo(std::shared_ptr<Response> res, std::shared_ptr<Request> req)
{
    //UpdatePhysicalDevice();
    using namespace json11;
    const auto currentImagePath = "current/mdd-dd.yml";
    // FD-8036: the ribbon asks what the server offers, so it reads the check manifest.
    const auto upgradeImagePath = Upgrade::GetOfferedManifestPath();
    auto notReadyDrives = 0, readyDrives = 0, outdatedDrives = 0, licensedDrives = 0, expiredSoonDrives = 0, expiredDrives = 0, unlicensedDrives = 0;

    auto imageCurrVer = _upgrade.GetDDpkgVersion(currentImagePath);
	auto imageUptoDate = false;
    if (_enginesInfo.empty()) {
        _enginesInfo = EngineManager::GetDownloadedEngineStatus(_engine_updater.GetLinuxEngineFolder());
    }
    auto outdatedEnginesCnt = EngineManager::OutdatedEnginesCount(_engine_updater.GetLinuxEngineFolder(), _enginesInfo);
	std::string imageLatestVer = _upgrade.GetDDpkgVersion(upgradeImagePath);
	if (imageCurrVer.empty() && imageLatestVer.empty()) {
		imageUptoDate = false;
	}
	else if (!imageCurrVer.empty() && !imageLatestVer.empty() && Utils::IsNewer(imageCurrVer, imageLatestVer, true)) {
		imageUptoDate = true;
	} else {
		imageUptoDate = Utils::IsNewer(imageCurrVer, imageLatestVer, false);
	}
	json11::Json::object tmp_log{ { "imageCurrVer", imageCurrVer }, { "imageLatestVer", imageLatestVer }, { "imageUptoDate", imageUptoDate } };
	// logWrite(LogLevel::info, 0, "[GetDashboardInfo]", tmp_log);
    //auto toolkitVersionInfo = ToolkitUpgrade::CheckToolkitUpdate();
    auto toolkitVersionInfo = g_cachedToolkitInfo.object_items();
    if (!fs::exists("toolkit-upgrade/MetaDefenderDriveToolkit.yml")) {
        toolkitVersionInfo["new_version"] = "";
        toolkitVersionInfo["isAvailable"] = false;
    }
    for (auto iter = _usbs_process.begin(); iter != _usbs_process.end(); iter++) {
        auto& process = iter->second;
        auto driveInfo = process.GetUSBInfo();
        auto driveLicense = process.GetLicenseStatus()["status"].string_value();
        auto driveStatus = driveInfo["status"].string_value();
        auto driveVersion = driveInfo["current_version"].string_value();
        if (driveStatus == ::StatusNotInstalled)
            notReadyDrives += 1;
        else {
            readyDrives += 1;
            if (Utils::IsNewer(imageCurrVer, driveVersion, false))
                outdatedDrives += 1;
        }

        if (driveLicense == ::StatusLicensed)
            licensedDrives += 1;
        else if (driveLicense == ::StatusExpiredSoon)
            expiredSoonDrives += 1;
        else if (driveLicense == ::StatusExpiredLicensed)
            expiredDrives += 1;
        else if (driveLicense == ::StatusUnlicensed)
            unlicensedDrives += 1;
    }

	std::string title = "You are up to date";
	std::string content = "You are currently using the latest update version";
	if (!imageUptoDate) {
		title = "MetaDefender Drive image available";
		if (imageCurrVer.empty() && imageLatestVer.empty()) {
			content = "No local image available";
		}
        else if (!imageLatestVer.empty()) {
			content = simple_format("Version % is now available for download", imageLatestVer);
        }
		else if (!imageCurrVer.empty()) {
			content = simple_format("You are using % Drives version", imageCurrVer);
		}
		else {
			content = "Cannot get the new image. Please check your connection";
		}
	}

    Json::object dashboardInfo = Json::object{
        {"drives", Json::object{
            {"ready", readyDrives},
            {"not_ready", notReadyDrives},
            {"outdated", outdatedDrives}}},
        {"license", Json::object{
            {"licensed", licensedDrives},
            {"expired_soon", expiredSoonDrives},
            {"expired", expiredDrives},
            {"unlicensed", unlicensedDrives}}},
        {"engines", Json::object{
            {"up_to_date", 0},
            {"outdated", outdatedEnginesCnt }}},
        {"drive_image", Json::object{
            {"up_to_date", imageUptoDate},
			{"title", title},
			{"content", content},
            {"current_version", imageCurrVer},
            {"latest_version", imageLatestVer}}},
        {"toolkit", Json::object{
            {"up_to_date", !toolkitVersionInfo["isAvailable"].bool_value()},
            {"current_version", toolkitVersionInfo["current_version"].string_value()},
            {"latest_version", toolkitVersionInfo["new_version"].string_value()}}}
    };
    res->write(json11::Json(dashboardInfo).dump(), JsonHeader());
    return true;
}

bool FlashManager::GetAllUSBInfo(std::shared_ptr<Response> res, std::shared_ptr<Request> req)
{
	try{
		std::string queryStatus;
		constexpr std::array<const char *, 1> queryStr{ "status" };
		auto query_strings = req->parse_query_string();
		auto it = query_strings.find(queryStr.at(0));
		if (it != query_strings.end()) {
			queryStatus = it->second;
		}
		std::lock_guard<std::mutex> lock(_mUsbProcess);
		json11::Json::array allDriveInfo;
		for (auto iter = _usbs_process.begin(); iter != _usbs_process.end(); ++iter) {
			auto serial = iter->first;
			auto &process = iter->second;
			auto usbGeneralInfo = process.GetUSBInfo().object_items();
			std::string status = usbGeneralInfo["status"].string_value();
			if (!queryStatus.empty() && status == StatusNotInstalled) {
				continue;
			}

			auto licenseInfo = process.GetLicenseStatus();
			usbGeneralInfo.insert({ { "license_status", licenseInfo["display_status"].string_value() },
					{ "license_tier", licenseInfo["tier"].string_value() } });
			if (g_no_ui) {
				usbGeneralInfo["flow"] = webconsole::GetFlow();
				usbGeneralInfo["features"] = mediapassport::GetFeatures();
				usbGeneralInfo["isReady"] = !webconsole::IsInSession();
			}
			allDriveInfo.push_back(usbGeneralInfo);
		}

		json11::Json::array requestedDriveInfo;
		auto shouldInclude = [queryStatus](const json11::Json &object) -> bool {
			return (queryStatus.empty() || (s2lower(object["status"].string_value().c_str()).find(queryStatus) != std::string::npos));
		};
		std::copy_if(allDriveInfo.begin(), allDriveInfo.end(), std::back_inserter(requestedDriveInfo), shouldInclude);

		if (queryStatus == "securing") {
			RefreshOtpDrivesIfChanged();
			allDriveInfo = otp_drives;
		}
		// logWrite(LogLevel::info, 0, "[GetAllUSBInfo] response body", allDriveInfo);
		res->write(json11::Json(allDriveInfo).dump(), JsonHeader());
		return true;
	} catch (const std::exception &ec) {
		auto error_msg = std::string(ec.what());
		logWrite(LogLevel::error, 0, "[GetAllUSBInfo] exception", error_msg);
		res->write(StatusCode::server_error_internal_server_error, JSError(error_msg), JsonHeader());
		return false;
	}
}

bool FlashManager::FlashAllUSB(std::shared_ptr<Response> res, std::shared_ptr<Request> req)
{
	try {
		_selectedDrivesSerial.clear(); //should protect with mutex
		auto uiSelectedDrives = Utils::ParseJson(req->content.string()).value()["selected_drives"].array_items();
		for (const auto &element : uiSelectedDrives) {
			if (_usbs_process.find(element.string_value()) != _usbs_process.end())
				_selectedDrivesSerial.emplace(element.string_value());
		}
		if (_selectedDrivesSerial.empty()) {
			res->write(SimpleWeb::StatusCode::client_error_not_found, JSError("invalid selected drives id"), JsonHeader());
			return false;
		}

		json11::Json::array response;
		for (const auto &serial : _selectedDrivesSerial) {

			auto capacity = _usbs_process.at(serial).GetUSBInfo()["capacity"].number_value();

			if (capacity <= 118111600640) { /* 110G = 110x2^30 */
				auto flash = std::make_unique<DDFlash>(DDFlash::IMAGE_PATH);
				flash->SetTotalImageBytes(Utils::GetDirectoryTotalSize(DDFlash::IMAGE_PATH) + 512 * 1024);
				auto result = _usbs_process.at(serial).FlashImage(std::move(flash)).object_items();
				result["serial"] = serial;
				response.push_back(result);
			}
			else{/* SCSI */
				auto flash = std::make_unique<DDFlashLCD>(DDFlash::IMAGE_PATH);
				flash->SetTotalImageBytes(Utils::GetDirectoryTotalSize(DDFlash::IMAGE_PATH) + 512 * 1024);
				auto result = _usbs_process.at(serial).FlashImage(std::move(flash)).object_items();
				result["serial"] = serial;
				response.push_back(result);
			}
		}
		res->write(json11::Json(response).dump(), JsonHeader());
		return true;

	} catch (const std::exception &ex) {
		logError(ex.what(), 0);
		res->write(SimpleWeb::StatusCode::server_error_internal_server_error, JSError(ex.what()), JsonHeader());
	}
    return false;
}

void FlashManager::remapping_serial(std::vector<std::string>& uiSelectedDrives) {
	json11::Json::array usb_list = DriveUtils::GetBriefDriveInfo();

	for (size_t i = 0; i < uiSelectedDrives.size(); ++i) {
		auto &drive = uiSelectedDrives[i];
		if (drive.empty())
			continue;

		for (const auto &usb : usb_list) {
			std::string pnp_device_id = usb["PNPDeviceID"].string_value();
			if (pnp_device_id.find(drive) != std::string::npos) {
				drive = usb["SerialNumber"].string_value();
				break; // Found match, stop inner loop
			}
		}
	}
}
bool FlashManager::IsMDDriveImpl(const std::string &vendor, const std::string &serial) {
	return DriveUtils::IsValidUSBVendor(vendor);
}
bool FlashManager::SendReportHandler(std::shared_ptr<Response> res, std::shared_ptr<Request> req) {
	try{
		std::set<std::string> _selectedDrivesSerial_send_report;
		auto uiSelectedDrives_json_array = Utils::ParseJson(req->content.string()).value()["selected_drives"].array_items();
		logWrite(LogLevel::info, 0, "[SendReport] api", uiSelectedDrives_json_array);
		std::vector<std::string> uiSelectedDrives;
		for (const auto &item : uiSelectedDrives_json_array) {
			uiSelectedDrives.push_back(item.string_value());
		}
		remapping_serial(uiSelectedDrives);

		for (const auto &element : uiSelectedDrives) {
			if (_usbs_process.find(element) != _usbs_process.end())
				_selectedDrivesSerial_send_report.emplace(element);
		}

		auto result = SendReport(_selectedDrivesSerial_send_report);
		res->write(static_cast<SimpleWeb::StatusCode>(result["code"].int_value()), result["response"].dump(), JsonHeader());
		return result["bool"].bool_value();

	} catch (std::exception& ec){
		auto error = ec.what();
		logWrite(LogLevel::error, 0, "[SendReport] exception", error);
		res->write(SimpleWeb::StatusCode::server_error_internal_server_error, json11::Json(error).dump(), JsonHeader());
		return false;
	}
}

json11::Json FlashManager::SendReport(const std::set<std::string> &serials) {
	json11::Json::object result;
	if (serials.empty()) {
		logWrite(LogLevel::error, 0, "[SendReport] invalid/empty selected drives id for sending report", {});
		result["response"] = json11::JsonParse(JSError("invalid/empty selected drives id for sending report"));
		result["code"] = static_cast<int>(SimpleWeb::StatusCode::client_error_not_found);
		result["bool"] = false;
		return result;
	}

	json11::Json::array response;
	for (const auto &serial : serials) {
		auto iresult = _usbs_process.at(serial).SendReport().object_items();
		iresult["serial"] = serial;
		response.push_back(iresult);
		if (!iresult["error"].is_null()) {
			logWrite(LogLevel::error, 0, "[SendReport] client_error_bad_request", response);
			result["response"] = json11::Json(response);
			result["code"] = static_cast<int>(SimpleWeb::StatusCode::client_error_bad_request);
			result["bool"] = false;
			return result;
		}
	}
	logWrite(LogLevel::info, 0, "[SendReport] response", response);
	result["response"] = json11::Json(response);
	result["code"] = static_cast<int>(SimpleWeb::StatusCode::success_ok);
	result["bool"] = true;
	return result;
}

void FlashManager::AttachFlashedCallback(USBProcess &process, const std::string &serial) {
	/* FD-8142: a flash leaves the drive at a new version with its heartbeat stopped. When it finishes
	 * successfully, run the same CM check a newly plugged drive gets: it publishes the new vPack when CM
	 * still holds the old version, and starts the heartbeat again. */
	process.SetFlashedCallback([this, serial]() {
		ScheduleTask([this, serial]() {
			RunAutoCMTasksAfterFlash(serial);
		});
	});
}

FlashManager::DriveClaim FlashManager::ClaimDrive(const std::string &serial, bool preempt, bool wantInfo) {
	for (;;) {
		drive_op::Registry::Ticket inFlight;
		{
			std::lock_guard<std::mutex> lock(_mUsbProcess);
			auto it = _usbs_process.find(serial);
			if (it == _usbs_process.end()) {
				return {}; // Gone
			}
			if (auto operation = _driveOps.TryBegin(serial)) {
				DriveClaim claim;
				claim.status = DriveClaim::Status::Acquired;
				claim.usb = &it->second; // stays valid: an eject waits for the operation before destroying it
				if (wantInfo) {
					claim.info = claim.usb->GetUSBInfo().object_items();
				}
				claim.operation = std::move(operation);
				return claim;
			}
			if (!preempt) {
				DriveClaim busy;
				busy.status = DriveClaim::Status::Busy;
				return busy;
			}
			inFlight = _driveOps.RequestCancel(serial);
			it->second.StopSendReport(); // FD-6501: abort an in-flight bulk send, so the wait below is ~1 s and not a full upload
		}
		// Waited for outside _mUsbProcess. The drive is then claimed again in the next round, because another
		// task may have taken it in the meantime.
		_driveOps.WaitReleased(inFlight);
	}
}

void FlashManager::RunAutoCMTasksAfterFlash(std::string serial) {
	/* RunAutoCMTasksImpl returns at once when another CM task already holds the drive (the new-drive task a
	 * re-enumeration after the flash queued, say). That task may have read the drive before the flash was
	 * finished, so dropping this one would lose the check. Wait for the guard to clear -- at most about 30 s
	 * -- then run; when the first task did see the finished drive, this one finds CM up to date and does nothing. */
	for (int waited = 0; waited < 30; ++waited) {
		{
			std::lock_guard<std::mutex> lock(_mUsbProcess);
			if (_usbs_process.find(serial) == _usbs_process.end()) {
				return; // the drive is gone
			}
			if (!_driveOps.Busy(serial)) {
				break;
			}
		}
		std::this_thread::sleep_for(std::chrono::seconds(1));
	}
	RunAutoCMTasksImpl(serial);
}

void FlashManager::RunAutoCMTasksImpl(std::string serial) {
	// FD-8142: claimed under _mUsbProcess (see ClaimDrive), so a concurrent eject waits for us or has already removed
	// the drive. Nothing is done when another operation already holds this drive, so its work is neither stomped
	// nor doubled.
	auto claim = ClaimDrive(serial, /*preempt=*/false);
	if (!claim) {
		return; // the drive was removed before this task ran, or an operation is already in flight for it
	}
	USBProcess *usb = claim.usb;
	auto &operation = claim.operation;

	// Long-running USBProcess work runs WITHOUT _mUsbProcess. operation.Cancelled() lets an eject, or the UI's
	// enrollment, interrupt us between steps; the enrollment check is a fresh Online probe.
	try {
		if (operation.Cancelled()) {
			// eject in progress; fall through to cleanup
		} else if (!usb->IsDriveEnrolledCM(ProcessReport::CheckEnroll_t::Online).first) {
			logWrite(LogLevel::info, 0, simple_format("[RunAutoCMTasksImpl] drive with serial % is not enrolled in CM, skip syncing setting & sending report", serial), {});
		} else {
			/* FD-8142: a drive that was flashed or upgraded since CM last heard its version gets its settings,
			 * hash list and vPack published again -- the heartbeat only ever pulls from CM, so nothing else
			 * would. Before the report and the heartbeat, so what they send and sync is the new vPack's.
			 * A failure leaves the drive registered as it was; the next plug tries again. */
			if (!operation.Cancelled()) {
				// Its own try: it stops the heartbeat, and the start below is reached on every path through here --
				// an exception out of the publish must not leave the drive without one until it is replugged.
				try {
					const auto reconnect = usb->ReconnectCmAfterUpgrade(operation.CancelFlag());
					using Outcome = ProcessReport::ReconnectResult::Outcome;
					if (reconnect.outcome == Outcome::Reconnected) {
						logWrite(LogLevel::info, 0, simple_format("[RunAutoCMTasksImpl] drive with serial % was upgraded; CM now holds its new settings and vPack", serial), {});
					} else if (reconnect.outcome == Outcome::Failed) {
						logWrite(LogLevel::error, 0, simple_format("[RunAutoCMTasksImpl] drive with serial % was upgraded but publishing it to CM failed: %", serial, reconnect.detail), {});
					}
				} catch (const std::exception &ex) {
					logWrite(LogLevel::error, 0, simple_format("[RunAutoCMTasksImpl] publishing drive % to CM threw", serial), ex.what());
				}
			}
			if (!operation.Cancelled()) {
				auto status = usb->SendReportStatus();
				const bool finished = status["finish"].bool_value();
				const bool hasError = !status["error"].string_value().empty();
				if (!finished || (finished && hasError)) {
					logWrite(LogLevel::info, 0, simple_format("[RunAutoCMTasksImpl] auto sending report for drive with serial %", serial), status);
					usb->SendReport();
				}
			}
			if (!operation.Cancelled()) {
				logWrite(LogLevel::info, 0, simple_format("[RunAutoCMTasksImpl] auto syncing settings for drive with serial %", serial), {});
				usb->StartSyncSettingsCM();
			}
		}
	} catch (const std::exception &ec) {
		logWrite(LogLevel::error, 0, simple_format("[RunAutoCMTasksImpl] exception for drive %", serial), ec.what());
	}

	// `claim` releases the drive as it goes out of scope; that is what wakes an eject or a Confirm waiting for it.
}

void FlashManager::PushLicenseImpl(std::string serial) {
	// Same handshake as RunAutoCMTasksImpl (FD-6683): the drive is claimed under _mUsbProcess so a concurrent eject
	// waits for us instead of destroying the USBProcess mid-push; the network work then runs without that lock.
	auto claim = ClaimDrive(serial, /*preempt=*/false);
	if (claim.status == DriveClaim::Status::Gone) {
		return; // drive removed before this task ran
	}
	if (!claim) {
		logWrite(LogLevel::warn, 0, simple_format("[PushLicenseImpl] another CM operation is in flight for drive %, skipping license push", serial), {});
		return;
	}

	try {
		std::string pushLicenseError;
		if (!claim.operation.Cancelled() && !claim.usb->PushLicenseIfEnrolled(pushLicenseError)) {
			logWrite(LogLevel::error, 0, "[PushLicenseImpl] Failed to push activated license to Central Management",
					json11::Json::object({ { "serial", serial }, { "error", pushLicenseError } }));
		}
	} catch (const std::exception &ec) {
		logWrite(LogLevel::error, 0, simple_format("[PushLicenseImpl] exception for drive %", serial), ec.what());
	}
}

void FlashManager::RunAutoCMTasks() {
	// Snapshot the serials under the lock; the per-drive network calls (enrollment check,
	// settings sync, report send) then run WITHOUT holding _mUsbProcess so eject/UI/device-update
	// threads are never blocked during an HTTP request. A drive claim (FD-6683, ClaimDrive) keeps each
	// USBProcess alive for the duration so a concurrent eject cannot free it underneath us.
	std::vector<std::string> serials;
	try {
		std::lock_guard<std::mutex> lock(_mUsbProcess);
		serials.reserve(_usbs_process.size());
		for (const auto &[serial, usb] : _usbs_process) {
			serials.push_back(serial);
		}
	} catch (const std::exception &ec) {
		logWrite(LogLevel::error, 0, "[RunAutoCMTasks] failed to list drives", ec.what());
		return;
	}

	std::vector<std::future<void>> futures;
	futures.reserve(serials.size());
	for (const auto &serial : serials) {
		futures.push_back(std::async(std::launch::async, [this, serial]() {
			RunAutoCMTasksImpl(serial);
		}));
	}

	// Join all tasks so no work outlives this call (no detached threads capturing `this`).
	for (auto &f : futures) {
		try {
			if (f.valid()) {
				f.get();
			}
		} catch (const std::exception &ec) {
			logWrite(LogLevel::error, 0, "[RunAutoCMTasks] task exception", ec.what());
		}
	}
}

bool FlashManager::DriveVerify(const std::string &vendor, const std::string &serial) {
	return IsMDDriveImpl(vendor, serial);
}

bool FlashManager::GetPhysicalDriveInfo(const std::string &serial, json11::Json::object &drive_info) {
	std::lock_guard<std::mutex> lock(_mUsbProcess);
	try {
		drive_info = _usbs_process.at(serial).GetUSBInfo().object_items();
		return true;
	}
	catch (...) {
		logWrite(LogLevel::error, 0, simple_format("[GetPhysicalDriveInfo] Failed to get drive info for serial %", serial), {});
	}
	return false;
}

// Function to parse comma-separated values
std::vector<std::string> parse_csv(const std::string& input) {
    std::vector<std::string> result;
    std::stringstream ss(input);
    std::string token;

    while (std::getline(ss, token, ',')) {
        result.push_back(token);
    }

    return result;
}

bool FlashManager::SendReportStatusHandler(std::shared_ptr<Response> res, std::shared_ptr<Request> req) {
	try{

		json11::Json::array status;
		for (auto &[serial, usb] : _usbs_process) {
			auto result = _usbs_process.at(serial).SendReportStatus().object_items();
			result["serial"] = serial;
			status.push_back(result);
		}
		//logWrite(LogLevel::debug, 0, "[SendReportStatus] status", status);

		int processed = 0;
		int total = 0;
		json11::Json::object response;
		response["running"] = false;
		for (auto &item : status) {
			// Set processed and total count
			processed += item["processed"].int_value();
			total += item["total"].int_value();
			// Set error
			if (!item["error"].is_null()) {
				auto error = item["error"].string_value();
				// Do not mark these errors as error
				if (!error.empty()) {
					response["error"] = item["error"].string_value();
				}
			}
			// Set running
			if (!response["running"].bool_value() && !item["finish"].bool_value() && item["percent"].int_value() > 0) {
				response["running"] = true;
			}
		}

		response["processed"] = processed;
		response["total"] = total;
		// logWrite(LogLevel::info, 0, "[SendReportStatus] response", response);
		res->write(json11::Json(response).dump(), JsonHeader());

		return true;
	} catch (std::exception& ec){
		auto error = ec.what();
		logWrite(LogLevel::error, 0, "[SendReportStatus] exception", error);
		res->write(SimpleWeb::StatusCode::server_error_internal_server_error, JSError(error), JsonHeader());
		return false;
	}
}

bool FlashManager::IsMDDrive(std::shared_ptr<Response> res, std::shared_ptr<Request> req) {
	try {
		auto request = Utils::ParseJson(req->content.string()).value().object_items();
		logWrite(LogLevel::info, 0, "[IsMDDrive] api", request);
		const std::string type = request["type"].string_value();
		if (type != "is_supported_product") {
			logWrite(LogLevel::error, 0, "[IsMDDrive] Session error", {});
			res->write(SimpleWeb::StatusCode::client_error_bad_request, JSError("Session error"), JsonHeader());
			return false;
		}
		auto usb_info = request["payload"]["usb_info"].object_items();
		const std::string vendor_id = usb_info["vendor_id"].string_value();
		const std::string serial_number = usb_info["serial_number"].string_value(); // use later
		const bool is_valid = IsMDDriveImpl(vendor_id, serial_number);
		json11::Json payload = json11::Json::object{
			{ "valid", is_valid }
		};

		json11::Json response = json11::Json::object{
			{ "type", "detect_product" },
			{ "payload", payload }
		};

		logWrite(LogLevel::error, 0, "[IsMDDrive]", response);
		res->write(response.dump(), JsonHeader());
		return true;
	} catch (std::exception &ec) {
		auto error = ec.what();
		logWrite(LogLevel::error, 0, "[IsMDDrive] exception", error);
		res->write(SimpleWeb::StatusCode::server_error_internal_server_error, JSError(error), JsonHeader());
		return false;
	}
}


bool FlashManager::VerifySmartTouch(std::string detected_drive) {
	try {
		/* [1] load public key */
		auto public_key = OpenSSLPublicKey::GetSMCPublicKey();
		/* [2] get the session ID from smc*/
		auto session_id_path = detected_drive + ".OPSWAT\\.SESSION_ID";
		if (!fs::exists(session_id_path)) {
			logError(simple_format("[VerifySmartTouch] Failed to open session file: %",session_id_path), 0);
			return false;
		}
		/* [3] calculate the hash message from key and session id*/
		const std::vector<uint8_t> smc_public_key(public_key.begin(), public_key.end());
		const std::vector<uint8_t> session_id = Utils::readFileToVector(session_id_path);
		vector<uint8_t> hash_msg = Encryption::GenerateHmacSha256(smc_public_key, session_id);
		/* [4] write the hash message to smc path*/
		auto smc_token_path = detected_drive + ".OPSWAT\\.TOKEN";
		std::ofstream outFile(smc_token_path, std::ios::binary);
		outFile << std::hex;
		if (outFile) {
			for (uint8_t byte : hash_msg) {
				outFile << static_cast<int>(byte);
			}
				outFile.close();
			/* FD-7665: SMC reads this token back to complete the handshake. On an RMB=0 drive an
			   unflushed write is not visible to SMC's reader for as long as Windows holds it in
			   the volume cache, so the handshake can fail against a token we believe we wrote.
			   Report that as a failed verification rather than logging "Verify SMC successfully"
			   over a token that may not be there -- the caller can retry, which it cannot do if we
			   claim success. */
			if (!Utils::FlushDriveVolume(detected_drive, "verify-smart-touch-token")) {
				logError(simple_format("[VerifySmartTouch] wrote % but could not confirm it reached the drive", smc_token_path), 0);
				return false;
			}
		} else {
			logError(simple_format("[VerifySmartTouch] Failed to open file: %", smc_token_path), 0);
			return false;
		}
		logError("Verify SMC successfully", 0);
		return true;
	} catch (std::exception &ec) {
		logError("[VerifySmartTouch] exception: " + std::string(ec.what()), 0);
		return false;
	}
}


bool FlashManager::EjectUSB(std::shared_ptr<Response> res, std::shared_ptr<Request> req)
{
	try {
		auto jsonBody = Utils::ParseJson(req->content.string()).value();

		std::string usb_serial_number = jsonBody["selected_drive"].string_value();
		auto iter = std::find_if(_usbs_process.cbegin(), _usbs_process.cend(), [usb_serial_number](const auto& ele)->bool {
			return (ele.first == usb_serial_number);
		});

		bool result = false;
		std::string dos_drive = "";
		if (iter != _usbs_process.cend()) {
			json11::Json::object usb_obj = iter->second.GetUSBInfo().object_items();
			dos_drive = usb_obj["dos_drive"].string_value();
			result = DriveUtils::EjectDrive(usb_obj["physical_name"].string_value());
		}
		else {
			logError(simple_format("Drive serial not found %", usb_serial_number), 0);
		}
		res->write(StatusCode::success_ok, json11::Json(json11::Json::object{
			{"success", result},
			{"dos_drive", dos_drive },
			}).dump(), JsonHeader());
		return true;
	}
	catch (std::exception& ec) {
		logError(ec.what(), 0);
		res->write(StatusCode::success_ok, json11::Json(json11::Json::object{ {"success", false} }).dump(), JsonHeader());
		return false;
	}

	res->write(StatusCode::success_ok, json11::Json(json11::Json::object{ {"success", false} }).dump(), JsonHeader());

	return true;
}

bool FlashManager::PreConfig(std::shared_ptr<Response> res, std::shared_ptr<Request> req) {
    auto request_payload = Utils::ParseJson(req->content.string()).value();
    auto central_mgmt = request_payload["central_mgmt"].object_items();

	RegistryData::Singleton().Save(RegistryData::LAST_CONFIG_OCM, Utils::Base64_encode(json11::Json(central_mgmt).dump()));

    auto drive_selected = request_payload["drive_selected"].array_items();
    if (central_mgmt.empty() || drive_selected.empty()) {
        res->write(SimpleWeb::StatusCode::client_error_not_found, JSError("invalid request data"), JsonHeader());
        return false;
    }
    json11::Json::array response;
	std::vector<std::future<json11::Json::object>> futures;
    for (const auto& drive : drive_selected) {
        auto drive_obj = drive.object_items();
        auto serial = drive_obj["serial"].string_value();
		{
			std::unique_lock<std::mutex> lk(_mUsbProcess);
			if (_usbs_process.count(serial) == 0)
				continue;
		}
		futures.push_back(std::async(std::launch::async, [this, &central_mgmt, serial] {
			// FD-6683: the drive is claimed under _mUsbProcess, so a concurrent eject either sees this operation and
			// waits for it, or has already removed the drive (reported below). FD-8142: an operation already in
			// flight -- the check after a flash, a report send -- is asked to stop and awaited without _mUsbProcess.
			auto claim = ClaimDrive(serial, /*preempt=*/true, /*wantInfo=*/true);
			if (!claim) {
				logWrite(LogLevel::error, 0, simple_format("[PreConfig] Drive % was removed before enrollment", serial), {});
				auto removed = cm_enroll::EnrollDriveResult::Failure("Drive was removed", std::string{}, std::string{}).ToJson();
				removed["serial"] = serial;
				return removed;
			}
			const auto mdd_version = claim.info["current_version"].string_value();
			const auto dos_drive = claim.info["dos_drive"].string_value();

			json11::Json::object result;
			try {
				result = claim.usb->FusionPreConfig(central_mgmt, claim.operation.CancelFlag()).object_items();
			} catch (const std::exception &e) {
				logWrite(LogLevel::error, 0, simple_format("[PreConfig] FusionPreConfig serial % failed", serial), e.what());
				result = cm_enroll::EnrollDriveResult::Failure("Unexpected error", mdd_version, dos_drive).ToJson();
			}
			// FD-6683: the UI keys drive rows by serial; EnrollDrive's result omits it, so the
			// success path would otherwise be unmatched. Ensure it is present on every path.
			result["serial"] = serial;
			return result; // `claim` releases the drive here, which wakes an eject that was waiting for it
		}));
    }

	for (auto &future : futures) {
		try {
			if (future.valid()) {
				auto result = future.get();
				response.push_back(result);
			}
		} catch (const std::exception &e) {
			logWrite(LogLevel::error, 0, "[PreConfig] exception in future", e.what());
		}
	}

    res->write(json11::Json(response).dump(), JsonHeader());
    return true;
}

/* FD-7506: user's answer to the "backup incomplete — continue?" prompt shown while a flash
   is paused in the "Backup incomplete" state. Body: {"serial": "...", "proceed": true|false}. */
bool FlashManager::FlashBackupDecision(std::shared_ptr<Response> res, std::shared_ptr<Request> req)
{
	try {
		auto body = Utils::ParseJson(req->content.string()).value();
		auto serial = body["serial"].string_value();
		auto proceed = body["proceed"].bool_value();
		logWrite(LogLevel::info, 0, simple_format("[FlashBackupDecision][%] proceed=%", serial, proceed), {});
		std::lock_guard<std::mutex> lock(_mUsbProcess);
		auto it = _usbs_process.find(serial);
		if (it == _usbs_process.end()) {
			res->write(StatusCode::client_error_not_found, JSError("invalid selected drive id"), JsonHeader());
			return false;
		}
		auto result = it->second.SetFlashBackupDecision(proceed).object_items();
		result["serial"] = serial;
		if (!result["error"].is_null()) {
			res->write(StatusCode::client_error_bad_request, json11::Json(result).dump(), JsonHeader());
			return false;
		}
		res->write(json11::Json(result).dump(), JsonHeader());
		return true;
	} catch (const std::exception &ec) {
		auto error_msg = std::string(ec.what());
		logWrite(LogLevel::error, 0, "[FlashBackupDecision] exception", error_msg);
		res->write(StatusCode::server_error_internal_server_error, JSError(error_msg), JsonHeader());
		return false;
	}
}

bool FlashManager::GetFlashStatusAllUSB(std::shared_ptr<Response> res, std::shared_ptr<Request> req)
{
    try{
		json11::Json::array infos;
		if (_usbs_process.empty()) {
			auto fakeData = json11::Json::object{
				{ "model", "" },
				{ "physical_name", "" },
				{ "media_type", "" },
				{ "dos_drive", "" },
				{ "serial", "" },
				{ "capacity", "" },
				{ "status", "Unknown" },
				{ "current_version", "" },
				{ "flashing", json11::Json::object{ { "bytes_written", 0 }, { "percent", 0 }, { "state", "Unknown" }, { "total_bytes", 0 } } }
			};
			//res->write(StatusCode::client_error_not_found, json11::Json(fakeData).dump(), JsonHeader());
			res->write(StatusCode::client_error_not_found, JSError("No valid drives found"), JsonHeader());
			return false;
		}
		std::lock_guard<std::mutex> lock(_mUsbProcess);
		for (const auto &serial : _selectedDrivesSerial) {
			if (_usbs_process.count(serial) <= 0)
				continue;
			auto basicInfo = _usbs_process.at(serial).GetUSBInfo().object_items();
			basicInfo.insert({ "flashing", _usbs_process.at(serial).GetStatus() });
			auto status = _usbs_process.at(serial).GetStatus().object_items();
			logWrite(LogLevel::info, 0, "[GetFlashStatusAllUSB]: ", status["state"].string_value());
			if (status["state"].string_value() == "Flashed successfully") {
				UpdateAvailUsbs(false);
			}
			infos.push_back(basicInfo);
		}
		logWrite(LogLevel::info, 0, "[GetFlashStatusAllUSB] response body", infos);
		res->write(json11::Json(infos).dump(), JsonHeader());
		return true;
	} catch (const std::exception& ec) {
		auto error_msg = std::string(ec.what());
		logWrite(LogLevel::error, 0, "[GetFlashStatusAllUSB] exception", error_msg);
		res->write(StatusCode::server_error_internal_server_error, JSError(error_msg), JsonHeader());
		return false;
	}
}

bool FlashManager::ActivateLicense(std::shared_ptr<Response> res, std::shared_ptr<Request> req)
{
    std::string currentSerial;
    try {
        auto jsonBody = Utils::ParseJson(req->content.string()).value();
        auto serials = jsonBody["selected_drives"].array_items();
        auto key = jsonBody["key"].string_value();
        json11::Json::array retVal;
        for (const auto& serial : serials) {
            currentSerial = serial.string_value();
            auto usb_iter = _usbs_process.find(serial.string_value());
            if (usb_iter == _usbs_process.end()) {
				retVal.push_back(json11::Json::object{ { "serial", serial.string_value() }, { "status", "License failed to activate" }, { "failed_activate_detail_reason", "No USB found" } });
                continue;
            }
            auto [success, output] = usb_iter->second.Activate(key);
            if (!success) {
				auto message = output["response_body"]["error"].string_value();
				retVal.push_back(json11::Json::object{ { "serial", serial.string_value() }, { "status", "License failed to activate" }, { "failed_activate_detail_reason", message } });
            }
            else {
                retVal.push_back(json11::Json::object{ {"serial", serial.string_value()} , {"status", "License Copied Successfully"}});
                auto license_status = usb_iter->second.GetLicenseStatus();
                auto& process = usb_iter->second;
                auto usbGeneralInfo = process.GetUSBInfo().object_items();
				auto dos_drive = usbGeneralInfo["dos_drive"].string_value();
				std::filesystem::path database_path = Utils::DriveRelativePath(dos_drive, DriveUtils::DRIVE_OTP_DATABASE_PATH);
				if (!database_path.empty() && std::filesystem::exists(database_path)) {
					OTPDatabase drive_otp_databse(database_path, false);
                    if (drive_otp_databse.UpdateLicense(currentSerial, license_status["tier"].string_value(), license_status["status"].string_value())) {
                        OTPDatabase& dtk_otp_database = DriveUtils::GetDTKOTPDatabase();
                        dtk_otp_database.UpdateLicense(currentSerial, license_status["tier"].string_value(), license_status["status"].string_value());
                    }
                }
                // FD-6888: best-effort -- the license is already activated locally at
                // this point regardless of whether CM can be told about it, so a push
                // failure here must not turn this drive's activation into a reported failure.
                // FD-7673: and because it is best-effort, it must not delay the response
                // either -- the enrollment check alone can take seconds on this drive.
                std::thread(&FlashManager::PushLicenseImpl, this, currentSerial).detach();
            }
        }
        res->write(StatusCode::success_ok, json11::Json(retVal).dump(), JsonHeader());
        return true;
    }
    catch (std::exception& ec) {
        json11::Json::array retVal;
        retVal.push_back(json11::Json::object{ {"serial", currentSerial} , {"status" , simple_format("License failed to activate: %",ec.what())} });
        logError(ec.what(), 0);
        res->write(StatusCode::server_error_internal_server_error, json11::Json(retVal).dump(), JsonHeader());
        return false;
    }
}

bool FlashManager::GetFilesystemEngineStatus(std::shared_ptr<Response> res, std::shared_ptr<Request> req)
{
    try {
        auto linux_engines_info = EngineManager::GetDownloadedEngineStatus(_engine_updater.GetLinuxEngineFolder());
        auto windows_engines_info = EngineManager::GetDownloadedEngineStatus(_engine_updater.GetWindowsAvDatabaseFolder());
		_enginesInfo.clear();
		_enginesInfo.insert(linux_engines_info.begin(), linux_engines_info.end());
		_enginesInfo.insert(windows_engines_info.begin(), windows_engines_info.end());
		auto temp = EngineManager::UIEngineInfoFormat(_enginesInfo).array_items();
		EngineManager::filter_dlp(temp);
		 res->write(StatusCode::success_ok, json11::Json(temp).dump(), JsonHeader());
        return true;
    }
    catch (std::exception& ec) {
        //res->write(StatusCode::server_error_internal_server_error, JSError(ec.what()), JsonHeader());
        logError(ec.what(), 0);
        res->write(StatusCode::server_error_internal_server_error, json11::Json().dump(), JsonHeader());
        return false;
    }
}

cm_image::Eligibility FlashManager::EvaluateCmImageEligibility()
{
	// Same handshake as RunAutoCMTasksImpl (FD-6683): each drive is claimed under _mUsbProcess so a
	// concurrent eject waits for us, and its settings are then read WITHOUT that lock. Reading them
	// can sleep for seconds on a drive that is still mounting, and eject/flash/UI paths take the lock.
	std::vector<std::string> serials;
	{
		std::lock_guard<std::mutex> lock(_mUsbProcess);
		for (const auto &[serial, usbProcess] : _usbs_process)
			serials.push_back(serial);
	}

	std::vector<cm_image::DriveEnrollment> drives;
	for (const auto &serial : serials) {
		auto claim = ClaimDrive(serial, /*preempt=*/false);
		if (claim.status == DriveClaim::Status::Gone)
			continue; // unplugged since the list was taken

		cm_image::DriveEnrollment drive;
		if (!claim) {
			drive.readable = false; // another CM operation owns this drive right now
		} else {
			try {
				const auto enrollment = claim.usb->GetEnrollmentInfo();
				drive.readable = enrollment.is_object();
				drive.url = enrollment["url"].string_value();
				drive.regCode = enrollment["registration_code"].string_value();
				drive.deploymentId = claim.usb->GetUSBInfo()["deployment_id"].string_value();
				drive.driveUpdate = enrollment["update_from_cm"]["drive_update"].bool_value();
			} catch (const std::exception &ec) {
				logWrite(LogLevel::error, 0, simple_format("[CmImage] could not read enrollment of drive %", serial), ec.what());
				drive.readable = false;
			} catch (...) {
				logWrite(LogLevel::error, 0, simple_format("[CmImage] could not read enrollment of drive %", serial), {});
				drive.readable = false;
			}
		}
		drives.push_back(std::move(drive)); // `claim` releases the drive at the end of this round
	}

	auto eligibility = cm_image::EvaluateEligibility(drives);
	if (!eligibility.eligible && eligibility.reason != cm_image::Ineligible::NoEnrolledDrive) {
		logWrite(LogLevel::info, 0, simple_format("[CmImage] image not updated from CM, reason %",
			static_cast<int>(eligibility.reason)), nullptr);
	}
	return eligibility;
}

json11::Json::object FlashManager::CheckImageManifest()
{
	const auto eligibility = EvaluateCmImageEligibility();
	return _upgrade.GetManifestFile(&eligibility);
}

bool FlashManager::CheckDriveImageUpdate(std::shared_ptr<Response> res, std::shared_ptr<Request> req)
{
    try {
        {/* update base on usb */
            logWrite(LogLevel::info, 0, "update base on usb before get manifest", _upgrade.CurrentState());
            auto retVal = CheckImageManifest();
            Upgrade::LogIfManifestStale(retVal, "CheckDriveImageUpdate");
            logWrite(LogLevel::info, 0, "update base on usb after get manifest", _upgrade.CurrentState());
            if (retVal["http_code"].int_value() != 200) {
                logError(simple_format("http_code: %, curl_code: %", retVal["http_code"].int_value(), retVal["curl_code"].int_value()), 0);
                auto current_version = _upgrade.GetDDpkgVersion("current/mdd-dd.yml");
                // FD-8086: says what failed -- the connection, or a server that answered with an error.
                const std::string failure = Upgrade::DescribeCheckFailure(retVal);
                json11::Json::object payload{ { "isAvailable", false },
											{ "title", "Update check failed" },
											{ "content", failure },
											 {"ribbon", failure},
											 {"connection_status", false},
                                            { "current_version", current_version},
                                            { "http_code", retVal["http_code"].int_value()},
                                            { "curl_code", retVal["curl_code"].int_value()},
                                            { "contentHTML",  Utils::LoadReleaseNotes("current/release-note.html") } };
                res->write(StatusCode::success_ok, json11::Json(payload).dump(), JsonHeader());
                return false;
            }

            std::string current_version = _upgrade.GetDDpkgVersion("current/mdd-dd.yml");
            // FD-8036: what the check just fetched, not the manifest a download is working against.
            std::string upgrade_manifest_path = Upgrade::GetOfferedManifestPath();
            std::string new_version = _upgrade.GetDDpkgVersion(upgrade_manifest_path);
            bool isUpToDate = Utils::IsNewer(current_version, new_version, true);
            json11::Json::object payload{
                        { "isAvailable", !isUpToDate},
                        { "current_version", current_version},
                        { "new_version", new_version},
                        {"ribbon", simple_format("A newer version of Drive % is available. Please go to Advanced -> Updates to download and update.", new_version)},
						{"connection_status", true},
						{ "contentHTML",  Utils::LoadReleaseNotes("current/release-note.html") } };

            // FD-8086: CM does not publish release notes, and the update server may not be reachable
            // from where CM is -- so an image served by CM has no note to fetch.
            if (!isUpToDate && _upgrade.ImageSource() != cm_image::Source::Cm) { /* download release notes */
                std::string url = _upgrade.GetUpgradeUrl();
                if (url.empty()) {
                    return false;
                }
                url += "release-note.html";

                std::string stored_path = _upgrade.GetUpgradeFolder() + "release-note.html";
                auto retVal = _upgrade.DownloadFile(url, stored_path);
                if (retVal["http_code"].int_value() == 200) {
                    std::stringstream buffer;
                    std::ifstream stream(stored_path, std::ios::binary);
                    if (stream.is_open()) {
                        buffer << stream.rdbuf();
                    }
                    std::string content = buffer.str();
                    content.erase(std::remove_if(content.begin(), content.end(), [](unsigned char c) {
                        return (c == '\r' || c == '\t' || c == '\n');
                        }), content.end());

                    // FD-7796: sanitize the freshly-downloaded release note before
                    // it lands in the JSON payload (this path skips LoadReleaseNotes).
                    payload.insert_or_assign("contentHTML", Utils::SanitizeHtmlForDisplay(std::move(content)));
                    res->write(StatusCode::success_ok, json11::Json(payload).dump(), JsonHeader());
                    return true;
                }
            }

            res->write(StatusCode::success_ok, json11::Json(payload).dump(), JsonHeader());
            return true;
        }
    }
    catch (const std::exception& ec) {
        logError(ec.what(), 0);
        json11::Json::object payload{{"error", std::string(ec.what())}};
        res->write(StatusCode::client_error_bad_request, json11::Json(payload).dump(), JsonHeader());
        return false;
    }
}

void FlashManager::DownloadMddUpgradePackage(const std::string &serial, json11::Json enroll_info) {
	std::error_code ec;
	_upgrade.ClearProgress();
	_upgrade.SetTitle("image");
	_upgrade.SetState(Upgrade::State::upgrading);

	if (!NetworkMonitor::IsInternetAvailable()) {
		_upgrade.SetError("Network Failed");
		_upgrade.SetState(Upgrade::State::failed);
		return;
	}

	std::string base_url;
	{
		{
			std::lock_guard<std::mutex> lock(_mUsbProcess);
			auto it = _usbs_process.find(serial);
			if (it == _usbs_process.end()) {
				logWrite(LogLevel::info, 0, simple_format("[DownloadMddUpgradePackage] Skip drive image update because drive % was removed", serial), {});
				_upgrade.SetError("Drive was removed");
				_upgrade.SetState(Upgrade::State::failed);
				return;
			}
		}
		const auto url = enroll_info["url"].string_value();
		const auto regCode = enroll_info["registration_code"].string_value();
		if (url.empty() && regCode.empty()) {
			logWrite(LogLevel::error, 0, "[DownloadMddUpgradePackage] Drive has not been enrolled to Central Management", {});
			_upgrade.SetError("Drive not enrolled.");
			_upgrade.SetState(Upgrade::State::failed);
			return;
		} else {
			base_url = url + "/console/drive/update/";
		}
	}
	const std::string mdd_upgrade = "mdd_upgrade/";

	{
		fs::create_directories(fs::path(mdd_upgrade), ec);
		if (ec) {
			logError(simple_format("[DownloadMddUpgradePackage] Failed to create %: %", mdd_upgrade, ec.message()), 0);
			_upgrade.SetError(simple_format("Failed to create folder: %", ec.message()));
			_upgrade.SetState(Upgrade::State::failed);
			return;
		}
	}
	// 1) Download mdd-pkg.yml to know "latest" (small file) – normal curl, no progress
	std::string yml_url = base_url + "mdd-pkg.yml";
	std::string yml_path = mdd_upgrade + "mdd-pkg.yml";
	std::string tgz_path = mdd_upgrade + "mdd-pkg.tgz";
	auto json_yml = _upgrade.DownloadFile(yml_url, yml_path);
	if (json_yml["http_code"].int_value() != 200 || json_yml["curl_code"].int_value() != 0) {
		logError("[DownloadMddUpgradePackage] Failed to download mdd-pkg.yml", 0);
		_upgrade.SetError("Failed to download upgrade info.");
		_upgrade.SetState(Upgrade::State::failed);
		return;
	}

	// 2) Verify yml signature and parse expected tgz SHA256
	_upgrade.SetState(Upgrade::State::upgrading);
	if (!VerifyGenericYamlFile(yml_path, OpenSSLPublicKey::DriveVerificationKey())) {
		logError("[DownloadMddUpgradePackage] mdd-pkg.yml signature verification failed", 0);
		_upgrade.SetError("Upgrade verification failed.");
		_upgrade.SetState(Upgrade::State::failed);
		return;
	}
	Upgrade::MddPkgYamlFirstFile mdd_pkg{};
	if (!Upgrade::ParseMddPkgYaml(yml_path, mdd_pkg)) {
		logError("[DownloadMddUpgradePackage] mdd-pkg.yml has no files entry or invalid YAML", 0);
		_upgrade.SetError("Upgrade info is invalid.");
		_upgrade.SetState(Upgrade::State::failed);
		return;
	}
	const std::string& expectedSha256 = mdd_pkg.sha256;
	auto toLower = [](std::string& s) {
		std::for_each(s.begin(), s.end(), [](char& c) { c = static_cast<char>(::tolower(static_cast<unsigned char>(c))); });
	};
	std::string expectedLower = expectedSha256;
	toLower(expectedLower);

	// Skip download and copy if destination drive already has matching mdd-pkg.tgz and mdd-pkg.yml
	{
		std::string dos_drive;
		{
			std::lock_guard<std::mutex> lock(_mUsbProcess);
			auto it = _usbs_process.find(serial);
			if (it != _usbs_process.end()) {
				dos_drive = it->second.GetUSBInfo()["dos_drive"].string_value();
			}
		}
		if (!dos_drive.empty()) {
			fs::path dest_base = Utils::DriveRelativePath(dos_drive, fs::path("updates") / "upgrades");
			fs::path dest_tgz = dest_base / "mdd-pkg.tgz";
			fs::path dest_yml = dest_base / "mdd-pkg.yml";
			if (fs::exists(dest_tgz) && fs::exists(dest_yml)) {
				std::ifstream destTgzStream(dest_tgz, std::ios::binary);
				std::ifstream srcYmlStream(yml_path, std::ios::binary);
				std::ifstream destYmlStream(dest_yml, std::ios::binary);
				if (destTgzStream.good() && srcYmlStream.good() && destYmlStream.good()) {
					std::string destTgzHash = hash_util::GetSHA256(destTgzStream);
					std::string srcYmlHash = hash_util::GetSHA256(srcYmlStream);
					std::string destYmlHash = hash_util::GetSHA256(destYmlStream);
					toLower(destTgzHash);
					toLower(srcYmlHash);
					toLower(destYmlHash);
					if (destTgzHash == expectedLower && srcYmlHash == destYmlHash) {
						logWrite(LogLevel::info, 0, simple_format("[DownloadMddUpgradePackage] Destination drive % already has up-to-date mdd-pkg.tgz and mdd-pkg.yml, skip copy", serial), {});
						_upgrade.SetProgress(100.0);
						_upgrade.SetState(Upgrade::State::copied);
						return;
					}
				}
			}
		}
	}

	// 2) Download image (.tgz) if local cache is outdated/missing
	bool need_download_tgz = true;
	if (fs::exists(tgz_path)) {
		std::ifstream existingTgz(tgz_path, std::ios::binary);
		if (existingTgz.good()) {
			std::string existingHash = hash_util::GetSHA256(existingTgz);
			existingTgz.close();
			toLower(existingHash);
			if (existingHash == expectedLower) {
				need_download_tgz = false;
				logWrite(LogLevel::info, 0, "[DownloadMddUpgradePackage] Existing mdd-pkg.tgz matches latest yml, skip download", {});
			}
		}
	}
	if (need_download_tgz) {
		std::string tgz_url = base_url + "mdd-pkg.tgz";
		auto json_dl = _upgrade.DownloadFileWithProgress(tgz_url, tgz_path); // state -> downloading in this function
		logWrite(LogLevel::info, 0, "[DownloadMddUpgradePackage] mdd-pkg.tgz download status", json_dl);
		if (!json_dl["success"].bool_value()) {
			bool networkfalied = !NetworkMonitor::IsInternetAvailable();
			if (g_no_ui && _upgrade.IsStopped() && !networkfalied) {
				logWrite(LogLevel::info, 0, simple_format("[DownloadMddUpgradePackage] Stop downloading mdd-pkg.tgz for drive %", serial), {});
				std::error_code remove_ec;
				fs::remove(tgz_path, remove_ec);
				if (remove_ec) {
					logWrite(LogLevel::info, 0, simple_format("[DownloadMddUpgradePackage] Failed to remove partial package %: %", tgz_path, remove_ec.message()), {});
				}
				//_upgrade.ClearProgress();
				_upgrade.SetState(Upgrade::State::idle);
				return;
			}
			logError("[DownloadMddUpgradePackage] Failed to download mdd-pkg.tgz", 0);
			if (networkfalied) {
				_upgrade.SetError("Network Failed");
			} else {
				_upgrade.SetError("Failed to download upgrade.");
			}
			_upgrade.SetState(Upgrade::State::failed);
			return;
		}
	}

	// 3) Verify image integrity (.tgz checksum)
	_upgrade.SetState(Upgrade::State::verifying);
	std::ifstream verifyStream(tgz_path, std::ios::binary);
	if (!verifyStream.good()) {
		logError("[DownloadMddUpgradePackage] Failed to open mdd-pkg.tgz for hash", 0);
		_upgrade.SetError("Failed to verify upgrade package.");
		_upgrade.SetState(Upgrade::State::failed);
		return;
	}
	std::string hashTgz = hash_util::GetSHA256(verifyStream);
	verifyStream.close();
	toLower(hashTgz);
	if (hashTgz != expectedLower) {
		logError(simple_format("[DownloadMddUpgradePackage] mdd-pkg.tgz SHA256 mismatch: got %, expected %", hashTgz, expectedSha256), 0);
		_upgrade.SetError("Upgrade integrity check failed.");
		_upgrade.SetState(Upgrade::State::failed);
		return;
	}
	if (!CopyMddUpgradePackageToDrive(serial)) {
		return;
	}
}

void FlashManager::BeginMddUpgradePackageCopy(const std::string& serial) {
	std::lock_guard<std::mutex> lock(_mUsbProcess);
	_mdd_upgrade_active_serial = serial;
}

void FlashManager::EndMddUpgradePackageCopy(const std::string& serial) {
	std::lock_guard<std::mutex> lock(_mUsbProcess);
	if (_mdd_upgrade_active_serial == serial) {
		_mdd_upgrade_active_serial.clear();
	}
}

bool FlashManager::CopyMddUpgradePackageToDrive(const std::string& serial) {
	std::error_code ec;
	const std::string mdd_upgrade = "mdd_upgrade/";
	_upgrade.SetState(Upgrade::State::copying);
	json11::Json::object usb_info;
	{
		std::lock_guard<std::mutex> lock(_mUsbProcess);
		auto it = _usbs_process.find(serial);
		if (it == _usbs_process.end()) {
			logWrite(LogLevel::info, 0, simple_format("[CopyMddUpgradePackageToDrive] Skip copy because drive % was removed", serial), {});
			_upgrade.SetError("Drive was removed");
			_upgrade.SetState(Upgrade::State::failed);
			return false;
		}
		usb_info = it->second.GetUSBInfo().object_items();
	}
	std::string dos_drive = usb_info["dos_drive"].string_value();
	if (dos_drive.empty()) {
		logWrite(LogLevel::error, 0, simple_format("[DownloadMddUpgradePackage] Drive % has no dos_drive", serial), {});
		_upgrade.SetError("Drive has no assigned drive letter");
		_upgrade.SetState(Upgrade::State::failed);
		return false;
	}
	fs::path dest_base = Utils::DriveRelativePath(dos_drive, fs::path("updates") / "upgrades");
	if (!fs::exists(dest_base)) {
		fs::create_directories(dest_base, ec);
		if (ec) {
			logError(simple_format("[DownloadMddUpgradePackage] Failed to create %: %", dest_base.string(), ec.message()), 0);
			_upgrade.SetError(simple_format("Failed to create destination folder: %", ec.message()));
			_upgrade.SetState(Upgrade::State::failed);
			return false;
		}
	}

	const uint64_t total_copy_bytes = Utils::GetDirectoryTotalSize(mdd_upgrade, true);

	// FD-7555: the host has already downloaded and verified the package, so the exact size is
	// known -- refuse the copy now rather than filling the drive's NTFS volume and failing
	// mid-transfer with only a generic copy error. Headroom covers filesystem overhead and the
	// drive's own concurrent writes. A volume we cannot query is not treated as full.
	constexpr uint64_t kMddUpgradeCopyHeadroomBytes = 256ULL * 1024 * 1024;
	const uint64_t required_copy_bytes = total_copy_bytes + kMddUpgradeCopyHeadroomBytes;
	if (const auto free_bytes = Utils::GetFreeSpaceBytes(dest_base); free_bytes.has_value() && free_bytes.value() < required_copy_bytes) {
		logError(simple_format("[CopyMddUpgradePackageToDrive] insufficient space on %: need % (% package + % headroom), have %",
			dest_base.string(), Utils::FormatBytes(required_copy_bytes), Utils::FormatBytes(total_copy_bytes),
			Utils::FormatBytes(kMddUpgradeCopyHeadroomBytes), Utils::FormatBytes(free_bytes.value())), 0);
		_upgrade.SetError(simple_format(
			"Not enough free space on the drive for the update: % required, % available. Free up space on the drive and try again.",
			Utils::FormatBytes(required_copy_bytes), Utils::FormatBytes(free_bytes.value())));
		_upgrade.SetState(Upgrade::State::failed);
		return false;
	}

	_upgrade.SetProgress(0);

	uint64_t output_transfer_bytes = 0;

	std::atomic_bool copy_should_keep_running(true);
	std::atomic_bool copy_finished(false);

	bool copy_success = false;

	BeginMddUpgradePackageCopy(serial);
	struct MddCopyTrackingGuard {
		FlashManager* fm;
		std::string serial;
		~MddCopyTrackingGuard() {
			if (fm)
				fm->EndMddUpgradePackageCopy(serial);
		}
	};
	MddCopyTrackingGuard endMddCopyTracking{ this, serial };

	copy_should_keep_running.store(!_upgrade.IsStopped());
	if (!copy_should_keep_running.load()) {
		_upgrade.SetError("Copy was cancelled");
		_upgrade.SetState(Upgrade::State::failed);
		return false;
	}

	std::thread copy_thread([&]() {
		copy_success = CopyWithProgress::CopyDirectoryDiskProgress(
				fs::path(mdd_upgrade),
				dest_base,
				output_transfer_bytes,
				copy_should_keep_running,
				[&](uint64_t bytes_written) {
					// update shared progress variable
					output_transfer_bytes = bytes_written;
				});

		copy_finished = true;
	});
	while (!copy_finished.load()) {
		if (_upgrade.IsStopped()) {
			copy_should_keep_running.store(false);
		}
		if (total_copy_bytes > 0) {
			_upgrade.SetProgress(std::min(99.0,100.0 * output_transfer_bytes / total_copy_bytes));
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(200));
	}
	copy_thread.join();
	if (!copy_success) {
		logError("[DownloadMddUpgradePackage] Failed to copy mdd_upgrade folder to drive", 0);
		_upgrade.SetError("Failed to copy upgrade to Drive.");
		_upgrade.SetState(Upgrade::State::failed);
		return false;
	}
	if (!copy_should_keep_running) {
		_upgrade.SetError("Copy was cancelled");
		_upgrade.SetState(Upgrade::State::failed);
		return false;
	}
	_upgrade.SetProgress(100.0);
	logWrite(LogLevel::info, 0, simple_format("[DownloadMddUpgradePackage] Copied mdd_upgrade folder to %", dest_base.string()), {});
	_upgrade.SetState(Upgrade::State::copied);
	return true;
}

// FD-7785: installing a downloaded image is just these three renames -- the downloaded folder
// becomes current, and the image it replaces is kept as previous. Separated from the download
// because the unified update may find an image already downloaded and verified (a user who got
// part-way with the old two-action mechanism), in which case there is nothing to fetch and only
// this needs to run.
bool FlashManager::InstallDownloadedImage(bool verify)
{
	/* FD-8036: the image is hashed on the run path, never on the plan path.
	   ComputeUnifiedUpdatePlan used to do it on every read, which on a 3.7 GB image measured 73
	   seconds per request and, worse, held the extracted files open: Windows will not rename a
	   directory while anything inside it is open, so a plan read landing beside this function made
	   the promotion below fail outright, with "failed to promote upgrade to current".

	   `verify` is false for the one caller that has just done it -- InstallDownloadedPackage
	   hashes the extracted image as its own step [3] -- because hashing gigabytes twice in a row
	   is a minute of the user's time spent confirming what was confirmed a moment ago. */
	if (verify && !Upgrade::VerifyDriveImage(Upgrade::GetRunManifestPath(), _upgrade.GetUpgradeImg())) {
		logError("[InstallDownloadedImage] the extracted image does not match its manifest", 0);
		/* Removed, not merely refused. The plan offers an install whenever an extracted image is
		   sitting in upgrade/, and the package it came from was deleted after extraction -- so an
		   image that cannot pass this check would be offered, refused, offered again, forever,
		   with nothing left to re-download from. Clearing it is what lets the next plan fall
		   through to a fresh download. */
		UpgradeFallback("to verify the extracted image.", _upgrade.GetUpgradeImg());
		return false;
	}
	if (fs::exists("current")) {
		Utils::RemoveAll("previous");
		Utils::Rename("current", "previous");
	}
	/* Retried because the promotion loses to whatever still has a file in upgrade/ open -- a
	   scanner reading the image that was extracted moments ago, most often. Measured twice on
	   2026-10-01, both times succeeding on a later attempt once the handle was released. */
	bool promoted = false;
	for (int attempt = 0; attempt < 10 && !promoted; ++attempt) {
		if (attempt > 0)
			std::this_thread::sleep_for(std::chrono::seconds(1));
		promoted = Utils::Rename("upgrade", "current");
	}
	if (!promoted) {
		logError("[InstallDownloadedImage] failed to promote upgrade to current", 0);
		_upgrade.SetState(Upgrade::State::failed);
		return false;
	}
	_upgrade.SetState(Upgrade::State::verified);
	logWrite(LogLevel::info, 0, simple_format("[InstallDownloadedImage] image installed, now at %",
		_upgrade.GetDDpkgVersion("current/mdd-dd.yml")), {});
	return true;
}

// FD-7785: the download worker, separated from the HTTP handler so the post-restart resume can
// start it without a request to answer. Returns false when a download is already in flight --
// the caller decides how to report that.
// FD-7785 phase [1]: fetch mdd-dd.tgz and leave it in upgrade/. Split out because the unified
// update downloads the package on the old toolkit, alongside the toolkit's own update, and
// everything after this has to wait for the toolkit that knows how to do it.
/* FD-7982: `error` carries the reason out, because the reasons are not alike and one of them is
 * the user's to act on. A disk with no room left is not a failed transfer, and calling it one --
 * which the caller did, having nothing else to say -- leaves an operator watching the network while
 * the actual fix is to free up space. Left untouched on success. */
bool FlashManager::DownloadDriveImagePackage(std::string &error)
{
	if (!_upgrade.TrySetDownloadDriveImageRunning()) {
		logWrite(LogLevel::info, 0, "[DownloadDriveImagePackage] Download already in progress", _upgrade.GetProgress());
		error = "A MetaDefender Drive image download is already running.";
		return false;
	}
	struct DownloadDriveImageRunningGuard {
		Upgrade &upgrade;
		~DownloadDriveImageRunningGuard() { upgrade.SetDownloadDriveImageRunning(false); }
	} running_guard{_upgrade};

	logWrite(LogLevel::info, 0, "[DownloadDriveImagePackage] Start download image", _upgrade.CurrentState());
	// FD-8086: nothing has checked since this process started (a download begun without the unified
	// flow's own check), so where the manifest on disk came from is not known. Checking now settles
	// it, and keeps the package and its manifest from coming from different places.
	if (_upgrade.ImageSource() == cm_image::Source::Unknown) {
		Upgrade::LogIfManifestStale(CheckImageManifest(), "DownloadDriveImagePackage");
	}
	const std::string upgradeFolder = _upgrade.GetUpgradeFolder();
	const std::string stored_path = upgradeFolder + "mdd-dd.tgz";
	_upgrade.ClearProgress();
	_upgrade.SetTitle("image");

	// FD-6681: through Utils::GetFreeSpaceBytes (which logs a failed query), so a test can answer it; an unreadable
	// volume still counts as no space, as before.
	auto GetAvailableDiskSpace = [](const std::string &folder) -> uintmax_t {
		return Utils::GetFreeSpaceBytes(folder).value_or(0) / 1024 / 1024 / 1024;
	};

	constexpr uintmax_t min_required_space = 8; // Requires <x>GB;
	{
		// ensure upgrade folder exist
		auto upgrade_dir = fs::path(upgradeFolder);
		if (!fs::exists(upgrade_dir)) {
			std::error_code ec;
			fs::create_directories(upgrade_dir, ec);
			logWrite(LogLevel::info, 0, "Create update directory because it does not exist", ec.message());
		}
	}
	const uintmax_t available_space = GetAvailableDiskSpace(upgradeFolder);
	if (available_space < min_required_space) {
		logError(simple_format("The update failed due to insufficient disk space, % GB is required for installation. Please free up space and retry the update", min_required_space), 0);
		UpgradeFallback(simple_format("to update due to insufficient disk space, % GB is required for installation. Please free up space and retry the update", min_required_space).c_str());
		// Says the number, because "not enough space" without it is not something anyone can act on.
		error = simple_format("Not enough disk space for the MetaDefender Drive image. % GB is required. Free up space and try the update again.", min_required_space);
		return false;
	}

	/* FD-8036: the download takes its own copy of the manifest, here, and everything afterwards --
	   verify, extract, install -- reads that copy. Checks go on writing their own file, so a check
	   running at any point from here to the end of the install can no longer disturb what these
	   bytes are measured against. Before this the two shared one file, and a check that lost the
	   network truncated it, which is how a sound package came to fail as "incomplete or does not
	   match the manifest". */
	// FD-8086: where this manifest came from is read once, here, together with it -- a check that
	// lands while the stale image is cleared below must not change where the package is fetched from.
	cm_image::Eligibility cm;
	const bool from_cm = _upgrade.GetCmSource(cm);
	const std::string staged_before = _upgrade.GetDDpkgVersion(Upgrade::GetRunManifestPath());
	if (!_upgrade.AdoptCheckManifestForRun(error)) {
		return false;
	}
	/* FD-8036: an image extracted for the previous manifest cannot be left beside the new one. The
	   plan offers an install whenever an extracted image exists, and it matches manifest against
	   manifest -- so a 4.4.11 image still sitting there after the run manifest became 4.5.0 would
	   be offered as 4.5.0 and then fail its hash on every attempt. Cleared the moment the version
	   it was fetched for stops being the version being fetched.

	   This also discards a perfectly good image when the run manifest could not be read at all --
	   empty compares unequal to everything. That costs a re-download, which is the cheap mistake
	   to make here: the expensive one is installing bytes nobody can account for. */
	if (staged_before != _upgrade.GetDDpkgVersion(Upgrade::GetRunManifestPath())) {
		std::error_code stale_ec;
		if (fs::exists(_upgrade.GetUpgradeImg(), stale_ec)) {
			logWrite(LogLevel::info, 0, "[DownloadDriveImagePackage] discarding the image staged for "
				+ staged_before, {});
			Utils::RemoveAll(_upgrade.GetUpgradeImg());
		}
	}

	/* FD-8086: the package comes from wherever the manifest it is verified against came from. Asked
	   again here, not remembered from the check: CM's download links may be presigned and expire. A
	   CM that cannot answer now is a failure, not a reason to fetch the update server's package --
	   its bytes would not match the manifest CM served. */
	std::string url = _upgrade.GetUpgradeUrl() + "mdd-dd.tgz";
	if (from_cm) {
		cm_image::FirmwareFiles files;
		std::string cm_error;
		if (!cm_image::ResolvePackage(cm, files, cm_error)) {
			logError("[DownloadDriveImagePackage] " + cm_error, 0);
			UpgradeFallback("to download image from Central Management.", stored_path);
			error = "Failed to get the MetaDefender Drive image from Central Management. Check the connection to Central Management and try again.";
			return false;
		}
		url = files.tgzUrl;
	}

	auto json_upgrade_data = _upgrade.DownloadFileWithProgress(url, stored_path, from_cm ? &cm : nullptr);
	logWrite(LogLevel::info, 0, "[DownloadDriveImagePackage] usb download status", json_upgrade_data);
	if (!json_upgrade_data["success"].bool_value()) {
		logError("Failed to download image", 0);
		UpgradeFallback("to download image. Please double check your internet.", stored_path);
		error = "Failed to download the MetaDefender Drive image. Check the connection to the update server and try again.";
		return false;
	}
	return true;
}

// FD-7785 phases [2]-[4]: the work that must run on a toolkit that is already current. Starts by
// checking the package itself, because after a restart it may be whatever the previous toolkit
// managed to fetch before it was replaced.
/* FD-7982.1: `error` carries out which of the four steps refused, because one message for all of
 * them describes none of them. A package the upgrade server got wrong, a tar that would not run, an
 * image that failed its own hash and a rename that could not be done are four different problems,
 * and only the first two point at the server. Left untouched on success.
 *
 * Note for callers: failing here is ORDINARY on the first attempt after a restart -- it is how the
 * flow asks "did a usable package survive?" -- so the caller that retries should not show this. */
bool FlashManager::InstallDownloadedPackage(std::string &error, std::string &failed_stage)
{
	const std::string upgradeFolder = _upgrade.GetUpgradeFolder();
	const std::string stored_path = upgradeFolder + "mdd-dd.tgz";
	const std::string yamlPath = upgradeFolder + "mdd-dd.yml";

	/* FD-7982.1: the step, beside the reason, and for a reason of its own.
	 *
	 * The caller marks the failed step from `last_stage`, which SetHalfStageLocked records as the
	 * stages go past -- and the stages this function walks are its own, on the Upgrade state
	 * machine, never published to the half. HalfStatusJson does read that machine to name them,
	 * but only while `image_verify_package` is still the stage; once the half is `failed` that
	 * translation no longer runs. So every failure in here, wherever it happened, was reported
	 * against `image_verify_package`: the message said extraction failed and the step list marked
	 * "Checking the downloaded package". */
	failed_stage = "image_verify_package";

	if (!Upgrade::VerifyDrivePackage(yamlPath, stored_path, error)) {
		logError("[InstallDownloadedPackage] downloaded package is incomplete or does not match the manifest", 0);
		return false;
	}

	// [2] extract
	_upgrade.SetState(Upgrade::State::extracting);
	_upgrade.SetTitle("image");
	{
		using namespace Utils;

		//Spawn a powershell command
		auto cmd = simple_format(R"(tar -xzvf %mdd-dd.tgz -C %)", upgradeFolder, upgradeFolder);
		std::wstring wcmd = {cmd.begin(), cmd.end()};
		ProcessRunner psproc;
		psproc.Launch(wcmd);

		//Wait a process with a stop checker
		DWORD exitcode = 0;
		auto result = psproc.WaitWithCondition(
			[this]() {
				if (_upgrade.IsStopped()) {
					_upgrade.SetState(Upgrade::State::failed);
					return true;
				}
				return false;
			}, 100, &exitcode);
		logWrite(LogLevel::info, 0, simple_format("waiting result %, exit code %", static_cast<int>(result), static_cast<int>(exitcode)), {});

		// Clean the downloaded package
		std::error_code ec;
		std::filesystem::remove(stored_path, ec);
		if (ec) {
			logError(simple_format("[InstallDownloadedPackage] Failed to remove package file after extracting, message %", ec.message()), 0);
		}

		// Check if the process finished normally and its exit code
		if ((result != ProcessRunner::WaitResult::Completed) || exitcode != 0) {
			logError("Failed to extract image", 0);
			UpgradeFallback("to extract image.", _upgrade.GetUpgradeImg());
			// The package verified a moment ago, so this is the extraction itself -- tar missing,
			// no room on the volume, the folder locked -- and not a bad download.
			failed_stage = "image_extract";
			error = "Failed to extract the MetaDefender Drive image package.";
			return false;
		}
	}

	// [3] verify
	_upgrade.SetState(Upgrade::State::verifying);
	_upgrade.SetTitle("image");
	const auto imagePath = _upgrade.GetUpgradeImg();
	const auto verifyResult = Upgrade::VerifyDriveImage(yamlPath, imagePath);
	/* A cancel and a failed verification both ended here under one message, which called the user's
	 * own Cancel a corrupt image. They are separated so each says what happened. */
	if (_upgrade.IsStopped()) {
		UpgradeFallback("to verify image. Please retry downloading.", _upgrade.GetUpgradeImg());
		failed_stage = "image_verify";
		error = "The MetaDefender Drive image update was cancelled.";
		return false;
	}
	if (!verifyResult) {
		logError("Failed to verify image", 0);
		UpgradeFallback("to verify image. Please retry downloading.", _upgrade.GetUpgradeImg());
		// The extracted image, not the package: the archive was whole and unpacked, and what came
		// out of it does not match the manifest.
		failed_stage = "image_verify";
		error = "The extracted MetaDefender Drive image failed verification.";
		return false;
	}

	// The last step may take little bit time, so assume it is finished here even if the user press cancel button.
	// [4] verified -> apply upgrade -> rename
	// FD-8036: no second hash -- step [3] just above verified this very image.
	if (!InstallDownloadedImage(/*verify=*/false)) {
		// Three renames of current/previous/upgrade. Nothing left to blame on the download.
		failed_stage = "image_install";
		error = "Failed to install the MetaDefender Drive image.";
		return false;
	}
	return true;
}

// The all-in-one path, unchanged in behaviour: /download/update, gRPC and the kiosk still expect
// one call to take the image from nothing to installed.
bool FlashManager::StartDriveImageUpdate()
{
	if (_upgrade.IsDownloadDriveImageRunning()) {
		logWrite(LogLevel::info, 0, "[DownloadDriveImageUpdate] Download already in progress", _upgrade.GetProgress());
		return false;
	}

	auto func = [this]() {
		// The legacy flow reads its failure off `_upgrade`, which UpgradeFallback has already set.
		std::string download_error;
		if (!DownloadDriveImagePackage(download_error)) {
			return;
		}
		// The legacy flow reads its failure off `_upgrade`, which UpgradeFallback has already set.
		std::string install_error;
		std::string install_stage;
		InstallDownloadedPackage(install_error, install_stage);
	};

	try {
		std::thread(func).detach();
	} catch (...) {
		throw;
	}
	return true;
}

bool FlashManager::DownloadDriveImageUpdate(std::shared_ptr<Response> res, std::shared_ptr<Request> req)
{
    try {
		if (!StartDriveImageUpdate()) {
			// Already downloading -- report where that run has got to rather than starting a second.
			res->write(StatusCode::success_ok, _upgrade.GetProgress().dump(), JsonHeader());
			return true;
		}
        auto resData = json11::Json::object{ {"progress", 0}, {"status", Upgrade::UpgradeStateMap.at(Upgrade::State::downloading)} };
        res->write(StatusCode::success_ok, json11::Json(resData).dump(), JsonHeader());
        return true;
    }
    catch (const std::exception& ec) {
		_upgrade.SetDownloadDriveImageRunning(false);
        logError(ec.what(), 0);
        json11::Json::object payload{ {"error", std::string(ec.what())} };
        res->write(StatusCode::client_error_bad_request, json11::Json(payload).dump(), JsonHeader());
        return false;
    }
}

bool FlashManager::DriveImageUpdateProgress(std::shared_ptr<Response> res, std::shared_ptr<Request> req)
{
    try {
        auto progress = _upgrade.GetProgress();
        res->write(StatusCode::success_ok, progress.dump(), JsonHeader());
        return true;
    }
    catch (const std::exception& ec) {
        logError(ec.what(), 0);
        json11::Json::object payload{ {"error", std::string(ec.what())} };
        res->write(StatusCode::client_error_bad_request, json11::Json(payload).dump(), JsonHeader());
        return false;
    }
}

bool FlashManager::StopDriveImageUpdate(std::shared_ptr<Response> res, std::shared_ptr<Request> req)
{
    try {
        _upgrade.Stop();
        auto progress = _upgrade.GetProgress();
        res->write(StatusCode::success_ok, progress.dump(), JsonHeader());
        return true;
    }
    catch (const std::exception& ec) {
        logError(ec.what(), 0);
        json11::Json::object payload{ {"error", std::string(ec.what())} };
        res->write(StatusCode::client_error_bad_request, json11::Json(payload).dump(), JsonHeader());
        return false;
    }
}

bool FlashManager::ReportSummary(std::shared_ptr<Response> res, std::shared_ptr<Request> req) {
	try {
		json11::Json::array retVal{};
		std::mutex mretVal;
		boost::asio::thread_pool worker(1);
		for (const auto &usb : _usbs_process) {
			boost::asio::post(worker, [&]() {
				auto usb_obj = usb.second.GetUSBInfo().object_items();
				std::string dos_drive = usb_obj["dos_drive"].string_value();
				std::string status = usb_obj["status"].string_value();
				if (status == StatusNotInstalled) {
					return;
				}

				json11::Json::object report{};
				std::error_code ec;
				if (!fs::exists(fs::path(dos_drive + "\\") / "reports", ec)) {
					static json11::Json::object dummy_report{ { "infected", 0 },
						{ "vulnerable", 0 },
						{ "dlp", 0 },
						{ "coo", 0 },
						{ "total_files", 0 },
						{ "last_scan", "Never" } };
					report = dummy_report;
				} else {
					ScanReport scan_report(dos_drive, usb_obj["serial"].string_value());
					report = scan_report.GetInfo().object_items();
				}

                if (ec) {
                    logError(simple_format("[FlashManager::ReportSummary] exception occurs when querying reports %", ec.message()), 0);
                }

				{
					std::lock_guard<std::mutex> lg(mretVal);
					retVal.push_back(json11::Json::object{ { "serial", usb_obj["serial"].string_value() },
							{ "dos_drive", usb_obj["dos_drive"].string_value() },
							{ "model", usb_obj["model"].string_value() },
							{ "report", report } });
				}
			});
		}

		worker.join();
		std::sort(retVal.begin(), retVal.end(), [](const auto &lhs, const auto &rhs) -> bool {
			return (lhs["serial"].string_value() > rhs["serial"].string_value());
		});

		res->write(StatusCode::success_ok, json11::Json(retVal).dump(), JsonHeader());
		return true;
	} catch (const std::exception &ec) {
		logError(ec.what(), 0);
		json11::Json::object payload{ { "error", std::string(ec.what()) } };
		res->write(StatusCode::client_error_bad_request, json11::Json(payload).dump(), JsonHeader());
		return false;
	}
}

bool FlashManager::SelectReport(std::shared_ptr<Response> res, std::shared_ptr<Request> req)
{
    try {
        auto reqbody_obj = Utils::ParseJson(req->content.string()).value().object_items();
        auto selected_drive = reqbody_obj["selected_drive"].string_value();
        auto report_name = reqbody_obj["report_name"].string_value();
        auto iter = std::find_if(_usbs_process.cbegin(), _usbs_process.cend(), [selected_drive](const auto& ele)->bool {
            return (ele.first == selected_drive);
        });

        if (iter != _usbs_process.cend()) {
            auto usb_obj = iter->second.GetUSBInfo().object_items();
            std::string dos_drive = usb_obj["dos_drive"].string_value();
            ScanReport scan_report(dos_drive, usb_obj["serial"].string_value());
            res->write(StatusCode::success_ok, scan_report.GetInfo(report_name).dump(), JsonHeader());
            return true;
        }

        res->write(StatusCode::client_error_not_found, JSError("selected drive not found"), JsonHeader());
        return false;
    }
    catch (const std::exception& ec) {
        logError(ec.what(), 0);
        json11::Json::object payload{ {"error", std::string(ec.what())} };
        res->write(StatusCode::client_error_bad_request, json11::Json(payload).dump(), JsonHeader());
        return false;
    }
}

bool FlashManager::ExportReport(std::shared_ptr<Response> res, std::shared_ptr<Request> req) {
	try {
		auto reqbody_obj = Utils::ParseJson(req->content.string()).value().object_items();
		logWrite(LogLevel::info, 0, "[FlashManager::ExportReport]", reqbody_obj);
		auto selected_drive = reqbody_obj["selected_drive"].string_value();
		auto report_names = reqbody_obj["report_names"].array_items();
		auto destination_folder = reqbody_obj["destination_folder"].string_value();
		if (destination_folder.back() != '/') {
			destination_folder += '/';
		}
		auto iter = std::find_if(_usbs_process.cbegin(), _usbs_process.cend(), [selected_drive](const auto& ele)->bool {
			return (ele.first == selected_drive);
		});
		if (iter != _usbs_process.cend()) {
			auto usb_obj = iter->second.GetUSBInfo().object_items();
			std::string dos_drive = usb_obj["dos_drive"].string_value();

			auto get_total_size = [](const std::vector<std::pair<std::string, std::string>>& p_file_paths) {
				std::uintmax_t totalSize = 0;
				for (const auto& path : p_file_paths) {
					try {
						totalSize += fs::file_size(path.first);
					}
					catch (const fs::filesystem_error& ex) {
						logWrite(LogLevel::error, 0, "Error processing file", json11::Json::object({ { "path", path.first }, { "error", ex.what() } }));
					}
				}
				return totalSize;
			};

			std::vector<std::pair<std::string, std::string>> files_to_copy;
			ScanReport scan_report(dos_drive, usb_obj["serial"].string_value());

			for (int i = 0; i != report_names.size(); ++i) {
				auto report_name = report_names[i];
				std::string pattern_str = "^" + report_name.string_value() + "((?:_csv|_clean_file|\.json)?$)";
				std::regex pattern(pattern_str);
				std::string directory_path = dos_drive + "/reports";
				for (const auto& entry : fs::directory_iterator(directory_path)) {
					if (fs::is_regular_file(entry.path())) {
						std::string name_only = entry.path().stem().string();
						std::string filename = entry.path().filename().string();
						if (std::regex_search(name_only, pattern)) {
							fs::path source_file(entry.path());
							fs::path destination_file(destination_folder + filename);
							files_to_copy.push_back(std::make_pair(source_file.string(), destination_file.string()));
						}
					}
				}

				// In-Session reports are nested at reports/in_session_scan/<session>/ and share
				// a session-id suffix across companions: in_session_scan_report_<id>.{json,json.gz,txt,pdf},
				// summary_in_session_scan_report_<id>.csv, skipped_files_<id>.*, blocked_files_<id>.*, ...
				// Copy every file in the session dir whose name contains the session id.
				const auto in_session_path = scan_report.FindInSessionJsonPath(report_name.string_value());
				if (!in_session_path.empty()) {
					const fs::path session_dir = fs::path(in_session_path).parent_path();
					const std::string kInSessionPrefix = "in_session_scan_report_";
					std::string session_id = report_name.string_value();
					if (session_id.compare(0, kInSessionPrefix.size(), kInSessionPrefix) == 0) {
						session_id = session_id.substr(kInSessionPrefix.size());
					}
					if (!session_id.empty()) {
						for (const auto& entry : fs::directory_iterator(session_dir)) {
							if (!fs::is_regular_file(entry.path())) continue;
							const std::string filename = entry.path().filename().string();
							if (filename.find(session_id) != std::string::npos) {
								fs::path source_file(entry.path());
								fs::path destination_file(destination_folder + filename);
								files_to_copy.push_back(std::make_pair(source_file.string(), destination_file.string()));
							}
						}
					}
				}
			}

			std::thread([&, files_to_copy = files_to_copy]() {
				export_files_total_size = get_total_size(files_to_copy);
				export_total_bytes_transfered = 0;
				should_cancel_export = false;
				for (const auto& file : files_to_copy) {
					std::error_code file_exists_ec;
					std::error_code file_size_ec;
					std::uintmax_t size = 0;
					std::atomic_bool should_keep_running = true;
					uint64_t progress = 0;

					if (CopyWithProgress::CopyFileWithProcess(file.first, file.second, progress, file_exists_ec, should_keep_running)) {
						size = fs::file_size(file.first, file_size_ec);
					}

					if (should_cancel_export || file_exists_ec || file_size_ec) {
						if (file_exists_ec || file_size_ec) {
							export_progress_message = "Export process is interrupted. Please check your device";
						}
						should_cancel_export = true;
						return;
					}

					export_total_bytes_transfered += size;
				}
			}).detach();


			json11::Json::object retVal{ {"message", "Exporting in background"} };
			res->write(StatusCode::success_ok, json11::Json(retVal).dump(), JsonHeader());
			return true;
		}
		res->write(StatusCode::client_error_not_found, JSError("selected drive not found"), JsonHeader());
		return false;
	}
	catch (const std::filesystem::filesystem_error& ex) {
		std::string error_message = ex.what();
		std::string prefix_to_remove = "directory_iterator::directory_iterator: ";
		size_t pos = error_message.find(prefix_to_remove);
		if (pos != std::string::npos) {
			error_message.erase(pos, prefix_to_remove.length());
		}

		json11::Json::object payload{ {"error", error_message} };
		res->write(StatusCode::client_error_bad_request, json11::Json(payload).dump(), JsonHeader());
        return false;
	}
	catch (const std::exception& ec) {
		logError(ec.what(), 0);
		json11::Json::object payload{ {"error", std::string(ec.what())} };
		res->write(StatusCode::client_error_bad_request, json11::Json(payload).dump(), JsonHeader());
		return false;
	}
}

bool FlashManager::CancelExportReport(std::shared_ptr<Response> res, std::shared_ptr<Request> req) {
	try {
		should_cancel_export = true;
		export_progress_message = "Cancel export successfully";
		json11::Json::object retVal{};
		retVal["cancel_success"] = should_cancel_export.load();
		res->write(StatusCode::success_ok, json11::Json(retVal).dump(), JsonHeader());
		return true;
	}
	catch (const std::exception& ec) {
		logError(ec.what(), 0);
		json11::Json::object payload{ {"error", std::string(ec.what())} };
		res->write(StatusCode::client_error_bad_request, json11::Json(payload).dump(), JsonHeader());
		return false;
	}
}


bool FlashManager::ExportReportProgress(std::shared_ptr<Response> res, std::shared_ptr<Request> req) {
	try {
		bool is_done = false;
		float percent = 0;
		if (export_files_total_size == 0) {
			is_done = true;
			percent = 100;
		}
		else {
			float total = static_cast<float>(export_files_total_size);
			float bytes_transferred= static_cast<float>(export_total_bytes_transfered);

			is_done = (1.0f <= (bytes_transferred / total));
			percent = (bytes_transferred / total) * 100;
		}
		json11::Json::object retVal{};
		retVal["percent"] = std::to_string(percent);
		retVal["is_done"] = should_cancel_export.load() ? false : is_done;
		retVal["cancelled"] = should_cancel_export.load();
		retVal["message"] = export_progress_message;
		res->write(StatusCode::success_ok, json11::Json(retVal).dump(), JsonHeader());
		return true;
	}
	catch (const std::exception& ec) {
		logError(ec.what(), 0);
		json11::Json::object payload{ {"error", std::string(ec.what())} };
		res->write(StatusCode::client_error_bad_request, json11::Json(payload).dump(), JsonHeader());
		return false;
	}
}

namespace {

fs::path GetLocalCrashDumpsPath() {
	wchar_t local_app_data[32768];
	DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", local_app_data, _countof(local_app_data));
	if (n == 0 || n >= _countof(local_app_data)) {
		return {};
	}
	return fs::path(local_app_data) / L"CrashDumps";
}

void CopyDirectoryInto(const fs::path& source, const fs::path& destination) {
	std::error_code ec;
	if (!fs::is_directory(source, ec)) {
		return;
	}
	fs::create_directories(destination, ec);

	for (fs::recursive_directory_iterator it(source, fs::directory_options::skip_permission_denied, ec), end; it != end; it.increment(ec)) {
		if (ec) {
			ec.clear();
			continue;
		}

		std::error_code item_ec;
		fs::path relative = fs::relative(it->path(), source, item_ec);
		if (item_ec) {
			continue;
		}

		fs::path target = destination / relative;
		if (it->is_directory(item_ec)) {
			fs::create_directories(target, item_ec);
		}
		else {
			fs::create_directories(target.parent_path(), item_ec);
			fs::copy_file(it->path(), target, fs::copy_options::overwrite_existing, item_ec);
		}
	}
}

void CopyRecentScanHistory(const fs::path& source, const fs::path& destination, size_t max_entries) {
	std::error_code ec;
	if (!fs::is_directory(source, ec)) {
		return;
	}

	std::vector<fs::directory_entry> sub_dirs;
	for (const fs::directory_entry& entry : fs::directory_iterator(source, ec)) {
		if (entry.is_directory(ec)) {
			sub_dirs.push_back(entry);
		}
	}

	if (sub_dirs.size() > max_entries) {
		std::nth_element(sub_dirs.begin(), sub_dirs.begin() + max_entries, sub_dirs.end(),
			[](const fs::directory_entry& lhs, const fs::directory_entry& rhs) {
				std::error_code lhs_ec, rhs_ec;
				return lhs.last_write_time(lhs_ec) > rhs.last_write_time(rhs_ec);
			});
		sub_dirs.resize(max_entries);
	}

	for (const fs::directory_entry& entry : sub_dirs) {
		CopyDirectoryInto(entry.path(), destination / entry.path().filename());
	}
}

std::string StageMetaDefenderEndpoint(const std::string& dos_drive) {
	if (dos_drive.empty()) {
		return {};
	}

	fs::path drive_root = fs::path(dos_drive + "\\");
	fs::path staging_root = drive_root / "In-Session-Scan";
	fs::path state_root = drive_root / "tools" / "state";
	fs::path malware_scan = state_root / "features" / "malware_scan";

	std::error_code ec;
	fs::remove_all(staging_root, ec);

	CopyDirectoryInto(state_root / "logs", staging_root / "logs");
	CopyDirectoryInto(malware_scan / "inprogress", staging_root / "features" / "malware_scan" / "inprogress");
	CopyRecentScanHistory(malware_scan / "scanhistory", staging_root / "features" / "malware_scan" / "scanhistory", 5);
	CopyDirectoryInto(GetLocalCrashDumpsPath(), staging_root / "CrashDumps");

	if (!fs::is_directory(staging_root, ec)) {
		return {};
	}
	return staging_root.string();
}

} // namespace

bool FlashManager::GenerateSupportPackage(std::shared_ptr<Response> res, std::shared_ptr<Request> req) {
	// Ref-counted Paragon mounter usage: released on the space-error path, by the background
	// worker when zipping finishes, or in the catch block if neither has happened yet.
	bool paragon_acquired = false;
	bool paragon_owned_by_worker = false;
	try {
		Utils::AcquireParagonMounter();
		paragon_acquired = true;
		gsp_data.clear();
		json11::Json::array selected_drives = Utils::ParseJson(req->content.string()).value()["data"].array_items();

		// Copy files in FAT32 partition.
		std::vector<std::string> fat32_logs{
			"/boot",
			"/efi",
		};
		std::vector<std::string> fat32_exclude_logs{};

		// Copy files in EXT4 partition.
		std::vector<std::string> ext4_logs{
			"/rw",
			"/rw/var/lib/dpkg/status",
		};
		std::vector<std::string> ext4_exclude_logs{
			"/rw/opt/ometadefender-drive/ui/*",
			"/rw/opt/ometadefender-drive/filetype_7z/*",
			"/rw/var/lib/apt/lists/*",
			"/rw/var/cache/*",
			"/rw/usr/lib/ometascan/*",
			"/rw/rw/swapfile/*",
			"/rw/usr/sbin/*",
			"/rw/usr/lib/*",
			"/rw/var/lib/drive/*",
			"/current/*",
			"/factory/*"
		};

		// Copy files in NTFS partition.
		// FD-7976: nothing else under /tools is collected -- /tools/state/logs reaches the SPP
		// through StageMetaDefenderEndpoint as In-Session-Scan\logs.
		std::vector<std::string> ntfs_logs{
			"/license",
			"/deployment_id.txt",
			// FD-6787: SMC pushes its own diagnostics (log, /var/log, /sys/class, smc-be
			// coredumps) directly onto this same NTFS partition at a fixed path, refreshed
			// on every SPP generation and on PC disconnect (mdd-drive-smc,
			// MddSync::MddWriter::writeFile, see smc/catalog/Spp/README.md §5.4). No live
			// SMC<->DTK link needed (supersedes the WinUSB-bridge design originally scoped
			// for this ticket, archived on branch FD-6787-winusb-archive) -- just include
			// the file if SMC has ever produced one. Fixed single filename, placed directly
			// at the partition root (no subfolder), so a missing file (never connected to an
			// SMC, or an older SMC firmware) is a normal case, not staged/checked here for
			// existence any differently than /license or /deployment_id.txt above.
			"/smc_diagnostics.tar.gz",
		};
		std::vector<std::string> ntfs_exclude_logs{
			// FD-7719: user data (drive path /data/settings/hashes.db3*) must not ship in the SPP.
			"/settings/hashes.db3*",
		};

		auto append_drive_letter = [](std::string drive_letter, const std::vector<std::string>& paths) -> std::vector<std::string> {
			std::vector<std::string> result;
			for (std::string path : paths) {
				result.push_back(drive_letter + path);
			}

			return result;
		};

		// FD-7555.1: no pre-check here any more. The space a drive needs is the size of the
		// finished archive, which is only knowable once it has been built -- so each drive's
		// process stages the zip on this PC, measures it, and reports a shortfall itself.

		for (json11::Json selected_drive : selected_drives) {
			std::string usb_serial_number = selected_drive["serial"].string_value();
			auto iter = std::find_if(_usbs_process.cbegin(), _usbs_process.cend(), [usb_serial_number](const auto& ele)->bool {
				return (ele.first == usb_serial_number);
			});

			if (iter != _usbs_process.cend()) {
				std::vector<std::string> to_copy;
				std::vector<std::string> to_exclude;

				json11::Json::object usb_obj = iter->second.GetUSBInfo().object_items();
				std::string destination_folder = usb_obj["dos_drive"].string_value() + "\\SupportPackage.zip";
				std::vector<std::pair<std::string, std::string>> files_to_copy;

				{
					DriveUtils::MountFat32Partition(usb_obj["physical_name"].string_value());
					std::string fat32_drive_letter = DriveUtils::GetFat32DriveLetter(usb_obj["physical_name"].string_value());
					std::vector<std::string> includes = append_drive_letter(fat32_drive_letter, fat32_logs);
					to_copy.insert(to_copy.end(), includes.begin(), includes.end());
					std::vector<std::string> excludes = append_drive_letter(fat32_drive_letter, fat32_exclude_logs);
					to_exclude.insert(to_exclude.end(), excludes.begin(), excludes.end());
				}

				{
					std::string ext4_drive_letter = DriveUtils::GetExt4DriveLetter(usb_obj["physical_name"].string_value());
					std::vector<std::string> includes = append_drive_letter(ext4_drive_letter, ext4_logs);
					to_copy.insert(to_copy.end(), includes.begin(), includes.end());
					std::vector<std::string> excludes = append_drive_letter(ext4_drive_letter, ext4_exclude_logs);
					to_exclude.insert(to_exclude.end(), excludes.begin(), excludes.end());
				}

				// FD-6787.1: once smc_diagnostics.tar.gz has actually been zipped into the SPP,
				// delete it from the drive so a stale copy doesn't keep getting re-collected on
				// every subsequent support-package generation -- SMC refreshes it on its own the
				// next time it runs (see the FD-6787 comment on ntfs_logs above). Only takes
				// effect once the archive completes (see cleanup_paths_on_success in
				// GenerateSupportPackageProcess) so a failed/cancelled run leaves it in place.
				std::vector<std::string> success_only_cleanup;
				{
					std::string ntfs_drive_letter = usb_obj["dos_drive"].string_value();
					std::vector<std::string> includes = append_drive_letter(ntfs_drive_letter, ntfs_logs);
					to_copy.insert(to_copy.end(), includes.begin(), includes.end());
					std::vector<std::string> excludes = append_drive_letter(ntfs_drive_letter, ntfs_exclude_logs);
					to_exclude.insert(to_exclude.end(), excludes.begin(), excludes.end());
					success_only_cleanup.push_back(ntfs_drive_letter + "/smc_diagnostics.tar.gz");
				}

				// Include the host-side DTK toolkit logs of every session
				// (%PROGRAMDATA%\MetaDefender\MetaDefenderDriveToolkit\Log\MetaDefenderDriveToolkit*.log).
				// FD-7976: each session writes its own MetaDefenderDriveToolkit_<time>.log (FD-6810), so
				// collecting only the current one loses the history needed to debug earlier runs.
				// Stage a copy of each onto the USB drive at
				//   <dos_drive>\MetaDefenderDriveToolkit\Log\<filename>
				// so that 7z (-spf2, which strips the drive letter) stores the entry as
				//   MetaDefenderDriveToolkit\Log\<filename>
				// inside the zip with the same file name as the original. The staging folder
				// is removed from the drive after the archive is built.
				// FD-8061: the staging folder is handed to 7z as ONE path, not one path per log. A
				// machine that has run the toolkit for a while holds hundreds of logs, and listing
				// each by name overran Windows' 32,767-character command-line limit (error 206), so
				// no archive was built at all.
				std::vector<std::string> staging_cleanup;
				{
					const fs::path src_log_dir = Utils::GetToolkitLogFilePath().parent_path();
					std::string dos_drive = usb_obj["dos_drive"].string_value(); // e.g. "D:"
					if (!dos_drive.empty()) {
						const fs::path staging_root = fs::path(dos_drive + "\\") / "MetaDefenderDriveToolkit";
						const auto staging = support_package::StageToolkitLogs(src_log_dir, staging_root);
						for (const std::string &warning : staging.warnings) {
							logWrite(LogLevel::warn, 0, simple_format("[GenerateSupportPackage] DTK logs: %", warning), {});
						}
						if (staging.found == 0) {
							logWrite(LogLevel::warn, 0, simple_format("[GenerateSupportPackage] DTK logs not staged: none found in '%'", src_log_dir.string()), {});
						}
						else {
							logMessage(simple_format("[GenerateSupportPackage] Staged % of % DTK log(s) from % -> %",
								staging.staged, staging.found, src_log_dir.string(), staging.logDir.string()));
						}
						if (staging.staged > 0) {
							to_copy.push_back(staging.logDir.string());
							staging_cleanup.push_back(staging_root.string());
						}
					}
					else {
						logWrite(LogLevel::warn, 0, "[GenerateSupportPackage] DTK logs not staged: the drive has no letter", {});
					}
				}

				std::string endpoint_staging = StageMetaDefenderEndpoint(usb_obj["dos_drive"].string_value());
				if (!endpoint_staging.empty()) {
					to_copy.push_back(endpoint_staging);
					staging_cleanup.push_back(endpoint_staging);
				}

				std::shared_ptr<GenerateSupportPackageProcess> gspp = std::make_shared<GenerateSupportPackageProcess>(usb_obj, destination_folder, to_copy, to_exclude, staging_cleanup, success_only_cleanup);
				gspp->Trigger();
				gsp_data[usb_serial_number] = gspp;
			}
		}

		std::thread([&]() {
			bool all_processes_done = false;
			while (!all_processes_done) {
				if (gsp_data.empty()) {
					break;
				}

				std::this_thread::sleep_for(std::chrono::milliseconds(100));
				all_processes_done = std::all_of(gsp_data.begin(), gsp_data.end(),
					[](const auto& pair) {
					return pair.second->IsDone();
				});
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(2000));
			gsp_data.clear();
			Utils::ReleaseParagonMounter();
		}).detach();
		paragon_owned_by_worker = true;

		json11::Json::object retVal{ {"message", "Generating support package in the background"} };
		res->write(StatusCode::success_ok, json11::Json(retVal).dump(), JsonHeader());
		return true;
	}
	catch (const std::exception& ec) {
		if (paragon_acquired && !paragon_owned_by_worker)
			Utils::ReleaseParagonMounter();
		logError(ec.what(), 0);
		json11::Json::object payload{ {"error", std::string(ec.what())} };
		res->write(StatusCode::client_error_bad_request, json11::Json(payload).dump(), JsonHeader());
		return false;
	}

	return true;
}

bool FlashManager::CancelGenerateSupportPackage(std::shared_ptr<Response> res, std::shared_ptr<Request> req) {
	try {
		for (auto &pair : gsp_data) {
			pair.second->Stop();
		}

		bool all_processes_done = false;
		while (!all_processes_done) {
			if (gsp_data.empty()) {
				break;
			}

			all_processes_done = std::all_of(gsp_data.begin(), gsp_data.end(),
				[](const auto& pair) { return pair.second->IsDone(); });
		}

		gsp_data.clear();

		json11::Json::object retVal{};
		retVal["cancel_success"] = true;
		retVal["message"] = "Support package generation was cancelled successfully.";
		res->write(StatusCode::success_ok, json11::Json(retVal).dump(), JsonHeader());
		return true;
	}
	catch (const std::exception& ec) {
		logError(ec.what(), 0);
		json11::Json::object payload{ {"error", std::string(ec.what())} };
		res->write(StatusCode::client_error_bad_request, json11::Json(payload).dump(), JsonHeader());
		return false;
	}
}

bool FlashManager::GenerateSupportPackageProgress(std::shared_ptr<Response> res, std::shared_ptr<Request> req) {
	try {
		json11::Json::array infos;
		for (auto it = gsp_data.begin(); it != gsp_data.end(); ++it) {
			infos.push_back(it->second->GetStatus());
		}
		res->write(json11::Json(infos).dump(), JsonHeader());
		return true;
	}
	catch (const std::exception& ec) {
		for (auto &pair : gsp_data) {
			pair.second->Stop();
		}
		gsp_data.clear();

		logError(ec.what(), 0);
		json11::Json::object payload{ {"error", "The report generation was interrupted. Please check your USB."} };
		res->write(StatusCode::client_error_bad_request, json11::Json(payload).dump(), JsonHeader());
		return false;
	}
}

bool FlashManager::SelectDrive(std::shared_ptr<Response> res, std::shared_ptr<Request> req)
{
    try {
        auto reqbody_obj = Utils::ParseJson(req->content.string()).value().object_items();
        auto selected_drive = reqbody_obj["selected_drive"].string_value();
        auto iter = std::find_if(_usbs_process.cbegin(), _usbs_process.cend(), [selected_drive](const auto& ele)->bool {
            return (ele.first == selected_drive);
            });

        if (iter != _usbs_process.cend()) {
            auto usb_obj = iter->second.GetUSBInfo().object_items();
            std::string dos_drive = usb_obj["dos_drive"].string_value();
            ScanReport scan_report(dos_drive, usb_obj["serial"].string_value());
            json11::Json::object retVal{ {"serial", usb_obj["serial"].string_value()},
                                         {"dos_drive", usb_obj["dos_drive"].string_value()},
                                         {"model", usb_obj["model"].string_value()},
                                         {"report", scan_report.SelectDrive()} };
            res->write(StatusCode::success_ok, json11::Json(retVal).dump(), JsonHeader());
            return true;
        }

        res->write(StatusCode::client_error_not_found, JSError("selected drive not found"), JsonHeader());
        return false;
    }
	catch (const std::filesystem::filesystem_error& ex) {
		std::string error_message = ex.what();
		std::string prefix_to_remove = "directory_iterator::directory_iterator: ";
		size_t pos = error_message.find(prefix_to_remove);
		if (pos != std::string::npos) {
			error_message.erase(pos, prefix_to_remove.length());
		}

		json11::Json::object payload{ {"error", error_message} };
		res->write(StatusCode::client_error_bad_request, json11::Json(payload).dump(), JsonHeader());
		return false;
	}
    catch (const std::exception& ec) {
        logError(ec.what(), 0);
        json11::Json::object payload{ {"error", std::string(ec.what())} };
        res->write(StatusCode::client_error_bad_request, json11::Json(payload).dump(), JsonHeader());
        return false;
    }
}

bool FlashManager::UpdateEngines(std::shared_ptr<Response> res, std::shared_ptr<Request> req)
{
	// FD-6728 (Copilot review): bail out before touching the shared update-source
	// globals if a check/download is already running, so a concurrent request
	// can't rewrite updateSource / ROOT_URL out from under the in-flight update.
	if (_engine_updater.CurState() != OnlineUpdater::State::IDLE) {
		res->write(StatusCode::client_error_bad_request,
			JSError("Engines update is still in progress"), JsonHeader());
		return false;
	}

	_engine_updater.SetState(OnlineUpdater::State::CHECKING);

	std::set<std::string> linuxEngineRegexes;

	// FD-6728: in one locked pass collect each drive's licensed engine regex and
	// its Central Management url. Unenrolled drives (empty url) are ignored; only
	// the url defines the CM source here, since engine downloads hit
	// <url>/console/... and never use the registration code, so two drives that
	// share a url share the same engine source.
	std::string cmRootUrl;      // the single CM url shared by every enrolled drive
	bool conflictingCm = false; // two enrolled drives point to different CMs
	std::string cmRegCode; // the registration code of the first enrolled drive
	std::string cmDeploymentId; // the deployment id of the first enrolled drive
	std::vector<cm_update_pref::EngineDrive> engineDrives; // FD-7297: whether each drive lets engines come from its CM
	{
		std::lock_guard<std::mutex> lock(_mUsbProcess);
		for (auto &[serial, usbProcess] : _usbs_process) {
			auto engineRegex = usbProcess.GetLicensedEngineRegex();
			if (engineRegex.size() > 0)
				linuxEngineRegexes.insert(engineRegex.begin(), engineRegex.end());

			const auto enrollment = usbProcess.GetEnrollmentInfo();
			auto url = enrollment["url"].string_value();
			engineDrives.push_back({ url, enrollment[cm_update_pref::kUpdateFromCm][cm_update_pref::kEngineUpdate].bool_value(),
				cm_update_pref::IsReadableEnrollment(enrollment) });
			if (url.empty())
				continue;
			if (url.back() != '/')
				url.push_back('/');
			if (cmRootUrl.empty())
				cmRootUrl = url;
			else if (cmRootUrl != url)
				conflictingCm = true;
			auto regCode = usbProcess.GetEnrollmentInfo()["registration_code"].string_value();
			if (cmRegCode.empty())
				cmRegCode = regCode;
			auto deploymentId = usbProcess.GetUSBInfo()["deployment_id"].string_value();
			if (cmDeploymentId.empty())
				cmDeploymentId = deploymentId;
		}
	}

	/* FD-7297: CENTRAL MANAGEMENT FIRST, the public OPSWAT dl server only when CM may not be used (cm_update_pref::
	 * PlanEngineSource). This replaces FD-6728's order -- dl first, CM only when dl was unreachable -- which sent a drive
	 * whose site manages its engines on CM to the internet whenever the internet happened to answer. CM is used when every
	 * enrolled drive points at one CM, allows it ("Engines and Technologies") and could be read; a CM so chosen that then
	 * fails is reported, not swapped for dl. GetMetadescriptor fetches the metadescriptor for the active source and caches
	 * it, so it doubles as the reachability probe. */
	const auto engineSource = cm_update_pref::PlanEngineSource(cm_update_pref::EvaluateEnginesFromCm(engineDrives), conflictingCm);
	if (engineSource.source == cm_update_pref::EngineSource::OpswatDl) {
		logWrite(LogLevel::info, 0, simple_format("[UpdateEngines] Central Management not used (%), updating engines from the OPSWAT update server",
			engineSource.conflictingCm ? "enrolled drives point at different CMs" : cm_update_pref::EnginesFromCmName(engineSource.cmEligibility)), nullptr);
		OnlineUpdater::updateSource = OnlineUpdater::UpdateSource::UPDATE_DL;
		if (!_engine_updater.GetMetadescriptor()) {
			res->write(StatusCode::client_error_bad_request, JSError(cm_update_pref::DlUnreachableMessage(engineSource)), JsonHeader());
			_engine_updater.SetState(OnlineUpdater::State::IDLE);
			return false;
		}
	} else {
		logWrite(LogLevel::info, 0, simple_format("[UpdateEngines] updating engines from Central Management %", cmRootUrl), nullptr);
		OnlineUpdater::updateSource = OnlineUpdater::UpdateSource::CENTRAL_MGMT;
		CentralManagementUpdate::ROOT_URL = cmRootUrl;
		std::string error;
		if (!_engine_updater.GetMetadescriptor(std::nullopt, &error)) {
			res->write(StatusCode::server_error_service_unavailable, JSError(error.empty() ? "Failed to check new engines from Central Management." : error), JsonHeader());
			_engine_updater.SetState(OnlineUpdater::State::IDLE);
			return false;
		}

		// FD-6888.1: CM only started serving the engine-availability endpoint at
		// 10.7.26080 -- on an older on-prem CM it 404s, which used to surface as a
		// hard failure below and block the whole update, even though the CM/engines
		// are otherwise fine. Gate the call on CM's reported version and skip the
		// check cleanly on older/unknown CMs, same as the pre-FD-6888 behavior.
		constexpr const char *kMinCmVersionForEngineAvailability = "10.7.26080";
		std::string cmVersion = _engine_updater.GetCmVersion(cmRootUrl, cmRegCode);
		if (cmVersion.empty()) {
			logWrite(LogLevel::info, 0, simple_format("[UpdateEngines] could not determine CM version from %; skipping engine availability check", cmRootUrl), nullptr);
		} else if (!Utils::IsNewer(cmVersion, kMinCmVersionForEngineAvailability, true)) {
			logWrite(LogLevel::info, 0, simple_format("[UpdateEngines] CM % predates %; skipping engine availability check", cmVersion, kMinCmVersionForEngineAvailability), nullptr);
		} else {
			auto checkRes = _engine_updater.CheckEngineAvailability(cmRootUrl, cmDeploymentId, cmRegCode);
			if (!checkRes.ok) {
				// Distinct message for a request-level failure (transport error or
				// non-2xx). For 5xx, surface CM's advisory XF-Retry-After hint so
				// the caller knows when to retry — per the API contract at
				// https://opswat.atlassian.net/wiki/spaces/MF/pages/5453676820.
				std::string reason = HCurl::httpErrorMessage(checkRes.httpCode);
				if (reason.empty())
					reason = "Failed to check available engines from Central Management.";
				if (checkRes.httpCode >= 500 && checkRes.httpCode < 600 && !checkRes.retryAfter.empty())
					reason += simple_format(" Please retry after % seconds.", checkRes.retryAfter);
				res->write(StatusCode::server_error_service_unavailable, JSError(reason), JsonHeader());
				_engine_updater.SetState(OnlineUpdater::State::IDLE);
				return false;
			}
			auto availability = OnlineUpdater::AllEnginesAvailable(checkRes.body);
			if (availability == OnlineUpdater::EngineAvailability::UNAVAILABLE) {
				res->write(StatusCode::server_error_internal_server_error,
					JSError("One or more engine packages are not ready."), JsonHeader());
				_engine_updater.SetState(OnlineUpdater::State::IDLE);
				return false;
			} else if (availability == OnlineUpdater::EngineAvailability::EMPTY) {
				res->write(StatusCode::server_error_internal_server_error,
						JSError("No engine packages found. Please make sure Updates/Modules setting is properly configured."), JsonHeader());
				_engine_updater.SetState(OnlineUpdater::State::IDLE);
				return false;
			}
		}
	}

	ScheduleTask([this, linuxEngineRegexes]() mutable {
		if (linuxEngineRegexes.empty()) {
			linuxEngineRegexes = {
				"7z_.*_linux",
				"agatha_.*_linux",
				"ahnlab_.*_linux",
				"avira_.*_linux",
				"bitdefender_.*_linux",
				"crowdstrike_.*_linux",
				"dlp_.*_linux",
				"eset_.*_linux",
				"filetype_.*_linux",
				"k7_.*_linux",
				"mcafee_.*_linux",
				"oesis_.*_linux",
				"quickheal_.*_linux"
			};
		}

		std::set<std::string> windowsEngineRegexes{
			"bitdefender_.*_windows",
			"eset_.*_windows",
			"agatha_.*_windows"
		};
		_engine_updater.DownloadEnginePackages(linuxEngineRegexes, windowsEngineRegexes, OnlineUpdater::CleanupMode::ASYNC);
	});

    res->write(JSSUCESSFULL("Trigger update successfully"), JsonHeader());
    return true;
}

bool FlashManager::GetEnginesUpdatingStatus(std::shared_ptr<Response> res, std::shared_ptr<Request> req)
{
    auto status = _engine_updater.GetStatus();
    res->write(status.dump(), JsonHeader());
    return true;
}

bool FlashManager::GetSyncSettingsStatus(std::shared_ptr<Response> res, std::shared_ptr<Request> req)
{
    std::lock_guard<std::mutex> lock(_mUsbProcess);
    json11::Json::array result;
    for (const auto &[serial, usb] : _usbs_process) {
        result.push_back(json11::Json::object{
            { "serial", serial },
            { "heartbeat_running", usb.IsHeartbeatRunning() }
        });
    }
	if (!result.empty()) {
		// For Kiosk integration, there should be only one drive, so just return the first one.
		res->write(json11::Json(result.front()).dump(), JsonHeader());
	}
	else {
		res->write(json11::Json(json11::Json::object{
			{ "serial", "" },
			{ "heartbeat_running", false }
		}).dump(), JsonHeader());
	}
    return true;
}

/* FD-5805 / FD-7838: DTK-side of the customer's Skip by Hash import. The DTK validates the CSV
 * and writes it, normalized, to <drive>/settings/whitelist.csv -- /data/settings/whitelist.csv on
 * the booted drive, where the MDD backend imports it into its Skip-by-Hash list. One drive per
 * call (Binh, FD-5805). Import only: the DTK never edits or removes entries; a new import replaces
 * the file, and the list itself is managed from OPSWAT Central Management or on the booted drive.
 *
 * Contract (numeric fields are emitted as int -- json11::Json has no int64_t overload):
 *   POST /whitelist         body: { "serial": "...", "csv_content": "..." }
 *     - Validates the CSV (WhitelistCsv::Validate); 422 { error, line } refuses the whole file,
 *       nothing is written.
 *     - Writes WhitelistCsv::Serialize(rows) to settings/whitelist.csv, replacing any previous
 *       file. 200 { serial, rows, replaced }.
 *   GET  /whitelist/status  200 { results: [ { serial, file_present, rows, modified_at } ] }
 *                           for every known drive; modified_at is Unix seconds, 0 without a file.
 *   404 { error: "drive not found" } when `serial` is not a known drive; 500 { error } when the
 *   file could not be written. */
bool FlashManager::UploadWhitelist(std::shared_ptr<Response> res, std::shared_ptr<Request> req) {
    try {
        auto jsonBody = Utils::ParseJson(req->content.string()).value();
        const auto serial = jsonBody["serial"].string_value();
        if (serial.empty()) {
            res->write(StatusCode::client_error_bad_request, JSError("serial is empty"), JsonHeader());
            return false;
        }

        auto validation = WhitelistCsv::Validate(jsonBody["csv_content"].string_value());
        if (!validation.Succeeded()) {
            json11::Json::object payload{
                { "error", validation.error },
                { "line", static_cast<int>(validation.line_number) },
            };
            res->write(StatusCode::client_error_unprocessable_entity,
                    json11::Json(payload).dump(), JsonHeader());
            return false;
        }
        const auto csv = WhitelistCsv::Serialize(validation.rows);

        std::lock_guard<std::mutex> lock(_mUsbProcess);
        auto usb_iter = _usbs_process.find(serial);
        if (usb_iter == _usbs_process.end()) {
            res->write(StatusCode::client_error_not_found, JSError("drive not found"), JsonHeader());
            return false;
        }
        auto write_result = usb_iter->second.WriteWhitelist(csv, static_cast<int64_t>(validation.rows.size()));
        if (!write_result.error.empty()) {
            res->write(StatusCode::server_error_internal_server_error,
                    JSError(write_result.error), JsonHeader());
            return false;
        }
        if (validation.dropped > 0) {
            // FD-7906: the file held more unique hashes than the list allows; the first 100,000
            // went to the drive, the rest did not. Logged here because the UI only shows a count.
            logWrite(LogLevel::info, 0, simple_format(
                    "[UploadWhitelist] % unique hash(es) past the %-entry limit were not written to %",
                    validation.dropped, write_result.rows, serial), {});
        }
        json11::Json::object payload{
            { "serial", serial },
            { "rows", static_cast<int>(write_result.rows) },
            { "dropped", static_cast<int>(validation.dropped) },
            { "replaced", write_result.replaced },
        };
        res->write(StatusCode::success_ok, json11::Json(payload).dump(), JsonHeader());
        return true;
    } catch (const std::exception &ec) {
        logError(ec.what(), 0);
        res->write(StatusCode::server_error_internal_server_error, JSError(ec.what()), JsonHeader());
        return false;
    }
}

bool FlashManager::GetWhitelistStatus(std::shared_ptr<Response> res, std::shared_ptr<Request> req) {
    try {
        std::lock_guard<std::mutex> lock(_mUsbProcess);
        json11::Json::array results;
        for (const auto &[serial, usb] : _usbs_process) {
            const auto status = usb.GetWhitelistStatus();
            results.push_back(json11::Json::object{
                { "serial", serial },
                { "file_present", status.file_present },
                { "rows", static_cast<int>(status.rows) },
                { "modified_at", static_cast<int>(status.modified_at) },
            });
        }
        res->write(StatusCode::success_ok,
                json11::Json(json11::Json::object{ { "results", results } }).dump(), JsonHeader());
        return true;
    } catch (const std::exception &ec) {
        logError(ec.what(), 0);
        res->write(StatusCode::server_error_internal_server_error, JSError(ec.what()), JsonHeader());
        return false;
    }
}

bool FlashManager::CopyEnginesToUSB(std::shared_ptr<Response> res, std::shared_ptr<Request> req)
{
    _selectedDrivesSerial.clear();//should protect with mutex
    auto uiSelectedDrives = Utils::ParseJson(req->content.string()).value()["selected_drives"].array_items();
    for (const auto& element : uiSelectedDrives) {
        if (_usbs_process.find(element.string_value()) != _usbs_process.end())
            _selectedDrivesSerial.emplace(element.string_value());
    }
    if (_selectedDrivesSerial.empty()) {
        res->write(SimpleWeb::StatusCode::client_error_not_found, JSError("invalid selected drives id"), JsonHeader());
        return false;
    }

	res->write(CopyEnginesToUSBImpl(_selectedDrivesSerial).dump(), JsonHeader());
    return true;
}

bool FlashManager::CopyEnginesToUSBStatus(std::shared_ptr<Response> res, std::shared_ptr<Request> req)
{
    json11::Json::array infos;
    std::lock_guard<std::mutex> lock(_mUsbProcess);
    if (_usbs_process.empty()) {
        res->write(StatusCode::client_error_not_found, JSError("No valid drives found"), JsonHeader());
        return false;
    }
    for (const auto& serial : _selectedDrivesSerial) {
        if (_usbs_process.count(serial) <= 0)
            continue;
        infos.push_back(json11::Json::object{
            {"serial", serial},
            {"status", _usbs_process.at(serial).GetStatus()}
        });
    }
    res->write(json11::Json(infos).dump(), JsonHeader());
    return true;
}

bool FlashManager::GetBitlockerRecoverKey(std::shared_ptr<Response> res, std::shared_ptr<Request> req)
{
    auto query_strings = req->parse_query_string();
    auto serial = query_strings.find("serial")->second;
    auto process_iter = _usbs_process.find(serial);
    if (process_iter == _usbs_process.end()) {
        res->write(StatusCode::client_error_bad_request, JSERR("Cannot find serial"), JsonHeader());
        return false;
    }
    auto [success, output] = process_iter->second.GetBitlockerRocoverKey();
    if (!success) {
        res->write(StatusCode::server_error_internal_server_error, output.dump(), JsonHeader());
        return false;
    }
    res->write();
    return true;
}

bool FlashManager::CheckToolkitUpdate(std::shared_ptr<Response> res, std::shared_ptr<Request> req)
{
    try {
        auto data = ToolkitUpgrade::CheckToolkitUpdate();
        res->write(data.dump(), JsonHeader());
        return true;
    }
    catch (std::exception& ec) {
        logError(ec.what(), 0);
        res->write(StatusCode::server_error_internal_server_error, JSError("Server error"), JsonHeader());
        return false;
    }
}

bool FlashManager::DownloadToolkitUpdate(std::shared_ptr<Response> res, std::shared_ptr<Request> req)
{
    ScheduleTask([]() {
        ToolkitUpgrade::GetToolkitUpdate();
    });
    res->write(JSSUCESSFULL("Trigger update successfully"), JsonHeader());
    return true;
}

bool FlashManager::ToolkitUpdateStatus(std::shared_ptr<Response> res, std::shared_ptr<Request> req)
{
    res->write(ToolkitUpgrade::ToolkitUpdateStatus().dump(), JsonHeader());
    return true;
}

// FD-7785: launching the apply script, separated from the HTTP handler so the unified update can
// run it as the last step of its toolkit half. Detached by design -- the script stops this
// process, swaps the files and relaunches, so there is nothing to wait for.
bool FlashManager::ApplyToolkitUpdateInternal()
{
    const auto currentToolkitPath = std::filesystem::current_path();
	const auto scriptPath = currentToolkitPath / g_toolkitUpgradePath / "MetaDefenderDriveToolkit" / "scripts" / "apply-toolkit-update.ps1";
    const auto updatePath = currentToolkitPath / g_toolkitUpgradePath / "MetaDefenderDriveToolkit";
    logWrite(LogLevel::info, 0, simple_format("[ApplyToolkitUpdate] start run ps1 script, from version: %", ToolkitUpgrade::ToolkitFileVersion()), {});
    auto cmd = simple_format(
        "Start-Process -FilePath powershell.exe -WorkingDirectory '%' -WindowStyle Hidden "
        "-ArgumentList '-NoProfile','-ExecutionPolicy','Bypass','-File','\"%\"','\"%\"','\"%\"'",
        currentToolkitPath.string(), scriptPath.string(), currentToolkitPath.string(), updatePath.string());
    if (Utils::PowerShell(cmd)) {
        logWrite(LogLevel::info, 0, "[ApplyToolkitUpdate]", "ps1 launched");
        return true;
    }
    logWrite(LogLevel::error, 0, "[ApplyToolkitUpdate]", "failed to launch ps1");
    return false;
}

bool FlashManager::ApplyToolkitUpdate(std::shared_ptr<Response> res, std::shared_ptr<Request> req)
{
    res->write(JSSUCESSFULL("Trigger update successfully"), JsonHeader());
    ApplyToolkitUpdateInternal();
    return true;
}

/* ── FD-7785: one update action ──────────────────────────────────────────────────────────
   MD Drive images and the toolkit are released as a pair: an image must only be installed by
   a toolkit that is already current. Two separate actions let a user install a new image on an
   old toolkit, so they are unified here -- toolkit first, then image, with the toolkit restart
   in between.

   The pre-check is the substance of this. Users are already running the old two-action
   mechanism and may have done part of the work; nothing that is already downloaded and
   verified may be fetched a second time.                                                      */

json11::Json FlashManager::ComputeUnifiedUpdatePlan(bool refresh)
{
	// Only an explicit check reaches the update server. Without a refresh both halves are read
	// from what the last check left behind -- the manifest in upgrade/ and the cached toolkit
	// descriptor -- so opening the screen, or re-reading the plan after a run, costs nothing.
	bool connected = true;
	bool unreachable = false; // FD-8140: the check failed because it never got to the server
	std::string failure; // FD-8086: why the check failed, in the ribbon's words
	if (refresh) {
		auto manifest = CheckImageManifest();
		Upgrade::LogIfManifestStale(manifest, "UnifiedUpdate");
		connected = manifest["http_code"].int_value() == 200;
		if (!connected) {
			// Only this kind of failure is worth asking again about: a 404, a 500 or a missing server
			// address answers the same way next time, and stays on screen as it is.
			unreachable = update_check::IsUnreachable(manifest["curl_code"].int_value());
			failure = Upgrade::DescribeCheckFailure(manifest);
			logError(simple_format("[UnifiedUpdate] check failed, http_code: %, curl_code: %",
				manifest["http_code"].int_value(), manifest["curl_code"].int_value()), 0);
		} else {
			// Remembered for the life of the process: the plan read from disk cannot tell
			// "current" from "never asked", and without this the screen has to stay silent about
			// being up to date until the user checks again -- even though the app shell already
			// checked at launch.
			_unified_checked = true;
		}
	}

	const std::string image_current = _upgrade.GetDDpkgVersion("current/mdd-dd.yml");
	// FD-8036: what the server is offering comes from the check manifest. The run manifest beside
	// it describes whatever package is already in upgrade/, which is a different question and is
	// asked separately below.
	const std::string image_latest = _upgrade.GetDDpkgVersion(Upgrade::GetOfferedManifestPath());

	// "No image work" covers both "already newest" and "no manifest yet" -- an absent or older
	// latest means the last check found nothing to move to.
	bool image_download = false;
	bool image_extract = false;
	bool image_install = false;
	if (!image_latest.empty() && Utils::IsNewer(image_latest, image_current, false)) {
		// Three states, not two. A manifest alone proves nothing, so what counts is what is
		// actually on disk: an extracted image, a downloaded package, or neither.
		std::error_code ec;
		const std::string manifest = Upgrade::GetRunManifestPath();
		const std::string image_path = _upgrade.GetUpgradeImg();
		/* FD-8036: and what is on disk only counts if it is the version being offered. The two
		   manifests can disagree -- a package fetched for 4.4.11 while the server has since moved
		   to 4.5.0 -- and reading the artifacts against the run manifest alone would report
		   "4.5.0 is already downloaded, it will be installed" about 4.4.11 bytes. A disagreement
		   means the download is stale, so it is fetched again. */
		const std::string image_staged = _upgrade.GetDDpkgVersion(manifest);
		/* FD-8036: "an extracted image is there" is answered by looking, not by hashing it. This
		   runs on every plan read, and the UI reads the plan while an update is in flight --
		   VerifyDriveImage here cost 73 seconds on a 3.7 GB image and kept its files open, which
		   is what made the install's own rename fail. The hash still happens, in
		   InstallDownloadedImage, where it decides something. Being wrong here only means the
		   screen says "will be installed" about an image the install then rejects -- the same
		   answer, a few seconds later, instead of an update that could not run at all. */
		if (image_staged != image_latest) {
			image_download = true;
		} else if (fs::exists(image_path, ec) && !fs::is_empty(image_path, ec)) {
			image_install = true;
		} else if (Upgrade::IsDrivePackageComplete(manifest, _upgrade.GetUpgradeFolder() + "mdd-dd.tgz")) {
			// Fetched by the toolkit that ran before the restart. Only the size is checked here;
			// the run hashes it before extracting, and falls back to downloading if it is wrong.
			image_extract = true;
		} else {
			image_download = true;
		}
	}

	/* FD-8036: the toolkit half must not be able to take the whole plan down with it.
	   An upgrade server missing MetaDefenderDriveToolkit.yml answered 404 with an HTML page, which
	   was written over the descriptor; parsing it threw yaml-cpp's "illegal map value" out of
	   here, so GET /update/all returned 500 on every call. The image half was perfectly
	   answerable, but the Updates screen got nothing at all and sat on whatever it had -- a user
	   who had just finished installing an image was still being told to install it. A toolkit half
	   nobody can read is reported as "nothing to do" rather than as no answer. */
	json11::Json::object toolkit_info;
	try {
		toolkit_info = (refresh ? ToolkitUpgrade::CheckToolkitUpdate()
								: ToolkitUpgrade::CachedToolkitUpdate()).object_items();
	}
	catch (const std::exception &toolkit_ec) {
		logError(simple_format("[UnifiedUpdate] toolkit half unreadable, reporting the image half only: %",
			toolkit_ec.what()), 0);
	}
	const std::string toolkit_current = toolkit_info.count("current_version")
		? toolkit_info["current_version"].string_value() : ToolkitUpgrade::ToolkitFileVersion();
	const std::string toolkit_latest = toolkit_info["new_version"].string_value();

	bool toolkit_download = false;
	bool toolkit_apply = false;
	if (toolkit_info["isAvailable"].bool_value()) {
		toolkit_apply = true;
		// Entering the toolkit sequence late is supported: it is already split into
		// download/verify/extract/apply, so a package that still verifies skips the download.
		toolkit_download = !ToolkitUpgrade::VerifyToolkitUpdatePackage();
	}

	// Both release notes travel with the plan. Merging the two screens must not cost the user the
	// ability to read what an update contains before starting it.
	//
	// The note that matters is the one for the version being offered, and that lives in upgrade/
	// beside the manifest -- current/release-note.html describes what is already installed, and on
	// a fresh install does not exist at all. Downloaded here if absent so this endpoint does not
	// depend on /check/update having run first.
	std::string image_notes;
	if (image_download || image_install) {
		const std::string upgrade_note = _upgrade.GetUpgradeFolder() + "release-note.html";
		std::error_code note_ec;
		if (!fs::exists(upgrade_note, note_ec) && _upgrade.ImageSource() != cm_image::Source::Cm) {
			const std::string url = _upgrade.GetUpgradeUrl();
			if (!url.empty()) {
				_upgrade.DownloadFile(url + "release-note.html", upgrade_note);
			}
		}
		// FD-8086: a note left in upgrade/ by an earlier update-server check describes whatever that
		// check offered, not the image CM is serving.
		if (_upgrade.ImageSource() != cm_image::Source::Cm)
			image_notes = Utils::LoadReleaseNotes(upgrade_note);
	}
	if (image_notes.empty()) {
		image_notes = Utils::LoadReleaseNotes("current/release-note.html");
	}

	return json11::Json::object{
		{ "image", json11::Json::object{
			{ "current_version", image_current },
			{ "latest_version", image_latest },
			{ "download", image_download },
			{ "extract", image_extract },
			{ "install", image_install },
			{ "contentHTML", image_notes } } },
		{ "toolkit", json11::Json::object{
			{ "current_version", toolkit_current },
			{ "latest_version", toolkit_latest },
			{ "download", toolkit_download },
			{ "apply", toolkit_apply },
			{ "contentHTML", toolkit_info["contentHTML"] } } },
		{ "up_to_date", !image_download && !image_extract && !image_install && !toolkit_apply },
		{ "connection_status", connected },
		{ "unreachable", unreachable },
		{ "checked", _unified_checked.load() },
		// The dashboard ribbon is driven from this plan now that the UI no longer calls
		// /check/update, so the wording stays here rather than in the UI.
		{ "ribbon", failure },
	};
}

bool FlashManager::CheckUnifiedUpdate(std::shared_ptr<Response> res, std::shared_ptr<Request> req)
{
	try {
		res->write(StatusCode::success_ok, ComputeUnifiedUpdatePlan(false).dump(), JsonHeader());
		return true;
	}
	catch (const std::exception &ec) {
		logError(ec.what(), 0);
		res->write(StatusCode::server_error_internal_server_error, JSError(ec.what()), JsonHeader());
		return false;
	}
}

// The explicit "Check for Update" action: fetches the image manifest and the toolkit descriptor,
// then returns the same plan shape. Kept separate from GET so that merely opening the screen
// never blocks on the network, and a failed check is visibly a failed check.
bool FlashManager::RefreshUnifiedUpdate(std::shared_ptr<Response> res, std::shared_ptr<Request> req)
{
	try {
		res->write(StatusCode::success_ok, ComputeUnifiedUpdatePlan(true).dump(), JsonHeader());
		return true;
	}
	catch (const std::exception &ec) {
		logError(ec.what(), 0);
		res->write(StatusCode::server_error_internal_server_error, JSError(ec.what()), JsonHeader());
		return false;
	}
}

bool FlashManager::HalfSettled(const UnifiedHalf &half)
{
	return half.stage.empty() || half.stage == "idle" || half.stage == "completed" ||
		   half.stage == "failed" || half.stage == "toolkit_ready";
}

void FlashManager::SetHalfStage(UnifiedHalf &half, const std::string &stage, int percent, const std::string &error)
{
	std::lock_guard<std::mutex> lock(_unified_mtx);
	SetHalfStageLocked(half, stage, percent, error);
}

void FlashManager::SetImageStage(std::uint64_t generation, const std::string &stage, int percent,
	const std::string &error)
{
	std::lock_guard<std::mutex> lock(_unified_mtx);
	if (_unified_generation.load() != generation) {
		return;
	}
	SetHalfStageLocked(_unified_image, stage, percent, error);
}

void FlashManager::SetHalfStageLocked(UnifiedHalf &half, const std::string &stage, int percent, const std::string &error)
{
	// Recorded on the way past: a failure reports only "failed", and the UI needs the position
	// to mark the step that broke rather than every step.
	if (stage != "failed" && stage != "completed" && stage != "idle" && !stage.empty()) {
		half.last_stage = stage;
	}
	half.stage = stage;
	half.percent = percent;
	if (!error.empty()) {
		half.error = error;
	}
	logWrite(LogLevel::info, 0,
		simple_format("[UnifiedUpdate] % stage % (%)", &half == &_unified_toolkit ? "toolkit" : "image",
			stage, percent),
		error.empty() ? json11::Json() : json11::Json(error));
}

void FlashManager::SetUnifiedStage(const std::string &stage, int percent, const std::string &error)
{
	SetHalfStage(_unified_toolkit, stage, percent, error);
}

// The image half. Runs on this toolkit only when no toolkit update is pending; otherwise it runs
// after the restart, on the new one.
void FlashManager::SetUnifiedPlanSteps(bool toolkit_download, bool toolkit_apply, bool image_download, bool image_install)
{
	std::lock_guard<std::mutex> lock(_unified_mtx);
	_unified_do_toolkit_download = toolkit_download;
	_unified_do_toolkit_apply = toolkit_apply;
	_unified_do_image_download = image_download;
	_unified_do_image_install = image_install;
}

// The image half as it runs on the OLD toolkit, alongside the toolkit's own update: fetch the
// package and stop. Verifying and extracting are left to the new toolkit, on the principle that
// only a current toolkit should be the one to install an image.
//

// The image half as it runs on the NEW toolkit. A package may have survived the restart, so it is
// tried before spending another download on it.
void FlashManager::RunUnifiedImageStage(bool download, bool extract, bool install, std::uint64_t generation)
{
	if (install) {
		SetImageStage(generation, "image_install", 100);
		if (!InstallDownloadedImage()) {
			SetImageStage(generation, "failed", 100, "Failed to install the downloaded MetaDefender Drive image.");
			return;
		}
		SetImageStage(generation, "completed", 100);
		return;
	}
	if (!download && !extract) {
		SetImageStage(generation, "completed", 100);
		return;
	}

	SetImageStage(generation, "image_verify_package", 0);
	/* FD-8036: a package left from an earlier version must not be tried at all.
	 *
	 * The attempt below asks "does the package in upgrade/ verify against the run manifest?", and
	 * since the two were fetched together the answer is yes -- even when the server has moved on
	 * and this run exists to fetch something newer. It would then install the OLD version and fall
	 * straight through to "completed": the user asked for 4.5.0, got 4.4.11, and was told it
	 * worked. Separating the check manifest from the run manifest is what made that reachable, so
	 * the versions are compared here before anything is installed. */
	const std::string staged_version = _upgrade.GetDDpkgVersion(Upgrade::GetRunManifestPath());
	const std::string offered_version = _upgrade.GetDDpkgVersion(Upgrade::GetOfferedManifestPath());
	const bool staged_is_stale = (staged_version != offered_version);
	if (staged_is_stale) {
		logWrite(LogLevel::info, 0, simple_format("[UnifiedUpdate] discarding the package staged for"
			" % -- % is being offered", staged_version, offered_version), {});
	}
	/* FD-7982.1: this first failure is NOT reported. It is the question "did a usable package
	 * survive the restart?", and no is an ordinary answer -- the download below is the response to
	 * it. Only the attempt after a fresh download has anything to tell the user. */
	std::string discarded_error;
	std::string discarded_stage;
	if (staged_is_stale || !InstallDownloadedPackage(discarded_error, discarded_stage)) {
		// Incomplete, stale or absent -- the download was cut off by the restart, never ran, or
		// belongs to a version that is no longer the one being offered. The old file is removed
		// rather than appended to: there is no resume, so keeping it only risks verifying a mix of
		// two versions.
		std::error_code ec;
		fs::remove(_upgrade.GetUpgradeFolder() + "mdd-dd.tgz", ec);

		SetImageStage(generation, "image_download", 0);
		// FD-7982: the reason comes from the download, which is the only place that knows it.
		std::string download_error;
		if (!DownloadDriveImagePackage(download_error)) {
			SetImageStage(generation, "failed", 0, download_error);
			return;
		}
		SetImageStage(generation, "image_verify_package", 0);
		// FD-7982.1: and this one is reported -- the package is freshly downloaded, so whatever
		// refused now is a real fault and the step that found it is worth naming.
		std::string install_error;
		std::string install_stage;
		if (!InstallDownloadedPackage(install_error, install_stage)) {
			/* The step is published before the failure, because that is the only way the half
			 * records it: SetHalfStageLocked keeps `last_stage` from the stages that go past, and
			 * "failed" is not one of them. Without this the UI marks whatever step was last set --
			 * image_verify_package for all four -- while the message names another. */
			SetImageStage(generation, install_stage, 0);
			SetImageStage(generation, "failed", 0, install_error);
			return;
		}
	}
	SetImageStage(generation, "completed", 100);
}

void FlashManager::FinishUnifiedRun(std::uint64_t generation)
{
	std::lock_guard<std::mutex> lock(_unified_mtx);
	// A cancel or a newer start already owns the state, and this run ending says nothing about
	// theirs -- cancelling does not wait for the run it stopped, so this can arrive late.
	if (_unified_generation.load() != generation) {
		return;
	}
	_unified_running = false;
}

void FlashManager::RunUnifiedUpdate(std::uint64_t generation)
{
	// The previous run's steps would otherwise still be published while this one decides, and a
	// run that was cancelled and restarted would list both halves until the pre-check replaced
	// them.
	SetUnifiedPlanSteps(false, false, false, false);
	{
		// FD-8025: a run the user started is not the one the restart left behind, whatever the
		// last one was.
		std::lock_guard<std::mutex> lock(_unified_mtx);
		_unified_resumed = false;
	}

	// Published before the pre-check, not after: the refresh below downloads the image manifest
	// and the toolkit descriptor, and until something is set the status reads "idle" -- so the
	// screen would sit on a blank stage for as long as that takes.
	SetUnifiedStage("checking", 0);

	// The toolkit steps below are blocking calls that cannot be interrupted once entered, so the
	// run gives up between them instead. Cancelling has to leave the update not started, which
	// means it is only honoured up to the point the toolkit restart is committed.
	const auto cancelled = [this, generation]() {
		// Superseded rather than cancelled: the state belongs to another run now, so this one
		// leaves without touching it -- reporting "idle" here would clear that run's progress.
		if (_unified_generation.load() != generation) {
			return true;
		}
		if (!_unified_cancelled.load()) {
			return false;
		}
		logWrite(LogLevel::info, 0, "[UnifiedUpdate] cancelled, stopping before the next step", {});
		SetUnifiedStage("idle", 0);
		return true;
	};

	const auto plan = ComputeUnifiedUpdatePlan(true).object_items();
	if (cancelled()) {
		return;
	}
	const auto image = plan.at("image").object_items();
	const auto toolkit = plan.at("toolkit").object_items();

	if (plan.at("up_to_date").bool_value()) {
		// Neither half has anything to do, so both report it.
		SetHalfStage(_unified_toolkit, "completed", 100);
		SetImageStage(generation, "completed", 100);
		return;
	}

	const bool toolkit_apply = toolkit.at("apply").bool_value();
	// Published so the progress steps describe this run rather than whatever the screen last
	// read. The two differ whenever a check has landed between the page load and the click.
	//
	// FD-7785.1: with a toolkit update pending, this run does nothing to the image at all, so it
	// publishes no image steps either. The half stays off the screen until the resumed run picks
	// it up after the restart, rather than listing work this process is not going to do.
	SetUnifiedPlanSteps(toolkit.at("download").bool_value(), toolkit_apply,
		!toolkit_apply && (image.at("download").bool_value() || image.at("extract").bool_value()),
		!toolkit_apply && image.at("install").bool_value());

	if (!toolkit_apply) {
		// Settled explicitly: the pre-check above left this half on "checking", and a half that
		// never settles keeps the whole run reading as "running" -- which leaves the screen
		// offering Cancel long after everything has finished.
		SetHalfStage(_unified_toolkit, "completed", 100);
		// Nothing to restart for, so the image half runs to completion right here.
		RunUnifiedImageStage(image.at("download").bool_value(), image.at("extract").bool_value(),
			image.at("install").bool_value(), generation);
		return;
	}

	// FD-7785.1: the toolkit goes first and goes alone. The image download used to run here
	// beside it, so that the long transfer overlapped the toolkit's own -- but it left the image
	// update split across the restart, half of it done by the toolkit being replaced and half by
	// its replacement. The whole image sequence now happens in one place, on the toolkit that
	// will still be running when it finishes: after the restart, from the resume.

	if (toolkit.at("download").bool_value()) {
		SetUnifiedStage("toolkit_download", 0);
		if (!ToolkitUpgrade::DownloadToolkitUpdate()) {
			// A cancelled transfer also returns false, and that is not a failure to report.
			if (cancelled()) {
				return;
			}
			SetUnifiedStage("failed", 0, "Failed to download the toolkit update.");
			return;
		}
		/* FD-7986: the verification has its own answer, because it is its own failure. Folded into
		 * the `||` above it reported a package the upgrade server had served wrongly as a transfer
		 * that never arrived, which sends whoever reads it looking at the network instead of at the
		 * file. The transfer had succeeded; what did not match was the descriptor. */
		std::string verify_error;
		if (!ToolkitUpgrade::VerifyToolkitUpdatePackage(verify_error)) {
			if (cancelled()) {
				return;
			}
			SetUnifiedStage("failed", 0, verify_error);
			return;
		}
	}
	if (cancelled()) {
		return;
	}

	SetUnifiedStage("toolkit_apply", 100);
	if (!ToolkitUpgrade::ExtractToolkitUpdate()) {
		if (cancelled()) {
			return;
		}
		SetUnifiedStage("failed", 100, "Failed to extract the toolkit update.");
		return;
	}
	// The last point of no return: past here the key is written and the process is replaced, so
	// a cancel arriving later cannot be honoured.
	if (cancelled()) {
		return;
	}

	// Stops here on purpose. Closing and reopening the toolkit has always been the user's call:
	// the old flow ended on "Apply Update" with a Relaunch button, and only that click launched
	// the script. RelaunchUnifiedUpdate is the equivalent, and carries on from here.
	SetUnifiedStage("toolkit_ready", 100);
}

// FD-7785: called from startup. Finishes a unified update whose toolkit half completed before
// the restart.
// The HTTP server accepts requests before Initialize() has finished, so without this the UI's
// first status poll would be answered "idle" and it would conclude nothing was in flight -- long
// before ResumeUnifiedUpdateAfterRestart gets to run. Cheap enough to do on the startup path:
// one registry read. The key is left set; resuming is what consumes it.
void FlashManager::ClaimPendingUnifiedUpdate()
{
	std::string pending;
	RegistryData::Singleton().Load(RegistryData::UNIFIED_UPDATE_STATE, pending);
	if (pending.empty()) {
		return;
	}
	{
		std::lock_guard<std::mutex> lock(_unified_mtx);
		_unified_running = true;
		/* FD-8025: this run is the one the restart left behind, and the UI cannot work that out for
		 * itself. It has to, because the image stage can be over before the window is up -- on the
		 * machine in that ticket the resume, the failed download and the failed stage were all
		 * stamped within the same second the process started -- so what the screen finds is a run
		 * that has already ended, indistinguishable from one the user ran and closed earlier.
		 *
		 * Those two must be treated differently: a stale failure has to stay out of the way when
		 * the screen is opened, and this one has to take it over. Set here rather than in the
		 * resume because the UI may poll before the resume has run. Cleared when the next run
		 * starts, so it only ever describes the run it belongs to. */
		_unified_resumed = true;
	}
	// The toolkit half is done by definition -- that is what the restart just installed -- so it
	// is the image half that is still deciding. "checking", not "image_download": the key only
	// says the toolkit finished, never that the image needs anything, and the answer comes only
	// after Initialize and a network re-check.
	SetHalfStage(_unified_toolkit, "completed", 100);
	SetHalfStage(_unified_image, "checking", 0);
	logWrite(LogLevel::info, 0, "[UnifiedUpdate] image stage pending from a toolkit restart", {});

	// The steps come from the disk-only plan so they are on screen in about the time it takes to
	// read a manifest, rather than after KillPreviousProcesses, Initialize and a network check --
	// which is long enough to look like the progress view is broken. Scheduled rather than run
	// here because this is called before the server starts, and verifying a staged image hashes
	// it; ResumeUnifiedUpdateAfterRestart replaces this with the refreshed answer.
	_unified_plan_published = false;
	ScheduleTask([this]() {
		try {
			const auto image = ComputeUnifiedUpdatePlan(false).object_items().at("image").object_items();
			// Resume may have landed while this was computing -- verifying an extracted image
			// hashes every file in it -- and its answer is the refreshed one.
			if (_unified_plan_published.load()) {
				return;
			}
			// "extract" counts as work: a package that survived the restart still has to be
			// unpacked and installed, and leaving it out lists no image steps at all.
			SetUnifiedPlanSteps(false, false,
				image.at("download").bool_value() || image.at("extract").bool_value(),
				image.at("install").bool_value());
		}
		catch (const std::exception &ec) {
			logError(simple_format("[UnifiedUpdate] could not publish pending steps: %", ec.what()), 0);
		}
	});
}

void FlashManager::FailPendingUnifiedUpdate(const std::string &reason)
{
	bool claimed = false;
	{
		std::lock_guard<std::mutex> lock(_unified_mtx);
		// Only a half this process claimed and never started: anything further along has already
		// reported its own outcome, and a run that never began must not be overwritten either.
		claimed = _unified_image.stage == "checking";
	}
	if (!claimed) {
		return;
	}
	// The key was cleared before the work, so there is nothing to retry automatically; the user
	// is told instead, and the next check offers the image again.
	logError(simple_format("[UnifiedUpdate] pending image stage abandoned: %", reason), 0);
	SetHalfStage(_unified_image, "failed", 0, reason);
}

void FlashManager::ResumeUnifiedUpdateAfterRestart()
{
	std::string pending;
	RegistryData::Singleton().Load(RegistryData::UNIFIED_UPDATE_STATE, pending);
	if (pending.empty()) {
		return;
	}
	// Cleared before the work starts, not after: a crash mid-download would otherwise re-run this
	// on every launch for as long as it kept failing.
	RegistryData::Singleton().Save(RegistryData::UNIFIED_UPDATE_STATE, std::string());
	logWrite(LogLevel::info, 0, "[UnifiedUpdate] resuming image stage after toolkit restart", {});

	// Re-checked rather than trusted: the toolkit update deleted upgrade/, and the image may have
	// been brought up to date by other means between the two boots.
	const auto image = ComputeUnifiedUpdatePlan(true).object_items().at("image").object_items();
	// The toolkit half is already done by definition -- this run is only what is left.
	SetUnifiedPlanSteps(false, false,
		image.at("download").bool_value() || image.at("extract").bool_value(),
		image.at("install").bool_value());
	// From here the claim's provisional plan is stale, whenever it happens to finish.
	_unified_plan_published = true;
	std::uint64_t generation = 0;
	{
		std::lock_guard<std::mutex> lock(_unified_mtx);
		generation = ++_unified_generation;
	}
	ScheduleTask([this, image, generation]() {
		RunUnifiedImageStage(image.at("download").bool_value(), image.at("extract").bool_value(),
			image.at("install").bool_value(), generation);
		// ClaimPendingUnifiedUpdate marked the run running before the server started; without
		// this it would stay that way and refuse the next update.
		FinishUnifiedRun(generation);
	});
}

bool FlashManager::StartUnifiedUpdate(std::shared_ptr<Response> res, std::shared_ptr<Request> req)
{
	try {
		// Resolves a run that has already finished, releasing the flag below. Without it a run
		// nobody polled to completion would block every later start.
		UnifiedStatusJson();

		bool already_running = false;
		std::uint64_t generation = 0;
		{
			std::lock_guard<std::mutex> lock(_unified_mtx);
			if (_unified_running) {
				already_running = true;
			} else {
				_unified_running = true;
				_unified_toolkit = UnifiedHalf{};
				_unified_image = UnifiedHalf{};
				// Claimed with the run rather than at the top of RunUnifiedUpdate: a cancel
				// arriving before the worker starts would otherwise be cleared by the very run it
				// was meant to stop.
				_unified_cancelled = false;
				generation = ++_unified_generation;
			}
		}
		if (already_running) {
			res->write(StatusCode::success_ok, UnifiedStatusJson().dump(), JsonHeader());
			return true;
		}
		ScheduleTask([this, generation]() {
			// The image half detaches its own worker, so RunUnifiedUpdate returning does not mean
			// the run is over -- whichever part finishes last ends it.
			RunUnifiedUpdate(generation);
			FinishUnifiedRun(generation);
		});
		res->write(StatusCode::success_ok, UnifiedStatusJson().dump(), JsonHeader());
		return true;
	}
	catch (const std::exception &ec) {
		logError(ec.what(), 0);
		res->write(StatusCode::server_error_internal_server_error, JSError(ec.what()), JsonHeader());
		return false;
	}
}

// One half's report. The toolkit's own progress and the image's are independent now that they
// run together, so each is rendered as its own bar rather than interleaved on one.
json11::Json FlashManager::HalfStatusJson(const UnifiedHalf &half) const
{
	std::string stage = half.stage.empty() ? std::string("idle") : half.stage;
	std::string error = half.error;
	int percent = half.percent;

	// Only transfers can be measured. Every other step is one blocking operation, so it holds at
	// 100 the way the retired screens did: the step list and the stage text say which step is
	// running, the bar says how far through a transfer it is.
	if (stage == "toolkit_download") {
		const auto toolkit = ToolkitUpgrade::ToolkitUpdateStatus().object_items();
		const auto it = toolkit.find("progress");
		if (it != toolkit.end()) {
			percent = static_cast<int>(it->second.number_value());
		}
	} else if (stage == "image_download") {
		const auto progress = _upgrade.GetProgress().object_items();
		const auto it = progress.find("progress");
		if (it != progress.end()) {
			percent = static_cast<int>(it->second.number_value());
		}
	} else if (stage == "image_verify_package") {
		// InstallDownloadedPackage walks the Upgrade state machine, which is the only place that
		// says which of its steps is running.
		const std::string image_state = _upgrade.CurrentState();
		if (image_state == Upgrade::UpgradeStateMap.at(Upgrade::State::extracting)) {
			stage = "image_extract";
			percent = 100;
		} else if (image_state == Upgrade::UpgradeStateMap.at(Upgrade::State::verifying)) {
			stage = "image_verify";
			percent = 100;
		} else if (image_state == Upgrade::UpgradeStateMap.at(Upgrade::State::copying) ||
				   image_state == Upgrade::UpgradeStateMap.at(Upgrade::State::copied) ||
				   image_state == Upgrade::UpgradeStateMap.at(Upgrade::State::finishing)) {
			stage = "image_install";
			percent = 100;
		}
	}

	return json11::Json::object{
		{ "stage", stage },
		{ "percent", percent },
		{ "error", error },
		{ "failed_stage", stage == "failed" ? half.last_stage : std::string() },
	};
}

json11::Json FlashManager::UnifiedStatusJson()
{
	json11::Json toolkit_status, image_status;
	json11::Json::object steps;
	bool can_relaunch = false;
	bool resumed = false;
	std::string state;
	{
		std::lock_guard<std::mutex> lock(_unified_mtx);
		resumed = _unified_resumed;
		toolkit_status = HalfStatusJson(_unified_toolkit);
		image_status = HalfStatusJson(_unified_image);
		steps = json11::Json::object{
			{ "toolkit_download", _unified_do_toolkit_download },
			{ "toolkit_apply", _unified_do_toolkit_apply },
			{ "image_download", _unified_do_image_download },
			{ "image_install", _unified_do_image_install },
		};

		// Relaunch waits for both halves to stop. The toolkit must have got there -- that is what
		// the restart installs -- but the image download's outcome does not matter: whatever it
		// did not finish, the new toolkit picks up.
		can_relaunch = _unified_toolkit.stage == "toolkit_ready" && HalfSettled(_unified_image);

		const bool toolkit_busy = !HalfSettled(_unified_toolkit);
		const bool image_busy = !HalfSettled(_unified_image);
		if (toolkit_busy || image_busy) {
			state = "running";
		} else if (_unified_toolkit.stage == "failed" || _unified_image.stage == "failed") {
			state = "failed";
		} else if (_unified_toolkit.stage == "completed" || _unified_image.stage == "completed" ||
				   _unified_toolkit.stage == "toolkit_ready") {
			state = "completed";
		} else {
			state = "idle";
		}

		// Nothing is in flight any more, so a second start is allowed again. The image worker is
		// detached and has no other way to announce that it has finished.
		if (state != "running") {
			_unified_running = false;
		}
	}

	return json11::Json::object{
		{ "toolkit", toolkit_status },
		{ "image", image_status },
		{ "steps", steps },
		{ "state", state },
		{ "can_relaunch", can_relaunch },
		// FD-8025: whether this run is the one a toolkit restart left to finish. See where it is set.
		{ "resumed", resumed },
	};
}

bool FlashManager::UnifiedUpdateStatus(std::shared_ptr<Response> res, std::shared_ptr<Request> req)
{
	res->write(StatusCode::success_ok, UnifiedStatusJson().dump(), JsonHeader());
	return true;
}

// The user accepting the restart that the toolkit half has been waiting on. Everything after
// the extract lives here rather than in RunUnifiedUpdate so that closing the toolkit is never
// something the update does behind the user's back.
bool FlashManager::RelaunchUnifiedUpdate(std::shared_ptr<Response> res, std::shared_ptr<Request> req)
{
	// Both halves must have stopped. The toolkit must have reached "ready" -- that is what the
	// restart installs -- while the image download only has to be over: whatever it did not
	// finish, the new toolkit takes from where it got to.
	bool ready = false;
	{
		std::lock_guard<std::mutex> lock(_unified_mtx);
		ready = _unified_toolkit.stage == "toolkit_ready" && HalfSettled(_unified_image);
	}
	if (!ready) {
		res->write(StatusCode::client_error_conflict,
			JSError("The update is not ready to install yet."), JsonHeader());
		return false;
	}

	// Written now, immediately before the process is replaced: the new toolkit reads this on
	// startup and runs the image half itself, which is what keeps the image from ever being
	// installed by an out-of-date toolkit.
	//
	// It is the only durable hand-off there is, so a failure here stops the restart rather than
	// going ahead without it: a toolkit that swaps itself and then never resumes the image is the
	// mismatch this whole action exists to prevent.
	if (!RegistryData::Singleton().Save(RegistryData::UNIFIED_UPDATE_STATE, std::string("image"))) {
		logError("[UnifiedUpdate] could not record the pending image stage, relaunch aborted", 0);
		SetUnifiedStage("failed", 100,
			"The update could not be prepared for the restart. Please try again.");
		res->write(StatusCode::server_error_internal_server_error,
			JSError("The update could not be prepared for the restart. Please try again."), JsonHeader());
		return false;
	}
	SetUnifiedStage("toolkit_restart", 100);
	{
		std::lock_guard<std::mutex> lock(_unified_mtx);
		_unified_running = true;
	}

	// Before the response, not after: the UI closes the app as soon as this call returns, which
	// starts the ordinary shutdown path in parallel. Stopping first keeps the two from racing,
	// and it costs about a second.
	StopInFlightTasksForRestart();

	// Answered before the script is launched, as ApplyToolkitUpdate does -- afterwards there may
	// be no process left to answer with.
	res->write(StatusCode::success_ok, UnifiedStatusJson().dump(), JsonHeader());
	if (ApplyToolkitUpdateInternal()) {
		return true;
	}
	// The script never started, so this process is still here and still the old toolkit. The
	// answer has already gone, so the marker is what has to be put right: left set, the next
	// launch would resume the image half believing the toolkit had been replaced.
	logError("[UnifiedUpdate] the toolkit swap could not be launched, pending image stage cleared", 0);
	RegistryData::Singleton().Save(RegistryData::UNIFIED_UPDATE_STATE, std::string());
	SetUnifiedStage("failed", 100, "The update could not be started. Please try again.");
	{
		std::lock_guard<std::mutex> lock(_unified_mtx);
		++_unified_generation;
		_unified_running = false;
	}
	return false;
}

// The apply script is about to replace this process. Anything still talking to CM -- the 15 s
// settings heartbeat, a report upload part-way through -- would be cut off mid-request, so it is
// asked to stop and given the chance to unwind first.
//
// The worker pool is deliberately left alone: joining it would block on whatever long task
// happens to be running, and the relaunch would wait for it.
void FlashManager::StopInFlightTasksForRestart()
{
	{
		std::lock_guard<std::mutex> lock(_mUsbProcess);
		for (auto &entry : _usbs_process) {
			entry.second.StopSendReport();
			if (entry.second.IsHeartbeatRunning()) {
				entry.second.StopSyncSettingsCM();
			}
		}
	}
	// No image work can be in flight at toolkit_ready, but the toolkit half may have left a
	// download half-open, and the monitor would otherwise keep polling into the restart.
	_upgrade.Stop();
	_networkMonitor.Stop();
	logWrite(LogLevel::info, 0, "[UnifiedUpdate] in-flight tasks stopped before the toolkit restart", {});
}

bool FlashManager::StopUnifiedUpdate(std::shared_ptr<Response> res, std::shared_ptr<Request> req)
{
	std::string stage;
	{
		std::lock_guard<std::mutex> lock(_unified_mtx);
		stage = _unified_toolkit.stage;
	}
	// Once the toolkit apply has launched there is nothing left to stop -- the script is detached
	// and this process is about to be replaced.
	if (stage == "toolkit_restart") {
		res->write(StatusCode::client_error_conflict,
			JSError("The toolkit update has already started and cannot be cancelled."), JsonHeader());
		return false;
	}
	// Three things have to hear about this: the image worker, the toolkit download's progress
	// callback, and RunUnifiedUpdate itself, which is sitting in a blocking toolkit step and
	// would otherwise carry on to the restart.
	_unified_cancelled = true;
	// The workers are signalled, not joined, so the screen can return to idle at once. Moving the
	// run on is what makes that safe: anything still in flight belongs to a generation that no
	// longer owns the state and stops reporting rather than writing into the next run.
	++_unified_generation;
	_upgrade.Stop();
	ToolkitUpgrade::CancelToolkitDownload();
	SetHalfStage(_unified_toolkit, "idle", 0);
	SetHalfStage(_unified_image, "idle", 0);
	// A cancelled run leaves no steps behind: they describe work that is no longer going to
	// happen, and the next run publishes its own.
	SetUnifiedPlanSteps(false, false, false, false);
	{
		std::lock_guard<std::mutex> lock(_unified_mtx);
		_unified_running = false;
	}
	res->write(StatusCode::success_ok, UnifiedStatusJson().dump(), JsonHeader());
	return true;
}

bool FlashManager::RestartDevice(std::shared_ptr<Response> res, std::shared_ptr<Request> req) {
	system("shutdown /r /f /t 0");
	res->write(StatusCode::success_ok, "", JsonHeader());
	return true;
}

bool FlashManager::GetParagonStatus(std::shared_ptr<Response> res, std::shared_ptr<Request> req)
{
	std::ostringstream paragon_version_output;
	uint64_t process_id = 0;
	int64_t return_code = 0;
	std::error_code ec;
	Utils::ExecuteCommand(
			R"(powershell -NoProfile -Command "Get-Package -Name 'Linux File Systems for Windows by Paragon Software' 2>$null 3>$null | Select-Object Name, Version | ConvertTo-Json")",
			[&](const std::string &line) {
				paragon_version_output << line;
				return false; // continue reading
			},
			process_id,
			return_code,
			ec);
	std::optional<json11::Json> json_data = Utils::ParseJson(paragon_version_output.str());

	std::string new_paragon_version = "6.1.289";
	std::string current_paragon_version = "";
	if (json_data.has_value()) {
		logWrite(LogLevel::info, 0, simple_format("[Paragon status] Get-Package fails, fallback to query directly from Registry: %", paragon_version_output.str()), {});
		current_paragon_version = json_data.value()["Version"].string_value();
	} else {
		current_paragon_version = Utils::GetParagonVersion();
	}

	bool is_paragon_installed = Utils::IsParagonInstalled();
	bool is_newer = Utils::IsNewer(new_paragon_version, current_paragon_version, false);
	json11::Json::object log_version_compare{
		{ "new_paragon_version", new_paragon_version },
		{ "current_paragon_version", current_paragon_version },
		{ "is_paragon_installed", is_paragon_installed },
		{ "is_newer_result", is_newer },
		{ "paragon_version_output", paragon_version_output.str() },
		{ "will_trigger_install", is_paragon_installed && is_newer }
	};
	logWrite(LogLevel::info, 0, "[GetParagonStatus] Version compare and install decision", log_version_compare);

	if (is_paragon_installed && is_newer) {
		bool result = Utils::InstallParagonSoftware();
		logWrite(LogLevel::info, 0, simple_format("[Paragon status] Paragon upgrade available, install/upgrade completed with result: %", result), {});
	}

	std::time_t installed_time = 0;
	bool load_ok = RegistryData::Singleton().Load(RegistryData::PARAGON_INSTALLED_TIME, installed_time);
	if (!load_ok) {
		if (!RegistryData::Singleton().Save(RegistryData::PARAGON_INSTALLED_TIME, std::time(nullptr))) {
			logWrite(LogLevel::info, 0, simple_format("Failed to save % to registry", RegistryData::PARAGON_INSTALLED_TIME.c_str()), {});
		}
		logWrite(LogLevel::info, 0, simple_format("Failed to load % from registry", RegistryData::PARAGON_INSTALLED_TIME.c_str()), {});
	}

	bool requires_reboot = Utils::GetLastBootUpTime() < installed_time;
	json11::Json::object paragon_status{
		{ "new_paragon_version", new_paragon_version },
		{ "current_paragon_version", current_paragon_version },
		{ "Utils::IsParagonInstalled()", is_paragon_installed },
		{ "installed_time", Utils::FormatDatetime(installed_time) },
		{ "installed_time_raw", static_cast<double>(installed_time) },
		{ "Utils::GetLastBootUpTime()", Utils::FormatDatetime(Utils::GetLastBootUpTime()) },
		{ "current_time", Utils::getFormattedDateTime() },
		{ "requires_system_restart", requires_reboot },
		{ "registry_load_ok", load_ok }
	};
	logWrite(LogLevel::info, 0, "Paragon status", paragon_status);

	std::error_code ec_zip;
	fs::path paragon_zip = fs::current_path() / R"(tools\Paragon.zip)";
	bool bundled_installer_available = fs::exists(paragon_zip, ec_zip);
	bool upgrade_available = is_paragon_installed && is_newer;

	json11::Json::object result{
		{"is_paragon_installed", is_paragon_installed},
		{"requires_system_restart", requires_reboot},
		{"bundled_installer_available", bundled_installer_available},
		{"upgrade_available", upgrade_available},
	};
	res->write(StatusCode::success_ok, json11::Json(result).dump(), JsonHeader());

	return true;
}

bool FlashManager::InstallParagon(std::shared_ptr<Response> res, std::shared_ptr<Request> req)
{
	logWrite(LogLevel::info, 0, "[InstallParagon] Paragon installation requested", {});

	bool install_result = Utils::InstallParagonSoftware();

	std::string result_code = install_result ? "Success" : "Failed";
	logWrite(LogLevel::info, 0, simple_format("[InstallParagon] Paragon installation completed with result: %", result_code), {});

	json11::Json::object result{
									{"installation_result", result_code},
									{"message", ""},
	};
	res->write(StatusCode::success_ok, json11::Json(result).dump(), JsonHeader());

	return true;
}

bool FlashManager::TasksStatus(std::shared_ptr<Response> res, std::shared_ptr<Request> req) {
	try {
		auto query_strings = req->parse_query_string();
		auto ids_it = query_strings.find("ids");

		std::vector<std::string> requested_task_ids;

		// Parse comma-separated task IDs if provided
		if (ids_it != query_strings.end() && !ids_it->second.empty()) {
			std::stringstream ss(ids_it->second);
			std::string task_id;
			while (std::getline(ss, task_id, ',')) {
				// Trim whitespace
				task_id.erase(0, task_id.find_first_not_of(" \t"));
				task_id.erase(task_id.find_last_not_of(" \t") + 1);
				if (!task_id.empty()) {
					requested_task_ids.push_back(task_id);
				}
			}
		}

		// Get status (filtered or full)
		auto status = GetApiStandardStatus(requested_task_ids);

		//if (!requested_task_ids.empty()) {
		//	logWrite(LogLevel::info, 0, simple_format("[TasksStatus] Filtered by IDs: %", ids_it->second), status);
		//}

		res->write(status.dump(), JsonHeader());
		return true;

	} catch (const std::exception& ec) {
		logError(simple_format("[TasksStatus] exception: %", ec.what()), 0);
		res->write(StatusCode::server_error_internal_server_error, JSError(ec.what()), JsonHeader());
		return false;
	}
}

bool FlashManager::TasksTrigger(std::shared_ptr<Response> res, std::shared_ptr<Request> req) {
	auto body = json11::JsonParse(req->content.string());

	auto in_serial = body["serial"].string_value();
	std::string cur_serial;
	if (!webconsole::GetRealSerial().empty()) {
		cur_serial = webconsole::GetRealSerial();
	} else if (!webconsole::GetInputSerial().empty()) {
		cur_serial = webconsole::GetInputSerial();
		std::vector<std::string> vc{ cur_serial };
		remapping_serial(vc);
		cur_serial = vc[0];
		webconsole::SetRealSerial(cur_serial);
	}

	if (cur_serial.find(in_serial) != std::string::npos) {
		res->write(JSSUCESSFULL("found"), JsonHeader());
		try {
			webconsole::SetInSession(true); // New session is starting, reset the flag
			_selectedDrivesSerial.clear();
			_selectedDrivesSerial.insert(in_serial);

			std::thread([body]() {
				global::FlashManagerI().AutoSyncImpl(
						{ body["task"].array_items() });
			}).detach();

			res->write(JSSUCESSFULL("found"), JsonHeader());
		} catch (const std::exception& ec) {
			logError(simple_format("[TasksTrigger] exception: %", ec.what()), 0);
			res->write(StatusCode::server_error_internal_server_error, JSError(ec.what()), JsonHeader());
			return false;
		}
		return true;
	}
	auto error = json11::Json::object({ { "error", simple_format("Cannot process MetaDefender Drive %. More than one MDD Drive is inserted or internal error occurred.", in_serial) } });
	res->write(SimpleWeb::StatusCode::client_error_bad_request, json11::Json(error).dump(), JsonHeader());
	return false;
}

bool FlashManager::TaskStartupInfo(std::shared_ptr<Response> res, std::shared_ptr<Request> req) {

	// Copy out exactly what is needed while holding _mUsbProcess, instead of keeping a pointer into
	// _usbs_process across the network-bound work below: a concurrent eject (RemoveNonAvailVolumes)
	// can erase this serial's USBProcess as soon as the lock is released, which would leave a
	// dangling pointer if we held one across the async calls.
	std::set<std::string> linuxEngineRegex;
	json11::Json::object usbGeneralInfo;
	std::pair<bool, std::string> enrolledCM;
	std::string cmUrl;
	std::string cmRegCode;
	std::string cmDeploymentId;
	{
		json11::Json body = json11::JsonParse(req->content.string());
		auto serial = body["serial"].string_value();
		std::lock_guard<std::mutex> lock(_mUsbProcess);

		auto it = _usbs_process.find(serial);
		if (it == _usbs_process.end()) {
			res->write(StatusCode::client_error_not_found, JSError("MetaDefender Drive is no longer mounted. Re-mount the device to retry."), JsonHeader());
			return false;
		}

		linuxEngineRegex = it->second.GetLicensedEngineRegex();
		usbGeneralInfo = it->second.GetUSBInfo().object_items();
		enrolledCM = it->second.IsDriveEnrolledCM();
		auto enrollment = it->second.GetEnrollmentInfo();
		cmUrl = enrollment["url"].string_value();
		cmRegCode = enrollment["registration_code"].string_value();
		cmDeploymentId = usbGeneralInfo["deployment_id"].string_value();
	}

	json11::Json::object jresponse;
	json11::Json::object task;

	// FD-6953: Kiosk and DTK Kiosk Integration became tightly coupled starting with Kiosk 4.4.6.
	// Older Kiosk builds don't speak the current gRPC contract and produce undefined behavior when
	// paired with this DTK. Report compatibility to the UI so it can hide the task list and surface
	// an upgrade-Kiosk message instead of letting the user hit START on a broken pairing. Compute
	// this first so we can short-circuit the network-bound engine/image update checks below when
	// the pairing is unusable anyway.
	constexpr const char *kMinSupportedKioskVersion = "4.8.3";
	json11::Json::object kioskInfo = Utils::GetMetadefenderKioskInfo();
	std::string kioskDisplayVersion = kioskInfo["display_version"].string_value();
	bool kioskCompatible = kioskInfo["installed"].bool_value()
		&& !kioskDisplayVersion.empty()
		&& Utils::IsNewer(kioskDisplayVersion, kMinSupportedKioskVersion, true);
	jresponse["kiosk_version"] = "MetaDefender Kiosk v" + kioskDisplayVersion;
	jresponse["dtk_version"] = "Drive Toolkit Integration v" + g_cachedToolkitInfo["current_version"].string_value();
	jresponse["kiosk_compatible"] = kioskCompatible;
	jresponse["min_supported_kiosk_version"] = kMinSupportedKioskVersion;
	if (!kioskCompatible) {
		jresponse["ready"] = false;
		res->write(json11::Json(jresponse).dump(), JsonHeader());
		return true;
	}

	if (NetworkMonitor::IsInternetAvailable()) {

		if (!enrolledCM.first) {
			std::string message = enrolledCM.second;
			jresponse[dtkapi::TaskNames::sync_report] = message;
			jresponse[dtkapi::TaskNames::sync_engines] = message;
			jresponse[dtkapi::TaskNames::download_drive_image] = message;
			jresponse["ready"] = false;
		} else {
			jresponse[dtkapi::TaskNames::sync_report] = "Ready to sync";
			// FD-6954: use std::packaged_task posted to the existing worker pool instead of std::async.
			// A future obtained from std::async blocks in its destructor until the task completes, even
			// after wait_for reports a timeout below -- that would silently turn the 5s cap into a wait
			// for however long the real network call takes. packaged_task's future has no such
			// destructor-blocks-on-pending behavior, so a timeout here genuinely bounds this handler's
			// latency; the task keeps running on the pool and its result is simply discarded.
			// The leading string in the tuple, when non-empty, overrides the "Up to date" /
			// "Update available" computation with a direct status message (e.g. CM reporting
			// an engine unavailable, or the availability check itself failing).
			std::packaged_task<std::tuple<std::string, unsigned int, json11::Json::array>()> engine_update_task(
					[this, linuxEngineRegex, cmUrl, cmRegCode, cmDeploymentId]() -> std::tuple<std::string, unsigned int, json11::Json::array> {
						// Metadescriptor first: it's the prerequisite for every downstream step
						// (UpdateEngineStatus / GetShouldUpdatePackages read the cached
						// metadescriptor). If we can't fetch it, surface its own error message —
						// there's nothing worth availability-checking anyway.
						std::string metadescriptorErr;
						if (!_engine_updater.GetMetadescriptor(std::nullopt, &metadescriptorErr)) {
							if (metadescriptorErr.empty())
								metadescriptorErr = "Failed to check for engine updates";
							return { std::move(metadescriptorErr), 0u, json11::Json::array{} };
						}

						// Ask CM whether every licensed engine is actually available. Only meaningful
						// when we have a CM URL; skip cleanly on unenrolled or air-gapped drives.
						// FD-6888.1: CM only started serving the engine-availability endpoint at
						// 10.7.26080 -- on an older on-prem CM it 404s, which used to surface as a
						// hard failure and block sync entirely. Gate the call on CM's reported
						// version and skip cleanly on older/unknown CMs, same as the cmUrl.empty()
						// case above.
						if (!cmUrl.empty()) {
							constexpr const char *kMinCmVersionForEngineAvailability = "10.7.26080";
							std::string cmVersion = _engine_updater.GetCmVersion(cmUrl, cmRegCode);
							if (cmVersion.empty()) {
								logWrite(LogLevel::info, 0, simple_format("[SyncEngines] could not determine CM version from %; skipping engine availability check", cmUrl), nullptr);
							} else if (!Utils::IsNewer(cmVersion, kMinCmVersionForEngineAvailability, true)) {
								logWrite(LogLevel::info, 0, simple_format("[SyncEngines] CM % predates %; skipping engine availability check", cmVersion, kMinCmVersionForEngineAvailability), nullptr);
							} else {
								auto checkRes = _engine_updater.CheckEngineAvailability(cmUrl, cmDeploymentId, cmRegCode);
								if (!checkRes.ok) {
									std::string reason = HCurl::httpErrorMessage(checkRes.httpCode);
									if (reason.empty())
										reason = "Failed to check engine availability from Central Management.";
									if (checkRes.httpCode >= 500 && checkRes.httpCode < 600 && !checkRes.retryAfter.empty())
										reason += simple_format(" Please retry after % seconds.", checkRes.retryAfter);
									return { std::move(reason), 0u, json11::Json::array{} };
								}
								auto availability = OnlineUpdater::AllEnginesAvailable(checkRes.body);
								if (availability == OnlineUpdater::EngineAvailability::UNAVAILABLE) {
									return { std::string("One or more engine packages are not ready"), 0u, json11::Json::array{} };
								} else if (availability == OnlineUpdater::EngineAvailability::EMPTY) {
									// FD-6888.2: kept brief -- this renders inline in the dashboard's
									// fixed-width task row (see react-web-component's Home.scss
									// .task-percent/.checking), where the original full sentence
									// ("No engine packages found. Please make sure Updates/Modules
									// setting is properly configured.") wrapped awkwardly.
									return { std::string("No engine packages configured"), 0u, json11::Json::array{} };
								}
							}
						}

						UpdateEngineStatus();

						std::set<std::string> windowsEngineRegex({ "bitdefender_.*_windows",
								"eset_.*_windows",
								"agatha_.*_windows" });


						json11::Json::array linuxPackages;
						json11::Json::array windowsPackages;
						unsigned int outdatedLinuxCount = 0;
						unsigned int outdatedWindowsCount = 0;

						UpdateEngineStatus();

						_engine_updater.GetShouldUpdatePackages(linuxEngineRegex, _engine_updater.GetLinuxEngineFolder() + "/metadescriptor", linuxPackages, outdatedLinuxCount);
						logWrite(LogLevel::info, 0, "linuxPackages", linuxPackages);

						_engine_updater.GetShouldUpdatePackages(windowsEngineRegex, _engine_updater.GetLinuxEngineFolder() + "/metadescriptor", windowsPackages, outdatedWindowsCount);
						logWrite(LogLevel::info, 0, "windowsPackages", windowsPackages);



						unsigned int outdatedCount = outdatedLinuxCount + outdatedWindowsCount;
						json11::Json::array should_update_packages;
						should_update_packages.insert(should_update_packages.end(), linuxPackages.begin(), linuxPackages.end());
						should_update_packages.insert(should_update_packages.end(), windowsPackages.begin(), windowsPackages.end());
						return { std::string{}, outdatedCount, should_update_packages };
					});
			auto engine_update_future = engine_update_task.get_future();
			boost::asio::post(_workers, [task = std::move(engine_update_task)]() mutable { task(); });

			std::packaged_task<std::string()> image_update_task(
					[this]() {
						return _upgrade.DownloadMddPkgYmlVersionPrefix("https://installer-cdn.opswat.com/MD_Drive/3.0/update_infra/main/mdd-pkg.yml", (fs::temp_directory_path() / "mdd-pkg.yml").string());
					});
			auto image_update_future = image_update_task.get_future();
			boost::asio::post(_workers, [task = std::move(image_update_task)]() mutable { task(); });

			// 15s cap: covers back-to-back GetMetadescriptor + GetCmVersion +
			// CheckEngineAvailability (each individually bounded to a 5s curl
			// timeout; FD-6888.1 added the GetCmVersion lookup that gates
			// CheckEngineAvailability).
			if (engine_update_future.wait_for(std::chrono::seconds(15)) != std::future_status::timeout) {
				auto [availabilityMessage, outdatedCount, should_update_packages] = engine_update_future.get();
				if (!availabilityMessage.empty())
					jresponse[dtkapi::TaskNames::sync_engines] = availabilityMessage;
				else
					jresponse[dtkapi::TaskNames::sync_engines] = (outdatedCount == 0) ? "Up to date" : "Update available";
			} else {
				jresponse[dtkapi::TaskNames::sync_engines] = "Update check timed out";
			}

			if (image_update_future.wait_for(std::chrono::seconds(5)) != std::future_status::timeout) {
				auto latest_image_version = image_update_future.get();
				auto current_image_version = usbGeneralInfo["current_version"].string_value();
				jresponse[dtkapi::TaskNames::download_drive_image] = (current_image_version >= latest_image_version) ? "Up to date" : current_image_version + " → " + latest_image_version;
			} else {
				jresponse[dtkapi::TaskNames::download_drive_image] = "Update check timed out";
			}
			jresponse["ready"] = true;
		}
	} else {
		jresponse[dtkapi::TaskNames::sync_report] = "Network not available";
		jresponse[dtkapi::TaskNames::sync_engines] = "Network not available";
		jresponse[dtkapi::TaskNames::download_drive_image] = "Network not available";
		jresponse["ready"] = false;
	}
	res->write(json11::Json(jresponse).dump(), JsonHeader());
	return true;
}

bool FlashManager::GetEngineStatus(std::shared_ptr<Response> res, std::shared_ptr<Request> req) {
	json11::Json::array infos;
	auto enginesMapStatus = EngineManager::GetAllEngineStatuses();
	for (const auto &estatus : enginesMapStatus) {
		infos.push_back(json11::Json::object{
			{"engine_id", estatus.first},
			{"status", (int)estatus.second}
		});
	}
	res->write(json11::Json(infos).dump(), JsonHeader());
	return true;
}

bool FlashManager::GetInitializationStatushHandler(std::shared_ptr<Response> res, std::shared_ptr<Request> req) {
	auto [success, response] = GetInitializationStatus();
	res->write(response.dump(), JsonHeader());
	return success;
}

std::pair<bool, json11::Json> FlashManager::GetInitializationStatus() {
	json11::Json::object info;
	for (const auto &serial_process_pair : _usbs_process) {
		auto usb_info = serial_process_pair.second.GetUSBInfo().object_items();
		if (usb_info["error_message"].is_string() && !usb_info["error_message"].string_value().empty()) {
			info["error"] = usb_info["error_message"].string_value();
		}
	}
	return {true, info};
}

bool FlashManager::NewSecretKey(std::shared_ptr<Response> res, std::shared_ptr<Request> req) {
	auto secretKey = Utils::GenerateSecretKey();
	if (secretKey.empty()) {
		logError("[OTP] NewSecretKey failed to generate a secret key", 0);
		res->write(StatusCode::server_error_internal_server_error,
				JSError("Cannot generate a security key. Please try again."), JsonHeader());
		return false;
	}
	res->write(StatusCode::success_ok,
			json11::Json(json11::Json::object{ { "secretKey", secretKey } }).dump(), JsonHeader());
	return true;
}

namespace {
class CmHeartbeatPause {
public:
	explicit CmHeartbeatPause(USBProcess &process)
			: _process(process), _wasRunning(process.IsHeartbeatRunning()) {
		if (_wasRunning) {
			_process.StopSyncSettingsCM();
		}
	}
	~CmHeartbeatPause() {
		if (_wasRunning) {
			_process.StartSyncSettingsCM();
		}
	}
	CmHeartbeatPause(const CmHeartbeatPause &) = delete;
	CmHeartbeatPause &operator=(const CmHeartbeatPause &) = delete;

private:
	USBProcess &_process;
	bool _wasRunning;
};
} // namespace

bool FlashManager::NewEnrollment(std::shared_ptr<Response> res, std::shared_ptr<Request> req) {
	try {
        logMessage("[OTP] Start New Enrollment", 0);
		auto request = Utils::ParseJson(req->content.string()).value().object_items();
		auto secretKey = request["secretKey"].string_value();
		auto approver = request["approver"].string_value();
		std::string serial_number = request["serial"].string_value();
		auto iter = std::find_if(_usbs_process.cbegin(), _usbs_process.cend(), [serial_number](const auto &ele) -> bool {
			return (ele.first == serial_number);
		});
		if (iter == _usbs_process.cend()) {
			res->write(StatusCode::client_error_not_found, JSError("MetaDefender Drive is no longer mounted. Re-mount the device to retry."), JsonHeader());
			return false;
		}
		json11::Json::object usb_obj = iter->second.GetUSBInfo().object_items();
		std::string dos_drive = usb_obj["dos_drive"].string_value();

		OTPDatabase &dtk_otp_database = DriveUtils::GetDTKOTPDatabase();
		bool enroll_sucessful = true;
		std::filesystem::path database_path = Utils::DriveRelativePath(dos_drive, DriveUtils::DRIVE_OTP_DATABASE_PATH);
		std::filesystem::path temp_path = DriveUtils::get_database_path(serial_number);

		auto &process = _usbs_process.at(serial_number);
		CmHeartbeatPause heartbeat_pause(process);

		// Always ensure the OTP database exists: create a dummy DB locally and push it to the drive
		// so enrollment can proceed even if the USB was never initialized by the toolkit before.
		if (!dos_drive.empty()) {
			logMessage("[OTP] Ensure OTP database exists on drive (create dummy if missing)", 0);
			process.create_faked_db(secretKey);
			std::error_code ec;
			std::filesystem::create_directories(database_path.parent_path(), ec);
			Utils::CopyOTPDatabase(temp_path, database_path);
		}

		// If the UI did not provide a secretKey (drive had no enrollInfo yet),
		// default to the first secret key from the database.
		if (secretKey.empty() && fs::exists(temp_path)) {
			OTPDatabase tmp_db(temp_path);
			auto keys = tmp_db.GetSecretKeys(serial_number);
			if (!keys.empty()) {
				secretKey = keys[0].string_value();
				logMessage(simple_format("[OTP] secretKey was empty, defaulting to first key from drive db (serial %)", serial_number), 0);
			}
		}

		{
			std::string dtkAdmin = trim(Utils::SimpleSpawn("whoami").value());
			std::string date = trim(Utils::SimpleSpawn("date /t").value());
			std::string time = trim(Utils::SimpleSpawn("time /t").value());

			OTPDatabase drive_otp_databse(temp_path);
			auto driveInfo = drive_otp_databse.GetCreatedDrivesInfo();
			std::string serial = "";
			if (!driveInfo.empty()) {
				serial = driveInfo[0]["serial"].string_value();
			}
			if (!drive_otp_databse.AdminModeRequired(serial)) {
				// this db is a fake, it does not require adminMode, but we are in version of adminmode
				// so, make it correct
                logMessage("[OTP] Correct the db for enrollment", 0);
				auto secretKeys = drive_otp_databse.GetSecretKeys(serial);
				drive_otp_databse.Clear("Approvers");
				drive_otp_databse.Clear("DriveAdmin");
				// preserve deployment_id from USB metadata so it gets persisted into DriveAdmin
				std::string deployment_id = usb_obj["deployment_id"].string_value();
				// create drive db again
				int count = 10;
				while (!drive_otp_databse.NewDriveMade(dtkAdmin, secretKeys, date + " " + time, json11::Json::object{
																										{ "serial", serial },
																										{ "deployment_id", deployment_id },
																								}) &&
						count-- > 0) {
					std::this_thread::sleep_for(std::chrono::milliseconds(10));
					drive_otp_databse.Clear("Approvers");
					drive_otp_databse.Clear("DriveAdmin");
					logError(simple_format("[OTP] NewDriveMade Failed % % %", dtkAdmin, serial, count), 0);
				}
				OTPDatabase &dtk_otp_database = DriveUtils::GetDTKOTPDatabase();
				dtk_otp_database.NewDriveMade(dtkAdmin, secretKeys, date + " " + time, json11::Json::object{
																							   { "serial", serial },
																							   { "deployment_id", deployment_id },
																					   });
			}
			int count = 10;
			while (enroll_sucessful &&
					!drive_otp_databse.NewEnrollment(dtkAdmin, secretKey, approver, date + " " + time) &&
					count-- > 0) {
				std::this_thread::sleep_for(std::chrono::milliseconds(10));
				drive_otp_databse.Clear("Approvers");
				enroll_sucessful = false;
				logError(simple_format("[OTP] NewEnrollment Failed % % % %", dtkAdmin, secretKey, approver, count), 0);
			}
			enroll_sucessful &= dtk_otp_database.NewEnrollment(dtkAdmin, secretKey, approver, date + " " + time);
			drive_otp_databse.DeleteFakeApprovers(serial);
			Utils::CopyOTPDatabase(temp_path, database_path);
			logMessage("New Enrollment successful", 0);
		}

		// Flip the enrollment flags in settings.json to true on successful enrollment.
		if (enroll_sucessful) {
			process.SetEnrollmentFlags(true);
		}

		json11::Json::object response{
			{ "error", enroll_sucessful ? "" : "Cannot enroll drive" },
		};
		if (enroll_sucessful) {
			if (std::string push_error; !process.PushSettingsIfEnrolled(push_error)) {
				logError(simple_format("[OTP] Failed to push enrollment state to CM: %", push_error), 0);
				response["cm_sync_error"] = push_error;
			}
		}
		UpdateAvailUsbs(true);
		res->write(StatusCode::success_ok, json11::Json(response).dump(), JsonHeader());
		return true;
	} catch (const std::exception &ec) {
        logError(simple_format("[OTP] New Enrollment fail: %", ec.what()), 0);
		res->write(StatusCode::server_error_internal_server_error, json11::Json(json11::Json::object{ { "success", false }, { "error", ec.what() } }).dump(), JsonHeader());
		return false;
	}
}

bool FlashManager::UnEnroll(std::shared_ptr<Response> res, std::shared_ptr<Request> req) {
	try {
        logMessage("[UnEnroll] Start Unenrollment", 0);
		auto jsonBody = Utils::ParseJson(req->content.string()).value();
		std::string usb_serial_number = jsonBody["selected_drive"].string_value();
		auto iter = std::find_if(_usbs_process.cbegin(), _usbs_process.cend(), [usb_serial_number](const auto &ele) -> bool {
			return (ele.first == usb_serial_number);
		});
		if (iter != _usbs_process.cend()) {
			json11::Json::object usb_obj = iter->second.GetUSBInfo().object_items();
			auto dos_drive = usb_obj["dos_drive"].string_value();
			std::filesystem::path database_path = Utils::DriveRelativePath(dos_drive, DriveUtils::DRIVE_OTP_DATABASE_PATH);
			std::filesystem::path temp_path = DriveUtils::get_database_path(usb_serial_number);

			/* Steps [3] below remove/rewrite drive.db3 unconditionally. Without a mounted drive the
			   path used to resolve under the process CWD, so UnEnroll touched a local file and still
			   answered success:true. Fail loudly instead. */
			if (database_path.empty()) {
				logError(simple_format("[UnEnroll] Drive not mounted, refusing to touch OTP database (serial=%)", usb_serial_number), 0);
				res->write(StatusCode::client_error_bad_request, json11::Json(json11::Json::object{
						{ "success", false },
						{ "error", "MetaDefender Drive is not mounted. Re-mount the device to retry." } }).dump(), JsonHeader());
				return false;
			}

			auto &process = _usbs_process.at(usb_serial_number);
			CmHeartbeatPause heartbeat_pause(process);

			// FD-6268: classify by MDD image version. Image <= 4.4.6.11361 has the old db3 format +
			// old firmware (dummy approver unlocks); newer images use the new format (delete db3).
			auto mddVersion = usb_obj["current_version"].string_value();
			bool isOldDb = !Utils::IsNewer(mddVersion, OTPDatabase::OLD_DATABASE_MDD_IMAGE, false);
			logWrite(LogLevel::info, 0, simple_format("[UnEnroll] drive.db3 classified as % (version=%)", isOldDb ? "old" : "new", mddVersion), {});

			/* [1] delete corresponding info in DTK db */
			OTPDatabase &dtk_otp_database = DriveUtils::GetDTKOTPDatabase();
			dtk_otp_database.UnEnroll(usb_serial_number);
            logMessage("[UnEnroll] Unenrollment dtk database", 0);
			std::error_code ec;
			auto ret = Utils::RemoveFile(temp_path, ec);
            logMessage("[UnEnroll] Unenrollment drive database", 0);
			if (!ret) {
				logWrite(LogLevel::info, 0, "[UnEnroll] OTP db does not exist on physical drive", 0, {});
			}

			/* [3] cleanup OTP db on physical drive depending on the drive.db3 generation */
			if (!isOldDb) {
				/* new drive.db3: just remove the OTP db on the physical drive */
				Utils::RemoveFile(database_path, ec);
				logMessage("[UnEnroll] new/other drive.db3 -> removed OTP database", 0);
			} else {
				/* legacy/other drive.db3: restore a dummy database on the drive */
				process.create_faked_db();
				Utils::CopyOTPDatabase(temp_path, database_path);
				logMessage("[UnEnroll] old drive.db3 -> restored dummy database", 0);
			}
			// Flip the enrollment flags in settings.json back to false after unenrollment.
			process.SetEnrollmentFlags(false);

			json11::Json::object response{
				{ "success", true },
				{ "dos_drive", dos_drive },
			};
			if (std::string push_error; !process.PushSettingsIfEnrolled(push_error)) {
				logError(simple_format("[UnEnroll] Failed to push unenrollment state to CM: %", push_error), 0);
				response["cm_sync_error"] = push_error;
			}

			UpdateAvailUsbs(false);
			res->write(StatusCode::success_ok, json11::Json(response).dump(), JsonHeader());
			return true;
		} else {
			logError(simple_format("[UnEnroll] Drive serial not found %", usb_serial_number), 0);
		}
		res->write(StatusCode::client_error_bad_request, json11::Json(json11::Json::object{ { "success", false }, { "error", "serial number not found" } }).dump(), JsonHeader());
		return false;
	} catch (std::exception &ec) {
        logError(simple_format("[UnEnroll] Unenrollment fail: %", ec.what()), 0);
		res->write(StatusCode::success_ok, json11::Json(json11::Json::object{ { "success", false } }).dump(), JsonHeader());
		return false;
	}
}

bool FlashManager::AutoSyncImpl(json11::Json::array tasks) {
	auto serial = webconsole::GetRealSerial();

	// FD-7517: reject a trigger that arrives while a previous one is still
	// running instead of racing it. Both runs share _engine_updater and
	// _networkMonitor, and concurrent full sync passes over identical,
	// deterministically-named engine files caused sharing violations
	// ("error code: 32") and torn-file parse failures ("bad conversion").
	bool expected = false;
	if (!_autoSyncRunning.compare_exchange_strong(expected, true)) {
		logWrite(LogLevel::info, 0, simple_format("[AutoSyncImpl] Sync already in progress for drive %, ignoring duplicate trigger: %", serial, json11::Json(tasks).dump()), {});
		return false;
	}
	// RAII so the flag clears on every exit path, including an early return
	// or an exception unwinding through this function.
	struct AutoSyncGuard {
		std::atomic<bool> &flag;
		~AutoSyncGuard() { flag.store(false); }
	} autoSyncGuard{ _autoSyncRunning };

	logWrite(LogLevel::info, 0, simple_format("[AutoSyncImpl] Starting auto-sync tasks for drive %: %", serial, json11::Json(tasks).dump()), {});

	if (_usbs_process.find(serial) == _usbs_process.end()) {
		logError("Invalid serial " + serial, 0);
		return false;
	}

	for (const auto &task : tasks) {
		std::string task_str = task.string_value();
		using namespace dtkapi;
		if (task_str == TaskNames::sync_engines) {
			_sync_engines_running = std::nullopt;
		} else if (task_str == TaskNames::sync_report) {
			_usbs_process.at(serial).SetProcessReportReady();
		} else if (task_str == TaskNames::download_drive_image) {
			_upgrade.ClearProgress();
			_upgrade.SetTitle("image");
			_upgrade.SetState(Upgrade::State::upgrading);
		}
	}

	std::pair<bool, std::string> enrolled_and_error;
	try {
		enrolled_and_error = _usbs_process.at(serial).IsDriveEnrolledCM(ProcessReport::CheckEnroll_t::Cached);
		if (enrolled_and_error.first) {
			_usbs_process.at(serial).StartSyncSettingsCM();
			logWrite(LogLevel::info, 0, simple_format("[AutoSyncImpl] Sync settings started for drive %", serial), {});
		}
	} catch (const std::exception &e) {
		logWrite(LogLevel::error, 0, simple_format("[AutoSyncImpl] CheckCMEnrollment exception for drive %: %", serial, e.what()), {});
	}

	try {
		_networkMonitor.Start([this](bool connected) {
			this->NetWorkCallback(connected);
		});
	} catch (const std::exception &e) {
		// FD-7517: this used to be unguarded; std::thread construction inside
		// NetworkMonitor::Start can throw (e.g. thread creation failing under
		// resource pressure), and AutoSyncImpl runs on a detached thread, so
		// an uncaught exception here used to terminate the whole process.
		logWrite(LogLevel::error, 0, simple_format("[AutoSyncImpl] NetworkMonitor.Start exception for drive %: %", serial, e.what()), {});
	}

	std::vector<std::thread> task_threads;

	for (const auto &task : tasks) {
		std::string task_str = task.string_value();
		using namespace dtkapi;
		if (task_str == TaskNames::sync_engines) {
			// ----------------------------------------------------------------------------- SYNC ENGINES TASK -----------------------------------------------------------------------------
			task_threads.push_back(std::thread([this, serial, enrolled_and_error]() {
				if (!enrolled_and_error.first) {
					logWrite(LogLevel::info, 0, simple_format("[SyncDriveEngineAndReportImpl] Drive % is not enrolled, skipping engine sync: %", serial, enrolled_and_error.second), {});
					_engine_updater.ClearDownloadProgress();
					_engine_updater.SetError(enrolled_and_error.second);
					_engine_updater.SetState(OnlineUpdater::State::IDLE);
					_sync_engines_running = false;
					return;
				}

				auto LinuxEngineRegex = _usbs_process.at(serial).GetLicensedEngineRegex();
				if (LinuxEngineRegex.empty()) {
					LinuxEngineRegex = {
						"7z_.*_linux",
						"agatha_.*_linux",
						"ahnlab_.*_linux",
						"avira_.*_linux",
						"bitdefender_.*_linux",
						"crowdstrike_.*_linux",
						"dlp_.*_linux",
						"eset_.*_linux",
						"filetype_.*_linux",
						"k7_.*_linux",
						"mcafee_.*_linux",
						"oesis_.*_linux",
						"quickheal_.*_linux"
					};
				}

				std::set<std::string> WindowsEngineRegex{
					"bitdefender_.*_windows",
					"eset_.*_windows",
					"agatha_.*_windows"
				};

				_engine_updater.SetError("");
				const auto enrollment = _usbs_process.at(serial).GetEnrollmentInfo();
				// FD-7297: this drive's CM is the source here, so the drive must let engines come from it.
				const auto enginesFromCm = cm_update_pref::EvaluateEnginesFromCm({ { enrollment["url"].string_value(),
						enrollment[cm_update_pref::kUpdateFromCm][cm_update_pref::kEngineUpdate].bool_value(),
						cm_update_pref::IsReadableEnrollment(enrollment) } });
				if (enginesFromCm != cm_update_pref::EnginesFromCm::Allowed) {
					logWrite(LogLevel::info, 0, simple_format("[SyncDriveEngineAndReportImpl] engines may not come from CM for drive % (%), skipping engine sync",
						serial, cm_update_pref::EnginesFromCmName(enginesFromCm)), {});
					_engine_updater.ClearDownloadProgress();
					_engine_updater.SetError(cm_update_pref::EnginesFromCmMessage(enginesFromCm));
					_engine_updater.SetState(OnlineUpdater::State::IDLE);
					_sync_engines_running = false;
					return;
				}
				auto [good, error] = _engine_updater.ShouldUpdateEnginesFromCM(LinuxEngineRegex, enrollment.object_items());
				if (!good) {
					logWrite(LogLevel::error, 0, simple_format("[SyncDriveEngineAndReportImpl] ShouldUpdateEnginesFromCM failed for drive %: %", serial, error), {});
					_engine_updater.StopDownload();
					_engine_updater.SetError(error);
					logError(error, 0);
					_sync_engines_running = false;
					return;
				}

				_engine_updater.ClearDownloadProgress();
				_sync_engines_running = true;

				auto sync_egine_thread = std::thread([this, LinuxEngineRegex, WindowsEngineRegex, serial]() {
					try {
						logWrite(LogLevel::info, 0, simple_format("[SyncDriveEngineAndReportImpl] Downloading engine packages for drive %", serial), {});
						UpdateEngineStatus();
						_engine_updater.DownloadEnginePackages(LinuxEngineRegex, WindowsEngineRegex, OnlineUpdater::CleanupMode::SYNC);
					} catch (const std::exception &e) {
						logWrite(LogLevel::error, 0, simple_format("[SyncDriveEngineAndReportImpl] DownloadEnginePackage exception for drive %: %", serial, e.what()), {});
					} catch (...) {
						logWrite(LogLevel::error, 0, simple_format("[SyncDriveEngineAndReportImpl] DownloadEnginePackage unknown exception for drive %", serial), {});
					}
				});

				sync_egine_thread.join();

				_engine_updater.SetState(OnlineUpdater::State::IDLE);
				if (!_engine_updater.GetError().empty()) {
					logWrite(LogLevel::error, 0, simple_format("Download error %", _engine_updater.GetError()), nullptr);
					_sync_engines_running = false;
					return;
				}

				if (_usbs_process.find(serial) == _usbs_process.end()) {
					logError("Invalid serial " + serial, 0);
					_sync_engines_running = false;
					return;
				}

				try {
					std::set<std::string> serials;
					serials.insert(serial);
					auto response = CopyEnginesToUSBImpl(serials);
					if (response.array_items().empty()) {
						_engine_updater.SetError("Cannot install engines since no Drive inserted");
					}
				} catch (const std::exception &e) {
					logWrite(LogLevel::error, 0, simple_format("[SyncDriveEngineAndReportImpl] CopyEnginesToUSBImpl exception for drive %: %", serial, e.what()), {});
				} catch (...) {
					logWrite(LogLevel::error, 0, simple_format("[SyncDriveEngineAndReportImpl] CopyEnginesToUSBImpl unknown exception for drive %", serial), {});
				}
				_sync_engines_running = false;
			}));
		} else if (task_str == TaskNames::sync_report) {
			// ----------------------------------------------------------------------------- SYNC REPORT TASK -----------------------------------------------------------------------------
			task_threads.push_back(std::thread([this, serial, enrolled_and_error]() {
				try {
					if (webconsole::GetFlow() == 1) {
						webconsole::SetUserData(json11::Json::object({ { "enrolled", enrolled_and_error.first }, { "error", enrolled_and_error.second } }));
						webconsole::SetUserAction(DTKWebConsole::UserAction::Start);
						webconsole::NotifyUserAction();
					}
					else {
						auto result = _usbs_process.at(serial).SendReport().object_items();
						result["serial"] = serial;
						if (!result["error"].is_null()) {
							logWrite(LogLevel::error, 0, "[SendReport] client_error_bad_request", result);
						}
					}
				} catch (const std::exception &e) {
					logWrite(LogLevel::error, 0, simple_format("Sync report to USB at serial %, error %", serial, e.what()), nullptr);
				}
			}));
		} else if (task_str == TaskNames::download_drive_image) {
			// ----------------------------------------------------------------------------- DOWNLOAD DRIVE IMAGE TASK -----------------------------------------------------------------------------
			task_threads.push_back(std::thread([this, serial, enrolled_and_error]() {
				if (!enrolled_and_error.first) {
					_upgrade.SetError(enrolled_and_error.second);
					_upgrade.SetState(Upgrade::State::failed);
					return;
				}
				try {
					std::string current_image_version;
					std::string enrollment_url;
					{
						std::lock_guard<std::mutex> lock(_mUsbProcess);
						auto it = _usbs_process.find(serial);
						if (it != _usbs_process.end()) {
							current_image_version = it->second.GetUSBInfo()["current_version"].string_value();
							enrollment_url = it->second.GetEnrollmentInfo()["url"].string_value();
						}
					}
					if (!enrollment_url.empty()) {
						auto latest_image_version = _upgrade.DownloadMddPkgYmlVersionPrefix(
							enrollment_url + "/console/drive/update/mdd-pkg.yml",
							(fs::temp_directory_path() / "mdd-pkg.yml").string());
						if (!current_image_version.empty() && current_image_version == latest_image_version) {
							logWrite(LogLevel::info, 0, simple_format("[AutoSyncImpl] Drive % already at latest image version %, skip DownloadMddUpgradePackage", serial, current_image_version), {});
							_upgrade.SetState(Upgrade::State::finishing);
							return;
						}
					}
				} catch (const std::exception &e) {
					logWrite(LogLevel::error, 0, simple_format("[AutoSyncImpl] Image version check exception for drive %: %", serial, e.what()), {});
				}

				if (!_upgrade.TrySetDownloadDriveImageRunning()) {
					logWrite(LogLevel::info, 0, simple_format("[AutoSyncImpl] mdd upgrade package download already running for drive %", serial), {});
					while (_upgrade.IsDownloadDriveImageRunning()) {
						std::this_thread::sleep_for(std::chrono::milliseconds(500));
					}
					if (_upgrade.CurrentState() == Upgrade::UpgradeStateMap.at(Upgrade::State::failed)) {
						logWrite(LogLevel::error, 0, simple_format("[AutoSyncImpl] Skip copy mdd upgrade package for drive % because download failed", serial), {});
						return;
					}
					try {
						CopyMddUpgradePackageToDrive(serial);
					} catch (const std::exception &e) {
						logWrite(LogLevel::error, 0, simple_format("[AutoSyncImpl] CopyMddUpgradePackageToDrive exception for drive %: %", serial, e.what()), {});
					} catch (...) {
						logWrite(LogLevel::error, 0, simple_format("[AutoSyncImpl] CopyMddUpgradePackageToDrive unknown exception for drive %", serial), {});
					}
				} else {
					try {
						DownloadMddUpgradePackage(serial, _usbs_process.at(serial).GetEnrollmentInfo());
					} catch (const std::exception &e) {
						logWrite(LogLevel::error, 0, simple_format("[AutoSyncImpl] DownloadMddUpgradePackage exception for drive %: %", serial, e.what()), {});
					} catch (...) {
						logWrite(LogLevel::error, 0, simple_format("[AutoSyncImpl] DownloadMddUpgradePackage unknown exception for drive %", serial), {});
					}
					_upgrade.SetDownloadDriveImageRunning(false);
				}
			}));
		} else {
			logWrite(LogLevel::info, 0, simple_format("Unknown task % for AutoSyncImpl", task_str), {});
		}
	}

	for (auto &t : task_threads) {
		if (t.joinable()) {
			t.join();
		}
	}

	_networkMonitor.Stop();

	return true;
}

dtkapi::Task FlashManager::MergeSyncEngineStatus(const std::string &serial, USBProcess &usb_process) {
	using namespace json11;
	using namespace dtkapi;
	using EStatus = State::EStatus;

	Task sync_engines_task{
		TaskNames::sync_engines,
		State()
	};

	auto [parse_success, parse_json] = CopyEngineProcess::ConvertToStandardStatus(serial, usb_process.GetStatus().object_items());
	auto download_api_state = ToState(_engine_updater.GetStandardStatus()[TaskNames::sync_engines].object_items());
	auto copy_api_state = ToState((parse_success ? parse_json : Json{})[TaskNames::sync_engines].object_items());

	State tmp_state;
	//Not started yet
	if (!_sync_engines_running.has_value()) {
		if (!NetworkMonitor::IsInternetAvailable()) {
			tmp_state._estatus = EStatus::FAILED;
			tmp_state._step = dtkapi::TaskSteps::download_engines;
			tmp_state._percentage = 0;
			sync_engines_task._state = tmp_state;
		} else {
			tmp_state._estatus = EStatus::PROCESSING;
			tmp_state._step = dtkapi::TaskSteps::checking_engines;
			tmp_state._percentage = 0;
			sync_engines_task._state = tmp_state;
		}
		return sync_engines_task;
	}
	// Stopped
	if (download_api_state._estatus != EStatus::PROCESSING && copy_api_state._estatus != EStatus::PROCESSING) {
		if (download_api_state._estatus == EStatus::FAILED) {
			tmp_state = download_api_state;
		} else if (_sync_engines_running.value() && copy_api_state._estatus != EStatus::FAILED) {
			// Transition state, since download is completed but copy status is not updated yet, show processing to user instead of failed
			// Because download state has a hidden phase which calculate the engine status and it takes some time, but we don't want show 100% as freezing
			tmp_state._estatus = EStatus::PROCESSING;
			tmp_state._step = dtkapi::TaskSteps::copy_engines;
			tmp_state._percentage = 0;
		} else {
			tmp_state = copy_api_state;
		}
	} else {
		// Processing
		tmp_state._estatus = EStatus::PROCESSING;
		if (download_api_state._estatus == EStatus::PROCESSING) {
			tmp_state = download_api_state;
			if (tmp_state._percentage == 0) {
				tmp_state._step = dtkapi::TaskSteps::checking_engines;
			}
		} else if (copy_api_state._estatus == EStatus::PROCESSING) {
			tmp_state = copy_api_state;
		}
	}

	sync_engines_task._state = tmp_state;
	return sync_engines_task;
}

json11::Json FlashManager::GetApiStandardStatus(const std::vector<std::string> &task_filter) {
	using namespace json11;
	using namespace dtkapi;

	Json::object out;
	Json::object tasks;
	State overall_state;
	out["type"] = "status";

	auto exception_call = [&out, &tasks, this]() mutable {
		tasks["message"] = "Please insert the right MetaDefender Drive and try again.";
		tasks["status"] = State::ToString(State::EStatus::FAILED);
		out["task"] = tasks;
		logWrite(LogLevel::info, 0, "api/v1/status. unknown error", out);
		if (_upgrade.IsDownloadDriveImageRunning()) {
			_upgrade.Stop();
		}
		_engine_updater.StopDownload();
	};

	if (webconsole::GetRealSerial().empty()) {
		overall_state._estatus = State::EStatus::NOT_SUPPORT;
		overall_state._percentage = 0;
		overall_state._message = "No Drive is inserted.";
		auto json_state = overall_state.GetJson().object_items();
		tasks.insert(json_state.begin(), json_state.end());
		out["task"] = tasks;
		_engine_updater.StopDownload();
		return out;
	}

	// Determine which tasks to compute
	bool compute_all = task_filter.empty();
	auto should_compute = [&](const std::string &task_name) {
		return compute_all || std::find(task_filter.begin(), task_filter.end(), task_name) != task_filter.end();
	};

	try {
		auto serial = webconsole::GetRealSerial();

		auto common_issue = [&](const std::string &task_name) -> std::pair<bool, json11::Json::object> {
			dtkapi::Task task;
			task._name = task_name;
			if (_usbs_process.find(serial) == _usbs_process.end()) {
				task._state._estatus = dtkapi::State::EStatus::FAILED;
				task._state._message = "No Drive inserted";
				return { true, task.GetJson().object_items() };
			}
			if (auto [enrolled, message] = _usbs_process.at(serial).IsDriveEnrolledCM(ProcessReport::CheckEnroll_t::Cached); !enrolled) {
				task._state._estatus = dtkapi::State::EStatus::FAILED;
				task._state._message = message;
				return { true, task.GetJson().object_items() };
			}
			return { false, {} };
		};

		// Compute only requested tasks
		if (should_compute(TaskNames::sync_engines)) {
			auto [has_issue, detail] = common_issue(TaskNames::sync_engines);
			if (has_issue) {
				tasks.insert(detail.begin(), detail.end());
			} else {
				auto &usb_proccess = _usbs_process.at(serial);
				auto sync_engines_json = MergeSyncEngineStatus(serial, usb_proccess).GetJson().object_items();
				tasks.insert(sync_engines_json.begin(), sync_engines_json.end());
			}
		}

		if (should_compute(TaskNames::sync_report)) {
			auto [has_issue, detail] = common_issue(TaskNames::sync_report);
			if (has_issue) {
				tasks.insert(detail.begin(), detail.end());
			} else {
				if (webconsole::GetFlow() == 1) {
					auto media_passport_json = mediapassport::GetTask();
					tasks.insert(media_passport_json.begin(), media_passport_json.end());
				} else {
					auto &usb_proccess = _usbs_process.at(serial);
					auto sync_report_info = usb_proccess.SendStandardReportStatus().object_items();
					tasks.insert(sync_report_info.begin(), sync_report_info.end());
				}
			}
		}

		if (should_compute(TaskNames::download_drive_image)) {
			auto [has_issue, detail] = common_issue(TaskNames::download_drive_image);
			if (has_issue) {
				tasks.insert(detail.begin(), detail.end());
			} else {
				auto download_drive_image_info = _upgrade.GetDownloadDriveImageStandardStatus().object_items();
				tasks.insert(download_drive_image_info.begin(), download_drive_image_info.end());
			}
		}

		// Calculate overall status based on computed tasks
		bool any_processing = false;

		for (const auto &[key, value] : tasks) {
			if (key == "status" || key == "message" || key == "percentage" || key == "estatus") {
				continue;
			}
			if (value.is_object()) {
				auto task_obj = value.object_items();
				if (task_obj.count("status")) {
					std::string task_status = task_obj["status"].string_value();
					if (task_status == State::ToString(State::EStatus::PROCESSING)) {
						any_processing = true;
						break;
					}
				}
			}
		}

		if (any_processing) {
			overall_state._estatus = State::EStatus::PROCESSING;
		} else if (!tasks.empty()) {
			overall_state._estatus = State::EStatus::WAITING_FOR_REMOVE;
		}

		auto overall_json = overall_state.GetJson().object_items();
		tasks.insert(overall_json.begin(), overall_json.end());

		out["task"] = tasks;
		//logWrite(LogLevel::info, 0, "api/v1/status", out);
		return out;
	} catch (const std::exception &e) {
		exception_call();
		return out;
	} catch (...) {
		exception_call();
		return out;
	}
	return out;
}

bool FlashManager::OpenInExplorer(std::shared_ptr<Response> res, std::shared_ptr<Request> req) {
	std::filesystem::path filepath;
	try {
		json11::Json::object request = Utils::ParseJson(req->content.string()).value().object_items();

		if (!request.count("filepath") || !request["filepath"].is_string()) {
			res->write(StatusCode::client_error_bad_request,
					json11::Json(json11::Json::object{ { "success", false }, { "error", "Missing or invalid 'filepath'" } }).dump(),
					JsonHeader());
			return false;
		}

		filepath = std::filesystem::path(request["filepath"].string_value()).make_preferred();

		std::error_code ec;
		bool is_file_exist = std::filesystem::exists(filepath, ec);
		if (ec) {
			res->write(StatusCode::server_error_internal_server_error,
					json11::Json(json11::Json::object{ { "success", false }, { "error", "Failed to launch Explorer" } }).dump(),
					JsonHeader());
			return false;
		}
		if (!is_file_exist) {
			res->write(StatusCode::client_error_not_found,
					json11::Json(json11::Json::object{ { "success", false }, { "error", simple_format("Support Package is not found in %: Metadefender Drive", filepath.string()[0]) } }).dump(),
					JsonHeader());
			return false;
		}

		int64_t return_code = Utils::ExecuteCommand(simple_format(R"(explorer /select,"%")", filepath.string()), ec);

		res->write(StatusCode::success_ok, json11::Json(json11::Json::object{ { "success", true } }).dump(), JsonHeader());
		return true;

	} catch (std::exception &ec) {
		logError(simple_format(R"(Failed to open file at "%" in explorer: %)", filepath.string(), ec.what()), 0);
		res->write(StatusCode::server_error_internal_server_error,
				json11::Json(json11::Json::object{ { "success", false }, { "error", "Exception occurred" } }).dump(),
				JsonHeader());
		return false;
	}
}

bool FlashManager::GetLastConfiguredOCMInfo(std::shared_ptr<Response> res, std::shared_ptr<Request> req) {
	try {

		std::string ocm_information;
		RegistryData::Singleton().Load(RegistryData::LAST_CONFIG_OCM, ocm_information);
		res->write(StatusCode::success_ok, json11::JsonParse(Utils::Base64_decode(ocm_information)).dump(), JsonHeader());
		return true;

	} catch (std::exception &ec) {
		logWrite(LogLevel::error, 0, "[GetLastConfiguredOCMInfo] exception", ec.what());
		res->write(StatusCode::server_error_internal_server_error,
				json11::Json(json11::Json::object{ { "success", false }, { "error", "Exception occurred" } }).dump(),
				JsonHeader());
		return false;
	}
}

bool FlashManager::GetOTPWaitTime(std::shared_ptr<Response> res, std::shared_ptr<Request> req)
{
    auto request = Utils::ParseJson(req->content.string()).value().object_items();
    std::string serial_number = request["serial_number"].string_value();

    OTPDatabase& dtk_otp_database = DriveUtils::GetDTKOTPDatabase();
    int wait_time = dtk_otp_database.GetWaitTime(serial_number);
    json11::Json::object response{
        {"wait_time", wait_time},
    };
    res->write(StatusCode::success_ok, json11::Json(response).dump(), JsonHeader());

    return true;
}

bool FlashManager::SetOTPWaitTime(std::shared_ptr<Response> res, std::shared_ptr<Request> req)
{
    auto request = Utils::ParseJson(req->content.string()).value().object_items();
    std::string serial_number = request["serial_number"].string_value();
    int wait_time = request["wait_time"].int_value();

    OTPDatabase& dtk_otp_database = DriveUtils::GetDTKOTPDatabase();
    dtk_otp_database.SetWaitTime(serial_number, wait_time);
    json11::Json::object response{
        {"sucess", true},
    };
    res->write(StatusCode::success_ok, json11::Json(response).dump(), JsonHeader());

    return true;
}

void FlashManager::CleanupDrive()
{
	auto cleanup_error_message_process = [](std::string error_message, USBProcess &usb_process) {
		json11::Json::object usb_info = usb_process.GetUSBInfo().object_items();
		if (auto it = error_message.find_last_of(":"); it != std::string::npos && error_message.length() > 1) {
			error_message = trim(error_message.substr(it + 1));
		}
		usb_info["message"] = error_message;
		logWrite(LogLevel::error, 0, simple_format("The Metadefender Drive failed to cleanup"), usb_info);
		usb_process.SetErrorMessageForUSB("The Metadefender Drive " + usb_info["serial"].string_value() + " failed to cleanup: " + error_message);
	};
	for (auto iter = _usbs_process.begin(); iter != _usbs_process.end();) {
		try { // Because corrupted USB may throw exception here and lead to undesired behavior
			iter->second.cleanup_drive_data();
		} catch (const std::filesystem::filesystem_error &fe) {
			cleanup_error_message_process(fe.what(), iter->second);
		} catch (const std::exception &e) {
			cleanup_error_message_process(e.what(), iter->second);
		} catch (...) {
			cleanup_error_message_process("Unknown error reason", iter->second);
		}
		iter++;
	}
}

void FlashManager::NetWorkCallback(bool isConnected) {
	if (g_no_ui) {
		_engine_updater.StopDownload();
	}
}
