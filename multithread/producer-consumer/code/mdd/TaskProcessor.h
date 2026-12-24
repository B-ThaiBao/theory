#pragma once

#include "ArchivePasswordPrompts.h"
#include "SubmissionGate.h"
#include "Task.h"
#include "WakeSignal.h"

class TaskProcessor {
public:
    TaskProcessor(const TaskProcessor &) = delete;
    TaskProcessor &operator=(const TaskProcessor &) = delete;
    TaskProcessor();
    TaskProcessor(size_t threads);
    ~TaskProcessor();

    virtual void StartProcessing(std::shared_ptr<TaskProcessor> This);
    void SetThreadCount(size_t threads);

    void SetMaxTaskCount(size_t maxTasks);
    bool ScheduleSlotAvailable();
    /* Blocks the thread that queues files until ScheduleSlotAvailable(), and returns true; false as soon as `stop` is
     * set. It is woken when a worker takes a file from the queue and when the finished files are pulled, which are the
     * two things that free a slot. It used to look once a second, so a job whose files are cheap had its workers idle
     * for most of every second: about 2,000 files a second whatever the machine. */
    bool WaitForScheduleSlot(const std::atomic<bool> &stop);
    bool ResultSlotsFull();
    void Schedule(shared_ptr<Task> task);

    void MainWait();
    void WorkerWait();

    // FD-7411: block a worker only while the result backlog is over _maxBytes or
    // /os is nearly full, and wake it as soon as PullScanResults drains, instead
    // of re-testing both conditions in a 100us sleep loop.
    void WaitForResultSlot();
    // storage_check() with a short cache - see the definition.
    bool StorageFull();

    int ProcessTask(shared_ptr<Task>) { return 0; };

    static void MainThreadProcessor(std::shared_ptr<TaskProcessor> This);
    void MainThreadProcessorImpl(std::shared_ptr<TaskProcessor> This);
    static void ThreadProcessor(std::shared_ptr<TaskProcessor> This);
    void ThreadProcessorImpl();

    void StopProcessing();

    void AddFinishedCallback(void (*func)());
    void ClearFinishedCallbacks();
    void TriggerFinishedCallbacks();
    void IncrementThreadCount();
    void DecrementThreadCount();
    void PullScanResults(std::vector<shared_ptr<Task>> &results, bool &taskProcessorFinished);
    void GetInprogressTasks(std::list<shared_ptr<Task>> &inprogressTasks);
    void SchedulingDone() { _schedulingDone = true; }
    void AddEmptyPath(std::wstring path) { _arrEmptyPaths.push_back(path); }
    void GetArrEmptyPaths(vector<std::wstring> &arremptypaths);

    uint32_t GetProcessCount() { return _processCount; }

    /* FD-8541: hold back files not yet sent to MD Core (queued tasks wait; tasks already being
     * processed carry on) until ResumeSubmissions() or `lease` from now. See SubmissionGate. */
    void PauseSubmissions(std::chrono::milliseconds lease) { _submissionGate.Pause(lease); }
    void ResumeSubmissions() { _submissionGate.Resume(); }
    bool SubmissionsPaused() const { return _submissionGate.Paused(); }

    /* FD-8951: the files that wait for the operator's archive password (ArchivePasswordPrompts::Pending). */
    json11::Json::array ArchivePasswordRequests() const { return _archivePasswordPrompts.Pending(); }
    /* FD-8951: the operator's answer to the prompt `requestId`: Open scans that file again with `archivepwd` (as sent
     * to MD Core; with `remember`, used for the job's other encrypted archives once it opened this one), Skip finishes it
     * as skipped, Skip all finishes every waiting one and every later one so. False when the prompt is not waiting for an
     * answer. */
    bool AnswerArchivePassword(const std::string &requestId, archive_password_prompt::Action action, const std::string &archivepwd,
            bool remember = false);

protected:
    int64_t _maxBytes;
    // FD-7411: running size of the results held in _finishedTasks. Maintained
    // incrementally (added on push, zeroed when PullScanResults drains the
    // vector) so ResultSlotsFull() is an atomic load instead of an O(n) pass
    // that re-serialized every pending result to JSON. See ResultSlotsFull().
    std::atomic<int64_t> _finishedBytes;
    // FD-7411: signalled by PullScanResults when the backlog is drained, so a
    // worker parked in WaitForResultSlot() resumes immediately instead of on the
    // next poll tick.
    std::mutex _resultSlotMutex;
    std::condition_variable _resultSlotFreed;
    // Signalled whenever a schedule slot may have been freed. See WaitForScheduleSlot().
    WakeSignal _scheduleSlotFreed;
    // FD-7411: cached result of storage_check(). It is a statvfs("/os") syscall
    // that used to run once per task per worker.
    std::atomic<int64_t> _storageCheckedAtMs;
    std::atomic_bool _storageFull;
    std::vector<std::thread> _workers;
    std::queue<shared_ptr<Task>> _taskQueue;
    std::vector<shared_ptr<Task>> _finishedTasks;
    std::mutex _taskMutex;
    std::mutex _finishedTaskMutex;
    std::mutex _mainThreadMutex;
    std::condition_variable _mainThreadNotify;
    std::mutex _allStopConditionMutex;
    std::condition_variable _allStopCondition;
    std::atomic_bool _allStop;
    std::atomic_bool _schedulingDone;
    std::atomic<uint32_t> _threadCount;
    std::atomic<uint32_t> _maxThreadCount;
    std::atomic<uint32_t> _maxTaskCount;
    std::atomic<uint32_t> _processCount;
    vector<void (*)()> _finishedCallbacks;
    vector<std::wstring> _arrEmptyPaths;

    std::list<shared_ptr<Task>> _inprogressTasks;
    std::mutex _inprogressTaskMutex;

    SubmissionGate _submissionGate;

    // FD-8951: a finished task, into the results the next PullScanResults hands over. Under _finishedTaskMutex.
    void AddFinishedLocked(const shared_ptr<Task> &task);
    // FD-8951: `task` is an encrypted archive the operator skipped. Under _finishedTaskMutex.
    void FinishSkippedArchiveLocked(const shared_ptr<Task> &task);
    // FD-8951: a new scan of a parked archive with `archivepwd` (the operator's, or the remembered one), for `prompt`.
    void ScheduleArchiveRetryLocked(const shared_ptr<Task> &task, const std::string &archivepwd, std::uint64_t prompt);
    ArchivePasswordPrompts<shared_ptr<Task>> _archivePasswordPrompts;
};
