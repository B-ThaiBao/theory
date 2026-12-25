#ifndef _DRIVE_FSM_H_
#define _DRIVE_FSM_H_

#include "../../xplat/3rdparty/json11/json11.hpp"
#include "../NotificationCenter.h"
#include "FSM.h"
#include "ScanExclusion.h"

#include <atomic>
#include <chrono>
#include <stdexcept>

const std::string ePrepareTransfer = "PrepareTransfer";
const std::string eTransfer = "Transfer";
const std::string eCancel = "Cancel";
const std::string ePause = "Pause";
const std::string eUnpause = "Unpause";
const std::string eTrigger = "Trigger";
const std::string eDone = "Done";
const std::string eProcess = "Process";
const std::string ePrepareDeputy = "PrepareDeputy";
const std::string eDeputy = "Deputy";
const std::string eTriggerRestore = "TriggerRestore";
const std::string eRestore = "Restore";
const std::string eRWCheck = "RWCheck";
const std::string eStartDiskCleanup = "StartDiskCleanup";
// Not "Done...": FSM::Request matches event names by prefix, and eDone is requested by transfers.
const std::string eFinishDiskCleanup = "FinishDiskCleanup";
const std::string eFinishCancelledScan = "FinishCancelledScan";
// A cancelled scan that outlived its deadline takes the drive back to write its report (FSM/CancelledScan.h).
const std::string eResumeCancelledScan = "ResumeCancelledScan";

/* FD-7094: the two states in which the drive is held for scan-owned data outside SCAN itself.
 * DISK_CLEANUP: Clean-up is deleting data that belongs to scans (abandoned scan folders, the
 * diff-scan hash cache). SCAN_FINALIZING: a cancelled scan is still writing its report and
 * removing its own folder and hash db -- IDLE is only reached once it no longer owns anything. */
const std::string kStateScan = "SCAN";
const std::string kStateDiskCleanup = "DISK_CLEANUP";
const std::string kStateScanFinalizing = "SCAN_FINALIZING";
const std::string kStateUpdateEngine = "UPDATE_ENGINE";

/* States the drive leaves on its own once the operation holding it ends. A request refused in one
 * of them may wait for that (RequestWhenSettled). */
inline bool IsSettlingDriveState(const std::string &state) {
    return state == kStateUpdateEngine || state == kStateDiskCleanup || state == kStateScanFinalizing;
}

/* FD-8590: forensic collection is an activity beside the machine, not a state of it. */
const std::string aForensicCollection = "ForensicCollection";

/* FD-8683: the hash-database cleanup a settings save or revert fires is the same shape -- an
 * activity, not a state. It clears the scan-history and skip-by-hash databases, which nothing
 * that holds UPDATE_ENGINE reads, so it may run under an engine update; a scan is what reads
 * them, so it still refuses to begin under one. */
const std::string aHashDatabaseCleanup = "HashDatabaseCleanup";

/* FD-7094: a cancelled scan whose threads did not stop by the deadline (a scan service that no longer answers).
 * The drive is given back, so updates, transfers and the rest go on, but the scan still owns its folder, its
 * database and hash_cache/workflow.db3: while this runs no scan starts and nothing deletes scan-owned data. */
const std::string aUnfinishedCancel = "UnfinishedCancel";

/* FD-7094: a finished scan's hash_cache/workflow.db3 is not published under a workflow yet. DoneScan returns the
 * drive to IDLE before the workflow is created, and a Clean-up in that gap would delete the baseline. */
const std::string aScanBaselinePending = "ScanBaselinePending";

#define ChangeStateErrorMsg(state, event) (std::string{ "FSM change state failed, state: " } + state + ", event: " + event)
class DriveFSM : private FSM {
protected:
    DriveFSM() = default;

public:
    virtual ~DriveFSM() = default;
    DriveFSM(const DriveFSM &) = delete;
    const DriveFSM &operator=(DriveFSM) = delete;

    static DriveFSM &Instance() {
        static DriveFSM instance;
        return instance;
    }

    void Init() override {
        FSM::Init();
        this->CreateEvents();
        //this->Request("Start");
        this->Request<void>("Start");
    }

    std::string CurrentState() const {
        return this->Current()->GetName();
    }

    using FSM::ActivityRunning;
    using FSM::BeginActivity;
    using FSM::EndActivity;
    using FSM::WaitForStateChange;
    using FSM::WaitWhileActivityRunning;
    using FSM::WaitWhileIn;

    template <typename T,
            std::enable_if_t<!std::is_same<T, bool>::value, bool> = true,
            std::enable_if_t<!std::is_void<T>::value, bool> = true>
    bool Request(std::string request_name, std::function<T()> handler, std::function<std::string(T)> output) {
        auto retVal = FSM::Request<T>(request_name, handler, output);
        Report(retVal, request_name);
        return retVal;
    }

    template <typename T,
            std::enable_if_t<std::is_void<T>::value, bool> = true>
    bool Request(std::string request_name, std::function<T()> handler = []() -> T {}) {
        std::function<int()> wrapper = [handler]() -> int {
            handler();
            return 1;
        };

        std::function<std::string(int)> output = [](int) -> std::string { return ""; };
        auto retVal = FSM::Request<int>(request_name, wrapper, output);
        Report(retVal, request_name);
        return retVal;
    }

    template <typename T,
            std::enable_if_t<std::is_same<T, bool>::value, bool> = true>
    bool Request(std::string request_name, std::function<T()> handler) {
        std::function<std::string(T)> output = [](bool ret) -> std::string { return ret ? "1" : "0"; };
        auto retVal = FSM::Request<T>(request_name, handler, output);
        Report(retVal, request_name);
        return retVal;
    }

    /* Makes `request_name`, a transition out of IDLE, and hands its handler the ScanExclusion that
     * transition provides (see ScanExclusion.h). `output` is passed through to Request.
     *
     * Anything else is refused without running the handler: a request that is not IDLE's to make, or
     * one IDLE answers itself (FSM::Request runs a self-request outside its lock, so it excludes
     * nothing). The check is repeated inside the handler, where the FSM's lock makes it final. */
    template <typename T, typename... Output>
    bool RequestFromIdle(const std::string &request_name, std::function<T(const ScanExclusion &)> handler, Output &&...output) {
        if (CurrentState() != "IDLE" || Current()->IsSelfRequest(request_name)) {
            alwaysLogAsError(ChangeStateErrorMsg(CurrentState(), request_name), 0, "not a transition out of IDLE");
            return false;
        }
        std::function<T()> excluded = [this, request_name, handler]() -> T {
            if (CurrentState() != "IDLE")
                throw std::logic_error("RequestFromIdle: " + request_name + " ran outside IDLE");
            const ScanExclusion exclusion;
            return handler(exclusion);
        };
        return Request<T>(request_name, excluded, std::forward<Output>(output)...);
    }

protected:
    virtual json11::Json::object CreateBaseStates();

    /* Runs `handler` when a request starting with `requestPrefix` is refused because `activity` is
     * running -- the activity's counterpart of EventHandlerState::AddHandler. */
    void OnActivityRefusal(const std::string &activity, const std::string &requestPrefix, std::function<void()> handler) {
        _activityRefusals[activity][requestPrefix] = std::move(handler);
    }

private:
    std::string _loggedState;
    std::map<std::string, std::map<std::string, std::function<void()>>> _activityRefusals;

    void Report(bool accepted, const std::string &request_name) {
        if (accepted) {
            auto cur = CurrentState();
            if (cur != _loggedState) {
                alwaysLogAsInfo("Current state: " + cur, 0, {});
                _loggedState = cur;
            }
            return;
        }
        const auto activity = BlockingActivity(request_name);
        alwaysLogAsError(ChangeStateErrorMsg(CurrentState(), request_name) + (activity ? ", activity: " + *activity : std::string{}), 0, {});
        if (!activity) {
            return;
        }
        auto handlers = _activityRefusals.find(*activity);
        if (handlers == _activityRefusals.end()) {
            return;
        }
        for (const auto &[prefix, handler] : handlers->second) {
            if (0 == request_name.compare(0, prefix.size(), prefix)) {
                handler();
                break;
            }
        }
    }

protected:
    void CreateEvents() {
        const json11::Json::object driveEventsMap = CreateBaseStates();
        auto statesMap = GetStatesMap();
        for (const auto &[stateName, eventsMap] : driveEventsMap) {
            if (statesMap[stateName] != nullptr) {
                auto stateObj = statesMap[stateName];
                for (const auto &[eventName, nextState] : eventsMap.object_items()) {
                    auto nextStateName = nextState.string_value();
                    if (statesMap[nextStateName] != nullptr) {
                        stateObj->AddEvent(eventName, new Event(statesMap[nextStateName]));
                    }
                }
            }
        }
    }

private:
    template <class T>
    void BuildObserver(States states);
};

/* FD-7094 | Leaves a state the caller has already entered, when the lease goes out of scope.
 *
 * States that stand for "this operation owns the drive" (DISK_CLEANUP, SCAN_FINALIZING) must be
 * left on every path out of the operation, exceptions included -- a drive stuck in one of them
 * refuses every scan until the service restarts. The destructor itself never throws: leaving can fail
 * (a handler of the leave transition throws), and an exception escaping a destructor during stack
 * unwinding is std::terminate, which would take the service down instead of one operation. */
class DriveFsmLease {
public:
    DriveFsmLease(DriveFSM &fsm, std::string leave_event) :
            _fsm(fsm),
            _leave_event(std::move(leave_event)) {
    }
    DriveFsmLease(const DriveFsmLease &) = delete;
    DriveFsmLease &operator=(const DriveFsmLease &) = delete;
    ~DriveFsmLease() {
        try {
            if (!_fsm.Request<void>(_leave_event))
                alwaysLogAsError("The drive could not be released", 0, _leave_event);
        } catch (const std::exception &e) {
            alwaysLogAsError("The drive could not be released", 0, (json11::Json::object{ { "event", _leave_event }, { "what", e.what() } }));
        } catch (...) {
            alwaysLogAsError("The drive could not be released", 0, _leave_event);
        }
    }

private:
    DriveFSM &_fsm;
    std::string _leave_event;
};

/* Runs an activity for as long as the lease lives. When the drive refused to begin it, or it was running already,
 * the lease holds nothing and ends nothing. */
class DriveActivityLease {
public:
    DriveActivityLease(DriveFSM &fsm, std::string activity) :
            _fsm(fsm),
            _activity(std::move(activity)),
            _begun(fsm.BeginActivity(_activity)) {
    }
    DriveActivityLease(const DriveActivityLease &) = delete;
    DriveActivityLease &operator=(const DriveActivityLease &) = delete;
    ~DriveActivityLease() {
        if (_begun)
            _fsm.EndActivity(_activity);
    }

    bool Begun() const { return _begun; }

private:
    DriveFSM &_fsm;
    std::string _activity;
    bool _begun;
};

/* Enters a state by `enter`, runs `work` in it, and leaves by `leave` on every path out of `work`.
 * Returns false without running `work` when `enter` is refused -- the drive belongs to something
 * else. `work` runs outside the FSM's lock, so the rest of the drive keeps answering; exclusion
 * comes from the state itself, which accepts no event but `leave`. */
inline bool RunInDriveState(DriveFSM &fsm, const std::string &enter, const std::string &leave, const std::function<void()> &work) {
    if (!fsm.Request<void>(enter))
        return false;
    DriveFsmLease lease(fsm, leave);
    work();
    return true;
}

/* Runs `work` with the drive held in DISK_CLEANUP, the hold under which Clean-up deletes scan-owned
 * data. Returns false without running it when the drive cannot be taken: a scan is running or
 * finalizing, or another operation owns it. */
inline bool HoldDriveForScanData(DriveFSM &fsm, const std::function<void(const ScanExclusion &)> &work) {
    return RunInDriveState(fsm, eStartDiskCleanup, eFinishDiskCleanup, [&] {
        const ScanExclusion exclusion;
        work(exclusion);
    });
}

/* Runs `work` under the HashDatabaseCleanup activity (FD-8683), which begins under IDLE or UPDATE_ENGINE and
 * refuses every scan until it ends -- so, like DISK_CLEANUP, it excludes scans, and the hash databases it
 * clears may be deleted. The activity ends on every path out of `work`. Returns false without running `work`
 * when the drive is held by something else. */
inline bool HoldDriveForHashDatabaseCleanup(DriveFSM &fsm, const std::function<void(const ScanExclusion &)> &work) {
    const DriveActivityLease cleanup(fsm, aHashDatabaseCleanup);
    if (!cleanup.Begun())
        return false;
    const ScanExclusion exclusion;
    work(exclusion);
    return true;
}

/* Makes `request`, and when the drive refused it while held in a settling state, waits up to
 * `wait` for that hold to end and makes it once more. This only buys liveness: whether the request
 * may run is still decided by the FSM, never by the wait.
 *
 * `still_admissible`, when given, is asked before the second attempt: what held the drive may have
 * changed what the request depends on (an engine update plans new deliveries). False skips the
 * retry; the caller has answered for itself. */
inline bool RequestWhenSettled(DriveFSM &fsm, const std::function<bool()> &request, std::chrono::seconds wait = std::chrono::seconds(120),
        const std::function<bool()> &still_admissible = {}) {
    if (request())
        return true;
    const auto retry = [&] { return (!still_admissible || still_admissible()) && request(); };
    // Read after the refusal, so the hold that refused it may already be over: an idle drive is
    // asked again. A request IDLE does not accept is refused before its handler runs.
    const auto holder = fsm.CurrentState();
    if (holder == "IDLE")
        return retry();
    if (!IsSettlingDriveState(holder))
        return false;
    alwaysLogAsInfo("Request refused while the drive is held, waiting for it to be released", 0,
            (json11::Json::object{ { "state", holder }, { "timeout_seconds", static_cast<int>(wait.count()) } }));
    if (!fsm.WaitWhileIn(holder, std::chrono::steady_clock::now() + wait)) {
        alwaysLogAsError("The drive is still held, request refused", 0, holder);
        return false;
    }
    return retry();
}

#endif
