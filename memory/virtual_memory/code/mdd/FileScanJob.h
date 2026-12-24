#pragma once
#include "FileSystemWorker.h"
#include "InRunResultCache.h"
#include "Job.h"
#include "database.h"

class FileScanJob : public Job {
public:
    FileScanJob(const FileScanJob &) = delete;
    FileScanJob &operator=(const FileScanJob &) = delete;
    FileScanJob(shared_ptr<json11::Json> inJobDesc, std::string inJobId) :
            Job(inJobDesc, inJobId){};
    ~FileScanJob() {
        logWrite(LogLevel::info, 0, "[~FileScanJob] DatabaseManager::Instance().GetFileMatchedCount()", DatabaseManager::Instance().GetFileMatchedCount());
        auto &cache = InRunResultCache::Instance();
        json11::Json::object cacheInfo;
        cacheInfo["stored"] = static_cast<int>(cache.Size());
        cacheInfo["hits"] = static_cast<int>(cache.Hits());
        cacheInfo["payload_mb"] = static_cast<int>(cache.PayloadBytes() >> 20);
        cacheInfo["budget_mb"] = static_cast<int>(cache.BudgetBytes() >> 20);
        cacheInfo["rejected_by_budget"] = static_cast<int>(cache.RejectedByBudget());
        logWrite(LogLevel::info, 0, "[~FileScanJob] in-run result cache", cacheInfo);
        cache.Release();
        if (_tp)
            _tp->StopProcessing();

        if (_fsw)
            _fsw->StopProcessing();
        logWrite(LogLevel::info, 0, "[~FileScanJob] DatabaseManager::Instance().ReleaseHashDb() after stop processing", {});
        //DatabaseManager::Instance().ReleaseHashDb();
    };

    virtual void StartJob() override;

    shared_ptr<FileSystemWorker> GetFileSystemWorker();

protected:
    shared_ptr<FileSystemWorker> _fsw;
};
