#pragma once
#include <string>
#include <set>
#include <condition_variable>
#include "IProcess.h"
#include "DriveAPI.h"

namespace OpswatUpdateDl {
#ifdef CREATORTEST
	// FD-6681: CreatorTest points it at a local fake; in the Toolkit it stays a constant.
	inline std::string ROOT_URL = "https://update.dl.opswat.com/";
#else
	inline const std::string ROOT_URL = "https://update.dl.opswat.com/";
#endif
}

namespace CentralManagementUpdate {
	inline std::string ROOT_URL = "https://product.my.us.opswat.com/mdd/integration/";
}

class OnlineUpdater : public IProcess
{
public:
	enum class CleanupMode {
		SYNC,
		ASYNC
	};

    enum class State {
        IDLE,
        CHECKING,
        DOWNLOADING
    };

    enum class UpdateSource
    {
        UPDATE_DL,
        CENTRAL_MGMT
    };

	enum class EngineAvailability : uint8_t {
		AVAILABLE,
		UNAVAILABLE,
		EMPTY
	};

    static UpdateSource updateSource;

public:
	OnlineUpdater();
	~OnlineUpdater();

	void DownloadLinuxEnginePackages(std::string rootUrl, json11::Json::array linuxPackages, CleanupMode cleanupMode);
	void DownloadWindowsEnginePackages(std::string rootUrl, json11::Json::array windowsPackages, CleanupMode cleanupMode);
	void DownloadEnginePackages(const std::set<std::string> &linuxEngineRegex, const std::set<std::string> &windowsEngineRegex, CleanupMode cleanupMode);

	json11::Json GetStatus() const override;
	json11::Json GetStandardStatus() const;

	std::string GetLinuxEngineFolder() const;
    std::string GetWindowsAvDatabaseFolder() const;

	// engine_id is formatted as "{name}_{version}_{platform}", eg "aegislab_1_windows",
	// "mdfsembd_1_linux". Returns "" if engineId has no '_'.
	static std::string GetEnginePlatform(const std::string &engineId);

	void FilterValidEngines(const std::string &metadescriptor, const std::set<std::string> &engineRegex, json11::Json::array &outList);
    bool IsRunning() const override;
	bool GetMetadescriptor(std::optional<std::string> engineFolder = std::nullopt, std::string* error = nullptr);
	// Payload returned by CheckEngineAvailability. `ok` is true iff HTTP 2xx.
	// `httpCode` is the raw HTTP status (0 if the request never completed —
	// e.g. transport error or malformed URL). `retryAfter` is the value of the
	// CM response header `XF-Retry-After` (empty when absent). `body` is the
	// parsed JSON response ({ "engine1": true, ... }); null Json when
	// empty/unparseable.
	// See: https://opswat.atlassian.net/wiki/spaces/MF/pages/5453676820
	struct EngineAvailabilityResult {
		bool ok = false;
		long httpCode = 0;
		std::string retryAfter;
		json11::Json body;
	};

	// GETs CM's /mdd/api/v2/updater/upgrade-software/engine/check endpoint to
	// verify whether new engine packages are available for this deployment.
	// `url` is the CM URL; only its scheme/host/port are used (any path — e.g.
	// the trailing "/mdd/integration" that Fusion's ProcessReport::_url carries
	// after enrollment — is dropped, since this endpoint lives under
	// "/mdd/api/v2").
	EngineAvailabilityResult CheckEngineAvailability(const std::string &url,
	                                                 const std::string &deploymentId,
	                                                 const std::string &regCode);
	// FD-6888.1: GETs CM's /console/version endpoint to determine the CM build the
	// drive is enrolled against, so callers can gate CM-version-dependent behavior
	// (e.g. CheckEngineAvailability, only served starting CM 10.7.26080). `url` is
	// the CM URL; only its scheme/host/port are used, same convention as
	// CheckEngineAvailability. Returns the reported version string (e.g.
	// "10.7.26080"), or "" on any transport/parse failure -- treat "" as "unknown"
	// and don't rely on the gated feature.
	std::string GetCmVersion(const std::string &url, const std::string &regCode);
	// Interprets the JSON body returned by CheckEngineAvailability
	// (`{ "engine1": true, "engine2": false, ... }`). Returns false if
	// `response` is not a JSON object, or if any entry is boolean `false`;
	// returns true otherwise. An empty object is treated as "no unavailable
	// engine reported" and bypasses the check (returns true). Individual
	// unavailable engines are logged.
	static EngineAvailability AllEnginesAvailable(const json11::Json &response);
    std::pair<bool, std::string> ShouldUpdateEngines(const std::set<std::string> &engineRegex);
	std::pair<bool, std::string> ShouldUpdateEnginesFromCM(const std::set<std::string> &engineRegex, json11::Json::object cmData);
	void Init();
	void StopDownload();
	void WaitDownload();

	State CurState() const;
	void SetState(State state);

	void SetError(const std::string &error);
	std::string GetError();

	void ClearDownloadProgress() noexcept;

	void GetShouldUpdatePackages(const std::set<std::string> &engineRegex,
							std::string_view metadescriptor_path,
							json11::Json::array &shouldDownloadPackages,
							unsigned int &outdatedCount);

private:
    // FD-6454: the zip URL is derived from the yml URL's directory + archive.url
    // (not from a hardcoded PACKAGE_URL prefix). yml_url is the URL the yml was
    // fetched from; archive_url is the value of archive.url inside that yml.
    bool DownloadFile(const std::string& yml_url, const std::string& file_name, const std::string& archive_url);
    // FD-6454: rootUrl is a snapshot taken by the caller before posting work to
    // a thread pool, so workers don't read the shared mutable update-source /
    // ROOT_URL globals that another thread may rewrite.
    bool DownloadDatabase(const std::string& rootUrl, const std::string& file);
    bool DownloadEngine(const std::string& rootUrl, const std::string& file);
	void ClearOldLinuxEngines();
	void ClearOldWindowsEngines();

private:
    mutable std::mutex _mState;
	State _state = State::IDLE;

    mutable std::mutex _mDownloadProgressData;
    std::map<std::string, double> _downloadProgressData; //zip filename: progress (%)

	std::string _engine_folder = "engines";
	std::string _endpoint_database_folder = "wins_defs";

	std::atomic_bool _stopDownload{ false };

	// Serve specifically in no-ui mode
	std::atomic<uint16_t> _downloadAmount = 0;
	std::mutex _mError;
	std::string _error;

	std::mutex _mlinux;
	std::mutex _mwindows;
};

inline OnlineUpdater::UpdateSource OnlineUpdater::updateSource = UpdateSource::UPDATE_DL;
