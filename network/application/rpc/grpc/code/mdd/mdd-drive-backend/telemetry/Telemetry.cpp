#include "Telemetry.h"

#include "../Utils.h"
#include "../settings.h"
#include "../settings/settings_v2.h"
#include "CollectorEndpoint.h"
#include "HostProbe.h"
#include "TelemetryIdentity.h"
#include <cstdlib>

#ifdef MDD_ENABLE_OPTEL
#include "../DeviceLayout.h"
#include "mdd_drive_optel/Services/GaugeReport.h"
#endif

namespace mdd::telemetry {

namespace {

using Clock = std::chrono::system_clock;

std::string Environment(const char *name) {
    const char *value = std::getenv(name);
    return value != nullptr ? value : "";
}

/* OTEL_METRIC_EXPORT_INTERVAL (ms) when set -- a test sets a short one; the standard's hour
 * otherwise. */
Clock::duration HourlyInterval() {
    const auto configured = std::strtoll(Environment("OTEL_METRIC_EXPORT_INTERVAL").c_str(), nullptr, 10);
    return configured > 0 ? Clock::duration(std::chrono::milliseconds(configured)) : Clock::duration(std::chrono::hours(1));
}

json11::Json CurrentSettings() {
    return json11::Json(MdSettingsProxy::Instance().Settings());
}

// "enable" is the operator's preference, "active" whether the license and engines provide it.
FeatureFlags CurrentFeatureFlags() {
    const auto settings = CurrentSettings();
    const auto on = [&](const char *feature) {
        return settings[feature]["enable"].bool_value() && settings[feature]["active"].bool_value();
    };
    return FeatureFlags{ on("vulnerability"), on("dlp"), on("coo") };
}

bool CanExport() {
#ifdef MDD_ENABLE_OPTEL
    return MetricsEndpointFrom(Environment).Configured();
#else
    return false;
#endif
}

void Send(const Report &report) {
#ifdef MDD_ENABLE_OPTEL
    const auto endpoint = MetricsEndpointFrom(Environment);
    if (!endpoint.Configured() || report.points.empty()) {
        return;
    }
    std::vector<mdd_drive_optel::GaugeDescriptor> descriptors;
    for (const auto &spec : Catalog()) {
        descriptors.push_back({ spec.name, spec.unit, spec.description, spec.is_double });
    }
    std::vector<mdd_drive_optel::GaugePoint> points;
    for (const auto &point : report.points) {
        points.push_back({ point.metric, point.dimensions, point.value });
    }
    opentelemetry::sdk::resource::ResourceAttributes identity;
    identity.SetAttribute("service.name", "mdd-drive");
    for (const auto &[key, value] : IdentityAttributes(CurrentIdentityFacts())) {
        if (const auto *text = std::get_if<std::string>(&value)) {
            identity.SetAttribute(key, *text);
        } else {
            identity.SetAttribute(key, std::get<int64_t>(value));
        }
    }

    const mdd_drive_optel::GaugeReport gauges(identity, "opswat.metadefender.telemetry", "1.0.0", descriptors, points,
            opentelemetry::common::SystemTimestamp(report.start), opentelemetry::common::SystemTimestamp(report.end));
    auto exporter = mdd_drive_optel::CreateOtlpMetricExporter(endpoint.url,
            endpoint.http ? mdd_drive_optel::OtlpProtocol::Http : mdd_drive_optel::OtlpProtocol::Grpc);
    const bool accepted = exporter && mdd_drive_optel::SendOnce(*exporter, gauges);

    json11::Json::array metrics;
    for (const auto &point : report.points) {
        metrics.emplace_back(point.metric);
    }
    if (accepted) {
        alwaysLogAsInfo("[Telemetry] report sent", 0, (json11::Json::object{ { "endpoint", endpoint.url }, { "metrics", metrics } }));
    } else {
        alwaysLogAsWarning("[Telemetry] report not accepted by the collector; dropped", 0, (json11::Json::object{ { "endpoint", endpoint.url } }));
    }
#else
    (void)report;
#endif
}

} // namespace

/* QA packages report as dev too, so test drives stay out of the production numbers. */
#if defined(MDD_DEBUG) || defined(QA_BUILD)
constexpr const char *kEnvironment = "dev";
#else
constexpr const char *kEnvironment = "prod";
#endif

Telemetry &Telemetry::Instance() {
    static HostProbe probe(mdd::DeviceLayout::Os());
    static Telemetry telemetry(Dependencies{
            HourlyInterval(),
            [] { return CanExport(); },
            [] { return CurrentSettings()["telemetry"]; },
            [](std::function<void()> changed) { SettingsV2::SetChangeListener(std::move(changed)); },
            [] { return CurrentIdentityFacts().version; },
            [] { return probe.Sample(); },
            [] { probe.Restart(); },
            [] { return CurrentFeatureFlags(); },
            [](const Report &report) { Send(report); },
    });
    return telemetry;
}

Telemetry::Telemetry(Dependencies dependencies) :
        _deps(std::move(dependencies)),
        _policy(_deps.interval, _deps.host, _deps.restart_host, _deps.features) {}

Telemetry::~Telemetry() {
    {
        std::lock_guard lock(_mutex);
        _stopping = true;
        _queue.clear();
    }
    _wake.notify_all();
    if (_worker.joinable()) {
        _worker.join();
    }
}

void Telemetry::RecordFile(const FileOutcome &outcome) {
    _policy.Record(outcome);
}

void Telemetry::RecordUnreadable(uint64_t count) {
    _policy.RecordUnreadable(count);
}

void Telemetry::Enqueue(std::optional<Report> report) {
    if (report) {
        _queue.push_back(std::move(*report));
        _wake.notify_all();
    }
}

void Telemetry::ScanStarted() {
    std::lock_guard lock(_mutex);
    _policy.ScanStarted(Clock::now());
}

void Telemetry::ScanFinished(int64_t start_epoch_s, int64_t end_epoch_s, const std::string &outcome) {
    if (!_policy.Collecting()) {
        return; // the policy would drop it anyway; spares the identity lookup
    }
    const auto workflow = WorkflowDimensions(outcome, _deps.product_version(), kEnvironment);
    std::lock_guard lock(_mutex);
    Enqueue(_policy.ScanFinished(Clock::time_point(std::chrono::seconds(start_epoch_s)), Clock::time_point(std::chrono::seconds(end_epoch_s)), workflow));
}

void Telemetry::Start() {
    if (!_deps.can_export()) {
        return;
    }
    {
        std::lock_guard lock(_mutex);
        if (_started || _stopping) {
            return;
        }
        _started = true;
        _worker = std::thread([this] { Run(); });
    }
    _deps.watch_settings([this] { Reconcile(); });
    Reconcile();
}

void Telemetry::Reconcile() {
    const auto preferences = PreferencesFrom(_deps.preferences());
    const bool can_export = _deps.can_export();
    std::lock_guard lock(_mutex);
    if (!_started || _stopping) {
        return;
    }
    const bool was_collecting = _policy.Collecting();
    _policy.Apply(preferences, can_export, Clock::now());
    if (!_policy.Collecting()) {
        // Off means nothing more leaves the drive, including reports that were waiting to.
        _queue.clear();
    }
    if (was_collecting != _policy.Collecting()) {
        const std::string message = _policy.Collecting() ? "[Telemetry] reporting to the OPSWAT collector" : "[Telemetry] reporting stopped";
        alwaysLogAsInfo(message, 0, (json11::Json::object{ { "hourly", preferences.hourly } }));
    }
    _wake.notify_all();
}

void Telemetry::Run() {
    std::unique_lock lock(_mutex);
    while (!_stopping) {
        if (!_queue.empty()) {
            auto report = std::move(_queue.front());
            _queue.pop_front();
            lock.unlock();
            _deps.send(report);
            lock.lock();
            continue;
        }
        if (const auto due = _policy.NextTick()) {
            if (Clock::now() >= *due) {
                Enqueue(_policy.Tick(Clock::now()));
                continue;
            }
            _wake.wait_until(lock, *due);
        } else {
            _wake.wait(lock);
        }
    }
}

void Telemetry::Shutdown() {
    {
        std::lock_guard lock(_mutex);
        if (!_started || _stopping) {
            return;
        }
        _policy.Stop();
        _queue.clear();
        _stopping = true;
    }
    _wake.notify_all();
    alwaysLogAsInfo("[Telemetry] stopped for power-off; reports not yet sent are dropped", 0, {});
}

} // namespace mdd::telemetry
