#pragma once

#include "FSM.h"

#include "../TransferFiles/MediaMonitoring.h"
#include "../RestorationFiles/restoration_files.h"
#include <vector>

typedef std::string UUID;
typedef std::vector<std::string> FileTypes;
typedef std::string Path;
typedef std::list<Path> Paths;

namespace TransferFiles {
    class TransferLocalFileV2;
    class RestorationFiles;
    typedef std::shared_ptr<TransferLocalFileV2> TransferFilePtr;
    /// @brief Transfer file object life cycle
    class TransferFileObserver : public FSMSubscriber {
        TransferFilePtr _transferFile;

      public:
        TransferFileObserver() = default;
        ~TransferFileObserver() = default;

      public:
        void Notify(State const *s) override;

        static TransferFileObserver &Instance() {
            static TransferFileObserver transfer;
            return transfer;
        }

        TransferFilePtr TransferFileIns();

        bool TransferToUsb(MsgServer::Message message);

        bool TransferToVault(MsgServer::Message message);
    };

    class MediaMonitoringObserver : public FSMSubscriber {
        std::shared_ptr<MonitoringManager> _mediaMonitor;

      public:
        MediaMonitoringObserver() = default;
        ~MediaMonitoringObserver() = default;

      public:
        void Notify(State const *s) override {
            auto isSub = IsSubscribed(s);
            if(!isSub) {
                _mediaMonitor = nullptr;
            }
        }

        static MediaMonitoringObserver &Instance() {
            static MediaMonitoringObserver mediaObserver;
            return mediaObserver;
        }

        std::shared_ptr<MonitoringManager> MediaMonitorIns() {
            if(!_mediaMonitor) {
                _mediaMonitor = std::make_shared<MonitoringManager>();
            }
            return _mediaMonitor;
        }
    };
} // namespace TransferFiles
namespace RestorationFiles{
    class RestorationObserver : public FSMSubscriber {
        std::shared_ptr<RestorationFiles> _restoreFiles;

      public:
        RestorationObserver() = default;
        ~RestorationObserver() = default;

      public:
        void Notify(State const *s) override {
            auto isSub = IsSubscribed(s);
            if(!isSub) {
                if(_restoreFiles){
                    _restoreFiles->_process->Cancel();
                    Configuration::Instance()->Stop(true);
                }
                _restoreFiles = nullptr;
            }
        }

        static RestorationObserver &Instance() {
            static RestorationObserver restoreObserver;
            return restoreObserver;
        }

        std::shared_ptr<RestorationFiles> RestorationIns();
        void ConstructRestorationInstance(MsgServer::Message message);
    };
}