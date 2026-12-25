#pragma once

#include "../FSM/transfer_file_observer.h"
#include "../PostActionReport.h" //FD-5460
#include "../ReportFiles.h"
#include "../TransferFiles/MediaMonitoring.h"
#include "../TransferFiles/transfer_process_v2.h"

#include "../DeviceLayout.h"
#include "AuthorizationGate.h"

// FD-7754.1 (Unit 515 F-021): the transfer-lifecycle handlers below are reachable only from the
// transfer flow, whose entry points TriggerCopyFile / DoCopyFile already require admin mode via
// RestrictionCheckPassed("CopyFile"). They were nonetheless individually ungated, so a direct
// WebSocket peer could drive select / decrypt / refresh / cancel / pause / resume without it.
// Gate each with the same "CopyFile" activity. A refusal is answered with the dedicated
// AuthorizationRefused message (never under the request's own type, whose UI handler expects
// the success payload's shape -- see AuthorizationGate::SendRefusal). No-op when the device does
// not require admin mode.
static bool TransferLifecycleAllowed(const MsgServer::Message &message) {
    if (RestrictionCheckPassed(message, "CopyFile")) {
        return true;
    }
    AuthorizationGate::SendRefusal(message, "CopyFile");
    return false;
}

void QuerySubFolderOfDestVault(MsgServer::Message message) {
    auto vaultUrl = message.inPayload["vaultUrl"].string_value();
    auto vaultApikey = message.inPayload["apikey"].string_value();
    auto vault = Vault(vaultUrl, vaultApikey);
    auto destPaths = message.inPayload["populate_dirs"].array_items();

    json11::Json::array nodes;
    json11::Json::object error;
    for (auto &dest : destPaths) {
        auto folderID = dest["id"].string_value();
        auto folder_dir = vault.GetFolder(folderID, 0, 100, error);
        auto folders = folder_dir["folders"].array_items();
        json11::Json::object node;
        json11::Json::array children;

        for (auto &e : folders) {
            json11::Json::object item;
            item["id"] = e["folder_id"].string_value();
            item["isVault"] = true;
            item["isDir"] = true;
            item["path"] = Utils::ReplaceBackSplash(e["path"].string_value()); // convert path from: "fd-2406\\media" => "fd-2406/media"
            item["label"] = Utils::LableForPath(e["path"].string_value(), '\\');
            children.push_back(item);
        }
        node["children"] = children;
        node["id"] = folderID;
        node["isVault"] = true;
        node["isDir"] = true;
        node["path"] = dest["path"].string_value();
        node["label"] = Utils::LableForPath(dest["label"].string_value(), '\\'); /*"vault";*/
        nodes.push_back(node);
    }

    message.outPayload["node_list"] = nodes;
    message.Send();
}

void QuerySubFolderOfDestLocally(MsgServer::Message message) {
    auto destPaths = message.inPayload["populate_dirs"].array_items();
    json11::Json::array nodes;
    for (auto &dst : destPaths) {
        if (!IsDir(dst["id"].string_value())) {
            continue;
        }
        json11::Json::object node;
        std::experimental::filesystem::directory_iterator dir_iter(dst["id"].string_value());
        json11::Json::array children;
        for (auto dir_entry : dir_iter) {
            auto path = dir_entry.path().string();
            if (IsDir(path)) {
                json11::Json::object tmp;
                tmp["id"] = path;
                tmp["isDir"] = true;
                tmp["label"] = Utils::LableForPath(path);
                children.push_back(tmp);
            }
        }

        node["children"] = children;
        node["id"] = dst["id"].string_value();
        node["isDir"] = true;
        node["label"] = Utils::LableForPath(dst.string_value());
        nodes.push_back(node);
    }
    message.outPayload["node_list"] = nodes;
    message.Send();
}

void QuerySubFoldersAndFilesOfSrc(MsgServer::Message message) {
    if (!DriveFSM::Instance().Request<void>(ePrepareTransfer, [&message]() {
            auto srcPaths = message.inPayload["populate_dirs"].array_items();
            json11::Json::array nodes;
            auto mediaMonitor = TransferFiles::MediaMonitoringObserver::Instance().MediaMonitorIns();
            for (auto &src : srcPaths) {
                if (!IsDir(src.string_value())) {
                    continue;
                }
                json11::Json::object node;
                std::experimental::filesystem::directory_iterator dir_iter(src.string_value());
                json11::Json::array children;
                for (auto dir_entry : dir_iter) {
                    auto path = dir_entry.path().string();
                    if (IsDir(path)) {
                        path = Filesystem::EnsurePathEnding(path);
                    }
                    if (mediaMonitor->IsIncluded(path)) {
                        json11::Json::object tmp;
                        tmp["id"] = path;
                        tmp["isDir"] = IsDir(path);
                        tmp["label"] = Utils::LableForPath(path);
                        children.push_back(tmp);
                    }
                }

                node["children"] = children;
                node["id"] = src.string_value();
                node["isDir"] = true;
                node["label"] = Utils::LableForPath(src.string_value());
                nodes.push_back(node);
            }

            message.outPayload["node_list"] = nodes;
            message.Send();
        })) {
        message.outPayload = json11::Json::object{ { "error", "Internal error, no copy file session found" } };
        message.Send();
        return;
    }
}

void TriggerCopyFile(MsgServer::Message message) {
    if (!TransferLifecycleAllowed(message))
        return; // FD-7754.3 (QA N3): answer the refusal like the lifecycle handlers do
    alwaysLogAsInfo("TriggerCopyFile", 0, Utils::RedactSecretsForLog(message.inPayload));
    {
        auto tmp_msg = message;
        tmp_msg.type = "TriggerCopyFile_early";
        tmp_msg.Send();
    }
    DriveFSM::Instance().Request<void>(eTrigger, [&message]() {
        auto sessionUuid = message.inPayload["uuid"].string_value(); // report name or uuid
        auto pScanSession = SessionManager::Instance().GetScanSession(sessionUuid);
        if ((SessionManager::Instance().GetScanSessionsCount() == 0) || (pScanSession == nullptr)) {
            message.outPayload["success"] = false;
            message.outPayload["error"] = "Internal error, cannot transfer clean files";
            message.Send();
            return;
        }
        // FD-7991: the selected report's session, not CurrentScan() — the user may transfer from an older report
        auto mediaMonitor = TransferFiles::MediaMonitoringObserver::Instance().MediaMonitorIns(pScanSession->ScanPath());
        auto retObject = mediaMonitor->GetAvailableSrcAndDestDirectory(pScanSession->Uuid(), message.inPayload["isCleansing"].bool_value());

        auto validateStatus = retObject["vault_servers"].object_items();
        if (validateStatus["connected_vault_servers"].array_items().size() != 0) {
            auto updatedVaultMsg = message;
            updatedVaultMsg.type = "UpdateVaultServer";
            updatedVaultMsg.outPayload.clear();
            updatedVaultMsg.outPayload["vault_servers"] = validateStatus["validated_vaults"].array_items();
            updatedVaultMsg.Send();
        }
        message.outPayload["vault_servers"] = validateStatus["validated_vaults"].array_items();
        message.outPayload["clean_files"] = retObject["clean_files"].array_items();
        message.outPayload["usb_dest"] = retObject["usb_dest"].array_items();
        message.outPayload["success"] = true;
        message.Send();
    });
}

void SelectUSB(MsgServer::Message message) {
    if (!TransferLifecycleAllowed(message))
        return;
    alwaysLogAsInfo("SelectUSB", 0, Utils::RedactSecretsForLog(message.inPayload));
    DriveFSM::Instance().Request<void>(ePrepareTransfer, [&message]() {
        auto deviceName = message.inPayload["device_name"].string_value();
        auto mediaMonitor = TransferFiles::MediaMonitoringObserver::Instance().MediaMonitorIns();
        auto retObject = mediaMonitor->GetSelectedUsbDirectoryTree(deviceName);
        message.outPayload = retObject.object_items();
        message.Send();
    });
}

void SelectVault(MsgServer::Message message) {
    if (!TransferLifecycleAllowed(message))
        return;
    alwaysLogAsInfo("SelectVault", 0, Utils::RedactSecretsForLog(message.inPayload)); // FD-7754: carries the Vault API key
    DriveFSM::Instance().Request<void>(ePrepareTransfer, [&message]() {
        auto url = message.inPayload["url"].string_value();
        auto apikey = message.inPayload["apikey"].string_value();
        auto mediaMonitor = TransferFiles::MediaMonitoringObserver::Instance().MediaMonitorIns();
        auto retObject = mediaMonitor->GetSelectedVaultDirectoryTree(url, apikey);
        message.outPayload = retObject.object_items();
        message.Send();
    });
}

void QuerySubFolderOfDest(MsgServer::Message message) {
    if (!DriveFSM::Instance().Request<void>(ePrepareTransfer, [&message]() {
            if (message.inPayload["copy_to_vault"].bool_value()) {
                QuerySubFolderOfDestVault(message);
            } else {
                QuerySubFolderOfDestLocally(message);
            }
        })) {
        message.outPayload = json11::Json::object{ { "error", "Internal error, no copy file session found" } };
        message.Send();
        return;
    }
}

void RefreshMediaList(MsgServer::Message message) {
    if (!TransferLifecycleAllowed(message))
        return;
    DriveFSM::Instance().Request<void>(ePrepareTransfer, [&message]() {
        auto mediaMonitor = TransferFiles::MediaMonitoringObserver::Instance().MediaMonitorIns();
        // re-detect so USB drives inserted while the popup was closed are picked up
        mediaMonitor->RescanUsbDestinations();
        mediaMonitor->SendAvailableMediaList();
    });
}

void CancelCopyFile(MsgServer::Message message) {
    if (!TransferLifecycleAllowed(message))
        return;
    alwaysLogAsInfo("CancelCopyFile", 0, {});
    if (TransferFiles::TransferFileObserver::Instance().TransferFileIns()) {
        TransferFiles::TransferFileObserver::Instance().TransferFileIns()->NotifPtr()->Cancel();
        TransferFiles::TransferFileObserver::Instance().TransferFileIns()->GetProcessImpl()->Cancel();
    }
    DriveFSM::Instance().Request<void>(eCancel);
    Engine::Instance()->ResumeArchive();

    message.outPayload["success"] = true;
    message.Send();
}

std::pair<std::string, std::string> RecoveryPath(json11::Json::object iter_obj) {
    auto containComma = [](const std::string &path) -> bool {
        return path.find(",") != std::string::npos;
    };
    if (iter_obj.empty()) {
        return {};
    }
    auto src_uuid = iter_obj["src_uuid"].string_value();
    auto dst_uuid = iter_obj["dst_uuid"].string_value();
    auto src_path = iter_obj["src_path"].string_value();
    auto dst_path = iter_obj["dst_path"].string_value();

    src_path = containComma(src_path) ? ("\"" + src_path + "\"") : src_path;
    dst_path = containComma(dst_path) ? ("\"" + dst_path + "\"") : dst_path;
    return { src_path, dst_path };
}

void add_to_zip_rpt(const std::string &rpt_name) {
    auto zip_rpt = mdd::DeviceLayout::Data("reports/" + ReportManager::Instance().CurrentReport()->GetSelectedReportName() + "_post_action.zip");
    // FD-8570: zip runs without a shell. The selected report name may carry a quote, `;` or a
    // space (IsValidReportName allows them), and rpt_name is built from the request's uuid and
    // fileType; the old command line took both unquoted.
    std::string output;
    if (ReportFiles::RunCommand({ "zip", "-uj", zip_rpt, rpt_name }, output)) {
        alwaysLogAsError(simple_format("Cannot zip post action csv rpt, err: %", output), 0, {});
    }
    Utils::RemoveFile(rpt_name);
}

void create_post_action_rpt(const std::string &actionid) {
    std::fstream fout;
    auto rpt_name = PostActionDatabase::Instance().GetRptName();
    fout.open(rpt_name, ios::out);
    /* 1st row: column name */
    //std::vector<std::string> column_names{ "Start Time", "Stop Time", "Total Files", "Verified", "Failed", "Source UUID", "Destination UUID", "Destination URL", "Zipname", "Source Path", "Destination Path", "State", "Deleted" };
    std::vector<std::string> column_names{ "Start Time", "Stop Time", "Total Files", "Verified", "Failed", "Source UUID", "Source Path", "State", "Deleted" };
    std::string col_str{};
    for (const auto &name : column_names) {
        col_str += (name + ", ");
    }
    col_str.erase(col_str.end() - 2, col_str.end());
    fout << col_str << std::endl;

    auto all_files = PostActionDatabase::Instance().GetAllFiles(actionid).array_items();
    int verified_files = PostActionDatabase::Instance().GetTotalFilesByState(actionid, { PostActionDatabase::states[PostActionDatabase::State::VERIFIED] });
    int total_files = all_files.size();
    int failed_files = total_files - verified_files;

    auto summary = PostActionDatabase::Instance().GetSummaryInfoBySession(actionid).array_items();
    std::string start_time, stop_time, zipname;
    if (summary.size() > 0) {
        time_t start = summary[0]["start_time"].int_value();
        time_t stop = summary[0]["stop_time"].int_value();
        zipname = summary[0]["zipname"].string_value();
        std::string start_time, stop_time;
        if (!Utils::GetStringFromCtime(start, start_time)) {
            alwaysLogAsError("Cannot convert start time to string", 0, {});
        }
        if (!Utils::GetStringFromCtime(stop, stop_time)) {
            alwaysLogAsError("Cannot convert stop time to string", 0, {});
        }
        // start_time = start_time.substr(0, start_time.size() - 1);
        // stop_time = stop_time.substr(0, stop_time.size() - 1);
    }

    if (all_files.size() > 0) {
        auto iter = all_files.begin();
        auto first_obj = iter->object_items();
        auto src_dst = RecoveryPath(first_obj);

        fout << start_time << ", "
             << stop_time << ", "
             << std::to_string(total_files) << ", "
             << std::to_string(verified_files) << ", "
             << std::to_string(failed_files) << ", "
             << first_obj["src_uuid"].string_value() << ", "
             //  << first_obj["dst_uuid"].string_value() << ", "
             //  << first_obj["dst_url"].string_value() << ", "
             //  << zipname << ", "
             << src_dst.first << ", "
             //  << src_dst.second << ", "
             << first_obj["state"].string_value() << ", "
             << (first_obj["deleted"].int_value() ? "yes" : "")
             << std::endl;

        iter++;
        while (iter != all_files.end()) {
            auto iter_obj = iter->object_items();
            auto src_dst = RecoveryPath(iter_obj);

            fout << ""
                 << ", "
                 << ""
                 << ", "
                 << ""
                 << ", "
                 << ""
                 << ", "
                 << ""
                 << ", "
                 << iter_obj["src_uuid"].string_value() << ", "
                 //  << iter_obj["dst_uuid"].string_value() << ", "
                 //  << iter_obj["dst_url"].string_value() << ", "
                 //  << zipname << ", "
                 << src_dst.first << ", "
                 //  << src_dst.second << ", "
                 << iter_obj["state"].string_value() << ", "
                 << (iter_obj["deleted"].int_value() ? "yes" : "")
                 << std::endl;
            iter++;
        }
    } else {
        fout << start_time << ", "
             << stop_time << ", "
             << std::to_string(total_files) << ", "
             << std::to_string(verified_files) << ", "
             << std::to_string(failed_files) << ", "
             << ""
             << ", "
             //  << ""
             //  << ", "
             //  << ""
             //  << ", "
             //  << ""
             //  << ", "
             << ""
             << ", "
             //  << ""
             //  << ", "
             << ""
             << ", "
             << ""
             << std::endl;
    }
    fout.close();

    add_to_zip_rpt(rpt_name);
}

bool InsertPostActionDbToReport() {
    auto cur_rpt_name = ReportManager::Instance().CurrentReport()->GetSelectedReportName();
    if (!ReportManager::Instance().CurrentReport()->InsertPostActionDbToRpt()) {
        alwaysLogAsError("Cannot insert post action db into report", 0, cur_rpt_name);
        return false;
    }
    alwaysLogAsError("insert post action db into report ok", 0, cur_rpt_name);
    return ReportManager::Instance().RefreshMountPoint(cur_rpt_name);
}

void DoCopyFile(MsgServer::Message message) {
    if (!TransferLifecycleAllowed(message))
        return; // FD-7754.3 (QA N3): answer the refusal like the lifecycle handlers do
    alwaysLogAsInfo("DoCopyFile", 0, Utils::RedactSecretsForLog(message.inPayload)); // FD-7754: carries the archive password and the Vault API key
    DriveFSM::Instance().Request<void>(eTransfer, [&]() {
        auto url = message.inPayload["vaultUrl"].string_value();
        auto transfer_to_vault = message.inPayload["transfer_to_vault"].bool_value();

        {
            FileTypes fileTypes;
            fileTypes.push_back(message.inPayload["fileType"].string_value());
            /* have multi post aciton after a scan session */
            auto post_action_id = Utils::MakeUuid();
            PostActionDatabase::Instance().SetUuid(post_action_id);
            auto start_time = duration_cast<seconds>(system_clock::now().time_since_epoch()).count();
            auto report_uuid = message.inPayload["uuid"].string_value();
            auto host_name = Utils::GetSystemHostname();
            alwaysLogAsError(simple_format("saved: %", host_name), 0, {});
            PostActionDatabase::Instance().InsertSummaryInfo(post_action_id, start_time, start_time, report_uuid, host_name);
            int cnt = 0;
            auto tranfer_rpt_name = simple_format("%_%", report_uuid, *fileTypes.begin());
            while (fs::exists(PostActionDatabase::Instance().MakeFullPath(tranfer_rpt_name))) {
                cnt++;
                tranfer_rpt_name = simple_format("%_%_%", report_uuid, *fileTypes.begin(), std::to_string(cnt));
            }
            PostActionDatabase::Instance().SetRptName(tranfer_rpt_name);
        }

        // Set Response connection
        WaitingResponse::Instance().SetConnection(message.connection);

        // Instance copy to vault or USB
        bool preTransfer;
        if (!transfer_to_vault) {
            preTransfer = TransferFiles::TransferFileObserver::Instance().TransferToUsb(message);
        } else {
            preTransfer = TransferFiles::TransferFileObserver::Instance().TransferToVault(message);
        }
        if (!preTransfer) {
            std::thread([]() {
                DriveFSM::Instance().Request<void>(eCancel, []() {
                });
            }).detach();

            message.type = "CopyingError";
            message.outPayload["error_header"] = "Copying is interrupted";
            message.outPayload["error_msg"] = "Copying is interrupted";
            message.Send();
            return;
        }

        std::thread([message]() {
            if (TransferFiles::TransferFileObserver::Instance().TransferFileIns()->GetProcessImpl()->Process()) {
                {
                    auto stop_time = duration_cast<seconds>(system_clock::now().time_since_epoch()).count();
                    auto post_action_id = PostActionDatabase::Instance().GetUuid();
                    PostActionDatabase::Instance().UpdateStoptime(post_action_id, stop_time);
                    create_post_action_rpt(post_action_id);
                    /* FD-5460: surface the deleted files in the scan report
                     * files (txt/pdf/json) instead of only the post-action zip. */
                    const json11::Json inPayload(message.inPayload);
                    if (inPayload["delete_file"].bool_value()) {
                        PostActionReport::AmendReportsWithDeletedFiles(inPayload["uuid"].string_value());
                    }
                }
                DriveFSM::Instance().Request<void>(eDone, []() {
                    ReportManager::Instance().CurrentReport()->ClearReportCache();
                    InsertPostActionDbToReport();
                    Engine::Instance()->ResumeArchive();
                });
            }
        }).detach();
    });
}

void PauseCopyFile(MsgServer::Message message) {
    if (!TransferLifecycleAllowed(message))
        return;
    alwaysLogAsInfo("PauseCopyFile", 0, {});
    if (!DriveFSM::Instance().Request<void>(ePause, [&message]() {
            message.Send();
        })) {
        message.outPayload = json11::Json::object{ { "error", "Internal error, no copy file session found" } };
        message.Send();
        return;
    }
}

void ResumeCopyFile(MsgServer::Message message) {
    if (!TransferLifecycleAllowed(message))
        return;
    alwaysLogAsInfo("ResumeCopyFile", 0, {});
    if (!DriveFSM::Instance().Request<void>(eUnpause, [&message]() {
            message.Send();
        })) {
        message.outPayload = json11::Json::object{ { "error", "Internal error, no copy file session found" } };
        message.Send();
        return;
    } else {
        auto done = TransferFiles::TransferFileObserver::Instance().TransferFileIns()->GetProcessImpl()->IsDone() && TransferFiles::TransferFileObserver::Instance().TransferFileIns()->GetProcessImpl()->IsPostProcessDone();
        if (done) {
            DriveFSM::Instance().Request<void>(eDone, []() {});
        }
    }
}

void DecryptAndMountDevice(MsgServer::Message message) {
    if (!TransferLifecycleAllowed(message))
        return;
    DriveFSM::Instance().Request<void>(ePrepareTransfer, [&message]() {
        auto mediaMonitor = TransferFiles::MediaMonitoringObserver::Instance().MediaMonitorIns();
        auto status = mediaMonitor->DecryptAndMountUSB(message.inPayload);
        message.outPayload = status.object_items();
        message.Send();
    });
}

void SelectTransferType(MsgServer::Message message) {
    if (!TransferLifecycleAllowed(message))
        return;
    DriveFSM::Instance().Request<void>(ePrepareTransfer, [&message]() {
        auto mediaMonitor = TransferFiles::MediaMonitoringObserver::Instance().MediaMonitorIns();
        // TBD: UI will support only 1 type at the same time
        std::string fileType;
        auto typeArr = message.inPayload["type"].array_items();
        fileType = typeArr.at(0).string_value();
        message.outPayload["source_dir"] = mediaMonitor->SetSelectTransferType(fileType);
        message.outPayload["success"] = true;
        message.Send();
    });
}
