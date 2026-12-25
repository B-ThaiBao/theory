#include "TelemetryWindow.h"

#include "../Utils.h"
#include <algorithm>
#include <cmath>

namespace mdd::telemetry {

namespace {

constexpr const char *kVolumeUnit = "files";
constexpr const char *kVolumeDescription = "Scan workflow business volume";

} // namespace

const std::vector<MetricSpec> &Catalog() {
    static const std::vector<MetricSpec> catalog{
        { "files.scanned.count", kVolumeUnit, kVolumeDescription, false, "scan_count" },
        { "threat.detected.count", kVolumeUnit, kVolumeDescription, false, "scan_results" },
        { "vulnerability.detected.count", kVolumeUnit, kVolumeDescription, false, "scan_results" },
        { "files.blocked.count", kVolumeUnit, kVolumeDescription, false, "scan_results" },
        { "files.skipped.count", kVolumeUnit, kVolumeDescription, false, "scan_results" },
        { "p50_duration", "ms", "Median per-file scan time in the window", true, "scan_time" },
        { "p95_duration", "ms", "95th-percentile per-file scan time in the window", true, "scan_time" },
        { "cpu_utilization", "1", "Average CPU busy ratio over the window", true, "resource_usage" },
        { "memory_utilization", "1", "Memory used ratio at the end of the window", true, "resource_usage" },
        { "data_storage_usage_bytes", "By", "Drive storage used", false, "resource_usage" },
        { "data_storage_capacity_bytes", "By", "Drive storage total", false, "resource_usage" },
        { "feature_enabled", "1", "Whether a scan technology is enabled and licensed", false, "features" },
    };
    return catalog;
}

std::optional<double> ScanTimeOf(const json11::Json &scan_results, bool operator_skipped) {
    const auto &code = scan_results["scan_all_result_i"];
    /* Core's codes are small; MDD's own markers start at MDPROXY_ERROR_RESULT (an mdproxy
     * failure, a fast symlink skip). Core never timed those. */
    if (!code.is_number() || code.int_value() >= Utils::MDPROXY_ERROR_RESULT) {
        return std::nullopt;
    }
    // An operator skip stops the file mid-scan; mdproxy floors its time at 0.
    const auto &total_time = scan_results["total_time"];
    if (operator_skipped || !total_time.is_number() || total_time.number_value() < 0) {
        return std::nullopt;
    }
    return total_time.number_value();
}

Dimensions WorkflowDimensions(const std::string &outcome, const std::string &product_version,
        const std::string &environment) {
    return {
        { "workflow.name", "scan" },
        { "workflow.outcome", outcome },
        { "product.version", product_version },
        { "environment", environment },
    };
}

TelemetryWindow::Volume &TelemetryWindow::Volume::operator+=(const Volume &other) {
    files_scanned += other.files_scanned;
    threats_detected += other.threats_detected;
    vulnerabilities_detected += other.vulnerabilities_detected;
    files_blocked += other.files_blocked;
    files_skipped += other.files_skipped;
    return *this;
}

void TelemetryWindow::Record(const FileOutcome &outcome) {
    std::lock_guard lock(_mutex);
    ++_running.files_scanned;
    _running.threats_detected += outcome.threat ? 1 : 0;
    _running.vulnerabilities_detected += outcome.vulnerable ? 1 : 0;
    _running.files_blocked += outcome.blocked ? 1 : 0;
    _running.files_skipped += outcome.skipped ? 1 : 0;
    if (outcome.duration_ms) {
        _durations_ms.push_back(*outcome.duration_ms);
    }
}

void TelemetryWindow::RecordUnreadable(uint64_t count) {
    std::lock_guard lock(_mutex);
    _running.files_scanned += count;
    _running.files_skipped += count;
}

void TelemetryWindow::BeginScan() {
    std::lock_guard lock(_mutex);
    _running = Volume{};
}

void TelemetryWindow::FinishScan(const Dimensions &workflow) {
    std::lock_guard lock(_mutex);
    auto found = std::find_if(_finished.begin(), _finished.end(),
            [&](const auto &entry) { return entry.first == workflow; });
    if (found == _finished.end()) {
        _finished.emplace_back(workflow, _running);
    } else {
        found->second += _running;
    }
    _running = Volume{};
}

void TelemetryWindow::Discard() {
    std::lock_guard lock(_mutex);
    _running = Volume{};
    _finished.clear();
    _durations_ms.clear();
}

namespace {

// Nearest-rank percentile of a non-empty, sorted sample.
double Percentile(const std::vector<double> &sorted, double percent) {
    const auto rank = static_cast<size_t>(std::ceil(percent / 100.0 * static_cast<double>(sorted.size())));
    return sorted[std::max<size_t>(rank, 1) - 1];
}

} // namespace

std::vector<Point> TelemetryWindow::Close(const HostSample &host, const FeatureFlags &features) {
    std::vector<std::pair<Dimensions, Volume>> finished;
    std::vector<double> durations_ms;
    {
        std::lock_guard lock(_mutex);
        std::swap(finished, _finished);
        std::swap(durations_ms, _durations_ms);
    }

    // No finished scan, no volume: a scan's outcome is a label, and none is made up.
    std::vector<Point> points;
    for (const auto &[workflow, volume] : finished) {
        points.push_back({ "files.scanned.count", workflow, static_cast<double>(volume.files_scanned) });
        points.push_back({ "threat.detected.count", workflow, static_cast<double>(volume.threats_detected) });
        points.push_back({ "vulnerability.detected.count", workflow, static_cast<double>(volume.vulnerabilities_detected) });
        points.push_back({ "files.blocked.count", workflow, static_cast<double>(volume.files_blocked) });
        points.push_back({ "files.skipped.count", workflow, static_cast<double>(volume.files_skipped) });
    }
    // No file, no percentile: a window without scans reports no duration rather than a made-up 0.
    if (!durations_ms.empty()) {
        std::sort(durations_ms.begin(), durations_ms.end());
        points.push_back({ "p50_duration", { { "function", "scan" } }, Percentile(durations_ms, 50) });
        points.push_back({ "p95_duration", { { "function", "scan" } }, Percentile(durations_ms, 95) });
    }

    if (host.cpu_utilization) {
        points.push_back({ "cpu_utilization", {}, *host.cpu_utilization });
    }
    if (host.memory_utilization) {
        points.push_back({ "memory_utilization", {}, *host.memory_utilization });
    }
    if (host.storage_used_bytes) {
        points.push_back({ "data_storage_usage_bytes", {}, static_cast<double>(*host.storage_used_bytes) });
    }
    if (host.storage_capacity_bytes) {
        points.push_back({ "data_storage_capacity_bytes", {}, static_cast<double>(*host.storage_capacity_bytes) });
    }

    // Multi-engine anti-malware scanning is what every MDD scan is built on.
    points.push_back({ "feature_enabled", { { "feature", "metascan" } }, 1 });
    points.push_back({ "feature_enabled", { { "feature", "vulnerability" } }, features.vulnerability ? 1.0 : 0.0 });
    points.push_back({ "feature_enabled", { { "feature", "dlp" } }, features.dlp ? 1.0 : 0.0 });
    points.push_back({ "feature_enabled", { { "feature", "coo" } }, features.coo ? 1.0 : 0.0 });
    return points;
}

} // namespace mdd::telemetry
