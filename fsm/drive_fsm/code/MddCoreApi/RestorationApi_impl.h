#pragma once

#include "../FSM/transfer_file_observer.h"
#include "../RestorationFiles/restoration_process.h"

void TriggerRestoration(MsgServer::Message message) {
    Configuration::Instance()->Stop(false);
    DriveFSM::Instance().Request<void>(eTriggerRestore, [&]() {
        auto preparePtr = std::make_unique<RestorationFiles::RestorePreparation>();
        message.outPayload["report"] = preparePtr->GetAllRestorationPathFromReport().array_items();
        message.outPayload["success"] = true;
        message.Send();
    });
}

void CancelRestoration(MsgServer::Message message) {
    DriveFSM::Instance().Request<void>(eCancel, [&message]() {
    });
    message.outPayload["success"] = true;
    message.Send();
}

void DoRestoration(MsgServer::Message message) {
    auto cancel = false;
    DriveFSM::Instance().Request<void>(eRestore, [&message, &cancel]() {
        // Set Response connection
        //  /* have multi post aciton after a scan session */
        //  {
        //      auto actionId = DeleteRestoreDatabase::Instance().GetBootSessionId();
        //      auto start_time = duration_cast<seconds>(system_clock::now().time_since_epoch()).count();
        //      DeleteRestoreDatabase::Instance().InsertSummaryInfo(actionId, start_time, start_time);
        //  }
        json11::Json::array initPayload{};
        WaitingResponse::Instance().SetConnection(message.connection);
        json11::Json::array zipArr{};
        for(auto zip : message.inPayload["zip_files"].array_items()) {

            auto zipObject = zip.object_items();
            if(zipObject["password"].string_value().empty()) {
                std::string pwd{};
                auto resp = WaitingResponse::Instance().Waiting("EnterPasswordOfZip", zipObject);
                if(resp["cancel"].bool_value()) {
                    cancel = true;
                    return;
                }
                if(!resp["skip"].bool_value()) {
                    pwd = resp["password"].string_value();
                    auto zipInfo = PostActionDatabase::Instance().GetSpecificZipInfoByFileID(zip["file_id"].string_value());
                    auto hash = Utils::EncryptZipPassword(pwd);
                    while(hash != zipInfo["pwd"].string_value()) {
                        zipObject["error_msg"] = "Entered password is not correct";
                        resp = WaitingResponse::Instance().Waiting("EnterPasswordOfZip", zipObject);
                        pwd = resp["password"].string_value();
                        hash = Utils::EncryptZipPassword(pwd);
                        if(resp["cancel"].bool_value()) {
                            cancel = true;
                            return;
                        }
                        if(resp["skip"].bool_value()) {
                            pwd = "";
                            break;
                        }
                    }
                }
                zipObject["password"] = pwd;
                zipArr.push_back(zipObject);
            }
            initPayload.push_back(json11::Json::object{
                { "failed_files", "0" },
                { "file_id", zipObject["file_id"].string_value() },
                { "processed_files", "0" },
                { "progress", 0 },
                { "total_file", "0" } });
        }

        // Update zip list
        message.inPayload["zip_files"] = zipArr;

        RestorationFiles::RestorationObserver::Instance().ConstructRestorationInstance(message);
        std::thread([]() {
            auto restorePtr = RestorationFiles::RestorationObserver::Instance().RestorationIns();
            auto process_ptr = restorePtr->GetProcessImpl();
            process_ptr->Process();
            DriveFSM::Instance().Request<void>(eDone);
        }).detach();
        message.type = "RestoreProgress";
        message.outPayload["progress"] = initPayload;
        message.Send();
    });
    if(cancel) {
        // Hanlde user cancel while entering password. Set FSM to eDone (Preparation state)
        DriveFSM::Instance().Request<void>(eDone);
        message.outPayload["success"] = true;
        message.Send();
    }
}

void PauseRestoration(MsgServer::Message message) {
    DriveFSM::Instance().Request<void>(ePause);
}