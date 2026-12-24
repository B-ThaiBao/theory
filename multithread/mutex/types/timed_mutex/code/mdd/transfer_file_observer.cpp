#include "transfer_file_observer.h"
#include "../RestorationFiles/restoration_files.h"
#include "../RestorationFiles/restoration_process.h"
#include "../TransferFiles/transfer_file_v2.h"
#include "../TransferFiles/transfer_process_v2.h"
#include "../session.h"

using namespace RestorationFiles;

namespace TransferFiles {
void TransferFileObserver::Notify(State const *s) {
    auto isSub = IsSubscribed(s);
    if (!isSub) {
        _transferFile = nullptr;
    }
}

TransferFilePtr TransferFileObserver::TransferFileIns() {
    return _transferFile;
}

bool TransferFileObserver::TransferToUsb(MsgServer::Message message) {
    std::string output;
    Utils::SimpleSpawn("sysctl -w vm.drop_caches=2", output);
    auto dstArr = message.inPayload["destinations"].array_items();
    if (_transferFile || dstArr.size() < 1 || !Utils::FileExists(dstArr.at(0)["id"].string_value())) {
        return false;
    }

    Paths files = ReportManager::Instance().CurrentReport()->GetSelectedPath();
#ifdef MDD_DEBUG
    alwaysLogAsInfo("TransferToUsb files size", 0, static_cast<double>(files.size()));
    alwaysLogAsInfo("TransferToUsb files", 0, files);
#endif
    //files.insert(files.end(), path_vector.begin(), path_vector.end());
    // for(const auto &path : message.inPayload["files"].array_items()) {
    //     files.push_back(path["id"].string_value());
    // }

    _transferFile = std::make_shared<TransferLocalFileV2>(files);
    _transferFile->_file_type = message.inPayload["fileType"].string_value();
    _transferFile->_type = static_cast<Database::FileSection>(message.inPayload["type"].int_value()); //Database::FileSection::INFECTED;
    _transferFile->_destStorage = std::make_unique<Usb2>(dstArr.at(0)["id"].string_value());
    _transferFile->_notif = std::make_unique<TransferFileNotif>(message);
    auto src_size = _transferFile->GetSrcSize();
    json11::Json::object error;
    auto dst_size = _transferFile->_destStorage->GetDstSize(error);
    json11::Json::object tmp{ { "src_size", std::to_string(src_size) }, { "dst_size", std::to_string(dst_size) } };
    alwaysLogAsInfo("TransferToUsb check size", 0, tmp);
    if (src_size > dst_size) {
        _transferFile->_notif->SetErrorMessage("The destination capacity is not enough to transfer file");
        return false;
    }
    if (message.inPayload["delete_file"].bool_value()) {
        std::string err;
        _transferFile->_transOptions.isDeleted = true;
        _transferFile->RemountSelectedVolumes(false, err);
    }
    _transferFile->_scanUUID = SessionManager::Instance().GetScanSession(message.inPayload["uuid"].string_value())->Uuid();
    _transferFile->_classify = std::make_unique<ScannedFileClassfication>(_transferFile->_scanUUID);
    // support 1 file type first
    if (_transferFile->_file_type != "clean")
        _transferFile->_infectedFileHandling = std::make_unique<InfectedFileHandling>(message.inPayload["password"].string_value(), message.inPayload["archive_name"].string_value(), _transferFile->_file_type, message.inPayload["uuid"].string_value(), message.inPayload["remove_only"].bool_value());
    _transferFile->_process = std::make_unique<TransferProcessFork>(_transferFile);
    auto mediaMonitor = TransferFiles::MediaMonitoringObserver::Instance().MediaMonitorIns();
    std::function<void()> cancelCallback = [this, &eCancel]() {
        std::thread([this, &eCancel]() { DriveFSM::Instance().Request<void>(eCancel, [this]() {
                                             _transferFile->_notif->SetErrorMessage("Selected mountpoint is no longer available");
                                             _transferFile->_process->Cancel();
                                         }); }).detach();
    };
    mediaMonitor->DetectUsbEjectedHandling(cancelCallback, _transferFile->_destStorage->GetDestinationRootPath());
    return true;
}

bool TransferFileObserver::TransferToVault(MsgServer::Message message) {
    if (_transferFile) {
        return false;
    }
    FileTypes fileTypes;
    fileTypes.push_back(message.inPayload["fileType"].string_value());

    Paths files = ReportManager::Instance().CurrentReport()->GetSelectedPath();
#ifdef MDD_DEBUG
    alwaysLogAsInfo("TransferToVault files size", 0, static_cast<double>(files.size()));
    alwaysLogAsInfo("TransferToVault files", 0, files);
#endif
    //files.assign(path_vector.begin(), path_vector.end());
    // for(const auto &path : message.inPayload["files"].array_items()) {
    //     files.push_back(path["id"].string_value());
    // }

    auto dstArr = message.inPayload["destinations"].array_items();

    _transferFile = std::make_shared<TransferLocalFileV2>(files);
    if (message.inPayload["delete_file"].bool_value()) {
        _transferFile->_transOptions.isDeleted = true;
    }
    _transferFile->_notif = std::make_unique<TransferFileNotif>(message);
    /* FD-7546: resolve the session this transfer was started for up front -- the client-identity
       TxID must come from it, and the user can transfer an older report after a newer scan has
       already started. */
    auto scanSession = SessionManager::Instance().GetScanSession(message.inPayload["uuid"].string_value());
    if (scanSession == nullptr) {
        _transferFile->_notif->SetErrorMessage("Internal error, cannot transfer clean files");
        return false;
    }
    auto vault = std::make_unique<VaultStorage>(
            message.inPayload["vaultUrl"].string_value(),
            message.inPayload["apikey"].string_value(),
            dstArr.empty() ? "" : dstArr.at(0)["path"].string_value());
    if (!vault->InitUser()) {
        if (vault->GuestID().empty()) {
            _transferFile->_notif->SetErrorMessage("Cannot create guest ID");
        }
        return false;
    }

    _transferFile->_notif->SetGuestID(vault->GuestID());
    /* FD-7546: build client-identity once and reuse it for every file -- it shells out to nmcli
       and dpkg, so rebuilding it per file would dominate a large transfer. Logged so the TxID and
       deployment_id sent to MFT can be read from the support package. */
    auto clientIdentity = BuildClientIdentity(scanSession->Uuid());
    alwaysLogAsInfo("TransferToVault client-identity", 0, clientIdentity);
    vault->SetClientIdentity(std::move(clientIdentity));
    _transferFile->_destStorage = std::move(vault);
    _transferFile->_scanUUID = scanSession->Uuid();
    _transferFile->_classify = std::make_unique<ScannedFileClassfication>(_transferFile->_scanUUID);
    _transferFile->_file_type = message.inPayload["fileType"].string_value();
    _transferFile->_type = static_cast<Database::FileSection>(message.inPayload["type"].int_value()); //Database::FileSection::INFECTED;
    if (_transferFile->_file_type == "clean") { /* !message.inPayload["remove_only"].bool_value() */
        auto src_size = _transferFile->GetSrcSize();
        json11::Json::object error;
        auto dst_size = _transferFile->_destStorage->GetDstSize(error);
        json11::Json::object tmp{ { "src_size", std::to_string(src_size) }, { "dst_size", std::to_string(dst_size) } };
        alwaysLogAsInfo("TransferToVault check size", 0, tmp);
        if (!error.empty()) {
            _transferFile->_notif->SetErrorMessage(error["error_msg"].string_value());
            return false;
        } else if (src_size > dst_size) {
            _transferFile->_notif->SetErrorMessage("The destination capacity is not enough to transfer file");
            return false;
        }
    }
    // support 1 file type first
    if (_transferFile->_file_type != "clean")
        _transferFile->_infectedFileHandling = std::make_unique<InfectedFileHandling>(
                message.inPayload["password"].string_value(),
                message.inPayload["archive_name"].string_value(),
                _transferFile->_file_type,
                message.inPayload["uuid"].string_value(), message.inPayload["remove_only"].bool_value());

    _transferFile->_process = std::make_unique<TransferProcessFork>(_transferFile);
    return true;
}
} // namespace TransferFiles

namespace RestorationFiles {
// Restore

std::shared_ptr<RestorationFiles> RestorationObserver::RestorationIns() {
    return _restoreFiles;
}

void RestorationObserver::ConstructRestorationInstance(MsgServer::Message message) {
    if (!_restoreFiles) {
        ZipSrcs zip_srcs{};
        for (const auto &zip : message.inPayload["zip_files"].array_items()) {
            if (zip["zip_name"].is_null()) {
                //Input is deleted files, not zip
                zip_srcs = message.inPayload["zip_files"].array_items();
                break;
            }
            auto zipName = zip["zip_name"].string_value();
            auto pwd = zip["password"].string_value();
            auto vaultUrl = zip["vault_url"].string_value();
            auto file_id = zip["file_id"].string_value();
            zip_srcs.push_back(json11::Json::object{ { "zip_name", zipName },
                    { "password", pwd },
                    { "vault_url", vaultUrl },
                    { "scan_uuid", zip["scan_uuid"].array_items() },
                    { "file_id", file_id } });
        }
        _restoreFiles = std::make_shared<RestorationFiles>(zip_srcs);
        _restoreFiles->_dstStorage = std::make_unique<RestorationDst>("");
        _restoreFiles->_notif = std::make_shared<RestoreNotif>(message, zip_srcs);
        _restoreFiles->_process = std::make_shared<RestorationProcessFork>(_restoreFiles);
    }
}
} // namespace RestorationFiles
