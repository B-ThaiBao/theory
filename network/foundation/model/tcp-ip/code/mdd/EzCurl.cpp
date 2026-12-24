#include <precomp.h>

#include "EzCurl.h"
#include "Logging.h"

#ifdef _WIN32
#include <wincrypt.h>
#include <windows.h>
#endif

using namespace std;

// curl and OpenSSL are included at global scope, before the namespace: RequestMultiple is defined
// below it and needs their names, and wrapping a C library in a namespace is not what it expects.
// curl lives in <curl/curl.h> under a normal include root, and as a bare <curl.h> where only the
// curl directory itself is on the include path; take whichever this build provides.
#if __has_include(<curl/curl.h>)
#include <curl/curl.h>
#else
#include <curl.h>
#endif

#include <openssl/bio.h>
#include <openssl/err.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <openssl/x509_vfy.h>

#include <atomic>
#include <chrono>
#include <mutex>
#include <vector>

#ifndef _WIN32
#include <fcntl.h>
#endif

namespace Curl {

template <class T>
CURLcode setopt(CURL *curl, CURLoption option, T v) {
    return curl_easy_setopt(curl, option, static_cast<T>(v));
}

/* THE ABORT CHECK COMES FIRST AND IS UNCONDITIONAL; progress reporting keeps its ratio guard.
 *
 * clientp is the whole httpRequest rather than just its downloadProgress member, because this
 * callback now serves two callers with two different contracts -- see httpRequest::shouldAbort. */
static int ProgressCallback(void *clientp, double dltotal, double dlnow, double, double) {
    Curl::httpRequest *req = reinterpret_cast<Curl::httpRequest *>(clientp);
    if (req == nullptr)
        return 0;

    /* Asked on every tick, including while dltotal is still 0 -- resolving, connecting, or a
     * response with no body. A non-zero return is CURLE_ABORTED_BY_CALLBACK. */
    if (req->shouldAbort != nullptr && req->shouldAbort())
        return 1;

    if (req->downloadProgress == nullptr)
        return 0;

    if (dltotal <= 0) // ignore no download data present
        return 0;

    return req->downloadProgress(dlnow, dltotal) ? 0 : 1;
}

static size_t header_callback(char *buffer, size_t size, size_t nitems, void *outstream) {
    if (outstream != NULL) {
        string header = buffer;
        size_t sp = header.find(':');
        string name;
        if (sp != string::npos)
            name = header.substr(0, sp);

        string value = header.substr(sp != string::npos ? sp : 0);

        if (sp == string::npos) {
            size_t skip = value.find(' ') + 1;
            value = value.substr(skip);
            skip = value.find(' ') + 1;
            value = value.substr(skip);
        } else
            value = value.substr(1);

        value = trim(value);

        if (!name.empty() || !value.empty()) {
            headers_t &headers = *reinterpret_cast<headers_t *>(outstream);
            headers[name] = value;
        }
    }
    return size * nitems;
}

static size_t read_callback(char *buffer, size_t size, size_t nitems, void *ptr) {
    if (ptr == NULL)
        return 0;

    istream &stream = *reinterpret_cast<std::istream *>(ptr);

    if (stream.bad() || stream.eof())
        return 0;

    auto currCount = (size_t)stream.read(buffer, size * nitems).gcount();
    return currCount;
}

static int trace_callback(CURL *handle, curl_infotype type, char *data, size_t size, void *userp) {
    // Taken from curllib docs as is -fdye
    const char *text;
    (void)handle; /* prevent compiler warning */

    switch (type) {
        case CURLINFO_TEXT:
            logWrite(LogLevel::error, 0, "== Info: %s: ", data);
            /* FALLTHROUGH */
        default: /* in case a new one is introduced to shock us */
            return 0;

        case CURLINFO_HEADER_OUT:
            text = "=> Send header: ";
            break;
        case CURLINFO_DATA_OUT:
            text = "=> Send data: ";
            break;
        case CURLINFO_SSL_DATA_OUT:
            text = "=> Send SSL data: ";
            break;
        case CURLINFO_HEADER_IN:
            text = "<= Recv header: ";
            break;
        case CURLINFO_DATA_IN:
            text = "<= Recv data: ";
            break;
        case CURLINFO_SSL_DATA_IN:
            text = "<= Recv SSL data: ";
            break;
    }

    logWrite(LogLevel::info, 0, text, data);

    return 0;
}

static size_t write_callback(char *buffer, size_t size, size_t nitems, void *ptr) {
    if (ptr == NULL)
        return 0;

    ostream &stream = *reinterpret_cast<std::ostream *>(ptr);

    if (!stream.good())
        return 0;

    stream.write(buffer, size * nitems);
    return stream.good() ? size * nitems : 0;
}

#ifdef _WIN32

static X509_STORE *GetStaticStore() {
    static X509_STORE *store = nullptr;

    if (store != nullptr)
        return store;

    store = X509_STORE_new();

    vector<HCERTSTORE> winstores{
        CertOpenStore(CERT_STORE_PROV_SYSTEM, 0, 0, CERT_STORE_OPEN_EXISTING_FLAG | CERT_STORE_READONLY_FLAG | CERT_SYSTEM_STORE_LOCAL_MACHINE, L"ROOT"),
        CertOpenStore(CERT_STORE_PROV_SYSTEM, 0, 0, CERT_STORE_OPEN_EXISTING_FLAG | CERT_STORE_READONLY_FLAG | CERT_SYSTEM_STORE_LOCAL_MACHINE, L"CA"),
        CertOpenStore(CERT_STORE_PROV_SYSTEM, 0, 0, CERT_STORE_OPEN_EXISTING_FLAG | CERT_STORE_READONLY_FLAG | CERT_SYSTEM_STORE_LOCAL_MACHINE, L"MY"),
        CertOpenStore(CERT_STORE_PROV_SYSTEM, 0, 0, CERT_STORE_OPEN_EXISTING_FLAG | CERT_STORE_READONLY_FLAG | CERT_SYSTEM_STORE_CURRENT_USER, L"ROOT"),
        CertOpenStore(CERT_STORE_PROV_SYSTEM, 0, 0, CERT_STORE_OPEN_EXISTING_FLAG | CERT_STORE_READONLY_FLAG | CERT_SYSTEM_STORE_CURRENT_USER, L"CA"),
        CertOpenStore(CERT_STORE_PROV_SYSTEM, 0, 0, CERT_STORE_OPEN_EXISTING_FLAG | CERT_STORE_READONLY_FLAG | CERT_SYSTEM_STORE_CURRENT_USER, L"MY")
    };

    for (auto winstore : winstores) {
        if (winstore == nullptr)
            continue;

        PCCERT_CONTEXT context = nullptr;
        while ((context = CertEnumCertificatesInStore(winstore, context)) != nullptr) {
            auto cert = const_cast<const unsigned char **>(&context->pbCertEncoded);
            X509 *x509 = d2i_X509(nullptr, cert, context->cbCertEncoded);
            if (x509) {
                int i = X509_STORE_add_cert(store, x509);
                X509_free(x509);
            }
        }

        CertFreeCertificateContext(context);
        CertCloseStore(winstore, 0);
    }

    return store;
}

static CURLcode sslctx_function(CURL *curl, void *sslctx, void *parm) {
    auto This = reinterpret_cast<CurlLib *>(parm);
    auto store = GetStaticStore();
    X509_STORE_up_ref(store);
    SSL_CTX_set_cert_store(reinterpret_cast<SSL_CTX *>(sslctx), store);
    return CURLE_OK;
}

#endif

static void LoggingForFailedCurl(CURL *curl_handle, Curl::httpRequest &req) {
    std::string data;
    double val;
    char *stringp = NULL;
    long longp;

    curl_easy_getinfo(curl_handle, CURLINFO_EFFECTIVE_URL, &stringp);
    if (stringp) {
        data += simple_format("CURLINFO_EFFECTIVE_URL: %, ", std::string(stringp));
        stringp = NULL;
    }

    data += req.url;
    curl_easy_getinfo(curl_handle, CURLINFO_TOTAL_TIME, &val);
    data += simple_format("CURLINFO_TOTAL_TIME: %, ", val);

    curl_easy_getinfo(curl_handle, CURLINFO_NAMELOOKUP_TIME, &val);
    data += simple_format("CURLINFO_NAMELOOKUP_TIME: %, ", val);

    curl_easy_getinfo(curl_handle, CURLINFO_CONNECT_TIME, &val);
    data += simple_format("CURLINFO_CONNECT_TIME: %, ", val);

    curl_easy_getinfo(curl_handle, CURLINFO_REDIRECT_URL, &stringp);
    if (stringp) {
        data += simple_format("CURLINFO_REDIRECT_URL: %, ", std::string(stringp));
        stringp = NULL;
    }

    curl_easy_getinfo(curl_handle, CURLINFO_SCHEME, &stringp);
    if (stringp) {
        data += simple_format("CURLINFO_SCHEME: %, ", std::string(stringp));
        stringp = NULL;
    }

    curl_easy_getinfo(curl_handle, CURLINFO_LOCAL_IP, &stringp);
    if (stringp) {
        data += simple_format("CURLINFO_LOCAL_IP: %, ", std::string(stringp));
        stringp = NULL;
    }

    curl_easy_getinfo(curl_handle, CURLINFO_LOCAL_PORT, &longp);
    data += simple_format("CURLINFO_LOCAL_PORT: %, ", longp);

    curl_easy_getinfo(curl_handle, CURLINFO_PRIMARY_IP, &stringp);
    if (stringp) {
        data += simple_format("CURLINFO_PRIMARY_IP: %, ", std::string(stringp));
        stringp = NULL;
    }

    curl_easy_getinfo(curl_handle, CURLINFO_PRIVATE, &stringp);
    if (stringp) {
        data += simple_format("CURLINFO_PRIVATE: %, ", std::string(stringp));
        stringp = NULL;
    }

    curl_easy_getinfo(curl_handle, CURLINFO_HTTP_VERSION, &longp);
    data += simple_format("CURLINFO_HTTP_VERSION: %, ", longp);

    curl_easy_getinfo(curl_handle, CURLINFO_PROXY_SSL_VERIFYRESULT, &longp);
    data += simple_format("CURLINFO_PROXY_SSL_VERIFYRESULT: %, ", longp);

    curl_easy_getinfo(curl_handle, CURLINFO_PROTOCOL, &longp);
    data += simple_format("CURLINFO_PROTOCOL: %", longp);

    //logWrite(LogLevel::error, 0, "Detail curl info: ", data.c_str());
}

static void ReadTransferDiagnostics(CURL *curl_handle, Curl::httpRequest &req) {
    curl_easy_getinfo(curl_handle, CURLINFO_OS_ERRNO, &req.osErrno);
    curl_easy_getinfo(curl_handle, CURLINFO_SSL_VERIFYRESULT, &req.sslVerifyResult);
    curl_easy_getinfo(curl_handle, CURLINFO_HTTP_CONNECTCODE, &req.proxyConnectCode);
    double connect_time = 0;
    curl_easy_getinfo(curl_handle, CURLINFO_CONNECT_TIME, &connect_time);
    req.connected = connect_time > 0;
}

/* A SMALL POOL OF EASY HANDLES, for the requests that ask to reuse a connection
 * (httpRequest::reuseConnection).
 *
 * libcurl keeps a connection alive in the cache of the easy handle that opened it, and
 * curl_easy_cleanup closes it. Request() builds a handle per call and cleans it up, so every request
 * paid TCP + TLS -- 0.5 to 0.9 s to the CM, against 0.25 s for the request itself on an open
 * connection, which is all of the cost of a small request. A handle taken from here comes back with
 * its connection still open.
 *
 * A POOL, NOT A THREAD-LOCAL HANDLE: the callers that matter send from short-lived threads
 * (std::async), and a thread-local handle dies with its thread and takes the connection along. A
 * handle is used by ONE transfer at a time -- taken out, then put back -- so libcurl's rule that a
 * handle is not shared between threads holds.
 *
 * What goes back is only a handle whose transfer succeeded: after any error the connection's state
 * is unknown and the handle is closed instead. A failed request is NOT retried here. The usual
 * cause on a reused connection is that the other end closed it while it sat idle; libcurl notices a
 * closed connection before reusing it and retries a request without a body on its own, but a request
 * WITH a body cannot be replayed from this layer (the caller's stream has been read to its end), so
 * it fails like any other network error and the caller's own retry applies.
 *
 * A handle idle for longer than kMaxPooledIdle is closed, which keeps the pool below the idle
 * timeout of the proxies in front of a CM (AWS load balancers close at 60 s, nginx at 75 s), so a
 * connection the other end has already dropped is rarely handed out. The idle ones are closed by
 * the next Request of ANY kind, not only a pooled one: an enrolled drive talks to its CM every few
 * seconds, so a pool left behind by a burst does not outlive the next poll and nobody has to
 * remember to empty it. DropIdleConnections() is for the cases where nothing will make that next
 * request -- leaving the CM. */
namespace {

struct PooledHandle {
    CURL *handle;
    std::chrono::steady_clock::time_point returned_at;
};

std::mutex g_pool_mutex;
std::vector<PooledHandle> g_pool;
// Kept equal to g_pool.size() (written under the lock) so the common case, an empty pool, costs the
// callers of every other kind of Request one atomic load instead of a lock.
std::atomic<size_t> g_pool_count{ 0 };
constexpr size_t kMaxPooledHandles = 32;
constexpr std::chrono::seconds kMaxPooledIdle{ 30 };

void CloseExpiredPooledHandles() {
    if (g_pool_count.load(std::memory_order_relaxed) == 0)
        return;
    std::vector<CURL *> expired;
    {
        std::lock_guard<std::mutex> lock(g_pool_mutex);
        const auto now = std::chrono::steady_clock::now();
        while (!g_pool.empty() && now - g_pool.front().returned_at > kMaxPooledIdle) {
            // The front is the longest idle: handles are returned at the back and taken from the back.
            expired.push_back(g_pool.front().handle);
            g_pool.erase(g_pool.begin());
        }
        g_pool_count.store(g_pool.size(), std::memory_order_relaxed);
    }
    for (CURL *handle : expired)
        curl_easy_cleanup(handle);
}

// The most recently returned handle, or a new one when the pool is empty. Either way it has no
// options set -- ReturnPooledHandle resets it.
CURL *TakePooledHandle() {
    CloseExpiredPooledHandles();
    {
        std::lock_guard<std::mutex> lock(g_pool_mutex);
        if (!g_pool.empty()) {
            CURL *handle = g_pool.back().handle;
            g_pool.pop_back();
            g_pool_count.store(g_pool.size(), std::memory_order_relaxed);
            return handle;
        }
    }
    return curl_easy_init();
}

void ReturnPooledHandle(CURL *handle) {
    // Drops every option, and with them the pointers into this transfer's stack (response streams, the
    // error buffer, the progress data) that the next user of this handle must not find. Live
    // connections, the DNS cache and the TLS session cache survive a reset -- that is the point.
    curl_easy_reset(handle);
    {
        std::lock_guard<std::mutex> lock(g_pool_mutex);
        if (g_pool.size() < kMaxPooledHandles) {
            g_pool.push_back({ handle, std::chrono::steady_clock::now() });
            g_pool_count.store(g_pool.size(), std::memory_order_relaxed);
            return;
        }
    }
    curl_easy_cleanup(handle);
}

/* A request that is sent over a kept connection must not be able to end that request early and
 * start a second one on the same connection, which a CR or LF in a header would do. */
bool HeadersHaveLineBreak(const headers_t &headers) {
    for (const auto &header : headers) {
        if (header.first.find_first_of("\r\n") != std::string::npos || header.second.find_first_of("\r\n") != std::string::npos)
            return true;
    }
    return false;
}

#ifndef _WIN32
/* libcurl opens its sockets without FD_CLOEXEC, so a process forked and exec'd while a connection
 * sits in the pool would inherit the raw socket to the CM, and closing it here would no longer close
 * the connection. Called for each new socket, before it connects. Fails closed: a socket that cannot
 * be marked is not used. */
int CloseOnExecSocket(void *, curl_socket_t fd, curlsocktype) {
    const int flags = fcntl(fd, F_GETFD);
    if (flags == -1 || fcntl(fd, F_SETFD, flags | FD_CLOEXEC) == -1)
        return CURL_SOCKOPT_ERROR;
    return CURL_SOCKOPT_OK;
}
#endif

} // namespace

void CurlLib::DropIdleConnections() {
    std::vector<PooledHandle> idle;
    {
        std::lock_guard<std::mutex> lock(g_pool_mutex);
        idle.swap(g_pool);
        g_pool_count.store(0, std::memory_order_relaxed);
    }
    for (const auto &entry : idle)
        curl_easy_cleanup(entry.handle);
}

void CurlLib::Init() {
    curl_global_init(CURL_GLOBAL_ALL);
}

/*static*/ CurlLib *CurlLib::getInstance() {
    if (m_Instance == NULL) {
        m_Instance = new CurlLib();
        m_Instance->Init();
    }
    return m_Instance;
}

/*static*/ void CurlLib::destroyInstance() {
    if (m_Instance) {
        m_Instance->Deinit();
        delete m_Instance;
        m_Instance = NULL;
    }
}

void CurlLib::Request(httpRequest &req) {
    if (m_Instance == NULL)
        return;

    CloseExpiredPooledHandles();

    if (sizeof(req.error) < CURL_ERROR_SIZE) {
        string msg = "httpRequest::error smaller than CURL_ERROR_SIZE";
        std::copy(msg.begin(), msg.end(), req.error);
        req.errorCode = -3;
        return;
    }

    if (req.reuseConnection && HeadersHaveLineBreak(req.requestHeaders)) {
        string msg = "a request header contains a line break";
        std::copy(msg.begin(), msg.end(), req.error);
        req.errorCode = CURLE_BAD_FUNCTION_ARGUMENT;
        return;
    }

    CURL *curl_handle = req.reuseConnection ? TakePooledHandle() : curl_easy_init();
    if (curl_handle == NULL) {
        string msg = "curl_easy_init failed";
        std::copy(msg.begin(), msg.end(), req.error);
        req.errorCode = -2;
        return;
    }

    if (req.verboseLogging) {
        setopt<curl_debug_callback>(curl_handle, CURLOPT_DEBUGFUNCTION, trace_callback);
        setopt<uint32_t>(curl_handle, CURLOPT_VERBOSE, 1L);
    }

    setopt<const char *>(curl_handle, CURLOPT_URL, req.url.c_str());

    if (req.method == "HEAD") {
        setopt<uint32_t>(curl_handle, CURLOPT_NOBODY, 1L);
    }

    if (req.method != "GET" && req.method != "HEAD" && req.request.good()) {
        req.request.seekg(0, std::ios::end);
        std::streampos fsize = req.request.tellg();
        req.request.seekg(0, std::ios::beg);
        req.request.clear();

        if (fsize > 0) {
            setopt<uint32_t>(curl_handle, CURLOPT_POST, 1);
            setopt<uint64_t>(curl_handle, CURLOPT_POSTFIELDSIZE_LARGE, fsize);
            setopt<curl_read_callback>(curl_handle, CURLOPT_READFUNCTION, read_callback);
            setopt<std::istream *>(curl_handle, CURLOPT_READDATA, &req.request);
        }
    }

    setopt<const char *>(curl_handle, CURLOPT_CUSTOMREQUEST, req.method.c_str());

    // Set Custom Headers, Required for Non URL Encoded POST - ie. Content-Type: text/html
    curl_slist *header_list = NULL;
    if (!req.requestHeaders.empty()) {
        for (auto header : req.requestHeaders) {
            header_list = curl_slist_append(header_list, (header.first + ": " + header.second).c_str());
        }

        setopt<curl_slist *>(curl_handle, CURLOPT_HTTPHEADER, header_list);
    }

    setopt<uint32_t>(curl_handle, CURLOPT_TCP_KEEPALIVE, true);
    setopt<uint32_t>(curl_handle, CURLOPT_TCP_KEEPIDLE, 120);
    setopt<uint32_t>(curl_handle, CURLOPT_TCP_KEEPINTVL, 60); // interval time between keep-alive probes

    setopt<uint32_t>(curl_handle, CURLOPT_SSL_VERIFYPEER, req.verifyPeer);
    setopt<uint32_t>(curl_handle, CURLOPT_SSL_VERIFYHOST, req.verifyPeer ? 2 : 0); // should be default but make sure
    // Enable following redirects (like --location in curl)
    setopt<uint32_t>(curl_handle, CURLOPT_FOLLOWLOCATION, 1L);

    // Https certificate verification
    if (req.verifyPeer) {
#ifdef _WIN32
        {
            setopt<char *>(curl_handle, CURLOPT_CAINFO, nullptr);
            setopt<char *>(curl_handle, CURLOPT_CAPATH, nullptr);
            setopt<curl_ssl_ctx_callback>(curl_handle, CURLOPT_SSL_CTX_FUNCTION, sslctx_function);
            setopt<CurlLib *>(curl_handle, CURLOPT_SSL_CTX_DATA, this);
        }
#else
        {
            if (m_certDir != nullptr)
                //setopt<const char*>(curl_handle, CURLOPT_CAINFO, m_certDir);
                setopt<const char *>(curl_handle, CURLOPT_CAPATH, m_certDir);
        }
#endif
    }

    setopt<curl_write_callback>(curl_handle, CURLOPT_WRITEFUNCTION, write_callback);
    setopt<std::ostream *>(curl_handle, CURLOPT_WRITEDATA, &req.response);
    setopt<headers_t *>(curl_handle, CURLOPT_HEADERDATA, &req.responseHeaders);
    setopt<curl_write_callback>(curl_handle, CURLOPT_HEADERFUNCTION, header_callback);

    setopt<char *>(curl_handle, CURLOPT_ERRORBUFFER, req.error);
    setopt<uint32_t>(curl_handle, CURLOPT_TIMEOUT, req.totalTimeoutSec); // Set the timeout of the whole operation, (default is 0, which means no timeout)
    setopt<uint32_t>(curl_handle, CURLOPT_CONNECTTIMEOUT, req.connectTimeoutSec); // Set the timeout for connecting to the server. (default is 0, which uses 300 seconds)

    setopt<curl_progress_callback>(curl_handle, CURLOPT_PROGRESSFUNCTION, ProgressCallback);
    setopt<void *>(curl_handle, CURLOPT_PROGRESSDATA, reinterpret_cast<void *>(&req));
    setopt<long>(curl_handle, CURLOPT_NOPROGRESS, 0L); // Internal CURL progressmeter must be disabled if we provide our own callback

#ifndef _WIN32
    if (req.reuseConnection)
        setopt<curl_sockopt_callback>(curl_handle, CURLOPT_SOCKOPTFUNCTION, CloseOnExecSocket);
#endif

    req.errorCode = curl_easy_perform(curl_handle);
    ReadTransferDiagnostics(curl_handle, req);

    if (req.errorCode == 0)
        curl_easy_getinfo(curl_handle, CURLINFO_RESPONSE_CODE, &req.respCode);
    else {
        //FD-2131: Logging as much as possible
        LoggingForFailedCurl(curl_handle, req);
    }

    if (header_list != NULL)
        curl_slist_free_all(header_list);

    // A pooled handle goes back, connection and all, only after a transfer that worked.
    if (req.reuseConnection && req.errorCode == 0)
        ReturnPooledHandle(curl_handle);
    else
        curl_easy_cleanup(curl_handle);
}

/*static*/ CurlLib *CurlLib::m_Instance = NULL;
const char *CurlLib::m_certDir = NULL;
std::string CurlLib::certDirStr;

} //namespace Curl

void Curl::CurlLib::RequestMultiple(std::vector<httpRequest> &reqs, long maxHostConnections,
        std::function<bool()> shouldAbort) {
    if (m_Instance == nullptr || reqs.empty())
        return;

    auto multi_handle = std::unique_ptr<CURLM, decltype(&curl_multi_cleanup)>(curl_multi_init(), curl_multi_cleanup);

    if (maxHostConnections > 0) {
        curl_multi_setopt(multi_handle.get(), CURLMOPT_MAX_HOST_CONNECTIONS, maxHostConnections);
        curl_multi_setopt(multi_handle.get(), CURLMOPT_MAX_TOTAL_CONNECTIONS, maxHostConnections);
    }
    std::vector<CURL *> curl_handles(reqs.size(), nullptr);
    std::vector<curl_slist *> header_lists(reqs.size(), nullptr);

    // Setup each easy handle
    for (size_t i = 0; i < reqs.size(); ++i) {
        httpRequest &req = reqs[i];
        CURL *curl_handle = curl_easy_init();
        if (!curl_handle) {
            std::string msg = "curl_easy_init failed";
            std::copy(msg.begin(), msg.end(), req.error);
            req.errorCode = -2;
            continue;
        }
        curl_handles[i] = curl_handle;

        if (req.verboseLogging) {
            setopt<curl_debug_callback>(curl_handle, CURLOPT_DEBUGFUNCTION, trace_callback);
            setopt<uint32_t>(curl_handle, CURLOPT_VERBOSE, 1L);
        }

        setopt<const char *>(curl_handle, CURLOPT_URL, req.url.c_str());

        if (req.method == "HEAD") {
            setopt<uint32_t>(curl_handle, CURLOPT_NOBODY, 1L);
        }

        if (req.method != "GET" && req.method != "HEAD" && req.request.good()) {
            req.request.seekg(0, std::ios::end);
            std::streampos fsize = req.request.tellg();
            req.request.seekg(0, std::ios::beg);
            req.request.clear();

            if (fsize > 0) {
                setopt<uint32_t>(curl_handle, CURLOPT_POST, 1);
                setopt<uint64_t>(curl_handle, CURLOPT_POSTFIELDSIZE_LARGE, fsize);
                setopt<curl_read_callback>(curl_handle, CURLOPT_READFUNCTION, read_callback);
                setopt<std::istream *>(curl_handle, CURLOPT_READDATA, &req.request);
            }
        }

        setopt<const char *>(curl_handle, CURLOPT_CUSTOMREQUEST, req.method.c_str());

        // Set Custom Headers
        curl_slist *header_list = NULL;
        if (!req.requestHeaders.empty()) {
            for (auto &header : req.requestHeaders) {
                header_list = curl_slist_append(header_list, (header.first + ": " + header.second).c_str());
            }
            setopt<curl_slist *>(curl_handle, CURLOPT_HTTPHEADER, header_list);
        }
        header_lists[i] = header_list;

        setopt<uint32_t>(curl_handle, CURLOPT_TCP_KEEPALIVE, true);
        setopt<uint32_t>(curl_handle, CURLOPT_TCP_KEEPIDLE, 120);
        setopt<uint32_t>(curl_handle, CURLOPT_TCP_KEEPINTVL, 60);

        setopt<uint32_t>(curl_handle, CURLOPT_SSL_VERIFYPEER, req.verifyPeer);
        setopt<uint32_t>(curl_handle, CURLOPT_SSL_VERIFYHOST, req.verifyPeer ? 2 : 0);
        setopt<uint32_t>(curl_handle, CURLOPT_FOLLOWLOCATION, 1L);

        if (req.verifyPeer) {
#ifdef _WIN32
            setopt<char *>(curl_handle, CURLOPT_CAINFO, nullptr);
            setopt<char *>(curl_handle, CURLOPT_CAPATH, nullptr);
            setopt<curl_ssl_ctx_callback>(curl_handle, CURLOPT_SSL_CTX_FUNCTION, sslctx_function);
            setopt<CurlLib *>(curl_handle, CURLOPT_SSL_CTX_DATA, this);
#else
            if (m_certDir != nullptr)
                setopt<const char *>(curl_handle, CURLOPT_CAPATH, m_certDir);
#endif
        }

        setopt<curl_write_callback>(curl_handle, CURLOPT_WRITEFUNCTION, write_callback);
        setopt<std::ostream *>(curl_handle, CURLOPT_WRITEDATA, &req.response);
        setopt<headers_t *>(curl_handle, CURLOPT_HEADERDATA, &req.responseHeaders);
        setopt<curl_write_callback>(curl_handle, CURLOPT_HEADERFUNCTION, header_callback);

        setopt<char *>(curl_handle, CURLOPT_ERRORBUFFER, req.error);
        setopt<uint32_t>(curl_handle, CURLOPT_TIMEOUT, req.totalTimeoutSec);
        setopt<uint32_t>(curl_handle, CURLOPT_CONNECTTIMEOUT, req.connectTimeoutSec);

        setopt<curl_progress_callback>(curl_handle, CURLOPT_XFERINFOFUNCTION, ProgressCallback);
        setopt<void *>(curl_handle, CURLOPT_PROGRESSDATA, reinterpret_cast<void *>(&req));
        setopt<long>(curl_handle, CURLOPT_NOPROGRESS, 0L);

        curl_multi_add_handle(multi_handle.get(), curl_handle);
    }

    // Perform all requests
    bool aborted = false;
    int still_running = 0;
    curl_multi_perform(multi_handle.get(), &still_running);
    while (still_running) {
        curl_multi_poll(multi_handle.get(), NULL, 0, 250, NULL);
        if (shouldAbort && shouldAbort()) {
            aborted = true;
            break;
        }
        curl_multi_perform(multi_handle.get(), &still_running);
    }

    // The per-transfer CURLcode is only available from the multi's message queue. It used to be
    // read as CURLINFO_OS_ERRNO, which is the OS errno and is 0 for a timeout, a TLS failure or a
    // DNS failure -- so every one of those was reported as errorCode 0, i.e. "no curl error", and
    // the caller saw respCode 0 with nothing to say why. Request() gets this right because
    // curl_easy_perform returns the code directly.
    std::map<CURL *, uint32_t> transfer_results;
    CURLMsg *msg = nullptr;
    int msgs_left = 0;
    while ((msg = curl_multi_info_read(multi_handle.get(), &msgs_left)) != nullptr) {
        if (msg->msg == CURLMSG_DONE) {
            transfer_results[msg->easy_handle] = static_cast<uint32_t>(msg->data.result);
        }
    }

    // Collect results and cleanup
    for (size_t i = 0; i < reqs.size(); ++i) {
        httpRequest &req = reqs[i];
        CURL *curl_handle = curl_handles[i];
        if (!curl_handle)
            continue;

        curl_easy_getinfo(curl_handle, CURLINFO_RESPONSE_CODE, &req.respCode);
        long connects = 0;
        curl_easy_getinfo(curl_handle, CURLINFO_NUM_CONNECTS, &connects);
        req.connectionsOpened = static_cast<uint32_t>(connects < 0 ? 0 : connects);
        ReadTransferDiagnostics(curl_handle, req);
        const auto result = transfer_results.find(curl_handle);
        if (result != transfer_results.end())
            req.errorCode = result->second;
        else
            // No CURLMSG_DONE for this handle: either the caller aborted the run, or the transfer was
            // still queued. Both are cancellations, and neither is a delivered request -- reporting 0
            // here would make an abandoned transfer indistinguishable from a successful one.
            req.errorCode = static_cast<uint32_t>(aborted ? CURLE_ABORTED_BY_CALLBACK : CURLE_RECV_ERROR);

        if (req.errorCode != 0) {
            LoggingForFailedCurl(curl_handle, req);
        }

        if (header_lists[i] != NULL)
            curl_slist_free_all(header_lists[i]);
        curl_multi_remove_handle(multi_handle.get(), curl_handle);
        curl_easy_cleanup(curl_handle);
    }
}
