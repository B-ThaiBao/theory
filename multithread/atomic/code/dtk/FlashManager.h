#pragma once
#include <unordered_map>
#include <cstdint>
#include <set>
#include <mutex>
#include <atomic>
#include <condition_variable>
#include <memory>
#include <thread>
#include <boost/asio/thread_pool.hpp>
#include <boost/asio/post.hpp>
#include "DriveOperations.h"
#include "utils.h"
#include "USBUtils.h"
#include "CmImageUpdate.h"
#include "MsgServer.h"
#include "MDDrivePhysicalDisk.h"
#include "IFlashImage.h"
#include "USBProcess.h"
#include "OnlineUpdater.h"
#include "Upgrade.h"
#include "DriveAPI.h"
#include "../../xplat/3rdparty/json11/json11.hpp"
#include "NetworkMonitor.h"
#include "OtpDbChangeLogic.h"
#include <type_traits>
#include <filesystem>
namespace fs = std::filesystem;

class GenerateSupportPackageProcess;

class FlashManager final
{
public:
	using Serial = std::string;

public:
	FlashManager();
	~FlashManager();

public:
	// API
	bool GetDashboardInfo(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	bool GetAllUSBInfo(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	bool FlashAllUSB(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	bool FlashBackupDecision(std::shared_ptr<Response> res, std::shared_ptr<Request> req); /* FD-7506 */
	bool IsMDDrive(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	bool VerifySmartTouch(std::string detected_drive);
	bool EjectUSB(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
    bool PreConfig(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	bool GetFlashStatusAllUSB(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	bool ActivateLicense(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	bool UpdateEngines(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	bool GetEnginesUpdatingStatus(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	bool GetSyncSettingsStatus(std::shared_ptr<Response> res, std::shared_ptr<Request> req);

	/* FD-5805 / FD-7838: DTK-side of the customer hash allowlist, one drive per call. See the
	 * contract comment above UploadWhitelist in FlashManager.cpp. */
	bool UploadWhitelist(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	bool GetWhitelistStatus(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	bool CopyEnginesToUSB(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	bool CopyEnginesToUSBStatus(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	bool GetBitlockerRecoverKey(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	bool GetFilesystemEngineStatus(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	bool CheckDriveImageUpdate(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	bool DownloadDriveImageUpdate(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	// FD-7785: the download worker and the install step, callable without an HTTP request so the
	// unified update can run them after the toolkit restart.
	bool StartDriveImageUpdate();
	/** FD-8036: `verify` hashes the extracted image before promoting it. False only for a caller
	 *  that has already done so -- InstallDownloadedPackage -- since the hash costs about a minute
	 *  on a multi-gigabyte image. */
	bool InstallDownloadedImage(bool verify = true);
	/** Phase [1] on its own: the unified update fetches the package on the old toolkit, in
	 *  parallel with the toolkit's own update. Synchronous; the caller owns the thread. */
	// FD-7982: `error` says why, in the words shown to the user. Not enough disk space and a failed
	// transfer are different problems with different fixes.
	bool DownloadDriveImagePackage(std::string &error);
	/** Phases [2]-[4]: verify the package, extract, verify the image, install. Only a toolkit
	 *  that is already current runs these, which is the ordering the pairing depends on. */
	// FD-7982.1: `error` names which of the four steps refused -- verify package, extract, verify
	// image, install. Failing on the first attempt after a restart is ordinary; see the definition.
	// `failed_stage` is the half's stage name for the step that refused -- image_verify_package,
	// image_extract, image_verify or image_install -- so the caller can mark the right one.
	bool InstallDownloadedPackage(std::string &error, std::string &failed_stage);
	bool DriveImageUpdateProgress(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	bool StopDriveImageUpdate(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	bool ReportSummary(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	bool SelectReport(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	bool ExportReport(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	bool CancelExportReport(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	bool ExportReportProgress(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	bool GenerateSupportPackage(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	bool CancelGenerateSupportPackage(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	bool GenerateSupportPackageProgress(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	bool SelectDrive(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	bool CheckToolkitUpdate(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	bool DownloadToolkitUpdate(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	bool ToolkitUpdateStatus(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	bool ApplyToolkitUpdate(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	bool ApplyToolkitUpdateInternal();

	/* FD-7785: one update action. The toolkit and the MD Drive image are released as a pair, so
	   they update together -- toolkit first, restart, then the image, which guarantees the image
	   is only ever installed by a toolkit that is already current. */
	bool CheckUnifiedUpdate(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	bool RefreshUnifiedUpdate(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	bool StartUnifiedUpdate(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	bool UnifiedUpdateStatus(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	bool StopUnifiedUpdate(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	bool RelaunchUnifiedUpdate(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	/** Finishes a unified update whose toolkit half completed before the restart. Call at startup. */
	void ClaimPendingUnifiedUpdate();
	/** Settles a claimed run that startup never got to. Without it a failure before
	 *  ResumeUnifiedUpdateAfterRestart leaves the image half on "checking" forever, which reads
	 *  as "still running" and holds the drawer locked with no way out but Cancel. */
	void FailPendingUnifiedUpdate(const std::string &reason);
	void ResumeUnifiedUpdateAfterRestart();
	bool NewSecretKey(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	bool NewEnrollment(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	bool UnEnroll(std::shared_ptr<Response> res, std::shared_ptr<Request> req);

	bool OpenInExplorer(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	bool GetLastConfiguredOCMInfo(std::shared_ptr<Response> res, std::shared_ptr<Request> req);

	bool GetOTPWaitTime(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	bool SetOTPWaitTime(std::shared_ptr<Response> res, std::shared_ptr<Request> req);


	// Dependencies
	bool RestartDevice(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	bool GetParagonStatus(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	bool InstallParagon(std::shared_ptr<Response> res, std::shared_ptr<Request> req);

	bool TasksStatus(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	bool TasksTrigger(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	bool TaskStartupInfo(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	bool GetEngineStatus(std::shared_ptr<Response> res, std::shared_ptr<Request> req);

	// API new (Name + Handler)
	bool GetInitializationStatushHandler(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	bool SendReportHandler(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	bool SendReportStatusHandler(std::shared_ptr<Response> res, std::shared_ptr<Request> req);

	// Support functions for new API
	std::pair<bool, json11::Json> GetInitializationStatus();
	json11::Json SendReport(const std::set<std::string> &serials);
	void RunAutoCMTasksImpl(std::string serial);
	// FD-8142: the CM check for a drive whose flash just finished. Waits (a few seconds at most) while another
	// CM task holds the drive, so the check is not silently dropped; then runs RunAutoCMTasksImpl.
	void RunAutoCMTasksAfterFlash(std::string serial);
	// FD-8142: gives a new USBProcess the flash-finished callback. Once, when it is created: setting it for
	// every flash request raced with the pool thread that invokes it.
	void AttachFlashedCallback(USBProcess &process, const std::string &serial);

	void RunAutoCMTasks();
	// FD-7673: pushes the freshly activated license to CM off the activation response path.
	// Runs on a detached thread and claims the drive through ClaimDrive, like RunAutoCMTasksImpl.
	void PushLicenseImpl(std::string serial);

	bool DriveVerify(const std::string &vendor, const std::string &serial);
	bool GetPhysicalDriveInfo(const std::string &serial, json11::Json::object &drive_info);

	void UpdatePhysicalDevice();
	void CopyToolkitLogToDrive(const std::string &serial);
	json11::Json::object GetEngineUpdaterStatus();
	json11::Json::object GetFilesystemEngineInfo();
	void CheckSoftwareUpdate();
	void Initialize(bool no_ui);
	void CheckEngineUpdate();
	void UpdateEngineStatus();

	bool AutoSyncImpl(json11::Json::array tasks = {});

	void remapping_serial(std::vector<std::string> &uiSelectedDrives);

	template<typename Fn>
	void ScheduleTask(Fn&& fn)
	{
		static_assert(std::is_invocable_v<decltype(fn)>, "Wrong callable signature!");
		boost::asio::post(_workers, std::forward<Fn>(fn));
	}

	void StopAllTasks();
	/* FD-7973: stops every drive's heartbeat and report upload and ends the USB window thread. main calls it before it
	 * returns, because ~FlashManager is too late: this object is a function-local static built from EngineManager.cpp's
	 * static initialisation, so it is destroyed AFTER UsbEvent's static std::thread, which was then destroyed while still
	 * joinable (std::terminate, a crash dump on every exit). Safe to call twice; the destructor ends the same thread. */
	void Shutdown();

private:
	/* FD-6683 / FD-8142: one CM operation per drive at a time, and a way to ask it to stop. An operation (the check
	 * after a flash, an enrollment, a license push, a report send) runs as a member call on the USBProcess in
	 * _usbs_process, so that object must not be destroyed while it runs: an eject cancels the operation and waits for
	 * it. The same goes for the UI's Confirm, which preempts a check that is still running. The bookkeeping is
	 * drive_op::Registry (DriveOperations.h); ClaimDrive is how a task takes a drive. */
	struct DriveClaim {
		enum class Status { Gone, Busy, Acquired };
		Status status = Status::Gone;
		drive_op::Registry::Scope operation; // releases the drive when the claim goes out of scope
		USBProcess *usb = nullptr;           // valid for as long as `operation` is held
		json11::Json::object info;           // GetUSBInfo(), read under _mUsbProcess; only when asked for
		explicit operator bool() const { return status == Status::Acquired; }
	};
	/* Registers the operation while holding _mUsbProcess, so a concurrent eject either sees it and waits, or has
	 * already removed the drive (Gone). With `preempt`, an operation already in flight is asked to stop and awaited
	 * WITHOUT holding _mUsbProcess -- the old guard code waited holding it, which stalled everything else that
	 * needs it for as long as the other operation ran. Otherwise a drive in use is Busy. */
	DriveClaim ClaimDrive(const std::string &serial, bool preempt, bool wantInfo = false);

	std::unordered_map<Serial, USBProcess> _usbs_process;
#ifdef CREATORTEST
	// FD-6681: CreatorTest only (CREATORTEST is defined by CreatorTest.vcxproj alone): lets a test plug a fake
	// drive in and run one private step, without the USB monitor and the web console behind them.
	friend struct FlashManagerTestAccess;
#endif
    json11::Json::array otp_drives;
	std::mutex _mUsbProcess;
	// FD-8023: last settings\drive.db3 seen per drive. Accessed only while holding _mUsbProcess.
	otp_db::ChangeTracker _otpDbChanges;
	std::set<std::string> _logCopiedSerials;
	// FD-8142: declared before _workers, so it outlives every task that holds one of its scopes.
	drive_op::Registry _driveOps;
	OnlineUpdater _engine_updater;
	std::set<std::string> _selectedDrivesSerial;
	json11::Json::object _enginesInfo;
	const int _maxWorkers = 4;
	boost::asio::thread_pool _workers;
	Upgrade _upgrade;

	// FD-7785: state of the one update action. It spans a process restart, so the durable half
	// lives in the registry (RegistryData::UNIFIED_UPDATE_STATE); this is only what the status
	// endpoint reports within a single run.
	/** refresh: fetch the image manifest and toolkit descriptor first. False reads only what the
	 *  last check left on disk, so opening the screen never blocks on the network. */
	json11::Json ComputeUnifiedUpdatePlan(bool refresh);
	// FD-8086: whether the plugged-in drives want the image from Central Management, read from each
	// drive's settings.
	cm_image::Eligibility EvaluateCmImageEligibility();
	// FD-8086: the one place an image check is made -- asks CM when the drives say so, the update
	// server otherwise.
	json11::Json::object CheckImageManifest();
	json11::Json UnifiedStatusJson();
	void SetUnifiedStage(const std::string &stage, int percent, const std::string &error = "");
	void SetUnifiedPlanSteps(bool toolkit_download, bool toolkit_apply, bool image_download, bool image_install);
	void StopInFlightTasksForRestart();
	/** `generation` is the run these belong to. A cancel returns the screen to idle without
	 *  joining them, so they can still be in flight when the next run starts and must be able to
	 *  tell that the state is no longer theirs to write. */
	void RunUnifiedUpdate(std::uint64_t generation);
	void RunUnifiedImageStage(bool download, bool extract, bool install, std::uint64_t generation);
	/** Run `generation` has ended. Separate from the work because a cancel does not wait for it:
	 *  a run that ends after being stopped or replaced must not clear the one that took over. */
	void FinishUnifiedRun(std::uint64_t generation);

	/** One half of the update. The two run at once and report separately, so the screen can show
	 *  a bar for each rather than interleaving them on one. */
	struct UnifiedHalf {
		std::string stage;   ///< empty means idle
		std::string error;
		int percent{ 0 };
		/** The last stage that was actually running. "failed" says nothing about where the half
		 *  got to, and the UI needs that to mark the step that failed rather than every step. */
		std::string last_stage;
	};
	void SetHalfStage(UnifiedHalf &half, const std::string &stage, int percent, const std::string &error = "");
	/** Caller already holds _unified_mtx. */
	void SetHalfStageLocked(UnifiedHalf &half, const std::string &stage, int percent, const std::string &error);
	/** The image half as reported by a worker of run `generation`, dropped when that run is no
	 *  longer the current one. The check shares the write's lock, so a report cannot slip in
	 *  between the two. */
	void SetImageStage(std::uint64_t generation, const std::string &stage, int percent, const std::string &error = "");
	json11::Json HalfStatusJson(const UnifiedHalf &half) const;
	static bool HalfSettled(const UnifiedHalf &half);

	std::mutex _unified_mtx;
	UnifiedHalf _unified_toolkit;
	UnifiedHalf _unified_image;
	bool _unified_running{ false };
	/* FD-8025: whether the run in `_unified_*` is the one a toolkit restart left behind, rather
	 * than one the user started. Guarded by _unified_mtx like the rest. The UI needs the
	 * difference: a resumed run can fail before the window is even up, and a failure it has to
	 * take the screen over for looks exactly like a stale one it has to ignore. */
	bool _unified_resumed{ false };
	/** Bumped by every start and by every cancel. A run carries the value it began with, so work
	 *  that outlives it -- cancelling does not wait for the image worker -- can tell it no longer
	 *  owns the state and stops reporting instead of writing into the run that replaced it. */
	std::atomic<std::uint64_t> _unified_generation{ 0 };
	/** Set by StopUnifiedUpdate. The toolkit steps are synchronous calls with no cancellation of
	 *  their own, so the run has to check this between them -- above all before it writes the
	 *  resume key and restarts, which cannot be undone. */
	std::atomic_bool _unified_cancelled{ false };
	/** A check has reached the update server since this process started, so "up to date" is an
	 *  answer rather than the absence of one. The app shell checks at launch, which is why the
	 *  screen can say it on first open without checking again. */
	std::atomic_bool _unified_checked{ false };
	/** Set once ResumeUnifiedUpdateAfterRestart has published the refreshed plan. The claim's
	 *  provisional one is computed on a worker and can finish later -- verifying an extracted
	 *  image hashes it -- so it must not overwrite the real answer when it does. */
	std::atomic_bool _unified_plan_published{ false };
	/** What the run itself decided to do, captured when it starts. The screen's copy of the plan
	 *  can be older than this -- a check run during an earlier attempt moves the goalposts -- so
	 *  the progress steps are driven from here instead. */
	bool _unified_do_toolkit_download{ false };
	bool _unified_do_toolkit_apply{ false };
	bool _unified_do_image_download{ false };
	bool _unified_do_image_install{ false };

	std::atomic<std::uintmax_t> export_files_total_size{ 0 };
	std::atomic<std::uintmax_t> export_total_bytes_transfered{ 0 };
	std::atomic<bool> should_cancel_export{ false };
	std::string export_progress_message;

	// gsp = Generate support package
	std::map<std::string, std::shared_ptr<GenerateSupportPackageProcess>> gsp_data;

	std::optional<bool> _sync_engines_running = std::nullopt;
	std::string _mdd_upgrade_active_serial{};

	// FD-7517: guards AutoSyncImpl against re-entrant/concurrent invocation.
	// A duplicate trigger (e.g. Kiosk retrying before the prior sync
	// finished) used to spawn a second full sync pass on top of the first,
	// racing it over the shared _engine_updater/_networkMonitor and over the
	// deterministically-named engine files on disk (sharing violations,
	// torn-file parse failures, and a crash from a racing NetworkMonitor
	// thread start).
	std::atomic<bool> _autoSyncRunning{ false };

	NetworkMonitor _networkMonitor;

private:
	void UpdateUsbProcess();
    // writeBackOtpDb: also copy the toolkit's OTP database copy back onto each drive. FD-8023: the OTP
    // list refresh turns that off, so a stale copy can never overwrite a drive.db3 the drive just wrote.
    void UpdateAvailUsbs(bool preventMultiAccess = false, bool writeBackOtpDb = true);
    // FD-8023: reloads the OTP list when a plugged-in drive's drive.db3 changed. Caller holds _mUsbProcess.
    void RefreshOtpDrivesIfChanged();
    void RemoveNonAvailVolumes(bool preventMultiAccess = false);
	json11::Json CopyEnginesToUSBImpl(const std::set<std::string> &selected_drives);
	dtkapi::Task MergeSyncEngineStatus(const std::string &serial, USBProcess &usb_process);
	json11::Json GetApiStandardStatus(const std::vector<std::string> &task_filter = {});
	void CleanupDrive();
	void NetWorkCallback(bool isConnected);

public:
	void InitProcess(bool no_ui = false);

private:
    /**
	 * @brief Fallback to fail state and remove the item if needed
	 * @param content The content set for notification
	 * @param remove_item The item to be removed, can be a file or a directory.
	 */
	void UpgradeFallback(const std::string& content, std::string_view remove_item = std::string_view());
	void DownloadMddUpgradePackage(const std::string &serial, json11::Json enroll_info);
	bool CopyMddUpgradePackageToDrive(const std::string& serial);
	void BeginMddUpgradePackageCopy(const std::string& serial);
	void EndMddUpgradePackageCopy(const std::string& serial);
    json11::Json::array GetAllUSBInfo(const std::string& queryStatus);

	bool IsMDDriveImpl(const std::string &vendor, const std::string &serial);
};

namespace global {
	inline FlashManager &FlashManagerI()
	{
		static FlashManager instance;
		return instance;
	}
}
