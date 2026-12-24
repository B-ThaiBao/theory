#include "OcmService.h"

#include "../model/SyncTrigger.h"
#include "../protocol/ProtocolFactory.h"
#include "../protocol/ProtocolRuntime.h"
#include "../settings/InSessionSettings.h"
#include "../settings/SlotDefaults.h"
#include "../transport/CurlOcmTransport.h"
#include "ConnectionSupervisor.h"
#include "OcmCertPolicy.h"
#include "ReportSyncPool.h"
#include "SynchronizationCoordinator.h"

#include "../../MdCoreFuncs.h"
#include "../../MddCoreApi/reports.h"
#include "../../NotificationCenter.h"
#include "../../ReportFiles.h"
#include "../../Utils.h"
#include "../../settings/configuration.h"
#include "../../settings/settings_ui.h"
#include "../OcmConstants.h"
#include "../in_session_scan.h"
#include "../protocol/ProtocolPorts.h"

#include <algorithm>
#include <exception>
#include <regex>
#include <sstream>
#include <utility>
#include <vector>

/* Defined at global scope in MddCoreApi/mdd.cpp. Declared outside the namespace so it names
 * ::ReportList() rather than mdd::ocm::ReportList(), which has no definition. */
extern bool ReportList();

namespace mdd::ocm {

constexpr const char *ReportSyncFailedNotice = "Some reports may fail to sync to My OPSWAT Central Management. Please hover over "
                                               "the warning icon in the report list to see the reason.";

/* FD-8197: how many reports SyncReports keeps in flight at once. A report costs a few requests in a
 * row and every one of them opens a connection of its own, which over a far-away CM is three or four
 * round trips (measured from Vietnam to a CM in us-west-2: 0.7 to 1.3 s a request, against about a
 * quarter of a second on a connection already open). The time is waiting, not work, so it divides by
 * the number of reports in flight. QA found a hundred reports still took about three minutes with
 * four of them at a time, hence eight. Each report runs up to two uploads side by side, so this is up
 * to three times as many requests to CM at once, and the drive's CPU is a slow one: more than this
 * wants the connections reused first, not more of them. */
constexpr std::size_t kReportSyncWorkers = 8;

std::string EnrollmentFailureMessage(OcmError error) {
    switch (error) {
        case OcmError::InvalidRegistrationCode:
        case OcmError::HttpUnauthorized:
            return "Invalid Registration Code";
        case OcmError::HttpNotFound:
        case OcmError::ProtocolUnsupported:
        case OcmError::MalformedResponse:
            return "Not a valid My OPSWAT Central Management";
        case OcmError::RegistrationCodeInUse:
            return "The Registration Code enrolled to another account";
        case OcmError::OperationInProgress:
            return "A firmware download is in progress. Please try again after it completes.";
        default:
            return "Cannot reach My OPSWAT Central Management";
    }
}

void OcmService::ReportEnrollmentFailure(MsgServer::Message ui_message, OcmError error) {
    _ui_events.BindMessage(std::move(ui_message));
    _ui_events.OnEnrollmentError(EnrollmentFailureMessage(error));
}

OcmService::OcmService() :
        _supervisor(std::make_unique<ConnectionSupervisor>(_state_machine, _settings_applier, _ui_events)),
        _transport(std::shared_ptr<IOcmTransport>(CreateCurlOcmTransport().release())),
        _lifecycle(_enrollment_store, _settings_applier, _transport),
        /* Captures NOTHING. The reporter is the only thing the courier can call back into, so it is
         * deliberately a free notification rather than a member function of this service: a job that
         * outlives a lifecycle operation must not be able to reach any of its state. */
        _detach_courier([](OcmError) {
            WarningNotification("Unenrolled from this device. My OPSWAT Central Management could not be "
                                "reached, so the device may still be listed there and should be removed "
                                "by an administrator.")
                    .Action();
        }) {
    /* The sink renders state; it does not hold any. It reads the two owners directly so a
     * GetSettings message can never report a status that nobody is in. */
    _ui_events.BindStatusSource([this]() {
        return std::make_pair(_state_machine.Status(), _enrollment_store.Snapshot().status);
    });
}

OcmService &OcmService::Instance() {
    static OcmService service;
    return service;
}

ConnectionStatus OcmService::GetConnectionStatus() const {
    return _state_machine.Status();
}

EnrollmentStatus OcmService::GetEnrollmentStatus() const {
    return _enrollment_store.Snapshot().status;
}

bool OcmService::EnrolledUpdateTarget(std::string &url, EnrollmentStatus &status) const {
    const auto record = _enrollment_store.Snapshot();
    status = record.status;
    url = record.configuration.base_url;
    return record.WantsSession() && !url.empty();
}

const char *Describe(FirmwareCatalogReadiness readiness) {
    switch (readiness) {
        case FirmwareCatalogReadiness::NotManaged:
            return "not-managed";
        case FirmwareCatalogReadiness::Ready:
            return "ready";
        case FirmwareCatalogReadiness::CapabilityUnavailable:
            return "capability-unavailable";
        case FirmwareCatalogReadiness::ReachabilityFailure:
            return "reachability-failure";
        case FirmwareCatalogReadiness::AuthorizationFailure:
            return "authorization-failure";
        case FirmwareCatalogReadiness::TerminalFailure:
            return "terminal-failure";
        case FirmwareCatalogReadiness::Cancelled:
            return "cancelled";
    }
    return "unrecognised";
}

/* CM has told us, authoritatively, that this instance is gone. Runs on the supervisor's own thread
 * while its loop unwinds, so it may neither join that thread nor take _lifecycle_mutex (a lifecycle
 * caller may already hold it and be waiting on this very thread). It therefore does the local
 * unenrollment and nothing else -- there is no courtesy owed to a server that just told us we are
 * detached. Releasing the session here is safe: the loop holds its own reference to it. */
void OcmService::HandleAuthoritativeDetach(OcmError error) {
    alwaysLogAsInfo(simple_format("[OcmService] authoritative detach error=%", Describe(error)), 0, {});
    std::lock_guard lock(_op_mutex);
    ClearLocalEnrollmentLocked({});
}

void OcmService::StartSupervisorLocked() {
    const auto generation = _enrollment_store.Snapshot().generation;
    _supervisor->Start(_lifecycle, [this](OcmError error) { HandleAuthoritativeDetach(error); }, generation);
}

/* JOINING THE SUPERVISOR IS DONE WITHOUT _op_mutex, AND THAT IS THE WHOLE FIX.
 *
 * The supervisor thread discovers an authoritative detach and calls straight back in:
 * RunLoop -> HandleFailure -> on_detach -> HandleAuthoritativeDetach, which takes _op_mutex.
 * Meanwhile Unenroll/OnBoot/Enroll/RequestShutdown took _op_mutex first and then waited on
 * StopAndJoin. Thread A holds the mutex and waits for thread B; thread B waits for the mutex.
 * So the join moved out from under _op_mutex, and _lifecycle_mutex serialises
 * enroll/unenroll/boot/shutdown against each other. The lock order is _lifecycle_mutex ->
 * _op_mutex, and the supervisor thread takes ONLY _op_mutex. */
void OcmService::StopSupervisor() {
    /* NO IsRunning() GATE: a supervisor that stopped by itself reports "not running" while its thread
     * is still unjoined. StopAndJoin is correct for every state. */
    if (_supervisor) {
        _supervisor->StopAndJoin(std::chrono::seconds{ 30 });
    }
}

OcmResult<void> OcmService::Enroll(MsgServer::Message ui_message, const EnrollRequest &request) {
    /* Outer lock first, and the join before the inner lock -- see StopSupervisor(). */
    std::lock_guard lifecycle(_lifecycle_mutex);
    StopSupervisor();
    std::lock_guard lock(_op_mutex);
    if (_shutdown_requested.load()) {
        return OcmResult<void>::Err(OcmError::Cancelled);
    }

    /* Only an ACCEPTED enrollment refuses a new one. A Pending or Rejected device is configured
     * but not enrolled, and an operator enrolling it with a url and code is exactly how it gets
     * out of that state. */
    const auto record = _enrollment_store.Load();
    if (record.IsEnrolled()) {
        return OcmResult<void>::Err(OcmError::AlreadyEnrolled);
    }

    const auto report = [this, &request](const std::string &message) {
        if (request.report_ui_errors) {
            _ui_events.OnEnrollmentError(message);
        }
    };

    if (_firmware_operation_in_progress.load()) {
        _ui_events.BindMessage(ui_message);
        report("A firmware download is in progress. Please try again after it completes.");
        return OcmResult<void>::Err(OcmError::OperationInProgress);
    }

    _ui_events.BindMessage(ui_message);

    if (request.url.empty() || request.registration_code.empty()) {
        report("Invalid Input");
        return OcmResult<void>::Err(OcmError::EnrollRejected);
    }

    if (request.url.compare(0, 7, "http://") != 0 && request.url.compare(0, 8, "https://") != 0) {
        report("Please include http:// or https:// in the OCM URL.");
        return OcmResult<void>::Err(OcmError::EnrollRejected);
    }
    if (!Utils::IsPlausibleServerUrl(request.url)) {
        // FD-7754: the URL reaches shell-based certificate probes and outbound requests.
        report("The OCM URL contains characters that are not allowed.");
        return OcmResult<void>::Err(OcmError::EnrollRejected);
    }

    auto url = request.url;
    if (!request.skip_certificate_prepare) {
        const auto cert = OcmCertPolicy::PrepareServerUrl(url, CertTrustMode::Interactive);
        if (!cert.ok) {
            report(cert.error_message.empty() ? std::string{ "Certificate validation failed" } : cert.error_message);
            return OcmResult<void>::Err(cert.error_message == "Action canceled by user" ? OcmError::EnrollRejected : OcmError::TlsFailure);
        }
    } else if (!url.empty() && url.back() == '/') {
        url.pop_back();
    }

    /* Whatever session the previous configuration had is over: this is a new enrollment. */
    _lifecycle.Release();
    InvalidateCmVersionCache();

    CancellationToken token;
    const auto probe = ProbeProtocolKind(*_transport, url, request.registration_code, token);
    if (probe.IsErr()) {
        report(EnrollmentFailureMessage(probe.Error()));
        return OcmResult<void>::Err(probe.Error());
    }

    /* THE HANDSHAKE runs over a stack that is not yet anyone's session: nothing it does may write
     * enrollment state, because there is no enrollment until CM has accepted it -- hence the
     * artifact synchroniser's scope names no generation, and its publication note is not written.
     * (It never was: the old store refused it for the same reason, "not enrolled yet".) */
    auto stack = BuildProtocolStack(_transport, probe.Value(), url);
    const ArtifactSynchronizer handshake_artifacts(stack->bundle, EnrollmentScope(_enrollment_store, kNoEnrollmentGeneration));

    /* THE SKIP-BY-HASH LIST GOES UP FIRST, and the profile last.
     *
     * FD-7911: a REJECTED slot-2 write rolls slot 1 back to whatever profile CM already held, so
     * slots 2-4 go before slot 1.
     *
     * FD-8180 -- EVERY SLOT IS PUBLISHED FROM WHAT THIS DEVICE HOLDS, as slot 1 is: enrollment is
     * where CM first hears of the device, so there is nothing on CM to ask about or to keep. The
     * list goes up whatever it holds, an empty one included, as the Drive Toolkit does (FD-8142);
     * one that cannot be read is not published (UploadHashList). Slot 3 gets its FD-8027 default,
     * and slot 4 the In-Session settings or, with none, its default -- the vPack page reads every
     * slot and shows 404 for one nobody wrote.
     *
     * EVERY SLOT MUST BE ACCEPTED, or the enrollment fails, as it does on slot 1. Only a CM below
     * the slot-2 floor skips slots 2-4: it has no such slots, and the list travels inside the
     * settings body there. A CM whose version cannot be read is not an older one -- it fails the
     * enrollment, or slots 2-4 would be skipped for good on a CM that has them. */
    if (stack->bundle.hash_list != nullptr) {
        const auto slots = stack->bundle.hash_list->HashListSlotSupport(token);
        if (slots.IsErr() && slots.Error() != OcmError::ProtocolUnsupported) {
            alwaysLogAsError(simple_format("[OcmService] enrollment failed: CM version could not be read error=%",
                                     Describe(slots.Error())),
                    0, {});
            report(EnrollmentFailureMessage(slots.Error()));
            return OcmResult<void>::Err(slots.Error());
        }
        if (slots.IsErr()) {
            alwaysLogAsInfo("[OcmService] this CM has no hash-list slot; the list travels inside the settings body",
                    0, {});
        } else {
            const auto refused = [&](int path, OcmError error) {
                alwaysLogAsError(simple_format("[OcmService] enrollment failed: slot % was not published error=%", path,
                                         Describe(error)),
                        0, {});
                /* A refusal or a list that could not be read says nothing about reachability, which is
                   what the generic message would claim. */
                report(error == OcmError::PermanentFailure
                                ? std::string{ "Failed to publish the device configuration to My OPSWAT Central Management" }
                                : EnrollmentFailureMessage(error));
                return OcmResult<void>::Err(error);
            };
            const auto publish = [&](int path, const json11::Json &body, const char *source) {
                alwaysLogAsInfo(simple_format("[OcmService] enroll: publishing slot % from %", path, source), 0, {});
                return stack->bundle.enrollment->UploadSlot(path, body, token);
            };
            if (auto hashes = stack->bundle.hash_list->UploadHashList(token); hashes.IsErr()) {
                return refused(kSkipByHashSlot, hashes.Error());
            }
            if (auto kiosk = publish(kKioskSlot, SlotDefault(kKioskSlot), "its default"); kiosk.IsErr()) {
                return refused(kKioskSlot, kiosk.Error());
            }
            const auto in_session = InSessionSettingsAt(OPERATOR_SETTINGS);
            if (auto published = in_session.is_null()
                            ? publish(kInSessionSlot, SlotDefault(kInSessionSlot), "its default")
                            : publish(kInSessionSlot, in_session, OPERATOR_SETTINGS);
                    published.IsErr()) {
                return refused(kInSessionSlot, published.Error());
            }
        }
    }
    if (auto upload = stack->bundle.enrollment->UploadEnrollmentSettings(token); upload.IsErr()) {
        report(EnrollmentFailureMessage(upload.Error()));
        return upload;
    }
    /* ENROLLMENT SAYS WHAT IT WANTS, not how it is done. It runs HERE, and not only from the
     * supervisor's first sync, because this is the moment the user is watching and can act: a
     * console bundle that will not upload must fail the enrollment rather than become a log line
     * behind a device that reports itself enrolled. */
    if (auto artifacts = handshake_artifacts.Synchronize(token); artifacts.IsErr()) {
        report("Failed to publish the device console to My OPSWAT Central Management");
        return artifacts;
    }
    if (auto license = stack->bundle.license->SubmitLicense(token); license.IsErr()) {
        alwaysLogAsInfo(simple_format("[OcmService] initial license push failed error=%", Describe(license.Error())), 0, {});
    }

    EnrollmentConfiguration configuration;
    configuration.base_url = url;
    configuration.registration_code = request.registration_code;
    const auto enrolled = _enrollment_store.Enroll(configuration, stack->bundle.session->Credential(), stack->bundle.kind);
    if (enrolled.IsErr()) {
        return OcmResult<void>::Err(enrolled.Error());
    }

    _lifecycle.Install(std::move(stack), enrolled.Value().generation);
    _state_machine.ResetToIdle();
    StartSupervisorLocked();

    alwaysLogAsInfo(simple_format("[OcmService] enroll complete protocol=% generation=%",
                            ProtocolKindToString(enrolled.Value().protocol_kind), enrolled.Value().generation),
            0, url);
    return OcmResult<void>::Ok();
}

/* FD-7806 -- THE ORDER IS THE FIX.
 *
 * This used to be: join the supervisor, POST /detach, and only then clear the local record -- with
 * the POST's failure aborting the whole thing before the clear. A drive whose host had no internet
 * therefore could not leave a Central Management it could not reach, and the operator watched the
 * Unenroll button for the length of an HTTP timeout to be told it had failed. Both halves came from
 * the same mistake: treating a remote acknowledgement as part of a local decision.
 *
 * Now the local unenrollment happens FIRST and unconditionally, and everything that can touch the
 * network happens after it and cannot affect it:
 *
 *   1. ask the supervisor to stop -- does not block, and cancels whatever request is in flight
 *   2. clear the record, reset connection state, tell the UI      <- the device is now unenrolled
 *   3. join the supervisor, which step 1 already cancelled
 *   4. hand the finished enrollment's stack to the courier for the courtesy POST
 *
 * Steps 3 and 4 cannot change the outcome of step 2, and step 2 waits for neither. */
OcmResult<void> OcmService::Unenroll(UnenrollReason reason, MsgServer::Message ui_message) {
    /* PHASE TIMINGS, because "unenroll was slow" is four different bugs and only the elapsed
     * figures tell them apart: waiting on the lifecycle lock behind another operation, the local
     * clear itself, joining a supervisor that will not come back, or the handover. Only the second
     * is on the operator's critical path, and only the third has ever been slow. Per operator
     * action, not per poll -- two extra lines per unenroll. */
    const auto requested_at = std::chrono::steady_clock::now();
    const auto elapsed_ms = [&requested_at]() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - requested_at)
                .count();
    };

    /* A second request for an unenroll that already happened is not an error, but it is worth
     * seeing: three arrived within one second on 2026-09-14, which says the UI retries. */
    const bool was_enrolled = _enrollment_store.Snapshot().IsEnrolled();
    alwaysLogAsInfo(simple_format("[OcmService] unenroll begin reason=% already_unenrolled=%",
                            static_cast<int>(reason), was_enrolled ? "no" : "yes"),
            0, {});

    std::lock_guard lifecycle(_lifecycle_mutex);
    const auto lock_ms = elapsed_ms();

    /* (1) Ask, do not wait. RequestStop cancels the supervisor's token, which the transport now
     * observes from inside an in-flight transfer, so the join in (3) has nothing left to wait for. */
    if (_supervisor) {
        _supervisor->RequestStop();
    }

    /* (2) The device is unenrolled from here on, whatever follows. */
    OcmResult<std::shared_ptr<EnrollmentSession>> cleared = OcmResult<std::shared_ptr<EnrollmentSession>>::Ok(nullptr);
    {
        std::lock_guard lock(_op_mutex);
        cleared = ClearLocalEnrollmentLocked(ui_message);
    }
    /* THE OPERATOR'S NUMBER: everything after this is cleanup the UI is no longer waiting on. */
    const auto local_ms = elapsed_ms();

    /* (3) Only now, so the courtesy below never shares a session with a running loop. */
    StopSupervisor();
    const auto joined_ms = elapsed_ms();

    /* (4) The courtesy, on the courier's thread and with its own reference to the capabilities. */
    const auto finished = cleared.IsOk() ? cleared.Value() : nullptr;
    const bool handed_over = finished != nullptr && reason == UnenrollReason::UserRequested;
    if (handed_over) {
        _detach_courier.Submit(finished->Stack());
    }

    alwaysLogAsInfo(simple_format("[OcmService] unenroll reason=% done: lifecycle_lock=%ms "
                                  "local_cleared=%ms supervisor_joined=%ms total=%ms courtesy=%",
                            static_cast<int>(reason), lock_ms, local_ms, joined_ms, elapsed_ms(),
                            handed_over ? "handed to courier" : "no session to hand over"),
            0, {});
    return cleared.IsOk() ? OcmResult<void>::Ok() : OcmResult<void>::Err(cleared.Error());
}

OcmResult<std::shared_ptr<EnrollmentSession>> OcmService::ClearLocalEnrollmentLocked(MsgServer::Message ui_message) {
    if (!ui_message.type.empty()) {
        _ui_events.BindMessage(ui_message);
    }

    /* ASKS the supervisor to stop; it does not wait for it. On the authoritative-detach path this
     * runs ON the supervisor thread, so a join here would be a self-join. */
    if (_supervisor) {
        _supervisor->RequestStop();
    }

    /* One transition: configuration, session, synchronisation state and timestamps all go
     * together, and the generation moves so nothing still in flight can write any of them back. */
    if (auto cleared = _enrollment_store.Clear(); cleared.IsErr()) {
        return OcmResult<std::shared_ptr<EnrollmentSession>>::Err(cleared.Error());
    }
    auto finished = _lifecycle.Release();
    InvalidateCmVersionCache();

    /* FD-8197: the drive has left this CM, whichever way (the operator, or the CM detaching it), and
     * nothing will make another request that would close the connections a report sync kept open for
     * reuse -- so they are closed here, on the one path every departure goes through. */
    _transport->CloseIdleConnections();

    _state_machine.ResetToIdle();
    Configuration::Instance()->RemoveOcmInstance();

    /* One message, not two: PublishStatus carries the full settings body. The enrollment half is
     * projected from the store the Clear() above has already emptied. */
    _ui_events.PublishStatus(ConnectionStatus::Idle);
    Utils::CopyConfigurationAndSettings();

    return OcmResult<std::shared_ptr<EnrollmentSession>>::Ok(std::move(finished));
}

/* FD-8026 -- BOOT RESTORES NOTHING BY ITSELF. It loads the record -- which is where a record that
 * no longer describes the configuration on disk is normalised (EnrollmentStore::Load) -- and starts
 * the supervisor for any device that has an enrollment to pursue. Which session that supervisor
 * gets, restored or freshly established, is the lifecycle's decision on its first cycle.
 *
 * This used to be "enrolled -> rebuild a session from the stored credential -> start": the exact
 * path by which the FD-8026 device sent Beta's credential to Prod. */
void OcmService::OnBoot(MsgServer::Message ui_message) {
    std::lock_guard lifecycle(_lifecycle_mutex);
    StopSupervisor();
    std::lock_guard lock(_op_mutex);
    if (_shutdown_requested.load()) {
        return;
    }

    if (!ui_message.type.empty()) {
        _ui_events.BindMessage(ui_message);
    }

    _lifecycle.Release();
    InvalidateCmVersionCache();
    const auto record = _enrollment_store.Load();
    _state_machine.ResetToIdle();
    if (!record.WantsSession()) {
        alwaysLogAsInfo(simple_format("[OcmService] OnBoot: enrollment=% -- no supervisor started",
                                EnrollmentStatusToString(record.status)),
                0, {});
        _ui_events.PublishStatus(ConnectionStatus::Idle);
        return;
    }

    alwaysLogAsInfo(simple_format("[OcmService] OnBoot: enrollment=% generation=% -- starting supervisor",
                            EnrollmentStatusToString(record.status), record.generation),
            0, record.configuration.base_url);
    StartSupervisorLocked();
}

void OcmService::OnNetworkAvailable() {
    /* DELIBERATELY WITHOUT _op_mutex. This is called from the 2-second network poller, and
     * Enroll()/Unenroll() hold that mutex across remote calls that can take minutes -- blocking
     * the poller behind one would stall the UI's network status. It is safe: `_supervisor` is
     * constructed once in the constructor and never replaced, and Wake() is a no-op on a
     * supervisor that is not waiting. */
    _host_link_down.store(false);
    if (_shutdown_requested.load() || !_supervisor) {
        return;
    }
    if (_supervisor->IsRunning()) {
        RequestConfigurationSync(SyncTrigger::NetworkRestore);
    }
}

void OcmService::OnNetworkLost() {
    /* Same lock-free contract as OnNetworkAvailable(): the poller must not queue behind enroll. */
    _host_link_down.store(true);
    if (_shutdown_requested.load() || !_supervisor) {
        return;
    }
    if (GetEnrollmentStatus() != EnrollmentStatus::Enrolled) {
        return;
    }
    if (_supervisor->IsRunning()) {
        _supervisor->NotifyConnectivityLost(OcmError::ConnectionFailure);
    }
}

void OcmService::RequestConfigurationSync(SyncTrigger trigger) {
    if (auto session = _lifecycle.Current()) {
        session->Coordinator().RequestConfigurationSync(trigger);
    }
    if (_supervisor && _supervisor->IsRunning()) {
        _supervisor->Wake();
    }
}

void OcmService::RequestShutdown() {
    _shutdown_requested.store(true);
    std::lock_guard lifecycle(_lifecycle_mutex);
    StopSupervisor();
    /* Cancels an in-flight courtesy POST and joins the courier. Nothing is owed to CM at teardown
     * that is worth holding the process for, and the transport observes the token from inside the
     * transfer, so this returns promptly even against an unreachable server. */
    _detach_courier.Shutdown();
    alwaysLogAsInfo("[OcmService] shutdown complete enrollment_preserved=true", 0, {});
}

OcmResult<void> OcmService::SyncSettingsNow(MsgServer::Message ui_message) {
    /* Holds the lifecycle lock because its 404 branch unenrolls, which destroys the protocol stack
     * the supervisor thread is holding raw pointers into -- so that branch has to join first, and
     * joining is only safe under this lock and outside _op_mutex. */
    std::lock_guard lifecycle(_lifecycle_mutex);
    std::unique_lock lock(_op_mutex);
    if (!ui_message.type.empty()) {
        _ui_events.BindMessage(ui_message);
    }

    const auto session = _lifecycle.Current();
    if (!session || _state_machine.Status() != ConnectionStatus::Connected) {
        return OcmResult<void>::Err(OcmError::NotConnected);
    }

    /* ONE SYNCHRONIZATION, ON THIS THREAD -- the caller is waiting on the result. */
    CancellationToken token;
    const auto fetch = session->Coordinator().FetchConfiguration(token, SyncTrigger::Manual);
    if (!fetch.IsOk()) {
        return OcmResult<void>::Err(fetch.Error());
    }
    if (!fetch.Value().IsSuccess()) {
        const auto &result = fetch.Value();
        if (result.operation_class == OperationClass::AuthoritativeDetach) {
            /* Stop and join the supervisor with _op_mutex released, then unenroll. */
            lock.unlock();
            StopSupervisor();
            lock.lock();
            auto unenrolled = ClearLocalEnrollmentLocked(ui_message);
            return unenrolled.IsOk() ? OcmResult<void>::Ok() : OcmResult<void>::Err(unenrolled.Error());
        }
        if (result.operation_class == OperationClass::AuthenticationRejected) {
            /* The refusal is the supervisor's to act on, through the lifecycle -- one path. Waking
             * it makes it meet the same refusal within a second instead of at its next cycle. */
            RequestConfigurationSync(SyncTrigger::Manual);
        }
        _ui_events.OnEnrollmentError("Failed to get settings from My OPSWAT Central Management");
        return OcmResult<void>::Err(result.error);
    }

    if (!fetch.Value().configuration_unchanged) {
        _ui_events.OnSettingsApplied();
    }
    return OcmResult<void>::Ok();
}

void OcmService::SyncReports(MsgServer::Message msg) {
    if (_sync_reports_in_progress.exchange(true)) {
        alwaysLogAsInfo("CentralManagementSyncReports is in progress", 0, {});
        /* FD-8197: the Reports page starts a sync at 0% and shows "Syncing" until it is told 100.
         * The sync that is running has already said so, or will: when this request came in during
         * its last seconds (it holds the flag while it removes the synced reports) nobody else will,
         * and the page would show "Syncing... 0%" for ever. The answer goes to THIS request's own
         * message: the event sink is bound to the running sync and is not rebound under it. */
        msg.type = "CentralManagementSyncReports";
        msg.outPayload = json11::Json::object{ { "percent", 100 }, { "path", kPathToReport }, { "uuid", "" },
            { "isOnCm", static_cast<int>(OcmReportSyncStatus::NotSync) } };
        msg.Send();
        return;
    }

    std::lock_guard lock(_op_mutex);
    _ui_events.BindMessage(msg);

    json11::Json::array listReports = msg.inPayload["listReports"].array_items();
    const auto number_of_report = listReports.size();

    const auto session = _lifecycle.Current();
    if (!session || _state_machine.Status() != ConnectionStatus::Connected) {
        alwaysLogAsInfo("CentralManagementSyncReports: exit — not connected", 0, {});
        const auto failure = _host_link_down.load() ? ReportSyncFailure::NoNetwork : ReportSyncFailure::NotConnected;
        int counter_report = 1;
        for (const auto &iter : listReports) {
            _ui_events.SendMessage("CentralManagementSyncReports",
                    json11::Json::object{ { "percent", ReportSyncProgress::PercentOf(counter_report, number_of_report) }, { "path", kPathToReport },
                            { "uuid", iter.string_value() }, { "isOnCm", static_cast<int>(OcmReportSyncStatus::SyncFailed) },
                            { "is_baseline_report", false }, { "remove_after_sync", false }, { "reason", Describe(failure) } });
            ++counter_report;
        }
        if (number_of_report != 0) {
            WarningNotification(ReportSyncFailedNotice).Action();
        }
        _sync_reports_in_progress.store(false);
        return;
    }

    if (number_of_report == 0) {
        _ui_events.SendMessage("CentralManagementSyncReports",
                json11::Json::object{ { "percent", 0 }, { "path", kPathToReport }, { "uuid", "" }, { "isOnCm", static_cast<int>(OcmReportSyncStatus::NotSync) } });
        _sync_reports_in_progress.store(false);
        return;
    }

    std::vector<std::string> failedReports;
    std::vector<std::string> syncedReports;
    std::vector<std::string> undeletedReports;

    const auto settings = SettingsUi::GetSettings();
    const auto reports_it = settings.find("reports");
    const auto silent_sync = msg.inPayload.count("silent_sync") != 0 && msg.inPayload.at("silent_sync").bool_value();
    const bool remove_after_sync = reports_it != settings.end() &&
            reports_it->second["remove_report_after_sync"].bool_value() && !silent_sync;

    CancellationToken token;
    if (auto failed = session->Bundle().reports->SendAllFailedReports(token); failed.IsOk() && failed.Value() == OcmReportSyncStatus::SyncFailed) {
        alwaysLogAsInfo("[OcmService] resending failed reports encountered errors", 0, {});
    }
    const auto base_line_reports_obj = Configuration::Instance()->GetWorkflowBaseline().object_items();

    /* FD-8197: several reports at a time. The deployment id every upload puts in its URL is kept in
     * a function-local static that is filled by a spawned process, and that is not safe to fill from
     * several threads at once. So it is asked for here, before there are any. If it cannot be had
     * (the static stays empty, and each thread would spawn again and write to it) the reports go
     * one at a time, as they always did. */
    std::size_t workers = kReportSyncWorkers;
    try {
        if (Utils::CmDeviceDeploymentId().empty()) {
            workers = 1;
        }
    } catch (...) {
        workers = 1;
    }

    ReportSyncProgress progress(number_of_report);
    RunBounded(number_of_report, workers, [&](std::size_t index) {
        const auto &iter = listReports[index];
        // FD-7754 (Unit 515 F-002/F-005/F-007): a report id names one file directly under
        // kPathToReport. "../../etc/passwd" or "/etc/passwd" is not a report and used to be
        // opened and uploaded to Central Management as one.
        if (!Utils::IsPlainFileName(iter.string_value())) {
            alwaysLogAsError("[OcmService] SyncReports rejected a malformed report id", 0, iter);
            progress.Complete([&](std::size_t, double percent) {
                failedReports.push_back(iter.string_value());
                _ui_events.SendMessage("CentralManagementSyncReports",
                        json11::Json::object{ { "percent", percent }, { "path", kPathToReport }, { "uuid", iter.string_value() },
                                { "isOnCm", static_cast<int>(OcmReportSyncStatus::SyncFailed) }, { "is_baseline_report", false },
                                { "remove_after_sync", remove_after_sync }, { "error", "Invalid report id" },
                                { "reason", Describe(ReportSyncFailure::InvalidReportId) } });
            });
            return;
        }
        const auto is_baseline_report = std::find_if(base_line_reports_obj.begin(), base_line_reports_obj.end(), [iter](const auto &ele) {
            return iter.string_value() == ele.second.string_value();
        }) != base_line_reports_obj.end();
        const auto reportId = iter.string_value() + ".json.gz";
        const auto in_session_json = ReportFiles::FindInSessionReport(kPathToReport, iter.string_value());
        if (!in_session_json.empty() && !Utils::FileExists(kPathToReport + iter.string_value() + ReportFiles::ReportMarkerSuffix())) {
            InSessionScan::PrepareUpload(in_session_json);
        }

        ReportSyncOutcome outcome;
        try {
            const auto report_result = session->Bundle().reports->SendReport(reportId, token);
            if (report_result.IsOk()) {
                outcome = report_result.Value();
            } else {
                outcome.status = OcmReportSyncStatus::SyncFailed;
                outcome.failure = ReportSyncFailure::NetworkError;
            }
        } catch (const std::exception &e) {
            /* A throw must not leave this report uncounted: the UI waits for the total. */
            alwaysLogAsError(simple_format("[OcmService] sending report % threw: %", iter.string_value(), e.what()), 0, {});
            outcome.status = OcmReportSyncStatus::SyncFailed;
            outcome.failure = ReportSyncFailure::NetworkError;
        } catch (...) {
            alwaysLogAsError(simple_format("[OcmService] sending report % threw", iter.string_value()), 0, {});
            outcome.status = OcmReportSyncStatus::SyncFailed;
            outcome.failure = ReportSyncFailure::NetworkError;
        }
        if (_host_link_down.load() && IsUnreachedServerFailure(outcome.failure)) {
            outcome.failure = ReportSyncFailure::NoNetwork;
        }
        const auto report_uuid = Utils::RemoveExtension(reportId, ".json.gz");

        /* Counted, recorded and told to the UI under one lock: the lists are shared between the
         * workers, and the percentages go out in the order they were counted. */
        progress.Complete([&](std::size_t, double percent) {
            if (outcome.status == OcmReportSyncStatus::Sync) {
                syncedReports.push_back(report_uuid);
            } else if (outcome.status == OcmReportSyncStatus::SyncFailed) {
                failedReports.push_back(report_uuid);
                alwaysLogAsError(simple_format("[OcmService] report % was not synced: reason=%", report_uuid, Describe(outcome.failure)), 0, {});
            }

            json11::Json::object result_payload{ { "percent", percent }, { "path", std::string(kPathToReport) + reportId },
                { "uuid", report_uuid }, { "isOnCm", static_cast<int>(outcome.status) }, { "is_baseline_report", is_baseline_report },
                { "remove_after_sync", remove_after_sync } };
            if (outcome.failure != ReportSyncFailure::None) {
                result_payload["reason"] = Describe(outcome.failure);
            }
            _ui_events.SendMessage("CentralManagementSyncReports", result_payload);
        });
    });

    if (reports_it != settings.end() && reports_it->second["remove_report_after_sync"].bool_value() && !silent_sync) {
        std::string stringOfReports;
        Utils::SimpleSpawn(simple_format("ls % | grep .gz", kPathToReport), stringOfReports);

        std::stringstream reportStream(stringOfReports);
        std::string reportId;
        while (getline(reportStream, reportId, '\n')) {
            undeletedReports.push_back(Utils::RemoveExtension(reportId, ".json.gz"));
        }
        undeletedReports.erase(
                std::remove_if(undeletedReports.begin(), undeletedReports.end(),
                        [&syncedReports](const std::string &report) {
                            return std::find(syncedReports.begin(), syncedReports.end(), report) != syncedReports.end();
                        }),
                undeletedReports.end());
        for (const auto &report : ReportFiles::InSessionReports(kPathToReport)) {
            if (std::find(syncedReports.begin(), syncedReports.end(), report.name) == syncedReports.end()) {
                undeletedReports.push_back(report.name);
            }
        }
        ReportManager::Instance().DeleteReports(undeletedReports);
        ReportList();
    }

    if (!failedReports.empty()) {
        WarningNotification(ReportSyncFailedNotice).Action();
    }

    _sync_reports_in_progress.store(false);
}

void OcmService::PushLicenseIfConnected() {
    std::lock_guard lock(_op_mutex);
    const auto session = _lifecycle.Current();
    if (_state_machine.Status() != ConnectionStatus::Connected || !session) {
        alwaysLogAsTrace("Not enrolled to CM, skipping the license push", 0, {});
        return;
    }

    CancellationToken token;
    if (auto result = session->Bundle().license->ResubmitLicense(token); result.IsErr()) {
        alwaysLogAsInfo(simple_format("[OcmService] license push failed error=%", Describe(result.Error())), 0, {});
    }
}

void OcmService::InvalidateCmVersionCache() const {
    _cm_version_known.store(false, std::memory_order_release);
}

/* FD-7830 -- how often the CM version is worth asking about.
 *
 * It changes when somebody upgrades the Central Management server, which is not something a drive
 * can miss by a minute. The caller that sets the cadence is the Engines page's 2 s EngineStatus
 * poll, so anything on the order of a minute turns ~30 network calls per minute into one. */
constexpr std::chrono::seconds kCmVersionCacheTtl{ 60 };

/* FD-7830 -- the Engines page polls EngineStatus every 2 s, and this answer rides on that poll
 * (ShouldUpdateFromCm -> ResolveOnlineUpdateAvailability -> GetEngineStatus). Before this it bought
 * a fresh answer with a blocking HTTP GET to CM, under _op_mutex, on every single ask.
 *
 * What that cost, measured on build 4.4.10.13763 with CM unreachable: each FetchCmVersion sat on
 * the 10 s connect timeout while holding _op_mutex, so the calls served strictly one at a time --
 * six a minute against thirty arriving. The handlers that could not get in did not fail, they
 * WAITED, each holding its MsgServer admission slot; the backlog grew by ~24 a minute until it hit
 * kMaxInFlightHandlers (256) ten minutes later, at which point MsgServer refused four of every five
 * EngineStatus messages and the operator watched the engine list flicker in and out.
 *
 * Note the shape of that failure: the drive was not asking a question it needed an answer to. It
 * was asking the SAME question thirty times a minute and paying a network round trip for each.
 *
 * So the answer is now cached, and the probe behind it is single-flight and skipped entirely when
 * the connection supervisor already knows there is nothing to talk to. Each of the three is doing
 * a different job:
 *
 *   - THE SUPERVISOR CHECK is what fixes the reported bug, and it costs nothing. An unreachable CM
 *     is a fact the drive already holds -- the supervisor maintains it and the state machine is the
 *     authority -- so probing for it is a second opinion bought with a 10 s stall. The verdict is
 *     unchanged: FetchCmVersion against a CM that is not connected would have failed and this would
 *     have returned false. It returns false now too, immediately. Same answer, no wait, no lock.
 *     ResolveOnlineUpdateAvailability() already reads the supervisor this way for
 *     central_management_connected; this is the sibling call catching up with it.
 *   - THE TTL is what keeps the CONNECTED drive out of the same trap. A reachable CM answers in
 *     milliseconds rather than seconds, so it cannot build the backlog above, but it would still
 *     take _op_mutex thirty times a minute -- the same mutex FetchEngineMetadescriptor,
 *     SyncReports, DownloadFirmwareFile and both enrollment paths need, including during the very
 *     update the operator is watching.
 *   - SINGLE-FLIGHT bounds the worst case that remains: a CM the supervisor still believes in but
 *     which has stopped answering. One caller waits out the timeout; everyone else is served the
 *     established verdict instead of queueing behind it. Same pattern, and for the same reason, as
 *     OpswatDownloadsReachabilitySingleFlight() on the OPSWAT-downloads side of this gate. */
bool OcmService::IsCmVersionCompatible() const {
    /* The supervisor is the authority on reachability, and reading it takes no lock of ours. */
    if (_state_machine.Status() != ConnectionStatus::Connected) {
        return false;
    }

    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    if (_cm_version_known.load(std::memory_order_acquire)) {
        const std::chrono::steady_clock::duration age{
            now.count() - _cm_version_checked_at.load(std::memory_order_relaxed)
        };
        if (age < kCmVersionCacheTtl) {
            return _cm_version_compatible.load(std::memory_order_relaxed);
        }
    }

    bool expected = false;
    if (!_cm_version_probe_in_flight.compare_exchange_strong(expected, true)) {
        /* Someone is already asking. Answer with what is established, and with `false` if nothing
         * is established yet -- the caller is a 2 s poll and will ask again. */
        return _cm_version_known.load(std::memory_order_acquire) && _cm_version_compatible.load(std::memory_order_relaxed);
    }
    /* `mutable`, so it is a plain non-const reference even here. */
    struct ClearFlag {
        std::atomic<bool> &flag;
        ~ClearFlag() { flag.store(false, std::memory_order_release); }
    } clear_flag{ _cm_version_probe_in_flight };

    bool compatible = false;
    {
        std::lock_guard lock(_op_mutex);
        if (const auto session = _lifecycle.Current()) {
            CancellationToken token;
            const auto version = session->Bundle().engines->FetchCmVersion(token);
            if (version.IsOk()) {
                auto minVer = _enrollment_store.MinCmVersion();
                if (minVer.empty()) {
                    minVer = DEFAULT_MIN_CM_VERSION;
                }
                compatible = Utils::IsNewer(version.Value(), minVer, true);
            }
        }
    }

    _cm_version_compatible.store(compatible, std::memory_order_relaxed);
    _cm_version_checked_at.store(std::chrono::steady_clock::now().time_since_epoch().count(),
            std::memory_order_relaxed);
    _cm_version_known.store(true, std::memory_order_release);
    return compatible;
}

OcmResult<json11::Json::array> OcmService::FetchEngineMetadescriptor() {
    std::lock_guard lock(_op_mutex);
    const auto session = _lifecycle.Current();
    if (!session) {
        return OcmResult<json11::Json::array>::Err(OcmError::NotConnected);
    }

    CancellationToken token;
    return session->Bundle().engines->FetchEngineMetadescriptor(token);
}

json11::Json::array OcmService::FilterLicensedEngines(json11::Json::array coreEngines, json11::Json::array cmEngineDescriptor) {
    if (cmEngineDescriptor.empty()) {
        return json11::Json::array{};
    }

    for (auto &coreEng : coreEngines) {
        const auto coreEngID = coreEng["eng_id"].string_value();
        const auto pos = std::find_if(cmEngineDescriptor.begin(), cmEngineDescriptor.end(), [&](const json11::Json &element) -> bool {
            return element["engine_id"].string_value() == coreEngID;
        });
        if (pos != cmEngineDescriptor.end()) {
            if (coreEng["type"].string_value() == "database") {
                json11::Json::object tmp = pos->object_items();
                tmp["database_core_version"] = coreEng["db_ver"].string_value();
                tmp["db_core_state"] = coreEng["state"].string_value();
                (*pos) = tmp;
            } else if (coreEng["type"].string_value() == "engine") {
                json11::Json::object tmp = pos->object_items();
                tmp["engine_core_version"] = coreEng["eng_ver"].string_value();
                tmp["eng_core_state"] = coreEng["state"].string_value();
                (*pos) = tmp;
            }
        }
    }

    const auto engVec = GetLicensedEnginesRegEx();
    std::vector<std::regex> engRegExVec;
    for (const auto &eng : engVec) {
        engRegExVec.emplace_back(eng);
    }

    cmEngineDescriptor.erase(std::remove_if(cmEngineDescriptor.begin(), cmEngineDescriptor.end(), [engRegExVec](const json11::Json &ele) {
        if (Utils::IsHiddenCooEngineId(ele["engine_id"].string_value())) {
            return true;
        }
        for (const auto &engRegEx : engRegExVec) {
            if (std::regex_match(ele["engine_id"].string_value(), engRegEx)) {
                return false;
            }
        }
        return true;
    }),
            cmEngineDescriptor.end());

    return cmEngineDescriptor;
}

FirmwareCatalogReadiness OcmService::AwaitFirmwareCatalogReadiness() {
    const auto record = _enrollment_store.Snapshot();
    if (!record.WantsSession() || record.configuration.base_url.empty()) {
        return FirmwareCatalogReadiness::NotManaged;
    }
    if (_shutdown_requested.load() || !_supervisor) {
        return FirmwareCatalogReadiness::Cancelled;
    }

    const auto attempt = _supervisor->AwaitInitialAttempt();
    if (attempt.generation != record.generation) {
        /* A lifecycle replacement won while the check was waiting. Do not use a session or a
         * verdict from the old CM relationship; the current request ends as a CM lifecycle
         * failure and the next UI check resolves the new generation. */
        alwaysLogAsInfo("[OcmService] firmware catalog check ignored a superseded lifecycle attempt", 0,
                json11::Json::object({ { "requested_generation", std::to_string(record.generation) },
                        { "attempt_generation", std::to_string(attempt.generation) } }));
        return FirmwareCatalogReadiness::Cancelled;
    }

    switch (attempt.outcome) {
        case ConnectionSupervisor::InitialAttemptOutcome::Ready: {
            std::lock_guard lock(_op_mutex);
            const auto session = _lifecycle.Current();
            if (!session || session->Generation() != record.generation || _state_machine.Status() != ConnectionStatus::Connected) {
                /* The session that earned the Ready verdict is no longer the connected one: the
                 * connection it described was lost (or the enrollment replaced it) after it was
                 * established. That is a reachability problem for this check, not a no-update. */
                alwaysLogAsInfo("[OcmService] firmware catalog session lost after the first lifecycle attempt", 0, {});
                return FirmwareCatalogReadiness::ReachabilityFailure;
            }
            return session->Bundle().SupportsFirmwareCatalog() ? FirmwareCatalogReadiness::Ready
                                                               : FirmwareCatalogReadiness::CapabilityUnavailable;
        }
        case ConnectionSupervisor::InitialAttemptOutcome::RetryableFailure:
            return FirmwareCatalogReadiness::ReachabilityFailure;
        case ConnectionSupervisor::InitialAttemptOutcome::AuthorizationFailure:
            return FirmwareCatalogReadiness::AuthorizationFailure;
        case ConnectionSupervisor::InitialAttemptOutcome::TerminalFailure:
            return FirmwareCatalogReadiness::TerminalFailure;
        case ConnectionSupervisor::InitialAttemptOutcome::Cancelled:
            return FirmwareCatalogReadiness::Cancelled;
        case ConnectionSupervisor::InitialAttemptOutcome::Pending:
            break;
    }
    return FirmwareCatalogReadiness::Cancelled;
}

bool OcmService::DownloadFirmwareFile(const FirmwareFileLocations &locations, const std::string &tgzDestPath,
        const std::string &ymlDestPath, std::string &err, std::string &resolvedUrl,
        std::function<bool(double, double)> downloadProgress) {
    std::lock_guard lock(_op_mutex);
    const auto session = _lifecycle.Current();
    if (!session || !session->Bundle().SupportsFirmwareCatalog()) {
        err = "Central Management is not connected";
        return false;
    }

    _firmware_operation_in_progress.store(true);
    CancellationToken token;
    const auto result = session->Bundle().firmware->DownloadFirmware(locations, tgzDestPath, ymlDestPath, token, downloadProgress);
    _firmware_operation_in_progress.store(false);
    if (result.IsErr()) {
        err = "Central Management firmware download failed";
        return false;
    }
    resolvedUrl = result.Value();
    return true;
}

OcmResult<FirmwareFile> OcmService::ResolveFirmwareFile(int platformId, std::string &err) {
    std::lock_guard lock(_op_mutex);
    const auto session = _lifecycle.Current();
    if (!session || !session->Bundle().SupportsFirmwareCatalog()) {
        err = "Central Management is not connected";
        return OcmResult<FirmwareFile>::Err(OcmError::NotConnected);
    }

    _firmware_operation_in_progress.store(true);
    CancellationToken token;
    const auto result = session->Bundle().firmware->ResolveFirmwareFile(platformId, token);
    _firmware_operation_in_progress.store(false);
    if (result.IsErr()) {
        err = "Central Management firmware check failed";
    }
    return result;
}

OcmResult<bool> OcmService::CheckFirmwareFileAvailable(int platformId, const std::string &ymlDestPath, std::string &err) {
    std::lock_guard lock(_op_mutex);
    const auto session = _lifecycle.Current();
    if (!session || !session->Bundle().SupportsFirmwareCatalog()) {
        err = "Central Management is not connected";
        return OcmResult<bool>::Err(OcmError::NotConnected);
    }

    _firmware_operation_in_progress.store(true);
    CancellationToken token;
    const auto result = session->Bundle().firmware->CheckFirmwareManifest(platformId, ymlDestPath, token);
    _firmware_operation_in_progress.store(false);
    if (result.IsErr()) {
        err = "Central Management firmware check failed";
    }
    return result;
}

/* A property of the installed package, not of any enrollment (CentralMgmtSchema.h): recorded
 * whether or not the device is enrolled right now, and kept across an unenroll. */
void OcmService::UpdateMinCmVersionFromPackage(const std::string &minVer) {
    _enrollment_store.SetMinCmVersion(minVer);
    /* FD-7830 -- the cached verdict is a comparison against this threshold, so moving the threshold
     * can flip it without the CM server itself having changed. */
    InvalidateCmVersionCache();
}

} // namespace mdd::ocm
