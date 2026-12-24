#pragma once

#include "../xplat/client/Mdproxy.h"
#include "../xplat/client/MdproxyShared.h"
#include "ArchivePasswordPromptPublisher.h"
#include "Process.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <future>
#include <iostream>
#include <list>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using Workload = std::pair<std::string, json11::Json>;
class ScanSession;
class Mdproxy;
class ScanFile : private ProcessTemplate {
    std::list<Workload> _workloads;
    std::mutex _lockWorkload;
    /* Signalled, under _lockWorkload, when finished files are added and when the processing ends. */
    std::condition_variable _workloadChanged;
    std::mutex _lockProcessors;
    int _maxWorker;
    ScanSession *_session;
    Mdproxy *_mdproxy;
    /* Written by the polling thread (ApplyStatus), read by the in-progress and prompt publisher threads. */
    std::atomic<bool> _finished;
    std::vector<std::thread> _processors;
    bool _done;
    json11::Json::object _inprogress_tasks;
    mutable std::mutex _inprogress_task_mutex;
    json11::Json::object _lastPublishedInprogressTasks;
    std::mutex _lastPublishedInprogressMutex;
    std::condition_variable _inprogressPublishCv;
    std::mutex _inprogressPublishNotifyMutex;
    bool _inprogressPublishRequested{ false };
    std::chrono::milliseconds _pullInterval;
    /* FD-8951: the archive password prompts of the last status answer, and the thread that shows them to the UI. */
    json11::Json::array _archivePasswordRequests;
    mutable std::mutex _archivePasswordRequestsMutex;
    ArchivePasswordPromptPublisher _promptPublisher;
    /* FD-6260: the scan status query MD Core has not answered yet, and the job it was asked for. Kept across polls: the answer
     * is read once Core gives it, however late, because Core hands results over only once. Touched only by PullData, and by
     * TakePendingAnswer while a CancelScan holds the FSM lock: no QueryScan is in flight then. */
    std::future<json11::Json::object> _pendingQuery;
    std::string _pendingQueryJobId;

public:
    ScanFile(int mw, Mdproxy *proxy, ScanSession *session);

    /* FD-8250: the pull interval after a poll -- the ordinary rate when MD Core reported news (a finished
     * file or a change in the in-progress set), otherwise twice the current one, up to the cap.
     * `finished_files` is how many finished files the poll brought: an answer large enough to have kept mdproxy
     * waiting for this poll halves the interval, down to a floor; smaller answers bring it back to the ordinary rate. */
    static std::chrono::milliseconds NextPullInterval(std::chrono::milliseconds current, bool core_reported_news, size_t finished_files);

    void Start();
    void Waiting();

    /* The MD Core data id mdproxy last reported for `path`, or "" when that path is not currently
     * being scanned. This is how an interrupt request from the UI -- which names the file by the
     * path the operator saw -- is turned into something mdproxy can act on. The data id is used
     * rather than the path itself because a path can reach the UI url-encoded (a name that is not
     * valid UTF-8; see Mdproxy_proxy.cpp) and would no longer match on the way back. */
    std::string DataIdForPath(const std::string &path) const;

    /* FD-8541: the MD Core data ids of the files mdproxy last reported in flight (sent to MD Core,
     * no result yet) -- what the engine guard waits on before it restarts an engine. */
    std::vector<std::string> InprogressDataIds() const;

    /* FD-8951: the files that wait for the operator's archive password, as mdproxy last reported them (first asked first:
     * { id, file_path, wrong_password, checking }). Empty when none, and with an mdproxy that does not report them. */
    json11::Json::array ArchivePasswordRequests() const;

    /* FD-8951: the operator's answer to the prompt `request_id`: "open" with `archivepwd` (percent-encoded, as MD Core takes
     * it), "skip" or "skip_all". Returns mdproxy's `result` (see JobController::AnswerArchivePassword): `answered` is false
     * when that prompt is not waiting any more. Outside the FSM, like SkipFile: it changes no scan state. */
    json11::Json AnswerArchivePassword(const std::string &request_id, const std::string &action, const std::string &archivepwd,
            bool remember = false);

    /* Ask mdproxy to skip the one file at `path`, with the operator's `reason`, and leave the rest
     * of the scan running. Returns mdproxy's `result` object -- see
     * JobController::SkipInfectionScanFile -- or an object with `skipped: false` when that path is
     * not currently being scanned, which is what the operator sees if the file happened to finish
     * while they were reading the dialog.
     *
     * Blocking: the call waits for mdproxy, which in turn waits (with its own bounded timeout) for
     * MD Core to accept the cancellation. */
    json11::Json SkipFile(const std::string &path, const std::string &reason);

    void ResetInprogressPublishTracking();

    /* FD-6260: hand the workers the scan status answer MD Core has already given for `jobId` and nobody has read yet: the finished
     * files in it would otherwise be missing from the cancelled report, because MD Core hands each result over once and forgets
     * the job once it is aborted. Nothing is waited for: an answer that is not there yet is not read.
     *
     * Only for a CancelScan, from CancelScanImpl after the abort and BEFORE the scan is marked cancelled: the FSM lock is held
     * and no QueryScan is in flight, so PullData is not using the pending query, and the workers go on until they see the cancel
     * flag, so what is handed over before it is processed. It hands over the finished files only: the polling thread is still
     * running, so it does not touch what that thread writes (the in-progress set, the end of the processing). */
    void TakePendingAnswer(const std::string &jobId);

private:
    friend struct ScanFileTestAccess;

    bool NotifyInprogressPublishIfChanged(const json11::Json::object &inprogress_tasks);
    void ApplyStatus(const json11::Json::object &answer, json11::Json::object &inprogress_snapshot, size_t &finishedFiles,
            bool &promptsChanged);
    void EnqueueFinished(json11::Json::object finished);
    bool TakeWorkload(Workload &workload, std::chrono::milliseconds wait);
    size_t WorkloadCount();

    bool Pause() override;
    bool Pulling() override;
    bool Processing() override;
    void Sleep() override;

    void PullData() override;

    bool ShouldStartWorker() override;
    void Process() override;
    void InprogressTaskProcess();
};
