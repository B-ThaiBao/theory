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
    const static std::string SCAN = "SCAN";
    const static std::string UPGRADE = "UPGRADE";
    const static std::string UPDATE_ENGINE = "UPDATE_ENGINE";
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
    const static std::string RESET_HASHDB = "RESET_HASHDB";
    const static std::string FORENSIC_COLLECTION = "FORENSIC_COLLECTION";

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
        WarningNotification("Update engine is not completed. Could not start scan!").Action();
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
    auto reset_hashdb = new State(RESET_HASHDB);

    // Forensic collection: scanning is blocked while capture is in progress.
    auto forensic_collection = new EventHandlerState(FORENSIC_COLLECTION);
    forensic_collection->AddHandler("TriggerScan", []() {
        WarningNotification("Forensic collection is in progress. Could not start scan!").Action();
    });
    forensic_collection->AddHandler("TriggerScanWithWorkflow", []() {
        WarningNotification("Forensic collection is in progress. Could not start scan!").Action();
    });
    forensic_collection->AddHandler("TriggerCustomScan", []() {
        WarningNotification("Forensic collection is in progress. Could not start scan!").Action();
    });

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
    AddState(reset_hashdb);
    AddState(forensic_collection);

    BuildObserver<TransferFiles::MediaMonitoringObserver>({ prepare_transfer, process_transfer, pause_transfer });
    BuildObserver<TransferFiles::TransferFileObserver>({ process_transfer, pause_transfer });
    BuildObserver<RestorationFiles::RestorationObserver>({ restore, pause_restore });

    return json11::Json::object{
        { START, json11::Json::object{ //state with these events belong to
                         { "Start", IDLE } } }, //event name: next state name
        { IDLE, json11::Json::object{ { "WrongDrive", DEAD }, { "TriggerScanWithWorkflow_1", SCAN }, // eventname_output, next state
                        { "TriggerScanWithWorkflow_0", IDLE }, { "TriggerScan_1", SCAN }, { "TriggerScan_0", IDLE }, { "DownloadUpgrade", UPGRADE }, { "DeactivateLicense", INACTIVATED }, { eTrigger, PREPARE_TRANSFER }, { "CreateWorkflow", CREATE_WORKFLOW }, //same with TriggerCopyFile
                        { "TriggerEngineUpdate", UPDATE_ENGINE }, { ePrepareDeputy, PREPARE_VAULT_DEPUTY }, { eTriggerRestore, PREPARE_RESTORATION }, { eRWCheck, IDLE }, { eResetHashDb, RESET_HASHDB }, { "StartForensicCollection", FORENSIC_COLLECTION } } },
        { SCAN, json11::Json::object{ { "QueryScan", SCAN }, { "IntegrityCheck", SCAN }, { "PauseScan", SCAN }, { "UnpauseScan", SCAN }, { "CancelScan", IDLE }, { "DoneScan", IDLE } } }, { UPGRADE, json11::Json::object{ { "CancelUpgrade", IDLE }, { "DoneUpgrade", IDLE } } }, { UPDATE_ENGINE, json11::Json::object{ { "DoneUpdateEngine", IDLE } } }, { INACTIVATED, json11::Json::object{
                                                                                                                                                                                                                                                                                                                                                                                    { "AttemptActivateLicense", INACTIVATED },
                                                                                                                                                                                                                                                                                                                                                                                    { "ActivatedLicense", IDLE },
                                                                                                                                                                                                                                                                                                                                                                                    { "WrongDrive", DEAD },
                                                                                                                                                                                                                                                                                                                                                                            } }, //request when core license info is up
        { PREPARE_TRANSFER, json11::Json::object{ { eCancel, IDLE }, { eTransfer, PROCESS_TRANSFER }, { ePrepareTransfer, PREPARE_TRANSFER } } }, { PROCESS_TRANSFER, json11::Json::object{ { eProcess, PROCESS_TRANSFER }, { eDone, IDLE }, { eCancel, IDLE }, { ePause, PAUSE_TRANSFER } } }, { PAUSE_TRANSFER, json11::Json::object{ { eUnpause, PROCESS_TRANSFER }, { eCancel, IDLE } } }, { CREATE_WORKFLOW, json11::Json::object{ { "DoneCreateWorkflow", IDLE } } }, { PREPARE_VAULT_DEPUTY, json11::Json::object{ { "Exit", IDLE }, { eProcess, PROCESS_VAULT_DEPUTY } } }, { PROCESS_VAULT_DEPUTY, json11::Json::object{ { eTransfer, PROCESS_VAULT_DEPUTY }, { eDone, IDLE }, { eCancel, PREPARE_VAULT_DEPUTY }, { ePause, PAUSE_VAULT_DEPUTY } } }, { PREPARE_RESTORATION, json11::Json::object{ { eCancel, IDLE }, { eRestore, PROCESS_RESTORE }, { eTriggerRestore, PREPARE_RESTORATION } } }, { PROCESS_RESTORE, json11::Json::object{ { eProcess, PROCESS_RESTORE }, { eDone, PREPARE_RESTORATION }, { eCancel, IDLE }, { ePause, PAUSE_RESTORATION } } }, { PAUSE_RESTORATION, json11::Json::object{ { eUnpause, PROCESS_RESTORE }, { eCancel, IDLE } } }, { RESET_HASHDB, json11::Json::object{ { eDoneResetHashDb, IDLE } } }, { FORENSIC_COLLECTION, json11::Json::object{ { "DoneForensicCollection", IDLE }, { "CancelForensicCollection", IDLE } } }
    };
}
