#include "CollectorEndpoint.h"

namespace mdd::telemetry {

CollectorEndpoint MetricsEndpointFrom(const EnvironmentReader &env) {
    CollectorEndpoint endpoint;
    endpoint.url = env("OTEL_EXPORTER_OTLP_METRICS_ENDPOINT");
    if (endpoint.url.empty()) {
        endpoint.url = env("OTEL_EXPORTER_OTLP_ENDPOINT");
    }

    if (!endpoint.url.empty() && endpoint.url.back() == '/') {
        endpoint.url.pop_back();
    }
    const std::string signal_path = "/v1/metrics";
    if (endpoint.url.size() > signal_path.size() &&
            endpoint.url.compare(endpoint.url.size() - signal_path.size(), signal_path.size(), signal_path) == 0) {
        endpoint.url.erase(endpoint.url.size() - signal_path.size());
    }

    const auto protocol = env("OTEL_EXPORTER_OTLP_PROTOCOL");
    endpoint.http = protocol == "http/protobuf" || protocol == "http";
    return endpoint;
}

} // namespace mdd::telemetry
