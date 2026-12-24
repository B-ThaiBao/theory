#include "precomp.h"
#include "Upgrade.h"
#include "Hcurl.h"
#include "Utils.h"
#include "SignYaml.h"
#include "PublicKey.h"
#include "NetworkMonitor.h"
#include "UpdateCheckLogic.h"
#include <execution>

namespace {
// FD-8086: records a response's Location header into `userdata` (a std::string*), for the redirects
// that are followed by hand when downloading from Central Management.
size_t CaptureLocationHeader(char *buffer, size_t size, size_t nitems, void *userdata) {
    const size_t len = size * nitems;
    constexpr std::string_view kName = "location:";
    if (len > kName.size()) {
        std::string_view line(buffer, len);
        bool match = true;
        for (size_t i = 0; i < kName.size(); ++i) {
            if (std::tolower(static_cast<unsigned char>(line[i])) != kName[i]) { match = false; break; }
        }
        if (match) {
            auto value = line.substr(kName.size());
            while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) value.remove_prefix(1);
            while (!value.empty() && (value.back() == '\r' || value.back() == '\n')) value.remove_suffix(1);
            *reinterpret_cast<std::string *>(userdata) = std::string(value);
        }
    }
    return len;
}
} // namespace

namespace fs = std::filesystem;
using namespace HCurl;

Upgrade::Upgrade() : _dlprogress{ 0 }, _state{ Upgrade::State::idle }, _stop{ false }
{}

bool Upgrade::TrySetDownloadDriveImageRunning() {
    bool expected = false;
    return _download_drive_image_running.compare_exchange_strong(expected, true);
}

void Upgrade::UpdateLatestVersion()
{
    auto retVal = GetManifestFile();
    LogIfManifestStale(retVal, "UpdateLatestVersion");
    if (retVal["http_code"].int_value() == 200 && retVal["curl_code"].int_value() == 0) {
        // FD-8036: what the server offers, which is the check manifest -- not the run manifest,
        // which describes whatever package is currently sitting in upgrade/.
        _latestVersion = GetDDpkgVersion(GetOfferedManifestPath());
    }
}

std::string Upgrade::GetLatestVersion() const
{
    return _latestVersion;
}

void Upgrade::ClearProgress() {
    _dlprogress = 0;
    _error.clear();
}

void Upgrade::SetProgress(double progress) {
    _dlprogress = progress;
}

json11::Json Upgrade::GetProgress() const {
	return json11::Json::object{
		{ "progress", _dlprogress }, { "status", UpgradeStateMap.at(_state) }, { "content", _title }, { "error", _error }};
	}

json11::Json Upgrade::GetDownloadDriveImageStandardStatus() const {
    using namespace dtkapi;
    Task task;
    task._name = TaskNames::download_drive_image;
    auto progress = GetProgress();
    std::string status_str = progress["status"].string_value();
    int percentage = static_cast<int>(progress["progress"].number_value());
	auto error_msg = progress["error"].string_value();
    task._state._percentage = std::min(100, std::max(0, percentage));
    task._state._step = TaskSteps::upgrading_drive_image;

	auto makeMsg = [&](const std::string &action) {
		return status_str.empty()
				? action + " Drive Upgrade..."
				: status_str + " Drive Upgrade";
	};

	if (status_str == "Failed") {
		task._state._estatus = dtkapi::State::EStatus::FAILED;
		task._state._message = error_msg;
    }

	if (_download_drive_image_running) {
		static const std::unordered_map<std::string, std::string_view> stepMap {
			{ "Idle", TaskSteps::checking_drive_image },
			{ "Upgrading", TaskSteps::upgrading_drive_image },
			{ "Downloading", TaskSteps::download_drive_image },
			{ "Verifying", TaskSteps::verifying_drive_image },
			{ "Copying", TaskSteps::copy_drive_image }
		};

		auto it = stepMap.find(status_str);
		if (it != stepMap.end()) {
			task._state._step = it->second;
			task._state._estatus = dtkapi::State::EStatus::PROCESSING;
			task._state._message = "";
		}
	} else if (status_str == "Copied") {
		task._state._step = TaskSteps::copy_drive_image;
		task._state._estatus = dtkapi::State::EStatus::WAITING_FOR_REMOVE;
		task._state._message = "Up to Date";
	} else if (status_str == "Finishing") {
		task._state._step = TaskSteps::finish_drive_image;
		task._state._estatus = dtkapi::State::EStatus::WAITING_FOR_REMOVE;
		task._state._message = "Up to Date";
    }
	//logWrite(LogLevel::error, 0, simple_format("[GetDownloadDriveImageStandardStatus]"), task.GetJson());
    return task.GetJson();
}

std::string Upgrade::GetUpgradeUrl() {
    //return "http://127.0.0.1:8080/";
    if (fs::exists(fs::path("upgrade_url"))) {
        std::ifstream input("upgrade_url", std::ios::binary);
        std::string url{};
        if (input.is_open()) {
            std::getline(input, url, '\n');
            input.close();
            return url;
        }
    }
    return std::string((std::getenv("OPSWAT_UPGRADE_URL") == nullptr) ? "https://installer-cdn.opswat.com/MD_Drive/3.0/update_infra/main/" : std::getenv("OPSWAT_UPGRADE_URL"));
}

std::string Upgrade::GetUpgradeUrlNvme() {
    return GetUpgradeUrl() + "nvme/";
}

void Upgrade::LogIfManifestStale(const json11::Json::object &checkResult, const char *caller)
{
    /* FD-8036: a check that reached the server but could not place the file leaves the PREVIOUS
       answer on disk, and `http_code` still says 200 -- deliberately, so the offline ribbon stays
       off a working connection. Without this line nothing anywhere says the versions being read
       are the old ones, which would make a stale plan look like a fresh one. */
    const auto result = json11::Json(checkResult);
    if (result["http_code"].int_value() != 200)
        return;
    const auto published = result["published"];
    if (published.is_bool() && !published.bool_value()) {
        logError(simple_format("[%] the update check succeeded but its manifest could not be"
            " written; the versions below are from the previous check", caller), 0);
    }
}

std::string Upgrade::GetCheckManifestPath()
{
    return std::string(UPGRADE_FOLDER) + "mdd-dd.check.yml";
}

std::string Upgrade::GetRunManifestPath()
{
    return std::string(UPGRADE_FOLDER) + "mdd-dd.yml";
}

std::string Upgrade::GetOfferedManifestPath()
{
    /* FD-8036: the check manifest is the answer, but it only exists once this build has run a
       check. A toolkit that has just replaced an older one inherits upgrade/mdd-dd.yml and no
       check file, and reading "" from the missing file would hide a package that is already
       downloaded and ready -- until some later check happened to succeed. So the run manifest
       stands in until a check writes a real one. */
    std::error_code ec;
    const auto checkPath = GetCheckManifestPath();
    if (fs::exists(checkPath, ec) && fs::file_size(checkPath, ec) > 0)
        return checkPath;
    return GetRunManifestPath();
}

cm_image::Source Upgrade::ImageSource() const
{
    std::lock_guard<std::mutex> lg(_mSource);
    return _source;
}

bool Upgrade::GetCmSource(cm_image::Eligibility &cm) const
{
    std::lock_guard<std::mutex> lg(_mSource);
    if (_source != cm_image::Source::Cm)
        return false;
    cm = _cm;
    return true;
}

bool Upgrade::AdoptCheckManifestForRun(std::string &error)
{
    const auto checkPath = GetCheckManifestPath();
    const auto runPath = GetRunManifestPath();
    std::error_code ec;
    if (!fs::exists(checkPath, ec) || fs::file_size(checkPath, ec) == 0) {
        // Nothing to adopt. The run manifest already in place is the best answer there is -- it is
        // what an inherited package was fetched against -- so it is left alone rather than cleared.
        if (fs::exists(runPath, ec) && fs::file_size(runPath, ec) > 0)
            return true;
        error = "No update manifest to download against. Please check for updates again.";
        logError(simple_format("[AdoptCheckManifestForRun] no usable manifest at % or %", checkPath, runPath), 0);
        return false;
    }
    const auto staging = runPath + ".part";
    fs::copy_file(checkPath, staging, fs::copy_options::overwrite_existing, ec);
    if (ec || !Utils::PublishFile(staging, runPath)) {
        fs::remove(staging, ec);
        error = "Could not prepare the update. Please try again.";
        logError(simple_format("[AdoptCheckManifestForRun] could not place % as %", checkPath, runPath), 0);
        return false;
    }
    return true;
}

/* FD-8036: a check writes its OWN file and never the run manifest.
 *
 * Two things made the old shape harmful. DownloadFile opens the target with std::ofstream, which
 * truncates it before curl even runs -- so a check that could not reach the server left
 * upgrade/mdd-dd.yml empty, and the package waiting beside it, perfectly good, then failed
 * verification against a zero-byte manifest ("downloaded package is incomplete or does not match
 * the manifest"). And the state machine that was there to prevent the overlap reported being busy
 * as being offline: it returned an error object with no http_code, callers compared that to 200,
 * and the dashboard said "Cannot contact OPSWAT update server" while the network was fine.
 *
 * Writing somewhere else removes the conflict with the RUN rather than arbitrating it: a check no
 * longer disturbs what a download is measured against, because the download was given its own copy
 * of the manifest when it started, in AdoptCheckManifestForRun above. Not quite "a check may run at
 * any moment": a check holding its .part open inside upgrade/ can still make the install's
 * rename of that folder fail, which is why that rename retries.
 *
 * Checks still have to be serialised against EACH OTHER, which is the one thing the old gate did
 * usefully. Several callers can reach here at once -- the launch check, opening the Updates screen,
 * UpdateLatestVersion -- and they all write one staging file, so without the lock they interleave
 * and one publishes what the other half-wrote. A plain mutex says that and nothing else, unlike a
 * state machine that also had opinions about downloads.
 *
 * Staged through a .part file for the same reason the truncation was a problem: a failed check
 * must leave the last good answer standing, not erase it. */
json11::Json::object Upgrade::GetManifestFile(const cm_image::Eligibility *cm)
{
    static std::mutex check_mutex;
    std::lock_guard<std::mutex> guard(check_mutex);

    std::string cmFallback; // why CM was set aside, when it was tried first
    if (cm != nullptr && cm->eligible) {
        std::error_code cmEc;
        fs::create_directory(fs::path(UPGRADE_FOLDER), cmEc);
        const auto cmStoredPath = GetCheckManifestPath();
        const auto cmStagingPath = cmStoredPath + ".part";
        const auto cmCheck = cm_image::CheckImage(*cm, cmStagingPath);
        logWrite(LogLevel::info, 0, simple_format("[GetManifestFile] CM image check: %", cmCheck.detail), nullptr);
        using Result = cm_image::ImageCheck::Result;
        // A manifest that does not read as a drive-image manifest has no version in it, and every
        // later step would then treat that as "nothing on offer" without ever saying why.
        if (cmCheck.result == Result::UseCm && GetDDpkgVersion(cmStagingPath).empty()) {
            logError("[GetManifestFile] CM served a manifest with no drive image version; using the update server", 0);
            cmFallback = "Central Management's image manifest has no drive image version";
            fs::remove(cmStagingPath, cmEc);
        } else if (cmCheck.result == Result::UseCm) {
            const bool published = Utils::PublishFile(cmStagingPath, cmStoredPath);
            fs::remove(cmStagingPath, cmEc);
            if (published) {
                std::lock_guard<std::mutex> lg(_mSource);
                _source = cm_image::Source::Cm;
                _cm = *cm;
            }
            // Same reading as the update-server path below: CM answered, so the offline ribbon stays
            // off; `published` says whether the manifest on disk is the new one.
            return json11::Json::object{{"http_code", 200}, {"curl_code", 0}, {"published", published}};
        }
        if (cmCheck.result == Result::NoImage) {
            // CM is the source of truth for these drives and has nothing newer: a check manifest left by
            // an earlier check -- against the update server, or against CM before it lost the image --
            // must not keep offering a version CM no longer stands behind. A package already downloaded
            // is another matter: GetOfferedManifestPath still reads its run manifest, so it stays
            // installable (FD-8036) -- it is verified against its own manifest before it is installed.
            fs::remove(cmStoredPath, cmEc);
            fs::remove(cmStagingPath, cmEc);
            std::lock_guard<std::mutex> lg(_mSource);
            _source = cm_image::Source::Cm;
            _cm = *cm;
            return json11::Json::object{{"http_code", 200}, {"curl_code", 0}, {"published", true}, {"cm_no_image", true}};
        }
        fs::remove(cmStagingPath, cmEc);
        // Fallback: CM could not be used, so this is today's check against the update server.
        if (cmFallback.empty())
            cmFallback = cmCheck.detail;
    }
    auto url = GetUpgradeUrl();
    if (url.empty()){
        // No request was made, so there is no status to report and the cause is configuration, not the network.
        json11::Json::object noUrl{{"http_code", 0}, {"curl_code", 0}, {"error", "No update server address is configured, so the update check could not be completed."}};
        if (!cmFallback.empty())
            noUrl["cm_fallback"] = cmFallback;
        return noUrl;
    }
    url += "mdd-dd.yml";

    std::error_code ec;
    fs::create_directory(fs::path(UPGRADE_FOLDER), ec);
    const auto storedPath = GetCheckManifestPath();
    const auto stagingPath = storedPath + ".part";

    // FD-8140: a check that never reached the server is tried again before it is reported, so a few
    // seconds without network at launch do not leave the "check the internet" ribbon up. Each attempt
    // rewrites the staging file from the start (DownloadFile truncates it).
    json11::Json::object retVal;
    update_check::RetryWhileUnreachable(
        [&] {
            retVal = DownloadFile(url, stagingPath);
            return json11::Json(retVal)["curl_code"].int_value();
        },
        update_check::kAttempts, update_check::kPause,
        [&](int failedCode, int nextAttempt) {
            logWrite(LogLevel::warn, 0, simple_format("[GetManifestFile] % not reached (curl code %: %), trying again, attempt %",
                url, failedCode, HCurl::curlErrorMessage(static_cast<CURLcode>(failedCode)), nextAttempt), nullptr);
        });
    /* FD-8036: both statuses, not just the HTTP one. curl reports a response that stopped early --
       a short read against the declared Content-Length -- as CURLE_PARTIAL_FILE while the status
       line still says 200, and publishing that truncated body would overwrite a good manifest with
       half of one. UpdateLatestVersion already required both; this now agrees with it. */
    const auto result = json11::Json(retVal);
    const bool ok = result["http_code"].int_value() == 200 && result["curl_code"].int_value() == 0;
    if (!cmFallback.empty())
        retVal["cm_fallback"] = cmFallback;
    if (!ok) {
        fs::remove(stagingPath, ec);
        return retVal;
    }

    if (!Utils::PublishFile(stagingPath, storedPath)) {
        fs::remove(stagingPath, ec);
        /* Still reported with the HTTP result it actually got. The server was reached and answered
           200; only the local publish lost. Calling that "cannot contact the update server" is the
           very confusion this ticket exists to remove -- it would put the offline ribbon on screen
           over a working connection. `published` says what really happened, for a caller that
           cares that the manifest on disk is the previous one. */
        retVal["published"] = false;
        return retVal;
    }
    retVal["published"] = true;
    {
        // FD-8086: the source changes only when this check actually replaced the manifest. A check
        // that failed leaves the last good manifest standing, and the package must keep coming from
        // wherever that manifest came from.
        std::lock_guard<std::mutex> lg(_mSource);
        _source = cm_image::Source::Cdn;
        _cm = cm_image::Eligibility{};
    }
    return retVal;
}

std::string Upgrade::DescribeCheckFailure(const json11::Json::object &check)
{
    const auto result = json11::Json(check);
    const std::string configError = result["error"].string_value();
    if (!configError.empty()) {
        const std::string reason = result["cm_fallback"].string_value();
        return (reason.empty() ? std::string() : reason + ", so the OPSWAT update server was tried instead. ") + configError;
    }
    const int curlCode = result["curl_code"].int_value();
    long httpCode = result["http_code"].int_value();
    std::string transport;
    if (curlCode != 0) {
        // The server was never reached; the HTTP status curl leaves behind describes nothing.
        httpCode = 0;
        transport = HCurl::curlErrorMessage(static_cast<CURLcode>(curlCode));
    }
    return cm_image::DescribeUpdateCheckFailure(httpCode, transport, result["cm_fallback"].string_value());
}

std::string Upgrade::GetUpgradeFolder() {
    return std::string(UPGRADE_FOLDER);
}

std::string Upgrade::GetUpgradeImg() {
    return std::string(UPGRADE_IMG);
}

/* nvme */
std::string Upgrade::GetUpgradeFolderNvme() {
    return std::string(UPGRADE_FOLDER_NVME);
}

std::string Upgrade::GetUpgradeImgNvme() {
    return std::string(UPGRADE_IMG_NVME);
}

void Upgrade::SetState(Upgrade::State state) {
    std::lock_guard<std::mutex> lg(_mState);
    _state = state;
}

void Upgrade::SetTitle(const std::string& title) {
    _title = title;
}

void Upgrade::Stop() {
    _stop.store(true);
}

json11::Json::object Upgrade::DownloadFile(const std::string& url, const std::string& stored_path) {
    std::ofstream resBody(stored_path, std::ios::binary);
    json11::Json::object retObj{};
    Easy curl;
    curl.set_default_options();
	curl.set_header_no_cache();
    curl.setopt<uint32_t>(CURLOPT_SSL_VERIFYPEER, 0);
    curl.setopt<uint32_t>(CURLOPT_SSL_VERIFYHOST, 0);
    curl.setopt<std::ostream*>(CURLOPT_WRITEDATA, &resBody);
    curl.setopt<const char*>(CURLOPT_URL, url.c_str());
    curl.setopt<const char*>(CURLOPT_CUSTOMREQUEST, "GET");
    curl.setopt<uint32_t>(CURLOPT_FOLLOWLOCATION, 1L);
    auto [curl_code, http_code] = curl.request();
	retObj.insert({ "http_code", http_code });
    retObj.insert({ "curl_code", curl_code });
    resBody.close();
    return retObj;
}

json11::Json::object Upgrade::DownloadFileWithProgress(const std::string& url, const std::string& stored_path, const cm_image::Eligibility* cm) {
    static std::unordered_map<Upgrade::State, Upgrade::State> transition = {
        {Upgrade::State::idle, Upgrade::State::downloading},
		{Upgrade::State::checking, Upgrade::State::downloading },
        {Upgrade::State::upgrading, Upgrade::State::downloading},
        {Upgrade::State::downloading, Upgrade::State::idle},
        {Upgrade::State::failed, Upgrade::State::downloading}
    };
    TransitionResult output = TransitionTo(transition, Upgrade::State::downloading);
    if (!output.first) {
        logWrite(LogLevel::info, 0, "", output.second);
        return {};
    }

    //Utils::RemoveAll(UPGRADE_IMG);
    //_dlprogress = 0;
    _stop.store(false);
    auto downloadProgressLambda = [this](curl_off_t current, curl_off_t total) -> bool {
		if (total <= 1024)
			return !_stop;
        auto progress = std::floor(100 * static_cast<double>(current) / static_cast<double>(total));
        _dlprogress = progress;
        return (_stop ? false : true);
    };
    auto downloadProgress = static_cast<Easy::ProgressFunction>(downloadProgressLambda);
    std::string current_url = url;
    CURLcode curl_code = CURLE_OK;
    Easy::HTTPCode http_code = 0;
    for (int hop = 0; ; ++hop) {
        // Re-opened (truncated) on every hop: a redirect's own body is not part of the download.
        std::ofstream resBody(stored_path, std::ios::out | std::ios::binary | std::ios::trunc);
        if (!resBody.good()) {
            logWrite(LogLevel::error, 0, "[DownloadFileWithProgress] ofsteam is not good", stored_path);
            return json11::Json::object{{ "success", false }};
        }
        Easy curl;
        curl.set_default_options();
        curl.setopt<uint32_t>(CURLOPT_SSL_VERIFYPEER, 0);
        curl.setopt<uint32_t>(CURLOPT_SSL_VERIFYHOST, 0);
        curl.setopt<std::ostream*>(CURLOPT_WRITEDATA, &resBody);
        curl.setopt<const char*>(CURLOPT_URL, current_url.c_str());
        curl.setopt<const char*>(CURLOPT_CUSTOMREQUEST, "GET");
        curl.setopt<uint32_t>(CURLOPT_LOW_SPEED_LIMIT, 128);
        curl.setopt<uint32_t>(CURLOPT_LOW_SPEED_TIME, 60L);
        curl.setopt<curl_xferinfo_callback>(CURLOPT_XFERINFOFUNCTION, Easy::progress_callback);
        curl.setopt<void*>(CURLOPT_XFERINFODATA, reinterpret_cast<void*>(&downloadProgress));
        curl.setopt<bool>(CURLOPT_NOPROGRESS, FALSE);

        curl_slist *cm_headers = nullptr;
        std::string location;
        if (cm == nullptr) {
            // Enable following redirects
            curl.setopt<uint32_t>(CURLOPT_FOLLOWLOCATION, 1L);
        } else {
            // FD-8086: from Central Management, redirects are followed here instead. curl would send
            // the api-key to whatever host a redirect names; this sends it only while the link is
            // still on CM's own origin.
            curl.setopt<uint32_t>(CURLOPT_FOLLOWLOCATION, 0L);
            curl.setopt<curl_write_callback>(CURLOPT_HEADERFUNCTION, CaptureLocationHeader);
            curl.setopt<void*>(CURLOPT_HEADERDATA, &location);
            if (cm_image::IsSameOrigin(current_url, cm->cmUrl)) {
                for (const auto &h : cm_image::AuthHeaders(*cm))
                    cm_headers = curl_slist_append(cm_headers, h.c_str());
                curl.setopt<curl_slist*>(CURLOPT_HTTPHEADER, cm_headers);
            }
        }

        const auto ret = curl.request();
        curl_slist_free_all(cm_headers);
        resBody.close();
        curl_code = ret.first;
        http_code = ret.second;

        if (cm == nullptr || curl_code != CURLE_OK || !cm_image::IsRedirectStatus(static_cast<long>(http_code)))
            break;
        const std::string next = cm_image::ResolveRedirect(current_url, location);
        if (next.empty() || hop >= 3) {
            logWrite(LogLevel::error, 0, "[DownloadFileWithProgress] redirect refused or too many hops", {});
            curl_code = CURLE_TOO_MANY_REDIRECTS;
            http_code = 0;
            break;
        }
        current_url = next;
    }
    json11::Json::object retObj{
        {"success", HCurl::isSuccessfullyRequest({ curl_code , http_code}) },
        { "http_code", http_code },
        { "curl_code", curl_code },
    };
    output = TransitionTo(transition, Upgrade::State::idle);
    if (!output.first) {
        retObj["success"] = false;
        return retObj;
    }
    return retObj;
}

std::string Upgrade::GetDDpkgVersion(std::string yml_path) {
    try {
        YAML::Node root = YAML::LoadFile(yml_path);
        return root["dd_file"][0]["version"].as<std::string>();
    }
    catch (const std::exception&) {
        return "";
    }
}

bool Upgrade::ParseMddPkgYaml(const std::string& yml_path, MddPkgYamlFirstFile& out)
{
    out = {};
    try {
        YAML::Node root = YAML::LoadFile(yml_path);
        auto files = root["files"];
        if (!files.IsSequence() || files.size() == 0)
            return false;
        const YAML::Node& first = files[0];
        if (!first["sha256"].IsDefined())
            return false;
        out.sha256 = first["sha256"].as<std::string>();
        if (first["path"].IsDefined())
            out.path = first["path"].as<std::string>();
        if (first["version"].IsDefined())
            out.version = first["version"].as<std::string>();
        return true;
    }
    catch (const YAML::Exception&) {
        return false;
    }
    catch (const std::exception&) {
        return false;
    }
}

std::string Upgrade::GetMddPkgVersionFromYaml(const std::string& yml_path)
{
    try {
        YAML::Node root = YAML::LoadFile(yml_path);
        auto files = root["files"];
        if (!files.IsSequence() || files.size() == 0)
            return {};
        const YAML::Node& ver = files[0]["version"];
        return ver.IsDefined() ? ver.as<std::string>() : std::string{};
    }
    catch (const std::exception&) {
        return {};
    }
}

namespace {

std::string FirstThreeDottedVersionSegments(const std::string& version)
{
    if (version.empty())
        return {};
    unsigned dots = 0;
    for (size_t i = 0; i < version.size(); ++i) {
        if (version[i] == '.') {
            ++dots;
            if (dots == 3)
                return version.substr(0, i);
        }
    }
    return version;
}

} // namespace

std::string Upgrade::DownloadMddPkgYmlVersionPrefix(const std::string& yml_url, const std::string& yml_path)
{
    Upgrade downloader;
    auto dl = downloader.DownloadFile(yml_url, yml_path);
    if (dl["http_code"].int_value() != 200 || dl["curl_code"].int_value() != 0)
        return {};
    return GetMddPkgVersionFromYaml(yml_path);
}

std::string Upgrade::StateToString(Upgrade::State state) const{
    return UpgradeStateMap.at(state);
}

std::string Upgrade::CurrentState() const {
    return UpgradeStateMap.at(_state);
}

Upgrade::TransitionResult Upgrade::TransitionTo(const std::unordered_map<Upgrade::State, Upgrade::State>& transition_map, Upgrade::State next_state)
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
        output["error_detail"] = simple_format("Cannot transite from state % to %", StateToString(_state), StateToString(next_state));
        output["error"] = "The previous report sending operation has not finished yet; it is still in progress.";
        logWrite(LogLevel::info, 0, "", output);
        return { false, output };
    }
    output["success"] = simple_format("Change from state % to %", StateToString(_state), StateToString(next_state));
    _state = next_state;
    return { true, output };
}

bool Upgrade::IsDrivePackageComplete(const std::string& yamlPath, const std::string& packagePath)
{
    std::error_code ec;
    if (!fs::exists(yamlPath, ec) || !fs::exists(packagePath, ec) || !fs::is_regular_file(packagePath, ec))
        return false;
    try {
        YAML::Node root = YAML::LoadFile(yamlPath);
        auto ddFile = root["dd_file"];
        if (!ddFile.IsSequence() || ddFile.size() == 0)
            return false;
        const auto expected_size = ddFile[0]["size"].as<uintmax_t>();
        const auto actual_size = fs::file_size(packagePath, ec);
        return !ec && actual_size == expected_size;
    }
    catch (YAML::Exception&) {
        return false;
    }
}

bool Upgrade::VerifyDrivePackage(const std::string& yamlPath, const std::string& packagePath)
{
    std::string ignored;
    return VerifyDrivePackage(yamlPath, packagePath, ignored);
}

/* FD-7982.1: THE REASON, not just the verdict -- the same three families the toolkit package has.
 *
 * The files are not there to check, the manifest is not one OPSWAT signed, or the package does not
 * match the manifest that came with it. They are told apart because they call for different things:
 * the first two mean the upgrade server is serving the wrong thing, the third usually means a
 * download that was cut off, which is worth retrying on its own.
 *
 * `error` is left untouched on success. */
bool Upgrade::VerifyDrivePackage(const std::string& yamlPath, const std::string& packagePath, std::string& error)
{
    std::error_code ec;
    if (!fs::exists(yamlPath, ec) || !fs::is_regular_file(yamlPath, ec)
            || !fs::exists(packagePath, ec) || !fs::is_regular_file(packagePath, ec)) {
        error = "MetaDefender Drive image package is missing or incomplete.";
        return false;
    }
    /* The manifest has to be READABLE, not merely present. Everything below reads it -- the
     * signature check and LoadFile both open it -- and both answer a file they cannot open the
     * same way they answer one that fails to verify. Which would report an ACL, or a handle
     * someone else holds exclusively, as a manifest OPSWAT did not sign. */
    if (std::ifstream manifest_in(yamlPath); !manifest_in.good()) {
        logError(simple_format("[VerifyDrivePackage] manifest exists but cannot be read: %", yamlPath), 0);
        error = "MetaDefender Drive image package is missing or incomplete.";
        return false;
    }

    if (!VerifyGenericYamlFile(yamlPath, OpenSSLPublicKey::DriveVerificationKey())) {
        logError(simple_format("[VerifyDrivePackage] manifest failed signature check: %", yamlPath), 0);
        error = "MetaDefender Drive image manifest signature is not valid.";
        return false;
    }

    try {
        YAML::Node root = YAML::LoadFile(yamlPath);
        auto ddFile = root["dd_file"];
        if (!ddFile.IsSequence() || ddFile.size() == 0) {
            error = "MetaDefender Drive image manifest signature is not valid.";
            return false;
        }

        // Size first: a download cut off by the toolkit restart is the common case here, and
        // this settles it without hashing several gigabytes.
        const auto expected_size = ddFile[0]["size"].as<uintmax_t>();
        const auto actual_size = fs::file_size(packagePath, ec);
        if (ec || actual_size != expected_size) {
            logWrite(LogLevel::info, 0, simple_format("[VerifyDrivePackage] size mismatch, expected % got %",
                expected_size, ec ? 0 : actual_size), {});
            error = "MetaDefender Drive image package is incomplete.";
            return false;
        }

        const auto expected_sha = s2lower(ddFile[0]["sha256"].as<std::string>().c_str());
        std::ifstream ifs(packagePath, std::ios::binary);
        if (!ifs.good()) {
            error = "MetaDefender Drive image package is missing or incomplete.";
            return false;
        }
        const auto actual_sha = Utils::GetSHA256(ifs);
        if (actual_sha != expected_sha) {
            logError(simple_format("[VerifyDrivePackage] sha256 mismatch for %", packagePath), 0);
            error = "MetaDefender Drive image checksum validation failed.";
            return false;
        }
        return true;
    }
    catch (YAML::Exception& e) {
        // A manifest that will not parse, or one with no dd_file[0] to read.
        logError(simple_format("[VerifyDrivePackage] yaml exception, %", e.what()), 0);
        error = "MetaDefender Drive image manifest signature is not valid.";
        return false;
    }
}

bool Upgrade::VerifyDriveImage(const std::string& yamlPath, const std::string& zipPath)
{
    if (!fs::exists(yamlPath) || !fs::exists(zipPath) || !fs::is_directory(zipPath))
        return false;

    auto isYamlValid = VerifyGenericYamlFile(yamlPath, OpenSSLPublicKey::DriveVerificationKey());
    if (!isYamlValid)
        return false;
    std::mutex mzipFileHash;
    std::set<std::pair<std::string, std::string>> zipFileHash;
    std::set<std::pair<std::string, std::string>> yamlFileHash;
    try {
        YAML::Node root = YAML::LoadFile(yamlPath);
        auto fileDetailsList = root["files"];
        if (!fileDetailsList.IsSequence())
            return false;
        for (auto i = 0; i < fileDetailsList.size(); ++i) {
            yamlFileHash.insert({ fileDetailsList[i]["path"].as<std::string>(), fileDetailsList[i]["sha1"].as<std::string>() });
        }

        std::vector<fs::path> pathList;
        for (const auto& entry : fs::directory_iterator(zipPath)) {
            if (!entry.is_regular_file())
                continue;
            pathList.push_back(entry.path());
        }
        std::for_each(std::execution::par, pathList.begin(), pathList.end(),
            [&zipFileHash, &mzipFileHash](const fs::path& path) {
                std::ifstream ifs(path.string(), std::ios::binary);
                if (!ifs.good())
                    return;
                auto hash = Utils::GetSHA1(ifs);
                std::lock_guard<std::mutex> lock(mzipFileHash);
                zipFileHash.insert({ path.filename().string(), hash });
            });
        return (yamlFileHash == zipFileHash);
    }
    catch (YAML::Exception& ec) {
        logError(simple_format("yaml exception, %", ec.what()), 0);
        return false;
    }
}
