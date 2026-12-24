#include <precomp.h>

#include "../../utils/Utils.h"
#include "FileResultQuery.h"
#include "TaskProcessor.h"
#include <chrono>

void AllowThisThread(bool b);

TaskProcessor::TaskProcessor() {
    _allStop = false;
    _maxBytes = 20 * 1024 * 1024;
    _finishedBytes = 0;
    _storageCheckedAtMs = 0;
    _storageFull = false;
    SetMaxTaskCount(250);
    SetThreadCount(0);
    _threadCount = 0;
    _processCount = 0;
    _schedulingDone = false;
}

TaskProcessor::TaskProcessor(size_t threads) :
        TaskProcessor() {
    SetThreadCount(threads);
}

TaskProcessor::~TaskProcessor() {
    _allStop = true;
    _threadCount = 0;
    SetThreadCount(0);
    _schedulingDone = true;
}

void TaskProcessor::StartProcessing(std::shared_ptr<TaskProcessor> This) {
    std::thread(&TaskProcessor::MainThreadProcessor, This).detach(); //There is always a single main processing thread per pool
}

void TaskProcessor::SetMaxTaskCount(size_t maxTasks) {
    _maxTaskCount = maxTasks;
}

/*static*/ void TaskProcessor::ThreadProcessor(std::shared_ptr<TaskProcessor> This) {
    This->ThreadProcessorImpl();
}

void TaskProcessor::ThreadProcessorImpl() {
    AllowThisThread(true);

    while (true) {
        shared_ptr<Task> task;

        //I dont like these allstops, but need a way to spin down detached threads if spawning object was destructed, rethink this - FDye
        if (_allStop) {
            AllowThisThread(false);
            return;
        }

        /* /os Use% > 90% -> return true */
        WaitForResultSlot();

        /* FD-8541: while MDD restarts an engine, the next file waits here rather than reach MD
         * Core without that engine's verdict. The pause is a lease, and a stop opens it. */
        if (!_submissionGate.WaitOpen(_allStop)) {
            AllowThisThread(false);
            return;
        }

        {
            std::lock_guard<std::mutex> lock(_taskMutex);
            if (_taskQueue.empty()) {
                DecrementThreadCount();
                AllowThisThread(false);
                return;
            }

            task = _taskQueue.front();
            _taskQueue.pop();
        }

        if (_allStop) {
            AllowThisThread(false);
            return;
        }

        {
            std::lock_guard<std::mutex> lg(_inprogressTaskMutex);
            _inprogressTasks.push_back(task);
        }

        int result = task->ProcessTask(task);

        {
            std::lock_guard<std::mutex> lg(_inprogressTaskMutex);
            _inprogressTasks.remove(task);
        }

        {
            if (_allStop) {
                AllowThisThread(false);
                return;
            }

            // FD-7411: serialize OUTSIDE the lock. _finishedTaskMutex is the
            // throat of the pipeline (every worker pushes through it and
            // PullScanResults drains through it), so it must only ever be held
            // for O(1) work.
            const int64_t resultBytes = static_cast<int64_t>(task->GetTaskResults()->dump().size());

            std::lock_guard<std::mutex> lock(_finishedTaskMutex);
            _finishedTasks.push_back(task);
            _finishedBytes += resultBytes;
        }
    }
}

void TaskProcessor::TriggerFinishedCallbacks() {
    for (auto call : _finishedCallbacks)
        call();
}

void TaskProcessor::AddFinishedCallback(void (*func)()) {
    _finishedCallbacks.push_back(func);
}

void TaskProcessor::ClearFinishedCallbacks() {
    _finishedCallbacks.clear();
}

/*static*/ void TaskProcessor::MainThreadProcessor(std::shared_ptr<TaskProcessor> This) {
    This->MainThreadProcessorImpl(This);
}

void TaskProcessor::MainThreadProcessorImpl(std::shared_ptr<TaskProcessor> This) {
    while (true) {
        if (_allStop)
            return;

        bool taskEmpty = false;

        //Make sure we have released queueMutex
        {
            std::lock_guard<std::mutex> lock(_taskMutex);
            taskEmpty = _taskQueue.empty();
        }

        if (taskEmpty && _threadCount == 0) {
            MainWait();
        }

        {
            if (!taskEmpty && _threadCount < _maxThreadCount) {
                std::thread(&TaskProcessor::ThreadProcessor, This).detach();
                IncrementThreadCount();
            } else
                MainWait();
        }
    }
}

void TaskProcessor::SetThreadCount(size_t threads) {
    std::lock_guard<std::mutex> lock(_mainThreadMutex);
    _maxThreadCount = threads;
    _mainThreadNotify.notify_one();
}

void TaskProcessor::IncrementThreadCount() {
    std::lock_guard<std::mutex> lock(_mainThreadMutex);
    _threadCount++;
    _mainThreadNotify.notify_one();
}

void TaskProcessor::DecrementThreadCount() {
    std::lock_guard<std::mutex> lock(_mainThreadMutex);
    _threadCount--;
    _mainThreadNotify.notify_one();
}

void TaskProcessor::Schedule(shared_ptr<Task> task) {
    {
        std::lock_guard<std::mutex> lockQ(_taskMutex);
        _taskQueue.push(task);
        _mainThreadNotify.notify_one();
    }
}

bool TaskProcessor::ResultSlotsFull() {
    // FD-7411: this used to walk _finishedTasks under _finishedTaskMutex and
    // call dump() on every pending result just to measure its length. Every
    // worker thread runs this before EVERY task (ThreadProcessorImpl) and the
    // scheduling thread runs it for every file (ScheduleSlotAvailable), so on a
    // diff scan - where a task is ~1ms of work instead of a round trip to MD
    // Core, and the backlog therefore never drains to empty - it cost ~3.4s of
    // mutex-held time per second of wall clock and collapsed the effective
    // concurrency of the 10-worker pool to ~1. Measured 348 files/s with 88%
    // idle CPU and both disks under 30% utilised.
    //
    // The byte total is now maintained incrementally by the push in
    // ThreadProcessorImpl and the drain in PullScanResults, so the check is a
    // single relaxed atomic load and takes no lock at all. It is exact, not an
    // approximation: PullScanResults always clears the whole vector.
    //
    // Dropping the old 500ms result cache also removes a data race - `cacheRet`
    // and `cacheTimer` were function-local statics shared by every worker
    // thread with no synchronisation.
    return _finishedBytes.load(std::memory_order_relaxed) >= _maxBytes;
}

bool TaskProcessor::StorageFull() {
    // FD-7411: storage_check() is a statvfs("/os") syscall and it used to run
    // once per task on every worker thread. /os is the read-only squashfs, so
    // its usage cannot change from under us during a scan; refreshing it once a
    // second is far more often than it can meaningfully move.
    //
    // Deliberately racy: if two workers both decide the cache is stale they each
    // run one statvfs and store the same answer. The only cost is a duplicate
    // syscall, never a wrong result.
    constexpr int64_t kRefreshIntervalMs = 1000;

    const int64_t nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
                                  .count();

    if (nowMs - _storageCheckedAtMs.load(std::memory_order_relaxed) >= kRefreshIntervalMs) {
        _storageCheckedAtMs.store(nowMs, std::memory_order_relaxed);
        _storageFull.store(storage_check(), std::memory_order_relaxed);
    }

    return _storageFull.load(std::memory_order_relaxed);
}

void TaskProcessor::WaitForResultSlot() {
    // FD-7411: this replaces
    //     while (storage_check() || ResultSlotsFull())
    //         std::this_thread::sleep_for(100us);
    // in ThreadProcessorImpl, which every worker ran before EVERY task. Two
    // problems: it re-tested both conditions per task (one of them a syscall,
    // the other O(n) before the previous commit), and when it did have to wait
    // nothing woke it - it polled, so a drained backlog was noticed late.
    //
    // Fast path takes no lock at all: both predicates are now O(1).
    if (!ResultSlotsFull() && !StorageFull())
        return;

    std::unique_lock<std::mutex> lock(_resultSlotMutex);
    while (!_allStop && (ResultSlotsFull() || StorageFull())) {
        // Woken by PullScanResults() the moment the backlog is drained. The
        // timeout is only a safety net: nothing signals a change in /os usage,
        // and it also bounds the wait if a notify is ever missed.
        _resultSlotFreed.wait_for(lock, std::chrono::milliseconds(50));
    }
}

bool TaskProcessor::ScheduleSlotAvailable() {
    auto taskCount = _taskQueue.size() + _finishedTasks.size();

    if (taskCount <= 0)
        return true;

    if (ResultSlotsFull())
        return false;
    return (taskCount < _maxTaskCount);
}

void TaskProcessor::MainWait() {
    static int cnt = 1;
    std::unique_lock<std::mutex> lock(_mainThreadMutex);
    _mainThreadNotify.wait_for(lock, std::chrono::microseconds(100));
    cnt++;
    if (cnt == 30000) { /* each 3 seconds */
        cnt = 1;
        {
            auto requestUrl = "http://localhost:8008/version";
            headers_t requestHeaders;
            std::istream emptyStream(nullptr);
            stringstream responseBody;
            httpRequest req = { "GET", requestUrl, emptyStream, requestHeaders, responseBody };
            string response;
            req.totalTimeoutSec = 2;
            CurlLib::getInstance()->Request(req);
            response = responseBody.str();
            if (req.errorCode == 7) {
                //json11::Json::object tmp_log{{"response", response}, {"ur", requestUrl}, {"error", req.error}, {"http_code", static_cast<int>(req.respCode)}, {"curl_code", static_cast<int>(req.errorCode)}};
                //logWrite(LogLevel::error, 0, "[ScheduleSlotAvailable]", tmp_log);
                auto err = CurlRetry::ShouldReportError(CurlRetry::CallOrigin::sendFileLocal, req, response);
                {
                    auto &promises = WebHooksServer::_resultsPromises.lock();
                    // Iterate through the map and resolve promises
                    for (auto it = promises.begin(); it != promises.end();) {
                        logWrite(LogLevel::error, 0, "[TaskProcessor::MainWait] clear promise", {});
                        it->second.set_value(*err); // Set the promise value
                        it = promises.erase(it); // Erase the current element safely and move to the next
                    }
                    WebHooksServer::_resultsPromises.unlock();
                }
            }
        }
    }
}

void TaskProcessor::WorkerWait() {
    std::unique_lock<std::mutex> lock(_allStopConditionMutex);
    _allStopCondition.wait_for(lock, std::chrono::microseconds(100));
}

void TaskProcessor::StopProcessing() {
    std::lock_guard<std::mutex> lock(_allStopConditionMutex);
    _allStop = true;
    _mainThreadNotify.notify_one();
    _allStopCondition.notify_all();
    // FD-7411: WaitForResultSlot() also checks _allStop, so release it here
    // rather than making shutdown wait out its timeout.
    _resultSlotFreed.notify_all();
    // FD-8541: a paused job stops at once too, not when its pause lease runs out.
    _submissionGate.Release();
}

// Clears each pull
void TaskProcessor::PullScanResults(std::vector<shared_ptr<Task>> &results, bool &taskProcessorFinished) {
    {
        std::lock_guard<std::mutex> lock(_finishedTaskMutex);
        taskProcessorFinished = false;

        if (_schedulingDone && _threadCount == 0 && _taskQueue.empty()) {
            TriggerFinishedCallbacks();
            taskProcessorFinished = true;
        }

        results = _finishedTasks;
        _finishedTasks.clear();
        // FD-7411: the whole vector is always drained, so the running byte total
        // resets to zero rather than needing per-task bookkeeping.
        _finishedBytes.store(0, std::memory_order_relaxed);
    }

    // FD-7411: the backlog just went to zero, so release anything parked in
    // WaitForResultSlot(). Taking _resultSlotMutex for nothing closes the
    // lost-wakeup window between a waiter's predicate test and its wait().
    {
        std::lock_guard<std::mutex> lock(_resultSlotMutex);
    }
    _resultSlotFreed.notify_all();
}

void TaskProcessor::GetInprogressTasks(std::list<shared_ptr<Task>> &inprogressTasks) {
    std::lock_guard<std::mutex> lock(_inprogressTaskMutex);
    inprogressTasks = _inprogressTasks;
}

void TaskProcessor::GetArrEmptyPaths(vector<std::wstring> &arremptypaths) {
    arremptypaths = _arrEmptyPaths;
    _arrEmptyPaths.clear();
}

#if !defined(NO_USE_DRIVER_DIRECT) && defined(_WIN32)

// for now we are using the minifilter driver directly
// once we use oesis mem buffer etc this can be removed

#include <Windows.h>

#include "../../fv-win-driver/src/LibWamfApi/WamfImpl.h"

extern "C" HRESULT __stdcall wamfCreate(IWamf **wamf);

void AllowThisThread(bool b) {
    static std::mutex m; // multithreaded protected singleton
    static IWamf *wamf = nullptr;

    std::lock_guard<std::mutex> l(m);

    if (wamf == nullptr) {
        HRESULT result = wamfCreate(&wamf);

        if (FAILED(result)) // can fail when ran unelevated
            return;
    }

    *wamf; // should never happen if made this far so intentionally generate dump if nullptr

    wamf->allowThisThread(b);
}

#else
void AllowThisThread(bool) {}
#endif
