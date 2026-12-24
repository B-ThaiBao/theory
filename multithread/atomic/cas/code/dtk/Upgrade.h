#pragma once
#include "../../xplat/3rdparty/json11/json11.hpp"
#include "DriveAPI.h"
#include "CmImageUpdate.h"
#include <unordered_map>
#include <mutex>
#include <atomic>
#include <functional>

class Upgrade {
public:
    using TransitionResult = std::pair<bool, json11::Json::object> ;
    enum class State
    {
        idle = 0,
        checking,
        upgrading,
        downloading,
        extracting,
        copying,
		copied,
        verified,
        verifying,
        finishing,
        failed
    };

    static const auto inline UpgradeStateMap = std::unordered_map<Upgrade::State, std::string>{
        {State::idle, "Idle"},
        {State::checking, "Checking"},
		{State::upgrading, "Upgrading" },
        {State::downloading, "Downloading"},
        {State::extracting, "Extracting"},
		{State::copying, "Copying"},
		{State::copied, "Copied" },
        {State::verified, "Verified"},
        {State::verifying, "Verifying"},
		{State::finishing, "Finishing"},
        {State::failed, "Failed"}
    };
public:
    Upgrade();
    ~Upgrade() = default;
    /** FD-8086: `cm`, when it says the drives want the image from Central Management, makes the
        check ask CM10 instead of the update server. CM being unusable -- too old, unreachable,
        refusing -- falls back to the update server, exactly as without `cm`. CM having no image is
        not a failure: the result is a normal 200 with no manifest on offer, so the caller reports
        "no new image" rather than an offline server. */
    json11::Json::object GetManifestFile(const cm_image::Eligibility *cm = nullptr);
    /** FD-8086: where the manifest the last check left on disk came from. The package has to come
        from the same place, or it would be verified against a manifest that is not its own. */
    cm_image::Source ImageSource() const;
    /** FD-8086: the CM the last check was served by. False when the source is the update server. */
    bool GetCmSource(cm_image::Eligibility &cm) const;
    /** FD-8036: where a check leaves what the update server is offering --
        `upgrade/mdd-dd.check.yml`. Separate from the run manifest below, and only ever written by
        GetManifestFile. Read by everything that asks "is there something newer out there". */
    static std::string GetCheckManifestPath();
    /** FD-8036: the manifest the package currently in `upgrade/` was fetched against --
        `upgrade/mdd-dd.yml`. Written once, when a download starts, and from then on it is what
        the package is verified, extracted and installed against. A check must never touch it:
        the run needs it to stay exactly as it was when the bytes were fetched. */
    static std::string GetRunManifestPath();
    /** FD-8036: which manifest answers "what is being offered" -- the check manifest once one
        exists, the run manifest until then, so a package inherited from an older toolkit is not
        invisible until the next successful check. */
    static std::string GetOfferedManifestPath();
    /** FD-8036: logs, at the caller, when a check reached the server but could not replace the
        manifest -- so the stale versions it then reads are not mistaken for fresh ones. */
    static void LogIfManifestStale(const json11::Json::object &checkResult, const char *caller);
    /** FD-8086: what to tell the user when a check did not reach a manifest, said for what actually
        happened: the connection failed, or the server answered with an error, and -- when Central
        Management was tried first -- why it was set aside. Replaces one sentence that blamed the
        internet for every failure, including a server that had answered. */
    static std::string DescribeCheckFailure(const json11::Json::object &check);
    /** FD-8036: copies the check manifest over the run manifest, at the moment a download
        commits to it. False (with `error` set) when there is nothing to copy. */
    bool AdoptCheckManifestForRun(std::string &error);
    std::string GetUpgradeUrl();
    std::string GetUpgradeUrlNvme();
    json11::Json::object DownloadFile(const std::string& url, const std::string& stored_path);
    /** FD-8086: `cm` makes the transfer carry CM's credentials, to CM's own origin only, and follow
        redirects by hand so they are dropped the moment a link leaves it. */
    json11::Json::object DownloadFileWithProgress(const std::string& url, const std::string& stored_path, const cm_image::Eligibility* cm = nullptr);
    std::string GetDDpkgVersion(std::string yml_path);

    /** Parsed CM `mdd-pkg.yml` manifest (first document before `---`; signature block follows).
        Typical entry: path `mdd-pkg.tgz`, semver-like version, sha256. */
    struct MddPkgYamlFirstFile {
        std::string path;
        std::string version;
        std::string sha256;
    };
    /** Parses manifest document: requires `files[0].sha256`. Fills path/version when present. */
    static bool ParseMddPkgYaml(const std::string& yml_path, MddPkgYamlFirstFile& out);
    /** `files[0].version` from `mdd-pkg.yml`; empty if missing or invalid (same idea as GetDDpkgVersion for `mdd-dd.yml`). */
    static std::string GetMddPkgVersionFromYaml(const std::string& yml_path);
    /** Download manifest to `yml_path`, then return the first three dotted version segments (e.g. `4.4.4` from `4.4.4.10296`). */
    static std::string DownloadMddPkgYmlVersionPrefix(const std::string& yml_url, const std::string& yml_path);
    void ClearProgress();
    void SetProgress(double progress);
    json11::Json GetProgress() const;
    std::string GetUpgradeFolder();
    std::string GetUpgradeImg();
    /* nvme */
    std::string GetUpgradeFolderNvme();
    std::string GetUpgradeImgNvme();

    void SetState(State state);
    std::string CurrentState() const;
    void SetTitle(const std::string& title);
    void Stop();
    void UpdateLatestVersion();
    std::string GetLatestVersion() const;
    bool IsStopped() const { return _stop.load(); }
    bool TrySetDownloadDriveImageRunning();
    void SetDownloadDriveImageRunning(bool running) { _download_drive_image_running = running; }
    bool IsDownloadDriveImageRunning() const { return _download_drive_image_running.load(); }
    void SetError(const std::string& error) { _error = error; }
    std::string GetError() const { return _error; }
    json11::Json GetDownloadDriveImageStandardStatus() const;
    static bool VerifyDriveImage(const std::string& yamlPath, const std::string& zipPath);
    /** FD-7785: checks the downloaded mdd-dd.tgz against the manifest's dd_file entry, before
     *  anything is extracted from it. VerifyDriveImage checks the extracted directory instead,
     *  so it cannot answer "did this download arrive intact" -- which is what the toolkit needs
     *  after a restart, when the package may have been cut off mid-transfer. */
    static bool VerifyDrivePackage(const std::string& yamlPath, const std::string& packagePath);
    // FD-7982.1: same check, but says which of the three ways it failed.
    static bool VerifyDrivePackage(const std::string& yamlPath, const std::string& packagePath, std::string& error);
    /** Cheap "is this download complete" test: existence and the manifest's size, no hashing.
     *  The plan is recomputed on every screen open, and sha256 over a multi-gigabyte package is
     *  far too slow for that -- the full check belongs in the run, before extracting. */
    static bool IsDrivePackageComplete(const std::string& yamlPath, const std::string& packagePath);
private:
    TransitionResult TransitionTo(const std::unordered_map<State, State>& transition_map, State next_state);
    std::string StateToString(State state) const;
private:
    static constexpr auto UPGRADE_FOLDER = "upgrade/";
    static constexpr auto UPGRADE_IMG = "upgrade/mdd-pkg.dd/";
	static constexpr auto UPGRADE_FOLDER_NVME = "upgrade/nvme/";
	static constexpr auto UPGRADE_IMG_NVME = "upgrade/nvme/mdd-pkg.dd/";
    double _dlprogress;
    State _state;
    std::mutex _mState;
    std::atomic_bool _stop;
    std::atomic_bool _download_drive_image_running{ false };
    std::string _latestVersion;
    mutable std::mutex _mSource;
    cm_image::Source _source = cm_image::Source::Unknown;
    cm_image::Eligibility _cm;
    std::string _title;
    std::string _error;
};