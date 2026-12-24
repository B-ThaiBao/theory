#pragma once

#include "../WorkFlow.h"

json11::Json::object CreateUniqueScanPaths(json11::Json::array scanPaths);
void CreateWorkFlow_caller(MsgServer::Message message) {
    auto error_msg = [&message](std::string msg) {
        message.outPayload["success"] = false;
        message.outPayload["error"] = msg;
        message.Send();
    };

    auto report_name = message.inPayload["uuid"].string_value();
    alwaysLogAsInfo(simple_format("CreateWorkFlow for report: %", report_name), 0, {});
    auto workflow_name = trim(message.inPayload["workflow_name"].string_value());
    if (workflow_name.empty()) {
        error_msg("White-space workflow name is not permitted");
        return;
    }

    {
        auto workflows = ScannedWorkFlow::Instance().GetAllProfiles().array_items();
        auto iter = std::find_if(workflows.begin(), workflows.end(), [&workflow_name](auto &ele) {
            return ele["name"].string_value() == workflow_name;
        });
        if (workflows.end() != iter) {
            error_msg(simple_format("The workflow name: % already exist", workflow_name));
            return;
        }
    }

    // if: report already has workflow => overwrite it
    // else: add workflow into report
    auto task_id = Utils::now_string();
    auto rpt_instance_ptr = ReportManager::Instance().RptInstance(report_name, task_id);
    auto scan_uuid = rpt_instance_ptr->GetUUID();
    auto workflowId = rpt_instance_ptr->GetWorkflow(scan_uuid)["id"].string_value();
    if (scan_uuid.empty()) {
        error_msg("Internal problems, failed to create workflow for this report");
        return;
    }

    // FD-1737: if report has workflow, that workflow still exist => raise error; else overwrite
    if (!workflowId.empty() && ScannedWorkFlow::Instance().GetProfile(workflowId).has_value()) {
        error_msg("The report has workflow already, that workflow is still exist in workflows.json");
        return;
    }

    auto reportSerial = rpt_instance_ptr->GetScanById(scan_uuid)["device_info"]["serial_number"].string_value();
    if (!reportSerial.empty() && reportSerial != Utils::GetDeviceId()) {
        error_msg("Cannot create workflow for this report due to it was scanned by another machine");
        return;
    }

    auto profile = rpt_instance_ptr->GetScanSettings(scan_uuid).object_items();

    // Create target scan paths
    // CurrentScan()->SetScanPath(profile["target_path"].array_items());  // Ex: ["/media/Disk1/", "/media/Disk1/example.txt", ...]

    auto id = Utils::MakeUuid();
    profile["id"] = id;
    profile["name"] = workflow_name;
    auto scanSession = SessionManager::Instance().GetScanSession(scan_uuid);
    if (!scanSession && profile.count("uuid_target_path") == 0) {
        // old scan and not enough info to create workflow
        error_msg("Failed to create workflow for this report");
        return;
    }
    profile["wf_lookup_id"] = scanSession->GetCachedId();
    if (profile.count("uuid_target_path") == 0) {
        auto uuid_targetpaths = CreateUniqueScanPaths(rpt_instance_ptr->GetScanById(scan_uuid)["paths"].array_items());
        profile["uuid_target_path"] = uuid_targetpaths;
    }
    if (profile.count("system_serial_number") == 0) {
        profile["system_serial_number"] = Utils::GetDeviceId();
    }

    // Insert into workflows.json
    ScannedWorkFlow::Instance().AddNewProfile(profile);
    // FD-7411: hash_cache/workflow.db3 only exists when the scan ran with diff scan
    // enabled (see the SetHashDb call sites in ScanApi_impl.h). With diff scan off
    // there is nothing to publish under the new workflow id, so skip the block
    // entirely — otherwise fs::rename below fails and pops an error at the user.
    std::error_code per_scan_db_ec;
    const bool has_per_scan_db = fs::exists(fs::path("hash_cache") / "workflow.db3", per_scan_db_ec);
    if (message.inPayload["rename_workflow_db"].bool_value() && has_per_scan_db) {
        // FD: hash_cache/workflow.db3 is opened by HashDatabase in WAL mode
        // (see HashDatabase ctor), so it normally has -wal / -shm sidecars on
        // disk. A bare fs::rename of just the main file leaves those sidecars
        // behind as orphans next to the *new* <id>.db3, whose header still has
        // the WAL flag. The next scan's mdproxy then opens <id>.db3
        // OPEN_READONLY, fails to attach the missing -shm, and every
        // LookupFileHash logs "database is locked" (SQLITE_BUSY on open).
        //
        // Demote the file to journal_mode=DELETE first: that checkpoints the
        // WAL into the main DB and removes -wal/-shm, so the rename publishes
        // a self-contained file. Mirrors HashDatabase::AtomicMergeFromFile.
        std::error_code ec;
        const fs::path src = fs::path("hash_cache") / "workflow.db3";
        const fs::path dst = fs::path("hash_cache") / (id + ".db3");

        if (fs::exists(src, ec)) {
            try {
                SQLite::Database demote(src.string(), SQLite::OPEN_READWRITE);
                demote.setBusyTimeout(5000);
                demote.exec("PRAGMA wal_checkpoint(TRUNCATE)");
                demote.exec("PRAGMA journal_mode=DELETE");
            } catch (const std::exception &e) {
                alwaysLogAsError("CreateWorkFlow: failed to demote workflow.db3 from WAL",
                        0, e.what());
                // Fall through; we still try the rename + sidecar cleanup so
                // the workflow is usable. Worst case mdproxy retries the open.
            }
        }

        // Defensive: clear any sidecars left at the destination from a prior
        // aborted attempt, then any sidecars still next to the source.
        for (const auto *suffix : { "-wal", "-shm", "-journal" }) {
            fs::remove(dst.string() + suffix, ec);
        }
        alwaysLogAsInfo("[CreateWorkFlow_caller] rename workflow database", 0, json11::Json::object({ { "src", src.string() }, { "dst", dst.string() } }));
        fs::rename(src, dst, ec);
        if (ec) {
            alwaysLogAsInfo("[CreateWorkFlow_caller] failed to rename workflow database", 0, ec.message());
            error_msg("Failed to rename workflow database: " + ec.message());
        }

        // If anything survived next to the old name (e.g. demote failed), drop
        // it so it doesn't get picked up by a future "workflow.db3" writer.
        std::error_code ec2;
        for (const auto *suffix : { "-wal", "-shm", "-journal" }) {
            fs::remove(src.string() + suffix, ec2);
        }
    }
    // squashfs sqlite db as report
    auto createSuccess = rpt_instance_ptr->InsertWorkflowToReport(report_name, profile);
    if (!createSuccess) {
        error_msg("Internal problems, failed to create workflow for this report");
        return;
    }

    // send back to ui report with added workflow
    if (!rpt_instance_ptr->SelectReport(report_name, true)) {
        alwaysLogAsError(simple_format("Cannot mount % report", report_name), 0, {});
        WarningNotification(simple_format("Report % is corrupted!", report_name)).Action();
        message.Send();
        return;
    }

    // case: after scan => rename report => create workflow => should update uuid for display
    auto jsonRpt = ReportModel::PrepareWorkflowData(rpt_instance_ptr.get(), scan_uuid);
    jsonRpt["uuid"] = scanSession ? scanSession->ReportName() : report_name;
    /* SHOULD CHECK DUPLICATE */
    ReportManager::Instance().InsertEntryAfterCreateWorkflow(jsonRpt);
    ReportManager::Instance().DeleteCachedReport(report_name, "");
    auto newReport = GetReportFullScanResults(report_name);
    newReport["uuid"] = report_name;
    message.outPayload["profile_id"] = id;
    message.outPayload["success"] = true;
    message.outPayload["report"] = newReport;
    message.outPayload["report"] = newReport;
    message.outPayload["hide_popup"] = message.inPayload["rename_workflow_db"].bool_value();
    message.type = "CreateWorkFlow";
    message.Send();
    rpt_instance_ptr->RemoveTask(task_id);
    alwaysLogAsInfo("[CreateWorkFlow_caller] successful", 0, id);
}

void CreateWorkFlow(MsgServer::Message message) {
    if (!RestrictionCheckPassed(message, "CreateWF"))
        return;
    auto reqSuccess = DriveFSM::Instance().Request<void>("CreateWorkflow", std::bind(CreateWorkFlow_caller, message));
    if (reqSuccess) {
        DriveFSM::Instance().Request<void>("DoneCreateWorkflow");
    } else {
        message.outPayload["success"] = false;
        message.outPayload["error"] = "Cannot create workflow";
        message.Send();
    }
}

void ChangeWorkFlowName(MsgServer::Message message) {
    if (!RestrictionCheckPassed(message, "ChangeWFName"))
        return;
    std::string profile_id = message.inPayload["workflow_id"].string_value();
    std::string new_workflow_name = message.inPayload["new_workflow_name"].string_value();

    new_workflow_name = trim(new_workflow_name);
    if (new_workflow_name.empty()) {
        message.outPayload["updated"] = false;
        message.outPayload["error"] = "Empty name is not allowed!";
        message.Send();
        return;
    }

    auto all_workflows = ScannedWorkFlow::Instance().GetAllProfiles().array_items();
    for (const auto &workflow : all_workflows) {
        if (new_workflow_name == workflow["name"].string_value()) {
            message.outPayload["updated"] = false;
            message.outPayload["error"] = "Duplicate name is not permitted!";
            message.Send();
            return;
        }
    }

    auto maybeWorkflow = ScannedWorkFlow::Instance().GetProfile(profile_id);
    if (!maybeWorkflow.has_value()) {
        message.outPayload["updated"] = false;
        message.outPayload["error"] = "Internal error";
        message.Send();
        return;
    }
    auto workflow = maybeWorkflow.value().object_items();
    if (!ScannedWorkFlow::Instance().CheckProfileIntegrity(workflow)) {
        message.outPayload["updated"] = false;
        message.outPayload["error"] = "The profile is not integrity!";
        message.Send();
        return;
    }

    workflow["name"] = new_workflow_name;
    json11::Json::object profile_with_new_hash = ScannedWorkFlow::Instance().UpdateProfile(workflow).object_items();
    ReportManager::Instance().UpdateReport(profile_id, new_workflow_name);
    ReportManager::Instance().DeleteCachedReport("", profile_id);
    message.outPayload["updated"] = true;
    message.Send();
}

void DeleteWorkFlow(MsgServer::Message message) {
    if (!RestrictionCheckPassed(message, "DeleteWF"))
        return;
    std::string profile_id = message.inPayload["workflow_id"].string_value();
    if (profile_id.empty()) {
        message.outPayload["deleted"] = false;
        message.outPayload["error"] = "Profile id is empty!";
        message.Send();
        return;
    }
    ScannedWorkFlow::Instance().DeleteProfile(profile_id);
    ReportManager::Instance().UpdateReportList(profile_id);
    ReportManager::Instance().DeleteCachedReport("", profile_id);
    Configuration::Instance()->DeleteBaseline(profile_id);
    {
        std::error_code ec;
        fs::remove(fs::path("hash_cache") / (profile_id + ".db3"), ec);
        if (ec) {
            alwaysLogAsError("Failed to delete workflow database", 0, ec.message());
        }
    }
    message.outPayload["deleted"] = true;
    message.Send();
}

json11::Json::array GetReportVector(const std::string &profile_id, int maximum_reports, int &real_size) {
    json11::Json::array retVector;
    json11::Json::object fakeResults{
        { "uuid", "00000000-0000-0000-0000-00000000" },
        { "allowed_total", 0 },
        { "blocked_total", 0 },
        { "infected_total", 0 },
        { "dlp_total", 0 },
        { "vulnerable_total", 0 },
        { "coo_total", 0 },
        { "files_total", 0 },
        { "skipped_total", 0 }
    };

    real_size = 0;

    {
        ReportManager::Instance().GetAllReportsFromFileSystem(false); /* FD-3906 | make sure _reportList updated before using */
        for (const auto &report : ReportManager::Instance().ReportList()) {
            if (profile_id == report["workflow"]["id"].string_value()) {
                real_size++;
                if (retVector.size() < maximum_reports) {
                    retVector.push_back(report);
                }
            }
        }
    }

    while (retVector.size() < maximum_reports) {
        retVector.push_back(fakeResults);
    }

    return retVector;
}

void GetAllWorkFlow(MsgServer::Message message) {
    json11::Json::array workflows = ScannedWorkFlow::Instance().GetAllProfiles().array_items();
    for (auto &workflow : workflows) {
        int real_size = 0;
        std::string profile_id = workflow["id"].string_value();
        json11::Json::object profile;
        profile["id"] = workflow["id"].string_value();
        profile["name"] = workflow["name"].string_value();
        profile["reports"] = GetReportVector(profile_id, 10, real_size);
        profile["reports_count"] = real_size;
        workflow = profile;
    }

    message.outPayload["workflow"] = workflows;
    message.Send();
}

void ReportOfWorkFlow_caller(MsgServer::Message message) {
    std::string profile_id = message.inPayload["workflow_id"].string_value();
    std::vector<json11::Json> retReportList;

    // get baseline info from configuation
    auto all_wf_baseline = Configuration::Instance()->GetWorkflowBaseline().object_items();
    std::string report_baseline;
    for (const auto &[workflowUuid, reportName] : all_wf_baseline) {
        if (workflowUuid == profile_id) {
            report_baseline = reportName.string_value();
        }
    }

    for (const auto &report : ReportManager::Instance().ReportList()) {
        if (profile_id == report["workflow"]["id"].string_value()) {
            // FD-1734 Pin reports which are baseline to the beginning
            auto rptObj = report.object_items();
            if (rptObj["uuid"].string_value() == report_baseline) {
                rptObj["baseline"] = true;
                retReportList.push_back(std::move(rptObj));
            } else {
                rptObj["baseline"] = false;
                retReportList.push_back(std::move(rptObj));
            }
        }
    }

    // FD-5991: Ensure to show the latest reports with baseline report pinned on top if exist
    std::sort(retReportList.begin(), retReportList.end(), [](const auto &report_first, const auto &report_second) -> bool {
        if (report_first["baseline"].bool_value() && !report_second["baseline"].bool_value())
            return true;
        if (report_second["baseline"].bool_value() && !report_first["baseline"].bool_value())
            return false;
        return report_first["stop_time"].int_value() > report_second["stop_time"].int_value();
    });

    auto end = retReportList.begin();
    if (retReportList.size() >= 10) {
        std::advance(end, 10);
    } else {
        end = retReportList.end();
    }
    message.outPayload["reportList"] = json11::Json::array(retReportList.begin(), end);
    message.Send();
}

void ReportOfWorkFlow(MsgServer::Message message) {
    static RequestController<MsgServer::Message> controller(ReportOfWorkFlow_caller);
    controller.Exec(message);
}

void WorkflowSuggestedName(MsgServer::Message message) {
    auto workflowName = ReportManager::Instance().CurrentReport()->GetSelectedReportName();
    auto sessionUuid = message.inPayload["uuid"].string_value(); // report name or uuid
    // trim the datetime
    auto pos1 = workflowName.rfind('_');
    if (pos1 != std::string::npos) {
        auto pos2 = workflowName.rfind('_', pos1 - 1);
        if (pos2 != std::string::npos) {
            workflowName = workflowName.substr(0, pos2);
        }
    }
    auto workflows = ScannedWorkFlow::Instance().GetAllProfiles().array_items();
    workflowName.append("_" + std::to_string(workflows.size() + 1));
    auto iter = std::find_if(workflows.begin(), workflows.end(), [workflowName](const json11::Json &workflow) {
        return (workflow["name"].string_value() == workflowName);
    });
    if (iter != workflows.end()) // in case suggested name duplicate with exist workflow
        workflowName = workflowName.substr(0, workflowName.rfind('_') + 1).append(std::to_string(workflows.size() + 2));

    message.type = "WorkflowSuggestedName";
    message.outPayload = json11::Json::object{ { "suggestedName", workflowName } };
    message.Send();
}
