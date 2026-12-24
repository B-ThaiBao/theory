#include <precomp.h>

#include "FileScanJob.h"
#include "../../utils/ArchivePasswordRedaction.h"
#include "InRunResultCache.h"
#include "ScanWorkerCount.h"
#include "SkipByHashLookup.h"
#include "database.h"

void FileScanJob::StartJob() {
    //Spawn ThreadPool
    _tp = make_shared<TaskProcessor>();
    json11::Json curJob = *_jobDesc;
    /* FD-8418: see ScanWorkerCount.h for why the count is read from the top level of _jobDesc. */
    const auto thread_count = curJob["thread_count"].int_value();
    const int effective_threads = ScanWorkerCountFromTaskDescription(curJob);
    _tp->SetThreadCount(effective_threads);
    json11::Json::object threadInfo;
    threadInfo["requested"] = thread_count;
    threadInfo["effective"] = effective_threads;
    logWrite(LogLevel::info, 0, "[FileScanJob::StartJob] scan worker threads", threadInfo);
    _tp->SetMaxTaskCount(2000);

    //fileScanPool->AddFinishedCallback(StopClock);
    _tp->StartProcessing(_tp);

    //Spawn file System Worker
    _fsw = make_shared<FileSystemWorker>(_jobDesc);
    DatabaseManager::Instance().ResetFileMatchedCount();
    logWrite(LogLevel::error, 0, "[FileScanJob::StartJob] curJob", ArchivePasswordRedaction::Redacted(curJob));
    if (!curJob["workflow_id"].string_value().empty() && curJob["diff_scan_enable"].bool_value()) {
        logWrite(LogLevel::error, 0, "[FileScanJob::StartJob] start init db for diff scan", {});
        DatabaseManager::Instance().InitHashDb(curJob["workflow_id"].string_value());
    } else {
        /* FD-7411: DatabaseManager is a process-wide singleton and ~FileScanJob does not release
         * _hashDbLookup, so without this a job that skips InitHashDb keeps looking files up in the
         * PREVIOUS job's hash db and reports them as hash_lookup hits against a baseline it was
         * never given. Safe here: no task has been queued yet (StartFileScan is below). */
        logWrite(LogLevel::info, 0, "[FileScanJob::StartJob] no diff scan baseline for this job, releasing hash db", {});
        DatabaseManager::Instance().ReleaseHashDb();
    }

    /* FD-5532: snapshot the operator's Skip by Hash list, so the per-file check is an in-memory
     * probe rather than a database query. Unconditional: like DatabaseManager this is a
     * process-wide singleton, so a job that skipped the load would keep matching against the
     * PREVIOUS job's list -- the bug FD-7411 fixed for the diff-scan baseline -- and an empty path
     * publishes an empty snapshot, which is the ReleaseHashDb equivalent. Safe here for the same
     * reason: no task is queued until StartFileScan below. */
    SkipByHashLookup::Instance().Load(curJob["skip_by_hash_db_path"].string_value());

    /* FD-8503: the in-run verdict cache is per job for the same reason as the two singletons
     * above -- a verdict must never outlive the engine definitions that produced it. On unless the
     * caller says otherwise: the A/B switch MDD sends from /data/configuration, or a budget of 0,
     * which MDD sends for machines of 16 GB and below (see its InRunResultCacheBudget). */
    InRunResultCache::Instance().Reset(InRunResultCache::SwitchFromTask(curJob), InRunResultCache::BudgetFromTask(curJob));
    json11::Json::object cacheInfo;
    cacheInfo["enabled"] = InRunResultCache::Instance().Enabled();
    cacheInfo["budget_mb"] = static_cast<int>(InRunResultCache::Instance().BudgetBytes() >> 20);
    logWrite(LogLevel::info, 0, "[FileScanJob::StartJob] in-run result cache", cacheInfo);

    FileSystemWorker::StartFileScan(_fsw, _tp, GetErrors());
}

shared_ptr<FileSystemWorker> FileScanJob::GetFileSystemWorker() {
    return _fsw;
}
