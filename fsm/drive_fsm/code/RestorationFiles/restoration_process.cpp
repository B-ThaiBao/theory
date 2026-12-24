#include "restoration_process.h"

namespace RestorationFiles {
    std::string RestorationProcessFork::GetApikey(std::string vault_url){
        std::string apiKey;
        auto vaults = Configuration::Instance()->GetVaultServers();
        for (size_t i = 0; i < vaults.size(); i++){
            if (vault_url == vaults[i]["url"].string_value()){
                apiKey = vaults[i]["apikey"].string_value();
                break;
            }
        }
        return apiKey;
    }

    RestorationProcessFork::RestorationProcessFork(std::weak_ptr<RestorationFiles> restore) : ProcessFork<RestorationFiles>(restore) {
        auto transPtr = Get();
        auto zip_srcs = transPtr->GetSrcs();

        for(const auto& zip_src : zip_srcs) {
            if (zip_src["zip_name"].is_null()) {
                // Revert deletion action
                Paths sourcePaths;
                //convert json array to Paths
                for (const auto& file : zip_srcs) {
                    sourcePaths.push_back(file.string_value());
                }
                auto process = std::make_shared<FileProcessFork>(new RegularFile(sourcePaths), std::bind(&RestorationFiles::RestoreFileWorker, transPtr, std::placeholders::_1));
                _forks.push_back(process);
                //std::thread(&RestorationProcessFork::ExecuteProcess, this, process).detach();
                break;
            }
            auto zip_path = zip_src["zip_name"].string_value();
            auto zip_pass = zip_src["password"].string_value();
            auto vaultUrl = zip_src["vault_url"].string_value();
            auto fileId = zip_src["file_id"].string_value();
            auto scan_uuids = zip_src["scan_uuid"].array_items();

            auto apikey = GetApikey(vaultUrl);
            if (apikey.empty()){
                alwaysLogAsError(simple_format("Vault: % is not connected", vaultUrl), 0, {});
            }
            else{
                auto vault = std::make_shared<Vault>(vaultUrl, apikey);
                _vaults.push_back(vault);
                auto process = std::make_shared<FileProcessFork>(new ZipSrc(zip_path, zip_pass, fileId, scan_uuids, transPtr->_notif, transPtr->_dstStorage, vault), std::bind(&RestorationFiles::RestoreFileWorker, transPtr, std::placeholders::_1));
                _forks.push_back(process);
                // std::thread(&RestorationProcessFork::ExecuteProcess, this, process).detach();
            }
        }
        
    }

    bool RestorationProcessFork::ExecuteFork(std::shared_ptr<FileProcessFork> process){
        while (auto transPtr = Get() && !process->IsDone()){
            if (!DriveFSM::Instance().Request<void>(eProcess, [&process](){ process->Process(); })){
                std::this_thread::sleep_for(1s);
            }
        }
        return true;
    }

    void RestorationProcessFork::Cancel(){
        for (const auto &vault : _vaults){
            vault->Stop();
        }
    }
}; // namespace RestorationFiles
