#pragma once

/* FD-7166 | Telemetry to the OPSWAT collector: the one owner of whether and when this drive
 * reports. What a report carries and when it is due is ReportPolicy's; this owns the thread, the
 * queue of reports waiting to be sent, and the hand-off to the settings and the network.
 *
 * It reports only while ALL of these hold:
 *   - mdd was built with MDD_ENABLE_OPTEL (otherwise every call here is a no-op);
 *   - a metrics endpoint is configured (CollectorEndpoint.h);
 *   - Start() ran -- the license and settings of this boot are known;
 *   - the operator (or Central Management) turned "telemetry.enable" on. It is off by default.
 *
 * A report is one OTLP export, sent from a worker thread so a scan never waits on the network;
 * nothing else is ever sent. A report the collector does not take (offline, refused) is logged
 * and dropped: it is never retried or stored. Reconcile() re-reads the preferences after every
 * settings change.
 *
 * Turning reporting off, and power-off, drop every report still waiting to be sent. Neither
 * waits for a send already in progress: that one export cannot be called back. */

#include "ReportPolicy.h"
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace mdd::telemetry {

class Telemetry {
public:
    // What Telemetry needs from the drive. Instance() wires the real ones.
    struct Dependencies {
        ReportPolicy::Clock::duration interval; // the hourly window
        std::function<bool()> can_export; // an OPTEL build with a configured endpoint
        std::function<json11::Json()> preferences; // settings `telemetry`
        // Called once by Start(): `changed` must run after every settings change.
        std::function<void(std::function<void()> changed)> watch_settings;
        std::function<std::string()> product_version;
        std::function<HostSample()> host;
        std::function<void()> restart_host;
        std::function<FeatureFlags()> features;
        std::function<void(const Report &)> send; // one export; returns when the collector answered or gave up
    };

    static Telemetry &Instance();
    explicit Telemetry(Dependencies dependencies);
    // Waits for a send in progress, so the worker never outlives this object.
    ~Telemetry();

    // Scan workers. Counted only while reporting.
    void RecordFile(const FileOutcome &outcome);
    void RecordUnreadable(uint64_t count);

    // A scan's start and end; times in epoch seconds, outcome "completed" or "cancelled".
    void ScanStarted();
    void ScanFinished(int64_t start_epoch_s, int64_t end_epoch_s, const std::string &outcome);

    void Start();
    void Reconcile();
    // Power-off: stop reporting and drop what waits to be sent. Returns at once.
    void Shutdown();

private:
    void Run();
    void Enqueue(std::optional<Report> report);

    Dependencies _deps;
    ReportPolicy _policy;

    std::mutex _mutex;
    std::condition_variable _wake;
    std::deque<Report> _queue;
    bool _started = false;
    bool _stopping = false;
    std::thread _worker;
};

} // namespace mdd::telemetry
