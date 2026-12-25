#include "mdd_drive_optel/Services/GaugeReport.h"
#include "opentelemetry/sdk/metrics/data/metric_data.h"
#include "opentelemetry/sdk/metrics/data/point_data.h"
#include "opentelemetry/sdk/metrics/instruments.h"

#ifdef OPSWAT_OPTEL_GRPC_ENABLED
#include "opentelemetry/exporters/otlp/otlp_grpc_metric_exporter_factory.h"
#include "opentelemetry/exporters/otlp/otlp_grpc_metric_exporter_options.h"
#endif
#include "opentelemetry/exporters/otlp/otlp_http_metric_exporter_factory.h"
#include "opentelemetry/exporters/otlp/otlp_http_metric_exporter_options.h"

namespace mdd_drive_optel {

namespace metrics_sdk = opentelemetry::sdk::metrics;

GaugeReport::GaugeReport(const opentelemetry::sdk::resource::ResourceAttributes& identity,
                         const std::string& scope_name, const std::string& scope_version,
                         const std::vector<GaugeDescriptor>& descriptors,
                         const std::vector<GaugePoint>& points,
                         opentelemetry::common::SystemTimestamp start,
                         opentelemetry::common::SystemTimestamp end)
    : resource_(opentelemetry::sdk::resource::Resource::Create(identity)),
      scope_(opentelemetry::sdk::instrumentationscope::InstrumentationScope::Create(scope_name, scope_version)) {
    metrics_sdk::ScopeMetrics scope_metrics;
    scope_metrics.scope_ = scope_.get();

    for (const auto& descriptor : descriptors) {
        metrics_sdk::MetricData metric;
        metric.instrument_descriptor = metrics_sdk::InstrumentDescriptor{
            descriptor.name, descriptor.description, descriptor.unit,
            metrics_sdk::InstrumentType::kObservableGauge,
            descriptor.is_double ? metrics_sdk::InstrumentValueType::kDouble
                                 : metrics_sdk::InstrumentValueType::kLong};
        metric.aggregation_temporality = metrics_sdk::AggregationTemporality::kCumulative;
        metric.start_ts = start;
        metric.end_ts = end;

        for (const auto& point : points) {
            if (point.metric != descriptor.name) {
                continue;
            }
            metrics_sdk::LastValuePointData value;
            if (descriptor.is_double) {
                value.value_ = point.value;
            } else {
                value.value_ = static_cast<int64_t>(point.value);
            }
            value.is_lastvalue_valid_ = true;
            value.sample_ts_ = end;

            metrics_sdk::PointAttributes attributes;
            for (const auto& [key, dimension] : point.dimensions) {
                attributes.SetAttribute(key, dimension);
            }
            metric.point_data_attr_.push_back(metrics_sdk::PointDataAttributes{attributes, value});
        }
        // A metric with nothing to say this time is left out, not sent empty.
        if (!metric.point_data_attr_.empty()) {
            scope_metrics.metric_data_.push_back(std::move(metric));
        }
    }

    data_.resource_ = &resource_;
    data_.scope_metric_data_.push_back(std::move(scope_metrics));
}

std::unique_ptr<metrics_sdk::PushMetricExporter> CreateOtlpMetricExporter(const std::string& url,
                                                                          OtlpProtocol protocol) {
    namespace otlp = opentelemetry::exporter::otlp;
    if (protocol == OtlpProtocol::Http) {
        otlp::OtlpHttpMetricExporterOptions options;
        options.url = url + "/v1/metrics";
        return otlp::OtlpHttpMetricExporterFactory::Create(options);
    }
#ifdef OPSWAT_OPTEL_GRPC_ENABLED
    otlp::OtlpGrpcMetricExporterOptions options;
    options.endpoint = url;
    return otlp::OtlpGrpcMetricExporterFactory::Create(options);
#else
    return nullptr;
#endif
}

bool SendOnce(metrics_sdk::PushMetricExporter& exporter, const GaugeReport& report) {
    const auto result = exporter.Export(report.Data());
    exporter.Shutdown();
    return result == opentelemetry::sdk::common::ExportResult::kSuccess;
}

} // namespace mdd_drive_optel
