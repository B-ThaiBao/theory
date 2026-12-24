#include "precomp.h"
#include "OnlineUpdater.h"
#include "EnginePackageDownloader.h"
#include "StagedDownload.h"
#include "EzCurl.h"
#include "HCurl.h"
#include "TlsPeerPolicy.h"
#include "utils.h"
#include "EngineManager.h"
#include "network_tools.h"
#include "NetworkMonitor.h"
#include "Fusion/Fusion.h"
#include "url.hpp"

extern json11::Json::object GetFilesystemEngineInfo();
extern std::atomic_bool g_should_keep_running;

namespace fs = std::filesystem;
// FD-8621: the staged files and the one-try package downloads are in StagedDownload and EnginePackageDownloader.
using engine_download::StagedDownload;
using engine_download::SweepStagedLeftovers;
using engine_download::UrlFileName;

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

// The folder is created when it is not there yet; a failure is ignored.
void CreateFolderIfMissing(const fs::path& folder) {
    if (!fs::exists(folder)) {
        std::error_code ec;
        fs::create_directory(folder, ec);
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
void OnlineUpdater::BeginStaged(const std::string &name) {
	_staged.Begin(name);
}
void OnlineUpdater::EndStaged(const std::string &name) {
	_staged.End(name);
}
// FD-8621: the downloads of one package, handed what they use of the updater.
EnginePackageDownloader OnlineUpdater::Downloader() {
	return EnginePackageDownloader(GetLinuxEngineFolder(), _stopDownload, _staged,
		[this](const std::string &file, const std::optional<engine_download::TransferProgress> &progress) {
			std::lock_guard<std::mutex> lock(_mDownloadProgressData);
			if (progress)
				_downloadProgressData[file] = *progress;
			else
				_downloadProgressData.erase(file); // FD-8682: a new transfer of it starts
		},
		[this](const std::string &error) { SetError(error); });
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
bool OnlineUpdater::PauseUnlessStopped(std::chrono::seconds pause) const {
	using namespace std::chrono;
	const auto until = steady_clock::now() + milliseconds(pause.count() * engine_download::msPerSecond);
	const auto step = milliseconds(std::max<long long>(1, engine_download::msPerSecond / 10));
	while (steady_clock::now() < until) {
		if (_stopDownload.load() || !g_should_keep_running.load(std::memory_order_relaxed))
			return false;
		std::this_thread::sleep_for(step);
	}
	return !_stopDownload.load() && g_should_keep_running.load(std::memory_order_relaxed);
}
bool OnlineUpdater::WaitForNetwork() {
	if (NetworkMonitor::IsInternetAvailable())
		return true;
	// FD-8472: a brief disconnect used to stop the whole run (StopDownload); now each package waits for the network,
	// and once a wait has run out the rest of the run fails fast instead of waiting a minute per package.
	if (_networkWaitRanOut.load())
		return false;
	logWrite(LogLevel::info, 0, simple_format("Network disconnected, waiting up to % s for it before downloading", engine_download::kNetworkWait.count()), nullptr);
	for (long long waited = 0; waited < engine_download::kNetworkWait.count(); ++waited) {
		if (!PauseUnlessStopped(std::chrono::seconds(1)))
			return false;
		if (NetworkMonitor::IsInternetAvailable()) {
			logWrite(LogLevel::info, 0, "Network is back, downloading", nullptr);
			return true;
		}
	}
	_networkWaitRanOut.store(true);
	logWrite(LogLevel::error, 0, "Network Failed", nullptr);
	return false;
}
engine_download::Outcome OnlineUpdater::DownloadWithRetry(const std::string &url, const std::function<bool(engine_download::Outcome &)> &download) {
	auto outcome = engine_download::RetryDownload(
		[&]() {
			engine_download::Outcome o;
			const auto stopping = [this]() { return _stopDownload.load() || !g_should_keep_running.load(std::memory_order_relaxed); };
			if (!WaitForNetwork()) {
				o.stopped = stopping();
				o.noNetwork = !o.stopped;
				o.error = "Network Failed";
				return o;
			}
			o.ok = download(o);
			if (!o.ok && stopping())
				o.stopped = true; // the transfer was aborted by the stop, it did not fail
			return o;
		},
		[this](std::chrono::seconds pause) { return PauseUnlessStopped(pause); },
		[&url](const engine_download::Outcome &failed, int next) {
			// FD-8621: with the reason, as a file in use has no curl or HTTP code to tell it by.
			logWrite(LogLevel::info, 0, simple_format("Download of % failed (%, curl code %, http code %), try % of % in % s", url, engine_download::ReasonOf(failed), failed.curlCode, failed.httpCode, next, engine_download::kAttempts, engine_download::PauseBefore(next).count()), nullptr);
		});
	// Only a package given up sets the updater's error: one that came through on a later try leaves it as it was.
	if (!outcome.ok && !outcome.stopped && !outcome.error.empty())
		SetError(outcome.error);
	return outcome;
}
void OnlineUpdater::RecordFailure(const json11::Json &ele, const std::string &kind, const engine_download::Outcome &outcome) {
	const auto &report = ele["report"];
	json11::Json::object pkg{
		{ "engine_id", report["engine_id"].string_value() },
		{ "offered_id", report["offered_id"].string_value() },
		{ "name", report["name"].string_value() },
		{ "kind", kind },
		{ "kept_version", report[kind]["kept"].string_value() },
		{ "new_version", report[kind]["new"].string_value() },
		{ "reason", engine_download::ReasonOf(outcome) },
		{ "detail", engine_download::DetailOf(outcome) },
	};
	logWrite(LogLevel::error, 0, simple_format("Not updated after % tries: % %", outcome.attempts, report["engine_id"].string_value(), kind), pkg);
	std::lock_guard lg(_mFailures);
	_failedPackages.push_back(std::move(pkg));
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
			// FD-8472: the engine, then the database, each tried up to engine_download::kAttempts times. A brief network
			// drop no longer stops the whole run (WaitForNetwork), and a package left failing is kept for the UI.
			// The outer catch keeps an exception after a download (the package check, say) inside this pool task.
			try {
			for (const std::string kind : { "engine", "database" }) {
				const std::string url = ele[kind + "_url"].string_value();
				if (url.empty()) {
					// GetShouldUpdatePackages leaves a url out when that package is up to date.
					logWrite(LogLevel::info, 0, simple_format("The % package is up to date: %", kind, ele["report"]["engine_id"].string_value()), nullptr);
					continue;
				}
				if (_stopDownload) {
					logWrite(LogLevel::info, 0, simple_format("Download stopped, % package not downloaded: %", kind, url), nullptr);
					continue;
				}
				engine_download::Outcome outcome;
				try {
					outcome = DownloadWithRetry(url, [this, &rootUrl, &url](engine_download::Outcome &o) { return Downloader().DownloadEngine(rootUrl, url, &o); });
				} catch (std::exception &ec) {
					outcome.unexpected = true;
					outcome.attempts = 1;
					SetError(simple_format("Failed to download % package: %", kind, ec.what()));
					logWrite(LogLevel::error, 0, simple_format("failed to download % package, error: %, ele: %", kind, ec.what(), ele.dump()), 0);
				} catch (...) {
					outcome.unexpected = true;
					outcome.attempts = 1;
					SetError(simple_format("Failed to download % package: unknown error", kind));
					logWrite(LogLevel::error, 0, simple_format("failed to download % package, unknown error, ele: %", kind, ele.dump()), 0);
				}
				if (outcome.ok) {
					fs::path ymlPath = fs::path(this->GetLinuxEngineFolder()) / fs::path(url).filename();
					auto verifyMode = cleanupMode == CleanupMode::ASYNC ? EngineManager::VerifyMode::ASYNC : EngineManager::VerifyMode::SYNC;
					std::string verifyError;
					EngineManager::UpdatePackageStatus(fs::path(url).filename().string(), ymlPath, verifyMode, &verifyError);
					if (verifyMode == EngineManager::VerifyMode::SYNC && !verifyError.empty()) {
						SetError(verifyError);
					}
					logWrite(LogLevel::info, 0, simple_format("Successfully downloaded % package from %", kind, url), nullptr);
				} else if (outcome.stopped) {
					logWrite(LogLevel::info, 0, simple_format("Download stopped, % package not downloaded: %", kind, url), nullptr);
				} else {
					++failedPackages;
					logWrite(LogLevel::error, 0, simple_format("Failed to download % package from %", kind, url), nullptr);
					RecordFailure(ele, kind, outcome);
				}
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

	// FD-8472: only when a package failed; a run with nothing (left) to download is not failed by a disconnect
	// that came while it ended.
	if (failedPackages > 0 && !NetworkMonitor::IsInternetAvailable()) {
		SetError("Network Failed");
	}
}

// FD-8495: the Windows definitions download was one lambda (the worker) holding another one (the package);
// both are member functions now, the code is the same.
void OnlineUpdater::RemoveOldWindowsPackage(std::string_view fileId) const {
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
}

void OnlineUpdater::DownloadWindowsPackage(const json11::Json &ele, const std::string &engine_id, const std::string &updates_dir, const std::string &rootUrl, CleanupMode cleanupMode, std::atomic<uint16_t> &failedPackages) {
	// FD-6454: bail before any work in case stop was requested
	// after this task was already queued.
	if (_stopDownload.load()) return;
	try {
		// FD-8472: tried up to engine_download::kAttempts times; a package left failing is kept for the UI.
		// An exception while downloading (a package description without archive.url, say) fails the package like any
		// other failure; one from the check after a download does not make a downloaded package a failed one.
		const auto downloadWithRetry = [&](const std::string &kind, const std::string &yml_url, const std::function<bool(engine_download::Outcome &)> &download) {
			engine_download::Outcome outcome;
			try {
				outcome = DownloadWithRetry(yml_url, download);
			} catch (const std::exception &e) {
				logError(simple_format("Exception in licensed % download for %: %", kind, engine_id, e.what()), 0);
				outcome.unexpected = true;
				outcome.attempts = 1;
				SetError(simple_format("Failed to download % %: %", engine_id, kind, e.what()));
			}
			if (!outcome.ok && !outcome.stopped) {
				++failedPackages;
				RecordFailure(ele, kind, outcome);
			}
			return outcome.ok;
		};

		const std::string engine_yml_url = ele["engine_url"].string_value();
		if (!engine_yml_url.empty() && !downloadWithRetry("engine", engine_yml_url, [&](engine_download::Outcome &o) {
				return Downloader().DownloadWindowsEngine(engine_yml_url, updates_dir, rootUrl, o);
			})) {
			logWrite(LogLevel::error, 0, simple_format("Definitions not updated: engine package % is not ready", UrlFileName(engine_yml_url)), nullptr);
			return;
		}
		if (ele["database_url"].string_value().empty())
			return; // FD-8530: only the engine package was outdated

		std::string fileId = engine_id + "-" + "database";
		RemoveOldWindowsPackage(fileId);
		// Download database descriptor YAML
		const std::string db_yml_url = ele["database_url"].string_value();
		const std::string db_yml_path = updates_dir + "/" + UrlFileName(db_yml_url);

		if (downloadWithRetry("database", db_yml_url, [&](engine_download::Outcome &o) {
				return Downloader().DownloadWindowsPackageFiles("database", engine_id, updates_dir, db_yml_url, db_yml_path, rootUrl, o);
			})) {
			auto verifyMode = cleanupMode == CleanupMode::ASYNC ? EngineManager::VerifyMode::ASYNC : EngineManager::VerifyMode::SYNC;
			std::string verifyError;
			EngineManager::UpdatePackageStatus(UrlFileName(db_yml_url), db_yml_path, verifyMode, &verifyError);
			if (verifyMode == EngineManager::VerifyMode::SYNC && !verifyError.empty()) {
				SetError(verifyError);
			}
		}
	} catch (const std::exception &e) {
		logError(simple_format("Exception in licensed DB download for %: %", engine_id, e.what()), 0);
	}
}

void OnlineUpdater::DownloadWindowsEnginePackages(const std::string &rootUrl, const json11::Json::array &windowsPackages, CleanupMode cleanupMode) {
	std::scoped_lock lg(_mwindows);

	using namespace EngineManager;

    std::string updates_dir = this->GetWindowsAvDatabaseFolder();
    CreateFolderIfMissing(updates_dir);

	// FD-6454 (Copilot review): atomic because multiple worker tasks increment it.
	std::atomic<uint16_t> failedPackages{ 0 };
	auto workers = boost::asio::thread_pool(3);
	for (const auto &ele : windowsPackages) {
		// FD-6454: skip queuing further work once a stop has been requested.
		if (_stopDownload.load()) {
			break;
		}
		std::string engine_id = ele["engine_id"].string_value();
		boost::asio::post(workers, [this, ele, engine_id, updates_dir, &failedPackages, rootUrl, cleanupMode]() {
			DownloadWindowsPackage(ele, engine_id, updates_dir, rootUrl, cleanupMode, failedPackages);
		});
    }
	workers.join();

	// FD-8472: only when a package failed; a run with nothing (left) to download is not failed by a disconnect
	// that came while it ended.
	if (failedPackages > 0 && !NetworkMonitor::IsInternetAvailable()) {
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
	// FD-8472: a new run reports none of the last run's failures.
	{
		std::lock_guard lg(_mFailures);
		_runSource = OnlineUpdater::updateSource == UpdateSource::CENTRAL_MGMT ? "central_management" : "opswat_update_server";
		_failedPackages.clear();
	}
	_networkWaitRanOut.store(false);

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
	// FD-8488.1: the outcome is kept when this attempt ends, whichever way it ends (an exception is a failure), and not
	// when it starts: while it runs, the Engines page goes on with the previous outcome. FD-8836.1: with the source this
	// attempt asked (none when it ended before choosing one).
	bool downloaded = false;
	EngineManager::CatalogSource source;
	const struct KeepOutcome {
		std::mutex &mutex;
		CatalogCheck &latest;
		const bool &downloaded;
		const EngineManager::CatalogSource &source;
		~KeepOutcome()
		{
			std::lock_guard lg(mutex);
			latest = { downloaded ? CatalogDownload::Downloaded : CatalogDownload::Failed, source };
		}
	} keepOutcome{ _mCatalogCheck, _latestCatalogCheck, downloaded, source };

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
	curl.setopt<uint32_t>(CURLOPT_FOLLOWLOCATION, 1L);
	// Bound this network call so a slow CM doesn't stall callers.
	curl.setopt<uint32_t>(CURLOPT_CONNECTTIMEOUT, 5L);
	curl.setopt<uint32_t>(CURLOPT_TIMEOUT, 5L);
    curl.setopt<std::ostream*>(CURLOPT_WRITEDATA, &resBody);
	std::string url;
    switch (updateSource) {
        case UpdateSource::UPDATE_DL:
			url = OpswatUpdateDl::ROOT_URL + "metadescriptor";
			source.kind = "opswat_update_server";
            break;
        case UpdateSource::CENTRAL_MGMT:
			url = CentralManagementUpdate::ROOT_URL + "console/metadescriptor";
			source.kind = "central_management";
            break;
        default:
            logWrite(LogLevel::error, 0, "Unknown update source", {});
            throw(std::runtime_error("Unknown update source"));
            break;
    }
	source.host = EngineManager::CatalogSourceHost(url);
	tls_peer::Apply(curl, url); // FD-8949
	curl.setopt<const char *>(CURLOPT_URL, url.c_str());
    //curl.setopt<const char*>(CURLOPT_URL, "https://update.dl.opswat.com/metadescriptor");
    curl.setopt<const char*>(CURLOPT_CUSTOMREQUEST, "GET");
    auto retCode = tls_peer::Request(curl, url);
	logWrite(LogLevel::info, 0, simple_format("Get metadescriptor from % finished with curl code: %, http code: %", url, retCode.first, retCode.second), nullptr);
	resBody.close();
	if (!HCurl::isSuccessfullyRequest(retCode)) {
		return false;
	}
	downloaded = staged.publish();
	return downloaded;
}

OnlineUpdater::CatalogCheck OnlineUpdater::LatestCatalogCheck() const
{
	std::lock_guard lg(_mCatalogCheck);
	return _latestCatalogCheck;
}

OnlineUpdater::CatalogDownload OnlineUpdater::LatestCatalogDownload() const
{
	return LatestCatalogCheck().download;
}

bool OnlineUpdater::LatestCatalogDownloaded() const
{
	return LatestCatalogDownload() == CatalogDownload::Downloaded;
}

// FD-8488.1: the value GET /dashboard sends as engines.catalog_download.
const char *OnlineUpdater::CatalogDownloadName(CatalogDownload download)
{
	switch (download) {
	case CatalogDownload::Downloaded:
		return "downloaded";
	case CatalogDownload::Failed:
		return "failed";
	default:
		return "none";
	}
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
			// FD-8472: what the UI shows of a package that cannot be downloaded: the engine (its name as the Engines page
			// shows it), and for each package the version on this PC and the one the server offers. Kept apart from the
			// keys the download reads ("engine_id" is not set here, the Windows download reads it). A newer generation
			// is offered under a new id: its failure goes on the row of the generation this PC holds, and also names the
			// generation offered. When one of its packages arrives, the clean-up removes the held row and the offered one is
			// left; and a version alone does not tell the two generations apart.
			const auto rowId = engine_download::RowOf(engineId, fsEngineInfo);
			const auto fsInfo = fsEngineInfo.count(rowId) ? fsEngineInfo.at(rowId) : json11::Json();
			const auto fsName = fsInfo["engine"]["name"].string_value().empty() ? fsInfo["database"]["name"].string_value() : fsInfo["engine"]["name"].string_value();
			tempObj["report"] = json11::Json::object{
				{ "engine_id", rowId },
				{ "offered_id", engineId },
				{ "name", fsName.empty() ? engineId.substr(0, engineId.find('_')) : fsName },
				{ "engine", json11::Json::object{ { "kept", fsInfo["engine"]["version"].string_value() }, { "new", engineVersion } } },
				{ "database", json11::Json::object{ { "kept", fsInfo["database"]["version"].string_value() }, { "new", databaseVersion } } },
			};
			// FD-8530: a Windows engine's package too, for In-Session Scan (it used to take definitions only).
			if (!ele["engine_url"].string_value().empty() && shouldDownload(engineVersion, "engine", engineId)) {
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
    // FD-8682: bytes per second, by the same name, for each archive whose speed is known.
    json11::Json::object speedInfo;
    {
        std::lock_guard<std::mutex> lock(_mDownloadProgressData);
        for (auto& [filename, transfer] : _downloadProgressData) {
            progressInfo[filename] = transfer.percent;
            if (transfer.bytesPerSecond)
                speedInfo[filename] = *transfer.bytesPerSecond;
        }
    }
    // FD-8495: the files being staged now, as "<name>" for "<name>.part".
    json11::Json::array stagedInfo;
    for (const auto& name : _staged.Names())
        stagedInfo.push_back(name);
    json11::Json::object info;
    info["state"] = state;
    info["progress"] = progressInfo;
    info["speed"] = speedInfo;
    info["staged"] = stagedInfo;
    // FD-8472: the packages the last run could not download (null when none), by engine name, the engine package
    // before its database, so every poll lists them in the same order.
    {
        std::lock_guard<std::mutex> lock(_mFailures);
        if (_failedPackages.empty()) {
            info["failure"] = nullptr;
        } else {
            auto packages = _failedPackages;
            const auto order = [](const json11::Json &p) {
                return std::make_tuple(p["name"].string_value(), p["engine_id"].string_value(), p["kind"].string_value() == "engine" ? 0 : 1);
            };
            std::sort(packages.begin(), packages.end(), [&order](const json11::Json &a, const json11::Json &b) { return order(a) < order(b); });
            info["failure"] = json11::Json::object{ { "source", _runSource }, { "packages", packages } };
        }
    }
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
