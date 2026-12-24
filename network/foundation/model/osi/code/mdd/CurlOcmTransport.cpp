#include "CurlOcmTransport.h"

#include <chrono>

#include "../../HCurl/HCurl.h"
#include "../../Utils.h"

#include <cerrno>
#include <fstream>
#include <memory>
#include <sstream>

#include <openssl/x509_vfy.h>

namespace mdd::ocm {

namespace {

TransportError MapCurlCode(long code) {
    switch (code) {
        case 6:
            return TransportError::DnsFailure;
        case 7:
            return TransportError::ConnectionFailure;
        case 28:
            return TransportError::Timeout;
        case 35:
        case 51:
        case 58:
        case 60:
            return TransportError::TlsFailure;
        /* CURLE_ABORTED_BY_CALLBACK -- the progress callback returned false, i.e. the user pressed
         * Cancel. Named so it reads as a cancellation rather than an unexplained transport fault. */
        case 42:
            return TransportError::Cancelled;
        default:
            return TransportError::UnknownTransport;
    }
}

TransportFailureDetail MapCertificateFailure(const CurlFailureFacts &facts) {
    switch (facts.ssl_verify_result) {
        case X509_V_ERR_CERT_NOT_YET_VALID:
        case X509_V_ERR_CERT_HAS_EXPIRED:
            return TransportFailureDetail::CertificateDateInvalid;
        case X509_V_ERR_UNABLE_TO_GET_ISSUER_CERT:
        case X509_V_ERR_DEPTH_ZERO_SELF_SIGNED_CERT:
        case X509_V_ERR_SELF_SIGNED_CERT_IN_CHAIN:
        case X509_V_ERR_UNABLE_TO_GET_ISSUER_CERT_LOCALLY:
        case X509_V_ERR_UNABLE_TO_VERIFY_LEAF_SIGNATURE:
            return TransportFailureDetail::CertificateUntrusted;
        case X509_V_ERR_HOSTNAME_MISMATCH:
            return TransportFailureDetail::CertificateNameMismatch;
        default:
            break;
    }
    if (facts.error_text.find("target host name") != std::string::npos) {
        return TransportFailureDetail::CertificateNameMismatch;
    }
    return TransportFailureDetail::SecureConnectionFailure;
}

CurlFailureFacts FailureFacts(const Curl::httpRequest &req) {
    CurlFailureFacts facts;
    facts.curl_code = static_cast<long>(req.errorCode);
    facts.os_errno = req.osErrno;
    facts.ssl_verify_result = req.sslVerifyResult;
    facts.proxy_connect_code = req.proxyConnectCode;
    facts.connected = req.connected;
    facts.error_text = req.error;
    return facts;
}

std::string DescribeFailure(const CurlFailureFacts &facts) {
    return simple_format("curl=% errno=% tls_verify=% proxy_connect=% connected=% error=%", facts.curl_code,
            facts.os_errno, facts.ssl_verify_result, facts.proxy_connect_code, facts.connected ? 1 : 0, facts.error_text);
}

} // namespace

TransportFailureDetail MapCurlFailureDetail(const CurlFailureFacts &facts) {
    if (facts.proxy_connect_code >= 400) {
        return TransportFailureDetail::ProxyFailure;
    }
    switch (facts.curl_code) {
        case CURLE_COULDNT_RESOLVE_PROXY:
        case CURLE_PROXY:
            return TransportFailureDetail::ProxyFailure;
        case CURLE_COULDNT_CONNECT:
            if (facts.os_errno == ECONNREFUSED) {
                return TransportFailureDetail::ConnectionRefused;
            }
            if (facts.os_errno == ENETUNREACH || facts.os_errno == EHOSTUNREACH) {
                return TransportFailureDetail::HostUnreachable;
            }
            return TransportFailureDetail::None;
        case CURLE_OPERATION_TIMEDOUT:
            if (facts.connected) {
                return TransportFailureDetail::TransferTimeout;
            }
            return TransportFailureDetail::ConnectTimeout;
        case CURLE_PARTIAL_FILE:
        case CURLE_GOT_NOTHING:
        case CURLE_SEND_ERROR:
        case CURLE_RECV_ERROR:
            return TransportFailureDetail::ConnectionInterrupted;
        case CURLE_TOO_MANY_REDIRECTS:
            return TransportFailureDetail::Redirected;
        case CURLE_PEER_FAILED_VERIFICATION:
            return MapCertificateFailure(facts);
        case CURLE_SSL_CONNECT_ERROR:
        case CURLE_SSL_CERTPROBLEM:
        case CURLE_SSL_CIPHER:
        case CURLE_SSL_CACERT_BADFILE:
        case CURLE_SSL_ISSUER_ERROR:
        case CURLE_SSL_PINNEDPUBKEYNOTMATCH:
        case CURLE_SSL_INVALIDCERTSTATUS:
            return TransportFailureDetail::SecureConnectionFailure;
        default:
            return TransportFailureDetail::None;
    }
}

TransportResponse CurlOcmTransport::Execute(const TransportRequest &request, const CancellationToken &token) {
    TransportResponse out;
    if (token.IsCancelled()) {
        out.cancelled = true;
        out.transport_error = TransportError::Cancelled;
        return out;
    }

    Curl::headers_t curl_headers;
    for (const auto &entry : request.headers) {
        curl_headers[entry.first] = entry.second;
    }

    std::stringstream req_body(request.body);
    std::stringstream response_body;
    std::ofstream file_stream;
    std::ostream *response_out = &response_body;

    /* A DOWNLOAD THAT CANNOT BE STORED HAS ALREADY FAILED, so it is not attempted.
     *
     * This used to fall through: the open failed, `response_out` stayed pointed at the in-memory
     * buffer, the transfer ran, and then the `stream_to_file` branch below blanked `out.body`.
     * The caller saw http_status 200 with an empty body and no file -- FirmwareCatalogClient
     * reported a successful firmware download of nothing. Failing here also spares a
     * several-hundred-megabyte transfer that had nowhere to go. */
    if (request.stream_to_file) {
        if (request.file_dest_path.empty()) {
            out.transport_error = TransportError::DestinationUnwritable;
            alwaysLogAsError("[CurlOcmTransport] stream_to_file requested with no destination path", 0, request.url);
            return out;
        }
        file_stream.open(request.file_dest_path, std::ios::binary | std::ios::trunc);
        if (!file_stream.is_open()) {
            out.transport_error = TransportError::DestinationUnwritable;
            alwaysLogAsError(simple_format("[CurlOcmTransport] cannot open download destination %", request.file_dest_path), 0, request.url);
            return out;
        }
        response_out = &file_stream;
    }

    Curl::httpRequest http_req = { request.method, request.url, req_body, curl_headers, *response_out };
    http_req.connectTimeoutSec = static_cast<uint16_t>(request.connect_timeout.count());
    http_req.totalTimeoutSec = static_cast<uint16_t>(request.total_timeout.count());
    /* Curl::httpRequest leaves these three indeterminate, and two of them are read unconditionally
     * below: `respCode` is only assigned when the transfer succeeded, and `verboseLogging` decides
     * whether libcurl gets a debug callback. Aggregate-initialising the first five members left the
     * rest to whatever was on the stack. */
    http_req.errorCode = 0;
    http_req.respCode = 0;
    http_req.verboseLogging = false;
    /* The caller's progress callback, carried through instead of dropped. libcurl turns a
     * `false` return into CURLE_ABORTED_BY_CALLBACK, which MapCurlCode reports as a transport
     * failure -- so a cancelled download is a failed download, never a silent success. */
    http_req.downloadProgress = request.download_progress;
    /* FD-8197: a request that asked for it goes over a connection a previous request left open. A
     * streamed download does not -- it is long, and the pool of open connections is for small ones. */
    http_req.reuseConnection = request.reuse_connection && !request.stream_to_file;

    /* FD-7806 -- THE TOKEN REACHES INSIDE THE TRANSFER, for every OCM request there is.
     *
     * Cancellation used to be observed only on the two lines either side of Request(): checked,
     * then a blocking call of up to the request's whole timeout, then checked again. Cancel() set a
     * flag nobody could read until the transfer had already finished by itself, so
     * ConnectionSupervisor::RequestStop() could not actually stop anything that was in flight and
     * StopAndJoin()'s join waited out the network.
     *
     * The token is COPIED, not captured by reference: CancellationToken holds a
     * shared_ptr<atomic<bool>>, so the copy observes the same flag and stays valid even if the
     * caller's token goes away while curl is still inside the transfer.
     *
     * Deliberately here, in the one place every OCM request passes through, rather than at any
     * individual call site -- Detach is not a special case, it was just the first one anybody
     * noticed could not be cancelled. */
    http_req.shouldAbort = [token]() { return token.IsCancelled(); };

    const auto request_started = std::chrono::steady_clock::now();
    Curl::CurlLib::getInstance()->Request(http_req);
    const auto request_ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - request_started)
                    .count();
    if (file_stream.is_open()) {
        file_stream.close();
    }

    if (token.IsCancelled()) {
        /* DID THE ABORT HOOK ACTUALLY FIRE? A cancelled request that returns in tens of
         * milliseconds was stopped from inside the transfer, which is what makes RequestStop() able
         * to stop a supervisor. One that took the full timeout was not -- curl ran to completion
         * and this line is only noticing afterwards, which is the FD-7806 failure mode and is
         * invisible without the elapsed figure. Logged only on the cancelled path, so it costs a
         * line per cancellation rather than per request. */
        alwaysLogAsInfo(simple_format("[CurlOcmTransport] request cancelled after %ms curl=% url=%",
                                request_ms, http_req.errorCode, request.url),
                0, {});
        out.cancelled = true;
        out.transport_error = TransportError::Cancelled;
        return out;
    }

    out.http_status = http_req.respCode;
    /* FD-7933: THE REDIRECT HINT SURVIVES A FAILED TRANSFER. A redirect curl cannot complete -- a
       307/308 whose read-callback body cannot be rewound, a TLS or DNS failure on the target, too
       many hops -- ends in a curl error, and the early return below discards every header. 308 is
       ingress-nginx's default ssl-redirect code, so this is not an edge. Only `Location` is kept,
       in its own field; `headers` stays empty on failure -- see TransportResponse. */
    out.redirect_location = HeaderValue(http_req.responseHeaders, "location");
    if (http_req.errorCode != 0) {
        out.transport_error = MapCurlCode(http_req.errorCode);
        const auto facts = FailureFacts(http_req);
        out.failure_detail = MapCurlFailureDetail(facts);
        out.failure_diagnostic = DescribeFailure(facts);
        return out;
    }

    out.body = request.stream_to_file ? std::string{} : response_body.str();
    for (const auto &header : http_req.responseHeaders) {
        out.headers[header.first] = header.second;
    }
    return out;
}

namespace {

/* One request's owned pieces. Curl::httpRequest holds its streams and header map BY REFERENCE, so
 * for a batch they have to outlive the call and keep their addresses -- hence the indirection
 * rather than a vector of values. */
struct BatchSlot {
    std::unique_ptr<std::stringstream> request_body;
    std::unique_ptr<std::stringstream> response_body;
    std::unique_ptr<Curl::headers_t> request_headers;
};

} // namespace

std::vector<TransportResponse> CurlOcmTransport::ExecuteConcurrently(
        const std::vector<TransportRequest> &requests, const CancellationToken &token) {
    std::vector<TransportResponse> responses(requests.size());
    if (requests.empty()) {
        return responses;
    }

    if (token.IsCancelled()) {
        for (auto &response : responses) {
            response.cancelled = true;
            response.transport_error = TransportError::Cancelled;
        }
        return responses;
    }

    /* ALL OF THEM, IN ONE RUN -- this is where the saving is.
     *
     * The first version of this handed the batch to libcurl in slices of eight, and a device run
     * came back at 213 ms per asset: better than the 1200 ms of the sequential loop, but still a
     * full TLS handshake for every single file. The connection cache lives in the MULTI HANDLE, and
     * a fresh slice meant a fresh multi handle, so eight new connections were opened and thrown away
     * thirteen times over. Slicing was defeating the very thing it was meant to exploit.
     *
     * One multi handle for the whole batch, with the connection count bounded inside it instead:
     * libcurl opens kMaxConcurrentRequests connections, queues the rest, and reuses each connection
     * as it frees up. Only the first few transfers pay a handshake. */
    std::vector<BatchSlot> slots(requests.size());
    std::vector<Curl::httpRequest> batch;
    batch.reserve(requests.size());

    for (size_t i = 0; i < requests.size(); ++i) {
        const auto &request = requests[i];
        /* A batch is for bodies in memory. Streaming a download to a file is a single-request
         * concern (firmware), and mixing the two here would need a second ownership rule for no
         * caller that wants it. */
        slots[i].request_body = std::make_unique<std::stringstream>(request.body);
        slots[i].response_body = std::make_unique<std::stringstream>();
        slots[i].request_headers = std::make_unique<Curl::headers_t>();
        for (const auto &entry : request.headers) {
            (*slots[i].request_headers)[entry.first] = entry.second;
        }

        Curl::httpRequest http_req = { request.method, request.url, *slots[i].request_body,
            *slots[i].request_headers, *slots[i].response_body };
        http_req.connectTimeoutSec = static_cast<uint16_t>(request.connect_timeout.count());
        http_req.totalTimeoutSec = static_cast<uint16_t>(request.total_timeout.count());
        http_req.errorCode = 0;
        http_req.respCode = 0;
        http_req.verboseLogging = false;
        batch.push_back(std::move(http_req));
    }

    /* Cancellation is polled inside the run rather than between slices, which is what slicing used
     * to provide: a user who unenrols mid-vPack must not wait out the whole transfer. */
    Curl::CurlLib::getInstance()->RequestMultiple(batch, static_cast<long>(kMaxConcurrentRequests),
            [&token]() { return token.IsCancelled(); });

    /* THE NUMBER THAT SAYS WHETHER REUSE HAPPENED. A batch of a hundred that opens a hundred
     * connections is handshake-bound and the cache is not working; one that opens eight is
     * bandwidth-bound, and no further concurrency tuning will help. Without it the two look
     * identical from the elapsed time alone -- which is what cost a round of guessing. */
    uint32_t connections_opened = 0;
    for (const auto &finished : batch) {
        connections_opened += finished.connectionsOpened;
    }
    alwaysLogAsInfo(simple_format("[CurlOcmTransport] batch of % requests opened % connections (cap %)",
                            requests.size(), connections_opened, kMaxConcurrentRequests),
            0, {});

    for (size_t i = 0; i < requests.size(); ++i) {
        auto &out = responses[i];
        out.http_status = batch[i].respCode;
        // FD-7933: the redirect hint before the error return, for the same reason as Execute.
        out.redirect_location = HeaderValue(batch[i].responseHeaders, "location");
        if (batch[i].errorCode != 0) {
            out.transport_error = MapCurlCode(batch[i].errorCode);
            const auto facts = FailureFacts(batch[i]);
            out.failure_detail = MapCurlFailureDetail(facts);
            out.failure_diagnostic = DescribeFailure(facts);
            out.cancelled = out.transport_error == TransportError::Cancelled;
            continue;
        }
        out.body = slots[i].response_body->str();
        for (const auto &header : batch[i].responseHeaders) {
            out.headers[header.first] = header.second;
        }
    }

    return responses;
}

void CurlOcmTransport::CloseIdleConnections() {
    Curl::CurlLib::DropIdleConnections();
}

std::unique_ptr<IOcmTransport> CreateCurlOcmTransport() {
    return std::make_unique<CurlOcmTransport>();
}

} // namespace mdd::ocm
