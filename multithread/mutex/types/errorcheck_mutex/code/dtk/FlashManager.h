#pragma once
#include <unordered_map>
#include <cstdint>
#include <map>
#include <set>
#include <mutex>
#include <atomic>
#include <condition_variable>
#include <future>
#include <memory>
#include <optional>
#include <thread>
#include <vector>
#include <boost/asio/thread_pool.hpp>
#include <boost/asio/post.hpp>
#include "DriveOperations.h"
#include "EjectLogic.h"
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
#include "CmUnenrollLogic.h"
#include "CmCertService.h"
#include <type_traits>
#include <filesystem>
namespace fs = std::filesystem;

class GenerateSupportPackageProcess;

#ifdef CREATORTEST
#include "SupportPackageFiles.h"
/* FD-8863: CreatorTest only: one drive's support package run as GenerateSupportPackage starts it (7-Zip, the drive's ext4
 * files deflated into the zip, the copy onto `destination`), without the route's FAT32 letter lookup (PowerShell). `on_start`
 * is handed a function that stops the run (the Cancel route's Stop), callable from any thread. The drive's status (GET
 * progress's entry) once the run has ended. FD-8863.1: with `package_files`, this PC's files are added after the ext4 ones.
 * FD-8863.3: `after_done` runs once the run has ended, before the status is read `status_reads` times (the last is
 * returned), so a test can change the world between the failure and the UI's polls. FD-8938: `cleanup_paths_on_success` as
 * GenerateSupportPackage gives it (the drive's smc_diagnostics.tar.gz), removed once the package holds it whole.
 * FD-9084: `before_hash` runs on the worker right before the staged package is opened and hashed (the zip's path, and a
 * function that stops the run), so a test can hold, replace or stop at that point every time. */
json11::Json CreatorTestRunSupportPackage(const json11::Json::object &usb_info, const std::string &destination,
	const std::vector<std::string> &to_copy, const std::vector<std::string> &ext4_excluded_dirs,
	std::function<void(std::function<void()> stop)> on_start = nullptr,
	std::optional<support_package::PackageFileSources> package_files = std::nullopt,
	std::function<void()> after_done = nullptr, int status_reads = 1,
	std::vector<std::string> cleanup_paths_on_success = {},
	std::function<void(const fs::path &staged, std::function<void()> stop)> before_hash = nullptr);
/* FD-8939: CreatorTest only: the route's check of the drive's NTFS letter. A refused drive's status (GET progress's
 * entry), or null when the drive would be generated. */
json11::Json CreatorTestRefuseSupportPackage(const json11::Json::object &usb_info);
#endif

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
	// FD-8765: GET /host/services, the Windows services this PC must change before drives can be listed and created.
	bool GetHostServices(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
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
	/* FD-8540: set at startup by a QA build started with --no-launch-ui / --api-port, so a toolkit update relaunches
	   the new Toolkit with the same arguments (launch_mode::RelaunchArguments). Empty otherwise. */
	void SetRelaunchArguments(std::vector<std::string> args) { m_relaunchArguments = std::move(args); }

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
	// FD-8596: POST /cm/unenroll -- takes a drive out of My OPSWAT Central Management; see the definition.
	bool UnenrollCm(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	// FD-8596: POST /otp/verify -- checks a Security Code against a drive's OTP lock and changes nothing; see the definition.
	bool VerifyOtp(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	// FD-8835: POST /cm/reachability starts a check of whether a drive's CM answers, GET /cm/reachability reads them all; see
	// the definitions.
	bool CheckCmReachability(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	bool GetCmReachability(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	/* FD-8984: the Central Management certificate dialog. POST /cm/certificate/check {url | serial} and POST /cm/certificate/trust
	 * {origin, fingerprint} each start a job on a thread of its own and answer {id}; GET ?id= reads it (checking, then the result);
	 * GET /cm/certificate/status lists the drives whose background work found a certificate problem. See the definitions. */
	bool CheckCmCertificate(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	bool GetCmCertificateCheck(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	bool TrustCmCertificate(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	bool GetCmCertificateTrust(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	bool GetCmCertificateStatus(std::shared_ptr<Response> res, std::shared_ptr<Request> req);

	bool OpenInExplorer(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	/* FD-7544: the Toolkit's own log folder, for Support. Only that one folder: neither takes a path from the request. */
	bool GetToolkitLogFolder(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	bool OpenToolkitLogFolder(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	bool GetLastConfiguredOCMInfo(std::shared_ptr<Response> res, std::shared_ptr<Request> req);

	bool GetOTPWaitTime(std::shared_ptr<Response> res, std::shared_ptr<Request> req);
	bool SetOTPWaitTime(std::shared_ptr<Response> res, std::shared_ptr<Request> req);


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

	void UpdatePhysicalDevice();
	void CopyToolkitLogToDrive(const std::string &serial);
	json11::Json::object GetEngineUpdaterStatus();
	void CheckSoftwareUpdate();
	void Initialize();
	void CheckEngineUpdate();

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
	/* FD-8540: written once in main() before the REST server starts, read when an update is applied. */
	std::vector<std::string> m_relaunchArguments;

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
	/* FD-8710: the enrollment POST /pre-config asks for, run on the thread PreConfig starts, which writes its answer. `header` is
	 * JsonHeader() as read on the REST thread. */
	bool PreConfigRun(std::shared_ptr<Response> res, std::shared_ptr<Request> req, const HttpHeader &header);
	// FD-8710: waits for the enrollment PreConfig started, and lets no other start. StopAllTasks and the destructor call it.
	void StopPreConfig();
	/* FD-8710: taken by a route that changes a drive without claiming it (flash, licence, report send, OTP enroll/unenroll, Skip
	 * by Hash), and by a route that ends this process or restarts Windows (toolkit apply, unified relaunch, restart). Returns
	 * _mPreConfig locked while no enrollment runs: none starts until the lock is released. Returns it unlocked while one runs,
	 * and the route answers 409 (kEnrollmentInProgress) and changes nothing. */
	[[nodiscard]] std::unique_lock<std::mutex> LockOutEnrollment();
	// FD-8238, FD-8710: what EjectUSB records once Windows has removed `serial`, at `at`: the /drives mark and the eject count.
	void NoteEjected(const std::string &serial, eject::RecentlyEjected::Clock::time_point at);
	// FD-8710: how many times `serial` has been ejected since the Toolkit started (_ejectsOf).
	std::uint64_t EjectsOf(const std::string &serial);
	/* FD-8691: the drive's letter looked up again from Windows, for an operation about to read and write the drive by it; the
	 * plugged drive takes it when it moved. Returns that letter; empty, the drive left as it was, when Windows does not
	 * confirm a data partition letter for it or the drive is no longer plugged. Called BEFORE the drive is claimed, never
	 * while holding a claim: it waits for _mUsbProcess, which a removal holds while it waits for the drive's claim to end. */
	[[nodiscard]] std::string FollowDriveLetter(const std::string &serial);
	/* FD-8710 (Copilot review, round 5): a plugged drive's metadata (GetUSBInfo), copied under _mUsbProcess, for a route that
	 * reads the drive by it and takes no claim. The USB refresh and an enrollment's FollowDriveLetter change that metadata under
	 * the lock (SetDosDriveForUSB), and an enrollment now runs beside the REST thread. What the route then reads from the drive
	 * runs without the lock. nullopt: the drive is not plugged. */
	std::optional<json11::Json::object> UsbInfoOf(const std::string &serial);
	// FD-8710 (Copilot review, round 5): UsbInfoOf for every plugged drive, in one pass.
	std::vector<json11::Json::object> PluggedUsbInfo();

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
	std::atomic<int> _otpLockWrites{ 0 };
	// FD-8592: drives whose log copy is done or running on this plug; a failed copy leaves it, an unplug clears it.
	// Accessed only while holding _mUsbProcess.
	std::set<std::string> _logCopiedSerials;
	// FD-8592.1: copies the Toolkit's log onto a drive, replacing the copy there (CopyToolkitLogToDrive).
	std::function<void(const std::filesystem::path &from, const std::filesystem::path &to, std::error_code &ec)> _copyToolkitLog =
		[](const std::filesystem::path &from, const std::filesystem::path &to, std::error_code &ec) {
			std::filesystem::copy_file(from, to, std::filesystem::copy_options::overwrite_existing, ec);
		};
	// FD-7544: shows a folder to the user (Utils::OpenFolderInExplorer); OpenToolkitLogFolder hands it the log folder.
	std::function<bool(const std::filesystem::path &folder, std::string &error)> _openFolderInExplorer = Utils::OpenFolderInExplorer;
	/* FD-7544: the folder the log folder routes name and open (Utils::GetToolkitLogFolder, under the shell's ProgramData).
	 * CreatorTest names its sandbox instead, so no test ever touches the machine's real folder. */
	std::function<std::filesystem::path()> _toolkitLogFolder = Utils::GetToolkitLogFolder;
	/* FD-8710: what ends this process, true once started: the PowerShell command that starts the apply script, which stops
	 * this process and relaunches the new Toolkit (ApplyToolkitUpdateInternal). */
	std::function<bool(const std::string &command)> _startApplyScript = [](const std::string &command) {
		return Utils::PowerShell(command).has_value();
	};
	/* FD-8238: drives ejected but not yet gone from _usbs_process, left out of /drives (eject::RecentlyEjected). Its
	 * own mutex: EjectUSB marks a drive while still holding its claim, and a removal can be holding _mUsbProcess while
	 * it waits for that claim. A leaf lock: nothing else is taken while it is held. */
	eject::RecentlyEjected _recentlyEjected;
	std::mutex _mRecentlyEjected;
	/* FD-8710 (Copilot review): the ejects of each drive, counted for as long as the Toolkit runs; guarded by _mRecentlyEjected.
	 * An enrollment reads its drive's count before it looks the letter up and again once it holds the claim, so an eject in
	 * between is seen however long the claim waited. _recentlyEjected cannot tell: its mark ends after kHideFor, or with the
	 * next USB refresh. */
	std::map<std::string, std::uint64_t> _ejectsOf;
	// FD-8142: declared before _workers, so it outlives every task that holds one of its scopes.
	drive_op::Registry _driveOps;
	// FD-8710: the enrollment POST /pre-config started (PreConfigRun), one at a time; none once StopPreConfig has run.
	std::mutex _mPreConfig;
	std::future<void> _preConfigRun; // guarded by _mPreConfig
	bool _preConfigRunning = false;  // guarded by _mPreConfig; false once the run's answer is written, before it is sent
	// Guarded by _mPreConfig. Set by StopPreConfig, and by a route once it has started ending this process or Windows.
	bool _preConfigStopped = false;
	/* FD-8835: whether each enrolled drive's CM answers, and the checks POST /cm/reachability started (one per drive at a time),
	 * each on a thread of its own: a check takes up to 10 s, too long for the one REST thread or the flash workers. Shutdown
	 * waits for them. _cmReach is declared first, so it outlives every check that reports into it. */
	cm_unenroll::Reachability _cmReach;
	std::mutex _mCmReachRuns;
	std::map<std::string, std::future<void>> _cmReachRuns; // guarded by _mCmReachRuns
	/* FD-8984: the checks and trusts POST /cm/certificate/* started, and the runs that start the CM work of the drives of a server
	 * whose certificate was just trusted again (RunAutoCMTasksAfterFlash each). Shutdown waits for all of them. */
	CmCertJobs _certChecks;
	CmCertJobs _certTrusts;
	std::mutex _mCertRequeue;
	std::vector<std::future<void>> _certRequeueRuns; // guarded by _mCertRequeue
	// The CM url and certificates folder of a drive; false when it is not plugged in or not managed. Reads under _mUsbProcess.
	enum class DriveCmLookup { Found, NotMounted, NotManaged };
	DriveCmLookup LookUpDriveCm(const std::string &serial, std::string &url, std::string &certDir);
	// A certificate of `origin` was trusted: the CM work of the drives enrolled to it starts again, off the calling thread.
	void RequeueCmTasksFor(const std::string &originStr);
	OnlineUpdater _engine_updater;
	std::set<std::string> _selectedDrivesSerial;
	json11::Json::object _enginesInfo; // FD-9057: REST thread only (GET /engines, GET /dashboard)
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
	// drive's settings. FD-8234: `item` asks the same of the Toolkit's own update (toolkit_update).
	cm_image::Eligibility EvaluateCmEligibility(cm_image::CmUpdateItem item = cm_image::CmUpdateItem::DriveImage);
	// FD-8234.1: what each plugged-in drive says about CM, read once so a refresh decides the image and the Toolkit from
	// the same read. A drive another CM operation holds is `busy`, not read.
	std::vector<cm_image::DriveEnrollment> ReadCmEnrollments();
	static cm_image::Eligibility EvaluateCmEligibility(const std::vector<cm_image::DriveEnrollment> &drives, cm_image::CmUpdateItem item);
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
	/** FD-8984: the latest image check, for the plain reads: whether it answered (CM's "no image" counts) and its image
	 *  source, failure and failure_kind (empty until one has run). Both guarded by _image_check_mutex. */
	std::mutex _image_check_mutex;
	bool _image_check_ok{ false };
	json11::Json::object _image_check;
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

private:
	void UpdateUsbProcess();
    // writeBackOtpDb: also copy the toolkit's OTP database copy back onto each drive. FD-8023: the OTP
    // list refresh turns that off, so a stale copy can never overwrite a drive.db3 the drive just wrote.
    void UpdateAvailUsbs(bool preventMultiAccess = false, bool writeBackOtpDb = true);
    // FD-8023: reloads the OTP list when a plugged-in drive's drive.db3 changed. Caller holds _mUsbProcess.
    void RefreshOtpDrivesIfChanged();
    void RemoveNonAvailVolumes(bool preventMultiAccess = false);
	// FD-8238: ends the hiding of drives ejected before `refreshStarted`, once a refresh has listed `drives`.
	void ForgetEjectedDrives(const json11::Json::array &drives, eject::RecentlyEjected::Clock::time_point refreshStarted);
	/* FD-8592: a copy of the Toolkit's log for every plugged drive that has none on this plug yet. Called at start for
	 * the drives already plugged (no USB event comes for them) and after each USB event. */
	void ScheduleToolkitLogCopies();
	json11::Json CopyEnginesToUSBImpl(const std::set<std::string> &selected_drives);
	void CleanupDrive();

public:
	void InitProcess();

private:
    /**
	 * @brief Fallback to fail state and remove the item if needed
	 * @param content The content set for notification
	 * @param remove_item The item to be removed, can be a file or a directory.
	 */
	void UpgradeFallback(const std::string& content, std::string_view remove_item = std::string_view());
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
