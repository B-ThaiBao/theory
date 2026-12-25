#pragma once

/* FD-7166 | Where the metrics go, from the standard OTLP environment variables (set on the drive
 * as /os/prod-scripts/mdd-env, from scripts/drive-scripts/mdd-env in the umbrella):
 *   OTEL_EXPORTER_OTLP_METRICS_ENDPOINT  wins over
 *   OTEL_EXPORTER_OTLP_ENDPOINT          the base URL for every signal
 *   OTEL_EXPORTER_OTLP_PROTOCOL          "grpc" (default) or "http/protobuf"
 * OTEL_EXPORTER_OTLP_HEADERS, OTEL_METRIC_EXPORT_INTERVAL and OTEL_METRIC_EXPORT_TIMEOUT are read by
 * the OpenTelemetry SDK itself. MDD exports metrics only; traces and logs are never exported. */

#include <functional>
#include <string>

namespace mdd::telemetry {

struct CollectorEndpoint {
    std::string url;
    bool http = false;

    bool Configured() const { return !url.empty(); }
};

using EnvironmentReader = std::function<std::string(const char *name)>;

/* gRPC is the default: it is what the OPSWAT collector gateway speaks, and losing the variable must
 * not quietly move a drive to a protocol the gateway answers 404 on.
 *
 * In HTTP mode the SDK appends /v1/metrics itself, so a URL that already ends in it is trimmed
 * back to its base -- otherwise the export would POST to .../v1/metrics/v1/metrics. gRPC has no URL
 * path (the client reduces the endpoint to host:port), so trimming changes nothing there. The URL
 * scheme still matters for gRPC: https selects TLS, http plaintext, and a bare host:port silently
 * defaults to TLS. */
CollectorEndpoint MetricsEndpointFrom(const EnvironmentReader &env);

} // namespace mdd::telemetry
