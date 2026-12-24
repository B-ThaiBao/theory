#pragma once
#include "MsgServer.h"
#include "OCM/service/OcmService.h"
#include "UpdateDownloadProgress.h"
#include "UpgradePackageStore.h"

void CheckConfigFile();
void DownloadUpgrade(MsgServer::Message msg);
void StopDownloadUpgrade(MsgServer::Message msg);
void CheckForUpgrade(MsgServer::Message msg);
void RestartToUpgrade(MsgServer::Message msg);
void CheckReleaseNotes(MsgServer::Message msg);

inline std::string GetYmlPackageName() {
    auto ymlNameEnv = std::getenv("OPSWAT_UPGRADE_YAML");
    if (ymlNameEnv != nullptr) {
        return static_cast<std::string>(ymlNameEnv);
    }
    return std::string{};
}

inline std::string GetTgzPackageName() {
    auto tgzNameEnv = std::getenv("OPSWAT_UPGRADE_PACKAGE");
    if (tgzNameEnv != nullptr) {
        return static_cast<std::string>(tgzNameEnv);
    }
    return std::string{};
}

class Upgrade {
    inline static const std::string UPDATE_PKG_PATH = "/data/updates/upgrades/";

public:
    /* The transport a Drive's updates travel. */
    enum class UpdateSource {
        INTERNET,
        CENTRAL_MANAGEMENT
    };

    /* FD-8206 -- one value-type routing decision, resolved before every availability check,
     * update check and download. A configured Pending or Enrolled CM relationship can only
     * resolve to CentralManagement; policy may suppress an offer or download, but it can never
     * select the internet. */
    struct UpdateDecision {
        UpdateSource source{ UpdateSource::INTERNET };
        bool policy_allows_drive_update{ true };
        mdd::ocm::FirmwareCatalogReadiness readiness{ mdd::ocm::FirmwareCatalogReadiness::NotManaged };
    };

private:
    using WsServer = SimpleWeb::SocketServer<SimpleWeb::WS>;

    std::mutex _download_mutex;
    bool _isDownloadingUpdate = false;
    std::shared_ptr<WsServer::Connection> _wsConnection;
    bool _self_upgrade = false;
    std::mutex _verification_mutex;

private:
    Upgrade() = default;
    void CheckInternetSpeed();
    std::string GetUpdateURL();
    /* The enrollment facts read from the CM lifecycle, without waiting for anything. */
    static bool ManagedRelationship(std::string &cmUrl);
    /* The full decision, including the CM lifecycle readiness observation a managed relationship
     * owes. Re-resolved before every operation: nothing carries authorization across calls. */
    static UpdateDecision ResolveDecision();
    json11::Json::object GetYmlPackage(std::string destPath = UPDATE_PKG_PATH);
    json11::Json::object GetYmlPackageFromUrl(std::string url, std::string destPath = UPDATE_PKG_PATH);
    bool IsDownloadingUpdate();
    void PublishDownloadProgress(const UpdateDownloadProgress::Report &report);
    bool ManifestVerification();
    /* The signature of the manifest, then the SHA-256 of the whole package against the manifest's.
       `publish` (FD-8074) is told how far the hash has got, once a second; none: no reports. */
    bool PackageVerification(const std::function<void(const UpdateDownloadProgress::Report &)> &publish = {});
    /* FD-8074: sends the progress of PackageVerification to the UI that asked, as VerifyDownloadProgress. */
    static std::function<void(const UpdateDownloadProgress::Report &)> VerifyProgressPublisher(const MsgServer::Message &origin);
    bool RemoveInvalidPackage();
    UpgradePackageStore PackageStore() const { return { UPDATE_PKG_PATH, GetYmlPackageName(), GetTgzPackageName() }; }
    bool DownloadFile(std::string url, std::string path);
    json11::Json DownloadConfigurationFile(std::string deployID);
    std::string GetPkgVersion(std::string yml_path);
    bool self_upgrade_available(const UpdateDecision &decision, std::string &stagedPackageError);

public:
    static std::string DownloadRefusalReason(const std::string &state);
    static Upgrade &GetInstance();
    /* FD-8206 -- the one update-routing matrix, as a pure function of the enrollment facts and
     * the managed policy: a Pending or Enrolled enrollment with a configured CM URL is a CM-only
     * update relationship, whatever the connection state, the CM's API generation or the policy
     * value says; the policy only gates offering and downloading, never transport. Public because
     * the check, the download and the tests consume the same rule. */
    static bool IsCmOnlyRelationship(mdd::ocm::EnrollmentStatus status, const std::string &cmUrl);
    static UpdateDecision DecideUpdateRoute(mdd::ocm::EnrollmentStatus status, const std::string &cmUrl,
            bool driveUpdatePolicyEnabled, mdd::ocm::FirmwareCatalogReadiness readiness);
    void CheckForUpgrade(MsgServer::Message msg);
    void DownloadUpgradeImpl(MsgServer::Message msg);
    void DownloadUpgrade(MsgServer::Message msg);
    void StopDownloadUpgradeImpl(MsgServer::Message msg);
    void StopDownloadUpgrade(MsgServer::Message msg);
    void RestartToUpgrade(MsgServer::Message msg);
    void CheckReleaseNotes(MsgServer::Message msg);
};
