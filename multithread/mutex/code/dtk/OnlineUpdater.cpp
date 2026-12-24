#include "precomp.h"
#include "OnlineUpdater.h"
#include "EzCurl.h"
#include "HCurl.h"
#include "utils.h"
#include "EngineManager.h"
#include "network_tools.h"
#include "NetworkMonitor.h"
#include "Fusion/Fusion.h"
#include "url.hpp"

extern json11::Json::object GetFilesystemEngineInfo();
extern std::atomic_bool g_should_keep_running;

namespace fs = std::filesystem;

namespace {
// FD-6454: resolve the current update source to its root URL. Use this once
// at the top of each download run and pass the resulting string into workers
// by value, so they never read the shared mutable globals
// (OnlineUpdater::updateSource and CentralManagementUpdate::ROOT_URL) — those
// can be rewritten by ShouldUpdateEnginesFromCM on a different thread.
std::string ResolveRootUrl(OnlineUpdater::UpdateSource source) {
    switch (source) {
        case OnlineUpdater::UpdateSource::CENTRAL_MGMT:
            return CentralManagementUpdate::ROOT_URL;
        case OnlineUpdater::UpdateSource::UPDATE_DL:
        default:
            return OpswatUpdateDl::ROOT_URL;
    }
}

// FD-6454: shared abort-on-stop progress callback. Returning false from this
// causes HCurl::Easy::progress_callback to return non-zero, which makes curl
// abort the in-flight transfer (CURLE_ABORTED_BY_CALLBACK). Use it on every
// long-running curl request inside OnlineUpdater so a StopDownload() call
// cancels active transfers within tens of ms instead of waiting for the
// transfer to finish naturally.
HCurl::Easy::ProgressFunction MakeAbortIfStoppedCallback(const std::atomic_bool& stopFlag) {
    return [&stopFlag](curl_off_t /*current*/, curl_off_t /*total*/) -> bool {
        if (!g_should_keep_running.load(std::memory_order_relaxed) || stopFlag.load())
            return false;
        return true;
    };
}

// FD-6888: builds CM's v2 engine-availability endpoint from a CM root URL.
// Only scheme/host/port survive from `cmRootUrl` -- this endpoint always
// lives at the fixed path "/mdd/api/v2/updater/upgrade-software/engine/check"
// ("mdd" being MDD's registered productPrefix), regardless of whatever path
// the caller's CM root URL carries (e.g. the "/mdd/integration" that Fusion's
// ProcessReport::_url keeps after enrollment). May throw CxxUrl::Url::parse_error
// or CxxUrl::Url::build_error if `cmRootUrl` is malformed.
// See: https://opswat.atlassian.net/wiki/spaces/MF/pages/5453676820
std::string BuildEngineAvailabilityUrl(const std::string &cmRootUrl) {
    CxxUrl::Url source(cmRootUrl);
    CxxUrl::Url endpoint;
    endpoint.scheme(source.scheme().empty() ? "https" : source.scheme());
    endpoint.host(source.host());
    if (!source.port().empty()) {
        endpoint.port(source.port());
    }
    endpoint.path("/mdd/api/v2/updater/upgrade-software/engine/check");
    return endpoint.str();
}

// FD-6888.1: builds CM's version endpoint from a CM root URL, same convention as
// BuildEngineAvailabilityUrl above -- only scheme/host/port survive from
// `cmRootUrl`. May throw CxxUrl::Url::parse_error or CxxUrl::Url::build_error if
// `cmRootUrl` is malformed.
std::string BuildCmVersionUrl(const std::string &cmRootUrl) {
    CxxUrl::Url source(cmRootUrl);
    CxxUrl::Url endpoint;
    endpoint.scheme(source.scheme().empty() ? "https" : source.scheme());
    endpoint.host(source.host());
    if (!source.port().empty()) {
        endpoint.port(source.port());
    }
    endpoint.path("/console/version");
    return endpoint.str();
}

// FD-6888: curl CURLOPT_HEADERFUNCTION callback that records every response
// header into `userdata` (a std::map<std::string, std::string>*), lowercasing
// the header name so a later lookup (e.g. "xf-retry-after") doesn't depend on
// how CM -- or an intermediate proxy -- happened to case it on the wire. Per
// curl's contract, any return value other than size*nitems aborts the
// transfer, so this always reports the full length as consumed.
size_t CaptureResponseHeader(char *buffer, size_t size, size_t nitems, void *userdata) {
    auto &headers = *reinterpret_cast<std::map<std::string, std::string> *>(userdata);
    const size_t len = size * nitems;
    std::string_view line(buffer, len);
    const auto colon = line.find(':');
    if (colon != std::string_view::npos) {
        std::string name(line.substr(0, colon));
        std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        auto value = line.substr(colon + 1);
        while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) value.remove_prefix(1);
        while (!value.empty() && (value.back() == '\r' || value.back() == '\n')) value.remove_suffix(1);
        headers[name] = std::string(value);
    }
    return len;
}

// FD-7518: downloads used to stream straight into their final filename inside
// the engine store, so EngineManager scans running concurrently (drive-status
// checks, CopyEngines) read half-written files — a truncated yml throws
// "bad conversion" and a short zip fails IsValidEnginePackage with
// "archive size mismatch". Stage every download as "<final>.part" and publish
// it with a same-directory rename (atomic on NTFS, replaces any existing copy);
// the scanners only match .yml/.zip names, so staged files are invisible.
// Publish order matters: a package's zip must be renamed into place before its
// yml, because ymls are the discovery keys the scanners iterate.
std::string StagingPath(const std::string& final_path) {
    return final_path + ".part";
}

bool PublishStagedFile(const std::string& final_path) {
    const std::string staging_path = StagingPath(final_path);
    std::error_code ec;
    fs::rename(staging_path, final_path, ec);
    if (ec) {
        logError(simple_format("Failed to publish staged download % -> %: %", staging_path, final_path, ec.message()), 0);
        fs::remove(staging_path, ec);
        return false;
    }
    return true;
}

void DiscardStagedFile(const std::string& final_path) {
    std::error_code ec;
    fs::remove(StagingPath(final_path), ec);
}

// Owns a staged download: write to stagingPath(), then call publish() once the
// content is complete and the stream is closed. Any early return discards the
// stage automatically, so failure paths can't leak a .part or publish a
// truncated file.
class StagedDownload {
public:
    explicit StagedDownload(std::string final_path) : _final_path(std::move(final_path)) {}
    ~StagedDownload() {
        if (!_published)
            DiscardStagedFile(_final_path);
    }
    StagedDownload(const StagedDownload&) = delete;
    StagedDownload& operator=(const StagedDownload&) = delete;
    const std::string& finalPath() const { return _final_path; }
    std::string stagingPath() const { return StagingPath(_final_path); }
    bool publish() {
        _published = PublishStagedFile(_final_path);
        return _published;
    }
private:
    std::string _final_path;
    bool _published = false;
};

// Leftover .part files from a crashed or aborted run would otherwise accumulate
// forever (package names are timestamped and never reused). Swept at the start
// of an update check, before any download of that cycle is in flight.
void SweepStagedLeftovers(const std::string& folder) {
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(folder, ec)) {
        std::error_code entry_ec;
        if (entry.is_regular_file(entry_ec) && entry.path().extension() == ".part") {
            fs::remove(entry.path(), entry_ec);
        }
    }
}
} // namespace
OnlineUpdater::OnlineUpdater() {}
void OnlineUpdater::Init() {
	_engine_folder = "engines";
    _endpoint_database_folder = "wins_defs";
	auto network_info = Network::GetNetworkPath();
	std::string remotePath = std::get<0>(network_info);
	std::string username = std::get<1>(network_info);
	std::string password = std::get<2>(network_info);
	/*std::string remotePath = "<redacted>";
	std::string username = "mdd";
	std::string password = "<redacted>";*/
	if (remotePath.empty() || username.empty() || password.empty()) {
		logWrite(LogLevel::error, 0, "path, username, password of remote server is empty", {});
		return;
	}
	Network::UnmapNetworkDrive(remotePath);
	if (Network::MapNetworkDrive(remotePath, username, password)) {
		_engine_folder = remotePath;
		std::cout << "Network drive mapped successfully!\n";
		logWrite(LogLevel::info, 0, "Network drive mapped successfully!", {});
		//UnmapNetworkDrive(remotePath);
	} else {
		logWrite(LogLevel::error, 0, "Could not access network share.", {});
	}
}
OnlineUpdater::State OnlineUpdater::CurState() const {
	std::lock_guard lg(_mState);
    return _state;
}
void OnlineUpdater::SetError(const std::string &error) {
	std::lock_guard lg(_mError);
	_error = error;
}
std::string OnlineUpdater::GetError() {
	std::lock_guard lg(_mError);
	return _error;
}
void OnlineUpdater::StopDownload() {
	_stopDownload.store(true);
}
void OnlineUpdater::WaitDownload() {
	std::scoped_lock lock(_mwindows, _mlinux);
}
void OnlineUpdater::SetState(State state) {
	std::lock_guard lg(_mState);
	_state = state;
}
OnlineUpdater::~OnlineUpdater() {
	/*std::string remotePath = "<redacted>";
	UnmapNetworkDrive(remotePath);*/
	StopDownload();
}
std::string OnlineUpdater::GetEnginePlatform(const std::string &engineId) {
	auto pos = engineId.rfind('_');
	if (pos == std::string::npos) {
		return {};
	}
	return engineId.substr(pos + 1);
}
void OnlineUpdater::FilterValidEngines(const std::string &metadescriptor, const std::set<std::string> &engineRegex, json11::Json::array &outEngines) {
	YAML::Node root = YAML::LoadFile(metadescriptor);
	std::vector<YAML::Node> yml_matchEngines;
	json11::Json::array matchEngines;

	auto removeNonDigit = [](std::string text) -> int {
		text.erase(std::remove_if(text.begin(), text.end(), [](unsigned char c) { return !std::isdigit(c); }),
				text.end());
		return stoi(text);
	};

	for (const auto &ele : root) {
		auto iter = std::find_if(engineRegex.cbegin(), engineRegex.cend(), [&ele](const auto &engine) {
			std::regex pattern(engine);
			return std::regex_search(ele["engine_id"].as<std::string>(), pattern);
		});
		if (iter == engineRegex.cend())
			continue;
		yml_matchEngines.push_back(ele);
	}
	for (const auto &ele : yml_matchEngines) {
		json11::Json::object tmp{
			{ "database_package_version", ele["database_package_version"].as<std::string>() },
			{ "engine_package_version", ele["engine_package_version"].as<std::string>() },
			{ "engine_id", ele["engine_id"].as<std::string>() },
			{ "engine_url", ele["engine_url"].as<std::string>() },
			{ "database_url", ele["database_url"].as<std::string>() },
			{ "platform", GetEnginePlatform(ele["engine_id"].as<std::string>()) }
		};
		matchEngines.push_back(tmp);
	}
	// if do not sort, will fail when has 3 version of 1 engine, ex: "7z_17_linux", "7z_14_linux", "7z_13_linux"
	std::sort(matchEngines.begin(), matchEngines.end(), [](const auto &a, const auto &b) {
		return (a["engine_id"].string_value() > b["engine_id"].string_value());
	});

    auto copyMatchEngines = matchEngines;
	// engine may have more than one engine id match, eg: 7z_13_linux and 7z_14_linux both match 7z_.*_linux, we only need to get one with larger number
	std::copy_if(matchEngines.begin(), matchEngines.end(), std::back_inserter(outEngines), [removeNonDigit, &copyMatchEngines](const auto &node) {
		auto engineId = node["engine_id"].string_value();
		auto matchIter = std::find_if(copyMatchEngines.begin(), copyMatchEngines.end(), [engineId, removeNonDigit](const auto &copyNode) {
			auto copyEngId = copyNode["engine_id"].string_value();
			return (copyEngId != engineId) &&
					(engineId.substr(0, engineId.find("_")) == copyEngId.substr(0, copyEngId.find("_")));
		});
		return (matchIter == copyMatchEngines.end()) || ((matchIter != copyMatchEngines.end()) && (removeNonDigit(engineId) > removeNonDigit((*matchIter)["engine_id"].string_value())));
	});

	std::sort(outEngines.begin(), outEngines.end(), [](const auto &a, const auto &b) {
		return (a["engine_id"].string_value() > b["engine_id"].string_value());
	});

	//logWrite(LogLevel::info, 0, "engines after filter: ", outputEngines);

	/* DTK-281: remove filetype & archive from metadescriptor */
	/* FD-7639: also drop COO Linux engines — license may list them for a future release, but DTK must not download them yet */
	static const std::regex kCooLinuxEngineIdPattern("^coo_.*_linux");
	outEngines.erase(std::remove_if(outEngines.begin(), outEngines.end(), [](auto &ele) {
		const auto &engineId = ele["engine_id"].string_value();
		return (engineId.find("filetype_") == 0)
			|| (engineId.find("7z_") == 0)
			|| std::regex_search(engineId, kCooLinuxEngineIdPattern);
	}), outEngines.end());
}

std::pair<bool, std::string> OnlineUpdater::ShouldUpdateEngines(const std::set<std::string> &engineRegex)
{
	if (CurState() != State::IDLE) {
		return ReturnStatusPair(false, "Engines update is still in progress");
	}
	SetState(OnlineUpdater::State::CHECKING);
    if (engineRegex.empty()) {
		SetState(OnlineUpdater::State::IDLE);
		return ReturnStatusPair(false, "You must activate your Drives first to download engines");
    }
    if (!std::filesystem::exists(this->GetLinuxEngineFolder())) {
        std::error_code ec;
        std::filesystem::create_directory(this->GetLinuxEngineFolder(), ec);
    }
    // FD-7518: no download of this cycle is running yet, safe to sweep stale stages.
    SweepStagedLeftovers(this->GetLinuxEngineFolder());
    SweepStagedLeftovers(this->GetWindowsAvDatabaseFolder());
    auto successfull = GetMetadescriptor();
    if (!successfull) {
		SetState(OnlineUpdater::State::IDLE);
        return ReturnStatusPair(false, "Cannot update engines, please check your network connection and try again");
    }
    return ReturnStatusPair(true, "Trigger update successfully");
}

std::pair<bool, std::string> OnlineUpdater::ShouldUpdateEnginesFromCM(const std::set<std::string> &engineRegex, json11::Json::object cmData) {
	// If it is donwloading, ignore and keep it going
	if (CurState() == State::IDLE) {
		SetState(OnlineUpdater::State::CHECKING);
	}

	if (!NetworkMonitor::IsInternetAvailable()) {
		SetState(OnlineUpdater::State::IDLE);
		return ReturnStatusPair(false, "Network Failed");
	}

	const auto url = cmData["url"].string_value();
	const auto regCode = cmData["registration_code"].string_value();
	if (url.empty() || regCode.empty()) {
		SetState(OnlineUpdater::State::IDLE);
		return ReturnStatusPair(false, "Drive not enrolled.");
	}
	logWrite(LogLevel::info, 0, simple_format("Get cm url %", url), nullptr);

	OnlineUpdater::updateSource = OnlineUpdater::UpdateSource::CENTRAL_MGMT;
	CentralManagementUpdate::ROOT_URL = url;
	if (CentralManagementUpdate::ROOT_URL.back() != '/') {
		CentralManagementUpdate::ROOT_URL.push_back('/');
	}

	if (engineRegex.empty()) {
		SetState(OnlineUpdater::State::IDLE);
		return ReturnStatusPair(false, "Drive not activated.");
	}

	if (!std::filesystem::exists(this->GetLinuxEngineFolder())) {
		std::error_code ec;
		std::filesystem::create_directory(this->GetLinuxEngineFolder(), ec);
	}

	// FD-7518: no download of this cycle is running yet, safe to sweep stale stages.
	SweepStagedLeftovers(this->GetLinuxEngineFolder());
	SweepStagedLeftovers(this->GetWindowsAvDatabaseFolder());

	auto successfull = GetMetadescriptor(GetLinuxEngineFolder());
	if (!successfull) {
		SetState(OnlineUpdater::State::IDLE);
		return ReturnStatusPair(false, "Failed to get engine info.");
	}
	return ReturnStatusPair(true, "Trigger update successfully");
}

void OnlineUpdater::DownloadLinuxEnginePackages(std::string rootUrl, json11::Json::array linuxPackages, CleanupMode cleanupMode)
{
	std::scoped_lock lg(_mlinux);

	logWrite(LogLevel::info, 0, simple_format("Engine folder %", this->GetLinuxEngineFolder()), nullptr);

	boost::asio::thread_pool workers(10);

	// FD-6454 (Copilot review): atomic because multiple worker tasks increment it.
	std::atomic<uint16_t> failedPackages{ 0 };
	for (const auto &ele : linuxPackages) {
		// FD-6454: skip queuing further work once a stop has been requested.
		if (_stopDownload.load()) break;
		// FD-6454 (Copilot review): capture `ele` by value, not by reference.
		// In a range-for the variable is rebound each iteration and goes out
		// of scope after the loop, so workers reading `&ele` would observe the
		// wrong element or hit use-after-scope UB.
		boost::asio::post(workers, [this, ele, &failedPackages, rootUrl, cleanupMode]() {
			// FD-6454: bail before any work in case stop was requested
			// after this task was already queued.
			if (_stopDownload.load()) return;
			try {
				if (!NetworkMonitor::IsInternetAvailable()) {
					logWrite(LogLevel::error, 0, "Network Failed", nullptr);
					failedPackages++;
					StopDownload();
					return;
				}

				std::string engineUrl = ele["engine_url"].string_value();
				if (!engineUrl.empty() && !_stopDownload)
					if (!DownloadEngine(rootUrl, engineUrl)) {
						++failedPackages;
						logWrite(LogLevel::error, 0, simple_format("Failed to download engine package from %", engineUrl), nullptr);
					}
					else {
						{
							fs::path engineYmlPath = fs::path(this->GetLinuxEngineFolder()) / fs::path(engineUrl).filename();
							auto verifyMode = cleanupMode == CleanupMode::ASYNC ? EngineManager::VerifyMode::ASYNC : EngineManager::VerifyMode::SYNC;
							std::string verifyError;
							EngineManager::UpdatePackageStatus(fs::path(engineUrl).filename().string(), engineYmlPath, verifyMode, &verifyError);
							if (verifyMode == EngineManager::VerifyMode::SYNC && !verifyError.empty()) {
								SetError(verifyError);
							}
						}
						logWrite(LogLevel::info, 0, simple_format("Successfully downloaded engine package from %", engineUrl), nullptr);
					}
				else if (engineUrl.empty()) {
					// GetShouldUpdatePackages leaves engine_url out when only the database is outdated, and carries no engine_id.
					logWrite(LogLevel::info, 0, simple_format("Engine package is up to date, only its database is downloaded: %", ele["database_url"].string_value()), nullptr);
				}
				else {
					logWrite(LogLevel::info, 0, simple_format("Download stopped, engine package not downloaded: %", engineUrl), nullptr);
				}

				if (!NetworkMonitor::IsInternetAvailable()) {
					logWrite(LogLevel::error, 0, "Network Failed", nullptr);
					failedPackages++;
					StopDownload();
					return;
				}

				std::string databaseUrl = ele["database_url"].string_value();
				if (!databaseUrl.empty() && !_stopDownload)
					if (!DownloadEngine(rootUrl, databaseUrl)) {
						++failedPackages;
						logWrite(LogLevel::error, 0, simple_format("Failed to download database package from %", databaseUrl), nullptr);
					}
					else {
						{
							fs::path databaseYmlPath = fs::path(this->GetLinuxEngineFolder()) / fs::path(databaseUrl).filename();
							auto verifyMode = cleanupMode == CleanupMode::ASYNC ? EngineManager::VerifyMode::ASYNC : EngineManager::VerifyMode::SYNC;
							std::string verifyError;
							EngineManager::UpdatePackageStatus(fs::path(databaseUrl).filename().string(), databaseYmlPath, verifyMode, &verifyError);
							if (verifyMode == EngineManager::VerifyMode::SYNC && !verifyError.empty()) {
								SetError(verifyError);
							}
						}
						logWrite(LogLevel::info, 0, simple_format("Successfully downloaded database package from %", databaseUrl), nullptr);
					}
				else if (databaseUrl.empty()) {
					logWrite(LogLevel::info, 0, simple_format("Database package is up to date, only its engine is downloaded: %", engineUrl), nullptr);
				}
				else {
					logWrite(LogLevel::info, 0, simple_format("Download stopped, database package not downloaded: %", databaseUrl), nullptr);
				}
			} catch (std::exception &ec) {
				++failedPackages;
				logWrite(LogLevel::error, 0, simple_format("failed to download engine, error: %, ele: %", ec.what(), ele.dump()), 0);
			} catch (...) {
				++failedPackages;
				logWrite(LogLevel::error, 0, simple_format("failed to download engine, unknown error, ele: %", ele.dump()), 0);
			}
		});
	}

    // Join workers
	workers.join();

	if (!NetworkMonitor::IsInternetAvailable()) {
		SetError("Network Failed");
	}
}

void OnlineUpdater::DownloadWindowsEnginePackages(std::string rootUrl, json11::Json::array windowsPackages, CleanupMode cleanupMode) {
	std::scoped_lock lg(_mwindows);

	using namespace EngineManager;

    std::string updates_dir = this->GetWindowsAvDatabaseFolder();
    if (!fs::exists(updates_dir)) {
        std::error_code ec;
        fs::create_directory(updates_dir, ec);
    }

	auto removeOldEngine = [this](const std::string &fileId) {
		for (const auto &entry : fs::directory_iterator(this->GetWindowsAvDatabaseFolder())) {
			if (!entry.is_regular_file())
				continue;
			std::string fname = entry.path().filename().string();
			if (fname.find(fileId) != 0)
				continue;
			std::error_code ec;
			bool removed = fs::remove(entry.path(), ec);
			if (removed && !ec) {
				logWrite(LogLevel::info, 0, simple_format("Removed old engine package file % (full path: %)", fname, entry.path().string()), {});
			} else {
				logWrite(LogLevel::error, 0, simple_format("Failed to remove old engine package file % (full path: %), error: %", fname, entry.path().string(), ec.message()), {});
			}
		}
	};

	// FD-6454 (Copilot review): atomic because multiple worker tasks increment it.
	std::atomic<uint16_t> failedPackages{ 0 };
	auto workers = boost::asio::thread_pool(3);
	for (const auto &ele : windowsPackages) {
		// FD-6454: skip queuing further work once a stop has been requested.
		if (_stopDownload.load()) break;
        std::string engine_id = ele["engine_id"].string_value();
		boost::asio::post(workers, [this, ele, engine_id, updates_dir, removeOldEngine, &failedPackages, rootUrl, cleanupMode]() {
			// FD-6454: bail before any work in case stop was requested
			// after this task was already queued.
			if (_stopDownload.load()) return;
			try {
				std::string database_version = ele["database_package_version"].string_value();
				std::string fileId = engine_id + "-" + "database";
				removeOldEngine(fileId);
				// Download database descriptor YAML
				const std::string db_yml_url = ele["database_url"].string_value();
				const std::string db_yml_path = updates_dir + "/" + fs::path(db_yml_url).filename().string();

				auto updateEngine = [this, ele, engine_id, updates_dir, &failedPackages, db_yml_url, db_yml_path, rootUrl, cleanupMode]() -> bool {
				if (!NetworkMonitor::IsInternetAvailable()) {
					logWrite(LogLevel::error, 0, "Network Failed", nullptr);
					failedPackages++;
					return false;
				}

				// FD-6454: yml URL uses the rootUrl snapshot captured before this task
				// was posted. Routes through CM when enrolled, public CDN otherwise.
				const std::string yml_url = rootUrl + db_yml_url;
				// FD-7518: stage the yml; it is published only after its zip is in
				// place, so concurrent EngineManager scans never see a yml whose
				// archive is missing or incomplete.
				StagedDownload stagedYml(db_yml_path);
				{
					std::ofstream out(stagedYml.stagingPath(), std::ios::binary);
					HCurl::Easy curl;
					curl.set_default_options();
					// FD-6454: follow redirects so CM/CDN handoffs don't fail the yml fetch.
					curl.setopt<uint32_t>(CURLOPT_FOLLOWLOCATION, 1L);
					curl.setopt<const char *>(CURLOPT_URL, yml_url.c_str());
					curl.setopt<std::ostream *>(CURLOPT_WRITEDATA, &out);
					curl.setopt<const char *>(CURLOPT_CUSTOMREQUEST, "GET");
					// FD-6454: make the yml fetch abortable when StopDownload() is called.
					auto progressFn = MakeAbortIfStoppedCallback(_stopDownload);
					curl.setopt<curl_xferinfo_callback>(CURLOPT_XFERINFOFUNCTION, HCurl::Easy::progress_callback);
					curl.setopt<void*>(CURLOPT_XFERINFODATA, reinterpret_cast<void*>(&progressFn));
					curl.setopt<bool>(CURLOPT_NOPROGRESS, FALSE);
					char errbuf[CURL_ERROR_SIZE];
					curl.setopt<char*>(CURLOPT_ERRORBUFFER, errbuf);
					errbuf[0] = '\0';
					auto retCode = curl.request();
					if (!HCurl::isSuccessfullyRequest(retCode)) {
						++failedPackages;
						size_t err_len = strlen(errbuf);
						std::string curl_error = err_len ? errbuf : curl_easy_strerror(retCode.first);
						SetError(retCode.first != CURLcode::CURLE_OK ? curl_error : HCurl::httpErrorMessage(retCode.second));
						logWrite(LogLevel::info, 0, simple_format("Failed to download database YAML for %: % (Curl error: %)", engine_id, yml_url, curl_error), json11::Json::object({ { "curl_code", static_cast<int>(retCode.first) }, { "http_code", static_cast<int>(retCode.second) } }));
						return false;
					}
					logWrite(LogLevel::info, 0, simple_format("Downloaded database YAML for % to %", engine_id, db_yml_path), {});
				}

				if (!NetworkMonitor::IsInternetAvailable()) {
					logWrite(LogLevel::error, 0, "Network Failed", nullptr);
					failedPackages++;
					return false;
				}

				// Parse the database YAML for the zip file URL
				YAML::Node db_yml;
				try {
					db_yml = YAML::LoadFile(stagedYml.stagingPath());
				} catch (const std::exception &e) {
					logError(simple_format("Failed to parse database YAML for %: %", engine_id, e.what()), 0);
					++failedPackages;
					SetError(simple_format("Failed to parse database YAML for %: %", engine_id, e.what()));
					return false;
				}
				const std::string zip_url = db_yml["archive"]["url"].as<std::string>();
				const std::string zip_filename = db_yml["archive"]["name"].as<std::string>();
				const std::string zip_path = updates_dir + "/" + zip_filename;

				// FD-6454: derive the zip URL from the yml URL's directory + archive.url,
				// instead of a hardcoded PACKAGE_URL + engine_id prefix. The metadescriptor
				// chooses the path layout (e.g. "package/..." vs "updater/modules/...")
				// and the zip always lives next to the yml on the same server.
				const auto slash_pos = yml_url.find_last_of('/');
				if (slash_pos == std::string::npos) {
					logError(simple_format("Cannot derive zip URL: malformed yml URL: %", yml_url), 0);
					SetError(simple_format("Cannot derive zip URL: malformed yml URL: %", yml_url));
					++failedPackages;
					return false;
				}
				const std::string zip_full_url = yml_url.substr(0, slash_pos + 1) + zip_url;
				logWrite(LogLevel::info, 0, simple_format("Downloading database zip for % from % to %", engine_id, zip_full_url, zip_path), {});
				// Download the zip file
				// FD-7518: staged like the yml; published first, before the yml.
				StagedDownload stagedZip(zip_path);
				{
					std::ofstream out(stagedZip.stagingPath(), std::ios::binary);
					HCurl::Easy curl;
					curl.set_default_options();
					// FD-6454: follow redirects so CM/CDN handoffs don't fail the zip fetch.
					curl.setopt<uint32_t>(CURLOPT_FOLLOWLOCATION, 1L);
					curl.setopt<const char *>(CURLOPT_URL, zip_full_url.c_str());
					curl.setopt<std::ostream *>(CURLOPT_WRITEDATA, &out);
					curl.setopt<const char *>(CURLOPT_CUSTOMREQUEST, "GET");
					auto downloadProgressLambda = [zip_filename, this](curl_off_t current, curl_off_t total) -> bool {
						auto progress = total > 0 ? std::floor(100 * static_cast<double>(current) / static_cast<double>(total)) : 0;
						{
							std::lock_guard<std::mutex> lock(_mDownloadProgressData);
							_downloadProgressData[zip_filename] = progress;
						}
						if (!g_should_keep_running.load(std::memory_order_relaxed) || _stopDownload)
							return false;
						return true;
					};
					auto downloadProgress = static_cast<HCurl::Easy::ProgressFunction>(downloadProgressLambda);
					curl.setopt<curl_xferinfo_callback>(CURLOPT_XFERINFOFUNCTION, HCurl::Easy::progress_callback);
					curl.setopt<void*>(CURLOPT_XFERINFODATA, reinterpret_cast<void*>(&downloadProgress));
					curl.setopt<bool>(CURLOPT_NOPROGRESS, FALSE);
					char errbuf[CURL_ERROR_SIZE];
					curl.setopt<char*>(CURLOPT_ERRORBUFFER, errbuf);
					errbuf[0] = '\0';
					auto retCode = curl.request();
					out.close();
					if (!HCurl::isSuccessfullyRequest(retCode)) {
						size_t err_len = strlen(errbuf);
						std::string curl_error = err_len ? errbuf : curl_easy_strerror(retCode.first);
						SetError(retCode.first != CURLcode::CURLE_OK ? curl_error : HCurl::httpErrorMessage(retCode.second));
						logWrite(LogLevel::info, 0, simple_format("Failed to download database zip for %: % (Curl error: %)", engine_id, zip_full_url, curl_error), json11::Json::object({ { "curl_code", static_cast<int>(retCode.first) }, { "http_code", static_cast<int>(retCode.second) } }));
						++failedPackages;
						return false;
					}
					logWrite(LogLevel::info, 0, simple_format("Downloaded database zip for % to %", engine_id, zip_path), {});
					// FD-7518: zip first, then the yml that references it.
					if (!stagedZip.publish() || !stagedYml.publish()) {
						++failedPackages;
						return false;
					}
					return true;
				}
				};

				if (updateEngine()) {
					auto verifyMode = cleanupMode == CleanupMode::ASYNC ? EngineManager::VerifyMode::ASYNC : EngineManager::VerifyMode::SYNC;
					std::string verifyError;
					EngineManager::UpdatePackageStatus(fs::path(db_yml_url).filename().string(), db_yml_path, verifyMode, &verifyError);
					if (verifyMode == EngineManager::VerifyMode::SYNC && !verifyError.empty()) {
						SetError(verifyError);
					}
				}
			} catch (const std::exception &e) {
				logError(simple_format("Exception in licensed DB download for %: %", engine_id, e.what()), 0);
			}
		});
    }
	workers.join();

	if (!NetworkMonitor::IsInternetAvailable()) {
		SetError("Network Failed");
	}
}
void OnlineUpdater::DownloadEnginePackages(const std::set<std::string> &linuxEngineRegex, const std::set<std::string> &windowsEngineRegex, CleanupMode cleanupMode) {
	if (CurState() == State::DOWNLOADING)
		return;

	//Change state and reset values
	SetState(State::DOWNLOADING); //State::DOWNLOADING

	ClearDownloadProgress(); // clears progress and resets _stopDownload
	SetError("");

	json11::Json::array linuxPackages;
	json11::Json::array windowsPackages;
	unsigned int outdatedLinuxCount = 0;
	unsigned int outdatedWindowsCount = 0;

	try {
		GetShouldUpdatePackages(linuxEngineRegex, this->GetLinuxEngineFolder() + "/metadescriptor", linuxPackages, outdatedLinuxCount);
		logWrite(LogLevel::info, 0, "linuxPackages", linuxPackages);

		GetShouldUpdatePackages(windowsEngineRegex, this->GetLinuxEngineFolder() + "/metadescriptor", windowsPackages, outdatedWindowsCount);
		logWrite(LogLevel::info, 0, "windowsPackages", windowsPackages);

		logWrite(LogLevel::info, 0, simple_format("outdatedLinuxCount: %, outdatedWindowsCount: %", outdatedLinuxCount, outdatedWindowsCount), nullptr);
		_downloadAmount.store(outdatedLinuxCount + outdatedWindowsCount, std::memory_order_relaxed);

		// FD-6454: snapshot the root URL once before posting workers so they don't
		// race against ShouldUpdateEnginesFromCM rewriting updateSource / ROOT_URL.
		const std::string rootUrl = ResolveRootUrl(OnlineUpdater::updateSource);

		std::thread windows_thread([this, rootUrl, windowsPackages, cleanupMode]() {
			DownloadWindowsEnginePackages(rootUrl, windowsPackages, cleanupMode);
		});

		std::thread linux_thread([this, rootUrl, linuxPackages, cleanupMode]() {
			DownloadLinuxEnginePackages(rootUrl, linuxPackages, cleanupMode);
		});

		windows_thread.join();
		linux_thread.join();

		//Change state and update values
		if (cleanupMode == CleanupMode::ASYNC) {
			ClearDownloadProgress();
			std::thread([this]() {
				try {
					ClearOldLinuxEngines();
					ClearOldWindowsEngines();
				} catch (const std::exception &e) {
					logWrite(LogLevel::error, 0, simple_format("[DownloadEnginePackages] cleanup exception: %", e.what()), {});
				} catch (...) {
					logWrite(LogLevel::error, 0, "[DownloadEnginePackages] cleanup unknown exception", {});
				}
			}).detach();
		} else {
			ClearOldLinuxEngines();
			ClearOldWindowsEngines();
		}
	} catch (const std::exception &e) {
		SetError(e.what());
		SetState(State::IDLE);
		logWrite(LogLevel::error, 0, simple_format("[DownloadEnginePackages] exception: %", e.what()), {});
		return;
	} catch (...) {
		SetError("Unknown error");
		SetState(State::IDLE);
		logWrite(LogLevel::error, 0, "[DownloadEnginePackages] unknown exception", {});
		return;
	}

	SetState(State::IDLE); // State::IDLE
}
bool OnlineUpdater::GetMetadescriptor(std::optional<std::string> engineFolder, std::string* error)
{
	if (!engineFolder.has_value()) {
		engineFolder = this->GetLinuxEngineFolder();
	}

	if (!std::filesystem::exists(engineFolder.value())) {
		std::error_code ec;
		std::filesystem::create_directory(engineFolder.value(), ec);
		if (ec) {
			logWrite(LogLevel::error, 0, simple_format("Failed to create engine folder at %: %", engineFolder.value(), ec.message()), nullptr);
			if (error) {
				*error = simple_format("Failed to create engine folder at %: %", engineFolder.value(), ec.message());
			}
			return false;
		}
	}

	// FD-7518: stage + rename so GetShouldUpdatePackages never parses a
	// half-written metadescriptor.
	StagedDownload staged(this->GetLinuxEngineFolder() + "/metadescriptor");
	std::ofstream resBody(staged.stagingPath(), std::ios::binary);
    HCurl::Easy curl;
    curl.set_default_options();
    curl.setopt<uint32_t>(CURLOPT_SSL_VERIFYPEER, 0);
    curl.setopt<uint32_t>(CURLOPT_SSL_VERIFYHOST, 0);
	curl.setopt<uint32_t>(CURLOPT_FOLLOWLOCATION, 1L);
	// Bound this network call so a slow CM doesn't stall callers (notably the
	// TaskStartupInfo dashboard, which caps the whole task's wait separately).
	curl.setopt<uint32_t>(CURLOPT_CONNECTTIMEOUT, 5L);
	curl.setopt<uint32_t>(CURLOPT_TIMEOUT, 5L);
    curl.setopt<std::ostream*>(CURLOPT_WRITEDATA, &resBody);
	std::string url;
    switch (updateSource) {
        case UpdateSource::UPDATE_DL:
			url = OpswatUpdateDl::ROOT_URL + "metadescriptor";
            break;
        case UpdateSource::CENTRAL_MGMT:
			url = CentralManagementUpdate::ROOT_URL + "console/metadescriptor";
            break;
        default:
            logWrite(LogLevel::error, 0, "Unknown update source", {});
            throw(std::runtime_error("Unknown update source"));
            break;
    }
	curl.setopt<const char *>(CURLOPT_URL, url.c_str());
    //curl.setopt<const char*>(CURLOPT_URL, "https://update.dl.opswat.com/metadescriptor");
    curl.setopt<const char*>(CURLOPT_CUSTOMREQUEST, "GET");
    auto retCode = curl.request();
	logWrite(LogLevel::info, 0, simple_format("Get metadescriptor from % finished with curl code: %, http code: %", url, retCode.first, retCode.second), nullptr);
	resBody.close();
	if (!HCurl::isSuccessfullyRequest(retCode)) {
		return false;
	}
	return staged.publish();
}

OnlineUpdater::EngineAvailabilityResult OnlineUpdater::CheckEngineAvailability(const std::string &url, const std::string &deploymentId, const std::string &regCode)
{
	EngineAvailabilityResult result;

	std::string requestUrl;
	try {
		requestUrl = BuildEngineAvailabilityUrl(url);
	} catch (const CxxUrl::Url::parse_error &e) {
		logWrite(LogLevel::error, 0, simple_format("[CheckEngineAvailability] failed to parse CM url %: %", url, e.what()), {});
		return result;
	} catch (const CxxUrl::Url::build_error &e) {
		logWrite(LogLevel::error, 0, simple_format("[CheckEngineAvailability] failed to build endpoint from %: %", url, e.what()), {});
		return result;
	}

	std::ostringstream resBody;
	std::map<std::string, std::string> responseHeaders;

	HCurl::Easy curl;
	curl.set_default_options();
	// FD-6888: on-prem CM commonly runs a self-signed cert; every other CM
	// call in this codebase (GetMetadescriptor here, Fusion.cpp's CM requests)
	// disables verification for the same reason.
	curl.setopt<uint32_t>(CURLOPT_SSL_VERIFYPEER, 0);
	curl.setopt<uint32_t>(CURLOPT_SSL_VERIFYHOST, 0);
	curl.setopt<uint32_t>(CURLOPT_FOLLOWLOCATION, 1L);
	// Bound this call so a slow/unreachable CM doesn't stall the caller; both
	// current callers (FlashManager) cap their own overall wait separately.
	curl.setopt<uint32_t>(CURLOPT_CONNECTTIMEOUT, 5L);
	curl.setopt<uint32_t>(CURLOPT_TIMEOUT, 5L);
	curl.setopt<std::ostream *>(CURLOPT_WRITEDATA, &resBody);
	curl.setopt<curl_write_callback>(CURLOPT_HEADERFUNCTION, CaptureResponseHeader);
	curl.setopt<void *>(CURLOPT_HEADERDATA, &responseHeaders);
	curl.setopt<const char *>(CURLOPT_URL, requestUrl.c_str());
	curl.setopt<const char *>(CURLOPT_CUSTOMREQUEST, "GET");

	// Per the API contract at https://opswat.atlassian.net/wiki/spaces/MF/pages/5453676820:
	// api-key carries the drive's registration code; XF-Deployment-ID / XF-Product-Type
	// scope the check to this deployment's licensed engines.
	curl_slist *headers = nullptr;
	headers = curl_slist_append(headers, simple_format("api-key: %", regCode).c_str());
	headers = curl_slist_append(headers, simple_format("XF-Deployment-ID: %", deploymentId).c_str());
	headers = curl_slist_append(headers, "XF-Product-Type: MDD");
	curl.setopt<curl_slist *>(CURLOPT_HTTPHEADER, headers);

	auto retCode = curl.request();
	curl_slist_free_all(headers);
	logWrite(LogLevel::info, 0, simple_format("Check engine availability from % finished with curl code: %, http code: %", requestUrl, retCode.first, retCode.second), nullptr);

	result.ok = HCurl::isSuccessfullyRequest(retCode);
	result.httpCode = (retCode.first == CURLE_OK) ? static_cast<long>(retCode.second) : 0L;
	result.retryAfter = responseHeaders["xf-retry-after"];

	if (!result.ok) {
		if (retCode.first != CURLE_OK) {
			logWrite(LogLevel::error, 0, simple_format("[CheckEngineAvailability] curl error: %", HCurl::curlErrorMessage(retCode.first)), {});
		}
		return result;
	}

	std::string parseErr;
	// json11::Json::parse returns a null Json() on failure, matching this
	// struct's documented "null Json when empty/unparseable" contract.
	result.body = json11::Json::parse(resBody.str(), parseErr);
	if (!parseErr.empty()) {
		logWrite(LogLevel::error, 0, simple_format("[CheckEngineAvailability] failed to parse response body: %", parseErr), {});
	}
	return result;
}

std::string OnlineUpdater::GetCmVersion(const std::string &url, const std::string &regCode)
{
	std::string requestUrl;
	try {
		requestUrl = BuildCmVersionUrl(url);
	} catch (const CxxUrl::Url::parse_error &e) {
		logWrite(LogLevel::error, 0, simple_format("[GetCmVersion] failed to parse CM url %: %", url, e.what()), {});
		return "";
	} catch (const CxxUrl::Url::build_error &e) {
		logWrite(LogLevel::error, 0, simple_format("[GetCmVersion] failed to build endpoint from %: %", url, e.what()), {});
		return "";
	}

	std::ostringstream resBody;

	HCurl::Easy curl;
	curl.set_default_options();
	// FD-6888.1: same self-signed-cert allowance as every other CM call in this
	// codebase (CheckEngineAvailability above, GetMetadescriptor, Fusion.cpp's CM requests).
	curl.setopt<uint32_t>(CURLOPT_SSL_VERIFYPEER, 0);
	curl.setopt<uint32_t>(CURLOPT_SSL_VERIFYHOST, 0);
	curl.setopt<uint32_t>(CURLOPT_FOLLOWLOCATION, 1L);
	curl.setopt<uint32_t>(CURLOPT_CONNECTTIMEOUT, 5L);
	curl.setopt<uint32_t>(CURLOPT_TIMEOUT, 5L);
	curl.setopt<std::ostream *>(CURLOPT_WRITEDATA, &resBody);
	curl.setopt<const char *>(CURLOPT_URL, requestUrl.c_str());
	curl.setopt<const char *>(CURLOPT_CUSTOMREQUEST, "GET");

	curl_slist *headers = nullptr;
	headers = curl_slist_append(headers, simple_format("api-key: %", regCode).c_str());
	curl.setopt<curl_slist *>(CURLOPT_HTTPHEADER, headers);

	auto retCode = curl.request();
	curl_slist_free_all(headers);
	logWrite(LogLevel::info, 0, simple_format("Get CM version from % finished with curl code: %, http code: %", requestUrl, retCode.first, retCode.second), nullptr);

	if (!HCurl::isSuccessfullyRequest(retCode)) {
		if (retCode.first != CURLE_OK) {
			logWrite(LogLevel::error, 0, simple_format("[GetCmVersion] curl error: %", HCurl::curlErrorMessage(retCode.first)), {});
		}
		return "";
	}

	std::string parseErr;
	json11::Json parsed = json11::Json::parse(resBody.str(), parseErr);
	if (!parseErr.empty()) {
		logWrite(LogLevel::error, 0, simple_format("[GetCmVersion] failed to parse response body: %", parseErr), {});
		return "";
	}
	return parsed["version"].string_value();
}

/*static*/ OnlineUpdater::EngineAvailability OnlineUpdater::AllEnginesAvailable(const json11::Json &response) {
	if (!response.is_object() || response.object_items().empty()) {
		logWrite(LogLevel::error, 0, "[AllEnginesAvailable] response is not a JSON object or reports no engines", {});
		return EngineAvailability::EMPTY;
	}
	bool allAvailable = true;
	uint8_t unavailableCount = 0;
	for (const auto &[engineId, available] : response.object_items()) {
		if (available.is_bool() && !available.bool_value()) {
			logWrite(LogLevel::error, 0, simple_format("[AllEnginesAvailable] engine % is unavailable from Central Management", engineId), {});
			allAvailable = false;
			++unavailableCount;
		}
	}
	return allAvailable ? EngineAvailability::AVAILABLE : (unavailableCount != response.object_items().size() ? EngineAvailability::UNAVAILABLE : EngineAvailability::EMPTY);
}

bool OnlineUpdater::DownloadFile(const std::string& yml_url, const std::string& file_name, const std::string& archive_url)
{
    //should add headers
    // FD-7518: stage + rename so a concurrent EngineManager scan never sees a
    // partially downloaded zip (declared before the stream so unwind closes the
    // stream first, then discards the stage).
    StagedDownload staged(this->GetLinuxEngineFolder() + '/' + file_name);
    std::ofstream resBody(staged.stagingPath(), std::ios::binary);
    HCurl::Easy curl;
    curl.set_default_options();
    curl.setopt<uint32_t>(CURLOPT_SSL_VERIFYPEER, 0);
    curl.setopt<uint32_t>(CURLOPT_SSL_VERIFYHOST, 0);
	curl.setopt<uint32_t>(CURLOPT_FOLLOWLOCATION, 1L);
	curl.setopt<uint32_t>(CURLOPT_LOW_SPEED_LIMIT, 128);
	curl.setopt<uint32_t>(CURLOPT_LOW_SPEED_TIME, 30L);
    curl.setopt<std::ostream*>(CURLOPT_WRITEDATA, &resBody);
    // FD-6454: zip lives next to the yml on whichever server served the yml.
    // Take the yml URL's directory ("everything up to and including the last '/'")
    // and append archive.url. This honors the prefix the metadescriptor chose
    // (e.g. "package/..." or "updater/modules/...") and works for both the
    // public CDN and a customer's CM, without any hardcoded PACKAGE_URL.
    const auto slash_pos = yml_url.find_last_of('/');
    if (slash_pos == std::string::npos) {
        logError(simple_format("Cannot derive zip URL: malformed yml URL: %", yml_url), 0);
        return false;
    }
    const std::string pack_url = yml_url.substr(0, slash_pos + 1) + archive_url;
	logWrite(LogLevel::info, 0, simple_format("Downloading file from URL: %", pack_url), nullptr);
	curl.setopt<const char *>(CURLOPT_URL, pack_url.c_str());
    curl.setopt<const char*>(CURLOPT_CUSTOMREQUEST, "GET");
    auto downloadProgressLambda = [file_name, this](curl_off_t current, curl_off_t total) -> bool {
        auto progress = std::floor(100 * static_cast<double>(current) / static_cast<double>(total));
        std::lock_guard<std::mutex> lock(_mDownloadProgressData);
        _downloadProgressData[file_name] = progress;
		if (!g_should_keep_running.load(std::memory_order_relaxed) || _stopDownload)
            return false;
        return true;
    };
    auto downloadProgress = static_cast<HCurl::Easy::ProgressFunction>(downloadProgressLambda);
    curl.setopt<curl_xferinfo_callback>(CURLOPT_XFERINFOFUNCTION, HCurl::Easy::progress_callback);
    curl.setopt<void*>(CURLOPT_XFERINFODATA, reinterpret_cast<void*>(&downloadProgress));
    curl.setopt<bool>(CURLOPT_NOPROGRESS, FALSE);
    auto retCode = curl.request();
	logWrite(LogLevel::info, 0, simple_format("Download file % finished with curl code: %, http code: %", file_name, retCode.first, retCode.second), nullptr);
	resBody.close();

	if (!HCurl::isSuccessfullyRequest(retCode)) {
        logWrite(LogLevel::error, 0, simple_format("Failed to download file: %, curl error code: %, http code: %", file_name, retCode.first, retCode.second), nullptr);
		std::string msg;
		if (retCode.first != CURLE_OK) {
			msg = HCurl::curlErrorMessage(retCode.first);
		} else {
			msg = HCurl::httpErrorMessage(retCode.second);
		}
		SetError(msg);
		return false;
    }

    return staged.publish();
}

bool OnlineUpdater::DownloadDatabase(const std::string& rootUrl, const std::string& file)
{
    auto file_name = std::filesystem::path(file).filename().string();
    // FD-7518: stage the yml and publish it only after its zip is in place —
    // the yml is the discovery key EngineManager scans iterate.
    StagedDownload stagedYml(this->GetLinuxEngineFolder() + '/' + file_name);
    std::ofstream resBody(stagedYml.stagingPath(), std::ios::binary);
    HCurl::Easy curl;
    curl.set_default_options();
    curl.setopt<uint32_t>(CURLOPT_SSL_VERIFYPEER, 0);
    curl.setopt<uint32_t>(CURLOPT_SSL_VERIFYHOST, 0);
	curl.setopt<uint32_t>(CURLOPT_FOLLOWLOCATION, 1L);
    curl.setopt<std::ostream*>(CURLOPT_WRITEDATA, &resBody);
    // FD-6454: build URL from the caller-supplied rootUrl snapshot, not the
    // shared mutable globals.
    const std::string url = rootUrl + file;
	curl.setopt<const char *>(CURLOPT_URL, url.c_str());
    curl.setopt<const char*>(CURLOPT_CUSTOMREQUEST, "GET");
    // FD-6454: make the yml fetch abortable when StopDownload() is called.
    auto progressFn = MakeAbortIfStoppedCallback(_stopDownload);
    curl.setopt<curl_xferinfo_callback>(CURLOPT_XFERINFOFUNCTION, HCurl::Easy::progress_callback);
    curl.setopt<void*>(CURLOPT_XFERINFODATA, reinterpret_cast<void*>(&progressFn));
    curl.setopt<bool>(CURLOPT_NOPROGRESS, FALSE);
    auto ymlSuccessfully = curl.request();
    resBody.close();
    if (!HCurl::isSuccessfullyRequest(ymlSuccessfully)) {
        logError(simple_format("Failed to get database yml: %, curl error code: %, http code: %, url: %", file, ymlSuccessfully.first, ymlSuccessfully.second, url), 0);
        return false;
    }
	try {
		YAML::Node root = YAML::LoadFile(stagedYml.stagingPath());
		// FD-6454: pass the yml URL we just fetched so DownloadFile derives the
		// zip URL from the same base, instead of a hardcoded PACKAGE_URL prefix.
		auto zipSuccessfully = DownloadFile(url,
				root["archive"]["name"].as<std::string>(), root["archive"]["url"].as<std::string>());
		if (!zipSuccessfully) {
			return false;
		}
		return stagedYml.publish();
	} catch (const YAML::ParserException &ye) {
		logError(ye.what(), 0);
		return false;
	} catch (const YAML::BadFile &ye) {
		logError(ye.what(), 0);
		return false;
	}
}

bool OnlineUpdater::DownloadEngine(const std::string& rootUrl, const std::string& file)
{
    auto file_name = std::filesystem::path(file).filename().string();
    // FD-7518: stage the yml and publish it only after its zip is in place —
    // the yml is the discovery key EngineManager scans iterate.
    StagedDownload stagedYml(this->GetLinuxEngineFolder() + '/' + file_name);
    std::ofstream resBody(stagedYml.stagingPath(), std::ios::binary);
    HCurl::Easy curl;
    curl.set_default_options();
    curl.setopt<uint32_t>(CURLOPT_SSL_VERIFYPEER, 0);
    curl.setopt<uint32_t>(CURLOPT_SSL_VERIFYHOST, 0);
	curl.setopt<uint32_t>(CURLOPT_FOLLOWLOCATION, 1L);
    curl.setopt<std::ostream*>(CURLOPT_WRITEDATA, &resBody);
    // FD-6454: build URL from the caller-supplied rootUrl snapshot, not the
    // shared mutable globals.
    const std::string url = rootUrl + file;
	curl.setopt<const char *>(CURLOPT_URL, url.c_str());
    curl.setopt<const char*>(CURLOPT_CUSTOMREQUEST, "GET");
    // FD-6454: make the yml fetch abortable when StopDownload() is called.
    auto progressFn = MakeAbortIfStoppedCallback(_stopDownload);
    curl.setopt<curl_xferinfo_callback>(CURLOPT_XFERINFOFUNCTION, HCurl::Easy::progress_callback);
    curl.setopt<void*>(CURLOPT_XFERINFODATA, reinterpret_cast<void*>(&progressFn));
    curl.setopt<bool>(CURLOPT_NOPROGRESS, FALSE);
	logWrite(LogLevel::info, 0, simple_format("Downloading engine yml from URL: %", url), nullptr);
    auto ymlSuccessfully = curl.request();
	resBody.close();
    if (!HCurl::isSuccessfullyRequest(ymlSuccessfully)) {
        logError(simple_format("Failed to get engine yml: %, curl error code: %, http code: %, url: %", file, ymlSuccessfully.first, ymlSuccessfully.second, url), 0);

		std::string msg;
		if (ymlSuccessfully.first != CURLE_OK) {
			msg = HCurl::curlErrorMessage(ymlSuccessfully.first);
		} else {
			msg = HCurl::httpErrorMessage(ymlSuccessfully.second);
		}
		SetError(msg);

        return false;
    }

	// FD-7518: all validation below reads the staged copy; the final name only
	// appears (via publish) after the zip download succeeded.
	fs::path ymlPath = fs::path(stagedYml.stagingPath());
	std::string nameforerror = file_name.substr(0, file_name.find_first_of('-'));
	try {
		std::error_code erc;
		if (!fs::exists(ymlPath, erc) || !fs::is_regular_file(ymlPath, erc)) {
			SetError("Invalid engine YAML file: " + nameforerror);
			logError(simple_format("Non-existent or inaccessible engine YAML file: %, error: %", ymlPath.string(), erc.message()), 0);
			return false;
		}
		auto wYmlPath = Utils::ToWString(ymlPath.string());
		HANDLE hFile = CreateFile(
				wYmlPath.c_str(), // File name
				GENERIC_READ, // Desired access
				FILE_SHARE_READ, // Share mode
				NULL, // Security attributes
				OPEN_EXISTING, // Open existing file
				FILE_ATTRIBUTE_NORMAL, // File attributes
				NULL // Template file
		);

		if (hFile == INVALID_HANDLE_VALUE) {
			SetError("Inaccessible engine YAML file: " + nameforerror);
			logError(simple_format("Failed to open engine YAML file: %, error code: %", ymlPath.string(), GetLastError()), 0);
			return false;
		}
		DWORD fileSizeLow;
		DWORD fileSizeHigh;

		fileSizeLow = GetFileSize(hFile, &fileSizeHigh);

		if (fileSizeLow == INVALID_FILE_SIZE && GetLastError() != NO_ERROR) {
			SetError("Incomplete engine YAML file: " + nameforerror);
			logWrite(LogLevel::error, 0, simple_format("Failed to get size of engine YAML file: %, error code: %", ymlPath.string(), GetLastError()), nullptr);
			CloseHandle(hFile);
			return false;
		}

		CloseHandle(hFile);

	} catch (const std::exception &e) {
		SetError("Cannot access engine YAML file: " + nameforerror);
		logError(simple_format("Filesystem exception: %", e.what()), 0);
		return false;
	} catch (...) {
		SetError("Cannot access engine YAML file: " + nameforerror);
		logError("Unknown filesystem error", 0);
		return false;
	}

	try {
		// Guards the archive.name / archive.url reads below against a malformed
		// yml (missing keys, wrong types) so the caller gets a clear error
		// instead of an uncaught YAML::TypedBadConversion.
		auto isValidEngineYml = [](YAML::Node& root) -> bool {
			if (!root || !root.IsMap()) {
				return false;
			}
			if (!root["content_type"] || !root["content_type"].IsScalar()) {
				return false;
			}
			const YAML::Node archive = root["archive"];
			if (!archive || !archive.IsMap()) {
				return false;
			}
			if (!archive["name"] || !archive["name"].IsScalar() ||
			    archive["name"].as<std::string>().empty()) {
				return false;
			}
			if (!archive["url"] || !archive["url"].IsScalar() ||
			    archive["url"].as<std::string>().empty()) {
				return false;
			}
			return true;
		};

		YAML::Node root = YAML::LoadFile(ymlPath.string());
		if (!isValidEngineYml(root)) {
			SetError("Invalid structure in engine YAML: " + nameforerror);
			logError(simple_format("Invalid engine YAML: %", nameforerror), 0);
			return false;
		}
		// FD-6454: pass the yml URL we just fetched so DownloadFile derives the
		// zip URL from the same base, instead of a hardcoded PACKAGE_URL prefix.
		auto zipSuccessfully = DownloadFile(url,
				root["archive"]["name"].as<std::string>(), root["archive"]["url"].as<std::string>());
		if (!zipSuccessfully) {
			return false;
		}
		return stagedYml.publish();
	}
	catch (const YAML::ParserException& ye) {
		SetError("Cannot parse engine YAML: " + nameforerror);
		logError(simple_format("YAML Parser Exception: %", ye.what()), 0);
		return false;
	}
	catch (const YAML::BadFile &ye) {
		SetError("Cannot open engine YAML file: " + nameforerror);
		logError(simple_format("YAML Bad File: %", ye.what()), 0);
		return false;
	} catch (const YAML::TypedBadConversion<std::string> &ye) {
		SetError("Invalid engine YAML: " + nameforerror);
		logError(simple_format("YAML Typed Bad Conversion: %", ye.what()), 0);
		return false;
	} catch (const std::exception &e) {
		SetError("Unknown error processing engine YAML: " + nameforerror);
		logError(simple_format("Unknown exception: %", e.what()), 0);
		return false;
	} catch (...) {
		SetError("Unknown error processing engine YAML: " + nameforerror);
		logError("Unknown exception", 0);
		return false;
	}
}

void OnlineUpdater::ClearOldLinuxEngines() {
    EngineManager::GetDownloadedEngineStatus(GetLinuxEngineFolder()); //update latest pkg status
	EngineManager::CleanupOldEnginePackage(std::filesystem::path(GetLinuxEngineFolder()));
}

void OnlineUpdater::ClearOldWindowsEngines() {
	EngineManager::GetDownloadedEngineStatus(GetWindowsAvDatabaseFolder()); //update latest pkg status
	EngineManager::CleanupOldEnginePackage(std::filesystem::path(GetWindowsAvDatabaseFolder()));
}

void OnlineUpdater::ClearDownloadProgress() noexcept {
	std::lock_guard<std::mutex> lock(_mDownloadProgressData);
	_downloadProgressData.clear();
	_downloadAmount.store(0);
	_stopDownload.store(false);
}

void OnlineUpdater::GetShouldUpdatePackages(const std::set<std::string> &engineRegex, std::string_view metadescriptor_path, json11::Json::array &shouldDownloadPackages, unsigned int &outdatedCount) {
	json11::Json::array outputEngines;
	FilterValidEngines(std::string(metadescriptor_path), engineRegex, outputEngines);

	logWrite(LogLevel::info, 0, "engines after remove filetype & archive: ", outputEngines);

	auto fsEngineInfo = GetFilesystemEngineInfo(); //get previous engine status
	auto shouldDownload = [fsEngineInfo](std::string descriptorVersion, std::string type, std::string engineId) -> bool {
		if (fsEngineInfo.count(engineId) == 0) {
			logWrite(LogLevel::info, 0, "No found engine info at local", nullptr);
			return true;
		}
		auto engineFsInfo = fsEngineInfo.at(engineId).object_items();
		auto fsVersion = engineFsInfo[type]["version"].string_value();
		auto fsEngStatus = engineFsInfo[type]["status"].string_value();
		if (fsVersion.empty() || EngineManager::IsVersionNewer(descriptorVersion, fsVersion)) {
			logWrite(LogLevel::info, 0, simple_format("Engine % has newer version % than filesystem version %", engineId, descriptorVersion, fsVersion), nullptr);
			return true;
		}
		if (fsEngStatus != EngineManager::engineStatusMap.at(EngineManager::EngineStatus::Ready)) {
			logWrite(LogLevel::info, 0, simple_format("Engine % has status % which is not ready", engineId, fsEngStatus), nullptr);
			return true;
		}

		return false;
	};
	{
		for (const auto &ele : outputEngines) {
			auto databaseVersion = ele["database_package_version"].string_value();
			auto engineVersion = ele["engine_package_version"].string_value();
			auto engineId = ele["engine_id"].string_value();
			auto enginePlatform = ele["platform"].string_value();
			auto tempCount = outdatedCount;
			auto tempObj = json11::Json::object();
			if (enginePlatform == "linux" && shouldDownload(engineVersion, "engine", engineId)) {
				tempObj["engine_url"] = ele["engine_url"].string_value();
				tempObj["platform"] = enginePlatform;
				++outdatedCount;
			}
			if (shouldDownload(databaseVersion, "database", engineId)) {
				++outdatedCount;
				tempObj["database_url"] = ele["database_url"].string_value();
				tempObj["platform"] = enginePlatform;
			}
			if (!tempObj.empty() && outdatedCount > tempCount) {
				shouldDownloadPackages.push_back(tempObj);
			}
		}
	}
}

json11::Json OnlineUpdater::GetStatus() const
{
    std::string state;
    {
        std::lock_guard<std::mutex> guard(_mState);
        if (_state == State::DOWNLOADING) {
            state = "DOWNLOADING";
        } else if (_state == State::IDLE) {
            state = "IDLE";
        } else if (_state == State::CHECKING) {
			state = "CHECKING";
		}
    }
    json11::Json::object progressInfo;
    {
        std::lock_guard<std::mutex> lock(_mDownloadProgressData);
        for (auto& [filename, percent] : _downloadProgressData) {
            progressInfo[filename] = percent;
        }
    }
    json11::Json::object info;
    info["state"] = state;
    info["progress"] = progressInfo;
    return info;
}

json11::Json OnlineUpdater::GetStandardStatus() const {
	dtkapi::Task task;
	// name
	task._name = dtkapi::TaskNames::sync_engines;
	dtkapi::State temp;
	// status
	{
		std::lock_guard<std::mutex> lock(_mState);
		temp._estatus = (_state == State::DOWNLOADING || _state == State::CHECKING) ? dtkapi::State::EStatus::PROCESSING : (!_error.empty() ? dtkapi::State::EStatus::FAILED : dtkapi::State::EStatus::WAITING_FOR_REMOVE);
	}
	// percentage
    auto jstatus = this->GetStatus().object_items();
	auto downloading_progresses = jstatus["progress"].object_items();
	size_t sum = 0;
	for (auto progress : downloading_progresses) {
		sum += progress.second.int_value();
    }
	temp._percentage = (_downloadAmount == 0 ? 0 : (sum / _downloadAmount));
    // message
	if (!_error.empty()) {
		temp._message = _error;
    }
	temp._step = dtkapi::TaskSteps::download_engines;
	task._state = temp;
	return task.GetJson();
}

bool OnlineUpdater::IsRunning() const
{
    std::lock_guard<std::mutex> guard(_mState);
    return _state == State::DOWNLOADING || _state == State::CHECKING;
}

std::string OnlineUpdater::GetLinuxEngineFolder() const {
	return _engine_folder;
}

std::string OnlineUpdater::GetWindowsAvDatabaseFolder() const {
    return _endpoint_database_folder;
}
