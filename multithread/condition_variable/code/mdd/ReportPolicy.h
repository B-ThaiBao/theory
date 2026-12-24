#pragma once

/* FD-7166 | When a telemetry report is made and what it carries -- the operator's choices in
 * Preferences > Telemetry (settings `telemetry`), applied to the window of counted files.
 *
 *   enable   off by default. Off: nothing is counted and nothing is sent.
 *   hourly   off by default: one report per finished scan, covering that scan.
 *            On: one report an hour, covering the hour -- the standard's cadence.
 *   metrics  which metrics a report carries. By default everything about the scans themselves --
 *            count, results, time and enabled features; not the host's resource usage.
 *
 * No threads, clock or network here: Telemetry.cpp calls it under one lock with the time, and
 * sends what it returns. */

#include "TelemetryWindow.h"
#include <atomic>
#include <chrono>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace mdd::telemetry {

struct MetricSelection {
    bool scan_count = true;
    bool scan_results = true;
    bool scan_time = true;
    bool resource_usage = false;
    bool features = true;

    bool Includes(const std::string &group) const;
};

struct Preferences {
    bool enable = false;
    bool hourly = false;
    MetricSelection metrics;
};

// From settings `telemetry`; a missing field takes its default.
Preferences PreferencesFrom(const json11::Json &telemetry);

/* `preferences` as settings `telemetry`. ToJson(Preferences{}) is the drive's default
 * (settings_v2.h). The Rust gateway, drive UI and vPack keep their own copy of it; each is tested
 * against test/telemetry_defaults.json, as is this one. */
json11::Json ToJson(const Preferences &preferences);

// Only the points of the metrics the selection includes.
std::vector<Point> Selected(std::vector<Point> points, const MetricSelection &selection);

struct Report {
    std::vector<Point> points;
    std::chrono::system_clock::time_point start;
    std::chrono::system_clock::time_point end;
};

class ReportPolicy {
public:
    using Clock = std::chrono::system_clock;

    /* `host` samples resource usage when a window closes and `restart_host` starts that
     * sample's CPU average; `features` reads the enabled technologies. */
    ReportPolicy(Clock::duration interval, std::function<HostSample()> host,
            std::function<void()> restart_host, std::function<FeatureFlags()> features);

    /* `can_export`: a build that exports and a configured endpoint. Turning reporting on or off
     * drops the window: nothing counted while reporting was off is ever sent, and switching off
     * sends nothing further. */
    void Apply(const Preferences &preferences, bool can_export, Clock::time_point now);
    bool Collecting() const { return _collecting; }

    // Scan workers, concurrently with everything else.
    void Record(const FileOutcome &outcome);
    void RecordUnreadable(uint64_t count);

    void ScanStarted(Clock::time_point now);
    // `workflow`: the labels of the scan's volume (WorkflowDimensions), its outcome among them.
    std::optional<Report> ScanFinished(Clock::time_point start, Clock::time_point end, const Dimensions &workflow);

    // When the next hourly report is due; none unless reporting hourly.
    std::optional<Clock::time_point> NextTick() const;
    std::optional<Report> Tick(Clock::time_point now);
    /* Power-off: stop counting and drop the window. Nothing more is reported -- a power-off must
     * not wait on the network, not even for the part of the hour counted so far. */
    void Stop();

private:
    Report Close(Clock::time_point start, Clock::time_point end);
    void Restart(Clock::time_point now);

    const Clock::duration _interval;
    std::function<HostSample()> _host;
    std::function<void()> _restart_host;
    std::function<FeatureFlags()> _features;

    TelemetryWindow _window;
    std::atomic<bool> _collecting{ false };
    Preferences _preferences;
    Clock::time_point _window_start{};
    Clock::time_point _next_tick{};
};

} // namespace mdd::telemetry
