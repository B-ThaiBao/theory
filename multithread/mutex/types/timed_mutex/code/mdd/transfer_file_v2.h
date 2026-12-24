#pragma once
#include "../Utils.h"

#include "../FSM/DriveFSM.h"
#include "../FSM/transfer_file_observer.h"
#include "../WaitingResponse.h"
#include "../database/ReportInstance.h"
#include "process_template.h"
#include "storage_v2.h"
#include "transfer_prompt.h"

#include <atomic>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "../../xplat/3rdparty/json11/json11.hpp"
#include "../DeviceLayout.h"
#include "../MountOutcome.h"
#include "../utils/PathUtils.h"
#include "../utils/file_utilities.h"
#include "FileClassification.h"
#include "ZipUtilities.h"
#include <filesystem>
#include <functional>

// Name of tmp folder in rootfs, zip file will be remoin order to create a folder name Quarantine in Vault
#define QUARANTINE_DIR "/Quarantine/"

extern MediaManager::MediaDictionary GetAllUuidMountPoint();

namespace TransferFiles {
namespace fs = std::filesystem;

class TransferLocalFileV2;
bool FileWorker(std::weak_ptr<TransferLocalFileV2> transfer, Path path);

class TransferFileNotif {
    MsgServer::Message _message;
    SpinLock _lock;

private:
    std::atomic_int _total_files;
    std::atomic_int _processed_files;
    std::atomic_int _failed_files;
    std::string _current_file;
    std::string _err_msg;
    std::string _guestID;
    std::string _dst;
    std::string _vault_name;
    bool _cancel; /* FD-2965 | only for correct msg on UI */

public:
    TransferFileNotif(MsgServer::Message message) :
            _message(message),
            _total_files(0),
            _processed_files(0),
            _failed_files(0),
            _current_file(""),
            _err_msg(""),
            _lock{},
            _cancel{ false } {
        if (!_message.inPayload["remove_only"].bool_value()) {
            if (!_message.inPayload["destinations"].is_null()) {
                auto dstArr = _message.inPayload["destinations"].array_items();
                if (!dstArr.at(0)["path"].is_null()) {
                    _vault_name = dstArr.at(0)["name"].string_value();
                    _dst = dstArr.at(0)["path"].string_value();
                }
            }
        }
    }

    ~TransferFileNotif() {
        try {
            SendCopyProgress();
            _message.outPayload.clear();
            _message.outPayload["guest_id"] = _guestID;
            if (!_err_msg.empty()) {
                _message.type = "CopyingError";
                _message.outPayload["error_header"] = "Copying is interrupted";
                _message.outPayload["error_msg"] = _err_msg;
                _message.Send();
            } else if (_total_files == 0) {
                _message.type = "CopyingError";
                _message.outPayload["error_header"] = _message.inPayload["delete_file"].bool_value() ? "Deletion is canceled" : "Copying is canceled";
                _message.outPayload["error_msg"] = _message.inPayload["delete_file"].bool_value() ? "The selected files are not existing" : "There is no file to copy";
                _message.Send();
            } else if (_err_msg.empty()) {
                // Send post action report to UI to show
                auto result = PostActionDatabase::Instance().GetAllFiles(PostActionDatabase::Instance().GetUuid()).array_items();
                _message.type = "CopyFinished";
                _message.outPayload["fileType"] = _message.inPayload["fileType"].string_value();
                _message.outPayload["report"] = result;
                _message.outPayload["canceled"] = _cancel;
                _message.Send();
            }
        } catch (const std::exception &e) {
            (void)0;
        }
    }

    void SendCustomMessageToUi(const std::string &messageType, std::string msg) {
        if (_lock.try_lock()) {
            _message.outPayload.clear();
            _message.type = messageType;
            _message.outPayload["message"] = msg;
            _message.Send();
            _lock.unlock();
        }
    }

    void UpdateSuccessFile(const Path &path) {
        _processed_files++;
        _current_file = path;
        SendToUi();
    }

    void UpdateFailedFile(const Path &path) {
        _failed_files++;
        _current_file = path;
        SendToUi();
    }

    void UpdateTotalFile(const int &number) {
        _total_files += number;
    }

    void SetErrorMessage(const std::string &err) {
        _err_msg = err;
    }

    void Cancel() {
        _cancel = true;
    }

    void SetGuestID(const std::string &guestID) {
        _guestID = guestID;
        auto path = _guestID.empty() ? "root" : "guest";
        _dst = StringUtils::RemoveForwardSplashEnding(simple_format("%/%/%", _vault_name, path, _dst));
    }

    std::string GetErrorMessage() {
        return _err_msg;
    }

    MsgServer::Message GetMessageInstance() {
        return _message;
    }

private:
    void SendToUi() {
        static int sendToUICounter = 0;
        if (sendToUICounter++ > 15) {
            if (_lock.try_lock()) { /* send to UI */
                SendCopyProgress();
                _lock.unlock();
            }
            sendToUICounter = 0;
        }
    }

    void SendCopyProgress() {
        json11::Json::object copy;
        copy["total_files"] = std::to_string(_total_files);
        copy["processed_count"] = std::to_string(_processed_files);
        copy["failed_item"] = std::to_string(_failed_files);
        copy["copying_item"] = _current_file;
        copy["progress"] = _total_files == 0 ? 0.0 : std::min(100.0 * ((double)_processed_files + (double)_failed_files) / (double)_total_files, 99.0);
        copy["remove_file"] = true; // false -> copy_file
        copy["destionation"] = _dst;
        {
            _message.type = "CopyProgress";
            _message.outPayload = copy;
            _message.Send();
        }
    }
};

class InfectedFileHandling {
    Path _zipPath;
    std::string _password;
    std::map<Path, std::string> _processed_file{};
    // std::unique_ptr<ZipFiletilities> _zipUtils;
    std::mutex _lock;
    json11::Json::array _deleted_files;
    std::unique_ptr<PathUtils::PathParser> _pathParser;
    bool _remove_only;

public:
    InfectedFileHandling(std::string password, std::string zipName, std::string fileType, UUID uuid, bool remove_only) :
            _deleted_files{},
            _remove_only{ remove_only },
            _pathParser(std::make_unique<PathUtils::PathParser>(GetAllUuidMountPoint())) {
        fs::create_directory(QUARANTINE_DIR);
        if (zipName.empty())
            _zipPath = uuid + "_" + fileType; // default: "<report_name>_<intefected>” for infection
        else
            _zipPath = zipName;

        int suffix = 1;

        auto tmpZipFileName = _zipPath;
        while (IsZipNameExists(tmpZipFileName + ".zip")) {
            tmpZipFileName = _zipPath + "_" + std::to_string(suffix);
            suffix++;
        }
        // Finalize zip name
        _zipPath = QUARANTINE_DIR + tmpZipFileName + ".zip";
        if (password.empty())
            _password = "<redacted>"; // default pass
        else
            _password = password;
    }
    ~InfectedFileHandling() {
        Utils::RemoveFile(_zipPath);
    }

    bool AddInfectedFile(Path path, std::string &err) {
        if (_remove_only) { /* FD-2448: remove infected file only, no backup in vault */
            std::lock_guard<std::mutex> guard(_lock);
            _processed_file[path] = "";
            return true;
        }

        std::lock_guard<std::mutex> guard(_lock);
        auto parsedPath = _pathParser->Parse(path);
        std::string pathInZip = std::get<1>(parsedPath) + std::get<2>(parsedPath);
        // FD-7754: the archive password comes from the WebSocket payload; quote every operand.
        auto cmd = simple_format(R"(% % % % % 2>&1 )", mdd::DeviceLayout::Scripts("zip-file.sh"), Utils::ShellQuote(_zipPath), Utils::ShellQuote(path), Utils::ShellQuote(pathInZip), Utils::ShellQuote(_password));

        auto rc = Utils::SimpleSpawn(cmd, err);
        if (rc == 0)
            _processed_file[path] = "";
        else {
            _processed_file[path] = err;
            alwaysLogAsError("Failed to zip file: " + path + " error: " + err, 0, {});
        }
        return rc == 0;
    }

    Path GetZip() {
        return _zipPath;
    }

    std::map<Path, std::string> GetProcessedFiles() {
        return _processed_file;
    }

    bool RemoveOnly() const {
        return _remove_only;
    }

    /* FD-8909: true only when the file was there and is gone now; otherwise `err` says why. A
     * path that is not there (its volume no longer mounted where the scan saw it) was not deleted. */
    static bool DeleteFile(const Path &path, std::string &err) {
        std::error_code ec;
        if (Utils::RemoveFile(path, ec))
            return true;
        err = ec ? ec.message() : "The file is no longer at this path";
        alwaysLogAsError(simple_format("Cannot delete file: %, error: %", path, err), 0, {});
        return false;
    }

    json11::Json::array GetDeletedFiles() {
        // Deletion phase is interrupted, prepare for revert the deleted files
        // Extract zip into folder name /tmp/<zipname>
        std::string output;
        auto cmd = simple_format("unzip -o -P % % -d % 2>&1", Utils::ShellQuote(_password), Utils::ShellQuote(_zipPath), Utils::ShellQuote("/tmp" + _zipPath + "_extracted")); // FD-7754
        auto err = Utils::SimpleSpawn(cmd, output);
        return _deleted_files;
    }

    std::string HashPassword() {
        return Utils::EncryptZipPassword(_password);
    }

private:
    bool IsZipNameExists(std::string zipName) {
        auto allPostAction = PostActionDatabase::Instance().GetAllPostActions();
        for (const auto &ele : allPostAction) {
            if (zipName == ele["zipname"].string_value())
                return true;
        }
        return false;
    }
};

typedef std::map<FileCat, std::function<bool(Path path)>> FileProcessors;

/// @brief transfer file process
class TransferLocalFileV2 {
    struct TransferOptions {
        std::atomic_bool isDeleted;
        std::atomic_bool ignore_failure;
        std::atomic_bool isCanceled;
    };
    static bool CleanFileWorker(std::weak_ptr<TransferLocalFileV2> transfer, Path path) {
        if (auto transPtr = transfer.lock()) {
            bool ret;
            auto scanResult = transPtr->_classify->Classify(path, "clean");
            if (scanResult == FileCat::kClean)
                ret = transPtr->_processors[FileCat::kClean](path);
            else {
                ret = transPtr->_processors[FileCat::kUndefined](path);
            }
            return ret;
        }

        return false;
    }

    static bool InfectedFileWorker(std::weak_ptr<TransferLocalFileV2> transfer, Path path) {
        if (auto transPtr = transfer.lock()) {
            return transPtr->_processors[FileCat::kInfected](path);
        }
        return false;
    }

    Paths _paths; // User selected paths
    std::unique_ptr<TransferProcess> _process = nullptr;
    std::unique_ptr<InfectedFileHandling> _infectedFileHandling = nullptr;
    std::unique_ptr<FileClassification> _classify = nullptr;
    std::unique_ptr<DestStorage> _destStorage = nullptr;
    FileProcessors _processors;
    std::string _file_type;
    DatabaseModel::FileSection _type; /* file type enum */
    std::string _scanUUID;
    TransferOptions _transOptions = { false, false, false };
    std::mutex _lock_mutex;
    std::unique_ptr<PathUtils::PathParser> _pathParser;
    std::unique_ptr<TransferFileNotif> _notif = nullptr;
    std::once_flag _called;

    mutable std::mutex _mfiles;
    json11::Json::array _files;

public:
    /* FD-8909: what the operator is told when a selected volume is a hibernated Windows volume. */
    static constexpr const char *kHibernatedWindowsMessage =
            "Windows is hibernated or Fast Startup is on, so threats cannot be removed. Shut down Windows fully, then try again.";

    TransferLocalFileV2(Paths paths) :
            _paths(paths), _file_type(""), _scanUUID(""), _lock_mutex{}, _pathParser(std::make_unique<PathUtils::PathParser>(GetAllUuidMountPoint())), _called{}, _mfiles{}, _files{} {
        _processors[FileCat::kClean] = std::bind(&TransferLocalFileV2::ProcessCleanFile, this, std::placeholders::_1);
        _processors[FileCat::kInfected] = std::bind(&TransferLocalFileV2::ProcessInfectedFile, this, std::placeholders::_1);
        _processors[FileCat::kUndefined] = [](Path path) { return true; };
    }

    ~TransferLocalFileV2() {
        try {
            if (_transOptions.isDeleted) {
                // FD-2096: make sure USB is remount readonly after delete file
                std::string err;
                MediaManager::I().SetMountRwFlag(false);
                RemountSelectedVolumes(true, err);
            }
        } catch (...) {
            (void)0;
        }
    }

    Paths GetPaths() const { return _paths; }

    TransferProcess *GetProcessImpl() {
        return _process.get();
    }

    TransferFileNotif *NotifPtr() {
        return _notif.get();
    }

    json11::Json GetFiles() const {
        return _files;
    }

    uint64_t GetSrcSize() const {
        uint64_t retVal = 0;
        auto uuid = ReportManager::Instance().CurrentReport()->GetUUID();
        auto clean_files = ReportManager::Instance().CurrentReport()->GetSizeCleanFiles(uuid).object_items();
        for (const auto &file_path : _paths) {
            auto file_path_hash = std::to_string(std::hash<std::string>{}(file_path));
            if (!clean_files[file_path_hash].is_null()) {
                auto file_size = clean_files[file_path_hash].number_value();
                retVal += file_size;
            }
        }
        return retVal;
    }

private:
    void AddFileEntry(const json11::Json &entry) {
        std::lock_guard<std::mutex> lg(_mfiles);
        _files.push_back(entry.object_items());
    }

    bool RemountSelectedVolumes(bool isReadOnly, std::string &err) {
        if (!isReadOnly) {
            auto msg = "Your selected volumes are being mounted as writable";
            MsgServer::SendToAllConnection("RemountNotification", json11::Json::object{ { "Types", 0 }, { "message", msg }, { "name", "RemountNotification" }, { "can_close", false } });
        } else {
            auto msg = "Your selected volumes are being mounted as readable only";
            MsgServer::SendToAllConnection("RemountNotification", json11::Json::object{ { "Types", 1 }, { "message", msg }, { "name", "RemountNotification" }, { "can_close", true }, { "is_timeout", true }, { "timeout_duration", 3000 } });
        }
        auto ret = MediaManager::I().RemountVolumesOfSelectedPaths(_paths, err, isReadOnly);
        if (!ret) {
            alwaysLogAsError("Remounting the selected volumes failed", 0, err);
            if (MountOutcome::SaysWindowsIsHibernated(err)) // FD-8909
                err = kHibernatedWindowsMessage;
        }
        return ret;
    }

    bool
    ProcessCleanFile(Path path) {
        std::string err;
        bool ret = true;
        if (!_destStorage->CopyTo(path, err)) {
            alwaysLogAsError(simple_format("Failed to copy file %: %", path, err), 0, {});
            ret = false;
        }
        // Count file and add to DB
        VerifyAndCountCleanFile(path, ret, err);
        return ret;
    }

    bool ProcessInfectedFile(Path path) {
        std::string err;
        // zip to tmp -> copy to dst -> delete zip
        // Zip only can be done serially
        auto ret = _infectedFileHandling->AddInfectedFile(path, err);
        if (!ret) {
            ret = _infectedFileHandling->AddInfectedFile(path, err); // retry to zip file again
        }

        // Notify that zipping is inprogress
        if (!_infectedFileHandling->RemoveOnly()) {
            _notif->SendCustomMessageToUi("CompressingFiles", "Compressing files to a Zip archive");
        }
        return ret;
    }

    bool TransferZipInfected(std::string &err) {
        if (_infectedFileHandling->RemoveOnly()) { /* FD-2445 remove infected files only, no need backup in vault */
            return true;
        }
        int numberOfZipped = _infectedFileHandling->GetProcessedFiles().size();
        if (!(numberOfZipped > 0))
            return false;

        // Copy zip file to dst
        std::string output;
        _notif->SendCustomMessageToUi("CopyingZipToVault", "Uploading Zip archive to Vault");
        auto zipPath = _infectedFileHandling->GetZip();
        auto ret = _destStorage->CopyTo(zipPath, output);
        if (ret) { // Store zip path and file ID into DB
            auto zip_size = Utils::GetFileSize(zipPath);
            zipPath = zipPath.substr(zipPath.find_last_of('/') + 1); // only get name of zip
            PostActionDatabase::Instance().UpdateZipName(PostActionDatabase::Instance().GetUuid(),
                    _destStorage->GetDestinationRootPath() + zipPath, output,
                    std::to_string(zip_size), _infectedFileHandling->HashPassword(),
                    numberOfZipped);
        }

        if (!ret) {
            err = output;
            return false;
        }

        return true;
    }

    void VerifyAndCountCleanFile(const Path &path, const bool &result, const std::string &err) {
        // std::ifstream srcFile(path);
        // auto srcmd5 = hash_util::GetMD5(srcFile);
        // srcFile.close();
        auto file_info_brief = ReportManager::Instance().CurrentReport()->GetCleanFileHash(path).object_items();

        auto destPath = _destStorage->GetDestinationRootPath() + path;

        auto parsedSrc = _pathParser->Parse(path);
        auto parsedDst = _pathParser->Parse(destPath);
        auto vaultUrl = _destStorage->GetStorageUrl();

        // insert post action db
        json11::Json::object entry{ { "src_path", path },
            { "dst_path", destPath },
            { "state", result ? PostActionDatabase::states[PostActionDatabase::State::VERIFIED] : PostActionDatabase::states[PostActionDatabase::State::FAILED] },
            { "src_uuid", std::get<1>(parsedSrc) },
            { "dst_uuid", vaultUrl.empty() ? std::get<1>(parsedDst) : "" },
            { "dst_url", vaultUrl },
            { "md5", file_info_brief["md5"].string_value() },
            { "sha1", file_info_brief["sha1"].string_value() },
            { "sha256", file_info_brief["sha256"].string_value() },
            { "file_size", file_info_brief["file_size"].number_value() } };

        PostActionDatabase::Instance().InsertFilesWithState(PostActionDatabase::Instance().GetUuid(), json11::Json::array{ entry });

        if (result) {
            _notif->UpdateSuccessFile(path); // Count file as success
        } else {
            CopyFailedProcessing(path, err);
        }
    }

    /* FD-8900: before the FSM is asked to cancel. That request waits for every copy thread to leave its
     * "process" request, and a thread may be waiting there on a question to the operator: both kinds of
     * question give up once they see this. */
    void CancelQuestions() {
        _transOptions.isCanceled = true;
        _destStorage->Interrupt();
    }

    void CopyFailedProcessing(const Path &path, const std::string &error) {
        auto verror = split(error, '|');
        std::string err{ error }, error_msg{ error };
        if (verror.size() == 2) {
            err = verror[0]; // error-header
            error_msg = verror[1];
        }

        const std::vector<std::string> criticalError = { "Read-only file system", "Selected mountpoint is no longer available", "No space left on device", "Input/output error", "Connection Problems", "Upload forbidden", "Cannot create guest ID" };
        auto it = std::find(criticalError.begin(), criticalError.end(), err);
        if (it != criticalError.end()) {
            std::call_once(_called, [this, &error_msg]() { // This function must be call once to avoid crash in case of multiple failures
                CancelQuestions();
                if (_notif->GetErrorMessage().empty())
                    _notif->SetErrorMessage(error_msg);
                std::thread([this]() {
                    DriveFSM::Instance().Request<void>(eCancel, [&]() {
                        _process->Cancel();
                    });
                }).detach();
            });

            return;
        }
        if (!_transOptions.ignore_failure && !_transOptions.isCanceled) {
            // Ensure 1 pop up is shown at the same time
            std::lock_guard<std::mutex> lock(_lock_mutex);
            if (!_transOptions.ignore_failure && !_transOptions.isCanceled) {
                auto answer = TransferPrompt::Instance().Ask("FailedToCopyFile", json11::Json::object{ { "file_name", path } },
                        [this]() { return _transOptions.isCanceled.load(); });
                if (!answer)
                    return; // FD-8900: the transfer was cancelled while asking
                auto &resp = *answer;
                if (resp["cancel"].bool_value()) {
                    CancelQuestions();
                    _notif->Cancel();
                    std::thread([this]() {
                        DriveFSM::Instance().Request<void>(eCancel, [this]() {
                            _process->Cancel();
                        });
                    }).detach();
                    _notif->UpdateFailedFile(path);
                    return;
                }
                _transOptions.ignore_failure = resp["skip_confirm"].bool_value();
            }
        }
        if (!_transOptions.isCanceled) // Not count file after cancelling
            _notif->UpdateFailedFile(path);
    }

    void ProcessUploadedInfectedFile(const Path &path, const std::string &err) {
        auto p1 = high_resolution_clock::now();
        // std::ifstream srcFile(path);
        // auto srcmd5 = hash_util::GetMD5(srcFile);
        // srcFile.close();
        auto file_info_brief = ReportManager::Instance().CurrentReport()->GetNOTCleanFileHash(path).object_items();
        auto p2 = high_resolution_clock::now();
        auto destPath = _destStorage->GetDestinationRootPath() + path;
        // insert to post action db
        auto parsedSrc = _pathParser->Parse(path);
        auto parsedDst = _pathParser->Parse(destPath);
        auto p3 = high_resolution_clock::now();
        json11::Json::object entry{
            { "src_path", path },
            { "dst_path", destPath },
            { "state", err.empty() ? PostActionDatabase::states[PostActionDatabase::State::VERIFIED] : PostActionDatabase::states[PostActionDatabase::State::FAILED] },
            { "src_uuid", std::get<1>(parsedSrc) },
            { "dst_uuid", "" },
            { "dst_url", _destStorage->GetStorageUrl() },
            { "deleted", 0 },
            { "md5", file_info_brief["md5"].string_value() },
            { "sha1", file_info_brief["sha1"].string_value() },
            { "sha256", file_info_brief["sha256"].string_value() },
            { "file_size", file_info_brief["file_size"].number_value() },
            { "result", file_info_brief["result"].string_value() },
            { "infected", file_info_brief["infected"].int_value() },
            { "vulnerable", file_info_brief["vulnerable"].int_value() },
            { "dlp", file_info_brief["dlp"].int_value() },
            { "coo", file_info_brief["coo"].int_value() },
            //{ "type", static_cast<int>(_type)}
        };
        // {
        //     auto duration = duration_cast<microseconds>(p2 - p1);
        //     alwaysLogAsInfo(simple_format("++++hash duration: % microseconds", std::to_string(duration.count())), 0, {});
        // }

        // {
        //     auto duration = duration_cast<microseconds>(p3 - p2);
        //     alwaysLogAsInfo(simple_format("path parsing duration: % microseconds", std::to_string(duration.count())), 0, {});
        // }
        auto p5 = high_resolution_clock::now();

        if (entry["state"].string_value() == PostActionDatabase::states[PostActionDatabase::State::VERIFIED]) {
            bool deleted = true;
            if (_transOptions.isDeleted) {
                std::string deleteError;
                deleted = InfectedFileHandling::DeleteFile(path, deleteError);
                auto p6 = high_resolution_clock::now();
                // FD-8909: a file that is still there is not deleted, and the result says so.
                entry["deleted"] = deleted ? 1 : 0;
                if (!deleted)
                    entry["state"] = PostActionDatabase::states[PostActionDatabase::State::FAILED];
                {
                    auto duration = duration_cast<microseconds>(p6 - p5);
                    alwaysLogAsInfo(simple_format("delete file duration: % microseconds", std::to_string(duration.count())), 0, {});
                }
            }
            if (deleted)
                _notif->UpdateSuccessFile(path);
            else
                _notif->UpdateFailedFile(path);
        } else {
            CopyFailedProcessing(path, err);
        }
        AddFileEntry(entry);
    }

    friend class TransferFileObserver;
    friend class SimpleTransferProcess;
    friend class TransferProcessFork;
};
} // namespace TransferFiles
