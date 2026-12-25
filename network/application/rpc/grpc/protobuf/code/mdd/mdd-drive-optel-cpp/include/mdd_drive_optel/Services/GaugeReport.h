#pragma once
#include <memory>
#include <string>
#include <utility>
#include <vector>
#include "opentelemetry/common/timestamp.h"
#include "opentelemetry/sdk/instrumentationscope/instrumentation_scope.h"
#include "opentelemetry/sdk/metrics/export/metric_producer.h"
#include "opentelemetry/sdk/metrics/push_metric_exporter.h"
#include "opentelemetry/sdk/resource/resource.h"

namespace mdd_drive_optel {

// One gauge metric of a report.
struct GaugeDescriptor {
    std::string name;
    std::string unit;
    std::string description;
    bool is_double = false;
};

// One data point of a gauge: dimension attributes only, the measurement is `value`.
struct GaugePoint {
    std::string metric;
    std::vector<std::pair<std::string, std::string>> dimensions;
    double value = 0;
};

/* FD-7166 | One OTLP export, built by hand: the drive's identity on the resource, every metric a
 * gauge whose points all belong to the same report.
 *
 * MDD reports once per event (a finished scan), not on a timer. A MeterProvider would add what
 * that does not want: a periodic reader, cumulative storage that re-exports attribute sets it no
 * longer observes, and a flush plus a shutdown export whenever it is torn down. A report is
 * exported exactly once and nothing else is ever sent.
 *
 * Owns the resource and scope the ResourceMetrics points at; keep it alive through Export(). */
class GaugeReport {
public:
    GaugeReport(const opentelemetry::sdk::resource::ResourceAttributes& identity,
                const std::string& scope_name, const std::string& scope_version,
                const std::vector<GaugeDescriptor>& descriptors,
                const std::vector<GaugePoint>& points,
                opentelemetry::common::SystemTimestamp start,
                opentelemetry::common::SystemTimestamp end);

    GaugeReport(const GaugeReport&) = delete;
    GaugeReport& operator=(const GaugeReport&) = delete;

    const opentelemetry::sdk::metrics::ResourceMetrics& Data() const { return data_; }

private:
    opentelemetry::sdk::resource::Resource resource_;
    std::unique_ptr<opentelemetry::sdk::instrumentationscope::InstrumentationScope> scope_;
    opentelemetry::sdk::metrics::ResourceMetrics data_;
};

enum class OtlpProtocol { Grpc, Http };

/* The OTLP metric exporter for `url`. gRPC takes host:port and the scheme selects TLS; HTTP
 * gets /v1/metrics appended. Headers, timeout and TLS options come from the standard
 * OTEL_EXPORTER_OTLP_* variables, which the exporter options read themselves. */
std::unique_ptr<opentelemetry::sdk::metrics::PushMetricExporter> CreateOtlpMetricExporter(
        const std::string& url, OtlpProtocol protocol);

// Exports the report once and shuts the exporter down. True when the collector accepted it.
bool SendOnce(opentelemetry::sdk::metrics::PushMetricExporter& exporter, const GaugeReport& report);

} // namespace mdd_drive_optel
