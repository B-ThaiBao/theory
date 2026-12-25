#include "DriveFSM.h"
#include "transfer_file_observer.h"

template <class T>
void DriveFSM::BuildObserver(States states) {
    for (auto s : states) {
        T::Instance().AddState(s);
    }
    RegisterObserver(&T::Instance());
}

json11::Json::object DriveFSM::CreateBaseStates() {
    const static std::string START = "START";
    const static std::string IDLE = "IDLE";
    const static std::string DEAD = "DEAD";
    const static std::string PREPARE_TRANSFER = "PREPARE_TRANSFER";
    const static std::string SCAN = kStateScan;
    const static std::string UPGRADE = "UPGRADE";
    const static std::string UPDATE_ENGINE = kStateUpdateEngine;
    const static std::string INACTIVATED = "INACTIVATED";
    const static std::string CREATE_WORKFLOW = "CREATE_WORKFLOW";
    const static std::string PROCESS_TRANSFER = "PROCESS_TRANSFER";
    const static std::string PAUSE_TRANSFER = "PAUSE_TRANSFER";
    const static std::string PREPARE_VAULT_DEPUTY = "PREPARE_VAULT_DEPUTY";
    const static std::string PROCESS_VAULT_DEPUTY = "PROCESS_VAULT_DEPUTY";
    const static std::string PAUSE_VAULT_DEPUTY = "PAUSE_VAULT_DEPUTY";
    const static std::string PREPARE_RESTORATION = "PREPARE_RESTORATION";
    const static std::string PROCESS_RESTORE = "PROCESS_RESTORE";
    const static std::string PAUSE_RESTORATION = "PAUSE_RESTORATION";
    const static std::string DISK_CLEANUP = kStateDiskCleanup;
    const static std::string SCAN_FINALIZING = kStateScanFinalizing;

    auto idle = new State(IDLE);
    auto scan = new State(SCAN);
    auto upgrade = new State(UPGRADE);

    // State* copyFile = new State("COPY_FILE");
    auto prepare_transfer = new State(PREPARE_TRANSFER);
    auto process_transfer = new State(PROCESS_TRANSFER);
    auto pause_transfer = new State(PAUSE_TRANSFER);

    auto createWorkflow = new State(CREATE_WORKFLOW);
    auto dead = new State(DEAD);

    auto update_engine = new EventHandlerState(UPDATE_ENGINE);
    update_engine->AddHandler("TriggerScan", []() {
        WarningNotification("Engine and technology update is not completed. Could not start scan!").Action();
    });
    auto inactivated = new EventHandlerState(INACTIVATED);
    inactivated->AddHandler("DownloadUpgrade", [] {
        WarningNotification("This drive is not activated. Please activate first and try upgrading again.").Action();
    });

    // states for vault deputy scanning
    auto prepare_deputy = new State(PREPARE_VAULT_DEPUTY);
    auto process_deputy = new State(PROCESS_VAULT_DEPUTY);
    auto pause_deputy = new State(PAUSE_VAULT_DEPUTY);

    // state for restore
    auto prepare_restore = new State(PREPARE_RESTORATION);
    auto restore = new State(PROCESS_RESTORE);
    auto pause_restore = new State(PAUSE_RESTORATION);
    auto disk_cleanup = new State(DISK_CLEANUP);
    auto scan_finalizing = new State(SCAN_FINALIZING);

    AddState(idle);
    AddState(inactivated);
    AddState(scan);
    AddState(upgrade);
    AddState(update_engine);
    AddState(prepare_transfer);
    AddState(process_transfer);
    AddState(pause_transfer);
    AddState(createWorkflow);
    AddState(prepare_deputy);
    AddState(process_deputy);
    AddState(pause_deputy);
    AddState(dead);
    AddState(prepare_restore);
    AddState(restore);
    AddState(pause_restore);
    AddState(disk_cleanup);
    AddState(scan_finalizing);

    /* FD-8590: forensic collection runs beside the machine. It reads the host's media and writes the
     * investigator's USB, never MD Core, so it may begin while an engine update holds UPDATE_ENGINE and
     * an update may begin and end while it runs. A scan needs both the media and MD Core, so it stays
     * refused until the collection ends; so does everything else that leaves IDLE. */
    AddActivity(aForensicCollection, { IDLE, UPDATE_ENGINE });
    OnActivityRefusal(aForensicCollection, "TriggerScan", []() {
        WarningNotification("Forensic collection is in progress. Could not start scan!").Action();
    });

    /* FD-8683 (QA follow-up, v4.4.12.16227): the hash-database cleanup a settings save or revert
     * fires is the same shape. It clears hash_cache/ and the skip-by-hash list -- databases no
     * engine update reads or writes -- so it may begin while an update holds UPDATE_ENGINE, and
     * the update may begin and finish while it runs (QA: reset to default during an engine update
     * must clear the lists as it does when idle, not defer them behind the machine's state). A scan
     * is what consults those databases, so it -- and everything else that leaves IDLE or
     * UPDATE_ENGINE -- stays refused until the cleanup ends. */
    AddActivity(aHashDatabaseCleanup, { IDLE, UPDATE_ENGINE }, { aUnfinishedCancel });

    /* FD-7094: see DriveFSM.h. Both leave the drive to everything that does not touch scan-owned data; what they keep
     * out is the states missing here. */
    const std::set<std::string> beside_scan_data{ START, DEAD, IDLE, UPGRADE, UPDATE_ENGINE, INACTIVATED, CREATE_WORKFLOW, PREPARE_TRANSFER, PROCESS_TRANSFER,
        PAUSE_TRANSFER, PREPARE_VAULT_DEPUTY, PROCESS_VAULT_DEPUTY, PAUSE_VAULT_DEPUTY, PREPARE_RESTORATION, PROCESS_RESTORE, PAUSE_RESTORATION, SCAN_FINALIZING };
    AddActivity(aUnfinishedCancel, beside_scan_data); // no SCAN, no DISK_CLEANUP
    auto with_scan = beside_scan_data;
    with_scan.insert(SCAN);
    AddActivity(aScanBaselinePending, with_scan); // no DISK_CLEANUP

    BuildObserver<TransferFiles::MediaMonitoringObserver>({ prepare_transfer, process_transfer, pause_transfer });
    BuildObserver<TransferFiles::TransferFileObserver>({ process_transfer, pause_transfer });
    BuildObserver<RestorationFiles::RestorationObserver>({ restore, pause_restore });

    return json11::Json::object{
        { START, json11::Json::object{ //state with these events belong to
                         { "Start", IDLE } } }, //event name: next state name
        { IDLE, json11::Json::object{ { "WrongDrive", DEAD }, { "TriggerScanWithWorkflow_1", SCAN }, // eventname_output, next state
                        { "TriggerScanWithWorkflow_0", IDLE }, { "TriggerScan_1", SCAN }, { "TriggerScan_0", IDLE }, { "DownloadUpgrade", UPGRADE }, { "DeactivateLicense", INACTIVATED }, { eTrigger, PREPARE_TRANSFER }, { "CreateWorkflow", CREATE_WORKFLOW }, //same with TriggerCopyFile
                        { "TriggerEngineUpdate", UPDATE_ENGINE }, { ePrepareDeputy, PREPARE_VAULT_DEPUTY }, { eTriggerRestore, PREPARE_RESTORATION }, { eRWCheck, IDLE }, { eStartDiskCleanup, DISK_CLEANUP }, { eResumeCancelledScan, SCAN_FINALIZING } } },
        { SCAN, json11::Json::object{ { "QueryScan", SCAN }, { "IntegrityCheck", SCAN }, { "PauseScan", SCAN }, { "UnpauseScan", SCAN }, { "CancelScan", SCAN_FINALIZING }, { "DoneScan", IDLE } } }, { SCAN_FINALIZING, json11::Json::object{ { eFinishCancelledScan, IDLE } } }, { DISK_CLEANUP, json11::Json::object{ { eFinishDiskCleanup, IDLE } } }, { UPGRADE, json11::Json::object{ { "CancelUpgrade", IDLE }, { "DoneUpgrade", IDLE } } }, { UPDATE_ENGINE, json11::Json::object{ { "DoneUpdateEngine", IDLE } } }, { INACTIVATED, json11::Json::object{
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                    { "AttemptActivateLicense", INACTIVATED },
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                    { "ActivatedLicense", IDLE },
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                    { "WrongDrive", DEAD },
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                            } }, //request when core license info is up
        { PREPARE_TRANSFER, json11::Json::object{ { eCancel, IDLE }, { eTransfer, PROCESS_TRANSFER }, { ePrepareTransfer, PREPARE_TRANSFER } } }, { PROCESS_TRANSFER, json11::Json::object{ { eProcess, PROCESS_TRANSFER }, { eDone, IDLE }, { eCancel, IDLE }, { ePause, PAUSE_TRANSFER } } }, { PAUSE_TRANSFER, json11::Json::object{ { eUnpause, PROCESS_TRANSFER }, { eCancel, IDLE } } }, { CREATE_WORKFLOW, json11::Json::object{ { "DoneCreateWorkflow", IDLE } } }, { PREPARE_VAULT_DEPUTY, json11::Json::object{ { "Exit", IDLE }, { eProcess, PROCESS_VAULT_DEPUTY } } }, { PROCESS_VAULT_DEPUTY, json11::Json::object{ { eTransfer, PROCESS_VAULT_DEPUTY }, { eDone, IDLE }, { eCancel, PREPARE_VAULT_DEPUTY }, { ePause, PAUSE_VAULT_DEPUTY } } }, { PREPARE_RESTORATION, json11::Json::object{ { eCancel, IDLE }, { eRestore, PROCESS_RESTORE }, { eTriggerRestore, PREPARE_RESTORATION } } }, { PROCESS_RESTORE, json11::Json::object{ { eProcess, PROCESS_RESTORE }, { eDone, PREPARE_RESTORATION }, { eCancel, IDLE }, { ePause, PAUSE_RESTORATION } } }, { PAUSE_RESTORATION, json11::Json::object{ { eUnpause, PROCESS_RESTORE }, { eCancel, IDLE } } }
    };
}
