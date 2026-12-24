#pragma once

#include <optional>
#include <set>
#include <vector>
#include "IProcess.h"
#include "curl/curl.h"
#include "HCurl.h"
#include "MDDrivePhysicalDisk.h"
#include <string>
#include <atomic>
#include <mutex>
#include <filesystem>
#include <functional>
#include <utility>
#include "../../xplat/3rdparty/json11/json11.hpp"
#include "../../xplat/mdd/slots/ConfigSlots.h"
#include "EzCurl.h"
#include "HeartbeatLoop.h"
#include "CmUpgradeLogic.h"
#include "CmUpdatePreferenceLogic.h"
#include "CmSlotUrls.h"
#include "CmSlotLogic.h"
#include "CmSlotTypes.h"
#include "EnrollAttemptLogic.h"
#include "EnrollPlanLogic.h"
#include "DriveFilesBackup.h"
#define APIKEY_OCM7 "api_key"
#define APIKEY_OCM8 "api-key"

struct CurlResponse {
	json11::Json jsonRes;
	Curl::httpRequest httpRes;
	/* FD-6681: the body parsed as JSON. When it did not (an empty body, a proxy's HTML page), jsonRes is not null but the
	 * curl layer's own error object ({"infect_error": ...}), so a caller asking what CM answered has to look here. */
	bool bodyIsJson = false;
};

namespace FusionUtils {
	std::string getMsg(uint16_t httpCode, std::pair<int, std::string> errorPair = { -1, {} });
	/* FD-6681: CM's error body, as "Common responses" (Confluence MF) defines it: `error` is a numeric code (400001 and so
	 * on) and the text is `desc`; an older CM puts the text in `message`, and its old 401 sends `{"error": "Unauthorized"}`,
	 * text in `error` itself. Read only from a body that parsed as a JSON object -- one that did not holds the curl layer's
	 * error object, not CM's words. As mdd-drive-smc's CMEnrollService::CmBodyReason. */
	struct CmError {
		int code = 0;        // `error` when it is a number; 0 when CM sent none
		std::string desc;    // `desc`, else `message`
		std::string legacy;  // `error` when it is text (the old 401)
		// For a log line: "400001: Data validation ...", the text alone, or empty.
		std::string Describe() const;
	};
	CmError ReadCmError(const CurlResponse &res);
	// FD-8185: the same, from a body already parsed -- for a call made on its own curl handle rather than through PerformCurlRequest.
	CmError ReadCmError(const json11::Json &body);
	// FD-6681: the pair getMsg takes: CM's code (0 for an older CM that only sent `message`, -1 when there is no text) and desc.
	std::pair<int, std::string> CmErrorPair(const CurlResponse &res);
	// FD-6681: one readable reason for a failed CM call, as smc's CmErrorMessage: the transport error when the server was not
	// reached, else getMsg for CM's answer.
	std::string CmErrorMessage(const CurlResponse &res);
	/* FD-8032: the first vPack whose empty `vault_servers` can be believed. Earlier ones seed the key
	 * with `[]` and PUT the whole profile back on any save, so their `[]` means "never touched",
	 * not "remove every MFT server". */
	constexpr const char *kMinVpackVersionForEmptyVaultServers = "4.4.10";
	// FD-8032: true when CM's `vault_servers` should be written to the drive. See the definition.
	bool AcceptVaultServersFromCm(const json11::Json &vault_servers, const std::string &vpack_version_header);
} // namespace FusionUtils

class ProcessReport {
private:
	MDDrivePhysicalDisk _usb;
	std::string _dos_drive;

	/* FD-4046 | Send report to myopswat */
	/* the attribute read from settings.json & configuration.json */
	std::string _url;
	std::string _givenUrl;
	std::string _mddVersion;
	std::string _workingRegCode; // regCode on OCM7 or apiKey on OCM8
	std::string _apiKey; // "api_key" on OCM7 or "api-key" on OCM8
	std::string _cmVersion;

	double _total_rpt;
	double _processed_rpt;
	double _send_rpt_progress;
	std::string _deployment_id;

	std::string _error;
	json11::Json::array _send_failed_rpt;
	std::set<std::string> _baseline_reports;

	std::atomic<bool> _finish;
	// Dedicated cancel signal for report sending, separate from _finish (which tracks "send
	// finished" status). Set by StopSendReport, cleared at the start of each send.
	std::atomic<bool> _stopSendReport{ false };
	// FD-8596 (Copilot review): held for the whole of SendReport; see HoldReports.
	std::timed_mutex _mReportRun;

	std::optional<std::pair<bool, std::string>> _enrolled = std::nullopt;
	std::mutex _mtx;

	std::atomic<bool> _isBeating = false;
	std::thread _beatThread;
	std::mutex _mBeatThread;
	// FD-8142: what stops the heartbeat. The thread only reads it; Start resets it and Stop requests it.
	heartbeat::StopSignal _beatStop;
	// FD-6681: the wait between beats; see SetHeartbeatInterval. Read by the heartbeat thread, set before it starts.
	std::chrono::milliseconds _beatInterval = heartbeat::kInterval;
	// FD-8478: the rows of xplat's config slot table this drive syncs.
	std::vector<mdd::slots::ConfigSlotRow> _configSlots = mdd::slots::ConfigSlotTable();

	bool _cancel_extract = false;
	std::filesystem::path _extracted_vpack_dir;
	std::string _extracted_vpack_key; // FD-8142: which package (version, path, size, time) _extracted_vpack_dir was unpacked from

public:
	/* FD-8835: IsCmReachable's probe for `url`, trusting the certificate in `driveCertDir` (DriveCertDir), each of its two
	 * requests given `timeoutSec`; `logTag` starts each line it logs (LogTag). My OPSWAT Integration asks it of a drive's CM.
	 * `lastCurlCode`, when given, takes the curl code of the last request that failed (0: it got no HTTP answer either). */
	static bool ProbeCmReachable(const std::string &url, const std::string &driveCertDir, uint32_t timeoutSec,
			const std::string &logTag, std::string &reason, int *lastCurlCode = nullptr);
	static std::string HttpOnlyAddress(const std::string &url, int httpsCurlCode, uint32_t timeoutSec, const std::string &logTag);
	enum class CheckEnroll_t {
		Online,
		Cached
	};

public:
	ProcessReport();
	~ProcessReport();

	// FD-6683: `cancel`, when set mid-enrollment (e.g. drive ejected), makes the
	// enrollment loop abort at the next safe point and return a "drive removed" error.
	json11::Json EnrollDrive(const json11::Json &error, const std::atomic<bool>* cancel = nullptr);

	// FD-8142: what ReconnectAfterUpgrade did.
	struct ReconnectResult {
		enum class Outcome {
			NotNeeded,   // not upgraded, or no evidence that it was: nothing was sent
			Reconnected, // CM held an older version; settings, hash list and vPack were published again
			Failed,      // CM held an older version and the publish did not complete; CM's entry stays, and the publish is retried (see cm_upgrade::MarkPending)
		};
		Outcome outcome = Outcome::NotNeeded;
		std::string detail; // why, for the log
	};
	/* FD-8142: for a drive that is already enrolled, runs the same publish an enrollment does (settings,
	 * Skip by Hash list, In-Session settings, vPack) when Central Management positively holds an OLDER
	 * version than the drive -- which is what is left behind after the drive was flashed or upgraded.
	 * CM's record comes from device-info on a CM that has it, else from GET .../1/config (the X-Vpack-Version
	 * header, then general.version in the body).
	 * Does nothing when the versions match or cannot be compared (see cm_upgrade::JudgeRecordedVersion).
	 * Unlike EnrollDrive it never detaches the drive from CM when the publish fails, and it leaves the
	 * heartbeat to its caller: it stops it while the publish runs and does not start it again. */
	ReconnectResult ReconnectAfterUpgrade(const std::atomic<bool>* cancel = nullptr);

	void SendReport();
	json11::Json GetProgress() const;
	json11::Json GetStandardStatus();
	void SetMDDrivePhysicalDisk(MDDrivePhysicalDisk usb);
	std::pair<bool, std::string> IsEnrolledCM(CheckEnroll_t type = CheckEnroll_t::Online);
	// FD-6888: pushes this drive's current license.yml to CM, but only when the
	// drive is enrolled (checked via IsEnrolledCM(Cached), same gate SendReport
	// uses) -- a no-op (returns true) otherwise. Call this after a license
	// activation succeeds, so CM's licensed_engines list reflects the drive's
	// newest license without waiting for the next full enrollment.
	// FD-6888.1: also a no-op on CM older than 10.7.26080, which doesn't yet
	// serve the v2 license endpoint PushLicense posts to.
	bool PushLicenseIfEnrolled(std::string &error);
	/* FD-8596: the operator removes this drive from Central Management in the Toolkit. CM is told first (detach, retried;
	 * 404 counts as done), and only once it confirmed does the drive forget its enrollment (ForgetEnrollment), so a
	 * failure changes nothing on either side. False with `error` (for the operator) when the drive has no enrollment or
	 * CM did not confirm. The caller stops the heartbeat before. `cancel` (the drive claim's, set on an eject) stops the
	 * retries and keeps every write off the drive: false with kUnpluggedMidUnenroll (Copilot review). */
	bool UnenrollFromCm(std::string &error, const std::atomic<bool> *cancel = nullptr, bool overHttp = false);
	void ResetProgress();
	void StartNewSession();
	void StartSyncSettings();
	void StopSyncSettings();
	void StopSendReport();
	/* FD-8596 (Copilot review): stops a report send in flight, waits until it has ended, and keeps the next one waiting
	 * for as long as the lock is held. The unenrollment holds it while it replaces the drive and clears its credentials,
	 * which a send running on the USBProcess pool would otherwise read at the same time. */
	std::unique_lock<std::timed_mutex> HoldReports();
	bool IsHeartbeatRunning() const;
#ifdef CREATORTEST // FD-6681: test build only; the Toolkit has no way to call this
	/* FD-6681: the wait between beats (heartbeat::kInterval, 15 s). The waits after a beat that could not reach CM
	 * scale with it, keeping their ratios. CreatorTest shortens it so a test sees several beats in a second.
	 * Takes effect for a heartbeat started after the call. */
	void SetHeartbeatInterval(std::chrono::milliseconds interval) { _beatInterval = interval; }
#endif
	// The CM version the version gates read: already probed for this CM, else probed now. Empty when the probe failed.
	std::string EffectiveCmVersion();
	std::string GetVersion(json11::Json* response = nullptr);

	/** Process native in-session JSON files under reports/in_session_scan to .json.gz and .txt. */
	void ProcessInSessionScanJsonFiles();

	void ProcessDeviceInfoJsonFiles();

private:
	static bool ShouldIncludePdfTxt(const std::string &CMVersion);

	// FD-8185: what POSTing one action log entry came to.
	enum class ActionLogDelivery {
		Delivered,   // 201, or 200: CM has it
		Refused,     // 400, 409, or CM's own 404001: it will never be taken as it is
		NotDelivered // not reached, a 5xx, a 401, a bare 404 from a CM without the API: the same entry goes again later
	};
	// FD-8185: POST %/console/%/action-logs with one entry as the drive wrote it, on its own curl handle, bounded by a
	// timeout and cut short by StopSendReport; see FusionActionLogs.cpp.
	ActionLogDelivery PostActionLog(const json11::Json &entry);
	/* FD-8185: forwards the restore action log outbox (<drive>\reports\action_logs\<action_id>.json) to CM, oldest first,
	 * on a thread of its own beside SendReport's report uploads; FusionActionLogs.cpp says what leaves the drive and what waits. */
	void SendPendingActionLogs();

	// FD-7092: uploads every .gz report found under 'dir' (recursively), skipping any path for
	// which 'shouldSkip' returns true. 'onProgress' is invoked after each successful (sub-)upload;
	// 'onFailure' is invoked once per report that failed to upload, without counting it as
	// progress. Both may be null. Used by SendReport (device-info-first, then the rest), so
	// device-info summaries are always synced before any other report type. Sets 'stopped'
	// and returns early (without throwing) on a stop signal, so a caller sequencing multiple
	// passes knows not to start another; may throw std::runtime_error if connectivity is lost.
	void UploadReportsIn(const std::filesystem::path &dir,
	                     const std::function<bool(const std::filesystem::path &)> &shouldSkip,
	                     const std::function<void(const std::string &)> &onProgress,
	                     const std::function<void(const std::string &)> &onFailure,
	                     bool &stopped);

	// Uploads one .gz report and its .txt/.pdf companions to CM.
	// Returns empty string on success; error message if the primary .gz upload failed.
	// on_progress is called with the file path after each successful upload (primary + companions).
	// Companion failures are non-fatal (logged only).
	std::string UploadGzAndCompanions(const std::string &rel_str,
	                                  const std::filesystem::path &gz_path,
	                                  const std::filesystem::path &reports_dir,
	                                  const std::function<void(const std::string &)> &on_progress);

	/* Whether CM already holds a report's txt or pdf. FD-6681: asked by the PARENT report (the .json.gz) and the type, the way
	 * UploadReportFile files it; asked by the companion's own name, CM answered 404 every time and every sync sent them again. */
	bool IsReportFileExist(const std::string &parentReportId, const std::string &type) const;
	// Checks whether a scan report already exists on the server.
	// Returns { true, "" }  if the report already exists (no upload needed),
	//         { false, "" } if it does not exist yet (caller should upload it),
	//         { false, msg } if the check failed or the server reported an error.
	std::pair<bool, std::string> CheckScanReportExists(const std::string &reportId) const;
	// Uploads a scan report to the server.
	// Returns { true, "" } on success, or { false, msg } with a user-facing error on failure.
	std::pair<bool, std::string> UploadScanReport(const std::string &reportId) const;
	std::pair<bool, json11::Json> CheckDriveInstanceExist(const std::string &regCode, const std::string &url, const std::string& deployment_id);
	// Auth-independent reachability probe against CM (mirrors mdd-drive-smc's
	// CMEnrollService::IsCmReachable). Any HTTP response (even 4xx/5xx) proves the
	// server is up and network-accessible; a transport failure means it isn't. Uses
	// a short timeout so a re-check before IsEnrolledCM's heavier
	// CheckDriveInstanceExist call fails fast with a clear reason instead of
	// waiting out the full enrollment-check timeout.
	bool IsCmReachable(std::string &reason);
	int32_t UploadReportFile(const std::string &companion_file, const std::string &report_id) const;
	// Reads reports.remove_report_after_sync from settings.json (default false when absent).
	bool ShouldRemoveReportAfterSync() const;
	// Deletes every local artifact belonging to a synced report -- the .gz plus any sibling file
	// sharing its base name (e.g. .json.gz, .rpt, .pdf, .txt, .csv.zip) -- after a successful sync.
	void DeleteReportFiles(const std::filesystem::path &gz_path, const std::filesystem::path &reports_dir) const;
	void RemoveSyncedDeviceInfoSources(const std::filesystem::path &reports_dir) const;
	std::set<std::string> ReadBaselineReports() const;
	bool SendReportCheck(); // false when there is nothing to send; `_error` says why in headless mode
	unsigned int UpdateTotalReport();
	// The settings.json flags that say whether this drive is enrolled; false when they could not be written.
	bool SaveEnrollmentFlags(const std::string &deployment_id, const std::string &serial, bool enrolled);
	// FD-8023: false when a CM unenrollment could not remove the OTP database from the drive and
	// the toolkit, or could not tell whether it is still there; ApplyCentralMgmtSettings then fails so
	// the heartbeat keeps the ETag and retries. FD-8142: also false when an enrollment could not be written to it.
	bool ApplyOtpFromCm(const json11::Json &cm_settings);
	void LoadCredentials();
	// FD-7673: LoadCredentials split in two. The enrollment half is a cheap settings.json
	// read; the deployment half reaches into the drive's ext4 rootfs (read off the raw disk) and
	// costs seconds, so callers that only need to know "is this drive managed" skip it.
	void LoadEnrollmentCredentials();
	void LoadDeploymentInfo();

	uint32_t ConvertRegCode();
	void PreProcess(const std::string &url, const std::string &regCode);
	// FD-7297: `updateFromCm`, when set, is the pre-config's "Update from this Central Management server" choice
	// (cm_update_pref): its four flags replace the drive's `central_mgmt.update_from_cm` ones. nullopt leaves them alone.
	// FD-8691: which of its files it wrote (the writer logs why one failed); an enrollment is not complete unless all were.
	struct SavedFiles {
		bool configurationTried = false; // configuration.json takes the enrollment on a drive at 4.3.6 or older
		bool configuration = false;
		bool settings = false;
		bool Complete() const { return settings && (configuration || !configurationTried); }
		bool Any() const { return configuration || settings; }
	};
	[[nodiscard]] SavedFiles SaveInstance(const std::string &url, const std::string &regCode, bool auto_sync,
			const std::optional<json11::Json::object> &updateFromCm = std::nullopt);
	// FD-8691 (Copilot review): clears the enrollment from the files an incomplete SaveInstance did write. False when one of
	// them could not be cleared.
	[[nodiscard]] bool ForgetSavedEnrollment(const SavedFiles &saved);
	// A first enrollment: publish, and if that fails after CM holds the drive, detach it again (a half-made entry).
	// `cancel` (optional): set when the drive is ejected; it cuts short the pauses between detach retries (FD-8142).
	// `configSlots`: KeepCm when CM may already know the drive (an upgrade it could not read), so its slot 5 is asked first.
	bool Enroll(std::string &err, const std::atomic<bool> *cancel = nullptr,
			mdd::slots::SlotPublishCase configSlots = mdd::slots::SlotPublishCase::Enrollment);
	// A publish for a drive CM already holds: a failure part-way must not detach it.
	bool Republish(std::string &err, const std::atomic<bool> *cancel = nullptr);
	void SettleDrive(const char *flushFailure);
	bool PublishToCm(std::string &err, bool &registered, const std::atomic<bool> *cancel, mdd::slots::SlotPublishCase configSlots);
	// Appends to `err` when the detach itself failed, so the operator learns CM may still hold the entry. True once CM
	// confirmed it no longer holds the drive.
	bool RollBackEnrollment(std::string &err, const std::atomic<bool> *cancel);
	// FD-8142: CM's own record of this drive (GET .../device-info), asked in one place (ReadCmRecord), for
	// PlanEnrollment and ReconnectAfterUpgrade. `version` is empty unless the answer was a 200.
	struct DeviceInfo {
		long httpCode = 0;
		std::string version;
		bool missing = false; // FD-6681: CM's 404 (cm_slot_logic::IsMissingOnCm) -- a reason to ask SettingsSlotSaysRemoved
	};
	DeviceInfo FetchDeviceInfo();
	// FD-6681: GET .../1/config, and whether CM answered that it holds no record of the drive (cm_slot_logic::IsRemovedFromCm).
	bool SettingsSlotSaysRemoved();
	// FD-8596: SettingsSlotSaysRemoved on cm_slot_logic::kRemovalBeats checks in a row, a second apart, as the heartbeat confirms it.
	bool CmConfirmsDriveRemoved();
	// GET of a slot's config, for any slot (slot 1 is `cm_slot::Slot::Settings`).
	cm_slot::Reply FetchConfigSlot(cm_slot::Slot slot);
	// FD-8142: a slot's config URL and its postback URL (see CmSlotUrls.h), and the headers every slot call sends.
	std::string ConfigUrl(cm_slot::Slot slot) const;
	std::string PostbackUrl(cm_slot::Slot slot) const;
	Curl::headers_t BaseHeaders(const char *accept = "application/json") const;
	Curl::headers_t ReadHeaders() const;                              // GET and HEAD
	Curl::headers_t WriteHeaders(const char *accept = "application/json") const; // the enrollment PUT
	Curl::headers_t PostbackHeaders() const;
	/* The device type CM is told in WriteHeaders' `type` (FD-3898), and the family slot 1 carries for the vPack
	 * (FD-8600, CmDeviceFamily.h): one answer, so the two cannot disagree. */
	std::string CmDeviceType() const;
	// FD-7983: HEAD of a slot's config, the one routine every slot's poll goes through.
	cm_slot::Reply ProbeConfigSlot(cm_slot::Slot slot);

	/* FD-7920: slot 2 -- the Skip by Hash list. Two independent gates, because CM applies two.
	 * The server must be new enough to serve the slot at all, and the *drive* must be new enough
	 * for CM to accept a write to it: CM matches the `version` header against its own floor and
	 * answers 400001 "config path is not supported by this device version" below it. */
	static constexpr const char *kMinCmVersionForHashList = "10.7.26092";
	// FD-8142: device-info (a CM's own record of a drive and its version) arrived in this CM version (MDF-14278). An
	// older CM answers the same questions through GET .../1/config instead.
	static constexpr const char *kMinCmVersionForDeviceInfo = cm_enroll::kMinCmVersionForDeviceInfo;

	// The first drive that acknowledges a config to CM (see ShouldPostback).
	static constexpr const char *kMinDriveVersionForPostback = "4.4.5";

	static constexpr const char *kMinDriveVersionForHashList = "4.4.10";
	static bool IsHashListSlotSupported(const std::string &cmVersion, const std::string &driveVersion);

	// CM's file store (`fusion-files`). The list travels as a file; slot 2 carries a reference.
	std::string FileApiRoot() const;
	// `http_status`, when given, receives CM's status -- 0 for a transport failure. The caller
	// needs it to tell "this owner is full" from "this credential is wrong".
	bool UploadCmFile(const std::string &content, std::string &file_id, std::string &error, long *http_status = nullptr);
	// `status_out`, when given, receives CM's status (0 when none came): a 404 means the file is gone, which slot 2 reads as "missing" (FD-5895).
	bool DownloadCmFile(const std::string &file_id, json11::Json &content, std::string &error, long *status_out = nullptr);
	// FD-8637: the body as served, for a file store entry that is not JSON (slot 6's signing key).
	bool DownloadCmFileBytes(const std::string &file_id, std::string &bytes, std::string &error, long *status_out = nullptr);
	bool ListCmFileIds(std::vector<std::string> &ids);
	bool DeleteCmFile(const std::string &file_id);
	void PruneCmFiles(const std::string &keep_file_id);
	// The file id slot 2 names right now, read without downloading it. False means CM could not be
	// asked, which is NOT the same as an empty id -- see the definition.
	bool LiveHashListFileId(std::string &file_id);

	/* What the heartbeat remembers about ONE slot between beats. In memory only: a restarted heartbeat fetches once and settles again
	 * from there. The slots move independently of each other, which is why each has its own. */
	struct SlotState {
		cm_slot::Identity applied; // the ETag and the vPack generation of the config now on the drive (FD-7708, FD-7983)
		std::string fileId;        // slot 2 only: the file its rows came from (FD-7920)
		// FD-5895: what is being said about a problem that repeats every beat (a failed read, or a slot missing on CM), so it
		// is logged once, and its recovery once.
		cm_slot_logic::RecurringProblem problem;
		// FD-8180: the X-Vpack-Version this slot's probe named on the last beat, for cm_slot::VpackMoved. Empty until it names one.
		std::string seenVpack;
		// FD-8180: a slot's vPack moved, so this slot is synced as changed until a sync of it commits. Kept across beats, so a
		// forced sync that fails is forced again rather than lost to an ETag that still matches.
		bool vpackForced = false;
	};
	/* What one slot-2 read found.
	 *   Failed        CM's answer could not be read; `error` says why. Nothing is to be applied.
	 *   Missing       FD-5895: CM says the slot is missing (HEAD 404, GET 404, or the file it names 404); `missingReason` says which.
	 *   Unchanged     CM still serves what was applied.
	 *   IdentityMoved FD-7983: the slot moved but names the file the drive already holds, so no rows were downloaded. Mirroring an
	 *                 empty `rows` here would delete the drive's own list, which is why this is not a Read with no rows.
	 *   Read          `rows` is the list CM serves (possibly empty). */
	struct HashListRead {
		// FD-8180: NoList -- CM serves slot 2's default reference (cm_slot_logic::IsNoListReference): it holds no list.
		enum class Status { Failed, Missing, Unchanged, IdentityMoved, Read, NoList };
		Status status{ Status::Failed };
		std::string error;
		std::string missingReason;
		std::string fileId;
		json11::Json::array rows;
		// Slot 2's identity, judged by cm_slot::Changed: CM sends both headers on this slot as it does on slot 1's, so the
		// list is judged changed by the same rule the profile is.
		cm_slot::Identity identity;
		json11::Json body; // FD-8486: NoList only, the slot body as CM served it, acknowledged verbatim
	};
	HashListRead GetHashList(const SlotState &applied);
	// FD-8180: the read on a probe already made. `vpack_moved`: a slot's vPack moved this beat, so slot 2 is read as changed.
	HashListRead GetHashList(const SlotState &applied, const cm_slot::Reply &head, bool vpack_moved);
	// `empty_list`: publish a list with no rows without reading the drive (FD-8142: a drive with no database at enrollment).
	bool UploadHashListFile(json11::Json::object &reference, std::string &file_id, std::string &error, bool empty_list = false);
	bool WriteHashListReference(const std::string &url, const Curl::headers_t &headers,
			std::string &error, bool empty_list = false);
	// PUT %/console/%/2/config -- the enrollment write.
	bool PutHashList(std::string &error, bool empty_list = false);
	// PUT %/console/%/config/2/postback -- slot 2's counterpart of PostbackSettings: the drive
	// telling CM it has applied what slot 2 served. Heartbeat only.
	bool PostbackHashList(std::string &error);
	// Enrollment step: publish the drive's list. Between slot 1 and the vpack.
	bool PushHashList(std::string &error);
	// The pre-slot path, for a CM with no slot 2: the list rides inside the settings body.
	// True only when rows actually reached the drive -- the caller acknowledges on that.
	// `failed`, when given, tells a list that was named but could not be applied apart from no list at all (both return false).
	// What the pre-slot path found: NotPresent = CM named no list (nothing to apply or acknowledge); Failed = it named one the
	// drive could not take.
	enum class InlineHashList { NotPresent, Applied, Failed };
	InlineHashList ApplyInlineHashList(const json11::Json &settings);
	void AddInlineHashList(json11::Json::object &payload);
	// Heartbeat step: apply CM's file when it names one this drive has not applied, then push back.
	// FD-7983: `lastHashETag` + `lastHashVpackVersion` decide changed; `lastHashFileId` decides
	// only whether the rows behind the reference must be downloaded again.
	// FD-5895: `problem` makes a failed read, or a slot CM says is missing, one warning and one recovery line instead of one per beat.
	void SyncHashList(SlotState &state, const cm_slot::Reply &head);
	// FD-8486: SyncHashList's answer to the default reference -- CM's empty list, on any profile.
	void SyncNoListReference(SlotState &state, const HashListRead &read);
	// FD-7708: what one config poll found.
	struct CmConfigPoll {
		int httpCode{ 0 };            // the HEAD's code, or the GET's once the body was fetched
		bool usable{ false };         // CM gave an actionable answer
		json11::Json changedSettings; // the new config; null unless the poll reports a change
		// CM's config identity: the ETag is the HEAD's, to be cached once the config is applied; the vPack version is set only when
		// the body was fetched (GET only), and stands the drive's own version in for a CM that sent none.
		cm_slot::Identity identity;
		// FD-8032: the same header exactly as CM sent it -- empty when absent, where `identity.vpackVersion`
		// stands the drive's own version in. ApplyCentralMgmtSettings needs to tell the two apart.
		std::string vpackVersionHeader;
		std::string error;            // set only when !usable
	};
	// FD-7708: HEAD first, GET only when CM's ETag moved, for any slot. True means changedSettings holds a config.
	// FD-8180: `head` is the beat's probe of the slot; `vpack_moved` (a slot's vPack moved this beat) fetches it however it compares.
	bool GetChangedConfigSlot(cm_slot::Slot slot, const cm_slot::Reply &head, const cm_slot::Identity &applied, bool vpack_moved,
			CmConfigPoll &poll);
	// FD-7920: POST %/console/%/detach -- tell CM to forget this drive. Used to roll back an
	// enrollment that failed after UploadSettings had already registered it.
	// `httpCode` gets CM's answer, 0 when none came, so a caller can tell a refused credential from a dropped connection.
	bool DetachFromCm(std::string &error, int &httpCode, int &curlResult);
	/* FD-8142: what CM records about this drive, from the best source this CM has. `recordedVersion` is device-info's
	 * version on a CM that has it (10.7.26062 and newer); on an older one it is the X-Vpack-Version header of
	 * GET .../1/config, else general.version in its body. Empty when CM said nothing usable. */
	struct CmRecord {
		std::string cmVersion;
		bool deviceInfoSupported = false;
		long deviceInfoHttpCode = 0; // 0 when device-info was not asked
		std::string recordedVersion;
		const char *source = "";
	};
	CmRecord ReadCmRecord(const cm_slot::Reply &cm);
	// FD-8142: first enrollment, upgrade or keep CM's settings (see EnrollPlanLogic.h). Replaces IsFirstTimeOrUpgrade,
	// which applied CM's settings from inside the question; this only asks.
	cm_enroll::Plan PlanEnrollment(const cm_slot::Reply &cm);
	// FD-8142: the drive's files that bringing CM's slots down can change: what drive_files::Backup keeps.
	std::vector<std::filesystem::path> FilesChangedBySyncDown() const;
	/* FD-8142: brings CM's settings (slot 1, with the OTP slot), Skip by Hash list (slot 2 or the inline copy) and
	 * In-Session settings (slot 4) down onto the drive, as the heartbeat does but WITHOUT acknowledging them to
	 * CM: the Enroll that follows uploads. `cm` is what GET .../1/config answered. False, with
	 * `error`, when slot 1 or the list could not be written, or slot 4 or (FD-8180) slot 3 could not be read. Slot 3 is
	 * read and nothing of it is written: only whether CM holds it (MissingSlots::kiosk). */
	// FD-5895: which slots above 1 CM said were missing while they were brought down (and so were applied as empty).
	struct MissingSlots {
		bool hashList{ false };
		bool kiosk{ false }; // FD-8180
		bool inSession{ false };
		std::vector<mdd::slots::ConfigSlotRow> configSlots; // FD-8478: the slot table's rows CM does not hold
	};
	/* FD-7297: `chosenUpdateFromCm`, when set, is the operator's pre-config choice, and it is what slot 1 lands with in place of
	 * CM's `central_mgmt.update_from_cm` (cm_update_pref::WithChoice): the publish that follows then carries it up to CM rather
	 * than CM's old value coming down over it. nullopt -- a plug-time republish -- applies slot 1 as CM serves it. */
	bool SyncDownFromCm(const cm_slot::Reply &cm, MissingSlots &missing, std::string &error,
			const std::optional<json11::Json::object> &chosenUpdateFromCm = std::nullopt);
	/* FD-8142: FirstTime goes straight to Enroll. Upgrade backs the drive's files up, brings CM's slots down, then
	 * Enroll; if the Enroll fails the files are put back and the caches reloaded. CM already holds an upgraded
	 * drive, so its entry is kept on failure, which a first enrollment's is not. FD-7297: `chosenUpdateFromCm` goes to
	 * SyncDownFromCm. */
	bool EnrollWithPlan(cm_enroll::Plan plan, const cm_slot::Reply &cm, std::string &err,
			const std::atomic<bool> *cancel = nullptr,
			const std::optional<json11::Json::object> &chosenUpdateFromCm = std::nullopt);
	// FD-8142: what EnrollDrive was asked to enroll, and how one candidate address went (see EnrollAttemptLogic.h).
	struct EnrollRequest {
		std::string regCode;
		bool autoSyncReport = false;
		// FD-7297: the pre-config's "Update from this Central Management server" choice; nullopt when the request named none.
		std::optional<json11::Json::object> updateFromCm;
		const std::atomic<bool> *cancel = nullptr; // drive ejected mid-enrollment; may be null
	};
	struct EnrollAttemptResult {
		bool ok = false;
		cm_enroll::FailStage stage = cm_enroll::FailStage::None;
		std::string recordedError; // what UserHostFailure may keep
		std::string lastError;     // the running error EnrollDrive falls back to
		long long modifiedDate = 0;
	};
	// One candidate address, start to finish: probe, reg-code conversion, read CM, plan and enroll; on success also
	// saves the instance and pushes the license.
	EnrollAttemptResult TryEnrollAt(const std::string &candidateUrl, const EnrollRequest &request);
	void CleanUpExtractedVpack();
	std::filesystem::path ExtractVpackFromDeb();
	CurlResponse UploadVpackManifest();
	bool UploadSettings(std::string &error);
	// FD-8006: UploadSettings' PUT for any slot. `version`, when not empty, replaces the drive's own in the
	// `version` header (FD-8600.1: RepairCmProfile writes CM's own profile back under CM's own version).
	bool PutConfigSlot(cm_slot::Slot slot, const json11::Json::object &payload, std::string &error, const std::string &version = {});
	// FD-8222 / FD-8233 / FD-8600: on a re-enrollment that keeps CM's settings, correct CM's own profile -- the
	// Smart Scan engine list when missing, the measured device type, the device family. See CmProfileRepair.h.
	// No-op when nothing is out of date. Never fails the enrollment.
	void RepairCmProfile(const cm_slot::Reply &cm);
	// POSTs a JSON body built from <dos_drive>:\license\license.yml to CM's
	// /mdd/integration/license endpoint. Returns true on 2xx, false otherwise
	// (with `error` populated for the caller to surface).
	bool PushLicense(std::string &error);
	// FD-8645: `cancel` (the enrollment's, may be null) also ends the vPack batch and its resends.
	bool UploadLoadVpackWrapper(std::string &err, const std::atomic<bool> *cancel);
	std::vector<CurlResponse> UploadVpack(const std::atomic<bool> *cancel);
	// FD-8645: the enrollment cancelled, the Toolkit closing or the drive ejected: what ends a vPack batch.
	bool VpackUploadStopped(const std::atomic<bool> *cancel) const;
	// FD-7708: false when the config could not be committed to the drive.
	// FD-8032: `vpackVersionHeader` is CM's X-Vpack-Version as sent, empty when CM sent none.
	bool ApplyCentralMgmtSettings(const json11::Json &cm_settings, const std::string &vpackVersionHeader);
	/* FD-6681: how a beat learns that CM no longer holds the drive. A CM with device-info is asked there, before slot 1; an
	 * older one through slot 1 itself (HEAD 404, then GET). While CM's version is unknown neither is asked: which one
	 * speaks for the drive depends on it, and a wrong guess would forget an enrollment CM still holds. */
	enum class RemovalCheck { None, DeviceInfo, SettingsSlot };
	enum class BeatOutcome { Synced, Unreachable, RemovedFromCm };
	// One settings beat: poll slot 1, apply, postback. Unreachable means CM could not be reached and the heartbeat backs
	// off; RemovedFromCm (only with RemovalCheck::SettingsSlot) that the drive is gone from CM. See the definition for why
	// `state` is the caller's. `inline_applied` reports that this beat took the list from the settings body, which means
	// slot 2 must not also be read -- and has already been acknowledged here.
	// FD-8180: `head` is the beat's probe of the slot, and `state.vpackForced` syncs it as changed; so for the other Sync* below.
	BeatOutcome SyncSettings(SlotState &state, const cm_slot::Reply &head, bool hash_list_supported, RemovalCheck removal,
			bool &inline_applied);
	// FD-6681: empties the drive's enrollment after CM said it no longer holds the drive; see the definition.
	// FD-8596: false when the drive could not be written (logged); the cached verdict is "not managed" either way.
	bool ForgetEnrollment();
	void StartHeartbeat();
	bool PostbackSettings();
	// The settings.json profile as CM is given it: what UploadSettings PUTs and PostbackSettings posts back.
	json11::Json::object BuildSettingsPayload();
	// FD-6681: "[<serial>]", what driveLog (FusionInternal.h) puts first on each line, so the logs of drives plugged in together
	// tell themselves apart.
	std::string LogTag() const;
	// FD-8419: this drive's <ntfs>\certificates, where MD Drive keeps the server certificates it accepted; empty when the drive
	// has no NTFS letter. Handed to every Central Management request so a self-signed one verifies -- THIS drive's only.
	std::string DriveCertDir() const;
	// The gate every postback goes through; `cmVpack` is the generation of the body just applied. Logs its decision for `slot`.
	bool ShouldPostback(cm_slot::Slot slot, const std::string &cmVpack) const;
	// FD-8006: PostbackSettings' PUT for any slot.
	bool PostbackConfigSlot(cm_slot::Slot slot, const json11::Json::object &payload);

	/* FD-8006: slot 4 -- the In-Session Scan settings, <drive>\tools\CTR\config\operator_settings.json.
	 * Synced exactly as slot 1 syncs settings.json; only the slot and the file differ. */
	// The vpack tab that writes slot 4 (FD-8005) ships with MDD 4.4.10, so older drives never sync it.
	static constexpr const char *kMinDriveVersionForInSessionSettings = "4.4.10";
	// FD-8142: slot 4 is gated like slot 2 -- the drive's version AND a CM new enough to serve the slot (kMinCmVersionForHashList),
	// both for what goes up and for what comes down. An unknown CM version is not "new enough".
	static bool IsInSessionSettingsSupported(const std::string &cmVersion, const std::string &driveVersion);
	/* FD-8180: false (with `err`) only when CM refused the slot, which fails the enrollment as slots 1 and 2 do. A slot
	 * skipped for a reason (CM or drive too old, a file that cannot be read) is true: there was nothing to publish. */
	bool UploadInSessionSettings(std::string &err);
	bool ApplyInSessionSettings(const json11::Json &cm_settings);
	void SyncInSessionSettings(SlotState &state, const cm_slot::Reply &head);
	// What the drive publishes on slot 4; false = nothing (the file is there and cannot be read).
	bool InSessionPayloadToPublish(json11::Json::object &payload, const char *caller);
	bool PostbackInSessionSettings();

	/* FD-8180: slot 3 -- the kiosk and wifi settings. Nothing on the drive reads them, so nothing is ever written onto the
	 * drive. An enrollment publishes the default (cm_slot::SlotDefaultFrom) only when CM holds nothing there (GET 404),
	 * so a value CM holds, one an administrator set, is never replaced; the heartbeat polls the slot as it does slot 4 and
	 * acknowledges what CM served. CM gates slots 3 and 4 alike (APP_MULTI_PATH_MIN_VERSION, MDD 4.4.10), so slot 3
	 * takes slot 4's gate. */
	static bool IsKioskSettingsSupported(const std::string &cmVersion, const std::string &driveVersion);
	// FD-8180: slot 3's or 4's default, from <drive>\configuration\cm_default_settings.json or the compiled-in copy.
	json11::Json SlotDefaultSettings(cm_slot::Slot slot) const;
	// True when CM holds slot 3 afterwards (it already did, or the default went up) or the slot is not for this CM or
	// drive; false, with `err`, when CM's slot 3 could not be read or the default was refused.
	bool UploadKioskSettings(std::string &err);
	// The PUT alone, for a caller that already knows CM holds nothing there (MissingSlots::kiosk). Same result as above.
	bool PublishKioskDefault(std::string &err);
	void SyncKioskSettings(SlotState &state, const cm_slot::Reply &head);

	/* FD-8478: the rows of xplat's config slot table (mdd::slots; slot 5, archive passwords, is the first). Every row is
	 * synced, published and brought down the same way, by the row's gate, file and policy; nothing here names a slot. */
	bool ConfigSlotServed(const mdd::slots::ConfigSlotRow &row, const std::string &cmVersion) const;
	std::filesystem::path ConfigSlotPath(const mdd::slots::ConfigSlotRow &row) const;
	bool IsSecretSlot(cm_slot::Slot slot) const;
	// CM's body onto the drive when it is not what the drive holds; false, with `error` (never a value), when it cannot be.
	bool ApplyConfigSlot(const mdd::slots::ConfigSlotRow &row, const json11::Json &cmBody, std::string &error);
	/* FD-8637: slot 6 names a key in CM's file store rather than carrying it. The drive must hold the key itself, or a
	 * drive that boots without CM cannot sign, so false fails the apply and with it the enrollment. Removes an installed
	 * key when the body names none. `error` never carries the body or a value from it. */
	bool InstallForensicSigningKey(const json11::Json &cmBody, std::string &error);
	std::filesystem::path ForensicSigningKeyPath() const;
	void SyncConfigSlot(const mdd::slots::ConfigSlotRow &row, SlotState &state, const cm_slot::Reply &head);
	// The drive's file (no file: the default) over CM's row; KeepCm fills only a 404. False, with `err`, when it cannot be.
	bool UploadConfigSlot(const mdd::slots::ConfigSlotRow &row, mdd::slots::SlotPublishCase when, std::string &err);
	// SyncDownFromCm for the rows: each CM holds is applied, each it does not goes into `missing`.
	bool BringDownConfigSlots(const std::string &cmVersion, const std::string &cmRecorded, MissingSlots &missing,
			std::string &error);
};
