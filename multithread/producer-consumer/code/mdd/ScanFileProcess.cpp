#include "ScanFileProcess.h"
#include "FSM/DriveFSM.h"
#include "TaskController.h"
#include "session.h"

#include <algorithm>

const int SIZE_WORKLOAD = 128;
/* FD-8250: backed off to the cap, a finished file reaches a worker up to ~1 s late (a waiting worker is woken when it arrives). */
static constexpr std::chrono::milliseconds PULL_INTERVAL_MIN{ 250 };
static constexpr std::chrono::milliseconds PULL_INTERVAL_MAX{ 1000 };
/* mdproxy stops queueing files while 2,000 are queued or finished and not yet pulled (xplat FileScanJob), so a pull that
 * brings half of that back says mdproxy was close to waiting for this poll. That only happens when files cost almost nothing
 * (a scan with no engine selected, a diff scan, cached results): with engines a pull brings a few dozen. Then the next
 * poll comes sooner, down to the floor, and goes back to the ordinary rate once the answers are small again. */
static constexpr size_t PULL_BATCH_BUSY{ 1000 };
static constexpr size_t PULL_BATCH_CALM{ 250 };
static constexpr std::chrono::milliseconds PULL_INTERVAL_BUSY_FLOOR{ 25 };
/* How many finished files may wait for a worker here before the poll leaves the rest with mdproxy. */
static constexpr size_t WORKLOAD_BACKLOG_LIMIT{ 2000 };
/* FD-6260: how long one PullData waits for the scan status answer. The answer is normally a few milliseconds; a hung Core never
 * gives one, and CancelScan / DoneScan wait behind the query, so this is the longest they can be held up by one poll. */
static constexpr std::chrono::seconds QUERY_SCAN_TIMEOUT{ 10 };

std::chrono::milliseconds ScanFile::NextPullInterval(std::chrono::milliseconds current, bool core_reported_news, size_t finished_files) {
    if (finished_files >= PULL_BATCH_BUSY) {
        return std::max(std::min(current, PULL_INTERVAL_MIN) / 2, PULL_INTERVAL_BUSY_FLOOR);
    }
    if (!core_reported_news) {
        return std::min(std::max(current, PULL_INTERVAL_MIN) * 2, PULL_INTERVAL_MAX);
    }
    if (finished_files >= PULL_BATCH_CALM) {
        return std::min(current, PULL_INTERVAL_MIN); // still busy enough: neither faster nor slower
    }
    return std::min(std::max(current, PULL_INTERVAL_BUSY_FLOOR) * 2, PULL_INTERVAL_MIN);
}

ScanFile::ScanFile(int mw, Mdproxy *proxy, ScanSession *session) :
        ProcessTemplate(),
        _maxWorker(mw),
        _session(session),
        _mdproxy(proxy),
        _finished(false),
        _processors{},
        _done(false),
        _pullInterval(PULL_INTERVAL_MIN),
        _promptPublisher(
                // None once the scan is cancelled: the job is gone, and ClearInprogressUiAtScanEnd has closed the dialog.
                [this]() { return _session->IsCanceled() ? json11::Json::array{} : ArchivePasswordRequests(); },
                [this](const json11::Json::array &requests) { _session->PublishArchivePasswordRequests(requests); },
                [this]() { return !(_finished || _session->IsCanceled()); }) {}

void ScanFile::Start() {
    _processors.push_back(std::thread(std::bind(&ScanFile::InprogressTaskProcess, this)));
    _processors.push_back(std::thread([this]() { _promptPublisher.Run(); }));
    for (auto i = 0; i < _maxWorker; i++) {
        _processors.push_back(std::thread(std::bind(&ScanFile::Process, this)));
    }
    ProcessTemplate::Start();
    _done = true;
}

void ScanFile::Waiting() {
    {
        std::lock_guard<std::mutex> lg(_lockProcessors);
        for (auto &p : _processors) {
            if (p.joinable()) {
                p.join();
            }
        }
    }

    while (!_done) {
        std::this_thread::sleep_for(1s);
    }
}

std::string ScanFile::DataIdForPath(const std::string &path) const {
    std::lock_guard<std::mutex> lg(_inprogress_task_mutex);
    auto found = _inprogress_tasks.find(path);
    return found == _inprogress_tasks.end() ? std::string{} : found->second.string_value();
}

std::vector<std::string> ScanFile::InprogressDataIds() const {
    std::lock_guard<std::mutex> lg(_inprogress_task_mutex);
    std::vector<std::string> data_ids;
    for (const auto &task : _inprogress_tasks)
        if (!task.second.string_value().empty())
            data_ids.push_back(task.second.string_value());
    return data_ids;
}

json11::Json ScanFile::SkipFile(const std::string &path, const std::string &reason) {
    auto data_id = DataIdForPath(path);
    if (data_id.empty()) {
        alwaysLogAsInfo("[ScanFile::SkipFile] path is not currently being scanned", 0, path);
        return json11::Json::object{ { "skipped", false } };
    }

    /* Deliberately outside DriveFSM::Request, unlike PullData's query. This changes no scan state
     * -- the scan carries on with one file fewer -- and there is no transition to ask for, so
     * going through the FSM would mean inventing one. mdproxy's invokeSync is safe to call
     * concurrently with the polling query: each call waits on its own promise. */
    auto reply = Oesis::SkipInfectionScanFile(*_mdproxy, _session->JobId(), data_id, reason);
    return json11::Json(reply)["result"];
}

json11::Json::array ScanFile::ArchivePasswordRequests() const {
    std::lock_guard<std::mutex> lg(_archivePasswordRequestsMutex);
    return _archivePasswordRequests;
}

json11::Json ScanFile::AnswerArchivePassword(const std::string &request_id, const std::string &action, const std::string &archivepwd,
        bool remember) {
    /* Not through DriveFSM::Request, for SkipFile's reason: the scan goes on either way. The password goes nowhere but this
     * request (mdproxy logs it as ***, ArchivePasswordRedaction). */
    auto reply = Oesis::AnswerArchivePassword(*_mdproxy, _session->JobId(), request_id, action, archivepwd, remember);
    return json11::Json(reply)["result"];
}

void ScanFile::ResetInprogressPublishTracking() {
    std::lock_guard<std::mutex> lg(_lastPublishedInprogressMutex);
    _lastPublishedInprogressTasks = json11::Json::object{};
}

bool ScanFile::Pause() {
    return _session->IsPaused();
}

bool ScanFile::Pulling() {
    return !_session->IsCanceled() && !_finished;
}

bool ScanFile::Processing() {
    return false;
}

void ScanFile::Sleep() {
    /* In short steps, checked before each one, so a cancel, the end of the scan or a pause/resume never waits out a backed-off interval. */
    const bool paused = Pause();
    // A paused scan is not polled, so nothing shortens its wait.
    const auto interval = paused ? std::max(_pullInterval, PULL_INTERVAL_MIN) : _pullInterval;
    for (auto slept = 0ms; slept < interval && Pulling() && Pause() == paused;) {
        const auto step = std::min(PULL_INTERVAL_MIN, interval - slept);
        std::this_thread::sleep_for(step);
        slept += step;
    }
}

bool ScanFile::NotifyInprogressPublishIfChanged(const json11::Json::object &inprogress_tasks) {
    bool changed = false;
    {
        std::lock_guard<std::mutex> lg(_lastPublishedInprogressMutex);
        changed = json11::Json(inprogress_tasks) != json11::Json(_lastPublishedInprogressTasks);
        if (changed) {
            _lastPublishedInprogressTasks = inprogress_tasks;
        }
    }
    if (changed) {
        {
            std::lock_guard<std::mutex> lk(_inprogressPublishNotifyMutex);
            _inprogressPublishRequested = true;
        }
        _inprogressPublishCv.notify_one();
    }
    return changed;
}

/* What one scan status answer from MD Core changes: the finished files go to the workers, the in-progress set is kept for the
 * publisher, and the end of the processing is noted. */
void ScanFile::ApplyStatus(const json11::Json::object &answer, json11::Json::object &inprogress_snapshot, size_t &finishedFiles,
        bool &promptsChanged) {
    const json11::Json status(answer);
    {
        // FD-8951: the files waiting for the operator's archive password; none when the answer carries no such member
        std::lock_guard<std::mutex> lg(_archivePasswordRequestsMutex);
        auto requests = status["result"]["archive_password_requests"].array_items();
        promptsChanged = json11::Json(requests) != json11::Json(_archivePasswordRequests);
        _archivePasswordRequests = std::move(requests);
    }
    auto workload = status["result"]["details"].object_items();
    finishedFiles = workload.size();
    inprogress_snapshot = status["result"]["inprogress_tasks"].object_items();
#ifdef MDD_DEBUG
    if (workload.empty()) {
        alwaysLogAsInfo("[ScanFile::PullData] workload is empty, inprogress_tasks size: ", 0, static_cast<double>(inprogress_snapshot.size()));
    }
#endif
    {
        std::lock_guard<std::mutex> lg(_inprogress_task_mutex);
        _inprogress_tasks = inprogress_snapshot;
    }
    EnqueueFinished(std::move(workload));
    _finished = status["result"]["processing_finished"].bool_value();
    if (_finished) {
        // the workers leave once the list is empty: tell the ones waiting on it
        std::lock_guard<std::mutex> lock(_lockWorkload);
        _workloadChanged.notify_all();
    }
}

/* How many finished files wait for a worker. Under the lock: the polling thread, the workers and, at a cancel, the cancel thread
 * (TakePendingAnswer) all touch the list. */
size_t ScanFile::WorkloadCount() {
    std::lock_guard<std::mutex> lock(_lockWorkload);
    return _workloads.size();
}

/* The finished files of an answer, for the workers. */
void ScanFile::EnqueueFinished(json11::Json::object finished) {
    if (finished.empty()) {
        return;
    }
    std::lock_guard<std::mutex> lock(_lockWorkload);
    _workloads.insert(_workloads.end(), std::make_move_iterator(finished.begin()), std::make_move_iterator(finished.end()));
    _workloadChanged.notify_all();
}

/* One finished file for a worker. With none waiting, the worker sleeps until an answer brings some, the processing ends, or
 * `wait` has passed; it used to sleep a whole second whatever arrived meanwhile, so a burst of results found the workers asleep. */
bool ScanFile::TakeWorkload(Workload &workload, std::chrono::milliseconds wait) {
    std::unique_lock<std::mutex> lock(_lockWorkload);
    if (_workloads.empty()) {
        _workloadChanged.wait_for(lock, wait, [this]() { return !_workloads.empty() || _finished; });
    }
    if (_workloads.empty()) {
        return false;
    }
    workload = std::move(_workloads.back());
    _workloads.pop_back();
    return true;
}

/* FD-6260: see the declaration. It used to run from PullData's cancel branch, which a cancel reaches only when the flag flips
 * between the polling loop's own check and PullData's, so it practically never ran; the answer pending at a cancel was dropped. */
void ScanFile::TakePendingAnswer(const std::string &jobId) {
    if (!_pendingQuery.valid() || _pendingQueryJobId != jobId || _pendingQuery.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
        return;
    }
    try {
        /* Only the finished files: the rest of an answer (the in-progress set, whether Core has finished) belongs to the polling
         * thread, which is still running here, and the cancel flag ends the scan. */
        EnqueueFinished(json11::Json(_pendingQuery.get())["result"]["details"].object_items());
    } catch (const std::exception &e) {
        // The proxy dropped the query without answering (a broken promise): there is nothing to hand over, and the cancel goes on.
        alwaysLogAsInfo(std::string("[ScanFile::TakePendingAnswer] the pending scan status answer could not be read: ") + e.what(), 0, {});
    }
}

void ScanFile::PullData() {
    if (_session->IsCanceled()) {
        return;
    }
    if (WorkloadCount() > WORKLOAD_BACKLOG_LIMIT) {
        return;
    }

    json11::Json::object inprogress_snapshot;
    size_t finishedFiles = 0;
    bool promptsChanged = false;
    bool answered = false;
    const bool isQueried = DriveFSM::Instance().Request<void>("QueryScan", [this, &inprogress_snapshot, &finishedFiles, &promptsChanged, &answered]() {
        /* FD-6260: wait for the answer in slices. This runs inside DriveFSM::Request, where a request that changes the state
         * (CancelScan, DoneScan) waits for it to return while holding the FSM lock; waiting for ever on an MD Core that has
         * hung would hold them up for ever.
         *
         * The answer is NOT given up on and thrown away when the slice runs out: MD Core hands each finished file's result over
         * once and forgets the job after the last poll, so an answer nobody reads is a lost result or a scan that never
         * finishes. The query stays pending and the next poll waits for that same one instead of asking again, which also
         * keeps queries from piling up on a Core that is struggling. */
        const auto jobId = _session->JobId();
        if (_pendingQuery.valid() && _pendingQueryJobId != jobId) {
            // an earlier scan's query: that scan is over, so nobody wants its answer. It lands harmlessly whenever it comes.
            _pendingQuery = std::future<json11::Json::object>();
        }
        if (!_pendingQuery.valid()) {
            _pendingQuery = Oesis::QueryInfectionScanStatusByIdAsync(*_mdproxy, jobId);
            _pendingQueryJobId = jobId;
        }
        if (_pendingQuery.wait_for(QUERY_SCAN_TIMEOUT) != std::future_status::ready) {
            // Core has not answered yet: change nothing, so the in-progress list is not emptied and the scan is not declared finished
            alwaysLogAsInfo("[ScanFile::PullData] MD Core has not answered the scan status query yet, waiting for the same one", 0, {});
            return;
        }
        answered = true;
        ApplyStatus(_pendingQuery.get(), inprogress_snapshot, finishedFiles, promptsChanged);
    });

    /* FD-7674: signal the in-progress publisher thread; never call ParsingInprogressTask here.
     * GetFileResult is HTTP-per-row and blocked PullData from polling Core, which starved
     * completed files in details from reaching ParsingResult / QueryScan. */
    // A refused QueryScan, or one Core did not answer, read nothing: don't publish its empty snapshot or count it as news.
    const bool inprogressChanged = isQueried && answered && NotifyInprogressPublishIfChanged(inprogress_snapshot);
    if (promptsChanged) {
        _promptPublisher.Notify(); // FD-8951: a prompt came or went: shown now, not at the next heartbeat
    }

    /* Each poll is a Core round trip that a CancelScan/DoneScan has to wait for, so back off while Core has nothing new. */
    _pullInterval = NextPullInterval(_pullInterval, finishedFiles > 0 || inprogressChanged || promptsChanged, finishedFiles);
}

bool ScanFile::ShouldStartWorker() {
    return false;
}

void ScanFile::Process() {
    uint8_t i = 0;
    uint8_t THRESHOLD = 10;
    while (!(_finished || _session->IsCanceled()) || WorkloadCount() > 0) {
        Workload workload;
        if (TakeWorkload(workload, 1s)) {
            _session->ParsingResult(workload.first, workload.second);
        } else {
            i++;
            if (i == THRESHOLD) {
                alwaysLogAsInfo("[ScanFile::Process] waiting for file result, inprogress_tasks", 0, static_cast<double>(_inprogress_tasks.size()));
                i = 0;
            }
        }
        std::this_thread::yield();
    }
}

void ScanFile::InprogressTaskProcess() {
    while (!(_finished || _session->IsCanceled())) {
        bool heartbeatPublish = false;
        {
            std::unique_lock<std::mutex> lk(_inprogressPublishNotifyMutex);
            const bool signaled = _inprogressPublishCv.wait_for(lk, std::chrono::seconds(2), [this]() {
                return _inprogressPublishRequested || _finished || _session->IsCanceled();
            });
            heartbeatPublish = !signaled;
            _inprogressPublishRequested = false;
        }

        json11::Json::object inprogress_tasks;
        {
            std::lock_guard<std::mutex> lg(_inprogress_task_mutex);
            inprogress_tasks = _inprogress_tasks;
        }

        /* Heartbeat while files stay in progress; immediate publish when Core's set changes
         * (including the transition to empty). */
        const bool immediatePublish = !heartbeatPublish;
        if (!inprogress_tasks.empty() || immediatePublish) {
            _session->ParsingInprogressTask(inprogress_tasks);
        }
    }
}
