#ifndef _FILE_RESULT_SERVER_H_
#define _FILE_RESULT_SERVER_H_

#define USE_STANDALONE_ASIO

#include "../../3rdparty/Simple-Web-Server/server_http.hpp"
#include "../../3rdparty/json11/json11.hpp"
#include "../../utils/EzCurl.h"
#include "../../utils/atomic_container.h"
#include "../Retry.h"

// Added for the default_resource example
#include <algorithm>
#include <atomic>
#include <chrono>
#include <fstream>
#include <list>
#include <map>
#include <random>
#include <vector>

#include "../../utils/Logging.h"
using namespace std;

using HttpServer = SimpleWeb::Server<SimpleWeb::HTTP>;

class WebHooksServer {
    int port;
    std::thread server_thread;
    HttpServer server;

    // FD-7339: files extracted from an archive, delivered out of band by an MD Core webhook
    // post action - first = the path the file is reported under, second = the marked result.
    // JobController folds these into the `details` map MDD already polls.
    typedef std::list<std::pair<std::string, json11::Json>> ChildResults;

    // A post action names only the data id of the archive the file came out of, and MD Core
    // reports inner files before the archive holding them, so a callback often cannot be
    // placed yet. These wait here until the archive itself shows up.
    struct PendingChild {
        std::string parentDataId;
        std::string dataId;
        std::string displayName;
        json11::Json result;
        /* FD-7864: false for a child kept only to hold the archive tree together -- see
         * HandlePostAction. Such an entry carries no result and must not reach MDD, but its
         * data id still has to be registered or the files inside IT lose their path. */
        bool report = true;
        // Roughly what this entry costs, for the queue budget. Set once, on arrival.
        size_t bytes = 0;
    };
    typedef std::list<PendingChild> PendingChildren;
    static atomic_struct<PendingChildren, std::mutex> _pendingChildren;
    // Sum of `bytes` over everything currently queued. Kept in step with _pendingChildren.
    static std::atomic<size_t> _pendingBytes;

    // Where a data id is reported, and which top-level file it ultimately came out of.
    struct SubmittedPath {
        // What we submitted for a top-level file, and the path we built for an extracted
        // one (so its own children can be placed under it too).
        std::string path;
        // The top-level file the extraction started from, empty when `path` IS that file.
        // Archives nest, so the immediate parent is often itself an extracted file; MDD
        // groups by the root because that is the only path it actually scanned.
        std::string root;
        // sha256 of that top-level file. A diff scan reuses the archive's result straight
        // from the hash db without ever sending it to Core, so no post action fires and
        // these findings never arrive; MDD caches them against this digest so the next
        // scan can put them back. Empty when the digest was unavailable.
        std::string rootSha256;
    };
    typedef std::map<std::string, SubmittedPath> DataIdPaths;
    static atomic_struct<DataIdPaths, std::mutex> _dataIdPaths;

    /* FD-7864: MD Core fires a post action for every single file it extracts, and MDD asks it
     * to extract without limits (max_number_files and max_recursion_level are written as
     * INT_MAX). One 638 MB .cab took mdproxy from 130 MB to 21 GB in 34 minutes and the OOM
     * killer took it, which ended the scan without ending it: nothing restarts mdproxy and
     * nothing times out, so MDD sat on "waiting for file result" for 19 hours.
     *
     * The results themselves were never the point. mdd-drive-backend keeps only the FINDINGS
     * (ScanSession::IsArchiveChildWorthReporting) and shows the UI one clean file in 21
     * (SendUiMsg, TX_UI_FREQ_CLEAN_FILE) -- so almost all of that 21 GB was carried across the
     * IPC only to be dropped on arrival. The filter was simply on the wrong side of the queue.
     *
     * So classify here, where the webhook lands:
     *   a finding                -> queued whole, never rate limited, nothing is lost
     *   a clean file, in budget  -> queued trimmed to the fields a row is rendered from
     *   a clean file, no budget  -> queued as a tree node, or dropped if it cannot hold one
     *
     * Rate, not ratio: 1-in-N still scales with the archive, and no operator reads 400k rows.
     * A constant rate makes the UI look identical whether the archive holds a thousand files
     * or a hundred million, and bounds both the queue and the IPC by a constant. */
    static constexpr double CLEAN_CHILDREN_PER_SECOND = 10.0;
    // Short burst so a small archive still shows every file, as it does today.
    static constexpr double CLEAN_CHILD_BURST = 50.0;
    /* Last-resort ceiling. The rate limit above already bounds the queue to a few MB an hour,
     * so reaching this means an assumption broke -- it is a backstop, not the mechanism. */
    static constexpr size_t PENDING_BUDGET_BYTES = 256u * 1024u * 1024u;
    // What one queued entry costs beyond its json, near enough for a budget.
    static constexpr size_t PENDING_ENTRY_OVERHEAD = 256u;

    static std::mutex _rateMutex;
    static double _cleanTokens;
    static std::chrono::steady_clock::time_point _lastRefill;
    static std::atomic<long long> _childrenSeen;
    static std::atomic<long long> _childrenDropped;

    static constexpr auto CHILD_INSIDE_ARCHIVE_KEY = "child_inside_archive";
    static constexpr auto ARCHIVE_ROOT_PATH_KEY = "archive_root_path";
    static constexpr auto ARCHIVE_ROOT_SHA256_KEY = "archive_root_sha256";

public:
    typedef std::map<string, std::promise<json11::Json>> HashPromises;
    static atomic_struct<HashPromises, std::mutex> _resultsPromises;

public:
    typedef pair<std::string, std::future<json11::Json>> ResultType;

    WebHooksServer(int _port = 11818) :
            port(_port) {
    }

    ~WebHooksServer() {
        server.stop();
        server_thread.join();
    }

    static std::string MakeWebhooksUuid() // not thread-safe
    {
        static std::random_device dev;
        static std::mt19937_64 generator(dev());

        std::string uuid = string_cast<std::string>(std::time(nullptr));

        while (uuid.length() < 32)
            uuid += string_cast<std::string>(generator());

        return uuid.substr(0, 32);
    }

    static std::string SafelyMakeWebhooksUuid() {
        static std::mutex lock;
        std::lock_guard<std::mutex> guard(lock);
        return MakeWebhooksUuid();
    }

    static ResultType GetFuture() {
        auto &promises = _resultsPromises.lock();
        string hash = MakeWebhooksUuid();

        if (promises.count(hash) > 0) {
            raise(SIGABRT); // gen coredump on collision
            _resultsPromises.unlock();
            return {};
        }
        std::promise<json11::Json> tmp;
        promises[hash] = std::move(tmp);

        auto future = promises[hash].get_future();
        _resultsPromises.unlock();
        return { hash, move(future) };
    }

    /* Completes a pending result from somewhere other than MD Core's callback, waking the worker
     * blocked on it immediately. Used to give up on one long-running file at the operator's
     * request (JobController::SkipInfectionScanFile).
     *
     * Returns false when `hash` names no pending promise -- which is the ordinary race, not an
     * error: Core's own callback may have landed a moment earlier and taken the promise with it.
     *
     * The erase is what makes this safe against that race in the other direction too. A promise
     * can only be completed once (a second set_value throws promise_already_satisfied), and
     * because both this and HandleResult erase under the same lock, whichever gets there first
     * leaves nothing for the other to complete. */
    static bool FulfilPromise(const std::string &hash, const json11::Json &value) {
        if (hash.empty())
            return false;

        auto &promises = _resultsPromises.lock();
        auto found = promises.find(hash);
        if (found == promises.end()) {
            _resultsPromises.unlock();
            return false;
        }

        found->second.set_value(value);
        promises.erase(found);
        _resultsPromises.unlock();
        return true;
    }

    void HandleResult(shared_ptr<HttpServer::Request> request) {
        auto path = request->path;
        auto find = path.find("/result/");

        if (std::string::npos == find)
            return;

        auto hash = path.substr(find + sizeof("/result/") - 1);

        auto &promises = _resultsPromises.lock();

        if (promises.count(hash) <= 0) {
            _resultsPromises.unlock();
            return;
        }

        std::string unformattedJson = request->content.string();

        std::string error;
        auto json = json11::Json::parse(unformattedJson, error);

        if (!error.empty()) {
            logWrite(LogLevel::error, 0, hash, error);
            promises.erase(hash);
            _resultsPromises.unlock();
            return;
        }

        promises[hash].set_value(json);
        promises.erase(hash);

        _resultsPromises.unlock();
    }

    // FD-7339: remember which file a data id was submitted for. Called once per submission.
    static void RegisterDataId(const std::string &dataId, const std::string &filePath,
            const std::string &sha256) {
        if (dataId.empty())
            return;

        auto &paths = _dataIdPaths.lock();
        paths[dataId] = { filePath, "", sha256 };
        _dataIdPaths.unlock();
    }

    // Dropped wholesale when the last job is done: the data ids are of no further use, and
    // anything still unplaced by then never will be.
    static void ClearJobState() {
        auto &pending = _pendingChildren.lock();
        pending.clear();
        _pendingChildren.unlock();

        auto &paths = _dataIdPaths.lock();
        paths.clear();
        _dataIdPaths.unlock();

        // FD-7864: and the state that goes with them, so the next job starts from a full
        // burst rather than inheriting this one's exhausted bucket.
        _pendingBytes = 0;
        {
            std::lock_guard<std::mutex> guard(_rateMutex);
            _cleanTokens = CLEAN_CHILD_BURST;
            _lastRefill = std::chrono::steady_clock::now();
        }
        _childrenSeen = 0;
        _childrenDropped = 0;
    }

    /* Read BEFORE ClearJobState in the same poll -- see JobController -- because the last poll
     * of a job is both the one that reports these and the one that clears them. */

    /* FD-7864: what the queue did with this job's extracted files, for the poll reply. MDD
     * does not have to read it, but without it a thinned-out scan looks identical to one that
     * never had anything to thin. */
    static json11::Json::object ChildStats() {
        return json11::Json::object{ { "archive_children_seen", static_cast<double>(_childrenSeen.load()) },
            { "archive_children_dropped", static_cast<double>(_childrenDropped.load()) } };
    }

    // FD-7339: places every queued file that we can now attribute to an archive, and hands
    // them back keyed by path. Placing one archive's file can place the files inside *it*
    // (archives nest), so this repeats until nothing more moves. Whatever is left stays
    // queued for the next poll - the archive holding it may still be in flight.
    static ChildResults ResolveChildResults() {
        PendingChildren pending;
        {
            auto &queued = _pendingChildren.lock();
            pending.splice(pending.end(), queued);
            // Under the same lock the push side uses, so nothing queued in between is lost.
            _pendingBytes = 0;
            _pendingChildren.unlock();
        }

        ChildResults resolved;
        {
            auto &paths = _dataIdPaths.lock();

            bool placedAny = true;
            while (placedAny) {
                placedAny = false;

                for (auto child = pending.begin(); child != pending.end();) {
                    auto parent = paths.find(child->parentDataId);
                    if (parent == paths.end()) {
                        ++child;
                        continue;
                    }

                    // e.g. /media/usb/pack.zip/inner.zip/sub/eicar.com
                    auto reportPath = parent->second.path + "/" + child->displayName;

                    // An extracted archive passes its own root on; a top-level one is the root.
                    auto rootIsParent = parent->second.root.empty();
                    auto rootPath = rootIsParent ? parent->second.path : parent->second.root;
                    auto rootSha256 = parent->second.rootSha256;

                    if (!child->dataId.empty())
                        paths[child->dataId] = { reportPath, rootPath, rootSha256 };

                    // MDD reports this file under the scanned path it came out of, so it has
                    // to travel with the result - the path alone cannot say where the root
                    // ends and the path inside the archive begins.
                    auto resultObj = child->result.object_items();
                    resultObj[ARCHIVE_ROOT_PATH_KEY] = rootPath;
                    resultObj[ARCHIVE_ROOT_SHA256_KEY] = rootSha256;

                    // FD-7864: a node kept only to carry the tree has no result to report.
                    if (child->report) {
                        resolved.push_back({ reportPath, json11::Json(resultObj) });
                    }
                    child = pending.erase(child);
                    placedAny = true;
                }
            }

            _dataIdPaths.unlock();
        }

        if (!pending.empty()) {
            logWrite(LogLevel::trace, 0, "[ResolveChildResults] files still waiting for their archive",
                    static_cast<double>(pending.size()));

            size_t requeued = 0;
            for (const auto &child : pending) {
                requeued += child.bytes;
            }

            auto &queued = _pendingChildren.lock();
            _pendingBytes += requeued;
            queued.splice(queued.end(), pending);
            _pendingChildren.unlock();
        }

        return resolved;
    }

    // FD-7339: pulls the file-inside-an-archive out of a post action body. False for a body
    // we do not report: unparsable, or the top-level file we submitted ourselves (whose
    // result already comes back through the normal callback). `result` comes back marked.
    //
    // Body shape: { "processing_result": { ...file result... }, "resource_path": "..." }
    // Only files extracted from an archive carry parent_*; the top-level file has none.
    static bool ExtractChildResult(const std::string &body, std::string &parentDataId,
            std::string &displayName, json11::Json &result) {
        std::string error;
        auto payload = json11::Json::parse(body, error);

        if (!error.empty()) {
            logWrite(LogLevel::error, 0, "[ExtractChildResult] cannot parse payload", error);
            return false;
        }

        auto processingResult = payload["processing_result"];

        parentDataId = processingResult["parent_data_id"].string_value();
        if (parentDataId.empty() || processingResult["parent_type"].string_value() != "archive")
            return false;

        displayName = processingResult["file_info"]["display_name"].string_value();
        if (displayName.empty())
            displayName = processingResult["data_id"].string_value();

        auto resultObj = processingResult.object_items();
        resultObj[CHILD_INSIDE_ARCHIVE_KEY] = true;
        result = json11::Json(resultObj);

        return true;
    }

    /* FD-7864: the predicate mdd-drive-backend applies before it stores anything
     * (ScanSession::IsArchiveChildWorthReporting). Evaluated here, on MD Core's own payload,
     * so a file that would survive over there is never thinned out over here.
     *
     * `coo` is derived by the backend from the COO db and the PE/cert info, so it is not in
     * this payload; Core's own coo_info stands in for it, and any non-empty one counts. */
    static bool IsChildFinding(const json11::Json &result) {
        if (result["process_info"]["result"].string_value() == "Blocked") {
            return true;
        }

        return result["scan_results"]["scan_all_result_i"].int_value() == 1 ||
                result["vulnerability_info"]["verdict"].int_value() > 0 ||
                result["dlp_info"]["verdict"].int_value() == 1 ||
                !result["coo_info"].object_items().empty();
    }

    /* FD-7864: true only for a file nothing can have been extracted out of, which is what
     * makes it safe to forget entirely -- its data id can never turn up as someone's
     * parent_data_id, so no other file loses its path when this one goes.
     *
     * Deliberately the wrong way round from the obvious test. Archives are not the only
     * container MD Core opens: MDD runs with archive.archive_handling.extract_office on, so
     * an Office document (D), an email (Z) or an encrypted document (D_ENC) holds files too.
     * Keeping a leaf by mistake costs a hundred bytes; dropping a container by mistake
     * strands every file inside it. So the leaf categories are named, and anything else --
     * an unknown letter, several letters, a missing field -- is kept.
     *
     * Letters are MD Core's file type categories, mapped in mdd-drive-backend
     * (ScanApi_impl.h, FD-6070): T text, G image, M media, I disk image, O other. Measured on
     * a probe build: a .zip child came back ["A"], a .txt child ["T"], a squashfs ["I"]. */
    static bool IsProvablyLeaf(const json11::Json &result) {
        const auto categories = result["file_info"]["type_category"].array_items();
        if (categories.empty()) {
            return false;
        }

        for (const auto &category : categories) {
            const auto name = category.string_value();
            if (name != "T" && name != "G" && name != "M" && name != "I" && name != "O") {
                return false;
            }
        }

        return true;
    }

    /* FD-7864: a clean child, cut down to what its row is actually built from. The shape
     * follows DatabaseModel::ArchiveFindingsForCache, which is the projection MDD already
     * replays through the ordinary rendering path, plus the handful of fields
     * ScanSession::SendUiMsg reads for the live row.
     *
     * scan_details is dropped on purpose: DetectedEngine takes the engine count as
     * max(scan_details.size(), TotalAvActiveEngine()), so a clean child still reads
     * "0 out of N", and the per-engine block is only ever rendered for a finding -- which
     * keeps its result whole. ~3.7 KB becomes ~250 B. */
    static json11::Json TrimCleanChild(const json11::Json &result) {
        const auto fileInfo = result["file_info"];
        const auto scanResults = result["scan_results"];

        return json11::Json::object{
            { "data_id", result["data_id"] },
            { CHILD_INSIDE_ARCHIVE_KEY, true },
            { "file_info",
                    json11::Json::object{ { "display_name", fileInfo["display_name"] },
                            { "file_size", fileInfo["file_size"] }, { "md5", fileInfo["md5"] },
                            { "sha1", fileInfo["sha1"] }, { "sha256", fileInfo["sha256"] } } },
            { "scan_results",
                    json11::Json::object{ { "scan_all_result_i", scanResults["scan_all_result_i"] },
                            { "scan_all_result_a", scanResults["scan_all_result_a"] },
                            { "progress_percentage", scanResults["progress_percentage"] } } },
            { "process_info", json11::Json::object{ { "result", result["process_info"]["result"] } } },
            { "vulnerability_info", json11::Json::object{ { "verdict", result["vulnerability_info"]["verdict"] } } },
            { "dlp_info", json11::Json::object{ { "verdict", result["dlp_info"]["verdict"] } } },
            // Tiny, and DetectedEngine appends err_description to a failed verdict.
            { "extraction_info", result["extraction_info"] }
        };
    }

    /* FD-7864: one token per clean child, refilled at a constant rate. Findings never come
     * through here -- they are not rationed. */
    static bool TakeCleanChildToken() {
        std::lock_guard<std::mutex> guard(_rateMutex);

        const auto now = std::chrono::steady_clock::now();
        const auto elapsed = std::chrono::duration<double>(now - _lastRefill).count();
        _lastRefill = now;

        _cleanTokens = std::min(CLEAN_CHILD_BURST, _cleanTokens + elapsed * CLEAN_CHILDREN_PER_SECOND);
        if (_cleanTokens < 1.0) {
            return false;
        }

        _cleanTokens -= 1.0;
        return true;
    }

    // FD-7339: MD Core webhook post action (type 2) target. Core POSTs the processing result
    // of every file it handled; we queue the ones extracted from an archive for MDD to pull.
    void HandlePostAction(shared_ptr<HttpServer::Request> request) {
        PendingChild child;

        const auto body = request->content.string();

        if (!ExtractChildResult(body, child.parentDataId, child.displayName, child.result))
            return;

        child.dataId = child.result["data_id"].string_value();
        ++_childrenSeen;

        /* FD-7864: decide what is worth keeping here, before the queue, rather than letting
         * every extracted file into memory and filtering at the far end. See the constants
         * above for why. */
        const bool finding = IsChildFinding(child.result);
        if (finding) {
            child.bytes = body.size() + PENDING_ENTRY_OVERHEAD;
        } else if (TakeCleanChildToken()) {
            child.result = TrimCleanChild(child.result);
            child.bytes = child.result.dump().size() + PENDING_ENTRY_OVERHEAD;
        } else if (IsProvablyLeaf(child.result)) {
            // Nothing references it and nothing renders it. This is the case that used to be
            // 99% of the 21 GB.
            ++_childrenDropped;
            return;
        } else {
            /* Might hold files of its own, and MD Core releases a clean result about 16s after
             * it reports it (measured: GET /file/<id> answers {"<id>":"Not Found"} by then),
             * so the path cannot be recovered later. Keep the node, drop the payload. */
            if (child.dataId.empty()) {
                // A node with no data id can never be looked up as a parent, so it holds
                // nothing together and there is nothing to keep it for.
                ++_childrenDropped;
                return;
            }

            child.result = json11::Json();
            child.report = false;
            child.bytes = PENDING_ENTRY_OVERHEAD;
        }

        /* Backstop. A finding is never refused: losing one changes the verdict, and findings
         * are rare enough that they cannot be what fills the queue. */
        if (!finding && _pendingBytes.load() + child.bytes > PENDING_BUDGET_BYTES) {
            if (++_childrenDropped % 10000 == 1) {
                logWrite(LogLevel::error, 0,
                        "[HandlePostAction] archive child queue over budget, dropping clean results",
                        static_cast<double>(_pendingBytes.load()));
            }
            return;
        }

        auto &pending = _pendingChildren.lock();
        _pendingBytes += child.bytes;
        pending.push_back(std::move(child));
        _pendingChildren.unlock();
    }

    void Startup() {
        server.config.address = "127.0.0.1";
        server.config.port = port;

        server.resource["^/result/[0-9]{32}$"]["POST"] = [this](shared_ptr<HttpServer::Response> response, shared_ptr<HttpServer::Request> request) {
            this->HandleResult(request);

            string respondData = "Succeed";
            *response << "HTTP/1.1 200 OK\r\nContent-Length: " << respondData.length() << "\r\n\r\n"
                      << respondData;
        };

        server.resource["^/postaction$"]["POST"] = [this](shared_ptr<HttpServer::Response> response, shared_ptr<HttpServer::Request> request) {
            this->HandlePostAction(request);

            string respondData = "Succeed";
            *response << "HTTP/1.1 200 OK\r\nContent-Length: " << respondData.length() << "\r\n\r\n"
                      << respondData;
        };

        server_thread = thread([this]() {
            this->server.start();
        });
    }
};

const std::string MD_COM_FILE_URL = "https://scan.metadefender.com/";
const std::string MD_COM_HASHLOOKUP_URL = "https://api.metadefender.com/";
const std::string MD_COM_HASH_FILE_VERSION = "v2/";

class PollingQuery {
    string dataId;
    json11::Json::object taskDesc;
    Curl::headers_t headers;
    /* Asked once per poll: has the operator skipped this file? Optional, and empty for every
     * caller that has no task to ask about.
     *
     * MDD always runs with webhooks enabled, so in practice a file is skipped by completing its
     * pending promise and this loop is not the path that gets taken. It is here so that the
     * fallback path cannot become the one place a file is unstoppable -- without it, a scan that
     * lost its callback id would poll MD Core until the global scan timeout no matter what the
     * operator pressed. */
    std::function<bool()> skippedByOperator;

public:
    PollingQuery(string id, json11::Json::object _taskDesc, Curl::headers_t _headers,
            std::function<bool()> _skippedByOperator = nullptr) :
            dataId(id),
            taskDesc(_taskDesc),
            headers(_headers),
            skippedByOperator(std::move(_skippedByOperator)) {}

    json11::Json Query() {
        std::chrono::nanoseconds recheckResultWait = 10ms;
        json11::Json fileResult;
        while (true) {
            if (skippedByOperator && skippedByOperator()) {
                // Hand back an empty result: the caller checks the same flag and builds the
                // skipped result itself, so there is nothing meaningful to return here.
                logWrite(LogLevel::info, 0, "PollingQuery: giving up, file skipped by operator", dataId);
                return json11::Json(json11::Json::object{});
            }

            fileResult = CheckDataId(dataId);

            // Data Id not found Response will be 200 with a json key of the data_id and "Not Found"
            auto dataIdKey = fileResult[dataId].string_value();

            if (dataIdKey == "Not Found") {
                fileResult = CurlRetry::CreateErrorJson(0, 0, "DataID not found");
                return fileResult;
            }

            auto progressPercentage = fileResult["scan_results"]["progress_percentage"].number_value();
            if (progressPercentage >= 100.0)
                break;

            recheckResultWait *= 2;
            if (recheckResultWait > 2s)
                recheckResultWait = 2s;

            std::this_thread::sleep_for(recheckResultWait);
        }

        return fileResult;
    }

private:
    Json::object CheckDataId(string dataId) {
        using namespace Curl;

        stringstream requestBody;
        stringstream responseBody;

        auto server = taskDesc["server"].string_value();
        auto dontVerifyTls = taskDesc["dont_verify_tls"].bool_value();
        auto requestUrl = server + (IsMetaDefenderDotCom() ? MD_COM_HASH_FILE_VERSION : "") + "file/" + dataId;

        httpRequest req = { "GET", requestUrl, requestBody, headers, responseBody };
        req.verifyPeer = !dontVerifyTls;

        uint32_t iteration = 0;
        string response;
        while (true) {
            if (!CurlRetry::ShouldRetryCurl(CurlRetry::CallOrigin::checkDataId, req, iteration))
                break;

            responseBody.str("");
            CurlLib::getInstance()->Request(req);

            response = responseBody.str();
            //LogCurlMessage(req, response);
        }

        auto err = CurlRetry::ShouldReportError(CurlRetry::CallOrigin::checkDataId, req, response);
        if (err != nullptr) {
            return err->object_items();
        }

        auto parsedResponse = CurlRetry::ShouldReportParseError(CurlRetry::CallOrigin::checkDataId, response);
        if (parsedResponse.first) {
            return err->object_items();
        }

        return parsedResponse.second->object_items();
    }

    bool IsMetaDefenderDotCom() {
        const string MD_COM_URL = "metadefender.com";
        auto server = taskDesc["server"].string_value();
        return server.find(MD_COM_URL) != std::string::npos;
    }
};

#endif
