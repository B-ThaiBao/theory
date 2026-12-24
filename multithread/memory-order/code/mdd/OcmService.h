#pragma once

#include "../events/OcmUiEventSink.h"
#include "../model/ConnectionState.h"
#include "../model/EnrollmentState.h"
#include "../model/OcmError.h"
#include "../model/SyncTrigger.h"
#include "../persistence/EnrollmentStore.h"
#include "../protocol/ProtocolFactory.h"
#include "../settings/OcmSettingsApplier.h"
#include "../transport/IOcmTransport.h"
#include "ArtifactSynchronizer.h"
#include "DetachCourier.h"
#include "EnrollmentLifecycle.h"
#include "OcmStateMachine.h"

#include "../../MsgServer.h"
#include "../../xplat/3rdparty/json11/json11.hpp"

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <string>

namespace mdd::ocm {

std::string EnrollmentFailureMessage(OcmError error);

enum class UnenrollReason {
    UserRequested,
    ServerRemoved,
};

/* The lifecycle-owned answer an update check consumes for a CM-only relationship. It deliberately
 * says nothing about update policy or public sources: those remain Upgrade's single routing
 * decision. CapabilityUnavailable and Ready are non-errors; every other CM outcome stays named
 * rather than being flattened into a false/no-update answer. */
enum class FirmwareCatalogReadiness {
    NotManaged,
    Ready,
    CapabilityUnavailable,
    ReachabilityFailure,
    AuthorizationFailure,
    TerminalFailure,
    Cancelled,
};

const char *Describe(FirmwareCatalogReadiness readiness);

struct EnrollRequest {
    std::string url;
    std::string registration_code;
    bool skip_certificate_prepare{ false };
    bool report_ui_errors{ true };
};

class ConnectionSupervisor;
class SynchronizationCoordinator;

class OcmService {
    /* LOCK ORDER: _lifecycle_mutex -> _op_mutex. The supervisor thread takes only _op_mutex.
     *
     * _lifecycle_mutex serialises the four operations that start or stop the supervisor -- enroll,
     * unenroll, boot, shutdown -- and is held across the join, which _op_mutex must never be: the
     * supervisor's authoritative-detach callback needs _op_mutex, so holding it while waiting for
     * that thread deadlocks. See StopSupervisor(). */
    mutable std::mutex _lifecycle_mutex;
    mutable std::mutex _op_mutex;
    EnrollmentStore _enrollment_store;
    OcmStateMachine _state_machine;
    OcmSettingsApplier _settings_applier;
    OcmUiEventSink _ui_events;
    std::unique_ptr<ConnectionSupervisor> _supervisor;
    std::shared_ptr<IOcmTransport> _transport;
    /* FD-8026 -- THE ONLY HOLDER OF A SESSION. This service used to keep a `_stack` of its own,
     * rebuilt by OnBoot from whatever credential the record held and never replaceable while the
     * supervisor ran. Every capability use now asks the lifecycle for the session in force. */
    EnrollmentLifecycle _lifecycle;
    /* FD-7806 -- the owner of the best-effort remote detach, and of the finished enrollment's
     * capabilities while it runs. */
    DetachCourier _detach_courier;
    std::atomic<bool> _shutdown_requested{ false };
    std::atomic<bool> _firmware_operation_in_progress{ false };
    std::atomic<bool> _sync_reports_in_progress{ false };
    std::atomic<bool> _host_link_down{ false };

    /* FD-7830 -- the last CM-version verdict, so the 2 s EngineStatus poll does not buy one with a
     * blocking HTTP call every time it asks. See IsCmVersionCompatible() for the whole story.
     *
     * Atomics rather than members under _op_mutex, deliberately: the point of the cache is to
     * answer WITHOUT touching _op_mutex, which is the lock the probe itself holds for the length of
     * a network round trip. Reading the cache through that same mutex would queue every reader
     * behind the very call the cache exists to avoid waiting for. */
    mutable std::atomic<bool> _cm_version_probe_in_flight{ false };
    mutable std::atomic<bool> _cm_version_known{ false };
    mutable std::atomic<bool> _cm_version_compatible{ false };
    mutable std::atomic<std::chrono::steady_clock::rep> _cm_version_checked_at{ 0 };

    /* Drops the cached verdict. Lock-free (atomics only), so it is safe to call with or without
     * _op_mutex held. Called wherever the answer could legitimately change: the enrollment itself
     * (a new session, which may speak to another CM) and the minimum version it is compared against
     * (UpdateMinCmVersionFromPackage). */
    void InvalidateCmVersionCache() const;

    OcmService();

public:
    OcmService(const OcmService &) = delete;
    OcmService &operator=(const OcmService &) = delete;

    static OcmService &Instance();

    OcmResult<void> Enroll(MsgServer::Message ui_message, const EnrollRequest &request);
    void ReportEnrollmentFailure(MsgServer::Message ui_message, OcmError error);
    OcmResult<void> Unenroll(UnenrollReason reason, MsgServer::Message ui_message = {});

    void OnBoot(MsgServer::Message ui_message = {});
    void RequestShutdown();

    /* The host link just came back. Shortens the CURRENT backoff wait so the next retry happens
     * now instead of up to two minutes from now; it starts nothing, stops nothing, and changes no
     * state. If OCM is still unreachable the normal retry schedule simply continues. */
    void OnNetworkAvailable();
    /* Host link dropped. Transitions the supervisor immediately when connected -- does not wait for
     * the reconcile cadence or an HTTP timeout. */
    void OnNetworkLost();

    /* Interrupt the supervisor's poll wait and run configuration synchronization on the next loop
     * iteration with the given trigger. Safe to call from any thread while connected. */
    void RequestConfigurationSync(SyncTrigger trigger);

    OcmResult<void> SyncSettingsNow(MsgServer::Message ui_message = {});
    void SyncReports(MsgServer::Message msg);
    void PushLicenseIfConnected();

    bool IsCmVersionCompatible() const;
    OcmResult<json11::Json::array> FetchEngineMetadescriptor();
    json11::Json::array FilterLicensedEngines(json11::Json::array coreEngines, json11::Json::array cmEngineDescriptor);

    /* Waits for at most the supervisor's existing first configuration attempt. It never creates a
     * request, a retry loop, or a new timeout; see ConnectionSupervisor::AwaitInitialAttempt. */
    FirmwareCatalogReadiness AwaitFirmwareCatalogReadiness();
    OcmResult<FirmwareFile> ResolveFirmwareFile(int platformId, std::string &err);
    bool DownloadFirmwareFile(const FirmwareFileLocations &locations, const std::string &tgzDestPath,
            const std::string &ymlDestPath, std::string &err, std::string &resolvedUrl,
            std::function<bool(double, double)> downloadProgress = nullptr);
    OcmResult<bool> CheckFirmwareFileAvailable(int platformId, const std::string &ymlDestPath, std::string &err);

    void UpdateMinCmVersionFromPackage(const std::string &minVer);

    ConnectionStatus GetConnectionStatus() const;
    EnrollmentStatus GetEnrollmentStatus() const;

    /* True when the enrollment record establishes a CM-only update relationship -- Pending or
     * Enrolled with a configured URL; `url` then names the enrolled CM. Read from one snapshot of
     * the record, so transport can never be half-decided from a status the record has moved past.
     * Connection state and update policy deliberately play no part: they cannot select a public
     * source for a managed Drive. */
    bool EnrolledUpdateTarget(std::string &url, EnrollmentStatus &status) const;

private:
    /* THE ONE AUTHORITATIVE UNENROLLMENT, and it is entirely local: clear the record, reset the
     * connection state, drop the CM instance from configuration, and tell the UI. No network, no
     * protocol stack, no supervisor -- so nothing it does can fail for want of connectivity and
     * nothing it does can be undone by a server that cannot be reached.
     *
     * Both entry points funnel here and neither adds semantics of its own: Unenroll() on a
     * lifecycle thread, which joins the supervisor and hands the session to the courier afterwards;
     * HandleAuthoritativeDetach() on the supervisor's own thread, which may do neither. Returns the
     * session that was in force. Caller holds _op_mutex. */
    OcmResult<std::shared_ptr<EnrollmentSession>> ClearLocalEnrollmentLocked(MsgServer::Message ui_message);
    void StartSupervisorLocked();
    /* Joins the supervisor thread. Callable ONLY while holding _lifecycle_mutex and NOT _op_mutex. */
    void StopSupervisor();
    void HandleAuthoritativeDetach(OcmError error);
};

} // namespace mdd::ocm
