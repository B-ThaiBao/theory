#include "OperationClassifier.h"

namespace mdd::ocm {

namespace {

bool IsHttpSuccess(int code) {
    return code >= 200 && code < 300;
}

/* CM uses the same 404 vocabulary across endpoints. Only "Instance not found" in the body means
 * the device was removed from the console. A bare 404 is retryable here; whether it is ALSO a
 * detach once the device has applied a configuration from this enrollment is the coordinator's
 * question (SynchronizationCoordinator::ClassifyFetchFailure), because only it knows that. */
bool IsInstanceNotFoundResponse(const TransportResponse &response) {
    return response.body.find("Instance not found") != std::string::npos;
}

ClassifiedResponse Classified(OperationClass operation_class, OcmError error) {
    ClassifiedResponse out;
    out.operation_class = operation_class;
    out.error = error;
    return out;
}

} // namespace

OcmError ToOcmError(TransportError error) {
    switch (error) {
        case TransportError::DnsFailure:
            return OcmError::DnsFailure;
        case TransportError::ConnectionFailure:
            return OcmError::ConnectionFailure;
        case TransportError::Timeout:
            return OcmError::Timeout;
        case TransportError::TlsFailure:
            return OcmError::TlsFailure;
        case TransportError::Cancelled:
            return OcmError::Cancelled;
        default:
            return OcmError::PermanentFailure;
    }
}

ClassifiedResponse ClassifyResponse(const TransportResponse &response) {
    if (response.cancelled) {
        return Classified(OperationClass::Cancelled, OcmError::Cancelled);
    }
    if (response.transport_error != TransportError::None) {
        return Classified(OperationClass::Retryable, ToOcmError(response.transport_error));
    }
    if (IsHttpSuccess(response.http_status)) {
        return Classified(OperationClass::Success, OcmError::None);
    }
    if (response.http_status == 0) {
        return Classified(OperationClass::Retryable, OcmError::ConnectionFailure);
    }
    if (response.http_status == 401) {
        return Classified(OperationClass::AuthenticationRejected, OcmError::HttpUnauthorized);
    }
    if (response.http_status == 404) {
        return IsInstanceNotFoundResponse(response)
                ? Classified(OperationClass::AuthoritativeDetach, OcmError::InstanceNotFound)
                : Classified(OperationClass::Retryable, OcmError::HttpNotFound);
    }
    if (response.http_status >= 500) {
        return Classified(OperationClass::Retryable, OcmError::HttpServerError);
    }
    /* 408 CM_CLIENT_CANCELED ("retry if still needed") and 429 CM_SERVER_OVERLOADED ("back off and
     * retry") are the only other 4xx the v10 taxonomy asks a device to repeat. */
    if (response.http_status == 408 || response.http_status == 429) {
        return Classified(OperationClass::Retryable, OcmError::Timeout);
    }
    /* EVERY OTHER 4xx IS TERMINAL. The v10 enrollment taxonomy (MDF-14402) marks these "Stop":
     * 400001/400004/400005 malformed or incompatible, 403003 license seat limit reached, 403004
     * product type not allowed, 406001 re-enroll rejected, 409002 already enrolled to another
     * account, 409003 duplicate device id. None is a connectivity problem, none resolves alone. */
    return Classified(OperationClass::Permanent, OcmError::PermanentFailure);
}

ReportSyncFailure ClassifyReportTransferFailure(const TransportResponse &response) {
    if (response.cancelled || response.transport_error == TransportError::Cancelled) {
        return ReportSyncFailure::Cancelled;
    }
    switch (response.failure_detail) {
        case TransportFailureDetail::ProxyFailure:
            return ReportSyncFailure::ProxyFailure;
        case TransportFailureDetail::ConnectionRefused:
            return ReportSyncFailure::ConnectionRefused;
        case TransportFailureDetail::HostUnreachable:
            return ReportSyncFailure::HostUnreachable;
        case TransportFailureDetail::ConnectTimeout:
            return ReportSyncFailure::ConnectTimeout;
        case TransportFailureDetail::TransferTimeout:
            return ReportSyncFailure::UploadTimeout;
        case TransportFailureDetail::ConnectionInterrupted:
            return ReportSyncFailure::ConnectionInterrupted;
        case TransportFailureDetail::Redirected:
            return ReportSyncFailure::Redirected;
        case TransportFailureDetail::CertificateDateInvalid:
            return ReportSyncFailure::CertificateDateInvalid;
        case TransportFailureDetail::CertificateUntrusted:
            return ReportSyncFailure::CertificateUntrusted;
        case TransportFailureDetail::CertificateNameMismatch:
            return ReportSyncFailure::CertificateNameMismatch;
        case TransportFailureDetail::SecureConnectionFailure:
            return ReportSyncFailure::SecureConnectionFailed;
        case TransportFailureDetail::None:
            break;
    }
    switch (response.transport_error) {
        case TransportError::DnsFailure:
            return ReportSyncFailure::DnsFailure;
        case TransportError::ConnectionFailure:
            return ReportSyncFailure::ConnectionFailed;
        case TransportError::Timeout:
            return ReportSyncFailure::Timeout;
        case TransportError::TlsFailure:
            return ReportSyncFailure::SecureConnectionFailed;
        case TransportError::UnknownTransport:
        case TransportError::DestinationUnwritable:
            if (!response.redirect_location.empty()) {
                return ReportSyncFailure::Redirected;
            }
            return ReportSyncFailure::NetworkError;
        case TransportError::None:
        case TransportError::Cancelled:
            break;
    }
    if (response.http_status >= 300 && response.http_status < 400) {
        return ReportSyncFailure::Redirected;
    }
    if (response.http_status >= 400) {
        return ReportSyncFailure::Rejected;
    }
    if (IsHttpSuccess(response.http_status)) {
        return ReportSyncFailure::UnexpectedResponse;
    }
    return ReportSyncFailure::NetworkError;
}

} // namespace mdd::ocm
