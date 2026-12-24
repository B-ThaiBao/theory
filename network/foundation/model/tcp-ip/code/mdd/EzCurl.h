#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <sstream>

namespace Curl {

typedef std::map<std::string, std::string> headers_t;

struct httpRequest {
    std::string method;
    std::string url;
    std::istream &request;
    headers_t &requestHeaders;
    std::ostream &response;
    std::function<bool(double, double)> downloadProgress;

    /* CANCELLATION, WHICH IS NOT PROGRESS -- and the two were one callback, which is why neither
     * worked for the other.
     *
     * libcurl offers exactly one hook that can abort a transfer in flight: the progress function.
     * `downloadProgress` is that hook, but it is also how callers REPORT progress, so
     * ProgressCallback below skips it while `dltotal <= 0` -- there is no ratio to report yet.
     * That guard covers precisely the phases a cancel has to reach: name resolution, connect, TLS,
     * and any response with no body at all (a 204 from OCM's detach endpoint). A caller that set
     * `downloadProgress` purely to be able to abort was therefore never consulted until bytes were
     * already arriving.
     *
     * So abort is its own predicate with its own contract: consulted on EVERY callback tick
     * regardless of how much is known about the body, return true to stop the transfer
     * (CURLE_ABORTED_BY_CALLBACK). Progress reporting keeps the ratio guard it needs, and neither
     * concern has to compromise for the other. Mirrors the `shouldAbort` parameter RequestMultiple
     * already takes for the batch path, so one idea has one spelling on both.
     *
     * NOTE ON REACH: libcurl calls the progress function about once a second once a transfer is
     * under way, and during name resolution only when built with a non-blocking resolver (threaded
     * or c-ares, which is the default). A cancel landing inside a blocking getaddrinfo() still
     * waits for that syscall -- bounded by CURLOPT_CONNECTTIMEOUT, not by this. */
    std::function<bool()> shouldAbort;
    headers_t responseHeaders; // response.headers[""] is Reason-Phrase
    char error[512]{ '\0' }; // native curl error text
    uint32_t errorCode; // native curl error code
    uint16_t respCode; // http response code
    // How many NEW connections this transfer had to open: 0 means it reused one already in the
    // multi handle's cache. Summed across a batch it says whether connection reuse actually
    // happened -- 8 opens for 106 transfers, or 106.
    uint32_t connectionsOpened = 0;
    uint16_t connectTimeoutSec;
    uint16_t totalTimeoutSec;
    bool verifyPeer = true;
    bool verboseLogging;
    long osErrno = 0;
    long sslVerifyResult = 0;
    long proxyConnectCode = 0;
    bool connected = false;

    /* OPT-IN, and off for every caller that does not say so. Take the easy handle from a shared pool
     * instead of building a new one, so a keep-alive connection the previous request left open to the
     * same host is used again and this request skips the TCP and TLS handshake. Request() only: the
     * batch path (RequestMultiple) already shares connections inside its multi handle.
     *
     * Meant for a burst of small requests to ONE host -- a report sync sends ~3 requests per report
     * and the handshake was most of each. A request that fails is not retried and its connection is
     * not kept (see the pool in EzCurl.cpp). Header names and values must not contain CR or LF: such
     * a request is refused with CURLE_BAD_FUNCTION_ARGUMENT, because on a kept connection a header
     * that ends the request early would start another one. Last in the struct on purpose: callers
     * initialise the leading members positionally. */
    bool reuseConnection = false;

    std::string ToString() {
        std::stringstream ss;

        ss << method << " " << url;
        if (errorCode != 0)
            ss << ", Error Code: " << errorCode;

        if (*error != '\0') // not empty
            ss << ", Error: " << std::string(error);

        ss << ", " << respCode;
        if (responseHeaders.count("") > 0)
            ss << " " << responseHeaders[""];

        ss << ", Request Headers:{ ";
        for (auto header = requestHeaders.begin(); header != requestHeaders.end();) {
            ss << header->first << ": " << header->second;
            if (++header != requestHeaders.end())
                ss << ", ";
        }
        ss << " }";

        ss << ", Response Headers:{ ";
        for (auto header = responseHeaders.begin(); header != responseHeaders.end();) {
            if (header->first.empty()) {
                ++header;
                continue;
            }
            ss << header->first << ": " << header->second;
            if (++header != responseHeaders.end())
                ss << ", ";
        }
        ss << " }";

        ss << ", Response Body:{ ";
        ss << response.rdbuf();
        ss << " }";
        return ss.str();
    }
};

class CurlLib {
    static std::string certDirStr;
    static const char *m_certDir;

    CurlLib() = default;
    ~CurlLib() = default;

    static CurlLib *m_Instance;
    void Init();
    void Deinit() {}

public:
    static CurlLib *getInstance();
    static void destroyInstance();

    void Request(httpRequest &req);

    // Close every connection the pool is holding open, now. Handles come back to the pool with their
    // connection alive, so after a burst of requests with `reuseConnection` the pool keeps up to a few
    // dozen TLS connections open; the next Request of any kind closes the ones idle for more than 30 s.
    // Call this where nothing will make that next request and the peer must not be kept connected --
    // leaving a server.
    static void DropIdleConnections();

    // Run every request over ONE multi handle, so libcurl's connection cache is shared between them:
    // the first few transfers pay a TLS handshake and the rest reuse those connections. Calling this
    // repeatedly with small slices instead defeats the cache -- each call builds a fresh multi handle
    // and every transfer in it handshakes again.
    //
    // maxHostConnections bounds how many connections are opened to one host; the remaining transfers
    // queue inside libcurl until one frees up. 0 leaves it unlimited, which for a hundred-file batch
    // means a hundred simultaneous connections -- pass a bound.
    //
    // shouldAbort is polled roughly four times a second while transfers are in flight. Returning true
    // stops the run; transfers that had not finished are reported as CURLE_ABORTED_BY_CALLBACK.
    void RequestMultiple(std::vector<httpRequest> &reqs, long maxHostConnections = 0,
            std::function<bool()> shouldAbort = nullptr);
    static void SetCertLocation(std::string path) {
        certDirStr = path;
        m_certDir = certDirStr.c_str();
    }
};

inline uint8_t getStausCodeClass(uint16_t respCode) {
    return static_cast<uint8_t>(respCode / 100);
}

inline bool isStatusCode200s(uint16_t respCode) {
    return getStausCodeClass(respCode) == 2;
}

inline bool isStatusCodeError(uint16_t respCode) {
    uint8_t statusClass = getStausCodeClass(respCode);
    return statusClass == 4 || statusClass == 5;
}

inline bool isStatusCodeRedirect(uint16_t respCode) {
    uint8_t statusClass = getStausCodeClass(respCode);
    return statusClass == 3;
}

} //namespace Curl
