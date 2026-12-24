#pragma once

#include "../TransferFiles/process_template.h"
namespace VaultDeputy {
    class VaultDeputyFork : public ProtoProcess {
        std::weak_ptr<VaultDeputy> _transfer;
        Forks _forks;

      public:
        VaultDeputyFork(std::weak_ptr<VaultDeputy> transfer) :
            _transfer(transfer),
            _forks{} {
            auto transPtr = _transfer.lock();
            Sources sources{};
            for(auto p : transPtr->GetPaths())
                sources.push_back(SrcStorage(p));

            auto process = std::make_shared<FileProcessFork>(sources, &VaultDeputy::DeputyWorker);
            _forks.push_back(process);
            std::thread(&TransferProcessFork::ExecuteFork, this, process).detach();
        }

        bool IsDone() const override {
            return _forks.empty();
        }

        bool Process() override {
            while(auto transPtr = _transfer.lock()) {
                if(IsDone())
                    return true;

                for(auto iter = _forks.begin(); iter != _forks.end();) {
                    if((*iter)->IsDone()) {
                        iter = _forks.erase(iter);
                        continue;
                    }

                    iter++;
                }

                if(Condition()) {
                    // instance _fork here
                    std::thread(std::bind(&TransferProcessFork::Fork, this)).detach();
                }
                else {
                    std::this_thread::sleep_for(10s);
                }
            }

            return false;
        }

        bool ExecuteFork(std::shared_ptr<FileProcessFork> process) {
            while(auto transPtr = _transfer.lock() && !process->IsDone()) {
                if(!DriveFSM::Instance().Request<void>(eTransfer, [&]() {
                       process->Process();
                   })) {
                    std::this_thread::sleep_for(1s);
                }
            }
        }

        void Fork() {
            // Instance process here
            auto process = std::shared_ptr<FileProcessFork>(_forks.front()->Fork());
            if(process) {
                std::thread(std::bind(&TransferProcessFork::ExecuteFork, this, process)).detach();
                _forks.push_back(process);
                return;
            }
        }

      protected:
        virtual bool Condition() {
            return _forks.size() < 5;
        }
    };
}