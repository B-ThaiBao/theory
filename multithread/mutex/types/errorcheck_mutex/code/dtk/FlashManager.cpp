#include "precomp.h"
#include "FlashManager.h"
#include "DriveAccessWarning.h"
#include "LaunchModeLogic.h"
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
#include "OtpWriteError.h"
#include "OtpDatabaseBackup.h"
#include "ScanReport.h"
#include "ToolkitUpgrade.h"
#include "RegistryData.h"
#include "settings.h"
#include "CmTrust.h"
#include "sqlitedb.h"
#include "DriveAPI.h"
#include "SignYaml.h"
#include "PublicKey.h"

#include "../mdd-license/StringUtils.h"
#include <execution>
#include "CopyWithProgress.h"
#include "Encryption.h"
#include <algorithm>
#include <regex>
#include <vector>
#include <memory>
#include <charconv>
#include <fstream> // FD-9084: the staged package held open while it is hashed and copied
#include <share.h>

#include "NetworkMonitor.h"
#include "HCurl.h"
#include "WhitelistCsv.h"
#include "SupportPackageLogic.h"
#include "HostServices.h"
#include "UpdateCheckLogic.h"
#include "VersionCompare.h"
#include "CmUpdatePreferenceLogic.h"
#include "CmUnenrollLogic.h"
#include "TgzExtract.h"
#include "SupportPackageExt4.h"
#include "SupportPackageFiles.h"

/* FD-8745: what must stay free on the Toolkit's disk beyond the Drive image package and its extracted image, so
   that neither the image update nor Windows ends up writing to a full disk. */
constexpr uint64_t kImageDiskHeadroom = 512ull * 1024 * 1024;

// FD-8745: a byte count for a log line's json, or null when it is not known.
static json11::Json BytesJson(const std::optional<uint64_t> &bytes)
{
	return bytes ? json11::Json(static_cast<double>(*bytes)) : json11::Json();
}

extern std::mutex g_mPhysicalDrives;
extern json11::Json::array g_physicalDrives;
extern std::string g_toolkitUpgradePath;
extern json11::Json g_cachedToolkitInfo;
extern std::atomic_bool g_should_keep_running;

/* FD-8769: RegistryData::RUNNING_PROCESS is read, changed and written back by every support package process -- one
 * recording its 7z, one removing it -- and they now run on their own threads, one per drive. */
static std::mutex g_mRunningProcesses;

class GenerateSupportPackageProcess : public enable_shared_from_this<GenerateSupportPackageProcess>{
public:
	GenerateSupportPackageProcess() = default;
	// FD-8939: a drive refused before anything runs. No staging folder is made or removed: an earlier run may still use it.
	struct Refusal {};
	GenerateSupportPackageProcess(Refusal, json11::Json::object usb_info, const support_package::DeliveryMessage &message)
		: usb_info(std::move(usb_info)) {
		Fail(message);
	}
	~GenerateSupportPackageProcess() {
		logMessage("Cleaning up remaining data in registry after support package has been generated");
		ForgetZipProcess();
	}

	/* FD-8863: with `collect_ext4`, the drive's ext4 rw/ tree is read off the raw disk on the worker once 7z has built the
	 * archive, and deflated straight into it (AddExt4), leaving out `ext4_excluded_dirs` and what 7z leaves out.
	 * FD-8863.1: with `package_files`, the files of this PC and of In-Session Scan follow (AddPackageFiles). */
	GenerateSupportPackageProcess(json11::Json::object usb_info, std::string destination, std::vector<std::string> to_copy, std::vector<std::string> to_exclude,
		std::vector<std::string> cleanup_paths_after = {}, std::vector<std::string> cleanup_paths_on_success = {},
		bool collect_ext4 = false, std::vector<std::string> ext4_excluded_dirs = {},
		std::optional<support_package::PackageFileSources> package_files = std::nullopt)
		: usb_info(usb_info), destination_folder(destination), path_to_copy(to_copy), path_to_exclude(to_exclude),
		  cleanup_paths_after(std::move(cleanup_paths_after)), cleanup_paths_on_success(std::move(cleanup_paths_on_success)),
		  collect_ext4(collect_ext4), ext4_excluded_dirs(std::move(ext4_excluded_dirs)), package_files(std::move(package_files)) {
		state = "Initializing";

		std::string copy = FixFormating(to_copy);
		// FD-8863: the list lives in SupportPackageLogic now, so the ext4 read leaves out the same (SkipExt4Entry).
		const std::vector<std::string> &always_exclude = support_package::AlwaysExclude();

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

		const std::string zip_program = Utils::QuotedUtf8(Utils::ToolkitProgram(R"(tools\7-Zip\7z.exe)"));
		cmd = simple_format(R"(% a -tzip -mx=1 -y -bsp1 -spf2 % % %)", zip_program, quoted_staging, copy, exclude);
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
	// failure can name itself. FD-8863.1: read by support_package::ZipOutputReader, which takes the reason from the line
	// after "System ERROR:" -- the first diagnostic line was the WARNING for a missing "/boot", so a full disk on this PC
	// reached the user as "7-Zip failed: WARNING: The system cannot find the file specified."

	// Why the archive failed, in plain words. Prefers 7z's own diagnostic over the process
	// error_code, and special-cases a full disk so the user is told what to do about it.
	std::string BuildFailureMessage() const {
		if (zip_output.DiskFull()) {
			// FD-7555.1: 7z only ever writes to the staging folder on this PC now, so a disk-full
			// from it names this machine -- pointing the user at the drive would send them to the
			// wrong disk. Running out of room on the drive is reported by DeliverToDrive instead.
			const auto message = support_package::DescribeBuildFailure(ERROR_DISK_FULL, support_package::DiskOf(staging_path));
			return message.summary + " " + message.hint;
		}
		if (ec) {
			return ec.message();
		}
		if (!zip_output.Reason().empty()) {
			return simple_format("7-Zip failed: % (exit code %)", zip_output.Reason(), zip_return_code);
		}
		return simple_format("7-Zip failed with exit code %.", zip_return_code);
	}

	bool CaptureZipOutput(const std::string & line) {
		std::smatch match;
		std::regex percentage_regex("(\\d+)%");

		zip_output.Feed(line);

		if (std::regex_search(line, match, percentage_regex))
		{
			if (match.size() > 1)
			{
				int captured_value = std::stoi(match.str(1));
				// FD-7555.1: compressing is only the first 70% of the job now, so 7z's own 0-100
				// is scaled into that band (FD-8769: this run's share of it); measuring, checking and copying own the rest.
				const int scaled = zip_band_from + captured_value * (zip_band_to - zip_band_from) / 100;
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
			} else if (zip_output.DiskFull()) {
				FailBuilding(ERROR_DISK_FULL);
			} else if (!ec && !zip_output.Reason().empty()) {
				// FD-8863.1: 7-Zip's reason for the user, its exit code for the log only.
				logWrite(LogLevel::error, 0, "[GenerateSupportPackage] " + BuildFailureMessage(), {});
				Fail(support_package::DescribeSevenZipFailure(zip_output.Reason(), support_package::DiskOf(staging_path)));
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
	//
	// FD-8863.2: "detail" is this drive's figures ("240.8 MB required, 200.0 MB available."), kept apart from the summary
	// so the dialog can list the drives that failed for one reason under that reason.
	void SetFailure(const std::string &full, const std::string &summary, const std::string &hint = "",
			const std::string &kind = "", const std::string &detail = "") {
		error_message = full;
		failure_summary = summary;
		failure_hint = hint;
		failure_kind = kind;
		failure_detail = detail;
		// FD-8863.2 (Copilot): the state last, so a poll that reads "Error" also reads its cause -- the UI stops polling
		// at Error and shows what it has.
		state = "Error";
	}

	bool ZipSucceeded() const {
		return !ec && (zip_return_code == ZIP_NO_ERROR || zip_return_code == ZIP_WARNING);
	}

	// FD-7555.1: phases 2-4. The archive exists on this PC, so its size is a measurement rather
	// than an estimate -- no payload guess, no compression assumption, no 1 GB floor.
	void DeliverToDrive() {
#ifdef CREATORTEST
		if (test_before_hash)
			test_before_hash(fs::path(staging_path));
#endif
		/* FD-9084: the staged package is opened, deny-write, BEFORE it is measured and held until the delivery has ended, so
		 * the size, the hash and the copy are one file and nothing can change it in between. Its path is built the same way as
		 * in the copy, so both open the same file. */
		std::ifstream staged(fs::path(staging_path).c_str(), std::ios::in | std::ios::binary, _SH_DENYWR);
		if (!staged) {
			const bool unopenable = StagedPackageUnopenable(); // FD-9084: asked first, so its Windows error goes to the log
			logWrite(LogLevel::error, 0, simple_format("[GenerateSupportPackage] could not open the staged package %: Windows error %", staging_path,
				unopenable ? staged_read_error : 0), {});
			FailBuilding(unopenable ? staged_read_error : 0);
			return;
		}
		std::error_code size_ec;
		const uintmax_t archive_bytes = fs::file_size(staging_path, size_ec);
		if (size_ec) {
			// FD-8863.1: the Windows reason goes to the log; the user gets the fact and the action.
			logWrite(LogLevel::error, 0, simple_format("[GenerateSupportPackage] could not measure %: %", staging_path, size_ec.message()), {});
			FailBuilding(static_cast<uint32_t>(size_ec.value()));
			return;
		}
		overall_progress = kMeasureDone;

		// FD-9084: the package's SHA-256, taken on this PC from the file the copy reads; the drive's copy is not read back.
		const auto hash_started = std::chrono::steady_clock::now();
		const Utils::StreamHashResult hashed = Utils::HashStreamUntilStopped(staged, Utils::HashStream::Algorithm::Sha256,
			[this] { return cancel.load(); });
		if (hashed.stopped) {
			logWrite(LogLevel::info, 0, "[GenerateSupportPackage] stopped while hashing the staged package", {});
			state = "Cancelled";
			return;
		}
		if (hashed.failed || hashed.bytes != archive_bytes || hashed.hex.size() != 64) {
			logWrite(LogLevel::error, 0, simple_format("[GenerateSupportPackage] could not hash the staged package %: read % of % bytes, %",
				staging_path, hashed.bytes, archive_bytes, hashed.failed ? "a read or hashing error" : "short or odd result"), {});
			const support_package::DeliveryMessage message = support_package::DescribeDeliveryFailure(support_package::DeliveryFailure::SourceFailed);
			SetFailure(message.summary + " " + message.hint, message.summary, message.hint);
			return;
		}
		logWrite(LogLevel::info, 0, simple_format("[GenerateSupportPackage] SHA-256 of the staged package: % (% bytes, % ms)", hashed.hex,
			hashed.bytes, std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - hash_started).count()), {});

		/* FD-8863: copied to SupportPackage.zip.tmp and then put in place of the package, the volume flushed and the size
		 * read back from the folder listing, once more when it is wrong (support_package::DeliverPackage). An old package's
		 * space now counts, and it stays until the new one is in place unless the drive cannot hold both. A partial file
		 * on the drive is still worse than none -- it looks like a usable package -- so a failure leaves neither. */
		const fs::path target(destination_folder);
		const std::string dos_drive = usb_info["dos_drive"].string_value();
		support_package::DeliveryOps ops = support_package::DefaultDeliveryOps();
		ops.freeSpace = [root = target.parent_path()] { return Utils::GetFreeSpaceBytes(root); };
		ops.copy = [this, archive_bytes](const fs::path &dst, uint64_t &transferred, uint32_t &error) {
			staged_read_error = 0; // FD-8863.1 (review): this attempt's reason only, not an earlier try's or drive's
			if (overall_progress < kCheckDone) {
				overall_progress = kCheckDone;
			}
			const bool copied = CopyWithProgress::CopyFileDiskProgress(staging_path, dst, transferred, copy_running,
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
			// CopyFileDiskProgress cannot tell a source read error from end-of-file and returns true both ways, so the
			// byte count (checked by DeliverPackage) is what catches a truncated copy. Its last failing call set the error.
			error = copied ? 0 : GetLastError();
			// FD-8863 (review): the package built on this PC could not even be opened -- this PC's failure, not the drive's.
			// FD-8863.1: and why, for the user (an antivirus holding or quarantining it): StagedPackageUnopenable.
			if (!copied && transferred == 0 && !cancel && StagedPackageUnopenable()) {
				error = support_package::kStagedPackageUnreadable;
			}
			return copied;
		};
		ops.flushVolume = [dos_drive] { return Utils::FlushDriveVolume(dos_drive, "support-package"); };
		ops.cancelled = [this] { return cancel.load(); };
		ops.log = [](const std::string &line) { logWrite(LogLevel::info, 0, "[GenerateSupportPackage] " + line, {}); };

		logWrite(LogLevel::info, 0, simple_format("[GenerateSupportPackage] staged % at %; delivering to %",
			Utils::FormatBytes(archive_bytes), staging_path, destination_folder), {});
		const std::string hash_text = support_package::HashFileText(hashed.hex, target.filename().u8string()); // FD-9084
		const support_package::DeliveryResult delivered = support_package::DeliverPackage(archive_bytes, target, hash_text, ops);
		switch (delivered.failure) {
		case support_package::DeliveryFailure::None:
			return;
		case support_package::DeliveryFailure::Cancelled:
			state = "Cancelled";
			return;
		case support_package::DeliveryFailure::NoFreeSpaceInfo: {
			const std::string reason = "Could not determine the free space on the MetaDefender Drive NTFS volume.";
			SetFailure(reason, reason);
			return;
		}
		case support_package::DeliveryFailure::InsufficientSpace: {
			// The hint is singular: it is shown as-is only in this drive's tooltip. The dialog uses "kind" instead and
			// writes its own plural-correct line. FD-8863.2: the figures are this drive's detail, apart from the cause.
			// FD-8863.3: as a pair, so two sizes that round alike carry their exact bytes (QA: "633.2 MB required,
			// 633.2 MB available").
			const auto sizes = Utils::FormatSizePair(delivered.required, delivered.available);
			Fail(support_package::DescribeDriveShortOfSpace(sizes.first, sizes.second), "insufficient_space");
			return;
		}
		default: {
			if (delivered.failure == support_package::DeliveryFailure::SourceFailed && staged_read_error != 0) {
				FailBuilding(staged_read_error); // FD-8863.1: the zip built next to the Toolkit could not be read, and why
				return;
			}
			// FD-8863: a fact and one action. Every drive that fails the same way shares the hint, so the end-of-run
			// dialog shows it once under the list (no kind needed); the row's tooltip shows both.
			const support_package::DeliveryMessage message = support_package::DescribeDeliveryFailure(delivered.failure);
			SetFailure(message.summary + " " + message.hint, message.summary, message.hint);
			return;
		}
		}
	}

	/* FD-8863.1: whether the zip built next to the Toolkit cannot be opened, and why (an antivirus holding or quarantining it,
	 * in staged_read_error). Opened as CopyFileDiskProgress opens it (FILE_SHARE_READ), so a program writing to it fails the
	 * probe as it failed the copy (Copilot). FD-9084: shared with the hash step. */
	bool StagedPackageUnopenable() {
		// FD-9084: the path is built as the copy and the ifstream build it, not through u8path.
		HANDLE source = CreateFileW(fs::path(staging_path).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
			OPEN_EXISTING, 0, nullptr);
		if (source == INVALID_HANDLE_VALUE) {
			staged_read_error = GetLastError();
			return true;
		}
		CloseHandle(source);
		return false;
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

		std::thread worker([&, self, destination]() {
			// FD-8863: 7z's part first, then the ext4 files deflated into the archive it built, each with half the band.
			const int drive_part_done = collect_ext4 ? kCompressDone / 2 : kCompressDone;
			if (!cancel)
				RunZip(cmd, 0, drive_part_done);
			if (collect_ext4 && !cancel && !IsDone() && ZipSucceeded()) {
				try {
					AddExt4(drive_part_done);
				} catch (const std::exception &e) { // the worker has no one above it to catch: the Toolkit would end
					logWrite(LogLevel::error, 0, simple_format("[GenerateSupportPackage] adding the ext4 partition failed: %", e.what()), {});
					FailBuilding(0);
				}
			}
			// FD-8863.1: then the Toolkit's logs, the crash dumps and In-Session Scan's files, read where they are.
			if (package_files && !cancel && !IsDone() && ZipSucceeded()) {
				try {
					AddPackageFiles();
				} catch (const std::exception &e) {
					logWrite(LogLevel::error, 0, simple_format("[GenerateSupportPackage] adding this PC's files failed: %", e.what()), {});
					FailBuilding(0);
				}
			}

			if (cancel && state != "Error") {
				state = "Cancelled";
			}

			// FD-7555.1: compression only got us to 70. Measure the staged archive, check the
			// drive can hold it, then copy -- each reports its own failure, so a problem in
			// either half reaches the user rather than being swallowed.
			if (state != "Error" && state != "Cancelled" && ZipSucceeded()) {
				try {
					DeliverToDrive();
				} catch (const std::exception &e) { // FD-9084: as AddExt4 above: the worker has no one to catch it
					logWrite(LogLevel::error, 0, simple_format("[GenerateSupportPackage] delivering the package failed: %", e.what()), {});
					// FD-9084: the delivery's own wording (as a failed copy to the drive), not a build failure.
					const support_package::DeliveryMessage message = support_package::DescribeDeliveryFailure(support_package::DeliveryFailure::CopyFailed);
					SetFailure(message.summary + " " + message.hint, message.summary, message.hint);
				}
			}
			/* FD-8863: nothing is deleted from the drive here on a Stop any more. Since FD-7555.1 the drive's
			   SupportPackage.zip is the PREVIOUS package until the delivery replaces it, and a Stop during the delivery is
			   cleaned up by DeliverPackage itself -- the old delete destroyed that package, after waiting with no limit while
			   another program held it. */
			// Built on this PC, so it is ours to clean up whether we finished, failed or stopped.
			// This has to happen BEFORE the state is published: support\<serial>\ is reused by
			// every run for the same drive, and the UI can start the next one the moment it sees
			// Completed -- cleaning up afterwards would delete that run's archive out from under
			// 7z while it is writing.
			RemoveStagedArchive();

			if (state != "Error" && state != "Cancelled") {
				// FD-8938: the drive's collected sources go before Completed is published, as the staged archive does
				// above: whoever sees Completed (the UI, a test) sees the drive as the run leaves it.
				RemoveCollectedSources();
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

			std::error_code ec_check_support_package_path;
			std::string support_package_path = destination_folder;
			if (!fs::exists(destination_folder, ec_check_support_package_path)) {
				support_package_path = "doesn't exist";
			}
			logMessage(simple_format("Generate support package completed at % with state %, zip return code %, overall error code %, check support package path error code %", support_package_path, state, zip_return_code, ec, ec_check_support_package_path));
		});

		worker.detach();
	}

	/* FD-8769: one 7z run, its progress scaled into [band_from, band_to]; failure settled by CaptureZipOutput("") once it
	 * ends, and its process recorded while it runs (RecordZipProcessOnce). */
	void RunZip(const std::string &command, int band_from, int band_to) {
		zip_band_from = band_from;
		zip_band_to = band_to;
		zip_return_code = UNUSED_ERROR_CODE;
		ec.clear();
		zip_output = support_package::ZipOutputReader{}; // a reason names its own run
		logMessage(simple_format("generating support package with command: %", command));
		Utils::ExecuteCommand(command, [this](const std::string &line) {
			RecordZipProcessOnce();
			return CaptureZipOutput(line);
		}, process_id_7z, zip_return_code, ec);
		ForgetZipProcess();
		CaptureZipOutput("");
	}

	std::string ResolveDrivePhysicalName() {
		const std::string serial = usb_info["serial"].string_value();
		// The number now, not at plug-in; asked again for a few seconds, as the flash does (ResolvePhysicalNameForExt4).
		constexpr auto kResolveFor = std::chrono::milliseconds(4200);
		constexpr auto kResolveDelay = std::chrono::milliseconds(350);
		const auto give_up = std::chrono::steady_clock::now() + kResolveFor;
		std::string physical_name = DriveUtils::CurrentPhysicalName(serial);
		while (physical_name.empty() && !cancel && std::chrono::steady_clock::now() < give_up) {
			std::this_thread::sleep_for(kResolveDelay);
			physical_name = DriveUtils::CurrentPhysicalName(serial);
		}
		return physical_name;
	}

	/* FD-8863: the drive's ext4 rw/ tree deflated straight into the staged archive, its progress in [band_from,
	 * kCompressDone]. Nothing of the drive is copied to this PC's disk first (FD-8769 copied it to %TEMP%, and a full C:
	 * dropped files from a package that still said Completed). A file the drive cannot give is left out and logged, as
	 * before; the archive failing on this PC fails the package, so it never ends Completed without the drive's files. */
	void AddExt4(int band_from) {
		const std::string serial = usb_info["serial"].string_value();
		const std::string physical_name = ResolveDrivePhysicalName();
		if (physical_name.empty()) {
			if (!cancel)
				logWrite(LogLevel::error, 0, simple_format("[GenerateSupportPackage][%] ext4 not collected: the drive is not listed", serial), {});
			return;
		}
		const auto outcome = support_package::AddExt4ToZip(staging_path, physical_name,
			[this](const std::string &rel_path, bool is_dir) {
				return support_package::SkipExt4Entry(rel_path, is_dir, ext4_excluded_dirs);
			},
			cancel,
			[this, band_from](uint64_t done, uint64_t total) {
				if (total == 0)
					return;
				const int scaled = band_from + static_cast<int>(std::min(done, total) * (kCompressDone - band_from) / total);
				if (overall_progress < scaled)
					overall_progress = scaled;
			});
		const auto &result = outcome.read;
		if (cancel || result.cancelled)
			return; // the worker's cancel path ends it Cancelled and removes the staged archive
		if (result.interrupted && outcome.zip_error == ERROR_INTERNAL_ERROR) { // the walk broke off: not this disk's fault
			Fail(support_package::DescribeExt4ReadStopped());
			return;
		}
		if (outcome.zip_error != 0 || !outcome.zip_restored) {
			FailBuilding(outcome.zip_error != 0 ? outcome.zip_error : ERROR_WRITE_FAULT);
			return;
		}
		if (!result.opened || result.failed > 0) {
			logWrite(LogLevel::error, 0, simple_format("[GenerateSupportPackage][%] ext4 partly collected: opened %, unreadable %, % file(s) failed",
				serial, result.opened, result.unreadable, result.failed), {});
		}
		overall_progress = std::max(overall_progress, static_cast<int>(kCompressDone));
	}

	/* FD-8863.1: the Toolkit's logs, the crash dumps and In-Session Scan's files deflated into the staged archive from where
	 * they are. They were copied onto the drive for 7z first, and on a nearly full drive the copies failed unnoticed: the
	 * package said Completed without most of its crash dumps. A file that cannot be read is left out, logged and listed in
	 * .toolkit-collection.txt; the archive failing on this PC fails the package. */
	void AddPackageFiles() {
		support_package::PackageFileSources sources = *package_files;
		const std::string physical_name = ResolveDrivePhysicalName();
		if (cancel)
			return;
		const std::string fat32_volume = physical_name.empty() ? std::string() : DriveUtils::Fat32VolumeOf(physical_name);
		sources.fat32Root = fs::u8path(fat32_volume);
		support_package::PackageFileList list = support_package::ListPackageFiles(sources);
		if (fat32_volume.empty()) {
			list.warnings.push_back(physical_name.empty()
				? simple_format("boot and efi not collected: the drive % is not listed", usb_info["serial"].string_value())
				: simple_format("boot and efi not collected: no FAT32 partition found on %", physical_name));
		} else {
			logMessage(simple_format("[GenerateSupportPackage][%] boot and efi are read from % (%)", usb_info["serial"].string_value(),
				fat32_volume, physical_name));
		}
		for (const std::string &warning : list.warnings)
			logWrite(LogLevel::warn, 0, "[GenerateSupportPackage] " + warning, {});
		const auto outcome = support_package::AddFilesToZip(staging_path, list.files, list.warnings, cancel);
		if (cancel || outcome.cancelled)
			return; // the worker's cancel path ends it Cancelled and removes the staged archive
		if (outcome.zip_error != 0 || !outcome.zip_restored) {
			FailBuilding(outcome.zip_error != 0 ? outcome.zip_error : ERROR_WRITE_FAULT);
			return;
		}
		logMessage(simple_format("[GenerateSupportPackage] added % of % file(s) of the drive's boot and efi, this PC and In-Session Scan (% bytes), % left out",
			outcome.added, list.files.size(), outcome.bytes, outcome.left_out.size()));
		package_files_added_whole = outcome.added_whole; // FD-8938: what RemoveCollectedSources may remove
		package_files_changed = outcome.added_changed;
		package_files_listed.clear();
		for (const support_package::PackageFile &file : list.files)
			package_files_listed.push_back(file.source);
	}

	/* FD-6787.1: unlike cleanup_paths_after (DTK's own staging copies, which are safe to discard regardless of outcome),
	 * these are ORIGINAL source files collected as-is (SMC's smc_diagnostics.tar.gz), removed only from a run that
	 * completes. FD-8938: and only one AddPackageFiles added whole. 7-Zip took the file before and skipped it with only a
	 * warning when it could not read it, which still counted as success: the package said Completed without it, and it
	 * was removed from the drive all the same. A file the drive does not have is not said: most drives have no SMC file. */
	void RemoveCollectedSources() {
		const auto among = [](const std::vector<fs::path> &added, const fs::path &source) {
			return std::any_of(added.begin(), added.end(), [&source](const fs::path &p) { return support_package::SamePath(p, source); });
		};
		for (const std::string &cleanup_path : cleanup_paths_on_success) {
			const fs::path source = fs::u8path(cleanup_path);
			if (!among(package_files_added_whole, source)) {
				std::error_code exists_ec;
				if (fs::exists(source, exists_ec)) {
					const char *why = among(package_files_changed, source)
						? "it changed while it was read, so the package does not hold it as it is"
						: among(package_files_listed, source)
							? "it could not be read, so it is not in the package (see .toolkit-collection.txt in it)"
							: "it is not a regular file the package takes, so it is not in the package";
					logWrite(LogLevel::warn, 0, simple_format("[GenerateSupportPackage] % kept on the drive: %", cleanup_path, why), {});
				}
				continue;
			}
			// One file, never a folder (Copilot: fs::remove would also delete an empty one put at that path since it was
			// read): DeleteFileW fails on a folder.
			if (!DeleteFileW(source.c_str())) {
				const DWORD error = GetLastError();
				logWrite(LogLevel::warn, 0,
					simple_format("[GenerateSupportPackage] cleanup collected source % failed: %",
						cleanup_path, std::system_category().message(static_cast<int>(error))), {});
			} else {
				logMessage(simple_format("[GenerateSupportPackage] removed % from the drive: the package holds it", cleanup_path));
			}
		}
	}

	/* FD-8769: 7z starts on the worker once the ext4 copy is done, so the worker records its process, at 7z's first line of
	 * output -- 7z always prints its banner -- for the next start to stop it if this one dies (KillPreviousProcesses). */
	void RecordZipProcessOnce() {
		if (zip_process_recorded || process_id_7z == 0) {
			return;
		}
		zip_process_recorded = true;
		std::lock_guard lock(g_mRunningProcesses);
		std::string running_processes;
		RegistryData::Singleton().Load(RegistryData::RUNNING_PROCESS, running_processes);
		running_processes += " " + std::to_string(process_id_7z);
		RegistryData::Singleton().Save(RegistryData::RUNNING_PROCESS, running_processes);
	}

	// Drops the 7z RecordZipProcessOnce recorded, once it has ended (each run records its own).
	void ForgetZipProcess() {
		if (!zip_process_recorded)
			return;
		zip_process_recorded = false;
		std::lock_guard lock(g_mRunningProcesses);
		std::string running_processes;
		RegistryData::Singleton().Load(RegistryData::RUNNING_PROCESS, running_processes);
		// Whole ids only: " 12" must not cut the start of " 1234", another drive's 7z.
		std::istringstream ids(running_processes);
		std::string id;
		std::string kept;
		while (ids >> id) {
			if (id != std::to_string(process_id_7z))
				kept += " " + id;
		}
		running_processes = kept;
		RegistryData::Singleton().Save(RegistryData::RUNNING_PROCESS, running_processes);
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
		status["failure_detail"] = failure_detail; // FD-8863.2: this drive's figures
		status["failure_kind"] = failure_kind;
		status["percent"] = overall_progress;
		status["state"] = state;
		result.insert({ "generating", status });
		return result;
	}

	bool IsDone() const { return state == "Completed" || state == "Error" || state == "Cancelled"; }
#ifdef CREATORTEST
	// FD-9084: CreatorTest only: runs on the worker right before the staged package is opened and hashed.
	void SetTestBeforeHash(std::function<void(const fs::path &)> hook) { test_before_hash = std::move(hook); }
#endif
private:

	std::string FixFormating(const std::vector<std::string> &paths, std::function<std::string(const std::string &p_path)> get_prefix_callback = nullptr) {
		return support_package::FormatPathArgs(paths, get_prefix_callback);
	}

	// The tooltip's sentence: the cause, this drive's figures, the action.
	static std::string FullSentence(const support_package::DeliveryMessage &message) {
		return message.summary + (message.detail.empty() ? std::string() : " " + message.detail) + " " + message.hint;
	}
	/* FD-8863.1: the end-of-run dialog shows the cause on the drive's line and the action once under the list (shared by
	 * the drives that failed alike); the drive row's tooltip shows both. A failure of the zip built next to the Toolkit
	 * (support\<serial>\) names the disk it runs from and the cause Windows gave, never a code. FD-8863.2: the dialog
	 * groups the drives under their cause; figures go in the detail. */
	void Fail(const support_package::DeliveryMessage &message, const std::string &kind = "") {
		SetFailure(FullSentence(message), message.summary, message.hint, kind, message.detail);
	}
	/* FD-8863.3: the free space of the disk the zip is built on, taken once when the build fails ("Available while
	 * generating", QA: a figure as of the failure, not one that changes while the dialog is open). Measured at the support
	 * folder, not the drive letter's root: under a folder-mounted volume or a junction that root is another volume
	 * (Copilot, FD-8863.2). The folder stays when a run's support\<serial>\ is removed; the root is used without it. */
	std::optional<uint64_t> StagingFreeSpace() const {
		std::error_code ec;
		const fs::path staging = fs::absolute(fs::u8path(staging_dir), ec);
		if (ec)
			return std::nullopt;
		const fs::path folder = fs::is_directory(staging.parent_path(), ec) ? staging.parent_path() : staging.root_path();
		return Utils::GetFreeSpaceBytes(folder);
	}
	void FailBuilding(uint32_t windows_error) {
		if (windows_error == ERROR_DISK_FULL || windows_error == ERROR_HANDLE_DISK_FULL) {
			// FD-8863.2: the part-built zip gives its space back before the free space is measured (the worker removes the
			// staging folder again at the end, which is harmless).
			RemoveStagedArchive();
			const std::optional<uint64_t> free_bytes = StagingFreeSpace();
			Fail(support_package::DescribeBuildFailure(ERROR_DISK_FULL, support_package::DiskOf(staging_path), "",
				free_bytes ? Utils::FormatBytes(*free_bytes) : std::string()));
			return;
		}
		Fail(support_package::DescribeBuildFailure(windows_error, support_package::DiskOf(staging_path),
			windows_error != 0 ? Utils::GetErrorMessageUtf8(windows_error) : std::string()));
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
	std::string failure_detail{ "" }; // FD-8863.2
	// FD-7555: 7z's own first diagnostic line, and whether it named a full disk.
	support_package::ZipOutputReader zip_output; // FD-8863.1: why the last 7z run failed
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
	bool collect_ext4{ false }; // FD-8863: AddExt4 runs after 7z
	std::vector<std::string> ext4_excluded_dirs;
	std::optional<support_package::PackageFileSources> package_files; // FD-8863.1: AddPackageFiles runs after AddExt4
	std::vector<fs::path> package_files_added_whole; // FD-8938: the sources AddPackageFiles added whole (worker thread)
	std::vector<fs::path> package_files_changed;     // FD-8938: and those it added as they were while they changed
	std::vector<fs::path> package_files_listed;      // FD-8938: every source it tried
	uint32_t staged_read_error{ 0 }; // FD-8863.1: why the zip built here could not be opened for the copy (worker thread)
#ifdef CREATORTEST
	std::function<void(const fs::path &)> test_before_hash; // FD-9084: set before Trigger, read by the worker only
#endif
	bool zip_process_recorded{ false }; // worker thread only
	int zip_band_from{ 0 };
	int zip_band_to{ kCompressDone };
};

namespace {
std::string FieldOf(const json11::Json::object &object, const std::string &key) {
	const auto found = object.find(key);
	return found == object.end() ? std::string() : found->second.string_value();
}

// FD-8939: without a drive letter "/license" and "\SupportPackage.zip" are on this PC's disk, not the drive.
std::shared_ptr<GenerateSupportPackageProcess> RefusalIfNoDriveLetter(const json11::Json::object &usb_info) {
	const std::string dos_drive = FieldOf(usb_info, "dos_drive");
	if (support_package::IsDriveLetter(dos_drive))
		return nullptr;
	logWrite(LogLevel::warn, 0, simple_format("[GenerateSupportPackage][%] not generated: the drive's NTFS volume has no drive letter (\"%\")",
		FieldOf(usb_info, "serial"), dos_drive), {});
	return std::make_shared<GenerateSupportPackageProcess>(GenerateSupportPackageProcess::Refusal{}, usb_info,
		support_package::DescribeNoDriveLetter());
}
} // namespace

#ifdef CREATORTEST
json11::Json CreatorTestRefuseSupportPackage(const json11::Json::object &usb_info) {
	const auto refused = RefusalIfNoDriveLetter(usb_info);
	return refused ? refused->GetStatus() : json11::Json();
}

json11::Json CreatorTestRunSupportPackage(const json11::Json::object &usb_info, const std::string &destination,
	const std::vector<std::string> &to_copy, const std::vector<std::string> &ext4_excluded_dirs,
	std::function<void(std::function<void()> stop)> on_start, std::optional<support_package::PackageFileSources> package_files,
	std::function<void()> after_done, int status_reads, std::vector<std::string> cleanup_paths_on_success,
	std::function<void(const fs::path &staged, std::function<void()> stop)> before_hash)
{
	auto process = std::make_shared<GenerateSupportPackageProcess>(usb_info, destination, to_copy, std::vector<std::string>{},
		std::vector<std::string>{}, std::move(cleanup_paths_on_success), /*collect_ext4=*/true, ext4_excluded_dirs,
		std::move(package_files));
	if (on_start) {
		on_start([weak = std::weak_ptr<GenerateSupportPackageProcess>(process)] {
			if (const auto running = weak.lock())
				running->Stop();
		});
	}
	if (before_hash) {
		process->SetTestBeforeHash([weak = std::weak_ptr<GenerateSupportPackageProcess>(process), before_hash](const fs::path &staged) {
			before_hash(staged, [weak] {
				if (const auto running = weak.lock())
					running->Stop();
			});
		});
	}
	process->Trigger();
	const auto give_up = std::chrono::steady_clock::now() + std::chrono::minutes(2);
	while (!process->IsDone() && std::chrono::steady_clock::now() < give_up)
		std::this_thread::sleep_for(std::chrono::milliseconds(20));
	if (after_done)
		after_done();
	json11::Json status = process->GetStatus();
	for (int read = 1; read < status_reads; ++read)
		status = process->GetStatus();
	return status;
}
#endif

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
		StopPreConfig(); // FD-8710: an enrollment holds one of the drives cleared below (its claim's USBProcess)
		// FD-8142: the USB callback is stopped (and its thread joined) first, so nothing is still reading the drives.
		UsbEvent::UnregisterCallbackFunction();
		// _usbs_process is declared before _workers, so it would be destroyed AFTER the pool. A flash that
		// finishes during that destruction calls ScheduleTask, which posts to the pool. Clearing the drives here
		// destroys them while the (joined, so discarding) pool still exists.
		_usbs_process.clear();
}

void FlashManager::InitProcess()
{
	_engine_updater.Init();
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

	// FD-8592: like the FD-7252 marker above, a drive plugged in before the Toolkit started gets no USB event, so its
	// log copy starts here.
	ScheduleToolkitLogCopies();

	UsbEvent::RegisterCallbackFunction(std::bind(&FlashManager::UpdatePhysicalDevice, this));
	{
		std::error_code ec;
		std::filesystem::create_directory(_engine_updater.GetLinuxEngineFolder(), ec);
	}
	UpdateAvailUsbs(true);
	logWrite(LogLevel::info, 0, "Initialization completed, start to auto CM tasks", {});
	ScheduleTask([this]() {
		RunAutoCMTasks();
	});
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
    // FD-8234.2: from the update server, not Central Management -- FD-8234 is on hold for design and decisions.
    ToolkitUpgrade::CheckToolkitUpdate();
}

void FlashManager::Initialize()
{
	DriveUtils::RemoveStaleExt4Copies(); // FD-8769
	Utils::StartParagonLeftPaused();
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

void FlashManager::StopAllTasks() {
	_workers.stop();
	_workers.wait();
	StopPreConfig();
}

/* FD-8710: an enrollment is not cut short here; it is waited for, as main() waited for the REST thread that ran it before
 * (RESTServerI().Wait()). Waited for without _mPreConfig, so a /pre-config arriving meanwhile is refused at once. */
void FlashManager::StopPreConfig() {
	std::future<void> run;
	{
		std::lock_guard<std::mutex> lock(_mPreConfig);
		_preConfigStopped = true;
		run = std::move(_preConfigRun);
	}
	if (run.valid()) {
		run.wait();
	}
}

/* FD-8710 (Copilot review): an enrollment runs off the REST thread and leaves its drive's state IDLE. While it runs, it reads
 * the drive's files and checks its OTP lock and CM state, then writes settings.json and the credentials through the drive's
 * ProcessReport. A route that takes no drive claim could change any of these during the enrollment. A licence activation
 * rewrites the whole settings.json from an earlier read, a report send rebinds the ProcessReport, and an OTP or Skip by Hash
 * change passes its "not managed" check before the enrollment saves its credentials. While the enrollment ran on the one REST
 * thread, that thread kept such routes out. The eject and the routes that claim the drive (/cm/unenroll) are ordered by the claim.
 * The same thread kept out the routes that end this process or Windows (round 3): the apply script stops the Toolkit with
 * Stop-Process -Force, and the restart forces Windows down at once. Either would cut an enrollment off mid-upload, or before it
 * rolls back a registration CM already has. Once one of them has started, no enrollment starts either (_preConfigStopped). */
static constexpr const char *kEnrollmentInProgress = "An enrollment is in progress. Try again when it has finished.";

std::unique_lock<std::mutex> FlashManager::LockOutEnrollment() {
	std::unique_lock<std::mutex> lock(_mPreConfig);
	if (_preConfigRunning) {
		lock.unlock();
	}
	return lock;
}

void FlashManager::Shutdown() {
	// While main's locals (the log stream among them) are still alive: a heartbeat left running logs into a stream that is gone.
	// FD-8984: a trust may still be starting the CM work of its drives: it first, then what it started, and both before the
	// heartbeats are stopped below (Copilot review: one restarted after that loop outlived main's log stream).
	_certChecks.Shutdown();
	_certTrusts.Shutdown();
	std::vector<std::future<void>> requeueRuns;
	{
		std::lock_guard<std::mutex> lock(_mCertRequeue);
		requeueRuns.swap(_certRequeueRuns);
	}
	for (auto &run : requeueRuns) {
		if (run.valid()) {
			run.wait();
		}
	}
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
	// FD-8835: a CM reachability check logs too; each ends within its timeouts.
	std::map<std::string, std::future<void>> reachRuns;
	{
		std::lock_guard<std::mutex> lock(_mCmReachRuns);
		reachRuns.swap(_cmReachRuns);
	}
	for (auto &run : reachRuns) {
		if (run.second.valid()) {
			run.second.wait();
		}
	}
}

void FlashManager::ForgetEjectedDrives(const json11::Json::array &drives, eject::RecentlyEjected::Clock::time_point refreshStarted)
{
	std::set<std::string> present;
	for (const auto &usb : drives) {
		present.insert(usb["SerialNumber"].string_value());
	}
	eject::RecentlyEjected::Forgotten forgotten;
	{
		std::lock_guard<std::mutex> ejectedLock(_mRecentlyEjected);
		forgotten = _recentlyEjected.Forget(present, refreshStarted, eject::RecentlyEjected::Clock::now());
	}
	for (const auto &serial : forgotten.gone) {
		logWrite(LogLevel::info, 0, simple_format("[ForgetEjectedDrives] ejected drive % is gone", serial), {});
	}
	for (const auto &serial : forgotten.back) {
		logWrite(LogLevel::info, 0, simple_format("[ForgetEjectedDrives] ejected drive % is back: plugged in again", serial), {});
	}
}

void FlashManager::UpdatePhysicalDevice()
{
	logWrite(LogLevel::info, 0, "[callback calling] add/remove device detection", {});
	// FD-8238: before anything is asked of Windows, so a drive ejected from here on is not judged by this pass.
	const auto refreshStarted = eject::RecentlyEjected::Clock::now();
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
	// FD-8238: after the drive list has dropped a drive this refresh no longer found; ended before that, the mark let
	// /drives list the ejected drive again until UpdateUsbProcess removed it.
	ForgetEjectedDrives(g_physicalDrives, refreshStarted);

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

	ScheduleToolkitLogCopies();
	// only verify smart touch when Kiosk installed, must run asap because time sensitive
	if (Utils::IsMetadefenderKioskInstalled()) {
		auto ss = USBUtils::SimpleSpawn(Utils::QuotedAnsi(Utils::SystemProgram(L"powershell.exe")) + R"( -NoProfile -Command "& { Get-CimInstance Win32_DiskDrive | ForEach-Object { $d=$_; $lds=Get-CimAssociatedInstance -InputObject $d -Association Win32_DiskDriveToDiskPartition | Get-CimAssociatedInstance -Association Win32_LogicalDiskToPartition | Select-Object -Expand DeviceID; [PSCustomObject]@{ SystemName=$d.SystemName; DeviceID=$d.DeviceID; MediaType=$d.MediaType; Model=$d.Model; Partitions=$d.Partitions; LogicalDrives=$lds } } | ConvertTo-Json -Depth 4 -Compress }")");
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
void FlashManager::ScheduleToolkitLogCopies()
{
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
}
void FlashManager::CopyToolkitLogToDrive(const std::string &serial)
{
	std::string dos_drive;
	std::string skipped; // FD-8592: why this call copies nothing, said in the log; empty when it copies
	{
		std::lock_guard<std::mutex> lock(_mUsbProcess);
		auto it = _usbs_process.find(serial);
		if (_logCopiedSerials.find(serial) != _logCopiedSerials.end()) {
			skipped = "a copy is already done or running on this plug";
		}
		else if (it == _usbs_process.end()) {
			skipped = "the drive is not plugged in any more";
		}
		else {
			auto usb_info = it->second.GetUSBInfo().object_items();
			dos_drive = usb_info["dos_drive"].string_value();
			auto partition_count = usb_info["partition_count"].string_value();
			if (dos_drive.empty()) {
				skipped = "it has no drive letter yet (tried again at the next drive change)";
			}
			else if (partition_count != std::to_string(3)) {
				skipped = simple_format("it has '%' partitions, a MetaDefender Drive has 3", partition_count);
			}
			else {
				// FD-8592: taken before the copy, so the start and an early USB event cannot both copy on one plug.
				_logCopiedSerials.insert(serial);
			}
		}
	}
	if (!skipped.empty()) {
		logWrite(LogLevel::info, 0, simple_format("[CopyToolkitLogToDrive] DTK log not copied to drive %: %", serial, skipped), {});
		return;
	}
	// A copy that did not happen is tried again at the next drive change.
	const auto release = [this, &serial]() {
		std::lock_guard<std::mutex> lock(_mUsbProcess);
		_logCopiedSerials.erase(serial);
	};

	std::error_code ec;
	fs::path src_log = Utils::GetToolkitLogFilePath();
	if (!fs::exists(src_log, ec)) {
		release();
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
	_copyToolkitLog(src_log, dest_log, copy_ec);
	if (!mk_ec && !copy_ec) {
		logMessage(simple_format("[CopyToolkitLogToDrive] Copied DTK log % -> %", src_log.string(), dest_log.string()));
	}
	else {
		release();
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
		/* FD-8710 (Copilot review, round 6): the drive's letter copied under _mUsbProcess, which an enrollment's FollowDriveLetter
		 * moves it under; the copy is checked, queued and written by that letter, without the lock. */
		auto usb_info = UsbInfoOf(serial);
		if (!usb_info) {
			continue;
		}
		try {
			auto copyProgress = std::make_unique<CopyEngineProcess>(_engine_updater.GetLinuxEngineFolder(), _engine_updater.GetWindowsAvDatabaseFolder(),
				(*usb_info)["dos_drive"].string_value(), serial);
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
				/* A drive being flashed is left to its flash. Building the object below for it runs the PowerShell
				   volume lookup (its settings folder is gone), which takes minutes while disks are being written, and
				   this function holds _mUsbProcess: the flash status poll waited for it and the UI stayed at 0% until
				   the image was nearly written. Only present drives reach this loop; an unplugged one was removed by
				   RemoveNonAvailVolumes above. */
				if (const auto known = _usbs_process.find(usb["SerialNumber"].string_value());
						known != _usbs_process.end() && known->second.IsFlashRunning()) {
					continue;
				}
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

/* FD-8170: managed when central_mgmt (settings.json, else configuration.json) has both url and registration_code,
   as ProcessReport::IsEnrolledCM requires. Quiet, unlike ReadEnrollmentInfo: no file or no central_mgmt is the normal case.
   FD-8596: the central_mgmt object itself when managed, so the enrolled list can show its server and sync settings;
   null when not managed.
   FD-8704: nullopt when the files could not be read: no letter, or a settings.json that is there and cannot be parsed (the
   Toolkit rewrites it in place, so a read in between finds it empty or half-written) unless configuration.json enrolls the
   drive. That read says nothing about the enrollment; it used to say "not managed", and the OTP screen showed a managed
   drive's QR action for one poll. */
static std::optional<json11::Json> ReadCmCentralMgmt(const USBProcess &process, const std::string &dos_drive) {
	if (dos_drive.empty())
		return std::nullopt;
	bool unreadable = false;
	for (const auto &relative : { std::filesystem::path("settings") / "settings.json", std::filesystem::path("configuration") / "configuration.json" }) {
		const auto path = Utils::DriveRelativePath(dos_drive, relative);
		std::error_code ec;
		if (!process.CmFileExists(path, ec)) {
			if (ec)
				unreadable = true;
			continue;
		}
		const auto root = Utils::ReadJsonFromFile(path);
		if (!root.has_value()) {
			unreadable = true;
			continue;
		}
		if (!(*root)["central_mgmt"].is_object())
			continue;
		const auto &central = (*root)["central_mgmt"];
		if (!central["url"].string_value().empty() && !central["registration_code"].string_value().empty())
			return central;
		break;
	}
	if (unreadable)
		return std::nullopt;
	return json11::Json();
}

// FD-8704: what the drive's files say, or, when they cannot be read, what they said the last time they could.
static json11::Json CmCentralMgmt(const USBProcess &process, const std::string &dos_drive) {
	return process.SettleCmCentralMgmt(ReadCmCentralMgmt(process, dos_drive));
}

static bool IsCmManagedDrive(const USBProcess &process, const std::string &dos_drive) {
	return CmCentralMgmt(process, dos_drive).is_object();
}

/* FD-9083: what ProcessReport::CheckRegistration needs of a plugged drive besides its server: the registration code its files
 * hold (`central`, CmCentralMgmt), its deployment id (the drive's, else settings.json's license, as LoadDeploymentInfo reads it)
 * and its version, from `info` (USBProcess::GetUSBInfo). */
struct RegistrationInputs {
	std::string regCode;
	std::string deploymentId;
	std::string mddVersion;
};
static RegistrationInputs RegistrationInputsOf(const json11::Json &info, const json11::Json &central, const std::string &dos_drive) {
	RegistrationInputs inputs{ central["registration_code"].string_value(), info["deployment_id"].string_value(),
			info["current_version"].string_value() };
	if (inputs.deploymentId.empty() && !dos_drive.empty()) {
		if (const auto settings = Utils::ReadJsonFromFile(Utils::DriveRelativePath(dos_drive, std::filesystem::path("settings") / "settings.json"))) {
			inputs.deploymentId = (*settings)["license"]["deployment_id"].string_value();
		}
	}
	return inputs;
}

/* FD-8596: managed by Central Management, which locks the drive's OTP and Skip by Hash in the Toolkit: the drive's files
   say so, or its heartbeat runs (an enrollment made since the files were last read; FD-8170 marks the OTP list the same way). */
static bool IsCmManagedProcess(const USBProcess &process, const std::string &dos_drive) {
	return process.IsHeartbeatRunning() || IsCmManagedDrive(process, dos_drive);
}

/* FD-8596: the OTP lock as the drive's own settings\drive.db3 has it now, read from a copy so the drive's file is never
   opened for writing. The copy sits beside the Toolkit's own copy of that database (DriveUtils::get_database_path), not
   in %TEMP%, and goes on every path. No file: no lock. nullopt when the file is there but cannot be read. */
static std::optional<cm_unenroll::OtpLock> ReadDriveOtpLock(const std::string &serial, const std::string &dos_drive) {
	const auto on_drive = Utils::DriveRelativePath(dos_drive, DriveUtils::DRIVE_OTP_DATABASE_PATH);
	std::error_code ec;
	if (!std::filesystem::exists(on_drive, ec)) {
		return ec ? std::nullopt : std::optional<cm_unenroll::OtpLock>(cm_unenroll::OtpLock{});
	}
	// One copy per read: a Verify, an enrollment and a Skip by Hash import of the same drive may read it at once.
	static std::atomic<unsigned> reads{ 0 };
	const auto copy = DriveUtils::get_database_path(serial).parent_path() /
			("otp-check-" + serial + "-" + std::to_string(++reads) + ".db3");
	if (!Utils::CopyOTPDatabase(on_drive, copy, 5)) {
		std::filesystem::remove(copy, ec);
		return std::nullopt;
	}
	std::optional<cm_unenroll::OtpLock> lock;
	try {
		OTPDatabase database(copy, false);
		lock = cm_unenroll::LockFrom(database.GetDriveEnrollmentInfo(serial), database.AdminModeRequired(serial));
	} catch (const std::exception &e) {
		logWrite(LogLevel::error, 0, simple_format("[OtpCheck] [%] the drive's OTP database could not be read", serial), e.what());
	}
	std::filesystem::remove(copy, ec);
	return lock;
}

/* FD-8596: the drive's OTP lock checked against `code` (never logged). NotLocked and CodeMatches let the action through;
   nullopt when the lock could not be read, which refuses it with cm_unenroll::kOtpUnreadable. */
static std::optional<cm_unenroll::OtpGate> CheckDriveOtp(const std::string &serial, const std::string &dos_drive, const std::string &code) {
	const auto lock = ReadDriveOtpLock(serial, dos_drive);
	if (!lock) {
		return std::nullopt;
	}
	return cm_unenroll::CheckOtp(*lock, code, std::time(nullptr));
}

static bool OtpGateRefuses(cm_unenroll::OtpGate gate) {
	return gate == cm_unenroll::OtpGate::CodeMissing || gate == cm_unenroll::OtpGate::CodeWrong;
}

// FD-8596: the Security Codes verified for "Set Up Enrollment", held until /pre-config uses them.
static cm_unenroll::OtpGrants &EnrollOtpGrants() {
	static cm_unenroll::OtpGrants grants;
	return grants;
}

/* FD-8117: a drive with the MDD layout (3 partitions) but no NTFS letter is one Windows did not
   mount -- automount off, partition offline, or a USB storage policy -- not a corrupted one, and
   "Please reflash" there would erase the logs a support package is meant to collect. The UI
   (DriveSimple, AdminCodeController) matches this text, so keep the two in sync. FD-8213: the Create Drives row
   shows it from "status_reason" (DriveStatusReason) and matches nothing. */
static const std::string kDataPartitionNotMountedWarning =
		"MetaDefender Drive data partition is not mounted by Windows. Assign it a drive letter in Disk Management, then refresh";

static bool IsDataPartitionNotMounted(const std::string &dos_drive, const std::string &status, const std::string &partition_count) {
	return status == StatusNotInstalled && dos_drive.empty() && partition_count == "3";
}

/* FD-8213: why a plugged drive is in its status, when the status alone misleads. A drive Windows did not mount reads
   "Not installed" as a blank stick does, so every drive list (Create Drives too, not only the Lock screen) carries the
   reason; empty when there is nothing to explain. A blank stick has no reason: "Not installed" is what it is. */
static std::string DriveStatusReason(const json11::Json::object &usbInfo) {
	const auto field = [&usbInfo](const char *name) {
		const auto it = usbInfo.find(name);
		return it == usbInfo.end() ? std::string() : it->second.string_value();
	};
	return IsDataPartitionNotMounted(field("dos_drive"), field("status"), field("partition_count")) ? kDataPartitionNotMountedWarning
	                                                                                                 : std::string();
}

/* FD-8760: the Windows error reading the drive's lock files (settings\settings.json, settings\drive.db3), 0 when both can be
   read or are not there. Everything the lock checks below decide rests on reading them, and a file Windows will not open
   read the same as a missing or damaged one. */
static unsigned long DriveLockReadError(const std::string &dos_drive) {
	for (const auto &relative : { fs::path("settings") / "settings.json", DriveUtils::DRIVE_OTP_DATABASE_PATH }) {
		const auto path = Utils::DriveRelativePath(dos_drive, relative);
		if (path.empty())
			continue;
		const auto error = Utils::ReadOpenError(path);
		if (error != 0 && error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND)
			return error;
	}
	return 0;
}

std::string ComputeOtpWarning(const std::string &dos_drive, const std::string &serial,
		const std::string &deployment_id, const std::string &version,
		const std::string &status, const std::filesystem::path &temp_path) {
	static const std::string warningMsg = "MetaDefender Drive is corrupted. Please unenroll to reset Centralized Scanning Profile";
	// The UI (DriveSimple, AdminCodeController) matches this text and blocks the drive's OTP actions on it.
	static const std::string reflashMsg = "MetaDefender Drive is corrupted. Please reflash";
	if (status == StatusNotInstalled)
		return reflashMsg;

	/* FD-8760: Windows would not let the Toolkit read the lock files (a removable storage policy, security software). The
	   checks below then saw no database, or a database with no header, and said "corrupted. Please unenroll", which sent
	   the operator to unenroll a drive whose lock was fine, and which could not have been written either. */
	if (!dos_drive.empty()) {
		if (const auto error = DriveLockReadError(dos_drive); error != 0) {
			static std::mutex reported_mutex;
			static std::set<std::string> reported; // this runs on every USB change and Lock screen poll
			std::lock_guard<std::mutex> lock(reported_mutex);
			if (reported.insert(serial + "|" + std::to_string(error)).second) {
				logWrite(LogLevel::error, 0, simple_format("[OtpWarning][%] the lock files on % cannot be read: Windows error % (%)",
						serial, dos_drive, error, Utils::GetErrorMessage(error)), {});
			}
			return drive_access::Warning(error);
		}
	}

	/* FD-8672: a settings file that is all zeros. NTFS returns zeros for a file whose size reached the drive but whose data
	   did not -- a drive pulled before its cache was written out. Before this the drive just read as not enrolled (no
	   'central_mgmt' in it), and unenrolling or re-enrolling it rewrites one file of a drive whose other files may be just as
	   damaged: on KIOSK-9FTWWB4 the same drive also had a launcher DLL that no longer loaded and a damaged folder index. So it
	   is reported as what it is, and before the OTP checks below, which unenrolling could not fix either. */
	if (!dos_drive.empty()) {
		for (const auto &relative : { fs::path("settings") / "settings.json", fs::path("configuration") / "configuration.json" }) {
			const auto path = Utils::DriveRelativePath(dos_drive, relative);
			if (path.empty() || !otp_db::ZeroFilled(path))
				continue;
			// Logged once per drive and file: this runs on every USB change, and on every flash-status poll after a flash.
			static std::mutex reported_mutex;
			static std::set<std::string> reported;
			std::lock_guard<std::mutex> lock(reported_mutex);
			if (reported.insert(serial + "|" + path.string()).second) {
				logWrite(LogLevel::error, 0, simple_format("[DamagedDrive][%] % holds only zero bytes: the drive was most likely "
						"unplugged before its data was written out. Reporting it as corrupted, to be reflashed", serial, path.string()), {});
			}
			return reflashMsg;
		}
	}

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
	if (_otpLockWrites.load() > 0) {
		return;
	}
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

static void SyncDtkOtpDatabase(const std::string &serial, const std::filesystem::path &temp_path, const json11::Json::object &usbInfo)
{
	/* FD-7254 | a db error here must not escape: this runs on the service main
	   thread at startup and an uncaught SQLite exception aborts the process */
	try {
		OTPDatabase drive_otp_databse(temp_path, false);

		auto secretKeys = drive_otp_databse.GetSecretKeys(serial);
		auto drvAdmInfo = drive_otp_databse.GetCreatedDrivesInfo(serial);
		std::string dtkAdmin = trim(Utils::SimpleSpawn(Utils::QuotedAnsi(Utils::SystemProgram(L"whoami.exe"))).value());
		std::string timedate = trim(Utils::SimpleSpawn("date /t").value()) + " " + trim(Utils::SimpleSpawn("time /t").value());
		if (!drvAdmInfo.empty()) {
			dtkAdmin = drvAdmInfo[0]["dtkAdmin"].string_value();
			timedate = drvAdmInfo[0]["createdTime"].string_value();
		}
		OTPDatabase &dtk_otp_database = DriveUtils::GetDTKOTPDatabase();
		dtk_otp_database.NewDriveMade(dtkAdmin, secretKeys, timedate, usbInfo);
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
            /* A drive being flashed: its letter and partition count differ only because the flash deleted the
               partitions. Following that here runs the PowerShell volume lookup while the caller holds _mUsbProcess
               (see UpdateUsbProcess), and changes the drive object under the flash thread. The flash sets the letter,
               status and version itself when it is done, and the status marker below is written on the next pass. */
            if (process.IsFlashRunning()) {
                continue;
            }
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
        // FD-8170: the unenroll prompt warns about Central Management. Not inside the database read: a drive whose OTP
        // database is missing or corrupt is unenrolled too (ComputeOtpWarning's "Please unenroll").
        usbGeneralInfo["cm_managed"] = IsCmManagedDrive(process, dos_drive);
        auto otpWarning = DriveStatusReason(usbGeneralInfo);
        if (otpWarning.empty())
            otpWarning = ComputeOtpWarning(dos_drive, serial, usbGeneralInfo["deployment_id"].string_value(), usbGeneralInfo["current_version"].string_value(), usbGeneralInfo["status"].string_value(), temp_path);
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
			SyncDtkOtpDatabase(serial, temp_path, process.GetUSBInfo().object_items());
		}
		else if (!dos_drive.empty() && !std::filesystem::exists(database_path)) {
			DriveUtils::GetDTKOTPDatabase().UnEnroll(serial);
		}
        if (writeBackOtpDb) {
            /* FD-8672: this runs on every USB change, and the copy was never committed, so the drive could be unplugged
               with settings\drive.db3 still in the write-back cache (on KIOSK-9FTWWB4 it was written 80 s before an
               unplug whose eject Windows had refused). */
            /* FD-8672: and only when there is something to write. temp_path was copied FROM the drive moments ago and
               this loop only reads it, so it is normally the same bytes; rewriting the drive's file anyway puts the drive
               through a write -- and a window in which an unplug can damage it -- on every USB change, and on every
               flash-status poll after a flash, for nothing. */
            if (otp_db::SameContent(temp_path, database_path)) {
                logWrite(LogLevel::debug, 0, simple_format("[OTP][%] drive OTP database unchanged, not rewritten", serial), {});
            }
            else if (Utils::CopyOTPDatabase(temp_path, database_path, otp_write::kCopyAttempts)) {
                Utils::FlushDriveVolume(dos_drive, "otp-database");
            }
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
    // FD-8488.1: asked before the catalog is counted, as GET /engines does: a download that ends meanwhile then never
    // pairs "downloaded" with the count of the catalog before it.
    const auto catalogDownload = _engine_updater.LatestCatalogDownload();
    auto outdatedEnginesCnt = EngineManager::OutdatedEnginesCount(_engine_updater.GetLinuxEngineFolder(), _enginesInfo,
        catalogDownload == OnlineUpdater::CatalogDownload::Downloaded);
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
    // FD-8710 (Copilot review, round 5): the drives read under _mUsbProcess, as GET /drives reads them. An enrollment's
    // FollowDriveLetter moves a drive's letter under that lock while this route runs.
    std::unique_lock<std::mutex> drivesLock(_mUsbProcess);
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
            // FD-9030: by build, as each side spells it -- the manifest 4.4.12a.16929 against a drive dpkg calls 4.4.12.16929.
            if (VersionCompare::Compare(imageCurrVer, driveVersion) > 0)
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
    drivesLock.unlock();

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
            {"outdated", outdatedEnginesCnt },
            // FD-8488.1: unless "downloaded", the count is from a catalog this run has not downloaded: the card is not green.
            {"catalog_download", OnlineUpdater::CatalogDownloadName(catalogDownload)}}},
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

/* FD-8765: {"problems": [{"service": "winmgmt", "message": "..."}]}, empty when the services the Toolkit needs to list and
   create drives can run. Create Drives shows the messages: with winmgmt disabled its list is empty and nothing else would
   say why. Read on every request (the SCM answers at once), so setting a service right shows on the next poll. */
bool FlashManager::GetHostServices(std::shared_ptr<Response> res, std::shared_ptr<Request>)
{
	json11::Json::array problems;
	for (const auto &problem : host_services::Problems())
		problems.push_back(json11::Json::object{ { "service", problem.service }, { "message", problem.message } });
	res->write(json11::Json(json11::Json::object{ { "problems", problems } }).dump(), JsonHeader());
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
		// FD-8238: a drive just ejected is left out until a refresh catches up. _mRecentlyEjected is a leaf lock, held
		// only for each look-up.
		const auto now = eject::RecentlyEjected::Clock::now();
		const auto hidden = [this, now](const std::string &serial) {
			std::lock_guard<std::mutex> ejectedLock(_mRecentlyEjected);
			return _recentlyEjected.Hides(serial, now);
		};
		std::lock_guard<std::mutex> lock(_mUsbProcess);
		/* FD-8596: My OPSWAT Integration asks for the Security Code of a drive with an OTP lock, and Skip by Hash too, so
		   every list names each drive's approvers. Taken from the OTP list, refreshed as the Lock screen refreshes it. */
		RefreshOtpDrivesIfChanged();
		std::map<std::string, json11::Json::array> approvers;
		for (const auto &otp_drive : otp_drives) {
			approvers[otp_drive["serial"].string_value()] = cm_unenroll::ApproverNames(otp_drive["enrollInfo"].array_items());
		}
		json11::Json::array allDriveInfo;
		for (auto iter = _usbs_process.begin(); iter != _usbs_process.end(); ++iter) {
			auto serial = iter->first;
			if (hidden(serial)) {
				continue;
			}
			auto &process = iter->second;
			auto usbGeneralInfo = process.GetUSBInfo().object_items();
			std::string status = usbGeneralInfo["status"].string_value();
			if (!queryStatus.empty() && status == StatusNotInstalled) {
				continue;
			}

			auto licenseInfo = process.GetLicenseStatus();
			usbGeneralInfo.insert({ { "license_status", licenseInfo["display_status"].string_value() },
					{ "license_tier", licenseInfo["tier"].string_value() } });
			/* FD-8596: every list, not only the OTP one, says whether Central Management manages the drive: Skip by Hash and
			   My OPSWAT Integration need it. Read as the OTP list reads it (UpdateAvailUsbs): settings.json, a small file. */
			const auto central = CmCentralMgmt(process, usbGeneralInfo["dos_drive"].string_value());
			usbGeneralInfo["cm_managed"] = process.IsHeartbeatRunning() || central.is_object();
			// FD-8596: the enrolled list's Server and Sync columns; never the registration code.
			if (central.is_object()) {
				usbGeneralInfo["cm"] = cm_unenroll::CmSummary(central);
			}
			const auto names = approvers.find(serial);
			usbGeneralInfo["otp_approvers"] = names == approvers.end() ? json11::Json::array{} : names->second;
			// FD-8213: read from the drive as it is now, not from the OTP list, which is rebuilt only on USB changes.
			if (auto reason = DriveStatusReason(usbGeneralInfo); !reason.empty()) {
				usbGeneralInfo["status_reason"] = reason;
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
			allDriveInfo.erase(std::remove_if(allDriveInfo.begin(), allDriveInfo.end(),
				[&hidden](const json11::Json &drive) { return hidden(drive["serial"].string_value()); }),
				allDriveInfo.end());
			/* FD-8170: the cached list misses a Central Management enrollment made since it was built; the
			   drive's heartbeat runs only once the toolkit has confirmed that enrollment.
			   FD-8596: ...and an unenrollment too (My OPSWAT Integration's Unenroll, or CM deleting the drive):
			   the list is rebuilt only when drive.db3 changes, so a plugged drive is read again on every poll,
			   as the other lists read it. An unplugged drive keeps what the list says. */
			for (auto &drive : allDriveInfo) {
				const auto usb = _usbs_process.find(drive["serial"].string_value());
				if (usb == _usbs_process.end()) {
					continue;
				}
				const bool managed = IsCmManagedProcess(usb->second, usb->second.GetUSBInfo()["dos_drive"].string_value());
				if (drive["cm_managed"].bool_value() != managed) {
					auto marked = drive.object_items();
					marked["cm_managed"] = managed;
					drive = marked;
				}
			}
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
		/* FD-8710 (Copilot review): a flash takes no drive claim, and FlashImage accepts the IDLE state an enrollment leaves, so
		 * it could format a drive the enrollment reads, writes or uploads. Held until the flashes have started. */
		const auto noEnrollment = LockOutEnrollment();
		if (!noEnrollment.owns_lock()) {
			res->write(StatusCode::client_error_conflict, JSError(kEnrollmentInProgress), JsonHeader());
			return false;
		}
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
		// FD-8710 (Copilot review): a report send rebinds the drive's ProcessReport (SetMDDrivePhysicalDisk), which an
		// enrollment is using, and takes no drive claim.
		const auto noEnrollment = LockOutEnrollment();
		if (!noEnrollment.owns_lock()) {
			res->write(StatusCode::client_error_conflict, JSError(kEnrollmentInProgress), JsonHeader());
			return false;
		}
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

/* FD-8691: A DRIVE'S LETTER IS THE ONE THE LAST USB REFRESH FOUND, AND WINDOWS CAN HAVE MOVED IT SINCE.
 *
 * QA's data partition went from D: to E: (D: then held the drive's ext4 volume), and the enrollment that followed wrote
 * settings.json to D:. All of an enrollment goes through that letter: the CM-managed and Security Code checks read the
 * drive's files by it -- an OTP database that is not there reads as "no lock" -- and the enrollment writes by it. So the
 * drive's letter is looked up again by serial before any of that runs, the way the USB refresh does it (UpdatePhysicalDevice,
 * then UpdateAvailUsbs): the slow listing outside _mUsbProcess, the plugged drive changed under it.
 * A lookup that finds no data partition for the drive -- not listed, or no NTFS letter -- confirms nothing: the drive is
 * left as it was (a listing that failed once must not blank a drive's letter) and the caller does not go on.
 *
 * Copilot review: this runs before the drive is claimed, and must. A removal (RemoveNonAvailVolumes, from the USB refresh)
 * holds _mUsbProcess while it waits for the drive's claim to end, so a claim's holder that waits for _mUsbProcess never
 * ends -- and every other user of the lock waits with it. Moving a plugged drive's letter needs no claim: the USB refresh
 * does it to every drive, claimed or not. */
std::string FlashManager::FollowDriveLetter(const std::string &serial)
{
	// Every plugged drive passed as known, as the USB refresh passes them: the lookup finds their letters and gives none
	// back to a drive whose letter was removed on purpose (FD-7305.1, FD-8001.1).
	std::set<std::string> known{ serial };
	{
		std::lock_guard<std::mutex> lock(_mUsbProcess);
		for (const auto &plugged : _usbs_process) {
			known.insert(plugged.first);
		}
	}
	LogicalDrive::Instance().UpdateLogicalDisksInfo();
	const auto disks = DriveUtils::GetDriveInfo(known);
	const auto disk = std::find_if(disks.begin(), disks.end(), [&serial](const json11::Json &d) {
		return d["SerialNumber"].string_value() == serial;
	});
	if (disk == disks.end()) {
		logWrite(LogLevel::warn, 0, simple_format("[FollowDriveLetter] [%] Windows does not list the drive now", serial), {});
		return {};
	}
	std::lock_guard<std::mutex> lock(_mUsbProcess);
	const auto plugged = _usbs_process.find(serial);
	if (plugged == _usbs_process.end()) {
		return {}; // removed meanwhile; claiming it says so
	}
	USBProcess &usb = plugged->second;
	const auto before = usb.GetUSBInfo()["dos_drive"].string_value();
	const auto now = DriveUtils::GetNtfsDriveLetter(LogicalDrive::Instance().GetLogicalDiskInfo(), (*disk)["LogicalDrives"].string_value());
	if (now.empty()) {
		logWrite(LogLevel::warn, 0, simple_format("[FollowDriveLetter] [%] Windows lists no data partition letter for the drive now", serial),
				json11::Json::object({ { "letter_before", before }, { "logical_drives", (*disk)["LogicalDrives"] } }));
		return {};
	}
	if (now == before) {
		return now;
	}
	logWrite(LogLevel::info, 0, simple_format("[FollowDriveLetter] [%] the drive's letter moved since the USB refresh", serial),
			json11::Json::object({ { "from", before }, { "to", now } }));
	usb.SetDosDriveForUSB(*disk);
	// SetDosDriveForUSB resolves the letter again from the shared table, which another refresh may have changed meanwhile.
	const auto holds = usb.GetUSBInfo()["dos_drive"].string_value();
	if (holds != now) {
		logWrite(LogLevel::warn, 0, simple_format("[FollowDriveLetter] [%] the drive's letter changed again while it was followed", serial),
				json11::Json::object({ { "found", now }, { "holds", holds } }));
		return {};
	}
	return now;
}

std::optional<json11::Json::object> FlashManager::UsbInfoOf(const std::string &serial)
{
	std::lock_guard<std::mutex> lock(_mUsbProcess);
	const auto plugged = _usbs_process.find(serial);
	if (plugged == _usbs_process.end()) {
		return std::nullopt;
	}
	return plugged->second.GetUSBInfo().object_items();
}

std::vector<json11::Json::object> FlashManager::PluggedUsbInfo()
{
	std::vector<json11::Json::object> infos;
	std::lock_guard<std::mutex> lock(_mUsbProcess);
	for (const auto &plugged : _usbs_process) {
		infos.push_back(plugged.second.GetUSBInfo().object_items());
	}
	return infos;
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
		} else if (const auto enrolled = usb->IsDriveEnrolledCM(ProcessReport::CheckEnroll_t::Online); !enrolled.first) {
			// FD-9083: and why (a refused registration code read as "not enrolled" with nothing more), in CM's words cut short
			logWrite(LogLevel::info, 0, simple_format("[RunAutoCMTasksImpl] drive with serial % is not enrolled in CM, skip syncing setting & sending report: %",
					serial, enrolled.second.substr(0, 200)), {});
			/* FD-9114: a drive CM deleted while the Toolkit was closed or the drive unplugged. The heartbeat that clears such an
			 * enrollment when the Toolkit stays open never starts for it, so it is cleared here once CM confirms the deletion. */
			if (!operation.Cancelled() &&
					usb->ForgetEnrollmentIfRemovedFromCm(operation.CancelFlag()) == ProcessReport::RemovedFromCm::Cleared) {
				logWrite(LogLevel::info, 0, simple_format("[RunAutoCMTasksImpl] drive with serial %: CM no longer holds it; its enrollment is cleared", serial), {});
			}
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

		/* FD-8236: the Toolkit must not hold the drive while Windows removes it. The CM work in flight is asked to stop
		 * and awaited, as the pre-config does (ClaimDrive with preempt); a flash, an engine copy, an activation or a
		 * BitLocker key read is not cut short -- the eject is refused; a report upload and the heartbeat are stopped.
		 * Then Windows is asked as "Safely Remove Hardware" asks it (DriveUtils::EjectDrive): a refusal leaves the
		 * drive whole and is reported, instead of a drive half removed that stayed listed and vanished later. */
		eject::Outcome outcome = eject::Outcome::Failed;
		std::string dos_drive;
		std::string busy_with;
		auto claim = ClaimDrive(usb_serial_number, /*preempt=*/true, /*wantInfo=*/true);
		if (!claim) {
			logError(simple_format("Drive serial not found %", usb_serial_number), 0);
		} else {
			dos_drive = claim.info["dos_drive"].string_value();
			if (auto busy = claim.usb->BusyWith()) {
				busy_with = *busy;
				outcome = eject::Outcome::Busy;
			} else {
				claim.usb->StopSendReport();
				const bool heartbeat = claim.usb->IsHeartbeatRunning();
				if (heartbeat) {
					claim.usb->StopSyncSettingsCM();
				}
				outcome = DriveUtils::EjectDrive(claim.info["physical_name"].string_value());
				if (outcome != eject::Outcome::Ejected && heartbeat) {
					claim.usb->StartSyncSettingsCM(); // vetoed or failed: the drive stays, so does its sync with CM
				}
			}
			logWrite(outcome == eject::Outcome::Ejected ? LogLevel::info : LogLevel::warn, 0, "[EjectUSB] eject result",
				json11::Json::object({ { "serial", usb_serial_number }, { "dos_drive", dos_drive },
					{ "outcome", eject::OutcomeName(outcome) }, { "busy_with", busy_with } }));
			if (outcome == eject::Outcome::Ejected) {
				// Left out of /drives from now on, rather than until the device-change refresh drops it seconds later. Recorded
				// before the claim goes, so an enrollment that claims the drive next sees it (PreConfigRun).
				NoteEjected(usb_serial_number, eject::RecentlyEjected::Clock::now());
			}
		}
		// `claim` is released when this scope ends, after the answer is written; a removal seen meanwhile waits for it.
		res->write(StatusCode::success_ok, json11::Json(json11::Json::object{
			{"success", outcome == eject::Outcome::Ejected},
			{"dos_drive", dos_drive },
			{"outcome", eject::OutcomeName(outcome) },
			{"message", eject::Message(outcome, busy_with) },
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

void FlashManager::NoteEjected(const std::string &serial, eject::RecentlyEjected::Clock::time_point at)
{
	std::lock_guard<std::mutex> ejectedLock(_mRecentlyEjected);
	_recentlyEjected.Mark(serial, at);
	++_ejectsOf[serial];
}

std::uint64_t FlashManager::EjectsOf(const std::string &serial)
{
	std::lock_guard<std::mutex> ejectedLock(_mRecentlyEjected);
	const auto found = _ejectsOf.find(serial);
	return found == _ejectsOf.end() ? 0 : found->second;
}

/* FD-8710: the REST server runs every handler on its one thread (MsgServer), and an enrollment lasts as long as Central
 * Management takes to answer it -- its vPack upload alone is about a hundred requests. Run there, it held back every other
 * request until it had ended, among them the eject meant to stop it (EjectUSB: ClaimDrive with preempt). So it runs on a thread
 * of its own, which writes the answer; Simple-Web-Server sends it once the last reference to the response is gone. One
 * enrollment at a time: a second request is refused, instead of queued behind the first or preempting it. The connection's
 * timeout_content (300 s from the request) still bounds the wait for the answer, as it did. */
bool FlashManager::PreConfig(std::shared_ptr<Response> res, std::shared_ptr<Request> req) {
	// The Origin echoed back is the REST thread's (middleware::t_response_origin): read here, so the answer written later has it.
	const auto header = JsonHeader();
	std::lock_guard<std::mutex> lock(_mPreConfig);
	if (_preConfigStopped) {
		res->write(StatusCode::server_error_service_unavailable, JSError("The MetaDefender Drive Toolkit is closing."), header);
		return false;
	}
	if (_preConfigRunning) {
		res->write(StatusCode::client_error_conflict, JSError("An enrollment is already in progress. Try again when it has finished."), header);
		return false;
	}
	_preConfigRunning = true;
	try {
		_preConfigRun = std::async(std::launch::async, [this, res, req, header]() mutable {
			try {
				PreConfigRun(res, req, header);
			} catch (const std::exception &e) {
				logWrite(LogLevel::error, 0, "[PreConfig] the enrollment request failed", e.what());
				res->write(StatusCode::server_error_internal_server_error, JSError("Unexpected error"), header);
			}
			{
				// Before the answer goes: a request its client sends next finds the enrollment over.
				std::lock_guard<std::mutex> done(_mPreConfig);
				_preConfigRunning = false;
			}
			// std::async keeps this callable as long as its future: the answer goes out when these references go, not then.
			res.reset();
			req.reset();
		});
	} catch (const std::exception &e) { // no thread for the run
		_preConfigRunning = false;
		logWrite(LogLevel::error, 0, "[PreConfig] the enrollment could not be started", e.what());
		res->write(StatusCode::server_error_internal_server_error, JSError("Unexpected error"), header);
		return false;
	}
	return true;
}

bool FlashManager::PreConfigRun(std::shared_ptr<Response> res, std::shared_ptr<Request> req, const HttpHeader &header) {
    auto request_payload = Utils::ParseJson(req->content.string()).value();
    auto central_mgmt = request_payload["central_mgmt"].object_items();

	RegistryData::Singleton().Save(RegistryData::LAST_CONFIG_OCM, Utils::Base64_encode(json11::Json(central_mgmt).dump()));

    auto drive_selected = request_payload["drive_selected"].array_items();
    if (central_mgmt.empty() || drive_selected.empty()) {
        res->write(SimpleWeb::StatusCode::client_error_not_found, JSError("invalid request data"), header);
        return false;
    }
	// FD-8596: {serial: code} for the drives with an OTP lock, from the Security Code step. Never logged.
	const auto security_codes = request_payload["security_codes"];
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
		const auto code = cm_unenroll::CodeFor(security_codes, serial);
		futures.push_back(std::async(std::launch::async, [this, &central_mgmt, serial, code] {
			// FD-8710: read before the letter lookup, compared once the drive is claimed (below).
			const auto ejectsBeforeLookup = EjectsOf(serial);
			// FD-8691: the letter Windows has for the drive now, for the checks below that read the drive by it and the
			// enrollment that writes by it. Before the claim (Copilot review): see FollowDriveLetter.
			const auto letter = FollowDriveLetter(serial);
			// FD-6683: the drive is claimed under _mUsbProcess, so a concurrent eject either sees this operation and
			// waits for it, or has already removed the drive (reported below). FD-8142: an operation already in
			// flight -- the check after a flash, a report send -- is asked to stop and awaited without _mUsbProcess.
			auto claim = ClaimDrive(serial, /*preempt=*/true, /*wantInfo=*/true);
			/* FD-8710: an eject that came between the letter lookup and this claim has had Windows remove the drive, which stays
			 * listed until the next USB refresh; its letter may be another volume's by now. EjectUSB counts the eject before it
			 * lets the drive go, so the count read before the lookup differs now, however long this claim waited (Copilot review:
			 * not the /drives mark, which ends after kHideFor). An eject before the lookup: Windows no longer lists the drive. */
			const bool ejected = EjectsOf(serial) != ejectsBeforeLookup;
			if (!claim || ejected) {
				logWrite(LogLevel::error, 0, simple_format("[PreConfig] Drive % was removed before enrollment", serial), {});
				auto removed = cm_enroll::EnrollDriveResult::Failure("Drive was removed", std::string{}, std::string{}).ToJson();
				removed["serial"] = serial;
				return removed;
			}
			const auto mdd_version = claim.info["current_version"].string_value();
			const auto dos_drive = claim.info["dos_drive"].string_value();
			const auto refused = [&](const std::string &error) {
				auto failure = cm_enroll::EnrollDriveResult::Failure(error, mdd_version, dos_drive).ToJson();
				failure["serial"] = serial;
				return failure;
			};
			// The claim's letter is the one Windows confirmed unless a USB refresh moved it again in between.
			if (letter.empty() || dos_drive != letter) {
				logWrite(LogLevel::warn, 0, simple_format("[PreConfig] [%] refused: Windows did not confirm the drive's data partition", serial),
						json11::Json::object({ { "confirmed", letter }, { "holds", dos_drive } }));
				return refused(cm_enroll::kDataPartitionNotFound);
			}

			/* FD-8596: a drive Central Management already manages is unenrolled first (My OPSWAT Integration lists it as
			   enrolled, not to enroll), and a drive with an OTP lock needs its approver's Security Code: once enrolled, its
			   OTP settings come from CM. A wrong code fails only that drive. */
			/* FD-9083: except a drive whose CM refuses its registration code (cm_registration::Classify): CM changed the code, and
			   the drive cannot be unenrolled either, so it is enrolled again from the start. The Toolkit asks CM itself here, as
			   the drive's own work would: the page's list may be older than the code. Any other answer keeps the refusal. */
			bool reenroll = false;
			bool resumeBeat = false; // FD-9083: the heartbeat stopped for the Security Code check of an enrollment again runs again if refused
			if (IsCmManagedProcess(*claim.usb, dos_drive)) {
				std::string url;
				cm_registration::Check check;
				std::string checkFailure;
				try {
					const auto central = CmCentralMgmt(*claim.usb, dos_drive);
					const auto inputs = RegistrationInputsOf(claim.info, central, dos_drive);
					url = central["url"].string_value();
					check = ProcessReport::CheckRegistration(url, inputs.regCode, inputs.deploymentId, inputs.mddVersion,
							Utils::DriveRelativePath(dos_drive, "certificates").string(), cm_unenroll::kReachTimeoutSec, "[" + serial + "]");
				} catch (const std::exception &e) { // review: the check failing is not a refusal; the drive is refused as before
					checkFailure = std::string("the registration code check failed: ") + e.what();
				}
				if (!check.Refused()) {
					logWrite(LogLevel::warn, 0, simple_format("[PreConfig] [%] refused: already managed by Central Management (%)", serial,
							checkFailure.empty() ? cm_registration::Describe(check) : checkFailure), {});
					return refused(cm_unenroll::kAlreadyManaged);
				}
				logWrite(LogLevel::info, 0, simple_format("[PreConfig] [%] % refuses the drive's registration code: enrolling it again", serial, url), {});
				reenroll = true;
				// Security review: as /cm/unenroll, no beat may apply CM's OTP slot while the Security Code below is checked.
				resumeBeat = claim.usb->IsHeartbeatRunning();
				claim.usb->StopSyncSettingsCM();
			}
			const auto refusedCode = [&](const std::string &error) {
				if (resumeBeat) {
					claim.usb->StartSyncSettingsCM(); // security review: nothing was changed; the drive works on as before
				}
				return refused(error);
			};
			// The token /otp/verify handed out stands for the code verified then; a code sent as it is is checked now.
			cm_unenroll::OtpGrants::Clock::time_point grantExpiry{};
			const bool granted = EnrollOtpGrants().Redeem(serial, code, cm_unenroll::OtpGrants::Clock::now(), &grantExpiry);
			if (!granted && cm_unenroll::LooksLikeGrantToken(code)) {
				// Copilot review: a token from /otp/verify that has expired or was used: no code to check, so say that.
				logWrite(LogLevel::warn, 0, simple_format("[PreConfig] [%] refused: the Security Code check expired", serial), {});
				return refusedCode(cm_unenroll::kGrantExpired);
			}
			const auto gate = granted ? std::optional<cm_unenroll::OtpGate>(cm_unenroll::OtpGate::CodeMatches) : CheckDriveOtp(serial, dos_drive, code);
			if (!gate) {
				return refusedCode(cm_unenroll::kOtpUnreadable);
			}
			if (OtpGateRefuses(*gate)) {
				logWrite(LogLevel::warn, 0, simple_format("[PreConfig] [%] refused: %", serial,
						*gate == cm_unenroll::OtpGate::CodeMissing ? "no Security Code was given" : "the Security Code did not match"), {});
				return refusedCode(cm_unenroll::GateMessage(*gate));
			}

			json11::Json::object result;
			try {
				result = claim.usb->FusionPreConfig(central_mgmt, claim.operation.CancelFlag(), reenroll).object_items();
			} catch (const std::exception &e) {
				logWrite(LogLevel::error, 0, simple_format("[PreConfig] FusionPreConfig serial % failed", serial), e.what());
				result = cm_enroll::EnrollDriveResult::Failure("Unexpected error", mdd_version, dos_drive).ToJson();
			}
			// FD-8984 (Copilot review): stopped at an untrusted certificate before any attempt changed CM (EnrollDrive's otp_reusable):
			// the operator trusts it and enrolls again, so the Security Code check is given back for that retry, with its own expiry.
			if (const auto reusable = result.find("otp_reusable"); reusable != result.end()) {
				if (granted && reusable->second.bool_value())
					EnrollOtpGrants().Restore(serial, code, grantExpiry, cm_unenroll::OtpGrants::Clock::now());
				result.erase(reusable); // not for the UI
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

    res->write(json11::Json(response).dump(), header);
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
		/* While any of the drives is still being flashed, this answers from memory only. The full drive info looks up
		   every volume Windows has and reads the drive, and UpdateAvailUsbs does the same for every plugged drive;
		   with disks being written each took seconds, so the UI got an answer every 10 to 30 seconds and the progress
		   moved in jumps. A flash sets its drive's letter, status and version itself before it reports the result, so
		   a finished drive's row is already right. Once no flash is running, the poll that reports the last result
		   returns the full info and runs UpdateAvailUsbs, as before. */
		bool anyFlashRunning = false;
		for (const auto &serial : _selectedDrivesSerial) {
			const auto usb = _usbs_process.find(serial);
			if (usb != _usbs_process.end() && usb->second.IsFlashRunning()) {
				anyFlashRunning = true;
				break;
			}
		}
		for (const auto &serial : _selectedDrivesSerial) {
			if (_usbs_process.count(serial) <= 0)
				continue;
			auto &process = _usbs_process.at(serial);
			auto basicInfo = (anyFlashRunning ? process.GetUSBInfoWithoutDriveAccess() : process.GetUSBInfo()).object_items();
			basicInfo.insert({ "flashing", process.GetStatus() });
			auto status = process.GetStatus().object_items();
			logWrite(LogLevel::info, 0, "[GetFlashStatusAllUSB]: ", status["state"].string_value());
			if (status["state"].string_value() == "Flashed successfully" && !anyFlashRunning) {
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
        /* FD-8710 (Copilot review): an activation takes no drive claim. It reads settings.json, works for a while, then replaces
         * the whole file (UpdateDriveVersionIntoSettings), which would drop the central_mgmt an enrollment saved in between.
         * Answered per drive, as the License page reads every answer of this route. */
        const auto noEnrollment = LockOutEnrollment();
        if (!noEnrollment.owns_lock()) {
            for (const auto &serial : serials) {
                retVal.push_back(json11::Json::object{ { "serial", serial.string_value() }, { "status", "License failed to activate" }, { "failed_activate_detail_reason", kEnrollmentInProgress } });
            }
            res->write(StatusCode::client_error_conflict, json11::Json(retVal).dump(), JsonHeader());
            return false;
        }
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
		// FD-9057: the same read Check for Updates makes for itself.
		_enginesInfo = EngineManager::HeldEngineInfo(_engine_updater.GetLinuxEngineFolder(), _engine_updater.GetWindowsAvDatabaseFolder());
		// FD-8488.1: asked before the catalog is read. A download that succeeds puts its catalog in place before it says so,
		// so a "succeeded" read here is never paired with the file a failed download left. FD-8836.1: the outcome and the
		// source it asked from one read.
		const auto latestCatalogCheck = _engine_updater.LatestCatalogCheck();
		// FD-8488: one catalog, Linux and Windows engines alike, the one the update check downloads.
		const auto catalog = EngineManager::LoadCatalog(fs::path(_engine_updater.GetLinuxEngineFolder()) / "metadescriptor");
		auto temp = EngineManager::UIEngineInfoFormat(_enginesInfo, catalog,
			latestCatalogCheck.download == OnlineUpdater::CatalogDownload::Downloaded, latestCatalogCheck.source,
			OnlineUpdater::CatalogFailureName(latestCatalogCheck.failure)).array_items(); // FD-8984.1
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

cm_image::Eligibility FlashManager::EvaluateCmEligibility(cm_image::CmUpdateItem item)
{
	return EvaluateCmEligibility(ReadCmEnrollments(), item);
}

std::vector<cm_image::DriveEnrollment> FlashManager::ReadCmEnrollments()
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
		// The drive's metadata is copied by the claim, under _mUsbProcess: an enrollment's FollowDriveLetter and the USB refresh move
		// its letter under that lock, and the USBProcess is not read for it here.
		auto claim = ClaimDrive(serial, /*preempt=*/false, /*wantInfo=*/true);
		if (claim.status == DriveClaim::Status::Gone)
			continue; // unplugged since the list was taken

		cm_image::DriveEnrollment drive;
		try {
			json11::Json enrollment;
			json11::Json info;
			if (claim) {
				info = json11::Json(claim.info);
				enrollment = MDDrivePhysicalDisk::EnrollmentInfoAt(info["dos_drive"].string_value(), info["logical_drive"].string_value());
			} else {
				/* FD-8234.1 (review of FD-8234, #1): another CM operation holds this drive -- a report upload, a settings
				   sync. Reported as unreadable, it sent the check to the update server although the drive takes its
				   updates from CM. None of those operations changes central_mgmt's url, registration code or
				   update_from_cm, so the drive is read anyway: its letter is taken under _mUsbProcess, as ClaimDrive's
				   wantInfo does, and the file is then read without the USBProcess, which an eject may remove meanwhile. */
				{
					std::lock_guard<std::mutex> lock(_mUsbProcess);
					const auto it = _usbs_process.find(serial);
					if (it == _usbs_process.end())
						continue; // unplugged since the claim was refused
					info = it->second.GetUSBInfo();
				}
				enrollment = MDDrivePhysicalDisk::ReadEnrollmentInfo(info["dos_drive"].string_value());
			}
			drive.readable = enrollment.is_object();
			drive.url = enrollment["url"].string_value();
			drive.regCode = enrollment["registration_code"].string_value();
			drive.deploymentId = info["deployment_id"].string_value();
			if (const auto dosDrive = info["dos_drive"].string_value(); !dosDrive.empty()) {
				drive.certDir = Utils::DriveRelativePath(dosDrive, "certificates").string(); // FD-8984: what this drive's CM accepted
			}
			drive.driveUpdate = enrollment[cm_update_pref::kUpdateFromCm][cm_update_pref::kDriveUpdate].bool_value();
			drive.toolkitUpdate = enrollment[cm_update_pref::kUpdateFromCm][cm_update_pref::kToolkitUpdate].bool_value();
		} catch (const std::exception &ec) {
			logWrite(LogLevel::error, 0, simple_format("[CmImage] could not read enrollment of drive %", serial), ec.what());
			drive.readable = false;
		} catch (...) {
			logWrite(LogLevel::error, 0, simple_format("[CmImage] could not read enrollment of drive %", serial), {});
			drive.readable = false;
		}
		drives.push_back(std::move(drive)); // `claim` releases the drive at the end of this round
	}
	return drives;
}

cm_image::Eligibility FlashManager::EvaluateCmEligibility(const std::vector<cm_image::DriveEnrollment> &drives, cm_image::CmUpdateItem item)
{
	auto eligibility = cm_image::EvaluateEligibility(drives, item);
	// FD-8984: drives enrolled over http to a CM that turned on HTTPS accepted the certificate of its https origin (DriveCertUrl).
	if (const auto origin = cm_trust::ParseOrigin(cm_image::DriveCertUrl(eligibility.cmUrl))) {
		// FD-8984: copied now, so a long download keeps verifying when the drive's letter moves.
		eligibility.driveCertFile = cm_trust::SnapshotDriveCert(*origin, eligibility.certDir);
	}
	if (!eligibility.eligible && eligibility.reason != cm_image::Ineligible::NoEnrolledDrive) {
		logWrite(LogLevel::info, 0, simple_format("[%] % not updated from CM, reason %",
			item == cm_image::CmUpdateItem::Toolkit ? "CmToolkit" : "CmImage",
			item == cm_image::CmUpdateItem::Toolkit ? "Toolkit" : "image",
			static_cast<int>(eligibility.reason)), nullptr);
	}
	return eligibility;
}

json11::Json::object FlashManager::CheckImageManifest()
{
	const auto eligibility = EvaluateCmEligibility();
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
                        // FD-8086.2: the same words as the UI's new-image ribbon (Notification.tsx).
                        {"ribbon", simple_format("MetaDefender Drive % is available. Please go to Advanced Options > Updates to download and install it.", new_version)},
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
		// FD-8086.2 (Binh Tran's wording on FD-8086): what failed starts with "Cannot", then what to do.
		error = simple_format("Cannot download the MetaDefender Drive image: not enough disk space. Please free % GB and try again.", min_required_space);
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

	/* FD-8745: the flat 8 GB above is checked before the manifest is known, and it is just about what the package and
	   its extracted image take together (3.80 + 4.34 GB for 4.4.11) -- an engine update writing to the same disk, or a
	   larger image, was enough to make a verified download fail to extract. With the manifest adopted, the real need
	   is known: both at once, since the package is removed only after extraction, plus headroom. A package already
	   on disk is overwritten by the download, so its bytes count as free. The numbers are logged either way. */
	{
		const std::string run_manifest = Upgrade::GetRunManifestPath();
		const auto package_bytes = Upgrade::GetDrivePackageBytes(run_manifest);
		const auto unpacked_bytes = Upgrade::GetDriveImageUnpackedBytes(run_manifest);
		const auto free_bytes = Utils::GetFreeSpaceBytes(upgradeFolder);
		std::error_code size_ec;
		const uintmax_t existing = fs::exists(stored_path, size_ec) ? fs::file_size(stored_path, size_ec) : 0;
		const uint64_t reused = (size_ec || !package_bytes) ? 0 : std::min<uint64_t>(existing, *package_bytes);
		std::optional<uint64_t> needed;
		std::optional<uint64_t> usable;
		if (package_bytes && unpacked_bytes)
			needed = *package_bytes + *unpacked_bytes + kImageDiskHeadroom;
		if (free_bytes)
			usable = *free_bytes + reused;
		const bool enough = !needed || !usable || *usable >= *needed;

		json11::Json::object space;
		space["package_bytes"] = BytesJson(package_bytes);
		space["image_bytes"] = BytesJson(unpacked_bytes);
		space["headroom_bytes"] = BytesJson(kImageDiskHeadroom);
		space["needed_bytes"] = BytesJson(needed);
		space["free_bytes"] = BytesJson(free_bytes);
		space["package_already_on_disk_bytes"] = BytesJson(reused);
		space["usable_bytes"] = BytesJson(usable);
		space["folder"] = upgradeFolder;
		space["result"] = !needed ? "not checked: the manifest gives no sizes"
			: !usable ? "not checked: free space unknown"
			: enough ? "enough" : "not enough";
		logWrite(enough ? LogLevel::info : LogLevel::error, 0, "[DownloadDriveImagePackage] disk space for the package and its image", space);

		if (!enough) {
			UpgradeFallback("to update due to insufficient disk space.");
			error = simple_format("Cannot download the MetaDefender Drive image: not enough disk space. It needs % free"
				" on the Toolkit's drive and % is free. Please free up space and try again.",
				Utils::FormatBytes(*needed), Utils::FormatBytes(*usable));
			return false;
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
		bool cm_unanswered = false;
		int cm_curl = 0;
		std::string cm_failed_url;
		if (!cm_image::ResolvePackage(cm, files, cm_error, cm_image::kImagePlatformId, &cm_unanswered, &cm_curl, &cm_failed_url)) {
			logError("[DownloadDriveImagePackage] " + cm_error, 0);
			UpgradeFallback("to download image from Central Management.", stored_path);
			// FD-8086.2: CM not reached and CM giving no links are two causes, each with the image check's message.
			// FD-8984: a certificate that is not trusted is a third.
			error = cm_image::DescribeCmCheckFailure(cm_image::IsCmCertificateRefusal(cm_curl, cm_failed_url, cm.cmUrl) ? cm_image::CmCheckFailure::CertificateNotTrusted
			                                         : cm_unanswered ? cm_image::CmCheckFailure::CheckUnanswered
			                                                         : cm_image::CmCheckFailure::LinksUnavailable);
			return false;
		}
		url = files.tgzUrl;
	}

	auto json_upgrade_data = _upgrade.DownloadFileWithProgress(url, stored_path, from_cm ? &cm : nullptr);
	logWrite(LogLevel::info, 0, "[DownloadDriveImagePackage] usb download status", json_upgrade_data);
	if (!json_upgrade_data["success"].bool_value()) {
		logError("Failed to download image", 0);
		UpgradeFallback("to download image. Please double check your internet.", stored_path);
		// FD-8086.1: an image CM offers is fetched from CM's links, never from the update server.
		// FD-8086.2 (Binh Tran's wording on FD-8086): "Cannot ...", the product named in full, then what to do.
		error = from_cm && json_upgrade_data["cm_certificate"].bool_value()
			? cm_image::kCmCertificateNotTrusted // FD-8984
			: from_cm
			? "Cannot download the MetaDefender Drive image from My OPSWAT Central Management. Please check the connection and try again."
			: "Cannot download the MetaDefender Drive image. Please check the internet connection and try again.";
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
		/* FD-8745: room for the whole image, asked before anything is written. The package verified a moment ago and
		   stays on disk, so the extracted image needs its own space beside it. A disk that is too full keeps the
		   package: once space is freed, the next attempt extracts it without downloading 4 GB again (the unified flow
		   tries a surviving package first, and downloads only if that fails). The numbers are logged either way. */
		const auto unpacked_bytes = Upgrade::GetDriveImageUnpackedBytes(yamlPath);
		const auto free_bytes = Utils::GetFreeSpaceBytes(upgradeFolder);
		std::error_code package_ec;
		const auto package_size = fs::file_size(stored_path, package_ec);
		const std::optional<uint64_t> needed = unpacked_bytes
			? std::optional<uint64_t>(*unpacked_bytes + kImageDiskHeadroom) : std::nullopt;
		const bool enough = !needed || !free_bytes || *free_bytes >= *needed;
		{
			json11::Json::object space;
			space["package_bytes"] = BytesJson(package_ec ? std::nullopt : std::optional<uint64_t>(package_size));
			space["image_bytes"] = BytesJson(unpacked_bytes);
			space["headroom_bytes"] = BytesJson(kImageDiskHeadroom);
			space["needed_bytes"] = BytesJson(needed);
			space["free_bytes"] = BytesJson(free_bytes);
			space["folder"] = upgradeFolder;
			space["result"] = !needed ? "not checked: the manifest gives no sizes"
				: !free_bytes ? "not checked: free space unknown"
				: enough ? "enough" : "not enough";
			logWrite(enough ? LogLevel::info : LogLevel::error, 0, "[InstallDownloadedPackage] disk space for extracting the image", space);
		}
		if (!enough) {
			UpgradeFallback("to extract image due to insufficient disk space.", _upgrade.GetUpgradeImg());
			failed_stage = "image_extract";
			error = simple_format("Cannot extract the MetaDefender Drive image: not enough disk space. It needs % free"
				" on the Toolkit's drive and % is free. Please free up space and try again.",
				Utils::FormatBytes(*needed), Utils::FormatBytes(*free_bytes));
			return false;
		}

		/* FD-8745: extracted here, with zlib, and no longer by Windows' tar.exe: tar.exe is missing before Windows 10
		   1803 and on Server 2016, and it told the log nothing but its exit code. Every failure now names its cause,
		   the entry it hit, and whether the disk was full; a file that would leave less than the headroom is not
		   started, and Cancel is honoured between two chunks. One log line carries the result, the error and the
		   free space after it, whatever the outcome. */
		TgzExtract::Options options;
		options.shouldStop = [this]() { return _upgrade.IsStopped(); };
		options.freeSpace = [](const fs::path &folder) { return Utils::GetFreeSpaceBytes(folder); };
		options.reserveBytes = kImageDiskHeadroom / 2;
		const auto started = std::chrono::steady_clock::now();
		const auto extracted = TgzExtract::Extract(fs::u8path(stored_path), fs::u8path(upgradeFolder), options);
		const auto free_after = Utils::GetFreeSpaceBytes(upgradeFolder);
		{
			json11::Json::object outcome;
			outcome["result"] = TgzExtract::FailureName(extracted.failure);
			outcome["files"] = static_cast<double>(extracted.filesWritten);
			outcome["bytes_written"] = static_cast<double>(extracted.bytesWritten);
			outcome["image_bytes"] = BytesJson(unpacked_bytes);
			outcome["seconds"] = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
			outcome["entry"] = extracted.entry;
			outcome["error"] = extracted.detail;
			outcome["free_bytes_before"] = BytesJson(free_bytes);
			outcome["free_bytes_after"] = BytesJson(free_after);
			logWrite(extracted ? LogLevel::info : LogLevel::error, 0, "[InstallDownloadedPackage] extraction with zlib", outcome);
		}

		if (extracted.failure == TgzExtract::Failure::NotEnoughSpace) {
			UpgradeFallback("to extract image due to insufficient disk space.", _upgrade.GetUpgradeImg());
			failed_stage = "image_extract";
			const auto free_now = Utils::GetFreeSpaceBytes(upgradeFolder);
			error = unpacked_bytes
				? simple_format("Cannot extract the MetaDefender Drive image: the disk ran out of space. It needs % free"
					" on the Toolkit's drive and % is free. Please free up space and try again.",
					Utils::FormatBytes(*unpacked_bytes + kImageDiskHeadroom), Utils::FormatBytes(free_now.value_or(0)))
				: std::string("Cannot extract the MetaDefender Drive image: the disk ran out of space. Please free up"
					" space and try again.");
			return false; // the package is kept, as above
		}

		// Clean the downloaded package
		std::error_code ec;
		std::filesystem::remove(stored_path, ec);
		if (ec) {
			logError(simple_format("[InstallDownloadedPackage] Failed to remove package file after extracting, message %", ec.message()), 0);
		}

		if (extracted.failure == TgzExtract::Failure::Cancelled) {
			UpgradeFallback("to extract image.", _upgrade.GetUpgradeImg());
			failed_stage = "image_extract";
			error = "The MetaDefender Drive image update was cancelled.";
			return false;
		}
		if (!extracted) {
			UpgradeFallback("to extract image.", _upgrade.GetUpgradeImg());
			// The package verified a moment ago, so this is the extraction itself -- a locked folder, a file security
			// software refused -- and not a bad download. The log above has Windows' reason.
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

// The all-in-one path, unchanged in behaviour: /download/update still expects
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
		// FD-8710 (Copilot review, round 5): the drives' metadata copied under _mUsbProcess; their reports read without it.
		const auto plugged = PluggedUsbInfo();
		for (const auto &usb_info : plugged) {
			boost::asio::post(worker, [&]() {
				auto usb_obj = usb_info;
				std::string dos_drive = usb_obj["dos_drive"].string_value();
				std::string status = usb_obj["status"].string_value();
				if (status == StatusNotInstalled) {
					return;
				}

				json11::Json::object report{};
				std::error_code ec;
				static const json11::Json::object dummy_report{ { "infected", 0 },
					{ "vulnerable", 0 },
					{ "dlp", 0 },
					{ "coo", 0 },
					{ "total_files", 0 },
					{ "last_scan", "Never" } };
				if (!fs::exists(fs::path(dos_drive + "\\") / "reports", ec)) {
					report = dummy_report;
				} else {
					// FD-8633: this runs on the pool's thread, outside this handler's try: an exception that left it stopped
					// the whole Toolkit (QA: the drive went away while its reports were read). A drive whose reports cannot
					// be read is listed with an error instead, which the Inventory page shows as a warning.
					try {
						ScanReport scan_report(dos_drive, usb_obj["serial"].string_value());
						report = scan_report.GetInfo().object_items();
					} catch (const std::exception &e) {
						logError(simple_format("[FlashManager::ReportSummary] cannot read the reports of %: %", dos_drive, e.what()), 0);
						report = dummy_report;
						report["error"] = "The reports on this drive could not be read.";
					} catch (...) {
						logError(simple_format("[FlashManager::ReportSummary] cannot read the reports of %", dos_drive), 0);
						report = dummy_report;
						report["error"] = "The reports on this drive could not be read.";
					}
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
        // FD-8710 (Copilot review, round 5): the drive's metadata copied under _mUsbProcess; its report read without it.
        auto usb_info = UsbInfoOf(selected_drive);
        if (usb_info) {
            auto &usb_obj = *usb_info;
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
		// FD-8710 (Copilot review, round 5): the drive's metadata copied under _mUsbProcess; its reports read without it.
		auto usb_info = UsbInfoOf(selected_drive);
		if (usb_info) {
			auto &usb_obj = *usb_info;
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

} // namespace

bool FlashManager::GenerateSupportPackage(std::shared_ptr<Response> res, std::shared_ptr<Request> req) {
	try {
		gsp_data.clear();
		json11::Json::array selected_drives = Utils::ParseJson(req->content.string()).value()["data"].array_items();

		// The ext4 partition's rw/ is collected whole (FD-8769: copied off the raw disk), but for these folders.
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
		};

		// Copy files in NTFS partition.
		// FD-7976: nothing else under /tools is collected -- /tools/state/logs reaches the SPP
		// as In-Session-Scan/logs (FD-8863.1: AddPackageFiles reads it where it is).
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
			// SMC, or an older SMC firmware) is a normal case.
			// FD-8938: not given to 7-Zip any more. It skipped the file with only a warning
			// when it could not read it (exit code 1, also what every run gives), and the file
			// was removed from the drive anyway. AddPackageFiles takes it instead
			// (support_package::ListPackageFiles, at the zip's root as smc_diagnostics.tar.gz,
			// the name 7-Zip gave it) and knows whether it went in whole.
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
			// FD-8710 (Copilot review, round 5): the drive's metadata copied under _mUsbProcess; its logs collected without it.
			auto usb_info = UsbInfoOf(usb_serial_number);
			if (usb_info) {
				std::vector<std::string> to_copy;
				std::vector<std::string> to_exclude;

				json11::Json::object usb_obj = *usb_info;
				if (auto refused = RefusalIfNoDriveLetter(usb_obj)) {
					gsp_data[usb_serial_number] = refused;
					continue;
				}
				std::string destination_folder = usb_obj["dos_drive"].string_value() + "\\SupportPackage.zip";
				std::vector<std::pair<std::string, std::string>> files_to_copy;

				/* FD-8769: the ext4 rw tree is read off the raw disk on the worker; nothing is staged on the drive: its links
				   would send an elevated write anywhere. FD-8863: deflated straight into the archive (AddExt4). */
				std::vector<std::string> ext4_excluded_dirs = support_package::Ext4ExcludedDirs(ext4_exclude_logs);

				{
					std::string ntfs_drive_letter = usb_obj["dos_drive"].string_value();
					std::vector<std::string> includes = append_drive_letter(ntfs_drive_letter, ntfs_logs);
					to_copy.insert(to_copy.end(), includes.begin(), includes.end());
					std::vector<std::string> excludes = append_drive_letter(ntfs_drive_letter, ntfs_exclude_logs);
					to_exclude.insert(to_exclude.end(), excludes.begin(), excludes.end());
				}

				/* The host-side Toolkit logs of every session (FD-7976: each session writes its own
				   MetaDefenderDriveToolkit_<time>.log), Windows' crash dumps (%LOCALAPPDATA%\CrashDumps) and In-Session Scan's
				   files on the drive (tools\state). FD-8863.1: read where they are and deflated into the zip on this PC after the
				   ext4 files (AddPackageFiles), as MetaDefenderDriveToolkit/Log/... and In-Session-Scan/...; they were copied onto
				   the drive for 7z first, and on a nearly full drive those copies failed unnoticed (7 of 10 crash dumps missing
				   from a package that said Completed). */
				const std::string dos_drive = usb_obj["dos_drive"].string_value(); // e.g. "D:"
				support_package::PackageFileSources package_files{ Utils::GetToolkitLogFilePath().parent_path(),
					dos_drive.empty() ? fs::path() : fs::path(dos_drive + "\\"), GetLocalCrashDumpsPath() };

				// FD-6787.1: once smc_diagnostics.tar.gz has actually been zipped into the SPP,
				// delete it from the drive so a stale copy doesn't keep getting re-collected on
				// every subsequent support-package generation -- SMC refreshes it on its own the
				// next time it runs (see the FD-6787 comment on ntfs_logs above). Only takes
				// effect once the archive completes (see cleanup_paths_on_success in
				// GenerateSupportPackageProcess) so a failed/cancelled run leaves it in place.
				// FD-8938: the path AddPackageFiles takes it from, and removed only when it went in whole.
				std::vector<std::string> success_only_cleanup;
				if (!package_files.driveRoot.empty())
					success_only_cleanup.push_back(support_package::SmcDiagnosticsPath(package_files.driveRoot).u8string());
				// The staging folders an earlier Toolkit left on the drive (it removed them at the start of every run) would
				// otherwise hold their space on a nearly full drive for good. Ours alone: not F:\MetaDefender\..., FD-8592's.
				for (const char *old_staging : { "MetaDefenderDriveToolkit", "In-Session-Scan" }) {
					std::error_code rm_ec;
					const fs::path leftover = fs::path(dos_drive + "\\") / old_staging;
					if (dos_drive.empty() || !fs::exists(leftover, rm_ec))
						continue;
					fs::remove_all(leftover, rm_ec);
					if (rm_ec)
						logWrite(LogLevel::warn, 0, simple_format("[GenerateSupportPackage] could not remove %: %", leftover.string(), rm_ec.message()), {});
					else
						logMessage(simple_format("[GenerateSupportPackage] removed % left by an earlier Toolkit", leftover.string()));
				}

				std::shared_ptr<GenerateSupportPackageProcess> gspp = std::make_shared<GenerateSupportPackageProcess>(usb_obj, destination_folder, to_copy, to_exclude,
					/*cleanup_paths_after=*/std::vector<std::string>{}, success_only_cleanup,
					/*collect_ext4=*/true, std::move(ext4_excluded_dirs), std::move(package_files));
				gspp->Trigger();
				gsp_data[usb_serial_number] = gspp;
			}
		}

		// FD-8237: watch and remove only this run's processes. Clearing the whole map wiped a run started
		// within these 2 s, so its progress came back empty while 7z was still running.
		std::map<std::string, std::weak_ptr<GenerateSupportPackageProcess>> run_processes(gsp_data.begin(), gsp_data.end());
		std::thread([this, run_processes]() {
			const auto all_done = [&run_processes]() {
				return std::all_of(run_processes.begin(), run_processes.end(), [](const auto &pair) {
					const auto process = pair.second.lock();
					return !process || process->IsDone();
				});
			};
			while (!all_done()) {
				std::this_thread::sleep_for(std::chrono::milliseconds(100));
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(2000));
			for (const auto &pair : run_processes) {
				const auto entry = gsp_data.find(pair.first);
				if (entry != gsp_data.end() && entry->second == pair.second.lock()) {
					gsp_data.erase(entry);
				}
			}
		}).detach();

		json11::Json::object retVal{ {"message", "Generating support package in the background"} };
		res->write(StatusCode::success_ok, json11::Json(retVal).dump(), JsonHeader());
		return true;
	}
	catch (const std::exception& ec) {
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
        // FD-8710 (Copilot review, round 5): the drive's metadata copied under _mUsbProcess; its reports read without it.
        auto usb_info = UsbInfoOf(selected_drive);
        if (usb_info) {
            auto &usb_obj = *usb_info;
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
	std::string cmCertDir;      // FD-8984: the first enrolled drive's certificates folder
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
			if (cmRootUrl.empty()) {
				cmRootUrl = url;
				if (const auto dosDrive = usbProcess.GetUSBInfo()["dos_drive"].string_value(); !dosDrive.empty())
					cmCertDir = Utils::DriveRelativePath(dosDrive, "certificates").string(); // FD-8984: the first enrolled drive's
			} else if (cmRootUrl != url)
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
		/* FD-8984: drives enrolled over http to a CM that turned on HTTPS (FD-8833): the engine requests go to its https address.
		 * curl following the redirect itself would verify that server against Windows alone, never the certificate trusted for it. */
		if (const std::string secure = ProcessReport::HttpsAddressFor(cmRootUrl, cm_unenroll::kReachTimeoutSec); !secure.empty()) {
			logWrite(LogLevel::info, 0, simple_format("[UpdateEngines] Central Management % redirects to HTTPS; using %", cmRootUrl, secure), nullptr);
			cmRootUrl = secure + "/";
		}
		// FD-8984: the engine requests verify; the first enrolled drive's accepted certificate counts for this CM, as a snapshot.
		// Root and certificate are set together, so a run never reads one update's root with another's certificate.
		CentralManagementUpdate::Source cmSource{ cmRootUrl, {}, {} };
		if (const auto cmOrigin = cm_trust::ParseOrigin(cmRootUrl)) {
			cmSource.driveCertFile = cm_trust::SnapshotDriveCert(*cmOrigin, cmCertDir);
			cmSource.driveCertOrigin = cmOrigin->Str();
		}
		CentralManagementUpdate::SetSource(cmSource);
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
				// FD-9083: CM refused the drives' registration code (401/403): say so and where to go, as the ribbon does.
				std::string reason = cm_image::ClassifyReject(checkRes.httpCode) == cm_image::RejectKind::Auth
						? std::string(cm_image::kRegistrationRefused)
						: HCurl::httpErrorMessage(checkRes.httpCode);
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
		// FD-8956: also the engines kept on this PC that no pattern above names: the Engines page judges every kept engine.
		try {
			const auto folder = std::filesystem::path(_engine_updater.GetLinuxEngineFolder());
			std::set<std::string> offered;
			for (const auto &entry : EngineManager::LoadCatalog(folder / "metadescriptor"))
				offered.insert(entry.first);
			json11::Json::array keptAdded;
			std::set<std::string> unusable;
			for (const auto &[id, pattern] : EngineManager::KeptPatternsToAdd(linuxEngineRegexes, EngineManager::KeptEngineIds(folder), offered, &unusable)) {
				linuxEngineRegexes.insert(pattern);
				keptAdded.push_back(id);
			}
			if (!unusable.empty())
				logWrite(LogLevel::warn, 0, "[UpdateEngines] engine patterns that cannot be used, so they name no kept engine",
					json11::Json::array(unusable.begin(), unusable.end()));
			if (!keptAdded.empty())
				logWrite(LogLevel::info, 0, "[UpdateEngines] also updating the engines kept on this PC that no connected drive licenses", keptAdded);
		} catch (const std::exception &e) {
			logWrite(LogLevel::warn, 0, simple_format("[UpdateEngines] cannot add the engines kept on this PC: %", e.what()), nullptr);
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
 *   file could not be written; 409 { error } while an enrollment runs (FD-8710). */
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

        // FD-8710: like the OTP routes, it passes its "not managed" check below while an enrollment has not yet saved its
        // credentials, and takes no drive claim. Taken before _mUsbProcess.
        const auto noEnrollment = LockOutEnrollment();
        if (!noEnrollment.owns_lock()) {
            res->write(StatusCode::client_error_conflict, JSError(kEnrollmentInProgress), JsonHeader());
            return false;
        }
        std::lock_guard<std::mutex> lock(_mUsbProcess);
        auto usb_iter = _usbs_process.find(serial);
        if (usb_iter == _usbs_process.end()) {
            res->write(StatusCode::client_error_not_found, JSError("drive not found"), JsonHeader());
            return false;
        }
        // FD-8596: Central Management owns the Skip by Hash list of a drive it manages.
        if (IsCmManagedProcess(usb_iter->second, usb_iter->second.GetUSBInfo()["dos_drive"].string_value())) {
            res->write(StatusCode::client_error_conflict, JSError(cm_unenroll::kSkipByHashLockedByCm), JsonHeader());
            return false;
        }
        // FD-8596: a drive with an OTP lock takes a new list only with its approver's Security Code (never logged).
        const auto gate = CheckDriveOtp(serial, usb_iter->second.GetUSBInfo()["dos_drive"].string_value(), jsonBody["security_code"].string_value());
        if (!gate) {
            res->write(StatusCode::server_error_internal_server_error, JSError(cm_unenroll::kOtpUnreadable), JsonHeader());
            return false;
        }
        if (OtpGateRefuses(*gate)) {
            logWrite(LogLevel::warn, 0, simple_format("[UploadWhitelist] [%] refused: %", serial,
                    *gate == cm_unenroll::OtpGate::CodeMissing ? "no Security Code was given" : "the Security Code did not match"), {});
            json11::Json::object payload{ { "error", cm_unenroll::GateMessage(*gate) }, { "otp_required", true } };
            res->write(StatusCode::client_error_forbidden, json11::Json(payload).dump(), JsonHeader());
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
    /* FD-8710 (Copilot review, round 6): the drive's letter copied under _mUsbProcess, which an enrollment's FollowDriveLetter moves
     * it under; PowerShell runs and the key is moved to that letter without the lock. */
    auto usb_info = UsbInfoOf(serial);
    auto process_iter = _usbs_process.find(serial);
    if (!usb_info || process_iter == _usbs_process.end()) {
        res->write(StatusCode::client_error_bad_request, JSERR("Cannot find serial"), JsonHeader());
        return false;
    }
    auto [success, output] = process_iter->second.GetBitlockerRocoverKey((*usb_info)["dos_drive"].string_value());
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
        // FD-8234.2: from the update server, not Central Management -- FD-8234 is on hold for design and decisions.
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
    // FD-8710 (Copilot review, round 4): Start-Process succeeds once PowerShell has started, whether or not the script it is given
    // exists. With no update extracted nothing would stop this process, yet the launch would count as started and no enrollment
    // would be taken until the Toolkit restarts. Checked here, as ToolkitUpgrade::ApplyUpdate does, on the path that is launched.
    std::error_code scriptError;
    if (!std::filesystem::is_regular_file(scriptPath, scriptError)) {
        logWrite(LogLevel::error, 0, simple_format("[ApplyToolkitUpdate] no update script at %, not launched", scriptPath.string()), {});
        return false;
    }
    logWrite(LogLevel::info, 0, simple_format("[ApplyToolkitUpdate] start run ps1 script, from version: %", ToolkitUpgrade::ToolkitFileVersion()), {});
    // FD-8540: a QA build started with --no-launch-ui / --api-port has the script relaunch it with the same arguments.
    // Nothing is added for a normal start, so a script that predates -ToolkitArguments still gets the two it knows.
    const std::string relaunchArgs = launch_mode::ScriptArgumentListTail(m_relaunchArguments);
    if (!relaunchArgs.empty())
        logWrite(LogLevel::info, 0, simple_format("[ApplyToolkitUpdate] relaunch arguments: %", relaunchArgs), {});
    auto cmd = simple_format(
        "Start-Process -FilePath '%' -WorkingDirectory '%' -WindowStyle Hidden "
        "-ArgumentList '-NoProfile','-ExecutionPolicy','Bypass','-File','\"%\"','\"%\"','\"%\"'%",
        Utils::SystemProgram(L"powershell.exe").string(), currentToolkitPath.string(), scriptPath.string(), currentToolkitPath.string(), updatePath.string(), relaunchArgs);
    if (_startApplyScript(cmd)) {
        logWrite(LogLevel::info, 0, "[ApplyToolkitUpdate]", "ps1 launched");
        return true;
    }
    logWrite(LogLevel::error, 0, "[ApplyToolkitUpdate]", "failed to launch ps1");
    return false;
}

bool FlashManager::ApplyToolkitUpdate(std::shared_ptr<Response> res, std::shared_ptr<Request> req)
{
    // FD-8710: the script stops this process; see kEnrollmentInProgress. Held until it has started.
    const auto noEnrollment = LockOutEnrollment();
    if (!noEnrollment.owns_lock()) {
        res->write(StatusCode::client_error_conflict, JSError(kEnrollmentInProgress), JsonHeader());
        return false;
    }
    res->write(JSSUCESSFULL("Trigger update successfully"), JsonHeader());
    if (ApplyToolkitUpdateInternal()) {
        _preConfigStopped = true; // under noEnrollment
    }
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
	// FD-8234.1 (review of FD-8234, #3): one read of the drives per refresh. FD-8234.2: only the image uses it now.
	std::vector<cm_image::DriveEnrollment> drives;
	cm_image::Eligibility imageCm;
	bool image_checked = false; // FD-8984: the latest image check answered
	json11::Json::object image_check; // FD-8984: its source, failure and failure_kind
	if (refresh) {
		drives = ReadCmEnrollments();
		imageCm = EvaluateCmEligibility(drives, cm_image::CmUpdateItem::DriveImage);
		auto manifest = _upgrade.GetManifestFile(&imageCm);
		Upgrade::LogIfManifestStale(manifest, "UnifiedUpdate");
		connected = manifest["http_code"].int_value() == 200;
		if (!connected) {
			// Only this kind of failure is worth asking again about: a 404, a 500 or a missing server
			// address answers the same way next time, and stays on screen as it is.
			// FD-8086.1: a CM that was never reached is asked again too.
			unreachable = update_check::IsUnreachable(manifest["curl_code"].int_value())
				|| manifest["cm_unreachable"].bool_value();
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
		// FD-8984: a refresh answers from its own check and leaves it for the plain reads; the source is what it asked.
		image_checked = connected;
		image_check = {
			{ "source", json11::Json::object{
				{ "kind", imageCm.eligible ? "central_management" : "opswat_update_server" },
				{ "host", imageCm.eligible ? EngineManager::CatalogSourceHost(imageCm.cmUrl) : std::string() } } },
			{ "failure", failure },
			{ "failure_kind", connected ? ""
					: manifest["cm_certificate_not_trusted"].bool_value() ? "certificate"
					: manifest["cm_registration_refused"].bool_value() ? "registration" // FD-9083
					: "other" } };
		std::lock_guard<std::mutex> lg(_image_check_mutex);
		_image_check_ok = image_checked;
		_image_check = image_check;
	} else {
		std::lock_guard<std::mutex> lg(_image_check_mutex);
		image_checked = _image_check_ok;
		image_check = _image_check;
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
		if (refresh) {
			// FD-8234.2: the Toolkit's own update comes from the update server again, not Central Management -- FD-8234 is
			// on hold for design and decisions. ToolkitUpgrade keeps its CM code, unused, for when it comes back.
			toolkit_info = ToolkitUpgrade::CheckToolkitUpdate().object_items();
		} else {
			toolkit_info = ToolkitUpgrade::CachedToolkitUpdate().object_items();
		}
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

	/* FD-8288: a refresh that succeeds used to write nothing, so a log could not say whether a
	   check had run at all -- the drives decide where it goes (EvaluateCmEligibility), and the only
	   way to tell CM from the update server was to spot the [CmImage] requests. One line per
	   refresh, with the source and what came back, so a drive plugged in can be seen to re-check.
	   Not for the cached read (refresh == false): that asks nobody and would just repeat itself. */
	if (refresh) {
		logWrite(LogLevel::info, 0, "[UnifiedUpdate] check finished", json11::Json::object({
			{"drives", static_cast<int>(drives.size())},
			{"image_source", _upgrade.ImageSource() == cm_image::Source::Cm ? "central_management" : "opswat_update_server"},
			{"image_eligible_for_cm", imageCm.eligible},
			{"image_cm_ineligible_reason", static_cast<int>(imageCm.reason)},
			{"image_current", image_current},
			{"image_latest", image_latest},
			{"toolkit_current", toolkit_current},
			{"toolkit_latest", toolkit_latest},
			{"image_check", image_check}, // FD-8984: where it asked (imageCm.eligible) and why it failed
			{"connected", connected}}));
	}

	json11::Json::object image_block{
		{ "current_version", image_current },
		{ "latest_version", image_latest },
		{ "download", image_download },
		{ "extract", image_extract },
		{ "install", image_install },
		{ "contentHTML", image_notes } };
	image_block.insert(image_check.begin(), image_check.end()); // FD-8984: source, failure, failure_kind

	return json11::Json::object{
		{ "image", image_block },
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
		{ "image_checked", image_checked }, // FD-8984: the image line must not borrow an earlier success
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
	{
		// FD-8596: only for this run. A cancel that came before the worker started has moved the generation on and
		// set the halves to idle; "checking" written over that read "running" with nothing running.
		std::lock_guard<std::mutex> lock(_unified_mtx);
		if (_unified_generation.load() == generation) {
			SetHalfStageLocked(_unified_toolkit, "checking", 0, "");
		}
	}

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
		// Neither half has anything to do, so both report it -- together (FD-8596), so no status reads one without the other.
		std::lock_guard<std::mutex> lock(_unified_mtx);
		SetHalfStageLocked(_unified_toolkit, "completed", 100, "");
		if (_unified_generation.load() == generation) {
			SetHalfStageLocked(_unified_image, "completed", 100, "");
		}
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
		const bool image_download = image.at("download").bool_value();
		const bool image_extract = image.at("extract").bool_value();
		const bool image_install = image.at("install").bool_value();
		{
			/* FD-8596: the image half takes its first step before the toolkit half settles, under the same lock. In
			 * between, both halves were settled, so a status read said "completed" with the image not yet started,
			 * and released _unified_running. RunUnifiedImageStage sets the same stage again. */
			std::lock_guard<std::mutex> lock(_unified_mtx);
			if (_unified_generation.load() == generation) {
				if (image_install) {
					SetHalfStageLocked(_unified_image, "image_install", 100, "");
				} else if (image_download || image_extract) {
					SetHalfStageLocked(_unified_image, "image_verify_package", 0, "");
				}
			}
			SetHalfStageLocked(_unified_toolkit, "completed", 100, "");
		}
		// Nothing to restart for, so the image half runs to completion right here.
		RunUnifiedImageStage(image_download, image_extract, image_install, generation);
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
				/* FD-8596: busy before this answers, not only once the worker runs. Until then both halves were
				 * settled, so a status read in between said "idle" and released _unified_running: the screen
				 * showed nothing in flight right after Start, and a second start was let through while the first
				 * was still starting (seen as a flaky FlashManagerRest test on a loaded agent). The worker sets
				 * "checking" again on its way in; the previous run's steps go now too. */
				SetHalfStageLocked(_unified_toolkit, "checking", 0, "");
				_unified_do_toolkit_download = _unified_do_toolkit_apply = false;
				_unified_do_image_download = _unified_do_image_install = false;
			}
		}
		if (already_running) {
			res->write(StatusCode::success_ok, UnifiedStatusJson().dump(), JsonHeader());
			return true;
		}
		try {
			ScheduleTask([this, generation]() {
				// The image half detaches its own worker, so RunUnifiedUpdate returning does not mean
				// the run is over -- whichever part finishes last ends it.
				RunUnifiedUpdate(generation);
				FinishUnifiedRun(generation);
			});
		} catch (...) {
			// FD-8596: no worker will settle the "checking" set above, so the run is let go here.
			std::lock_guard<std::mutex> lock(_unified_mtx);
			if (_unified_generation.load() == generation) {
				_unified_running = false;
				SetHalfStageLocked(_unified_toolkit, "idle", 0, "");
			}
			throw;
		}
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
	// FD-8710: the script stops this process; see kEnrollmentInProgress. Refused before the hand-off below is written, and
	// held until the script has started.
	const auto noEnrollment = LockOutEnrollment();
	if (!noEnrollment.owns_lock()) {
		res->write(StatusCode::client_error_conflict, JSError(kEnrollmentInProgress), JsonHeader());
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
		_preConfigStopped = true; // under noEnrollment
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
	// download half-open.
	_upgrade.Stop();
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
	// FD-8710 (Copilot review, round 5): copied under _mUsbProcess.
	for (auto &usb_info : PluggedUsbInfo()) {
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

StatusCode OtpWriteStatus(otp_write::Cause cause) {
	switch (cause) {
	case otp_write::Cause::Unplugged:
		return StatusCode::client_error_not_found;
	case otp_write::Cause::InUse:
		return StatusCode::client_error_conflict;
	case otp_write::Cause::AccessDenied:
		return StatusCode::client_error_forbidden;
	default:
		return StatusCode::server_error_internal_server_error;
	}
}

class OtpLockWrite {
public:
	explicit OtpLockWrite(std::atomic<int> &writes) : _writes(writes) { ++_writes; }
	~OtpLockWrite() { --_writes; }
	OtpLockWrite(const OtpLockWrite &) = delete;
	OtpLockWrite &operator=(const OtpLockWrite &) = delete;

private:
	std::atomic<int> &_writes;
};

bool RestoreOtpDatabase(otp_write::DatabaseBackup &backup, const std::string &serial) {
	std::error_code error;
	if (!backup.Restore(error)) {
		logError(simple_format("[OTP] The OTP database of % was not put back (Windows error %); its copy stays at %", serial,
				error.value(), backup.Path().string()), 0);
		return false;
	}
	logWrite(LogLevel::info, 0, simple_format("[OTP] The OTP database of % is back as it was", serial), {});
	return true;
}

bool MirrorOtpDatabase(bool driveHasDatabase, const std::filesystem::path &database_path, const std::filesystem::path &temp_path) {
	if (driveHasDatabase && Utils::CopyOTPDatabase(database_path, temp_path, otp_write::kCopyAttempts))
		return true;
	std::error_code ec;
	std::filesystem::remove(temp_path, ec);
	return !driveHasDatabase;
}

void DropOtpDatabaseBackup(otp_write::DatabaseBackup &backup) {
	std::error_code error;
	if (!backup.Drop(error))
		logError(simple_format("[OTP] % was not removed (Windows error %)", backup.Path().string(), error.value()), 0);
}
} // namespace

bool FlashManager::NewEnrollment(std::shared_ptr<Response> res, std::shared_ptr<Request> req) {
	try {
        logMessage("[OTP] Start New Enrollment");
		/* FD-8710 (Copilot review): while an enrollment runs, its credentials are not saved yet, so the "managed" check below
		 * passes. The OTP lock would then change after the enrollment checked it, and the settings writes would overlap its
		 * own. Held to the end. Not a drive claim: UpdateAvailUsbs below takes _mUsbProcess, and a removal holds that lock
		 * while it waits for the drive's claim to end. */
		const auto noEnrollment = LockOutEnrollment();
		if (!noEnrollment.owns_lock()) {
			res->write(StatusCode::client_error_conflict, JSError(kEnrollmentInProgress), JsonHeader());
			return false;
		}
		const OtpLockWrite writing(_otpLockWrites);
		auto request = Utils::ParseJson(req->content.string()).value().object_items();
		auto secretKey = request["secretKey"].string_value();
		auto approver = request["approver"].string_value();
		std::string serial_number = request["serial"].string_value();
		auto iter = std::find_if(_usbs_process.cbegin(), _usbs_process.cend(), [serial_number](const auto &ele) -> bool {
			return (ele.first == serial_number);
		});
		if (iter == _usbs_process.cend()) {
			res->write(StatusCode::client_error_not_found, JSError(otp_write::Message(otp_write::Operation::Enroll, otp_write::Cause::Unplugged)), JsonHeader());
			return false;
		}
		json11::Json::object usb_obj = iter->second.GetUSBInfo().object_items();
		std::string dos_drive = usb_obj["dos_drive"].string_value();
		// FD-8596: Central Management owns the OTP lock of a drive it manages (and a write here reached CM as a PUT of
		// slot 1, which resets the device's name and group there: FD-8599).
		if (IsCmManagedProcess(iter->second, dos_drive)) {
			logWrite(LogLevel::warn, 0, simple_format("[OTP] New Enrollment refused: % is managed by Central Management", serial_number), {});
			res->write(StatusCode::client_error_conflict, JSError(cm_unenroll::kOtpLockedByCm), JsonHeader());
			return false;
		}
		if (dos_drive.empty()) {
			res->write(StatusCode::client_error_not_found, JSError(otp_write::Message(otp_write::Operation::Enroll, otp_write::Cause::Unplugged)), JsonHeader());
			return false;
		}

		OTPDatabase &dtk_otp_database = DriveUtils::GetDTKOTPDatabase();
		bool enroll_sucessful = true;
		std::optional<otp_write::Cause> failure;
		std::filesystem::path database_path = Utils::DriveRelativePath(dos_drive, DriveUtils::DRIVE_OTP_DATABASE_PATH);
		std::filesystem::path temp_path = DriveUtils::get_database_path(serial_number);

		auto &process = _usbs_process.at(serial_number);
		CmHeartbeatPause heartbeat_pause(process);

		otp_write::DatabaseBackup backup(database_path);
		std::error_code drive_error;
		if (!backup.Copy(drive_error)) {
			const auto cause = otp_write::Classify(false, drive_error.value());
			logError(simple_format("[OTP] New Enrollment not started: % could not be kept aside (Windows error %)", database_path.string(), drive_error.value()), 0);
			res->write(OtpWriteStatus(cause), JSError(otp_write::Message(otp_write::Operation::Enroll, cause)), JsonHeader());
			return false;
		}

		try {
			// Always ensure the OTP database exists: create a dummy DB locally and push it to the drive
			// so enrollment can proceed even if the USB was never initialized by the toolkit before.
			logMessage("[OTP] Ensure OTP database exists on drive (create dummy if missing)");
			process.create_faked_db(secretKey);
			std::error_code ec;
			std::filesystem::create_directories(database_path.parent_path(), ec);
			if (!Utils::CopyOTPDatabase(temp_path, database_path, otp_write::kCopyAttempts, &drive_error))
				failure = otp_write::Classify(false, drive_error.value());

			// If the UI did not provide a secretKey (drive had no enrollInfo yet),
			// default to the first secret key from the database.
			if (!failure && secretKey.empty() && fs::exists(temp_path)) {
				OTPDatabase tmp_db(temp_path);
				auto keys = tmp_db.GetSecretKeys(serial_number);
				if (!keys.empty()) {
					secretKey = keys[0].string_value();
					logMessage(simple_format("[OTP] secretKey was empty, defaulting to first key from drive db (serial %)", serial_number));
				}
			}

			if (!failure) {
				std::string dtkAdmin = trim(Utils::SimpleSpawn(Utils::QuotedAnsi(Utils::SystemProgram(L"whoami.exe"))).value());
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
	                logMessage("[OTP] Correct the db for enrollment");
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
					logError(simple_format("[OTP] NewEnrollment Failed % % % %", dtkAdmin, serial_number, approver, count), 0); // FD-8937: never the secret
				}
				enroll_sucessful &= dtk_otp_database.NewEnrollment(dtkAdmin, secretKey, approver, date + " " + time);
				if (!enroll_sucessful)
					failure = otp_write::Cause::Other;
				drive_otp_databse.DeleteFakeApprovers(serial);
				if (!failure && !Utils::CopyOTPDatabase(temp_path, database_path, otp_write::kCopyAttempts, &drive_error))
					failure = otp_write::Classify(false, drive_error.value());
			}

			// Flip the enrollment flags in settings.json to true on successful enrollment.
			if (!failure) {
				std::error_code flags_error;
				if (!process.SetEnrollmentFlags(true, &flags_error))
					failure = otp_write::Classify(false, flags_error.value());
			}
		} catch (const std::exception &e) {
			logError(simple_format("[OTP] New Enrollment fail: %", e.what()), 0);
			failure = otp_write::Cause::Other;
		}

		if (failure) {
			logError(simple_format("[OTP] New Enrollment not completed: %", otp_write::Message(otp_write::Operation::Enroll, *failure)), 0);
			if (RestoreOtpDatabase(backup, serial_number) && MirrorOtpDatabase(backup.HadDatabase(), database_path, temp_path)) {
				dtk_otp_database.DeleteEntryOfApprover(serial_number);
				if (backup.HadDatabase())
					SyncDtkOtpDatabase(serial_number, temp_path, usb_obj);
				else
					dtk_otp_database.UnEnroll(serial_number);
			}
			res->write(OtpWriteStatus(*failure), JSError(otp_write::Message(otp_write::Operation::Enroll, *failure)), JsonHeader());
			return false;
		}
		DropOtpDatabaseBackup(backup);
		logMessage("New Enrollment successful");
		try {
			UpdateAvailUsbs(true);
		} catch (const std::exception &e) {
			logError(simple_format("[OTP] OTP list refresh failed after the enrollment: %", e.what()), 0);
		}
		json11::Json::object response{
			{ "error", "" },
		};
		res->write(StatusCode::success_ok, json11::Json(response).dump(), JsonHeader());
		return true;
	} catch (const std::exception &ec) {
        logError(simple_format("[OTP] New Enrollment fail: %", ec.what()), 0);
		res->write(StatusCode::server_error_internal_server_error, json11::Json(json11::Json::object{ { "success", false }, { "error", otp_write::Message(otp_write::Operation::Enroll, otp_write::Cause::Other) } }).dump(), JsonHeader());
		return false;
	}
}

bool FlashManager::UnEnroll(std::shared_ptr<Response> res, std::shared_ptr<Request> req) {
	try {
        logMessage("[UnEnroll] Start Unenrollment");
		// FD-8710 (Copilot review): see NewEnrollment.
		const auto noEnrollment = LockOutEnrollment();
		if (!noEnrollment.owns_lock()) {
			res->write(StatusCode::client_error_conflict, json11::Json(json11::Json::object{
					{ "success", false }, { "error", kEnrollmentInProgress } }).dump(), JsonHeader());
			return false;
		}
		const OtpLockWrite writing(_otpLockWrites);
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
						{ "error", otp_write::Message(otp_write::Operation::Unenroll, otp_write::Cause::Unplugged) } }).dump(), JsonHeader());
				return false;
			}

			auto &process = _usbs_process.at(usb_serial_number);
			// FD-8596: Central Management owns the OTP lock of a drive it manages; see NewEnrollment.
			if (IsCmManagedProcess(process, dos_drive)) {
				logWrite(LogLevel::warn, 0, simple_format("[UnEnroll] refused: % is managed by Central Management", usb_serial_number), {});
				res->write(StatusCode::client_error_conflict, json11::Json(json11::Json::object{
						{ "success", false }, { "error", cm_unenroll::kOtpLockedByCm } }).dump(), JsonHeader());
				return false;
			}
			CmHeartbeatPause heartbeat_pause(process);

			// FD-6268: classify by MDD image version. Image <= 4.4.6.11361 has the old db3 format +
			// old firmware (dummy approver unlocks); newer images use the new format (delete db3).
			auto mddVersion = usb_obj["current_version"].string_value();
			bool isOldDb = !Utils::IsNewer(mddVersion, OTPDatabase::OLD_DATABASE_MDD_IMAGE, false);
			logWrite(LogLevel::info, 0, simple_format("[UnEnroll] drive.db3 classified as % (version=%)", isOldDb ? "old" : "new", mddVersion), {});

			/* [3] cleanup OTP db on physical drive depending on the drive.db3 generation */
			otp_write::DatabaseBackup backup(database_path);
			std::error_code drive_error;
			if (!(isOldDb ? backup.Copy(drive_error) : backup.MoveAside(drive_error))) {
				const auto cause = otp_write::Classify(false, drive_error.value());
				logError(simple_format("[UnEnroll] Unenrollment not started: % could not be kept aside (Windows error %)", database_path.string(), drive_error.value()), 0);
				res->write(OtpWriteStatus(cause), json11::Json(json11::Json::object{
						{ "success", false }, { "error", otp_write::Message(otp_write::Operation::Unenroll, cause) } }).dump(), JsonHeader());
				return false;
			}

			std::optional<otp_write::Cause> failure;
			try {
				if (isOldDb) {
					/* legacy/other drive.db3: restore a dummy database on the drive */
					std::error_code ec;
					Utils::RemoveFile(temp_path, ec);
					process.create_faked_db();
					if (!Utils::CopyOTPDatabase(temp_path, database_path, otp_write::kCopyAttempts, &drive_error))
						failure = otp_write::Classify(false, drive_error.value());
					else
						logMessage("[UnEnroll] old drive.db3 -> restored dummy database");
				} else {
					logMessage("[UnEnroll] new/other drive.db3 -> removed OTP database");
				}
				// Flip the enrollment flags in settings.json back to false after unenrollment.
				if (!failure) {
					std::error_code flags_error;
					if (!process.SetEnrollmentFlags(false, &flags_error))
						failure = otp_write::Classify(false, flags_error.value());
				}
			} catch (const std::exception &e) {
				logError(simple_format("[UnEnroll] Unenrollment fail: %", e.what()), 0);
				failure = otp_write::Cause::Other;
			}

			if (failure) {
				logError(simple_format("[UnEnroll] Unenrollment not completed: %", otp_write::Message(otp_write::Operation::Unenroll, *failure)), 0);
				if (RestoreOtpDatabase(backup, usb_serial_number))
					MirrorOtpDatabase(backup.HadDatabase(), database_path, temp_path);
				res->write(OtpWriteStatus(*failure), json11::Json(json11::Json::object{
						{ "success", false }, { "error", otp_write::Message(otp_write::Operation::Unenroll, *failure) } }).dump(), JsonHeader());
				return false;
			}
			DropOtpDatabaseBackup(backup);
			/* [1] delete corresponding info in DTK db */
			OTPDatabase &dtk_otp_database = DriveUtils::GetDTKOTPDatabase();
			dtk_otp_database.UnEnroll(usb_serial_number);
			logMessage("[UnEnroll] Unenrollment dtk database");
			if (!isOldDb) {
				std::error_code ec;
				auto ret = Utils::RemoveFile(temp_path, ec);
				logMessage("[UnEnroll] Unenrollment drive database");
				if (!ret) {
					logWrite(LogLevel::info, 0, "[UnEnroll] OTP db does not exist on physical drive", 0);
				}
			}

			// FD-8170: the drive is unenrolled by now; a failed list refresh must not report a failure.
			try {
				UpdateAvailUsbs(false);
			} catch (const std::exception &e) {
				logError(simple_format("[UnEnroll] OTP list refresh failed after the unenrollment: %", e.what()), 0);
			}
			json11::Json::object response{
				{ "success", true },
				{ "dos_drive", dos_drive },
			};
			res->write(StatusCode::success_ok, json11::Json(response).dump(), JsonHeader());
			return true;
		} else {
			logError(simple_format("[UnEnroll] Drive serial not found %", usb_serial_number), 0);
		}
		res->write(StatusCode::client_error_bad_request, json11::Json(json11::Json::object{ { "success", false }, { "error", otp_write::Message(otp_write::Operation::Unenroll, otp_write::Cause::Unplugged) } }).dump(), JsonHeader());
		return false;
	} catch (std::exception &ec) {
        logError(simple_format("[UnEnroll] Unenrollment fail: %", ec.what()), 0);
		res->write(StatusCode::server_error_internal_server_error, json11::Json(json11::Json::object{ { "success", false }, { "error", otp_write::Message(otp_write::Operation::Unenroll, otp_write::Cause::Other) } }).dump(), JsonHeader());
		return false;
	}
}

/* FD-8596: POST /cm/unenroll {serial, otp?, over_http?}, "Unenroll" on the My OPSWAT Integration page. CM forgets the
 * drive, then the drive forgets CM (USBProcess::UnenrollFromCm). A drive with an OTP lock asks for a code from one of its
 * approvers first.
 *   200 {success: true}
 *   403 {error, otp_required: true}  the lock needs a code and none, or a wrong one, came; nothing was changed
 *   400/404/409/500 {error}          not plugged, not managed, busy, or its OTP database unreadable; nothing was changed
 *   502 {error}                      CM did not confirm; nothing was changed
 *   502 {error, error_code: "registration_refused", token?}  FD-9083: CM refused the drive's registration code; nothing was
 *                                    changed; `token` (a matched Security Code) is for /pre-config's security_codes */
bool FlashManager::UnenrollCm(std::shared_ptr<Response> res, std::shared_ptr<Request> req) {
	const auto refuse = [&res](StatusCode status, const std::string &error, bool otpRequired = false) {
		json11::Json::object body{ { "success", false }, { "error", error } };
		if (otpRequired) {
			body["otp_required"] = true;
		}
		res->write(status, json11::Json(body).dump(), JsonHeader());
		return false;
	};
	try {
		const auto request = Utils::ParseJson(req->content.string()).value_or(json11::Json());
		const auto serial = request["serial"].string_value();
		const auto code = request["otp"].string_value(); // never logged
		const bool overHttp = request["over_http"].bool_value();

		// FD-6683: claimed like an enrollment, so an eject waits for it instead of destroying the USBProcess under it.
		auto claim = ClaimDrive(serial, /*preempt=*/true, /*wantInfo=*/true);
		if (claim.status == DriveClaim::Status::Busy) {
			return refuse(StatusCode::client_error_conflict, "MetaDefender Drive is busy. Try again in a moment.");
		}
		if (!claim) {
			return refuse(StatusCode::client_error_not_found, "MetaDefender Drive is no longer mounted. Re-mount the device to retry.");
		}
		const auto dos_drive = claim.info["dos_drive"].string_value();
		if (dos_drive.empty()) {
			return refuse(StatusCode::client_error_bad_request, "MetaDefender Drive is not mounted. Re-mount the device to retry.");
		}
		if (!IsCmManagedProcess(*claim.usb, dos_drive)) {
			return refuse(StatusCode::client_error_bad_request, cm_unenroll::kNotManaged);
		}

		// Copilot review: the OTP check runs inside UnenrollFromCm, with the heartbeat stopped, so no beat applying CM's
		// OTP slot can empty the drive's OTP tables under it.
		std::optional<cm_unenroll::OtpGate> gate;
		cm_unenroll::OtpGrants::Clock::time_point checkedAt{}; // FD-9083: when the Security Code was checked
		bool registrationRefused = false;                     // FD-9083: CM refused the drive's registration code
		std::string error;
		const bool unenrolled = claim.usb->UnenrollFromCm(error, [&] {
			gate = CheckDriveOtp(serial, dos_drive, code);
			checkedAt = cm_unenroll::OtpGrants::Clock::now();
			if (!gate || OtpGateRefuses(*gate)) {
				return false;
			}
			logWrite(LogLevel::info, 0, simple_format("[UnenrollCm] [%] unenrolling from Central Management (OTP lock: %)", serial,
					*gate == cm_unenroll::OtpGate::CodeMatches ? "code accepted" : "none"), {});
			return true;
		}, claim.operation.CancelFlag(), overHttp, &registrationRefused); // Copilot review: an eject during the CM request keeps the writes off the drive
		if (!gate) {
			return refuse(StatusCode::server_error_internal_server_error, cm_unenroll::kOtpUnreadable);
		}
		if (OtpGateRefuses(*gate)) {
			logWrite(LogLevel::warn, 0, simple_format("[UnenrollCm] [%] refused: %", serial,
					*gate == cm_unenroll::OtpGate::CodeMissing ? "no OTP code was given" : "the OTP code did not match"), {});
			return refuse(StatusCode::client_error_forbidden, cm_unenroll::GateMessage(*gate), /*otpRequired=*/true);
		}
		if (!unenrolled && registrationRefused) {
			/* FD-9083: CM refused the drive's registration code; the page offers Enroll Again. A Security Code that matched stands for
			   that enrollment as /otp/verify's does: a token good for kLifetime from the check, so it is not asked again. */
			json11::Json::object body{ { "success", false }, { "error", error }, { "error_code", cm_registration::kRefusedCode } };
			if (*gate == cm_unenroll::OtpGate::CodeMatches) {
				if (const auto token = cm_unenroll::NewGrantToken(); !token.empty()) {
					EnrollOtpGrants().Issue(serial, token, checkedAt);
					body["token"] = token; // never logged
				}
			}
			logWrite(LogLevel::warn, 0, simple_format("[UnenrollCm] [%] Central Management refused the drive's registration code; it can be enrolled again",
					serial), {});
			res->write(StatusCode::server_error_bad_gateway, json11::Json(body).dump(), JsonHeader());
			return false;
		}
		if (!unenrolled) {
			return refuse(StatusCode::server_error_bad_gateway, error);
		}
		logWrite(LogLevel::info, 0, simple_format("[UnenrollCm] [%] unenrolled from Central Management", serial), {});
		res->write(StatusCode::success_ok, json11::Json(json11::Json::object{ { "success", true } }).dump(), JsonHeader());
		return true;
	} catch (const std::exception &e) {
		logError(simple_format("[UnenrollCm] failed: %", e.what()), 0);
		return refuse(StatusCode::server_error_internal_server_error, "The MetaDefender Drive could not be unenrolled. Try again.");
	}
}

/* FD-8596: POST /otp/verify {serial, otp?}, the Security Code step of "Set Up Enrollment" on My OPSWAT Integration. Checks
 * the code against the drive's OTP lock and changes nothing on the drive. The code has changed by the time the operator
 * confirms the enrollment, so a right code earns a token (cm_unenroll::OtpGrants) that /pre-config takes instead.
 *   200 {success: true, locked, token?}  locked false: the drive has no OTP lock and needs no code (and gets no token)
 *   403 {error, otp_required}     locked, and no code or a wrong one came
 *   404/500 {error}               not plugged, or its OTP database unreadable */
bool FlashManager::VerifyOtp(std::shared_ptr<Response> res, std::shared_ptr<Request> req) {
	const auto refuse = [&res](StatusCode status, const std::string &error, bool otpRequired = false) {
		json11::Json::object body{ { "success", false }, { "error", error } };
		if (otpRequired) {
			body["otp_required"] = true;
		}
		res->write(status, json11::Json(body).dump(), JsonHeader());
		return false;
	};
	try {
		const auto request = Utils::ParseJson(req->content.string()).value_or(json11::Json());
		const auto serial = request["serial"].string_value();
		std::string dos_drive;
		{
			std::lock_guard<std::mutex> lock(_mUsbProcess);
			const auto usb = _usbs_process.find(serial);
			if (usb != _usbs_process.end()) {
				dos_drive = usb->second.GetUSBInfo()["dos_drive"].string_value();
			}
		}
		if (serial.empty() || dos_drive.empty()) {
			return refuse(StatusCode::client_error_not_found, "MetaDefender Drive is no longer mounted. Re-mount the device to retry.");
		}
		const auto gate = CheckDriveOtp(serial, dos_drive, request["otp"].string_value());
		if (!gate) {
			return refuse(StatusCode::server_error_internal_server_error, cm_unenroll::kOtpUnreadable);
		}
		if (OtpGateRefuses(*gate)) {
			logWrite(LogLevel::warn, 0, simple_format("[VerifyOtp] [%] %", serial,
					*gate == cm_unenroll::OtpGate::CodeMissing ? "no Security Code was given" : "the Security Code did not match"), {});
			return refuse(StatusCode::client_error_forbidden, cm_unenroll::GateMessage(*gate), /*otpRequired=*/true);
		}
		const bool locked = *gate == cm_unenroll::OtpGate::CodeMatches;
		json11::Json::object body{ { "success", true }, { "locked", locked } };
		if (locked) {
			const auto token = cm_unenroll::NewGrantToken();
			if (token.empty()) {
				return refuse(StatusCode::server_error_internal_server_error, "The Security Code could not be checked. Try again.");
			}
			EnrollOtpGrants().Issue(serial, token, cm_unenroll::OtpGrants::Clock::now());
			body["token"] = token; // for /pre-config's security_codes; never logged
		}
		res->write(StatusCode::success_ok, json11::Json(body).dump(), JsonHeader());
		return true;
	} catch (const std::exception &e) {
		logError(simple_format("[VerifyOtp] failed: %", e.what()), 0);
		return refuse(StatusCode::server_error_internal_server_error, cm_unenroll::kOtpUnreadable);
	}
}

/* FD-8835: POST /cm/reachability {serial}, as My OPSWAT Integration opens and every 30 s for a drive whose CM did not answer:
 * starts a check of whether the drive's Central Management answers (cm_unenroll::Reachability), unless one is running. The
 * Unenroll button is disabled while it does not. The check runs on a thread of its own and the page reads its outcome from
 * GET /cm/reachability: it takes up to 10 s, and on the one REST thread it would hold up every other request (FD-7833).
 *   200 {state: "checking"}
 *   400/404 {error}          not managed, or not plugged */
bool FlashManager::CheckCmReachability(std::shared_ptr<Response> res, std::shared_ptr<Request> req) {
	const auto refuse = [&res](StatusCode status, const std::string &error) {
		res->write(status, json11::Json(json11::Json::object{ { "success", false }, { "error", error } }).dump(), JsonHeader());
		return false;
	};
	try {
		const auto request = Utils::ParseJson(req->content.string()).value_or(json11::Json());
		const auto serial = request["serial"].string_value();
		std::string dos_drive;
		json11::Json central;
		RegistrationInputs inputs; // FD-9083
		{
			std::lock_guard<std::mutex> lock(_mUsbProcess);
			const auto usb = _usbs_process.find(serial);
			if (usb != _usbs_process.end()) {
				const auto info = usb->second.GetUSBInfo();
				dos_drive = info["dos_drive"].string_value();
				if (!dos_drive.empty()) {
					central = CmCentralMgmt(usb->second, dos_drive);
					inputs = RegistrationInputsOf(info, central, dos_drive);
				}
			}
		}
		if (serial.empty() || dos_drive.empty()) {
			return refuse(StatusCode::client_error_not_found, "MetaDefender Drive is no longer mounted. Re-mount the device to retry.");
		}
		const auto url = central["url"].string_value();
		if (url.empty()) {
			return refuse(StatusCode::client_error_bad_request, cm_unenroll::kNotManaged);
		}
		if (_cmReach.Begin(serial)) {
			const auto certDir = Utils::DriveRelativePath(dos_drive, "certificates").string();
			try {
				std::lock_guard<std::mutex> lock(_mCmReachRuns);
				_cmReachRuns[serial] = std::async(std::launch::async, [this, serial, url, certDir, inputs] {
					bool reachable = false;
					int curlCode = 0;
					bool httpOnly = false;
					std::string checked = url; // FD-8984: the address whose answer decided
					bool keepCertStatus = false;
					try {
						std::string reason;
						reachable = ProcessReport::ProbeCmReachable(url, certDir, cm_unenroll::kReachTimeoutSec, "[" + serial + "]", reason,
								&curlCode);
						/* FD-8984: an http CM that turned on HTTPS answers with a redirect, which reads as reachable; the drive's work
						 * goes to its https address (FD-8833), so that address, and its certificate, is what counts. */
						if (reachable) {
							bool noAnswer = false;
							if (const std::string secure = ProcessReport::HttpsAddressFor(url, cm_unenroll::kReachTimeoutSec, &noAnswer); !secure.empty()) {
								checked = secure;
								reachable = ProcessReport::ProbeCmReachable(secure, certDir, cm_unenroll::kReachTimeoutSec, "[" + serial + "]",
										reason, &curlCode);
							} else if (noAnswer) {
								keepCertStatus = true; // it answered, then not: what its https address says is not known
								logWrite(LogLevel::info, 0, simple_format("[CmReachability] [%] % answered, then did not: its certificate status is kept",
										serial, url), {});
							}
						}
						// The drive's own address: an https one that fails TLS may answer over plain http (FD-8833.2); an https address
						// found above has no plain http one of its own to fall back to.
						httpOnly = !reachable &&
								!ProcessReport::HttpOnlyAddress(url, curlCode, cm_unenroll::kReachTimeoutSec, "[" + serial + "]").empty();
					} catch (const std::exception &e) {
						logError(simple_format("[CmReachability] [%] the check failed: %", serial, e.what()), 0);
					} catch (...) { // review: anything else too, or the drive is left checking for good
						logError(simple_format("[CmReachability] [%] the check failed", serial), 0);
					}
					/* FD-9083: a CM that answered is asked whether it still takes the drive's registration code; a refused drive is listed
					 * to be enrolled again. In the same run, so the page never shows a reachable drive whose code is not known yet. */
					auto registration = cm_registration::Verdict::Unknown;
					if (reachable) {
						try {
							// `checked`: the https address the probe above already found, so it is not looked up again (review)
							registration = ProcessReport::CheckRegistration(checked, inputs.regCode, inputs.deploymentId, inputs.mddVersion, certDir,
									cm_unenroll::kReachTimeoutSec, "[" + serial + "]").verdict;
						} catch (...) {
							logError(simple_format("[CmReachability] [%] the registration code check failed", serial), 0);
						}
					}
					_cmReach.Finish(serial, reachable, httpOnly ? cm_unenroll::ReachCause::HttpOnly : cm_unenroll::CauseOf(curlCode), registration);
					// FD-8984: a refused certificate is recorded for the drive's row and the ribbon (after Finish: reading the
					// certificate takes a moment the page need not wait for); a verified answer ends the record.
					try {
						if (reachable && !keepCertStatus) {
							CmCertStatus::Instance().Clear(serial);
						} else if (curlCode == CURLE_PEER_FAILED_VERIFICATION) {
							NoteCertificateFailure(serial, checked);
						}
					} catch (...) {
						logError(simple_format("[CmReachability] [%] the certificate state could not be recorded", serial), 0);
					}
				});
			} catch (...) {
				_cmReach.Abandon(serial); // no thread: the drive is not left checking for good
				throw;
			}
		}
		res->write(StatusCode::success_ok, json11::Json(json11::Json::object{ { "state", cm_unenroll::ReachName(cm_unenroll::Reach::Checking) } }).dump(),
				JsonHeader());
		return true;
	} catch (const std::exception &e) {
		logError(simple_format("[CmReachability] failed: %", e.what()), 0);
		return refuse(StatusCode::server_error_internal_server_error, "The connection to My OPSWAT Central Management could not be checked.");
	}
}

/* FD-8835: GET /cm/reachability -> {drives: {serial: "checking" | "reachable" | "unreachable"}, causes: {serial: "dns" |
 * "no_answer" | "tls" | "http_only"}}: every drive POST /cm/reachability has checked (a drive never checked is not
 * listed), and why the CM of each unreachable one did not answer, for the tooltip.
 * FD-9083: and registration: {serial: "refused" | "accepted" | "unknown"} for each drive whose CM answered. */
bool FlashManager::GetCmReachability(std::shared_ptr<Response> res, std::shared_ptr<Request>) {
	res->write(StatusCode::success_ok,
			json11::Json(json11::Json::object{ { "drives", _cmReach.All() }, { "causes", _cmReach.Causes() },
					{ "registration", _cmReach.Registration() } }).dump(), JsonHeader());
	return true;
}

/* FD-8984: the address and certificates folder of a drive's Central Management, read as POST /cm/reachability reads them. */
FlashManager::DriveCmLookup FlashManager::LookUpDriveCm(const std::string &serial, std::string &url, std::string &certDir) {
	std::string dos_drive;
	json11::Json central;
	{
		std::lock_guard<std::mutex> lock(_mUsbProcess);
		const auto usb = _usbs_process.find(serial);
		if (usb != _usbs_process.end()) {
			dos_drive = usb->second.GetUSBInfo()["dos_drive"].string_value();
			if (!dos_drive.empty()) {
				central = CmCentralMgmt(usb->second, dos_drive);
			}
		}
	}
	if (serial.empty() || dos_drive.empty()) {
		return DriveCmLookup::NotMounted;
	}
	url = central["url"].string_value();
	if (url.empty()) {
		return DriveCmLookup::NotManaged;
	}
	certDir = Utils::DriveRelativePath(dos_drive, "certificates").string();
	return DriveCmLookup::Found;
}

/* FD-8984: what the certificate check of an enrollment reads: the https addresses the enrollment would try for what the operator
 * typed, in its order, probed only (nothing is sent), until one answers TLS. A server whose certificate verifies is "trusted"; one
 * that fails it is the one the operator is asked about. Only the Toolkit's store counts (Use::Enroll). An http:// address, or none,
 * is not applicable. */
static cm_trust::CheckResult CheckEnrollmentAddress(const std::string &typedUrl) {
	// The whole walk gets about 12 s, as long as the page waits for it: no candidate starts after that.
	// FD-8984.1: a Check may make two connections of at least 2 s each, so the walk can end up to about 4 s past it.
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(12);
	std::vector<std::string> seen;
	std::optional<cm_trust::CheckResult> unanswered;
	for (const auto &candidate : ProcessReport::EnrollCandidateUrls(typedUrl)) {
		const auto origin = cm_trust::ParseOrigin(candidate);
		if (!origin || std::find(seen.begin(), seen.end(), origin->Str()) != seen.end()) {
			continue; // the same server again, under another path
		}
		if (std::chrono::steady_clock::now() >= deadline) {
			break; // out of time: what was found so far is the answer
		}
		seen.push_back(origin->Str());
		auto found = cm_trust::Check(*origin, std::string{}, cm_trust::Use::Enroll, deadline);
		if (found.state != cm_trust::State::Unreachable) {
			return found;
		}
		if (!unanswered || (unanswered->reason == cm_trust::Reason::NoAnswer && found.reason == cm_trust::Reason::Unreadable)) {
			unanswered = std::move(found); // a server that answered with something unreadable is the better thing to say
		}
	}
	return unanswered ? *unanswered : cm_trust::CheckUrl(typedUrl, std::string{}, cm_trust::Use::Enroll);
}

/* FD-8984: POST /cm/certificate/check {url} (the settings page's Next: the address the operator typed) or {serial} (Unenroll, a
 * drive's row: the server the drive is enrolled to, read here) starts reading that server's certificate on a thread of its own
 * (up to ~30 s: never on the REST thread, FD-7833) and answers {id}; GET ?id= reads the result.
 *   200 {id}
 *   400/404/503 {success:false, error}   nothing to check / drive not plugged / too many checks at once */
bool FlashManager::CheckCmCertificate(std::shared_ptr<Response> res, std::shared_ptr<Request> req) {
	const auto refuse = [&res](StatusCode status, const std::string &error) {
		res->write(status, json11::Json(json11::Json::object{ { "success", false }, { "error", error } }).dump(), JsonHeader());
		return false;
	};
	try {
		const auto request = Utils::ParseJson(req->content.string()).value_or(json11::Json());
		const auto serial = request["serial"].string_value();
		const auto typed = request["url"].string_value();
		CmCertJobs::Work work;
		if (!serial.empty()) {
			std::string url, certDir;
			switch (LookUpDriveCm(serial, url, certDir)) {
			case DriveCmLookup::NotMounted:
				return refuse(StatusCode::client_error_not_found, "MetaDefender Drive is no longer mounted. Re-mount the device to retry.");
			case DriveCmLookup::NotManaged:
				return refuse(StatusCode::client_error_bad_request, cm_unenroll::kNotManaged);
			case DriveCmLookup::Found:
				break;
			}
			work = [url, certDir] {
				// FD-8984: a drive enrolled over http to a CM that turned on HTTPS (FD-8833): the certificate is its https address's.
				bool noAnswer = false;
				const std::string secure = ProcessReport::HttpsAddressFor(url, cm_unenroll::kReachTimeoutSec, &noAnswer);
				if (noAnswer) {
					cm_trust::CheckResult unanswered; // not "nothing to read": whether it moved to https is not known
					unanswered.state = cm_trust::State::Unreachable;
					unanswered.reason = cm_trust::Reason::NoAnswer;
					unanswered.origin = url.substr(0, 256);
					return unanswered.ToJson();
				}
				return cm_trust::CheckUrl(secure.empty() ? url : secure, certDir, cm_trust::Use::Drive).ToJson();
			};
		} else if (!typed.empty()) {
			work = [typed] { return CheckEnrollmentAddress(typed).ToJson(); };
		} else {
			return refuse(StatusCode::client_error_bad_request, "There is no address to check.");
		}
		const auto id = _certChecks.Start(std::move(work));
		if (id.empty()) {
			return refuse(StatusCode::server_error_service_unavailable, "Too many certificate checks are running. Please try again in a moment.");
		}
		res->write(StatusCode::success_ok, json11::Json(json11::Json::object{ { "id", id } }).dump(), JsonHeader());
		return true;
	} catch (const std::exception &e) {
		logError(simple_format("[CmCertificate] check failed to start: %", e.what()), 0);
		return refuse(StatusCode::server_error_internal_server_error, "The certificate could not be checked.");
	}
}

// The `id` of GET ?id=, from the job table `jobs`: 200 with {state:"checking"} or the result, 404 for an id that is unknown or expired.
static bool ReadCertificateJob(CmCertJobs &jobs, std::shared_ptr<Response> res, std::shared_ptr<Request> req) {
	const auto query = req->parse_query_string();
	const auto found = query.find("id");
	const auto result = found == query.end() ? std::nullopt : jobs.Read(found->second);
	if (!result) {
		res->write(StatusCode::client_error_not_found,
				json11::Json(json11::Json::object{ { "success", false }, { "error", "The certificate check is no longer available. Please check again." } }).dump(),
				JsonHeader());
		return false;
	}
	res->write(StatusCode::success_ok, result->dump(), JsonHeader());
	return true;
}

bool FlashManager::GetCmCertificateCheck(std::shared_ptr<Response> res, std::shared_ptr<Request> req) {
	return ReadCertificateJob(_certChecks, res, req);
}

bool FlashManager::GetCmCertificateTrust(std::shared_ptr<Response> res, std::shared_ptr<Request> req) {
	return ReadCertificateJob(_certTrusts, res, req);
}

/* FD-8984: POST /cm/certificate/trust {origin, fingerprint}: the operator reviewed this certificate of this server and trusts it.
 * Runs cm_trust::Trust on a thread of its own (it reads the certificate again, tries it and tests it: up to three network steps)
 * and answers {id}; GET ?id= gives {success:true, state, origin} or {success:false, error, reason, state, ...}. On success the
 * drives enrolled to that server get their Central Management work again, off this thread.
 *   200 {id}
 *   400/503 {success:false, error}   no valid origin or fingerprint / too many at once */
bool FlashManager::TrustCmCertificate(std::shared_ptr<Response> res, std::shared_ptr<Request> req) {
	const auto refuse = [&res](StatusCode status, const std::string &error) {
		res->write(status, json11::Json(json11::Json::object{ { "success", false }, { "error", error } }).dump(), JsonHeader());
		return false;
	};
	try {
		const auto request = Utils::ParseJson(req->content.string()).value_or(json11::Json());
		const auto origin = cm_trust::ParseOrigin(request["origin"].string_value());
		const auto fingerprint = cm_trust::NormalizeFingerprint(request["fingerprint"].string_value());
		if (!origin) {
			return refuse(StatusCode::client_error_bad_request, "The server address is not valid.");
		}
		if (fingerprint.empty()) {
			return refuse(StatusCode::client_error_bad_request, "The certificate fingerprint is not valid.");
		}
		const auto id = _certTrusts.Start([this, origin = *origin, fingerprint] {
			const cm_trust::TrustResult trusted = cm_trust::Trust(origin, fingerprint, std::string{}, cm_trust::Use::Enroll);
			if (trusted.success) {
				try {
					RequeueCmTasksFor(origin.Str());
				} catch (const std::exception &e) {
					// The certificate is trusted whatever happened to the restart of the CM work: the answer stays success.
					logWrite(LogLevel::error, 0, simple_format("[CmCertificate] % is trusted, but the CM work of its drives could not be started again: %", origin.Str(), e.what()), {});
				} catch (...) {
					logWrite(LogLevel::error, 0, simple_format("[CmCertificate] % is trusted, but the CM work of its drives could not be started again", origin.Str()), {});
				}
			}
			return trusted.ToJson();
		});
		if (id.empty()) {
			return refuse(StatusCode::server_error_service_unavailable, "Too many certificate requests are running. Please try again in a moment.");
		}
		res->write(StatusCode::success_ok, json11::Json(json11::Json::object{ { "id", id } }).dump(), JsonHeader());
		return true;
	} catch (const std::exception &e) {
		logError(simple_format("[CmCertificate] trust failed to start: %", e.what()), 0);
		return refuse(StatusCode::server_error_internal_server_error, "The certificate could not be trusted.");
	}
}

/* FD-8984: the certificate of `originStr` was trusted. Its drives' status entries go, and the Central Management work they were
 * skipping (the new-drive task: enrollment check, upgrade publish, report, heartbeat) is queued again, once per drive, on a run
 * Shutdown waits for -- never on the REST thread, never a detached thread. A drive that has no entry but is enrolled to the server
 * is queued too: its work may never have started. */
void FlashManager::RequeueCmTasksFor(const std::string &originStr) {
	std::set<std::string> serials;
	for (const auto &serial : CmCertStatus::Instance().ClearOrigin(originStr)) {
		serials.insert(serial);
	}
	std::vector<std::string> plugged;
	{
		std::lock_guard<std::mutex> lock(_mUsbProcess);
		for (const auto &entry : _usbs_process) {
			plugged.push_back(entry.first);
		}
	}
	std::vector<std::pair<std::string, std::string>> notHttps; // FD-8984: serial, address: asked below where their CM moved
	for (const auto &serial : plugged) {
		std::string url, certDir;
		if (LookUpDriveCm(serial, url, certDir) != DriveCmLookup::Found) {
			continue;
		}
		if (const auto origin = cm_trust::ParseOrigin(url); origin && origin->Str() == originStr) {
			serials.insert(serial);
		} else if (!origin && serials.count(serial) == 0) {
			notHttps.emplace_back(serial, url);
		}
	}
	if (serials.empty() && notHttps.empty()) {
		return;
	}
	std::lock_guard<std::mutex> lock(_mCertRequeue);
	_certRequeueRuns.erase(std::remove_if(_certRequeueRuns.begin(), _certRequeueRuns.end(),
			[](std::future<void> &run) { return !run.valid() || run.wait_for(std::chrono::seconds(0)) == std::future_status::ready; }),
			_certRequeueRuns.end());
	_certRequeueRuns.push_back(std::async(std::launch::async, [this, originStr, serials, notHttps]() mutable {
		/* FD-8984: a drive enrolled over http whose CM moved to https is that address's, as its own work finds it (FD-8833). Asked
		 * here (up to 5 s each), so the trust's answer never waits for it. */
		for (const auto &[serial, url] : notHttps) {
			try {
				const std::string secure = ProcessReport::HttpsAddressFor(url, cm_unenroll::kReachTimeoutSec);
				if (const auto origin = cm_trust::ParseOrigin(secure); origin && origin->Str() == originStr) {
					serials.insert(serial);
				}
			} catch (const std::exception &e) {
				logWrite(LogLevel::error, 0, simple_format("[CmCertificate] where the CM of drive % moved could not be asked", serial), e.what());
			} catch (...) { // FD-8984 (review): anything else too, logged; the other drives are still asked
				logWrite(LogLevel::error, 0, simple_format("[CmCertificate] where the CM of drive % moved could not be asked", serial), {});
			}
		}
		if (serials.empty()) {
			return;
		}
		logWrite(LogLevel::info, 0, simple_format("[CmCertificate] % is trusted: starting the Central Management work of % drive(s) again", originStr, serials.size()), {});
		for (const auto &serial : serials) {
			try {
				RunAutoCMTasksAfterFlash(serial); // waits (up to ~30 s) for a drive another operation holds, then runs
			} catch (const std::exception &e) {
				logWrite(LogLevel::error, 0, simple_format("[CmCertificate] the Central Management work of drive % failed to start again", serial), e.what());
			} catch (...) { // FD-8984 (review): anything else too, logged; the other drives still start
				logWrite(LogLevel::error, 0, simple_format("[CmCertificate] the Central Management work of drive % failed to start again", serial), {});
			}
		}
	}));
}

/* FD-8984: GET /cm/certificate/status -> {revision, drives: {<serial>: {state, origin, host}}}: the drives whose background Central
 * Management work (new drive, heartbeat, reachability) found a certificate the Toolkit does not trust. The revision moves when
 * the list does. A drive that is no longer plugged in has no entry. */
bool FlashManager::GetCmCertificateStatus(std::shared_ptr<Response> res, std::shared_ptr<Request>) {
	std::vector<std::string> plugged;
	{
		std::lock_guard<std::mutex> lock(_mUsbProcess);
		for (const auto &entry : _usbs_process) {
			plugged.push_back(entry.first);
		}
	}
	CmCertStatus::Instance().Prune(plugged);
	res->write(StatusCode::success_ok, CmCertStatus::Instance().ToJson().dump(), JsonHeader());
	return true;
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

		int64_t return_code = Utils::ExecuteCommand(simple_format(R"(% /select,"%")", Utils::QuotedUtf8(Utils::SystemProgram(L"explorer.exe")), filepath.string()), ec);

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

/* FD-7544: Support asked every operator to find this folder by hand once FD-5863 moved the log out of the Toolkit's
   folder into ProgramData. The folder is under ProgramData as the shell knows it (Utils::GetToolkitLogFolder), never the
   PROGRAMDATA variable: these routes run elevated, and that variable is the user's to set (Copilot review). */
namespace {
const char kNoProgramData[] = "Windows did not say where its ProgramData folder is, so the Toolkit log folder cannot be found.";
}

bool FlashManager::GetToolkitLogFolder(std::shared_ptr<Response> res, std::shared_ptr<Request> req) {
	const fs::path folder = _toolkitLogFolder();
	if (folder.empty()) {
		logError(simple_format("[GetToolkitLogFolder] %", kNoProgramData), 0);
		res->write(StatusCode::server_error_internal_server_error,
				json11::Json(json11::Json::object{ { "error", kNoProgramData }, { "path", "" } }).dump(), JsonHeader());
		return false;
	}
	res->write(StatusCode::success_ok, json11::Json(json11::Json::object{ { "path", Utils::ToString(folder.wstring()) } }).dump(),
			JsonHeader());
	return true;
}

bool FlashManager::OpenToolkitLogFolder(std::shared_ptr<Response> res, std::shared_ptr<Request> req) {
	const fs::path folder = _toolkitLogFolder();
	const std::string path = Utils::ToString(folder.wstring());
	auto failed = [&](const std::string &error) {
		logError(simple_format("[OpenToolkitLogFolder] %", error), 0);
		res->write(StatusCode::server_error_internal_server_error,
				json11::Json(json11::Json::object{ { "success", false }, { "error", error }, { "path", path } }).dump(), JsonHeader());
		return false;
	};
	if (folder.empty())
		return failed(kNoProgramData); // nothing to guess from: the variable is exactly what must not be trusted
	// Created at startup, but the folder can have been deleted since; Explorer cannot open what is not there.
	std::error_code ec;
	fs::create_directories(folder, ec);
	if (ec)
		return failed("The Toolkit log folder could not be created: " + ec.message());
	std::string error;
	if (!_openFolderInExplorer(folder, error))
		return failed("Windows could not open the Toolkit log folder: " + error);
	res->write(StatusCode::success_ok, json11::Json(json11::Json::object{ { "success", true }, { "path", path } }).dump(), JsonHeader());
	return true;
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
