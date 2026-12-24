#include <precomp.h>

#include "../../utils/ArchivePasswordRedaction.h"
#include "../../utils/EzCurl.h"
#include "../../utils/HashUtils.h"
#include "../Retry.h"
#include "ArchivePasswordPrompts.h"
#include "FileResultQuery.h"
#include "JobController.h"

#include "ProcessScanTask.h"

namespace {

std::string JsonStringField(const json11::Json::object &obj, const char *key) {
    const auto it = obj.find(key);
    return it != obj.end() ? it->second.string_value() : std::string{};
}

/* Ask MD Core to stop processing one data id.
 *
 * Best effort by design, and the outcome is deliberately not acted on. By the time this runs the
 * worker has already been released and the file already has its Cancelled result, so the only
 * thing left to gain is Core's CPU back -- and the ways this can fail are all benign: Core
 * finished the file a moment ago, the data id has already been released, or the deployed Core
 * build has no such endpoint. None of those change what MDD reports, so they are logged at info
 * and dropped. Without the call the file keeps a Core worker busy until scan.filescan's
 * global_scan_timeout (120 minutes by default) expires, which is the whole reason to try. */
void CancelCoreProcessing(const json11::Json::object &taskDesc, const std::string &dataId,
        const Curl::headers_t &headers) {
    using namespace Curl;

    const auto server = JsonStringField(taskDesc, "server");
    if (server.empty() || dataId.empty())
        return;

    std::stringstream responseBody;
    std::istream emptyStream(nullptr);
    auto requestUrl = server + "file/" + dataId + "/cancel";
    auto requestHeaders = headers;

    httpRequest req = { "POST", requestUrl, emptyStream, requestHeaders, responseBody };
    const auto tls = taskDesc.find("dont_verify_tls");
    req.verifyPeer = !(tls != taskDesc.end() && tls->second.bool_value());
    /* Bounded, unlike the scan's own requests, which are allowed to wait indefinitely. MDD calls
     * the interrupt synchronously from the thread handling the operator's click, so an
     * unresponsive Core here would leave the UI's button hanging -- and a cancel that never
     * arrives costs nothing but Core's own CPU. */
    req.connectTimeoutSec = 5;
    req.totalTimeoutSec = 15;

    CurlLib::getInstance()->Request(req);

    // Built as a local: logWrite is a macro, so a braced list would be split on its commas.
    json11::Json::object logged{ { "data_id", dataId },
        { "http_code", static_cast<int>(req.respCode) },
        { "curl_code", static_cast<int>(req.errorCode) },
        { "response", responseBody.str() } };
    logWrite(LogLevel::info, 0, "[CancelCoreProcessing] asked MD Core to cancel", logged);
}

} // namespace

#ifdef _WIN32
#include "VaultCopyTask.h"
#endif

shared_ptr<json11::Json> JobController::GetJobDescPtr(string job_id) {
    if (_jobMap.find(job_id) != _jobMap.end())
        return _jobMap[job_id]->GetJobDesc();

    return make_shared<json11::Json>();
}

#ifdef _WIN32
json11::Json JobController::TriggerCopyToVault(json11::Json copyDesc) {
    //Describe tasks
    shared_ptr<json11::Json> taskDesc = make_shared<json11::Json>(json11::Json::object(
            {
                    { "oesis_method", 180190 },
                    { "clean_files", copyDesc["input"]["clean_files"].object_items() },
                    { "suspicious_files", copyDesc["input"]["suspicious_files"].object_items() },
                    { "vault_settings", copyDesc["input"]["vault_settings"].object_items() },
                    { "user_info", copyDesc["input"]["user_info"].object_items() },
                    { "job_id", CreateJobId() },
                    { "use_sanitization", copyDesc["input"]["use_sanitization"].bool_value() },
                    { "delete_unsanitized", copyDesc["input"]["delete_unsanitized"].bool_value() },
                    { "server", copyDesc["input"]["server"].object_items() },
            }));

    shared_ptr<VaultCopyTask> task = make_shared<VaultCopyTask>(TASK_TYPE::VAULT_COPY, TASK_STATUS::NOT_STARTED, taskDesc);
    task->ProcessTask(task);

    auto result = task->GetTaskResults();

    return Json::object{
        { "result", Json::object{ { "method", 180190 }, { "results", *result } } }
    };
}
#endif

json11::Json JobController::TriggerGetRunningProcesses(json11::Json jobDesc) {
    /*
    {
        "input" : {
        "method" : 180103,
        }
    }
    */

    auto method = jobDesc["input"]["method"].int_value();

    // TODO: Better error handling
    if (method != 180103)
        return CreateErrorResponse(-1, 180103);

    //Describe tasks
    shared_ptr<json11::Json> taskDesc = make_shared<json11::Json>(json11::Json::object(
            { { "oesis_method", 180103 } })

    );

    shared_ptr<ProcessScanTask> task = make_shared<ProcessScanTask>(TASK_TYPE::PROCESS_SCAN, TASK_STATUS::NOT_STARTED, taskDesc);
    task->ProcessTask(task);

    auto result = task->GetTaskResults();

    return Json::object{
        { "result", Json::object{ { "method", 180103 }, { "results", *result } } }
    };
}

json11::Json JobController::TriggerInfectionSpecificPath(json11::Json jobDesc) {
    /*
    {
        "input" : {
                "method" : 180003,
                "target_path": [
                        string,
                        ...
                ],
                "server": string,
                "apikey": string, (optional)
                "user_agent": string, (optional)
                "force_rescan": boolean,
                "exclude_engines": ["Ahnlab"],
                {
                    "webhooks": enable,
                    "webhooks_port": 11818,
                    "webhooks_server": 127.0.0.1
                }
        }
     }
    */

    auto method = jobDesc["input"]["method"].int_value();
    auto target_path = jobDesc["input"]["target_path"].array_items();
    auto mpoint_list = jobDesc["input"]["mpoint_list"].array_items();
    auto workflow_id = jobDesc["input"]["workflow_id"].string_value();
    auto diff_scan_enable = jobDesc["input"]["diff_scan_enable"].bool_value();
    auto excluded_path = jobDesc["input"]["exclude_path"].array_items();
    auto server = jobDesc["input"]["server"].string_value();
    auto apikey = jobDesc["input"]["apikey"].string_value();
    auto user_agent = jobDesc["input"]["user_agent"].string_value();
    /* FD-8951: ask the operator for the password of each file MD Core reports as an encrypted archive
     * (ArchivePasswordPrompts.h). */
    auto ask_archive_password = jobDesc["input"][archive_password_prompt::kAskKey].bool_value();
    auto rule = jobDesc["input"]["rule"].string_value();
    auto workflow = jobDesc["input"]["workflow"].string_value();
    auto force_rescan = jobDesc["input"]["force_rescan"].bool_value();
    auto disable_hash_check = jobDesc["input"]["disable_hash_check"].bool_value();
    auto cert = jobDesc["input"]["cert"].bool_value();
    auto manifest_settings = jobDesc["input"]["manifest_settings"].object_items();
    auto file_scan_limit = jobDesc["input"]["file_scan_limit"].int_value();
    auto exclude_engines = jobDesc["input"]["exclude_engines"].array_items();
    auto offline_mode = jobDesc["input"]["offline_mode"].bool_value();
    auto use_sanitization = jobDesc["input"]["use_sanitization"].bool_value();
    auto thread_count = jobDesc["input"]["thread_count"].int_value();
    auto max_hash_size = jobDesc["input"]["max_hash_size"].number_value();
    bool dontVerifyTls = jobDesc["input"]["dont_verify_tls"].bool_value();
    bool coo_audit = jobDesc["input"]["coo_audit"].bool_value();
    /* FD-7332: COO is the only technology this scan can produce anything for. Nothing on this side
       can work that out -- the engine selection never reaches mdproxy -- so MDD resolves it and
       sends it down. See FileScanWorker::Start: the file is evaluated locally and never uploaded. */
    bool coo_only = jobDesc["input"]["coo_only"].bool_value();
    /* FD-5532: where MDD keeps the operator's Skip by Hash list. Sent as a path rather than
     * hard-coded here because this side is cross-platform and knows nothing about the drive's /data
     * layout -- the same reason the diff-scan baseline arrives as a workflow id. Empty means "match
     * nothing", which is what every non-MDD caller sends. */
    auto skip_by_hash_db_path = jobDesc["input"]["skip_by_hash_db_path"].string_value();
    /* FD-7632: how a file matched on that list is reported -- blocked when true, allowed when false.
     * One flag for the whole list, because the rule is one setting on MDD's side (Scan Results'
     * "Operator Skipped Files"), read per scan so it stays a live policy rather than whatever was
     * true when each hash happened to be added. */
    bool skip_by_hash_unsafe = jobDesc["input"]["skip_by_hash_unsafe"].bool_value();
    /* FD-8503: the in-run result cache A/B switch (/data/configuration/in_run_result_cache on
     * MDD's side). Passed through as sent, not as bool_value(): absent stays absent, which
     * InRunResultCache::SwitchFromTask reads as on, while a bool_value() of a missing key would
     * read as off. */
    auto in_run_result_cache = jobDesc["input"]["in_run_result_cache"];
    /* The machine's payload budget for that cache in MiB (0 = off), sized by MDD from the installed
     * RAM; absent for other callers, which InRunResultCache::BudgetFromTask reads as its default. */
    auto in_run_result_cache_budget_mb = jobDesc["input"]["in_run_result_cache_budget_mb"];
    bool webhooksEnable = jobDesc["input"]["webhooks"].bool_value();
    int webhooks_port = webhooksEnable ? jobDesc["input"]["webhooks_port"].int_value() : 0;
    string webhooks_server = webhooksEnable ? jobDesc["input"]["webhooks_server"].string_value() : string{};

    // TODO: Better error handling
    if (method != 180003)
        return CreateErrorResponse(-1, 180003);

    //Task start?

    if (!server.empty() && server.back() != '/')
        server += '/';

    auto jobId = CreateJobId();

    bool isV4 = false;

    if (!offline_mode)
        isV4 = IsCoreV4(server, dontVerifyTls);

    //Describe tasks
    shared_ptr<json11::Json> taskDesc = make_shared<json11::Json>(json11::Json::object(
            { { "oesis_method", 180003 },
                    { "target_path", target_path },
                    { "mpoint_list", mpoint_list },
                    { "workflow_id", workflow_id },
                    { "diff_scan_enable", diff_scan_enable },
                    { "exclude_path", excluded_path },
                    { "server", server },
                    { "apikey", apikey },
                    { "dont_verify_tls", dontVerifyTls },
                    { "job_id", jobId },
                    { "disable_hash_check", disable_hash_check },
                    { "force_rescan", force_rescan },
                    { "user_agent", user_agent.empty() ? "mdproxy" : user_agent },
                    { "rule", rule },
                    { "workflow", workflow },
                    { "accept", "" },
                    { "content-type", "application/octet-stream" },
                    { "connection", "close" },
                    { "cert", cert },
                    { "manifest_settings", manifest_settings },
                    { "file_scan_limit", file_scan_limit },
                    { "exclude_engines", exclude_engines },
                    { "is_v4", isV4 },
                    { "offline_mode", offline_mode },
                    { "use_sanitization", use_sanitization },
                    { "thread_count", thread_count },
                    { "max_hash_size", max_hash_size },
                    { "coo_audit", coo_audit },
                    { "coo_only", coo_only },
                    { "skip_by_hash_db_path", skip_by_hash_db_path },
                    { "skip_by_hash_unsafe", skip_by_hash_unsafe },
                    { "in_run_result_cache", in_run_result_cache },
                    { "in_run_result_cache_budget_mb", in_run_result_cache_budget_mb },
                    { "webhooks", webhooksEnable },
                    { "webhooks_port", webhooks_port },
                    { "webhooks_server", webhooks_server },
                    { archive_password_prompt::kAskKey, ask_archive_password } }));

    _jobMap[jobId] = make_shared<FileScanJob>(taskDesc, jobId);
    _jobMap[jobId]->StartJob();

    return Json::object{
        { "result", Json::object{ { "method", 180003 }, { "job_id", jobId } } }
    };
}

json11::Json JobController::CreateErrorResponse(int oesisErrorCode, int oesisMethod) {
    // TODO: Flesh out timing/timestamp along with more in depth error code

    return Json::object{
        { "result", Json::object{ { "method", oesisMethod }, { "code", oesisErrorCode }, { "error_msg", "Error in request" } } }
    };
}

json11::Json JobController::QueryInfectionScanStatusById(json11::Json queryDesc) {
    auto method = queryDesc["input"]["method"].int_value();
    auto infection_scan_id = queryDesc["input"]["job_id"].string_value();

    // TODO: Better error handling
    if (method != 180005 || infection_scan_id.empty())
        return CreateErrorResponse(-1, 180005);

    if (_jobMap.find(infection_scan_id) == _jobMap.end())
        return CreateErrorResponse(-1, 180005); //Job not found

    auto jobTp = _jobMap[infection_scan_id];

    auto job_errors = jobTp->GetErrors();

    auto taskProcessorFinished = false;

    std::vector<shared_ptr<Task>> results;
    std::vector<wstring> arrEmptyPaths;
    jobTp->GetTaskProcessor()->PullScanResults(results, taskProcessorFinished);

    json11::Json::object outputObject;
    json11::Json::array EmptyPaths;
    int outputCount = 0;
    if (results.size() > 0) {
        for (auto task : results) {
            auto result = task->GetTaskResults()->object_items();
            auto taskDesc = task->GetTaskDescription()->object_items();
            auto taskMethod = taskDesc["oesis_method"].int_value();

            if (taskMethod == 180003) {
                auto filePath = taskDesc["file_path"].string_value();
                // logWrite(LogLevel::info, 0, simple_format("[BEFORE] encode: %", filePath), {});
                // filePath = ::UrlEncode(filePath);
                // logWrite(LogLevel::info, 0, simple_format("[AFTER] encode: %", filePath), {});
                outputObject[filePath] = result;
            } else {
                outputObject["results"] = result;
            }

            outputCount++;
        }
    }

    // FD-7339: fold in the files extracted from archives. They reach us out of band (MD Core
    // webhook post action -> WebHooksServer) and ride the same `details` map MDD already
    // polls, each marked `child_inside_archive` so MDD only displays them.
    /* FD-7864: taken before the ClearJobState below, which is what resets them -- otherwise
     * the last poll of a job, the one that matters, would report zeroes. */
    const auto childStats = WebHooksServer::ChildStats();

    auto childResults = WebHooksServer::ResolveChildResults();
    for (auto &child : childResults) {
        auto reportPath = child.first;

        // Two archives holding the same inner path would otherwise overwrite each other.
        if (outputObject.count(reportPath) > 0)
            reportPath += " [" + child.second["data_id"].string_value() + "]";

        outputObject[reportPath] = child.second;
    }

    std::list<shared_ptr<Task>> inprogressTasks;
    jobTp->GetTaskProcessor()->GetInprogressTasks(inprogressTasks);
    json11::Json::object inprogress_dataIds;
    if (inprogressTasks.size() > 0) {
        for (const auto &task : inprogressTasks) {
            auto dataId = task->GetDataId();
            if (!dataId.empty()) {
                auto taskDesc = task->GetTaskDescription()->object_items();
                auto filePath = taskDesc["file_path"].string_value();
                inprogress_dataIds[filePath] = dataId;
            }
        }
    }

    if (taskProcessorFinished) {
        jobTp->GetTaskProcessor()->GetArrEmptyPaths(arrEmptyPaths);
        _jobMap.erase(infection_scan_id);

        // FD-7339: with no job left there is nothing to attribute a post action to, so drop
        // the queued state. Guarded on the map being empty - another job may still need it.
        if (_jobMap.empty())
            WebHooksServer::ClearJobState();
    }

    for (auto path : arrEmptyPaths)
        EmptyPaths.push_back(string_cast<string>(path));

    // FD-7864: additive, so a backend that does not read it is unaffected -- but a scan whose
    // clean archive results were thinned must be able to say so rather than look complete.
    auto resultObject = Json::object{ { "method", 180005 }, { "code", 0 }, { "result_count", outputCount },
        { "details", outputObject }, { "inprogress_tasks", inprogress_dataIds }, { "empty_paths", EmptyPaths },
        { "processing_finished", taskProcessorFinished }, { "job_errors", *job_errors },
        // FD-8951: the files waiting for the operator's archive password, for MDD's dialog
        { "archive_password_requests", jobTp->GetTaskProcessor()->ArchivePasswordRequests() } };
    for (const auto &stat : childStats) {
        resultObject[stat.first] = stat.second;
    }

    return Json::object{ { "result", resultObject } };
}

json11::Json JobController::SkipInfectionScanFile(json11::Json skipDesc) {
    auto method = skipDesc["input"]["method"].int_value();
    auto infection_scan_id = skipDesc["input"]["job_id"].string_value();
    auto data_id = skipDesc["input"]["data_id"].string_value();
    auto reason = skipDesc["input"]["reason"].string_value();

    if (method != 180007 || infection_scan_id.empty() || data_id.empty())
        return CreateErrorResponse(-1, 180007);

    if (_jobMap.find(infection_scan_id) == _jobMap.end())
        return CreateErrorResponse(-1, 180007); //Job not found

    std::list<shared_ptr<Task>> inprogressTasks;
    _jobMap[infection_scan_id]->GetTaskProcessor()->GetInprogressTasks(inprogressTasks);

    shared_ptr<Task> target;
    for (const auto &task : inprogressTasks) {
        if (task->GetDataId() == data_id) {
            target = task;
            break;
        }
    }

    if (!target) {
        /* The file finished between MDD reading the in-progress list and the operator confirming.
         * Nothing to do, and nothing wrong -- but MDD must not report the file as skipped when it
         * is about to receive a real verdict for it, so say so plainly rather than as an error. */
        logWrite(LogLevel::info, 0, "[SkipInfectionScanFile] no in-progress task for this data id", data_id);
        return Json::object{
            { "result", Json::object{ { "method", 180007 }, { "code", 0 }, { "skipped", false } } }
        };
    }

    const auto taskDesc = target->GetTaskDescription()->object_items();
    const auto filePath = JsonStringField(taskDesc, "file_path");
    const auto callbackHash = target->GetCallbackHash();

    /* Order matters. The flag and the reason have to be set before the worker is released, or the
     * worker can wake, see no flag, and go on to treat whatever it was handed as the file's real
     * verdict. */
    target->MarkSkippedByOperator(reason);

    /* Release the worker, and do it BEFORE talking to Core. It is parked on this promise inside
     * FileScanWorker::Start, and until the promise is completed neither the flag above nor Core's
     * cancel has any visible effect -- the worker would sit there until Core's global scan timeout,
     * holding one of the pool's slots. Freeing it first means the scan moves on immediately even
     * if the cancel below has to wait out its timeout against an unresponsive Core.
     *
     * False here means Core's own callback beat us to it by a hair. The flag is already set, so
     * the worker still reports the file as skipped; the only thing lost is the real result, which
     * is what the operator asked for anyway. */
    const bool released = WebHooksServer::FulfilPromise(callbackHash,
            json11::Json::object{ { "mdd_operator_skipped", true } });

    /* Only the headers Core needs to accept the request: `apikey` when one is configured, and the
     * user agent, mirroring what SetupRequestHeaders sends on the scan itself. */
    Curl::headers_t headers;
    const auto apikey = JsonStringField(taskDesc, "apikey");
    if (!apikey.empty())
        headers["apikey"] = apikey;
    const auto userAgent = JsonStringField(taskDesc, "user_agent");
    if (!userAgent.empty())
        headers["user_agent"] = userAgent;

    CancelCoreProcessing(taskDesc, data_id, headers);

    /* Whether the skip actually caught the file, which is NOT the same as "we set the flag".
     *
     * With webhooks on -- MDD always -- `released` is the authority: false means the promise was
     * already gone, i.e. Core's real result had landed and the worker had taken it. Reporting a
     * skip there would tell the operator the file was left alone when it was in fact scanned. The
     * flag is still set, so if the worker has not yet reached its own check it will report the
     * file as skipped for this scan -- under-promising in the one direction that is safe.
     *
     * With webhooks off there is no promise to release, so the flag is all there is and the
     * PollingQuery predicate acts on it at its next tick. */
    const bool skipped = callbackHash.empty() ? true : released;

    json11::Json::object logged{ { "file_path", filePath }, { "data_id", data_id },
        { "released_worker", released }, { "skipped", skipped }, { "reason", reason } };
    logWrite(LogLevel::info, 0, "[SkipInfectionScanFile] skip requested", logged);

    return Json::object{
        { "result", Json::object{
                            { "method", 180007 },
                            { "code", 0 },
                            { "skipped", skipped },
                            { "file_path", filePath },
                    } }
    };
}

/* FD-8541: pause or resume a running job's submissions to MD Core (TaskProcessor's SubmissionGate).
 * Input: { "input": { "method": 180008, "job_id": string, "paused": bool, "lease_ms": number } }.
 * A pause holds back files not yet sent; files in flight carry on. It lasts until a resume or
 * `lease_ms`, whichever comes first, so a resume that never arrives cannot stall the scan. */
json11::Json JobController::PauseInfectionScanById(json11::Json pauseDesc) {
    const auto method = pauseDesc["input"]["method"].int_value();
    const auto job_id = pauseDesc["input"]["job_id"].string_value();
    const bool paused = pauseDesc["input"]["paused"].bool_value();
    const auto lease_ms = static_cast<long long>(pauseDesc["input"]["lease_ms"].number_value());

    if (method != 180008 || job_id.empty() || (paused && lease_ms <= 0))
        return CreateErrorResponse(-1, 180008);

    const auto job = _jobMap.find(job_id);
    if (job == _jobMap.end())
        return CreateErrorResponse(-1, 180008); // Job not found: it has ended, nothing to hold back

    const auto processor = job->second->GetTaskProcessor();
    if (paused)
        processor->PauseSubmissions(std::chrono::milliseconds(lease_ms));
    else
        processor->ResumeSubmissions();
    const std::string message = paused ? "[PauseInfectionScanById] submissions paused" : "[PauseInfectionScanById] submissions resumed";
    json11::Json::object logged{ { "job_id", job_id }, { "lease_ms", static_cast<double>(lease_ms) } };
    logWrite(LogLevel::info, 0, message, logged);

    return Json::object{
        { "result", Json::object{ { "method", 180008 }, { "code", 0 }, { "paused", processor->SubmissionsPaused() } } }
    };
}

/* FD-8951: the operator's answer to one archive password prompt of a running job.
 * Input: { "input": { "method": 180009, "job_id": string, "request_id": string, "action": "open" | "skip" | "skip_all",
 *                     "archivepwd": string (open only: the password as sent to MD Core, percent-encoded),
 *                     "remember": bool (open only: use that password for the job's other encrypted archives once it
 *                                 opened this one; ArchivePasswordPrompts) } }.
 * Output result carries { "answered": bool }: false when that prompt is not waiting for an answer (answered already, or
 * the request id is not this job's). The password is never logged (ArchivePasswordRedaction covers the invoke traces). */
json11::Json JobController::AnswerArchivePassword(json11::Json answerDesc) {
    const auto method = answerDesc["input"]["method"].int_value();
    const auto job_id = answerDesc["input"]["job_id"].string_value();
    const auto request_id = answerDesc["input"]["request_id"].string_value();
    const auto action_name = answerDesc["input"]["action"].string_value();
    const auto action = archive_password_prompt::ActionNamed(action_name);
    const auto archivepwd = answerDesc["input"][ArchivePasswordRedaction::kKey].string_value();
    const bool remember = answerDesc["input"]["remember"].bool_value();

    if (method != 180009 || job_id.empty() || request_id.empty() || !action ||
            (*action == archive_password_prompt::Action::Open && archivepwd.empty()))
        return CreateErrorResponse(-1, 180009);

    const auto job = _jobMap.find(job_id);
    if (job == _jobMap.end())
        return CreateErrorResponse(-1, 180009); // Job not found: the scan has ended or was cancelled

    const bool answered = job->second->GetTaskProcessor()->AnswerArchivePassword(request_id, *action, archivepwd, remember);
    json11::Json::object logged{ { "job_id", job_id }, { "request_id", request_id }, { "action", action_name }, { "remember", remember },
        { "answered", answered } };
    logWrite(LogLevel::info, 0, "[AnswerArchivePassword] archive password prompt answered", logged);

    return Json::object{
        { "result", Json::object{ { "method", 180009 }, { "code", 0 }, { "answered", answered } } }
    };
}

json11::Json JobController::AbortInfectionScanById(json11::Json abortDesc) {
    auto method = abortDesc["input"]["method"].int_value();
    auto infection_scan_id = abortDesc["input"]["job_id"].string_value();

    // TODO: Better error handling
    if (method != 180006 || infection_scan_id.empty())
        return CreateErrorResponse(-1, 180006);

    if (_jobMap.find(infection_scan_id) == _jobMap.end())
        return CreateErrorResponse(-1, 180006); //Job not found

    _jobMap.erase(infection_scan_id);

    return Json::object{
        { "result", Json::object{
                            { "method", 180006 },
                            { "code", 0 },
                    } }
    };
}

json11::Json JobController::GetActiveServerForJob(json11::Json queryDesc) {
    /*
    {
        "input" : {
            "method" : 180100,
            "job_id": string
        }
    }
    */

    auto method = queryDesc["input"]["method"].int_value();
    auto job_id = queryDesc["input"]["job_id"].string_value();

    // TODO: Better error handling
    if (method != 180100 || job_id.empty())
        return CreateErrorResponse(-1, 180100);

    if (_jobMap.find(job_id) == _jobMap.end())
        return CreateErrorResponse(-1, 180100); //Job not found

    auto jobDescPtr = GetJobDescPtr(job_id);
    if (!jobDescPtr)
        return CreateErrorResponse(-1, 180100); //JobDescPtr is bad

    auto jobDesc = *jobDescPtr;

    auto server = jobDesc["server"].string_value();

    if (!server.empty() && server.back() != '/')
        server += '/';

    if (server.empty())
        return CreateErrorResponse(-1, 180100); //Server not found

    return Json::object{
        { "result", Json::object{ { "method", 180100 }, { "code", 0 }, { "active_server", server } } }
    };
}

json11::Json JobController::GetServerConnectionStatus(json11::Json queryDesc) {
    /*
    {
        "input" : {
        "method" : 180101,
        "servers": [ {	"url": string,
                "apikey": string
            } ]
        }
    }
    */

    auto method = queryDesc["input"]["method"].int_value();
    auto servers = queryDesc["input"]["servers"].array_items();

    // TODO: Better error handling
    if (method != 180101)
        return CreateErrorResponse(-1, 180101);

    if (servers.empty())
        return CreateErrorResponse(-1, 180101); //Server not found

    auto server = servers[0]["url"].string_value();
    auto apikey = servers[0]["apikey"].string_value();
    auto dontVerifyTls = servers[0]["dont_verify_tls"].bool_value();

    Curl::headers_t headers;
    stringstream requestBody;
    stringstream responseBody;

    if (!apikey.empty()) {
        headers["apikey"] = apikey;
        headers["Authorization"] = "apikey " + apikey; //api.metadefender.com wants "Authorization: apikey X" form
    }

    const string MD_COM_URL = "metadefender.com";
    if (server.find(MD_COM_URL) != std::string::npos) {
        server = "https://api.metadefender.com/v2/hash/E71A6D8760B37E45FA09D3E1E67E2CD3"; //We need to retrieve some info, which will fail if invalid apikey
    } else {
        if (!server.empty() && server.back() != '/')
            server += '/';

        server += "apiversion";
    }

    Curl::httpRequest req = { "GET", server, requestBody, headers, responseBody };
    req.verifyPeer = !dontVerifyTls;

    string response;
    uint32_t iteration = 0;
    while (true) {
        if (!CurlRetry::ShouldRetryCurl(CurlRetry::CallOrigin::getServerConnectionStatus, req, iteration))
            break;

        CurlLib::getInstance()->Request(req);
        response = responseBody.str();

        LogCurlMessage(req, response);
    }

    auto error = CurlRetry::ShouldReportError(CurlRetry::CallOrigin::getServerConnectionStatus, req, response);

    if (error != nullptr) {
        logWrite(LogLevel::error, 0, "getServerConnectionStatus error", *error);
    }

    auto parsedResponse = CurlRetry::ShouldReportParseError(CurlRetry::CallOrigin::getServerConnectionStatus, response);
    if (parsedResponse.first) {
        logWrite(LogLevel::error, 0, "GetServerConnectionStatus parse error", *parsedResponse.second);
    }

    return Json::object{
        { "result", Json::object{ { "method", 180101 }, { "code", 0 }, { "servers", Json::array{ Json::object{ { "url", server }, { "connection_status", (error == nullptr ? true : false) }, { "connection_error", (error == nullptr ? "" : *error) } } } } } }
    };
}

json11::Json JobController::TriggerInfectionScanNetworkAddresses(json11::Json ipScanDesc) {
    return json11::Json(json11::Json::object({}));
}

std::string JobController::CreateJobId() {
    string value = hash_util::CreateUUID();
#if defined(_WIN32)
    OutputDebugStringW((L"CreateJobId " + string_cast<wstring>(value)).c_str());
#endif
    return value;
}

struct CoreVersion {
    CoreVersion(string versionStr) {
        sscanf(versionStr.c_str(), "%d.%d.%d.%d", &major, &minor, &revision, &build);
    }

    int major, minor, revision, build;
};

bool JobController::IsCoreV4(string server, bool dontVerifyTls) {
    if (server.find("metadefender.com") != string::npos)
        return true;

    Curl::headers_t headers;
    stringstream requestBody;
    stringstream responseBody;

    string verApi = server + "version";

    Curl::httpRequest req = { "GET", verApi, requestBody, headers, responseBody };
    req.verifyPeer = !dontVerifyTls;

    string response;
    uint32_t iteration = 0;
    while (true) {
        if (!CurlRetry::ShouldRetryCurl(CurlRetry::CallOrigin::isCoreV4, req, iteration))
            break;

        CurlLib::getInstance()->Request(req);
        response = responseBody.str();
        LogCurlMessage(req, response);
    }

    auto error = CurlRetry::ShouldReportError(CurlRetry::CallOrigin::isCoreV4, req, response);
    if (error != nullptr) {
        logWrite(LogLevel::error, 0, "isCoreV4 error", *error);
        return false;
    }

    auto parsedResponse = CurlRetry::ShouldReportParseError(CurlRetry::CallOrigin::isCoreV4, response);
    if (parsedResponse.first) {
        logWrite(LogLevel::error, 0, "IsCoreV4 parse error", *parsedResponse.second);
        return false;
    }

    auto parsedObjectItems = parsedResponse.second->object_items();
    if (req.respCode == 403 && parsedObjectItems["err"].string_value() == "Access denied") // v4 will return 403 Forbidden with an "Access denied" message if no credentials are specified
        return true;

    string verString = parsedObjectItems["version"].string_value();
    if (!verString.empty()) {
        auto coreVer = CoreVersion(verString);
        if (coreVer.major < 4)
            return false;
    }

    return true;
}

json11::Json JobController::GetJobDesc(json11::Json queryDesc) {
    /*
    {
    "input" : {
    "method" : 180102,
    "job_id": string
    }
    }
    */

    auto method = queryDesc["input"]["method"].int_value();
    auto job_id = queryDesc["input"]["job_id"].string_value();

    // TODO: Better error handling
    if (method != 180102 || job_id.empty())
        return CreateErrorResponse(-1, 180102);

    return Json::object{ { "result", ArchivePasswordRedaction::Redacted(*GetJobDescPtr(job_id)) } };
}
