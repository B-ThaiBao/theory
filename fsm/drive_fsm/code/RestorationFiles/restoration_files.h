#pragma once
#include "../FSM/DriveFSM.h"
#include "../MsgServer.h"
#include "../TransferFiles/process_template.h"
#include "../TransferFiles/storage_v2.h"
#include "../spin_lock.h"

#include <filesystem>
#include <memory>
#include <string>
#include <map>

using namespace TransferFiles;
typedef json11::Json::array ZipSrcs;
extern MediaManager::MediaDictionary GetAllUuidMountPoint();
namespace RestorationFiles {
    namespace fs = std::filesystem;
    struct ZipInfo {
        mutable std::mutex _lock;
        int total_files;
        int processed_files;
        int failed_files;
        std::string file_id;
        std::string start_path;
        std::string err_msg;
        json11::Json::array failed_list;

        ZipInfo() :
            _lock{},
            total_files{0},
            processed_files{0},
            failed_files{0},
            file_id{},
            start_path{},
            err_msg{},
            failed_list{} {}

        ZipInfo(const ZipInfo&) = delete;
        ZipInfo(ZipInfo&&) = delete;
        const ZipInfo& operator=(ZipInfo) = delete;
    };
    class RestoreNotif {
    private:
        MsgServer::Message _message;
        std::map<std::string, std::unique_ptr<ZipInfo>> _all_zips;
        std::mutex _lock;
        SpinLock _send_msg;

    public:
        RestoreNotif(MsgServer::Message message, ZipSrcs zip_source);
        ~RestoreNotif() {
            try {
                SendRestoreProgress();
                SendCompleteMessage();
            } catch (...) {
                (void)0;
            }
        }
        void SendRestoreProgress();
        void UpdateProcessed(Path path);
        void UpdateFailed(Path path, std::string err);
        void UpdateTotal(const json11::Json& zip);
        void SendErrorMessageToUi(const std::string& err_header, const std::string& err_msg);
        void SendCompleteMessage();
    };
    class RestorationFiles {
        ZipSrcs _zip_srcs; /* {zip_path, zip_pwd, specific_files (to unzip)} */
        std::shared_ptr<RestorationDst> _dstStorage;
        std::shared_ptr<TransferProcess> _process;
        std::shared_ptr<RestoreNotif> _notif;
        std::once_flag _cancel;


    public:
        explicit RestorationFiles(const ZipSrcs& _zip_src);
        ~RestorationFiles() {
            // Clean up zip and unzip folder in /tmp
            for(const auto& zip_src : _zip_srcs) {
                std::string err;
                std::string deletePath;
                if(zip_src["zip_name"].is_null()) {
                    deletePath = zip_src.string_value();
                    //Delete wildcard the unzip folder
                    //deletePath = deletePath.substr(0, deletePath.find(".zip_extracted/"));
                    deletePath = deletePath.substr(0, deletePath.find("_extracted/"));
                    Utils::SimpleSpawn(simple_format("rm -rf %*", deletePath), err);
                    break;
                } else {
                    try {
                        deletePath = zip_src["zip_name"].string_value();
                        auto stem_name = fs::path(deletePath).stem().string();
                        // Delete both zipfile and unzip folder
                        Utils::SimpleSpawn(simple_format("rm -rf /tmp/%*", stem_name), err);
                    } catch (...) {
                        (void)0;
                    }
                }
            }
        }
        std::shared_ptr<TransferProcess> GetProcessImpl() const {
            return std::shared_ptr<TransferProcess>(_process);
        }

        ZipSrcs GetSrcs() const;
        static bool RestoreFileWorker(std::weak_ptr<RestorationFiles> transfer, const Path& path);

        friend class RestorationProcessFork;
        friend class RestorationObserver;

    private:
        void UpdateDatabase(const bool& ret, const Path& src, const Path& dst);
        void CancelRestorationOnCriticalError(const std::string& err) {
            static const std::vector<std::string> criticalError = { "Target mountpoint is not found", "No space left on device", "Input/output error" };
            auto it = std::find(criticalError.begin(), criticalError.end(), err);
            if(it != criticalError.end()) {
                std::call_once(_cancel, [this, &err]() { // This function must be call once to avoid crash in case of multiple failures
                    std::string msg;
                    if(err == "Target mountpoint is not found") {
                        msg = "Target mountpoint is no longer available or being encryped. Please check all disks again";
                        _notif->SendErrorMessageToUi(err, "Target mountpoint is no longer available or being encryped. Please check all disks again");
                    } else {
                        _notif->SendErrorMessageToUi("Failed to restore", err);
                    }

                    std::thread([this]() {
                        DriveFSM::Instance().Request<void>(eCancel, [&]() {
                            _process->Cancel();
                        });
                    }).detach();
                });
            }
        }
    };

    class RestorePreparation {
    public:
        RestorePreparation() = default;
        ~RestorePreparation() = default;
        json11::Json GetAllRestorationPathFromReport() {
            json11::Json::array retVal{};
            auto sumReports = PostActionDatabase::Instance().GetAllPostActions();
            auto uuid_post_action = PostActionDatabase::Instance().uuid_belong_action();

            for(auto& ele : sumReports){
                auto ele_obj = ele.object_items();
                ele_obj["scan_uuid"] = uuid_post_action[ele["actionid"].string_value()];
                ele = ele_obj;
            }
            for(const auto& ele : sumReports) {
                if (ele["host_name"].string_value() != Utils::GetSystemHostname()) {
                    continue;
                }
                auto report = PostActionDatabase::Instance().GetAllDeletedFiles(ele["actionid"].string_value()).array_items();
                if(report.empty()) {
                    continue;
                }
                auto vaultUrl = report.at(0)["dst_url"].string_value();
                std::string err{};
                auto downloadable = IsFileAvailable(vaultUrl, ele["file_id"].string_value(), err);
                json11::Json::object zipInfo{ { "zip_name", ele["zipname"].string_value() },
                                              { "file_id", ele["file_id"].string_value() },
                                              { "start_time", ele["start_time"].string_value() },
                                              { "stop_time", ele["stop_time"].string_value() },
                                              { "zip_size", ele["zip_size"].string_value() },
                                              { "report_uuid", ele["report_uuid"].string_value() },
                                              { "vault_url", vaultUrl },
                                              { "scan_uuid", ele["scan_uuid"].array_items() },
                                              { "downloadable", downloadable },
                                              { "restored", ele["restored"].int_value()},
                                              { "error_msg", err } };
                retVal.push_back(zipInfo);
            }
            return retVal;
        }

    private:
        bool IsFileAvailable(std::string vaultUrl, std::string file_id, std::string& err) {
            auto vaults = Configuration::Instance()->GetVaultServers();
            for(const auto& vault : vaults) {
                if(vaultUrl == vault["url"].string_value()) {
                    auto apiKey = vault["apikey"].string_value();
                    json11::Json::object error;
                    auto ret = Vault(vaultUrl, apiKey).IsFileAvailable(file_id, error);
                    if(ret)
                        return true;
                    else {
                        err = error["error_msg"].string_value();
                        return false;
                    }
                }
            }
            err = "Vault is not connected";
            return false;
        }
    };
} // namespace RestorationFiles