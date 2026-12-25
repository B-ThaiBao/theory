#pragma once

#include "../FSM/DriveFSM.h"
#include "../spin_lock.h"
#include "../utils/worker/Worker.h"
#include "transfer_file_v2.h"

#include <algorithm>
#include <condition_variable>
#include <mutex>

using namespace RestorationFiles;

namespace TransferFiles {
    typedef std::function<bool(Path)> Worker;
    class FileProcess {
    protected:
        SrcStorage* _source;
        Worker _worker;

    public:
        FileProcess(SrcStorage* source, Worker worker) :
            _source{ source },
            _worker(worker) {}

        ~FileProcess() {
            delete _source;
        }

        bool IsDone() const { return _source->IsDone(); }

        virtual bool Process() {
            auto path = GetFile();
            if(!path.empty()) {
                return _worker(path);
            }
            return false;
        }

        virtual Path GetFile() { return _source->Next(); }
    };

    typedef bool (*Condition)();
    class FileProcessFork : private FileProcess {
        SpinLock _lock;
        std::atomic_bool _called;

    public:
        FileProcessFork(SrcStorage* source, Worker worker) :
            FileProcess(source, worker),
            _lock{},
            _called{false} {}

        virtual bool IsDone() {
            return FileProcess::IsDone();
        }

        virtual bool Process() override {
            return FileProcess::Process();
        }

        virtual Path GetFile() override {
            _lock.lock();
            auto path = FileProcess::GetFile();
            _lock.unlock();
            return path;
        }

        FileProcessFork* Fork() {
            _lock.lock();
            auto source = _source->Fragment();
            _lock.unlock();
            if(source)
                return new FileProcessFork(source, _worker);

            return nullptr;
        }

        void MarkCalled() { _called.store(true, std::memory_order_release); }
        bool IsCalled(){ return _called.load(std::memory_order_acquire); }
    };

    typedef std::list<std::shared_ptr<FileProcessFork>> Forks;

    template <typename T>
    class ProcessFork : public TransferProcess {
        std::atomic_int _thread_cnt;
        /* Fork threads still inside ExecuteProcess; Process() may return only once it is 0. */
        int _running_threads = 0;
        std::mutex _running_threads_mutex;
        std::condition_variable _running_threads_cv;

    protected:
        std::weak_ptr<T> _host;
        Forks _forks;
        mutable SpinLock _lock;

    public:
        ProcessFork(std::weak_ptr<T> host) :
            _host(host),
            _forks{},
            _thread_cnt{0} {}

        virtual ~ProcessFork() {
            if(!_host.expired())
                _host.reset();
            _forks.clear();
        }

        virtual bool IsDone() const override {
            if(_lock.try_lock()) {
                auto ret = _forks.empty();
                _lock.unlock();
                return ret;
            }

            return false;
        }

        virtual bool Process() override {
            Fork();
            WaitForForks();
            return true;
        }

        virtual void Cancel() override {
            if(!_host.expired())
                _host.reset();
        }

    protected:
        /* Returns once no fork thread runs and no fork is left; woken by the last thread on its way out.
         * Never holds _running_threads_mutex while taking _lock: Fork() takes them in that order. */
        void WaitForForks() {
            for (;;) {
                {
                    std::unique_lock lock(_running_threads_mutex);
                    _running_threads_cv.wait(lock, [this]() { return 0 == _running_threads; });
                }
                if (!HasForks()) {
                    return;
                }
                // Forks no thread picked up (their Fork() lost the try_lock): start them, or retry in 1 s.
                Fork();
                std::unique_lock lock(_running_threads_mutex);
                if (0 == _running_threads) {
                    _running_threads_cv.wait_for(lock, 1s);
                }
            }
        }

        /* Blocking, unlike IsDone(): only called when no fork thread runs, so _lock is held briefly at most. */
        bool HasForks() const {
            _lock.lock();
            const bool hasForks = !_forks.empty();
            _lock.unlock();
            return hasForks;
        }

        void StartForkThread(std::shared_ptr<FileProcessFork> process) {
            _thread_cnt++;
            {
                std::lock_guard lock(_running_threads_mutex);
                _running_threads++;
            }
            process->MarkCalled();
            std::thread(std::bind(&ProcessFork::ExecuteProcess, this, process)).detach();
        }

        virtual void Fork() {
            if(!_lock.try_lock())
                return;
            // Instance process here
            while(Condition()) {
                auto is_forked = false;
                for(auto forkable : _forks) {
                    if(!forkable->IsCalled()){
                        StartForkThread(forkable);
                    }
                    auto process = std::shared_ptr<FileProcessFork>(forkable->Fork());
                    if(process) {
                        _forks.push_back(process);
                        StartForkThread(process);
                        is_forked = true;
                        break;
                    }
                }

                if(!is_forked)
                    break;
            }

            _lock.unlock();
        }

        void ExecuteProcess(std::shared_ptr<FileProcessFork> process) {
            ExecuteFork(process);
            RemoveProcess(process);
            _thread_cnt--;
            Fork();
            // The thread's last touch of `this`: notified under the lock, so WaitForForks() cannot
            // return, and the owner free us, before this thread is done with us.
            std::lock_guard lock(_running_threads_mutex);
            _running_threads--;
            _running_threads_cv.notify_all();
        }

        virtual bool ExecuteFork(std::shared_ptr<FileProcessFork> process) = 0;

        virtual bool Condition() {
            //return _forks.size() < 5;
            return _thread_cnt < 5;
        }
        std::shared_ptr<T> Get() { return _host.lock(); }
        void RemoveProcess(std::shared_ptr<FileProcessFork> process) {
            _lock.lock();
            _forks.remove(process);
            _lock.unlock();
        }
    };

    class TransferProcessFork : public ProcessFork<TransferLocalFileV2> {
        std::atomic_bool _isCancelled;
        std::atomic_bool _post_process_infected;

    public:
        TransferProcessFork(std::weak_ptr<TransferLocalFileV2> transfer) :
            _isCancelled(false),
            _post_process_infected{false},
            ProcessFork<TransferLocalFileV2>(transfer) {
            auto transPtr = Get();

            std::shared_ptr<TransferFiles::FileProcessFork> process;
            if(transPtr->_file_type == "clean") {
                std::thread([this]() {
                    CountCleanFiles();
                }).detach();
                process = std::make_shared<FileProcessFork>(
                    new BundleSrc(transPtr->GetPaths()),
                    std::bind(&TransferLocalFileV2::CleanFileWorker, transPtr, std::placeholders::_1));
            } else { // Infected file will get src file from DB
                auto infectedSrc = new InfectedSrcStorage(transPtr->GetPaths(), transPtr->_file_type, transPtr->_scanUUID);
                transPtr->_notif->UpdateTotalFile(infectedSrc->GetTotalFiles());
                process = std::make_shared<FileProcessFork>(infectedSrc,
                                                            std::bind(&TransferLocalFileV2::InfectedFileWorker, transPtr, std::placeholders::_1));
            }

            if(process) {
                _forks.push_back(process);
                //std::thread(std::bind(&TransferProcessFork::ExecuteProcess, this, process)).detach();
            }
        }

        ~TransferProcessFork() = default;

        bool IsPostProcessDone () const override {
            if (auto transPtr = _host.lock()){
                if (transPtr->_file_type != "clean"){
                    return _post_process_infected;
                }
            }

            return true;
        }

        virtual bool Process() override {
            //auto start = high_resolution_clock::now();
            Fork();
            WaitForForks();
            //auto stop = high_resolution_clock::now();
            //auto duration = duration_cast<milliseconds>(stop - start);
            //alwaysLogAsInfo(simple_format("+++++++++++zip duration: % ms", std::to_string(duration.count())), 0, {});

            if(auto transPtr = Get()) {
                if(transPtr->_file_type != "clean") {
                    // Processing the failed to zipfiles:
                    std::string err;
                    auto ret = transPtr->TransferZipInfected(err);
                    if (transPtr->_transOptions.isDeleted && ret) {
                        std::string err;
                        if (!transPtr->RemountSelectedVolumes(false, err)) {
                            transPtr->_notif->SetErrorMessage(err);
                            return true;
                        }
                    }
                    auto start = high_resolution_clock::now();
                    PostProcessingInfectedFiles(transPtr->_infectedFileHandling->GetProcessedFiles(), err);
                    auto stop = high_resolution_clock::now();
                    auto duration = duration_cast<milliseconds>(stop - start);
                    alwaysLogAsInfo(simple_format("+++++++++++PostProcessingInfectedFiles duration: % ms", std::to_string(duration.count())), 0, {});
                }
            }
            // Waiting for cancelling process
            if(_isCancelled) {
                return false;
            }
            return true;
        }

        void Cancel() override {
            // Cancelling is taking more time now due to copying interruption and restoration deleted files, need to sync with other threads
            _isCancelled = true;
            auto transPtr = Get();
            transPtr->CancelQuestions(); // FD-8900: a question still open to the operator gives up
            if(transPtr->_transOptions.isDeleted) {
                // Construct like a restore phase
                auto message = transPtr->_notif->GetMessageInstance();
                message.inPayload["zip_files"] = transPtr->_infectedFileHandling->GetDeletedFiles();
                // Cancel copy here
                ProcessFork<TransferLocalFileV2>::Cancel();
                // RestorationObserver::Instance().ConstructRestorationInstance(message);
                // auto restorePtr = RestorationObserver::Instance().RestorationIns();
                // auto process_ptr = restorePtr->GetProcessImpl();
                // if (process_ptr->Process()) {
                //     //Delete postaction ID in report
                //     PostActionDatabase::Instance().DeletePostActionId(PostActionDatabase::Instance().GetUuid());
                // }
            } else {
                ProcessFork<TransferLocalFileV2>::Cancel();
            }
        }

    protected:
        bool ExecuteFork(std::shared_ptr<FileProcessFork> process) override {
            while(auto transPtr = Get() && !process->IsDone()) {
                if(!DriveFSM::Instance().Request<void>(eProcess, [&process]() {
                       process->Process();
                   })) {
                    // Refused, e.g. while the transfer is paused: retry as soon as the FSM changes state.
                    DriveFSM::Instance().WaitForStateChange(1s);
                }
            }

            return true;
        }

        bool Condition() override {
            return _forks.size() < 5;
        }

    private:
        void PostProcessingInfectedFiles(std::map<Path, std::string> files, const std::string& err) {
            boost::asio::thread_pool worker(10);
            // Break this into file unit to make it interruptable
            for(const auto& [key, value] : files) {
                auto func = [this, &key, &value, &err](){
                    auto transPtr = Get();
                    if (!transPtr || _isCancelled){
                        return;
                    }
                    while (auto transPtr = Get()){
                        // Put it in while loop to support pause
                        if (!DriveFSM::Instance().Request<void>(eProcess, [&transPtr, &key, &value, &err ](){
                                                                    transPtr->ProcessUploadedInfectedFile(key, value.empty() ? err : value); // prioritise first error -> transfer zip err
                                                                })){
                            DriveFSM::Instance().WaitForStateChange(1s);
                        }
                        else{
                            break;
                        }
                    }
                };
                boost::asio::post(worker, func);
            }
            worker.join();
            auto p7 = high_resolution_clock::now();
            if(Get()){
                PostActionDatabase::Instance().InsertFilesWithState(PostActionDatabase::Instance().GetUuid(), Get()->GetFiles());
                PostActionDatabase::Instance().UpdateFileCount(PostActionDatabase::Instance().GetUuid(), Get()->_type);
            }

            auto p8 = high_resolution_clock::now();
            {
                auto duration = duration_cast<microseconds>(p8 - p7);
                alwaysLogAsInfo(simple_format("insert file duration: % microseconds", std::to_string(duration.count())), 0, {});
            }
            _post_process_infected = true;
        }
        void CountCleanFiles(){
            auto start = high_resolution_clock::now();
            int clean_file_total = 0;
            std::mutex m_clean_file_total;
            boost::asio::thread_pool local_worker(3);
            auto transPtr = Get();
            if (transPtr){
                auto all_paths = ReportManager::Instance().CurrentReport()->GetAllCleanFilePaths(transPtr->_scanUUID).object_items();
                for (auto p : transPtr->GetPaths()){
                    auto func = [&clean_file_total, &m_clean_file_total, &all_paths ,p](){
                        auto file_path_hash = std::to_string(std::hash<std::string>{}(p));
                        if (all_paths.find(file_path_hash) != all_paths.end()){
                            std::lock_guard<std::mutex> lg(m_clean_file_total);
                            clean_file_total++;
                        }
                    };
                    boost::asio::post(local_worker, func);
                }
                local_worker.join();
                transPtr->_notif->UpdateTotalFile(clean_file_total);
            }
            auto stop = high_resolution_clock::now();
            auto duration = duration_cast<milliseconds>(stop - start);
            json11::Json::object tmp{{"clean_file_total", std::to_string(clean_file_total)}};
            alwaysLogAsInfo(simple_format("[CountCleanFiles] duration: % milliseconds", std::to_string(duration.count())), 0, tmp);
            return;
            boost::asio::thread_pool worker(3);
            if (auto transPtr = Get()){
                for (auto p : transPtr->GetPaths()){
                    if (IsRegFile(p)){
                        transPtr->_notif->UpdateTotalFile(1);
                    }
                    else if (IsDir(p)){
                        for (auto& iter : fs::recursive_directory_iterator(p)){
                            std::string path = iter.path().string();
                            if (IsRegFile(path)){
                                auto func = [&transPtr, path](){
                                    if (transPtr->_classify->IsIncluded(path, transPtr->_file_type)){
                                        transPtr->_notif->UpdateTotalFile(1);
                                    }
                                };
                                boost::asio::post(worker, func);
                            }
                        }
                    }
                }
                worker.join();
            }
        }
    };


    // class SimpleTransferProcess : public TransferProcess {
    //     std::weak_ptr<TransferLocalFileV2> _transfer;
    //     WorkerPool _processor_worker = WorkerPool(10);
    //     std::once_flag _cancelFlag;

    // public:
    //     SimpleTransferProcess(std::weak_ptr<TransferLocalFileV2> transfer) :
    //         _transfer(transfer) {
    //         if(auto transPtr = transfer.lock()) {
    //             for(auto p : transPtr->GetPaths()) {
    //                 UseBoostAsio(p);
    //             }
    //         } else
    //             throw "pointer is expired";
    //     }

    //     bool Process() override {
    //         _processor_worker.Wait();
    //         if(auto transPtr = _transfer.lock()) {
    //             if(transPtr->_file_type != "clean") {
    //                 //     std::string err;
    //                 //     if(transPtr->TransferZipInfected()) {
    //                 //         transPtr->RemountSelectedVolumes(false);
    //                 //     }
    //                 // }
    //             }
    //             return true;
    //         }
    //     }

    //     bool IsDone() const override {
    //         return true;
    //     }

    //     void Cancel() override {
    //         std::call_once(_cancelFlag, [&]() {
    //             _transfer.reset();
    //             _processor_worker.Stop();
    //         });
    //     }

    //     void UseBoostAsio(Path p) { // High complexity, just for performance reference :)
    //         if(IsRegFile(p)) {
    //             if(auto transPtr = _transfer.lock()) {
    //                 transPtr->_notif->UpdateTotalFile(1);
    //             }
    //             _processor_worker.schedule_work([=]() {
    //                 while(auto ptr = _transfer.lock()) {
    //                     if(!DriveFSM::Instance().Request<void>(eTransfer, [&]() {
    //                            if(ptr->_file_type == "clean")
    //                                TransferLocalFileV2::CleanFileWorker(ptr, p);
    //                            else
    //                                TransferLocalFileV2::InfectedFileWorker(ptr, p);
    //                        })) {
    //                         std::this_thread::sleep_for(1s);
    //                     } else {
    //                         break;
    //                     }
    //                 }
    //             });
    //         } else {
    //             for(auto iter : fs::recursive_directory_iterator(p)) {
    //                 if(IsRegFile(iter.path().string())) {
    //                     if(auto transPtr = _transfer.lock()) {
    //                         if(transPtr->_classify->IsIncluded(iter.path().string(), transPtr->_file_type)) {
    //                             _processor_worker.schedule_work([=]() {
    //                                 while(auto ptr = _transfer.lock()) {
    //                                     if(!DriveFSM::Instance().Request<void>(eTransfer, [&]() {
    //                                            if(ptr->_file_type == "clean")
    //                                                TransferLocalFileV2::CleanFileWorker(ptr, iter.path().string());
    //                                            else
    //                                                TransferLocalFileV2::InfectedFileWorker(ptr, iter.path().string());
    //                                        })) {
    //                                         std::this_thread::sleep_for(1s);
    //                                     } else {
    //                                         break;
    //                                     }
    //                                 }
    //                             });
    //                             transPtr->_notif->UpdateTotalFile(1);
    //                         }
    //                     }
    //                 }
    //             }
    //         }
    //     }
    // };
} // namespace TransferFiles
