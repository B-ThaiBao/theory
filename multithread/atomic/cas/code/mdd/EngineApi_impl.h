#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <fstream>
#include <mutex>
#include <optional>
#include <thread>

#include "../DlOpswatEngineDownloader.h"
#include "../Engine.h"
#include "../EngineDownloadProgress.h"
#include "../HardwareScanRecommendation.h"
#include "../OCM/OcmConnectivityView.h"
#include "../OCM/service/OcmService.h"
#include "../UpdateService.h"
#include "../scan_activation/ScanEngineReadiness.h"
#include "../settings/FiletypeAnalysis.h"
#include "../settings/configuration.h"
#include "../settings/settings_ocm.h"
#include "../smartscan/SmartScanProfile.h"
#include "../update/application/EngineStandby.h"
#include "../update/application/EntitledEngineInventory.h"
#include "../update/domain/BootstrapEngines.h"
#include "../update/domain/DeploymentPolicy.h"
#include "../update/domain/EngineCatalog.h"
#include "../update/domain/EngineId.h"
#include "../update/domain/OnlineUpdateAvailability.h"
#include "../update/infrastructure/CorePackageMapper.h"
#include "../update/infrastructure/CoreTransferTelemetryAdapter.h"
#include "../update/infrastructure/CurlDownloadSourceProbe.h"
#include "../update/infrastructure/EngineInventoryService.h"
#include "../update/infrastructure/EngineStatusPresenter.h"
#include "../update/infrastructure/EngineUpdateSessionRegistry.h"
#include "../update/infrastructure/LicenseFileEngineCatalog.h"
#include "../update/infrastructure/PosixFileSystem.h"

extern bool RestrictionCheckPassed(MsgServer::Message message, std::string activity);
/* FD-6356: defined in ScanApi_impl.h (included after this header by mdd.cpp). */
extern const char kNoMountedMediaScanError[];
extern bool HasMountedScanTarget(const json11::Json::array &media_list);
/* true when File Type and Archive are pinned and active (already pinned, or freshly deployed);
 * false when the pinned packages are missing or the deploy did not come up. */
void TriggerCustomScan(MsgServer::Message message);
// Start Engine Initialization
void InitEngineStatus(MsgServer::Message message) {
    // Response message
    message.type = "InitEngineStatus";
    message.outPayload = Json::object{ {} }; // Empty message

    message.Send();
}

void DisableExcludeEngine() {
    std::map<std::string, std::string> engines; // engine_name: eng_id
    auto engineList = Engine::Instance()->GetAllEngines();
    for (auto &engine : engineList) {
        auto engName = engine["eng_name"].string_value();
        toLower(engName);
        engines.insert(std::make_pair(engName, engine["eng_id"].string_value()));
    }

    std::for_each(engines.begin(), engines.end(), [](auto &element) {
        if (true == Configuration::Instance()->DoesExclude(element.first)) {
            (void)UpdateService::Instance().Lifecycle().Disable(mdd::update::EngineId(element.second));
            alwaysLogAsInfo("Disable excluded engine: " + element.second, 0, {});
        }
    });
}

Json::object RetrieveUpdateInfo(string apiKey) {
    Json::object updateInfo; // Empty list - size is 0

    stringstream requestBody;
    Curl::headers_t headers;
    const string URL = R"END(http://localhost:8008/admin/update/info)END";
    const string METHOD = "GET";
    headers["apikey"] = apiKey; // Require session id (apiKey)
    headers["content-type"] = "application/json; charset=utf-8";
    headers["accept"] = "application/json";
    headers["accept-charset"] = "utf-8, iso-8859-1";

    // If API Key is empty
    if (true == apiKey.empty())
        return updateInfo; // Return empty list

    // Perform Curl request
    Json parsedObjectItems = PerformCurlRequest(METHOD, URL, headers, requestBody, LogLevel::trace);
    if (parsedObjectItems.is_object()) {
        updateInfo = parsedObjectItems.object_items();
    } else {
        updateInfo.clear(); // Make sure list is empty
    }

    return updateInfo;
}

/* FD-5582 / FD-8013: a session starts with every engine switched off, File Type and Archive
 * included, and a scan switches on what it needs. The concurrency is EngineStandby's. */
void SwitchEnginesToStandby() {
    auto &updates = UpdateService::Instance();
    (void)mdd::update::EngineStandby(updates.EngineStatus(), updates.Lifecycle(),
            mdd::update::ConcurrencyLimit::AtMost(updates.Policy().standby_concurrency))
            .SwitchOffAll();
}

#include "EngineStatusNotify.h"

/* FD-7593: UpdateEngineOnBoot, PinFiletypeArchive and their FSM wrappers are gone. Boot updates
 * now go through UpdateService::Instance().Manager().Start({Boot}), and File Type / Archive
 * deployment is EngineBootstrapService, which runs inside the update workflow and holds the drive
 * critical section only for as long as it actually needs it. */
int get_engine_outdated_days(int &engine_outdated_number, const json11::Json &settings) {
    // auto settings = MdSettingsProxy::Instance().Settings();
    // auto product_type_str = Utils::License::GetProductTypeString();
    auto product_type_str = settings["license"]["product_type"].string_value();
    engine_outdated_number = settings["engine_policy"]["engine_outdated_number"][product_type_str]["input"].int_value();
    return settings["engine_policy"]["engine_outdated_days"].int_value();
}

bool should_be_lock(ScanMode scan_mode, const json11::Json &settings, int8_t &engine_outdated_count, int8_t &engine_outdated_days) {
    engine_outdated_count = 0;
    engine_outdated_days = 0;
    if (settings["engine_policy"].is_null()) {
        alwaysLogAsInfo("engine_policy does not exist in settings, maybe settings from old workflow", 0, {});
        return false;
    }
    UpdateEngineStat();
    auto engine_list = Engine::Instance()->GetAllEngines();
    engine_list.erase(std::remove_if(engine_list.begin(), engine_list.end(), [](auto &ele) {
        return ele["engine_type"].string_value() != "av";
    }),
            engine_list.end());
    int engine_outdated_number;
    engine_outdated_days = get_engine_outdated_days(engine_outdated_number, settings);
    const auto count_outdated_for_scan = [&](const json11::Json::array &scan_engine_list) {
        engine_outdated_count = static_cast<int8_t>(CountOutdatedSelectiveAvEngines(
                scan_engine_list, engine_list, static_cast<uint>(engine_outdated_days)));
    };
    if (scan_mode == ScanMode::CUSTOM_SCAN || scan_mode == ScanMode::SMART_SCAN) {
        count_outdated_for_scan(Configuration::Instance()->GetEngineList().array_items());
        return 0 < engine_outdated_count;
    }
    /* FULLSCAN & QUICKSCAN */
    if (Configuration::Instance()->GetEngineBaseHw()) { /* FD-5332 */
        auto engines_list_fr_options = Configuration::Instance()->GetEngineList().array_items();
        engines_list_fr_options.erase(std::remove_if(engines_list_fr_options.begin(), engines_list_fr_options.end(), [](const auto &ele) {
            if (ele["engine_type"].string_value() == "av" && ele["selective"].bool_value()) {
                return false;
            } else {
                return true;
            }
        }),
                engines_list_fr_options.end());
        alwaysLogAsInfo("[GetEngineBaseHw] engines_list_fr_options", 0, engines_list_fr_options);
        engine_outdated_number = static_cast<int>(engines_list_fr_options.size());
        count_outdated_for_scan(engines_list_fr_options);
        alwaysLogAsInfo("[GetEngineBaseHw] engine_outdated_count", 0, engine_outdated_count);
        return engine_outdated_count > engine_outdated_number;
    }
    if (Configuration::Instance()->IsLowHardware()) {
        alwaysLogAsInfo("Low hardware, check engine outdated for ahnlab only", 0, {});
        /* AhnLab under whatever package generation MD Core reports it (FD-7958: by family). */
        const auto ahnlab = std::find_if(engine_list.cbegin(), engine_list.cend(), [](const auto &ele) {
            return mdd::update::SameEngine(ele["eng_id"].string_value(), kSmartScanAhnlabEngine);
        });
        const auto ahnlab_id = ahnlab == engine_list.cend() ? std::string(kSmartScanAhnlabEngine) : (*ahnlab)["eng_id"].string_value();
        if (EngineIsAbandonedInPackages(engine_list, ahnlab_id)) {
            return false;
        }
        auto iter = std::find_if(engine_list.cbegin(), engine_list.cend(), [&engine_outdated_days, &ahnlab_id](const auto &ele) {
            auto ele_obj = ele.object_items();
            auto is_outdated = Utils::is_engine_outdated(ele_obj, engine_outdated_days);
            return (ele_obj["eng_id"].string_value() == ahnlab_id) && !is_outdated;
        });
        return (!(iter != engine_list.cend()));
    }
    count_outdated_for_scan(Configuration::Instance()->GetEngineList().array_items());
#ifdef MDD_DEBUG
    json11::Json::object tmp_log{ { "engine_outdated_number", engine_outdated_number }, { "engine_outdated_count", static_cast<double>(engine_outdated_count) } };
    alwaysLogAsInfo("should_be_lock", 0, tmp_log);
#endif
    return (engine_outdated_count > engine_outdated_number);
}

namespace {

/* FD-7059 -- the licensed engine set and where each one's package has got to.
 *
 * Built per call rather than held: the licence file and the package directories both change under
 * the drive's feet (an activation, a Smart Touch copy) and a cached answer would go stale exactly
 * when the operator is watching the page to see it change. Both reads are a licence file and two
 * directory listings -- no MD Core call, which is what lets this answer while Core is still coming
 * up. */
std::vector<mdd::update::EntitledEngine> SurveyEntitledEngines() {
    mdd::update::infra::PosixFileSystem filesystem;
    mdd::update::infra::LicenseFileEngineCatalog catalog;
    return mdd::update::EntitledEngineInventory(filesystem, catalog).Survey();
}

} // namespace

/* Get Engine status from MD Core.
 *
 * FD-7958: `scope` decides which question `engine_list` answers (EngineListScope). Inventory -- only
 * the Engines page asks for it -- is every licensed engine, held by MDD through MD Core's momentary
 * silences, so an engine never vanishes from the page while MD Core replaces its package.
 * LiveSelection, the default, is MD Core's live rows only, because this helper also answers the
 * custom-scan trigger, whose engine list becomes the operator's engine picker: an engine MD Core is
 * not running this moment must not be offered for a scan on the strength of a remembered row. */
json11::Json::object GetEngineStatusHelper(mdd::update::EngineListScope scope = mdd::update::EngineListScope::LiveSelection) {
    /* FD-7612: single-flight refresh. Every EngineStatus message runs on its own detached
     * thread (MsgServer spawns one per message), so a client polling faster than MD Core
     * responds -- e.g. a leaked UI interval while Core 500s during boot -- piles up
     * thousands of threads all blocked in these HTTP calls and pins every core. Let one
     * thread refresh at a time; concurrent callers are served from Engine's cache below. */
    static std::atomic_bool refresh_in_flight{ false };
    bool expected = false;
    if (refresh_in_flight.compare_exchange_strong(expected, true)) {
        struct ClearFlag {
            std::atomic_bool &flag;
            ~ClearFlag() { flag.store(false); }
        } clear_flag{ refresh_in_flight };
        // If first time in, check to see if there is 0 engines, if no engines tell core to update
        auto apiKey = RetrieveAPIKey();
        auto rawPackages = RetrieveEngineStatus(apiKey);
        const auto rawPackageRows = rawPackages.value_or(json11::Json::array{});
        mdd::update::infra::CoreTransferTelemetryAdapter::ObserveCorePackages(rawPackageRows);
        Engine::Instance()->UpdatePackageList(rawPackages);
        mdd::update::infra::EngineUpdateSessionRegistry::Shared().ReconcileWithCore(rawPackageRows);
        // FD-5289: this path refreshes engine state straight from Core (RetrieveEngineStatus) rather
        // than via UpdateEngineStat(), so it needs its own call -- Engine::Instance()'s own lists are
        // already filtered by ParsePackages(), but rawPackages here still carries whatever Core itself
        // reports, which is what this needs to see to disable it there too.
        DisableHiddenCooEngines(rawPackageRows);
        DlOpswatEngineDownloader::Instance()->TryCopyMetadescriptorIfReady();
        Engine::Instance()->UpdateInfo(RetrieveUpdateInfo(apiKey));
        Engine::Instance()->UpdateDlpStatus();
        Engine::Instance()->UpdateVulnStatus();
        DisableExcludeEngine();
    }

    json11::Json::object engine_state;
    /* Live counts (Engine.h): what MD Core reports right now, whichever scope `engine_list` has. */
    engine_state["total_engines"] = Engine::Instance()->GetTotalEngNo();
    engine_state["active_engines"] = Engine::Instance()->GetActiveEngNo();
    engine_state["last_update"] = Engine::Instance()->GetLastUpdate();
    engine_state["engine_list"] = Engine::Instance()->GetAllEngines();
    engine_state["archive_active"] = Engine::Instance()->IsEngineKindActive(mdd::update::EngineKind::Archive);
    engine_state["filetype_active"] = Engine::Instance()->IsEngineKindActive(mdd::update::EngineKind::FileType);

    mdd::update::EngineStatusPresentationInput presentation;
    presentation.scope = scope;
    presentation.core_engine_rows = engine_state["engine_list"].array_items();
    presentation.session_engines = mdd::update::infra::EngineUpdateSessionRegistry::Shared().ActiveEngines();
    presentation.active_ocm_transfers =
            EngineDownloadProgress::Instance().SnapshotByEngine(EngineDownloadProgress::kSourceOcm);
    presentation.active_live_scan_transfers =
            EngineDownloadProgress::Instance().SnapshotByEngine(EngineDownloadProgress::kSourceLiveScan);
    presentation.active_core_transfers =
            EngineDownloadProgress::Instance().SnapshotByEngine(EngineDownloadProgress::kSourceCore);
    if (scope == mdd::update::EngineListScope::Inventory) {
        presentation.records = mdd::update::infra::EngineInventoryService::Shared().CurrentRecords();
        presentation.entitled_engines = SurveyEntitledEngines();
    }

    auto engine_list = mdd::update::EngineStatusPresenter::BuildEngineList(presentation);

    for (auto &engine : engine_list) {
        if (engine["type"].string_value() == "engine") {
            auto selective = Configuration::Instance()->IsSelectiveEngine(engine["eng_id"].string_value());
            auto engine_obj = engine.object_items();
            engine_obj["selective"] = selective;
            engine = engine_obj;
        }
    }

    auto settings = MdSettingsProxy::Instance().Settings();
    int engine_outdated_number;
    auto engine_outdated_days = get_engine_outdated_days(engine_outdated_number, settings);
    for (auto &engine : engine_list) {
        if (engine["engine_type"].string_value() == "av") {
            auto ele_obj = engine.object_items();
            ele_obj["outdated"] = Utils::is_engine_outdated(ele_obj, engine_outdated_days);
            engine = ele_obj;
        }
    }

    engine_state["engine_list"] = engine_list;
    engine_state["live_scan_engines"] = DlOpswatEngineDownloader::Instance()->GetEngineStatus();

#ifdef MDD_DEBUG
    {
        auto tmp_eng = engine_list;
        tmp_eng.erase(std::remove_if(tmp_eng.begin(), tmp_eng.end(), [](auto engine) -> bool {
            if (mdd::update::IsBootstrapEngine(mdd::update::EngineId(engine["eng_id"].string_value()))) {
                return false;
            }
            return true; }),
                tmp_eng.end());
        alwaysLogAsInfo("[FTnARC] engine status", 0, tmp_eng);
    }
#endif
    return engine_state;
}

json11::Json OutdatedEnginesChecking(const json11::Json &engines) {
    auto settings = MdSettingsProxy::Instance().Settings();
    if (CurrentScan()) {
        settings = CurrentScan()->Settings().object_items();
    }
    int engine_outdated_number;
    auto engine_outdated_days = get_engine_outdated_days(engine_outdated_number, settings);
    json11::Json::array engine_list;

    for (const auto &engine : engines.array_items()) {
        auto engine_obj = engine.object_items();
        auto eng_id = engine["eng_id"].string_value();
        if (!mdd::update::IdIsKind(eng_id, mdd::update::EngineKind::DataLossPrevention)) {
            auto outdated = Utils::is_engine_outdated(engine_obj, engine_outdated_days);
            engine_obj["outdated"] = outdated;
        }
        engine_list.push_back(engine_obj);
    }
    return engine_list;
}

json11::Json ShortenEngineStatus() {
    UpdateEngineStat();
    json11::Json::array retVal;
    auto engines = Engine::Instance()->GetAllEngines();
    engines.erase(std::remove_if(engines.begin(), engines.end(), [](const auto &ele) { return mdd::update::IsBootstrapEngine(mdd::update::EngineId(ele["eng_id"].string_value())); }),
            engines.end());
    for (const auto &ele : engines) {
        if (mdd::update::infra::PackageIsActive(ele)) {
            retVal.push_back(json11::Json::object{ { "eng_name", ele["eng_name"].string_value() }, { "eng_id", ele["eng_id"].string_value() }, { "eng_ver", ele["eng_ver"].string_value() }, { "db_ver", ele["db_ver"].string_value() }, { "def_time", ele["def_time"].string_value() }, { "outdated", false } });
        }
    }
    auto engine_status = OutdatedEnginesChecking(retVal).array_items();
    std::sort(engine_status.begin(), engine_status.end(), [](auto a, auto b) { return (a["eng_name"].string_value() < b["eng_name"].string_value()); });
    return engine_status;
}

void UpdateEngineStatusWhileScanning(MsgServer::Message message) {
    CurrentScan()->SetTotalAvEngine(); /* for DetectedEngine */
    message.type = "UpdateEngineStatusWhileScanning";
    message.outPayload["engine_status"] = ShortenEngineStatus();
    message.Send();
}
/* after trigger scan, CurrentScan() is NOT null, send_to_ui = true */
void WaitingEngine(MsgServer::Message message, bool send_to_ui = false) {
    auto start = high_resolution_clock::now();
    int waiting_engine_duration = 1800;
    auto cached_engine_status = ShortenEngineStatus().array_items();
    if (false == WaitFor(waiting_engine_duration, 2, [&cached_engine_status, message, send_to_ui]() -> bool {
                            UpdateEngineStat();
                            if (send_to_ui){
                                auto immediately_engine_status = ShortenEngineStatus().array_items();
                                if (cached_engine_status != immediately_engine_status){
                                    cached_engine_status = immediately_engine_status;
                                    UpdateEngineStatusWhileScanning(message);
                                }
                            }

                            const auto packages = UpdateEngineStat().array_items();
                            const auto engine_list = Configuration::Instance()->GetEngineList().array_items();
                            const auto readiness = mdd::scan_activation::EvaluateScanEngineReadiness(
                                    engine_list, packages);
                            if (!readiness.ready) {
                                alwaysLogAsInfo(mdd::scan_activation::DescribeScanEngineReadinessFailure(readiness),
                                        0, {});
                            }
                            return readiness.ready; }).Wait()) {
        alwaysLogAsError(simple_format("[NOT OK] engines not ready for scan, timeout duration: % s", waiting_engine_duration), 0, {});
        if (send_to_ui) {
            UpdateEngineStatusWhileScanning(message);
        }
        return;
    }
    auto stop = high_resolution_clock::now();
    alwaysLogAsInfo(simple_format("[OK] scan engines ready, waiting duration: % s", std::to_string(duration_cast<seconds>(stop - start).count())), 0, {});
    if (send_to_ui) {
        UpdateEngineStatusWhileScanning(message);
    }
}

/* Defined further down, and needed here: the CM-or-internet choice this gate must not make for
 * itself. */
bool ShouldUpdateFromCm();

namespace {

/* FD-7244 -- the one place the `can_update` payload is shaped, so the two callers below cannot
 * disagree about what the UI receives. */
json11::Json::object EngineUpdateGatePayload(const mdd::update::OnlineUpdateAvailability &availability) {
    json11::Json::object payload{ { "can_update", availability.permitted },
        /* Stable slug alongside the sentence. The UI renders `error`; this exists so a support log
         * or a later UI change can tell "no CM" from "no internet" from "too little RAM" without
         * parsing prose. */
        { "reason", mdd::update::Describe(availability.reason) } };
    switch (availability.reason) {
        case mdd::update::OnlineUpdateBlockReason::None:
            break;
        case mdd::update::OnlineUpdateBlockReason::MinimumRequirements:
            payload["error"] = mdd::update::kEngineDeploymentMinimumRequirementsMessage;
            break;
        case mdd::update::OnlineUpdateBlockReason::CentralManagementUnreachable:
            payload["error"] = mdd::update::kCentralManagementUnreachableMessage;
            break;
        case mdd::update::OnlineUpdateBlockReason::OpswatDownloadsUnreachable:
            payload["error"] = mdd::update::kOpswatDownloadsUnreachableMessage;
            break;
    }
    return payload;
}

/* The hardware question ALONE. Nothing here has touched the network, so nothing here may claim the
 * network is down.
 *
 * Spelled out rather than left to the struct default, because leaving it to the default is the bug
 * this replaces: `opswat_downloads_reachable` defaulted to false, so the session push -- which never
 * probes, by design -- decided `blocked.downloads_unreachable` and told every operator at every boot
 * that the drive "cannot reach the OPSWAT update service", before a single packet had been sent. The
 * probe running two seconds later said `reachable`, 93 times in a row, over the top of a message the
 * UI had already been handed. */
mdd::update::OnlineUpdateAvailabilityInputs HardwareGateOnly() {
    mdd::update::OnlineUpdateAvailabilityInputs inputs;
    inputs.deployment_permitted = mdd::update::EngineDeploymentPermitted(DetectHostScanRuntime().ram_gb);
    inputs.opswat_downloads_reachable =
            mdd::update::PermitsOnlineUpdate(mdd::update::DownloadSourceReachability::Unknown);
    return inputs;
}

/* FD-7244 QA -- ONE probe at a time, and "I DO NOT KNOW YET" MUST NOT READ AS "YOU ARE OFFLINE".
 *
 * Single-flight for the same reason as the FD-7612 guard in GetEngineStatusHelper() above:
 * MsgServer spawns a detached thread per message, the Engines page polls EngineStatus every 2 s,
 * and this probe can outlast that interval. Without a guard a poll that outpaces the probe piles
 * up threads all blocked in the same HTTP call.
 *
 * THE BUG THIS REPLACES. The verdict was a bool seeded `false`, handed to every caller that
 * overlapped a running probe. Since the probe can take longer than the 2 s poll, overlap is the
 * NORMAL case whenever the link is slow -- and at start-up no probe has finished at all. So the
 * absence of an answer was rendered as a definite "offline": the button came up grey on a healthy
 * 32 GB machine seconds after boot, and went grey mid-update while MD Core was visibly downloading
 * from the very host being probed.
 *
 * The verdict is now three-valued and starts at Unknown, and only a DEFINITIVE Unreachable ever
 * disables the button. Unknown and Inconclusive leave it alone. That asymmetry is deliberate: a
 * button wrongly enabled costs one click and an error message, while a button wrongly disabled
 * strands the operator and tells them they are offline while they are not. */
mdd::update::DownloadSourceReachability OpswatDownloadsReachabilitySingleFlight() {
    using Reachability = mdd::update::DownloadSourceReachability;

    static std::atomic_bool probe_in_flight{ false };
    /* Unknown until a probe says otherwise -- never `Unreachable` by default. */
    static std::atomic<Reachability> last_verdict{ Reachability::Unknown };

    bool expected = false;
    if (!probe_in_flight.compare_exchange_strong(expected, true)) {
        /* A probe is already running. Answer with what is established, and with NOTHING if nothing
         * is established yet -- the caller is a 2 s poll and will ask again. */
        return last_verdict.load();
    }
    struct ClearFlag {
        std::atomic_bool &flag;
        ~ClearFlag() { flag.store(false); }
    } clear_flag{ probe_in_flight };

    mdd::update::infra::CurlDownloadSourceProbe probe;
    const auto verdict = probe.ProbeOpswatDownloads();

    /* A timeout does not overwrite what is already known: under a saturated link it is the expected
     * outcome for a perfectly healthy network, so it must not demote an established Reachable. */
    if (verdict != Reachability::Inconclusive) {
        last_verdict.store(verdict);
        return verdict;
    }
    return last_verdict.load();
}

/* The whole gate: hardware, then the ONE source that would actually be used. Shared so the
 * EngineStatus poll and an explicit CanUpdateEngine request cannot drift apart -- two answers to
 * one question is how a button ends up disagreeing with itself. */
mdd::update::OnlineUpdateAvailability ResolveOnlineUpdateAvailability() {
    auto inputs = HardwareGateOnly();
    inputs.central_management_selected = ShouldUpdateFromCm();
    if (inputs.central_management_selected) {
        /* CM's reachability is already tracked -- the connection supervisor maintains it and the
         * state machine is the authority. Probing anything here would be a second opinion about a
         * fact the drive already holds, and costs no network call at all. */
        inputs.central_management_connected =
                mdd::ocm::OcmService::Instance().GetConnectionStatus() == mdd::ocm::ConnectionStatus::Connected;
    } else {
        /* Only asked when it is the source that would actually be used, so a CM-managed drive emits
         * no traffic to the public internet on account of this gate.
         *
         * Anything short of a DEFINITIVE refusal counts as reachable here. The gate exists to stop
         * offering a button that cannot work; it was never meant to answer "is the network fast
         * today", and treating silence as proof of absence is what put a red offline warning on
         * machines that were online. */
        inputs.opswat_downloads_reachable =
                mdd::update::PermitsOnlineUpdate(OpswatDownloadsReachabilitySingleFlight());
    }
    return mdd::update::DecideOnlineUpdateAvailability(inputs);
}

} // namespace

void GetEngineStatus(MsgServer::Message message) {
    logMessage("sending engine status");

    /* FD-7059 -- the one caller that asks for the licence's own view as well.
     *
     * This is the message the Engines page polls, and the page the operator opens during boot to
     * find out what the drive has. Before this, an engine MD Core had not reported was absent from
     * that page entirely, which reads identically whether the package never arrived, whether the
     * licence never covered it, or whether Core is simply still starting -- three different
     * situations with three different next actions, all shown as nothing at all. */
    auto engineStatus = GetEngineStatusHelper(mdd::update::EngineListScope::Inventory);

    /* FD-7244 -- the online-update gate rides on the message the Engines page already polls.
     *
     * The page asks for EngineStatus every 2 s while it is open, so folding the verdict in here is
     * what makes the Online Updates button track reachability in real time: no second poll, no
     * second cadence to keep in step, and the answer arrives with the engine rows it belongs to.
     * That is why it is HERE rather than in GetEngineStatusHelper() -- the helper also serves the
     * LCD notify, a scan-setup response and GetEngine, none of which should cost a network probe.
     *
     * The probe behind this is single-flight (ResolveOnlineUpdateAvailability), so a poll that
     * outpaces it is served the newest verdict instead of queueing a thread behind it. */
    const auto availability = ResolveOnlineUpdateAvailability();
    for (const auto &field : EngineUpdateGatePayload(availability)) {
        engineStatus[field.first] = field.second;
    }

    // Response to UI
    message.type = "EngineStatus";
    message.outPayload = engineStatus;
    message.Send();
}

/* PM requirement: engine deployment is blocked below 8 GiB RAM. CanUpdateEngine answers whether an
 * update may be started from real host memory, not from a mocked pipeline.
 *
 * FD-7244 adds the second half of the question: is there a download source to reach? An online
 * update goes to Central Management or to OPSWAT's download host, never to both, and offering the
 * button when neither can be reached is what made operators read "Online Updates" as the thing that
 * woke their locally-copied engines up.
 *
 * THIS IS THE ON-DEMAND ANSWER AND IT PROBES THE NETWORK. It answers the operator opening the
 * Engines page, before the first EngineStatus poll has come back, so the button is right
 * immediately rather than up to one poll interval later. The steady-state answer rides on
 * EngineStatus itself (GetEngineStatus above) -- both go through
 * ResolveOnlineUpdateAvailability(), so they cannot disagree.
 *
 * Never called from session establishment, which uses SendEngineDeploymentGate() below. */
void CanUpdateEngine(MsgServer::Message message) {
    const auto availability = ResolveOnlineUpdateAvailability();
    alwaysLogAsInfo(std::string("FD-7244 online update gate: ") + mdd::update::Describe(availability.reason) + " source=" + mdd::update::Describe(availability.source), 0, {});

    message.outPayload = EngineUpdateGatePayload(availability);
    message.Send();
}

/* FD-7244 -- the CHEAP answer, for session establishment.
 *
 * Session set-up must not wait on a network probe. It already blocks on RetrieveAPIKey() until MD
 * Core answers, and adding a connect timeout to that on precisely the air-gapped drives this ticket
 * is about would delay every UI on the affected fleet. So the session push answers the hardware
 * question only -- which is exactly what it answered before this ticket -- and the Engines page
 * asks the full question on mount, moments later.
 *
 * The consequence is deliberate and bounded: between session and the Engines page opening, an
 * air-gapped drive reports the button as available. Nothing acts on that but the button's own
 * enabled state, and the page that renders it is the page that corrects it. */
void SendEngineDeploymentGate(MsgServer::Message message) {
    const auto availability = mdd::update::DecideOnlineUpdateAvailability(HardwareGateOnly());
    message.outPayload = EngineUpdateGatePayload(availability);
    alwaysLogAsInfo(std::string("FD-7244 session engine update gate: ") + mdd::update::Describe(availability.reason), 0, message.outPayload);
    message.Send();
}

bool IsCentralMgmtVersionCompatible() {
    return mdd::ocm::OcmService::Instance().IsCmVersionCompatible();
}

namespace {

/* FD-7593: one door. Every trigger builds a typed request and hands it to the single application
 * service; nothing else can start an update. Rejections are synchronous and map onto the payload
 * keys the UI already handles, so the cutover changes no WebSocket contract. */
void StartUpdate(MsgServer::Message message, mdd::update::UpdateSourceKind source, const char *trigger) {
    mdd::update::UpdateRequest request;
    request.source = source;
    request.operator_initiated = (source != mdd::update::UpdateSourceKind::Boot);
    request.trigger = trigger;

    auto started = UpdateService::Instance().Manager().Start(request);
    if (started.IsErr()) {
        message.outPayload = UpdateService::FailurePayload(started.Error());
        message.Send();
        return;
    }
    /* The operation runs on its own thread; the UI follows it through the existing 2 s
     * EngineStatus polling, exactly as before. */
    message.outPayload = json11::Json::object{ { "result", "Update triggered successfully." } };
    message.Send();
}

/* FD-7799 -- block the calling thread until MD Core has File Type and Archive active.
 *
 * Every other engine on the drive is scanned through those two, so nothing else should be competing
 * with them for MD Core while they come up. The MD Core engine path enforces that inside the update
 * workflow (EngineReadiness switches the pair on alone, before anything else); this is the same rule
 * for the one downloader that lives outside
 * it.
 *
 * It asks MD Core itself rather than reading Engine's cache, because the cache is only refreshed by
 * GetEngineStatusHelper -- i.e. by the UI polling -- and this must not depend on whether the
 * operator happens to have the Engines page open.
 *
 * BOUNDED, AND PROCEEDS ON TIMEOUT. A drive whose File Type and Archive never come up is a drive
 * with a bigger problem than stale Windows definitions, and the MD Core update path reports that
 * problem itself; refusing the in-session definitions on top of it helps nobody. The budget covers
 * bootstrap's own three attempts with slack -- one attempt took about two minutes on a real drive. */
void WaitForFiletypeAndArchive() {
    constexpr auto kBudget = std::chrono::minutes(15);
    constexpr auto kPollInterval = std::chrono::seconds(2);

    const auto started_at = std::chrono::steady_clock::now();
    bool waited = false;
    while (true) {
        Engine::Instance()->UpdatePackageList(RetrieveEngineStatus(RetrieveAPIKey()));
        if (Engine::Instance()->IsEngineKindActive(mdd::update::EngineKind::FileType) && Engine::Instance()->IsEngineKindActive(mdd::update::EngineKind::Archive)) {
            if (waited) {
                alwaysLogAsInfo(simple_format("FD-7799 in-session definitions: File Type and Archive active after % s, downloading now",
                                        static_cast<int32_t>(std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - started_at).count())),
                        0, {});
            }
            return;
        }
        if (std::chrono::steady_clock::now() - started_at >= kBudget) {
            alwaysLogAsWarning(simple_format("FD-7799 in-session definitions: File Type and Archive did not come up within % s; downloading anyway",
                                       static_cast<int32_t>(std::chrono::duration_cast<std::chrono::seconds>(kBudget).count())),
                    0, {});
            return;
        }
        if (!waited) {
            alwaysLogAsInfo("FD-7799 in-session definitions: holding the Windows definition download until File Type and Archive are active", 0, {});
            waited = true;
        }
        std::this_thread::sleep_for(kPollInterval);
    }
}

} // namespace

void TriggerOnlineEngineUpdate(MsgServer::Message message) {
    message.type = "TriggerOnlineEngineUpdate";

    /* The Windows engine downloader runs on EVERY online update trigger, before the CM/internet
     * branch -- the placement the pre-FD-7593 handler (OnlineEngineUpdate) always had, restored
     * after the cutover left it reachable only on the internet branch, which silently stopped
     * CM-managed drives from refreshing /data/updates/wins_defs. It is a separate package producer
     * for a different consumer (the Windows scan agent), not part of the MD Core update path: it
     * fetches from OPSWAT itself, fails soft without network, and neither observes nor influences
     * the engine update started below. The atomic replaces the old handler-wide `is_busy` guard,
     * scoped to the downloader alone so update admission stays the Manager's decision. */
    static std::atomic_bool windows_download_running{ false };
    if (!windows_download_running.exchange(true)) {
        std::thread([] {
            /* FD-7799 -- and it waits for File Type and Archive, like everything else on this click.
             *
             * The thread used to start downloading the instant the button was pressed, which on a
             * real drive put four `*_windows` descriptor downloads on the wire at 12:04:58 while
             * bootstrap did not report the pair up until 12:08:04. Switching to the In-Session Scan
             * tab showed engines downloading while the Archive/FileType tab still said "installing".
             *
             * The wait lives HERE and not in the downloader, and asks MD Core directly rather
             * than asking the update subsystem: DlOpswatEngineDownloader is not an MD Core update
             * actor and must not become one -- it speaks no Core endpoint, and nothing under update/
             * may reach it (UpdateArchitecture.TheWindowsDefinitionsDownloaderStaysOutsideTheMdCoreUpdatePath).
             * This file is already on both sides of that line, so it is the one place the ordering
             * can be expressed without joining the two paths together. */
            WaitForFiletypeAndArchive();
            DlOpswatEngineDownloader::Instance()->DownloadEngines();
            windows_download_running.store(false);
        }).detach();
    }

    auto central_mgmt = OcmSettings::CentralMgmtSettings();
    auto updateFromCM = central_mgmt["update_from_cm"].object_items();
    if (updateFromCM["engine_update"].bool_value()) {
        if (!mdd::ocm::IsEnrolledWithCentralManagement()) {
            WarningNotification("This Drive is configured to get updates from My OPSWAT Central Management but no server has been configured").Action();
            message.outPayload = json11::Json::object{
                { "error", "Cannot reach configured OCM server" },
                { "shouldConnectOCM", true }
            };
            message.Send();
            return;
        }
        if (!IsCentralMgmtVersionCompatible()) {
            message.outPayload = json11::Json::object{ { "error", "OCM version is not compatible" } };
            message.Send();
            return;
        }
        StartUpdate(message, mdd::update::UpdateSourceKind::CentralManagement, "ui_online_update_button_cm");
        return;
    }

    auto connection = NetworkManager::GetNetworkConnections();
    if (!connection["is_connected"].bool_value()) {
        message.outPayload = json11::Json::object{ { "error", "No internet connection" } };
        message.Send();
        return;
    }

    StartUpdate(message, mdd::update::UpdateSourceKind::Online, "ui_online_update_button");
}

void TriggerOfflineEngineUpdate(MsgServer::Message message) {
    message.type = "TriggerOfflineEngineUpdate";
    StartUpdate(message, mdd::update::UpdateSourceKind::Offline, "ui_offline_update_button");
}

/* Boot: install whatever Smart Touch left on the drive. No operator is watching, so a missing
 * package set is not reported as an error -- it is reported as information (FD-8230): 4.4.8 said
 * "Local updates are not available" at every such boot, FD-7593 made the automatic path silent, and
 * two fresh drives then sat with every engine "Licensed" and no word on why.
 *
 * FD-7593: `trigger` names the lifecycle event that asked. TWO call sites raise a boot update --
 * session establishment (mdd.cpp SendSession) and the license-activation callback
 * (ActivateLicense_caller) -- and before this parameter existed both produced the identical
 * `source.boot` log line, so an automatic update could not be attributed to either without reading
 * thread ids. The parameter is required rather than defaulted: a third caller must state who it is
 * instead of inheriting a wrong answer. */
void UpdateEngineOnBootWrapper(const char *trigger) {
    /* FD-7593: the baseline at the moment a lifecycle event raises an update, named by that event.
     * On a fresh drive the session baseline above is taken BEFORE the license activates, so this is
     * the only sample that shows what MD Core is configured to do once its updater is unblocked. */

    mdd::update::UpdateRequest request;
    request.source = mdd::update::UpdateSourceKind::Boot;
    request.operator_initiated = false;
    request.trigger = trigger;
    UpdateService::Instance().Manager().Start(request);
}

bool ShouldUpdateFromCm() {
    auto central_mgmt = OcmSettings::CentralMgmtSettings();
    auto updateFromCM = central_mgmt["update_from_cm"].object_items();
    bool isManagedByCM = mdd::ocm::IsEnrolledWithCentralManagement();
    bool isEngineUpdateFromCM = updateFromCM["engine_update"].bool_value();
    bool isCMVersionSupport = IsCentralMgmtVersionCompatible();
    return (isManagedByCM && isEngineUpdateFromCM && isCMVersionSupport);
}

void TriggerEnableNonProductionEngines(MsgServer::Message message) {
    message.type = "TriggerEnableNonProductionEngines";
    message.outPayload = {};
    message.Send();
}

void ToggleEngine(MsgServer::Message message) {
    auto payload = message.inPayload;
    string engId = payload["eng_id"].string_value();
    bool active = payload["active"].bool_value();

    auto &lifecycle = UpdateService::Instance().Lifecycle();
    mdd::update::Result<void, mdd::update::UpdateFailure> result =
            mdd::update::Result<void, mdd::update::UpdateFailure>::Ok();
    if (active) {
        const auto enabled = lifecycle.Enable(mdd::update::EngineId(engId));
        if (enabled.IsErr()) {
            result = mdd::update::Result<void, mdd::update::UpdateFailure>::Err(enabled.Error());
        }
    } else {
        result = lifecycle.Disable(mdd::update::EngineId(engId));
    }

    message.type = "ToggleEngine";
    message.outPayload = result.IsOk() ? Json::object{ { "success", true } }
                                       : Json::object{ { "error", mdd::update::Describe(result.Error()) } };
    message.Send();
}

void ToggleAllEngines(bool enable) {
    UpdateEngineStat();
    auto allEngines = Engine::Instance()->GetAllEngines();
    auto &lifecycle = UpdateService::Instance().Lifecycle();
    for (auto engine : allEngines) {
        auto engId = engine["eng_id"].string_value();
        auto isActive = mdd::update::infra::PackageIsActive(engine);
        /* File Type and Archive stay held by MDD whatever the toggle (bootstrap's pin, FD-7226). */
        const bool bootstrap = mdd::update::IsBootstrapEngine(mdd::update::EngineId(engId));
        if (enable) {
            if (!isActive) {
                (void)lifecycle.Enable(mdd::update::EngineId(engId));
            }
            if (!bootstrap) {
                (void)lifecycle.Unpin(mdd::update::EngineId(engId));
            }
        } else {
            if (!bootstrap) {
                (void)lifecycle.Disable(mdd::update::EngineId(engId));
                (void)lifecycle.Pin(mdd::update::EngineId(engId));
            }
        }
    }
}

json11::Json::array GetListEnginesHelper() {
    auto apiKey = RetrieveAPIKey();
    Engine::Instance()->UpdatePackageList(RetrieveEngineStatus(apiKey));
    json11::Json::array packages = Engine::Instance()->GetAllEngines();
    json11::Json::array engines;
    for (auto package : packages) {
        if (package["type"].string_value() == "engine") {
            auto selective = Configuration::Instance()->IsSelectiveEngine(package["eng_id"].string_value());
            engines.insert(engines.end(), json11::Json::object{ { "eng_id", package["eng_id"].string_value() }, { "eng_name", package["eng_name"].string_value() }, { "engine_type", package["engine_type"].string_value() }, { "selective", selective } });
        }
    }
    std::sort(engines.begin(), engines.end(), [](auto a, auto b) {
        return (a["eng_name"].string_value() < b["eng_name"].string_value());
    });
    return engines;
}

json11::Json SmartScanEngineList() {
    const auto saved_settings = MdSettingsProxy::Instance().GetSmartScanSettings().object_items();
    auto engine_list = BuildSmartScanEngineList(saved_settings, GetListEnginesHelper());
    /* FD-7308 Part 2: DLP, Vulnerability and Archive handling are global, immutable Preferences. A Smart
     * Scan profile can never re-enable an engine the global Preferences disabled, so force its selective
     * flag off; a disabled engine is not loaded, so running it would fail the scan start. FD-8124: archive
     * and filetype each follow their own Preference. This is a read-time clamp: the stored profile is
     * untouched, so the selection returns as soon as the Preference is re-enabled. */
    auto settings = MdSettingsProxy::Instance().Settings();
    const bool dlp_pref = settings["dlp"]["enable"].bool_value();
    const bool vuln_pref = settings["vulnerability"]["enable"].bool_value();
    const bool archive_pref = settings["archive_handling"]["enable"].bool_value();
    const bool filetype_pref = mdd::IsFiletypeAnalysisEnabled(settings);
    for (auto &engine : engine_list) {
        auto engine_obj = engine.object_items();
        const auto eng_id = engine_obj["eng_id"].string_value();
        if (!dlp_pref && mdd::update::IdIsKind(eng_id, mdd::update::EngineKind::DataLossPrevention)) {
            engine_obj["selective"] = false;
            engine = engine_obj;
        } else if (!vuln_pref && mdd::update::IdIsKind(eng_id, mdd::update::EngineKind::Vulnerability)) {
            engine_obj["selective"] = false;
            engine = engine_obj;
        } else if (!archive_pref && mdd::update::IdIsKind(eng_id, mdd::update::EngineKind::Archive)) {
            engine_obj["selective"] = false;
            engine = engine_obj;
        } else if (!filetype_pref && mdd::update::IdIsKind(eng_id, mdd::update::EngineKind::FileType)) {
            engine_obj["selective"] = false;
            engine = engine_obj;
        }
    }
    /* FD-8124: MD Core extracts nothing without FileType, so a selected Archive selects FileType too. */
    const bool archive_selected = std::any_of(engine_list.begin(), engine_list.end(), [](const json11::Json &engine) {
        return engine["selective"].bool_value() && mdd::update::IdIsKind(engine["eng_id"].string_value(), mdd::update::EngineKind::Archive);
    });
    for (auto &engine : engine_list) {
        if (archive_selected && mdd::update::IdIsKind(engine["eng_id"].string_value(), mdd::update::EngineKind::FileType)) {
            auto engine_obj = engine.object_items();
            engine_obj["selective"] = true;
            engine = engine_obj;
        }
    }
    return json11::Json(engine_list);
}

json11::Json FullScanEngineList() { /* set selective; exclude filetype & archive */
    auto settings = MdSettingsProxy::Instance().Settings();
    auto engines = GetListEnginesHelper();
    json11::Json::array retVal;
    for (const auto &engine : engines) {
        auto engine_obj = engine.object_items();
        auto engine_type = engine_obj["engine_type"].string_value();
        if (engine_type == "av") {
            engine_obj["selective"] = true;
            retVal.push_back(engine_obj);
        } else if (engine_type == "dlp") {
            engine_obj["selective"] = settings["dlp"]["enable"].bool_value();
            retVal.push_back(engine_obj);
        } else if (engine_type == "oesis") {
            engine_obj["selective"] = settings["vulnerability"]["enable"].bool_value();
            retVal.push_back(engine_obj);
        }
    }
    return retVal;
}

void GetListEngines(MsgServer::Message message) {
    message.type = "ListEngines";
    message.outPayload = Json::object{ { "engines", GetListEnginesHelper() } };
    message.Send();
}

json11::Json::array populateChildren(std::string dir) {
    json11::Json::array children;

    auto contents = Filesystem::ListDir(dir, Filesystem::SortType::alpha_asc);
    for (auto path : contents) {
        if (Filesystem::IsDirectoryString(path)) {
            children.push_back(json11::Json::object{
                    { "label", fs::path(Filesystem::Basename(path)).filename().string() },
                    { "id", path },
                    { "isDir", true },
                    { "children", json11::Json::array() } });
        } else {
            children.push_back(json11::Json::object{
                    { "label", fs::path(path).filename().string() },
                    { "id", path },
                    { "isDir", false } });
        }
    }

    return children;
}

json11::Json::array GetDirectoryChildrenHelper(json11::Json::array dirs) {
    json11::Json::array out;
    auto mediaStatus = MediaManager::I().GetMediaStatusBrief().array_items();
    auto getDiskInfo = [&mediaStatus](const std::string &mountPoint) -> json11::Json::object {
        for (const auto &media : mediaStatus) {
            if (media["mountpoint"].string_value() == mountPoint) {
                json11::Json::object result;
                if (!media["os"].is_null())
                    result["os"] = media["os"].string_value();
                if (!media["devNode"].is_null())
                    result["devNode"] = media["devNode"].string_value();
                // Check for "label" before inserting as "label_partition"
                if (!media["label"].is_null())
                    result["label_partition"] = media["label"].string_value();
                return result;
            }
        }
        return json11::Json::object{};
    };
    for (auto dir : dirs) {
        if (Filesystem::IsDirectoryString(dir.string_value())) {
            std::string dirLabel = fs::path(Filesystem::Basename(dir.string_value())).filename().string();

            json11::Json::object directoryInfo = json11::Json::object{
                { "label", dirLabel },
                { "id", dir.string_value() },
                { "isDir", true },
                { "children", populateChildren(dir.string_value()) }
            };

            auto diskInfo = getDiskInfo(dir.string_value());
            directoryInfo.insert(diskInfo.begin(), diskInfo.end());
            out.push_back(directoryInfo);
        } else {
            alwaysLogAsTrace("GetDirectoryChildren:parenDir loop: received invalid dir path", 0,
                    (json11::Json::object{ { "populate_dir", dir.string_value() } }));
        }
    }
    return out;
}

void GetDirectoryChildren(MsgServer::Message message) {
    alwaysLogAsTrace("Entering GetDirectoryChildren", 0, (json11::Json::object{ { "message", message.inPayload } }));

    message.outPayload = json11::Json::object{ { "node_list", GetDirectoryChildrenHelper(message.inPayload["populate_dirs"].array_items()) } };
    alwaysLogAsTrace("Exiting GetDirectoryChildren", 0, (json11::Json::object{ { "message.outPayload", message.outPayload } }));
    message.Send();
}

void TriggerCustomScan(MsgServer::Message message) {
    if (!RestrictionCheckPassed(message, "CustScan"))
        return;
    /* FD-6356: same gate as TriggerScanInterface — an empty picker tree told the user nothing about why. */
    if (!HasMountedScanTarget(MediaManager::I().GetMediaStatus()["mediaStatus"].array_items())) {
        alwaysLogAsError("TriggerCustomScan: no mounted media, scan refused", 0, {});
        message.outPayload = Json::object{ { "success", false }, { "error", kNoMountedMediaScanError } };
        message.Send();
        return;
    }
    // If NTFS sources were left with show_sys_files after forensic collection,
    // remount them to plain ro before the directory tree is walked so the user
    // does not see NTFS metafiles ($MFT, $AttrDef, etc.) in the file picker.
    {
        auto devNodes = MediaManager::I().TakeShowSysFilesDevNodes();
        for (const auto &devNode : devNodes) {
            auto vol = MediaManager::I().GetVolumeByDev(devNode);
            if (vol.IsEmpty())
                continue;
            auto mp = vol.GetMountPoint();
            if (mp.empty())
                continue;
            if (!mp.empty() && mp.back() == '/')
                mp.pop_back();
            alwaysLogAsInfo("TriggerCustomScan: remounting show_sys_files volume to plain ro",
                    0,
                    (json11::Json::object{ { "devNode", devNode }, { "mountPoint", mp } }));
            if (Utils::UnMount(mp)) {
                std::string out;
                Utils::SimpleSpawn(simple_format("mount -o ro % % 2>&1", devNode, mp), out);
            }
        }
    }
    auto directoryChildren = GetDirectoryChildrenHelper(message.inPayload["populate_dirs"].array_items());
    auto engineStatus = GetEngineStatusHelper();

    // Response to UI
    message.outPayload = Json::object{ { "success", true },
        { "engineStatus", engineStatus },
        { "directoryChildren", directoryChildren },
        { "scan_options", Configuration::Instance()->GetScanOptions().object_items() } };
    message.Send();
}
