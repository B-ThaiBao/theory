#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <fstream>
#include <future>
#include <iterator>
#include <limits>
#include <map>
#include <mutex>
#include <numeric>
#include <optional>
#include <sstream>
#include <string_view>
#include <thread>
#include <unordered_set>
#include <vector>
#include <sys/stat.h>
#include <sys/wait.h>
#include "Utils.h"
#include "Certificate.h"
#include "SecurityStorage.h"
#include "OtgDeviceManager.h"
#include "OtgManager.h"
#include "DiskMonitor.h"
#include "FileHashManager.h"
#include "SyncProgress.h"
#include "SfsEra.h"
#include "KeptHashes.h"
#include "FileMover.h"
#include "../shell.h"
#include "OCM/RemoteControl.h" // FD-5893: nothing for the host while locked

extern bool IsSdCardRemoved();


namespace SecurityStorageGlobal {
    std::string pathToCertificate = Utils::GetHomeDir() + "/.ssh/ScanReport.pem";

    std::string opswatDirectory = "/.OPSWAT";
    std::string pathToSessionFile = opswatDirectory + "/.SESSION_ID";
    std::string pathToTokenFile = opswatDirectory + "/.TOKEN";
    std::string pathToManifest = opswatDirectory + "/.OPSWAT_DIGITAL_CERT";

    bool enabled;
    bool otgCableRemoved = true;
    std::mutex shareMutexForEnableAndCableRemoved;
    std::condition_variable waitUntilOtgCableRemovedCv;

    std::map<std::string, Sha256> filesHashOnClean;
    std::map<std::string, Sha256> filesHashOnDirty;
    // The size each file had when a sync hashed it, so the next sync can tell it is unchanged
    std::map<std::string, uint64_t> fileSizesOnClean;
    std::map<std::string, uint64_t> fileSizesOnDirty;
    // FD-8523: the inode each file had when a sync hashed it (ntfs-3g's inode is the file's MFT record), and the files
    // no host can have changed since (SfsEra, for the sync running). A file whose inode is the same and that no host
    // can have changed keeps its hash.
    std::map<std::string, uint64_t> fileInodesOnClean;
    std::map<std::string, uint64_t> fileInodesOnDirty;
    SfsEra::Changes hostChanges;
    // FD-8523: the partition device each hash pass of the running sync read (the one mounted there), and whether it is
    // Dirty: SfsEra reads where those files are at the end of the sync.
    std::map<std::string, bool> hashedPartitions;
    // FD-9022: the files the running sync moved to where they are now, with the hash it read just before the move. Only
    // a Kiosk sync's Clean pass reads it, right after its Dirty pass fills it; every other pass starts and ends empty.
    std::set<std::string> movedThisSync;
    // The last delete since a sync reported unreadable files removed none of them (each failed): leaving the file list
    // does not retry the sync then (refreshAfterDeleteFile). It would fail on the same files and take the screen off
    // "Storage Format Required", the one way left to remove them.
    std::atomic<bool> corruptedDeleteRemovedNothing{ false };

    std::pair<SecurityStorage::SecurityStorageState, json11::Json::object> status = std::make_pair(SecurityStorage::SecurityStorageState::Stopped, json11::Json::object{});
    // Guards status and message. Recursive: a progress report reads the state and sets it again
    // under one hold, so no other thread's state lands in between.
    std::recursive_mutex statusMutex;
    std::mutex waitStatusChangeMutex;
    std::pair<bool, std::condition_variable> waitStatusChange; // {interrupted, cv}

    MsgServer::Message message = {};

    std::thread syncFilesThread;
    std::mutex syncFilesThreadMutex; // main's JoinSyncFilesThread() races the cable-event starter
    std::atomic<bool> syncFilesThreadIsRunning;
    std::pair<std::mutex, std::condition_variable> waitSyncFilesThreadFinished;

    std::pair<std::mutex, std::condition_variable> waitSyncFilesBetweenCleanAndDirtyFinished;
    bool syncingFilesBetweenCleanAndDirty;

    std::pair<std::mutex, OtgDevice> storageToShow; // default show clean storage when start, will be updated by UI
    // What a file list parked the USB gadget from, so closing the list shares it again (FD-8003)
    std::optional<OtgDevice> storageBeforeBrowse;
    std::mutex storageBeforeBrowseMutex;
    bool isInitialized = false;
};

// A copy, for a reader on another thread than the one setting the status
std::pair<SecurityStorage::SecurityStorageState, json11::Json::object> statusSnapshot() {
    std::lock_guard lock(SecurityStorageGlobal::statusMutex);
    return SecurityStorageGlobal::status;
}

std::vector<SecurityStorage::SecurityStorageState> StateWithData{
    SecurityStorage::SecurityStorageState::WaitingForOpenClean,
    SecurityStorage::SecurityStorageState::WaitingForInsertIntoComputer,
    SecurityStorage::SecurityStorageState::WaitingForInsertIntoKiosk,
    SecurityStorage::SecurityStorageState::ConnectedToKiosk,
    SecurityStorage::SecurityStorageState::ConnectedToUserComputer,
    SecurityStorage::SecurityStorageState::ShareDirtyImage,
    SecurityStorage::SecurityStorageState::ShareCleanImage,
    SecurityStorage::SecurityStorageState::Inited,
    SecurityStorage::SecurityStorageState::SyncFileFinished,
};

//////////////////////////////////////
namespace {
void SetSecurityStorageEnabled(bool enable);
bool IsOtgCableRemoved();
std::string GetSecurityStorageStatusName(SecurityStorage::SecurityStorageState state) {
    static const std::map<SecurityStorage::SecurityStorageState, std::string> stateNameMap = {
        { SecurityStorage::SecurityStorageState::Uninit, "Uninit" },
        { SecurityStorage::SecurityStorageState::Initializing, "Initializing" },
        { SecurityStorage::SecurityStorageState::Inited, "Inited" },
        { SecurityStorage::SecurityStorageState::Stopped, "Stopped" },
        { SecurityStorage::SecurityStorageState::Starting, "Starting" },
        { SecurityStorage::SecurityStorageState::WaitingForOpenClean, "WaitingForOpenClean" },
        { SecurityStorage::SecurityStorageState::WaitingForInsertIntoComputer, "WaitingForInsertIntoComputer" },
        { SecurityStorage::SecurityStorageState::WaitingForInsertIntoKiosk, "WaitingForInsertIntoKiosk" },
        { SecurityStorage::SecurityStorageState::ShareCleanImage, "ShareCleanImage" },
        { SecurityStorage::SecurityStorageState::ShareDirtyImage, "ShareDirtyImage" },
        { SecurityStorage::SecurityStorageState::ConnectedToKiosk, "ConnectedToKiosk" },
        { SecurityStorage::SecurityStorageState::ConnectedToUserComputer, "ConnectedToUserComputer" },
        { SecurityStorage::SecurityStorageState::StartSyncFilesFromCleanToDirty, "StartSyncFilesFromCleanToDirty" },
        { SecurityStorage::SecurityStorageState::StartSyncFilesFromDirtyToClean, "StartSyncFilesFromDirtyToClean" },
        { SecurityStorage::SecurityStorageState::SyncFileFinished, "SyncFileFinished" },
        { SecurityStorage::SecurityStorageState::CableRemoved, "CableRemoved" },
        { SecurityStorage::SecurityStorageState::Error, "Error" }
    };
    auto it = stateNameMap.find(state);
    return it != stateNameMap.end() ? it->second : "";
}

uint64_t GetUsedSize(OtgDevice otgDevice) {
    uint64_t availableSize = 0;
    auto [result, error] = OtgDeviceManager::RunAfterMountOtgDevice(otgDevice, true, [&availableSize ](OtgInfo otg) {
        availableSize = otg.GetUsedSize();
    });
    alwaysLogAsDebug("GetUsedSize: ", 0, (json11::Json::object { { "otgDevice", OtgUtils::GetOtgName(otgDevice) },{ "mount success", result }, { "mount error", error }, { "success", result } }));
    return result ? availableSize : -1;
}

void SetCurrentOtgDevice(OtgDevice otgDevice) {
    std::lock_guard lock(SecurityStorageGlobal::storageToShow.first);
    SecurityStorageGlobal::storageToShow.second = otgDevice;
}

OtgDevice GetCurrentOtgDevice() {
    std::lock_guard lock(SecurityStorageGlobal::storageToShow.first);
    return SecurityStorageGlobal::storageToShow.second;
}

// Share Files is the default mode (FD-8003). A file list's mount goes first, so a partition is never
// mounted here and on a host at the same time.
bool showDefaultStorage() {
    {
        std::lock_guard lock(SecurityStorageGlobal::storageBeforeBrowseMutex);
        SecurityStorageGlobal::storageBeforeBrowse.reset();
    }
    OtgDeviceManager::UnmountAllStorage();
    return SecurityStorage::SetStorageToShow(OtgDevice::StorageClean);
}

// A file list mounts its partition here, so the host stops seeing it first
bool parkOtgForBrowse() {
    std::lock_guard lock(SecurityStorageGlobal::storageBeforeBrowseMutex);
    const OtgDevice current = GetCurrentOtgDevice();
    if (current == OtgDevice::SystemBusy)
        return true;
    if (!SecurityStorage::SetStorageToShow(OtgDevice::SystemBusy, false))
        return false;
    SecurityStorageGlobal::storageBeforeBrowse = current;
    return true;
}

// Shares again what the list parked. A retry sync after an error sets the storage itself, and a new
// error keeps it parked: closing the error screen shares Clean.
void restoreOtgAfterBrowse(bool wasInError) {
    std::optional<OtgDevice> storage;
    {
        std::lock_guard lock(SecurityStorageGlobal::storageBeforeBrowseMutex);
        storage.swap(SecurityStorageGlobal::storageBeforeBrowse);
    }
    if (!storage || wasInError || SecurityStorageGlobal::status.first == SecurityStorage::SecurityStorageState::Error)
        return;
    SecurityStorage::SetStorageToShow(*storage);
}

SecurityStorage::SecurityStorageSpaceState GetCurrentStorageState(long freeSize) {
    constexpr uint64_t lowStorageThreshold = 2ULL * 1024 * 1024 * 1024; // 2GB
    if (freeSize <= 0) {
        return SecurityStorage::SecurityStorageSpaceState::Full; // if get used size failed, treat as full to avoid data loss
    }
    else if (freeSize < lowStorageThreshold) {
        return SecurityStorage::SecurityStorageSpaceState::Low; // treat low storage as low
    }
    else {
        return SecurityStorage::SecurityStorageSpaceState::Good; // treat sufficient storage as good
    }
}

struct UsedSizes {
    int64_t clean = -1;
    int64_t dirty = -1;
};

int64_t GetFreeSpace(bool useCache = false, UsedSizes *measured = nullptr) {
    // Cache (keyed on file-hash counts) only for the high-frequency display path.
    // Sync/write gates pass useCache=false to compute fresh: count keying misses same-count byte changes.
    static std::mutex cacheMutex;
    static int64_t cachedFreeSpace = 0;
    static bool cacheValid = false;
    static size_t lastCleanCount = 0;
    static size_t lastDirtyCount = 0;

    const size_t cleanCount = SecurityStorageGlobal::filesHashOnClean.size();
    const size_t dirtyCount = SecurityStorageGlobal::filesHashOnDirty.size();
    if (useCache) {
        std::lock_guard lk(cacheMutex);
        if (cacheValid && cleanCount == lastCleanCount && dirtyCount == lastDirtyCount) {
            return cachedFreeSpace;
        }
    }

    auto dirtyUsedSize = static_cast<int64_t>(GetUsedSize(OtgDevice::StorageDirty));
    auto cleanUsedSize = static_cast<int64_t>(GetUsedSize(OtgDevice::StorageClean));
    auto capacity = static_cast<int64_t>(OtgUtils::GetOtgInfo(OtgDevice::StorageClean).capacity);
    const int64_t freeSpace = capacity - cleanUsedSize - dirtyUsedSize;
    if (measured)
        *measured = { cleanUsedSize, dirtyUsedSize };

    {
        std::lock_guard lk(cacheMutex);
        cachedFreeSpace = freeSpace;
        lastCleanCount = cleanCount;
        lastDirtyCount = dirtyCount;
        cacheValid = true;
    }
    return freeSpace;
}

void SetSecurityStorageStatus(SecurityStorage::SecurityStorageState state, json11::Json::object json, bool logStatus = true) {
    if (json.empty()){
        bool exist = std::any_of(StateWithData.begin(), StateWithData.end(),[&](const auto& ele){ return ele == state; });
        if (exist){
            auto fileCount = FileHashManager::GetFileCount(SecurityStorageGlobal::filesHashOnClean, SecurityStorageGlobal::filesHashOnDirty);
            json = fileCount.ToJson();
        }
    }

    std::lock_guard lock(SecurityStorageGlobal::statusMutex);
    // if security storage is in error state, must be init again or connect to kiosk
    if (SecurityStorageGlobal::status.first == SecurityStorage::SecurityStorageState::Error) {
        if (state >= SecurityStorage::SecurityStorageState::Starting &&
            state != SecurityStorage::SecurityStorageState::Error &&
            state != SecurityStorage::SecurityStorageState::ConnectedToKiosk) {
            alwaysLogAsError("security storage is in error state, must init again or connect to kiosk", 0, (json11::Json::object { { "state", GetSecurityStorageStatusName(state) }, { "json", json } }));
            return;
        }
    }

    // stop security storage if any error happens
    if (state == SecurityStorage::SecurityStorageState::Error)
        alwaysLogAsError("security storage is in error state", 0, json);

    if (logStatus)
        alwaysLogAsDebug("set security storage status", 0, (json11::Json::object{ { "state", GetSecurityStorageStatusName(state) }, { "json", json } }));
    // A progress report re-sends the same state every few seconds: waking the waiters for it only
    // makes them check, log and wait again
    const bool isStateChanged = SecurityStorageGlobal::status.first != state;
    SecurityStorageGlobal::status = {state, json};
    if (isStateChanged)
        SecurityStorageGlobal::waitStatusChange.second.notify_all(); // Notify waiters that status changed

    // confirm we saved connecting with UI
    if (SecurityStorageGlobal::message.connection == nullptr) {
        alwaysLogAsError("Not save connect from UI", 0, {});
        return;
    }

    string freeSpaceString = "";
    string totalSpaceString = "";
    SecurityStorage::SecurityStorageSpaceState spaceState = SecurityStorage::SecurityStorageSpaceState::Good;
    bool isCalculating = state == SecurityStorage::SecurityStorageState::StartSyncFilesFromCleanToDirty ||
                        state == SecurityStorage::SecurityStorageState::StartSyncFilesFromDirtyToClean ||
                        state == SecurityStorage::SecurityStorageState::Initializing ||
                        state == SecurityStorage::SecurityStorageState::Uninit ||
                        state == SecurityStorage::SecurityStorageState::CableRemoved ||
                        state == SecurityStorage::SecurityStorageState::Starting;
    auto allowBrowse = !isCalculating && (GetCurrentOtgDevice() == OtgDevice::SystemBusy || IsOtgCableRemoved());
    auto isErrorFullDisk = state == SecurityStorage::SecurityStorageState::Error &&
                            json["error"].int_value() == static_cast<int>(SecurityStorage::SecurityStorageErrorCode::ErrorFullDisk);
    if (!isCalculating) {
        auto freeSize = std::max(GetFreeSpace(true), int64_t(0));
        freeSpaceString = freeSize > 0 ? Utils::FileSizeToString(freeSize) : "0 GB";
        spaceState = freeSize > 0 ? GetCurrentStorageState(freeSize) : SecurityStorage::SecurityStorageSpaceState::Full;
        totalSpaceString = Utils::FileSizeToString(OtgUtils::GetOtgInfo(OtgDevice::StorageClean).capacity);
        alwaysLogAsDebug(simple_format("Free space on Secure Storage: % - state: % (0: good, 1: low, 2: full)", freeSpaceString, (int)spaceState), 0, {});
    } else if (isErrorFullDisk) {
        freeSpaceString = "0 GB";
        spaceState = SecurityStorage::SecurityStorageSpaceState::Full;
        totalSpaceString = Utils::FileSizeToString(OtgUtils::GetOtgInfo(OtgDevice::StorageClean).capacity);
        alwaysLogAsDebug("Secure Storage is full", 0, {});
    }
    SecurityStorageGlobal::message.type = "UpdateSecureStorageStatus";
    SecurityStorageGlobal::message.outPayload = {
        {"status", static_cast<int>(state)},
        {"allowBrowse", allowBrowse},
        {"freeSpace", freeSpaceString},
        {"totalSpace", totalSpaceString},
        {"spaceState", static_cast<int>(spaceState)},
        {"data", json}
    };
    SecurityStorageGlobal::message.Send();
}

namespace {
// The bar runs from the cable removal, or the start-up, to the end of the sync
bool isSyncState(SecurityStorage::SecurityStorageState state) {
    return state == SecurityStorage::SecurityStorageState::Initializing ||
            state == SecurityStorage::SecurityStorageState::CableRemoved ||
            state == SecurityStorage::SecurityStorageState::StartSyncFilesFromDirtyToClean ||
            state == SecurityStorage::SecurityStorageState::StartSyncFilesFromCleanToDirty;
}

// Shows a restart that has not begun yet as busy. A state already busy for the UI is left alone:
// Starting would skip the init wait, cut a sync's bar short, or be dropped by a sticky Error.
void announceStorageRestart() {
    std::lock_guard lock(SecurityStorageGlobal::statusMutex);
    const auto state = SecurityStorageGlobal::status.first;
    if (state < SecurityStorage::SecurityStorageState::Inited || isSyncState(state) ||
            state == SecurityStorage::SecurityStorageState::Error) {
        return;
    }
    SetSecurityStorageStatus(SecurityStorage::SecurityStorageState::Starting, {});
}

// Re-sends the running sync state with its progress, without a debug line for every percent.
void reportSyncProgress(int percent, int remainingSeconds) {
    constexpr int LOG_STEP_PERCENT = 10;
    static int lastLoggedStep = -1;
    std::lock_guard lock(SecurityStorageGlobal::statusMutex);
    const auto state = SecurityStorageGlobal::status.first;
    if (const int step = percent / LOG_STEP_PERCENT; step != lastLoggedStep) {
        lastLoggedStep = step;
        alwaysLogAsDebug("sync progress", 0, (json11::Json::object{ { "percent", percent }, { "remainingSeconds", remainingSeconds }, { "state", GetSecurityStorageStatusName(state) } }));
    }
    if (!isSyncState(state))
        return; // e.g. an error the sync just set: a late report must not replace it
    json11::Json::object data{ { "progress", percent } };
    if (remainingSeconds >= 0)
        data["remainingSeconds"] = remainingSeconds;
    SetSecurityStorageStatus(state, data, false);
}

// Dirty and Writeback from /proc/meminfo, and the share of available memory vm.dirty_ratio lets
// them fill before writers wait
SyncProgress::Writeback kernelWriteback() {
    constexpr uint64_t BYTES_PER_KB = 1024;
    constexpr uint64_t PERCENT = 100;
    uint64_t pendingKb = 0;
    uint64_t availableKb = 0;
    std::ifstream meminfo("/proc/meminfo");
    std::string key;
    uint64_t valueKb = 0;
    while (meminfo >> key >> valueKb) {
        if (key == "Dirty:" || key == "Writeback:")
            pendingKb += valueKb;
        else if (key == "MemAvailable:")
            availableKb = valueKb;
        meminfo.ignore(std::numeric_limits<std::streamsize>::max(), '\n');
    }
    uint64_t dirtyRatio = 0;
    std::ifstream ratioFile("/proc/sys/vm/dirty_ratio");
    ratioFile >> dirtyRatio;
    return { pendingKb * BYTES_PER_KB, availableKb * BYTES_PER_KB * dirtyRatio / PERCENT };
}

// The estimate's learned speeds and what the partitions hold survive a restart here, so the first
// sync after one has them too
std::string syncSpeedsPath() {
    return smcDir() + "/.sfs_sync_speeds.json";
}

// A damaged file may hold any number: one a count cannot be reads as none
uint64_t countOf(const json11::Json &json, const char *key) {
    constexpr double MAX_EXACT_COUNT = 9e15; // below 2^53, where a double still counts exactly
    const double value = json[key].number_value();
    return std::isfinite(value) && value > 0.0 && value <= MAX_EXACT_COUNT ? static_cast<uint64_t>(value) : 0;
}

SyncProgress::LearnedState loadSyncSpeeds() {
    std::ifstream in(syncSpeedsPath());
    if (!in)
        return {};
    std::stringstream text;
    text << in.rdbuf();
    std::string parseError;
    const auto json = json11::Json::parse(text.str(), parseError);
    SyncProgress::LearnedState state;
    state.perFileSeconds = json["perFileSeconds"].number_value();
    state.flushRate = json["flushRate"].number_value();
    state.hostCopyWhileHashing = json["hostCopyWhileHashing"].number_value();
    state.hostCopyAlone = json["hostCopyAlone"].number_value();
    state.kioskCopyWhileHashing = json["kioskCopyWhileHashing"].number_value();
    state.kioskCopyAlone = json["kioskCopyAlone"].number_value();
    state.hostPrepSeconds = json["hostPrepSeconds"].number_value();
    state.kioskPrepSeconds = json["kioskPrepSeconds"].number_value();
    state.startUpPrepSeconds = json["startUpPrepSeconds"].number_value();
    state.contents = { countOf(json, "cleanBytes"), countOf(json, "cleanFiles"), countOf(json, "dirtyBytes"), countOf(json, "dirtyFiles") };
    state.cleanOverheadBytes = countOf(json, "cleanOverheadBytes");
    state.dirtyOverheadBytes = countOf(json, "dirtyOverheadBytes");
    return state;
}

void saveSyncSpeeds(const SyncProgress::LearnedState &state) {
    const auto &contents = state.contents;
    const json11::Json::object json{ { "perFileSeconds", state.perFileSeconds },
                                     { "flushRate", state.flushRate },
                                     { "hostCopyWhileHashing", state.hostCopyWhileHashing },
                                     { "hostCopyAlone", state.hostCopyAlone },
                                     { "kioskCopyWhileHashing", state.kioskCopyWhileHashing },
                                     { "kioskCopyAlone", state.kioskCopyAlone },
                                     { "hostPrepSeconds", state.hostPrepSeconds },
                                     { "kioskPrepSeconds", state.kioskPrepSeconds },
                                     { "startUpPrepSeconds", state.startUpPrepSeconds },
                                     { "cleanBytes", static_cast<double>(contents.cleanBytes) },
                                     { "cleanFiles", static_cast<double>(contents.cleanFiles) },
                                     { "dirtyBytes", static_cast<double>(contents.dirtyBytes) },
                                     { "dirtyFiles", static_cast<double>(contents.dirtyFiles) },
                                     { "cleanOverheadBytes", static_cast<double>(state.cleanOverheadBytes) },
                                     { "dirtyOverheadBytes", static_cast<double>(state.dirtyOverheadBytes) } };
    if (Utils::WriteJson(syncSpeedsPath(), json))
        alwaysLogAsDebug("sync speeds saved", 0, json);
}

SyncProgress &currentSyncProgress() {
    static SyncProgress progress(reportSyncProgress, SyncProgress::Clock::now, kernelWriteback);
    static std::once_flag isRestored;
    std::call_once(isRestored, [] { progress.restoreState(loadSyncSpeeds()); });
    return progress;
}

constexpr std::chrono::milliseconds FULL_BAR_SHOWN{ 500 };

// A bar held at 99% fills once the partitions are unmounted, and stays a moment before the next state
void finishSyncProgress() {
    auto &progress = currentSyncProgress();
    const bool isBarShown = progress.finish();
    saveSyncSpeeds(progress.learnedState());
    if (isBarShown)
        std::this_thread::sleep_for(FULL_BAR_SHOWN);
}

// A sync state goes out with the bar's last report, so the screen does not drop the bar between states
void setSyncStatus(SecurityStorage::SecurityStorageState state) {
    json11::Json::object data;
    if (const auto report = currentSyncProgress().lastReport()) {
        data["progress"] = report->percent;
        if (report->remainingSeconds >= 0)
            data["remainingSeconds"] = report->remainingSeconds;
    }
    SetSecurityStorageStatus(state, data);
}

constexpr std::chrono::seconds TICK_INTERVAL{ 1 };

// Preparing and unmounting report nothing, so this keeps the bar and the time left moving meanwhile.
// It lives as long as the sync: one that returns on an error, before finishSyncProgress(), is dropped.
class SyncTicker {
public:
    explicit SyncTicker(SyncProgress &progress) : progress_(progress), thread_([this] { run(); }) {}
    SyncTicker(const SyncTicker &) = delete;
    SyncTicker &operator=(const SyncTicker &) = delete;
    ~SyncTicker() {
        {
            std::lock_guard lock(mutex_);
            stop_ = true;
        }
        stopped_.notify_one();
        thread_.join();
        progress_.abandon();
    }

private:
    void run() {
        std::unique_lock lock(mutex_);
        while (!stopped_.wait_for(lock, TICK_INTERVAL, [this] { return stop_; }))
            progress_.tick();
    }

    SyncProgress &progress_;
    std::mutex mutex_;
    std::condition_variable stopped_;
    bool stop_ = false;
    std::thread thread_; // last: it starts running once every member above is ready
};
} // namespace

bool WaitUntilStatusChanged(SecurityStorage::SecurityStorageState state) {
    alwaysLogAsDebug("wait until status changed", 0, GetSecurityStorageStatusName(state));
    std::unique_lock<std::mutex> lock(SecurityStorageGlobal::waitStatusChangeMutex);
    SecurityStorageGlobal::waitStatusChange.first = false;

    bool statusChanged = false;
    SecurityStorageGlobal::waitStatusChange.second.wait(lock, [&state, &statusChanged] {
        statusChanged = SecurityStorageGlobal::status.first == state;
        return statusChanged || SecurityStorageGlobal::waitStatusChange.first;
    });
    alwaysLogAsDebug("wait until status changed finished", 0, statusChanged);
    return statusChanged;
}

bool WaitUntilStatusChanged(const std::vector<SecurityStorage::SecurityStorageState> &states) {
    std::unique_lock lock(SecurityStorageGlobal::waitStatusChangeMutex);
    SecurityStorageGlobal::waitStatusChange.first = false;
    bool statusChanged = false;
    SecurityStorageGlobal::waitStatusChange.second.wait(lock, [&states, &statusChanged] {
        statusChanged = std::find(states.begin(), states.end(), SecurityStorageGlobal::status.first) != states.end();
        alwaysLogAsDebug("status changed to ", 0, GetSecurityStorageStatusName(SecurityStorageGlobal::status.first));
        return statusChanged || SecurityStorageGlobal::waitStatusChange.first;
    });
    alwaysLogAsDebug("wait until status changed or error finished", 0, statusChanged);
    return statusChanged;
}

void StopWaitStatusChanged() {
    alwaysLogAsDebug("stop wait until status changed", 0, {});
    std::unique_lock<std::mutex> lock(SecurityStorageGlobal::waitStatusChangeMutex);
    SecurityStorageGlobal::waitStatusChange.first = true;
    SecurityStorageGlobal::waitStatusChange.second.notify_all();
}

bool IsSecurityStorageInited() {
    return SecurityStorageGlobal::status.first >= SecurityStorage::SecurityStorageState::Inited;
}

void SetOtgCableRemoved(bool removed) {
    {
        std::unique_lock<std::mutex> lock(SecurityStorageGlobal::shareMutexForEnableAndCableRemoved);
        SecurityStorageGlobal::otgCableRemoved = removed;
    }
    SecurityStorageGlobal::waitUntilOtgCableRemovedCv.notify_all();
}

void SetSecurityStorageEnabled(bool enable) {
    {
        std::unique_lock<std::mutex> lock(SecurityStorageGlobal::shareMutexForEnableAndCableRemoved);
        SecurityStorageGlobal::enabled = enable;
    }
    SecurityStorageGlobal::waitUntilOtgCableRemovedCv.notify_all();
    SecurityStorageGlobal::waitSyncFilesThreadFinished.second.notify_all();
    SecurityStorageGlobal::waitSyncFilesBetweenCleanAndDirtyFinished.second.notify_all();
}

bool IsSecurityStorageEnabled() {
    std::unique_lock<std::mutex> lock(SecurityStorageGlobal::shareMutexForEnableAndCableRemoved);
    return SecurityStorageGlobal::enabled;
}

bool IsCableRemovedOrDisabled() {
    std::unique_lock<std::mutex> lock(SecurityStorageGlobal::shareMutexForEnableAndCableRemoved);
    return SecurityStorageGlobal::otgCableRemoved || (!SecurityStorageGlobal::enabled) || IsSdCardRemoved();
}

bool IsOtgCableRemoved() {
    std::unique_lock<std::mutex> lock(SecurityStorageGlobal::shareMutexForEnableAndCableRemoved);
    return SecurityStorageGlobal::otgCableRemoved;
}

std::pair<bool, bool> WaitForOtgCableRemovedOrDisabled() {
    std::unique_lock<std::mutex> lock(SecurityStorageGlobal::shareMutexForEnableAndCableRemoved);
    SecurityStorageGlobal::waitUntilOtgCableRemovedCv.wait(lock, []{
        return SecurityStorageGlobal::otgCableRemoved || (!SecurityStorageGlobal::enabled);
    });
    return {SecurityStorageGlobal::otgCableRemoved, !SecurityStorageGlobal::enabled};
}

bool GenerateSessionFile(std::string session) {
    bool success = false;
    auto result = OtgDeviceManager::RunAfterMountOtgDevice(OtgDevice::StorageClean, false, [&success, session](OtgInfo otg) {
        success = SecurityStorageUtils::WriteByScript(otg.mountPoint + SecurityStorageGlobal::pathToSessionFile, session);
    });
    alwaysLogAsDebug("generate session file", 0, (json11::Json::object { { "mount success", result.first }, { "mount error", result.second }, { "success", success } }));
    return success && result.first;
}

enum class ShowResult { Shown, Disabled, Failed };

ShowResult ShowStorage(OtgDevice otgDevice) {
    // otg related operation must lock enabled to make sure not conflict with scan mode
    std::unique_lock<std::mutex> lock(SecurityStorageGlobal::shareMutexForEnableAndCableRemoved);
    if (!SecurityStorageGlobal::enabled) {
        alwaysLogAsDebug("Security Storage not enabled", 0, {});
        return ShowResult::Disabled;
    }

    if (!OtgManager::getInstance().switchSecurityStorageOtg(otgDevice)) {
        alwaysLogAsError("switch otg device fail", 0, {});
        return ShowResult::Failed;
    }

    alwaysLogAsDebug("switch otg storage success", 0, OtgUtils::GetOtgName(otgDevice));
    return ShowResult::Shown;
}

namespace {
// Windows writes these on every volume it mounts and hides them, so a user can neither see nor
// delete them: counted, they would stay "unscanned" forever (FD-8146)
constexpr std::array<std::string_view, 2> kWindowsSystemFolders{ "System Volume Information", "$RECYCLE.BIN" };

// mountRoot has no trailing '/'
bool isInWindowsSystemFolder(const std::string &path, const std::string &mountRoot) {
    for (const auto folder : kWindowsSystemFolders) {
        const std::string dir = mountRoot + "/" + std::string(folder);
        if (path == dir || path.compare(0, dir.size() + 1, dir + "/") == 0)
            return true;
    }
    return false;
}

// Files a sync never hashes or moves: manifests on both partitions (they are not user files),
// Windows system folders, and the session and token files on Clean.
class SyncExclusions {
public:
    explicit SyncExclusions(std::string_view originMountPoint) {
        const auto mountPoint = SecurityStorageUtils::remove_trailing_slash(originMountPoint).string();
        mountRoot_ = mountPoint;
        manifestPrefix_ = mountPoint + SecurityStorageGlobal::pathToManifest;
        if (originMountPoint != OtgUtils::GetOtgInfo(OtgDevice::StorageDirty).mountPoint) {
            sessionFile_ = mountPoint + SecurityStorageGlobal::pathToSessionFile;
            tokenFile_ = mountPoint + SecurityStorageGlobal::pathToTokenFile;
        }
    }

    bool excludes(const std::string &path) const {
        if (path.compare(0, manifestPrefix_.length(), manifestPrefix_) == 0)
            return true;
        if (isInWindowsSystemFolder(path, mountRoot_))
            return true;
        return !sessionFile_.empty() && (path == sessionFile_ || path == tokenFile_);
    }

private:
    std::string mountRoot_;
    std::string manifestPrefix_;
    std::string sessionFile_;
    std::string tokenFile_;
};
} // namespace

void CleanExcludedFileHash(std::map<std::string, Sha256> & fileHash, std::string origin_mountPoint)
{
    const SyncExclusions exclusions(origin_mountPoint);
    for (auto it = fileHash.begin(); it != fileHash.end();)
    {
        if (exclusions.excludes(it->first))
            it = fileHash.erase(it);
        else
            ++it;
    }
}

inline std::map<std::string, Sha256> GetFilesHash(OtgDevice otgDevice)
{
    std::map<std::string, Sha256> filesHash;
    auto mountSuccess = OtgDeviceManager::RunAfterMountOtgDevice(otgDevice, true, [&filesHash](OtgInfo otg) {
        filesHash = SecurityStorageUtils::GetFilesHashInDirectory(otg.mountPoint, nullptr);
    });

    if (!mountSuccess.first) {
        alwaysLogAsError("failed to mount storage", mountSuccess.second, static_cast<int>(otgDevice));
        return {};
    }

    std::string mountPoint = OtgUtils::GetOtgInfo(otgDevice).mountPoint;
    CleanExcludedFileHash(filesHash, mountPoint);
    return filesHash;
}

inline bool RefreshScanReportOnDirty()
{
    return FileHashManager::RefreshScanReportOnDirty(SecurityStorageGlobal::opswatDirectory);
}

// Updates filesHashOnDirty by enumerating the dirty partition without recomputing hashes.
// Existing entries keep their hash; new files get an empty hash (they are unscanned).
// Used when SFS is full and sync is impossible — we only need the file list for UI display.
inline void RefreshDirtyFileListWithoutHashing()
{
    auto mountSuccess = OtgDeviceManager::RunAfterMountOtgDevice(OtgDevice::StorageDirty, true, [](OtgInfo otg) {
        std::map<std::string, Sha256> updated;
        std::error_code err;
        SecurityStorageUtils::DirScanErrorGuard scanGuard(otg.mountPoint);
        for (auto it = fs::recursive_directory_iterator(otg.mountPoint, err);
             it != fs::recursive_directory_iterator(); it.increment(err)) {
            if (scanGuard.recordAndShouldAbort(err))
                break;
            if (err) {
                err.clear();
                continue;
            }
            std::error_code statusErr;
            if (it->is_directory(statusErr) || statusErr)
                continue;
            std::string path = it->path().string();
            auto existing = SecurityStorageGlobal::filesHashOnDirty.find(path);
            updated[path] = (existing != SecurityStorageGlobal::filesHashOnDirty.end())
                ? existing->second
                : Sha256{};
        }
        CleanExcludedFileHash(updated, otg.mountPoint);
        SecurityStorageGlobal::filesHashOnDirty = std::move(updated);
    });

    if (!mountSuccess.first)
        alwaysLogAsError("failed to mount dirty storage for file list refresh", mountSuccess.second, {});
}

// FD-8145: with no scan result at all no file can be Allowed and every Dirty file counts as unscanned
// whatever its content, so a sync can decide every file without hashing it. A report with Blocked
// entries alone still needs the hashes, to tell blocked files from unscanned ones.
inline bool scanResultNeedsHashes()
{
    return !FileHashManager::filesScanReport.empty() || !FileHashManager::unvalidatedScanHashes.empty();
}

// FD-8145: a sync with no scan result leaves the Dirty hashes empty. When a scan result turns
// up later without a Kiosk sync (a manifest the host PC put on Clean), hash Dirty then, so its files
// show as blocked or unscanned against that result.
inline void rehashDirtyIfReportNeedsIt()
{
    if (!scanResultNeedsHashes())
        return;
    const auto &dirtyHashes = SecurityStorageGlobal::filesHashOnDirty;
    if (std::none_of(dirtyHashes.begin(), dirtyHashes.end(), [](const auto &entry) { return entry.second.empty(); }))
        return;
    alwaysLogAsDebug("scan result arrived for unhashed dirty files, hash dirty", 0, (json11::Json::object{ { "files", static_cast<int>(dirtyHashes.size()) } }));
    auto rehashed = GetFilesHash(OtgDevice::StorageDirty);
    if (!rehashed.empty())
        SecurityStorageGlobal::filesHashOnDirty = std::move(rehashed);
}

namespace {
using SecurityStorage::SyncFile; // FD-9022: KeptHashes.h

using MoveCallback = std::function<void(const std::string &from, const std::string &to, bool success)>;

constexpr size_t HASH_LOG_PREFIX = 8;
constexpr std::chrono::seconds MOVE_POLL_INTERVAL{ 1 };

// The files GetFilesHashInDirectory would hash, minus the ones a sync leaves alone. Listing them
// first gives the total for the bar and keeps moves out of a directory walk that is still running.
std::vector<SyncFile> listSyncFiles(const std::string &mountPoint) {
    std::vector<SyncFile> files;
    const SyncExclusions exclusions(mountPoint);
    std::error_code err;
    SecurityStorageUtils::DirScanErrorGuard scanGuard(mountPoint);
    for (auto fileIter = fs::recursive_directory_iterator(mountPoint, err);
         fileIter != fs::recursive_directory_iterator(); fileIter.increment(err)) {
        if (scanGuard.recordAndShouldAbort(err))
            break;
        if (err) {
            alwaysLogAsError("Error thrown when iterating over directory", 0, err.message());
            continue;
        }
        if (std::error_code statusErr; fileIter->is_directory(statusErr) || statusErr)
            continue;
        std::string path = fileIter->path().string();
        if (exclusions.excludes(path))
            continue;
        // FD-8523: a link lists no inode (SfsEra::ListFile), so its hash is never kept
        if (const auto listed = SfsEra::ListFile(path))
            files.push_back({ path, listed->size, listed->inode });
        else
            files.push_back({ path, 0, 0 });
    }
    return files;
}

uint64_t totalBytes(const std::vector<SyncFile> &files) {
    return std::accumulate(files.begin(), files.end(), uint64_t{ 0 },
                           [](uint64_t sum, const SyncFile &file) { return sum + file.size; });
}

std::vector<uint64_t> sizesOf(const std::vector<SyncFile> &files) {
    std::vector<uint64_t> sizes;
    sizes.reserve(files.size());
    std::transform(files.begin(), files.end(), std::back_inserter(sizes), [](const SyncFile &file) { return file.size; });
    return sizes;
}

// Hashes the files in order on its own thread; waitFor(i) blocks until file i is hashed, so the
// caller can move file i while file i+1 is still being hashed. A file with a hash in `kept` (FD-8523:
// one no host wrote since it was hashed) keeps it without being read.
class BackgroundHasher {
public:
    BackgroundHasher(const std::vector<SyncFile> &files, std::vector<Sha256> kept, SyncProgress &progress) : files_(files), kept_(std::move(kept)), progress_(progress), hashes_(files.size()), thread_([this] { run(); }) {}

    ~BackgroundHasher() {
        stop_ = true; // an early return or exception on the moving side must not wait for every file
        if (thread_.joinable())
            thread_.join();
    }

    BackgroundHasher(const BackgroundHasher &) = delete;
    BackgroundHasher &operator=(const BackgroundHasher &) = delete;

    Sha256 waitFor(size_t index) {
        std::unique_lock lock(mutex_);
        hashed_.wait(lock, [this, index] { return hashedCount_ > index; });
        return hashes_[index];
    }

private:
    void run() {
        for (size_t index = 0; index < files_.size() && !stop_; ++index) {
            Sha256 hash;
            if (index < kept_.size() && !kept_[index].empty()) {
                hash = kept_[index];
                progress_.hashKept(files_[index].size);
            } else {
                hash = hashFile(files_[index]);
            }
            {
                std::lock_guard lock(mutex_);
                hashes_[index] = std::move(hash);
                hashedCount_ = index + 1;
            }
            hashed_.notify_one();
        }
    }

    // An unreadable file gets an empty hash, as before: it is not Allowed, so Clean hands it to Dirty
    Sha256 hashFile(const SyncFile &file) {
        uint64_t hashedBytes = 0;
        Sha256 hash;
        try {
            hash = SecurityStorageUtils::GetSHA256(file.path, nullptr, [this, &file, &hashedBytes](size_t bytes) {
                const auto counted = std::min<uint64_t>(bytes, file.size - hashedBytes);
                hashedBytes += counted;
                progress_.hashed(counted);
            });
        } catch (const std::exception &e) {
            alwaysLogAsError("hashing a file failed", 0, e.what());
        }
        progress_.hashed(file.size - hashedBytes); // a file that shrank or could not be read still fills its share
        return hash;
    }

    const std::vector<SyncFile> &files_;
    const std::vector<Sha256> kept_;
    SyncProgress &progress_;
    std::vector<Sha256> hashes_;
    size_t hashedCount_ = 0;
    std::mutex mutex_;
    std::condition_variable hashed_;
    std::atomic<bool> stop_{ false };
    std::thread thread_; // last: it starts running once every member above is ready
};

// FD-8523: a pass's files move through one process (FileMover, started at the pass's first move), not a sudo each.
// When it cannot start, or stops, the rest of the pass moves one by one with move.sh, as before. A move it had taken
// when it stopped is not made again (an mv it left may still be making it): moved when the file is at `to` alone, else
// that file stays where it is for this sync.
bool moveFile(const std::string &from, const std::string &to, std::optional<FileMover> &mover) {
    if (!mover)
        mover.emplace(std::vector<std::string>{ "sudo", "-n", "/bin/bash", OtgUtils::pathToScripts + "/move_files.sh",
                                                SecurityStorageUtils::SfsUclampMin() });
    if (mover->Usable()) {
        const auto status = mover->Move(from, to);
        if (!mover->Usable())
            alwaysLogAsError("the sync's mover stopped: the rest of the pass moves one file at a time", 0,
                             (json11::Json::object{ { "thisFile", !status ? "not taken" : *status == 0 ? "moved" : "left where it is" } }));
        if (status) {
            if (*status > 0 && logStateChanged("ss-move", std::to_string(*status)))
                alwaysLogAsError("move file failed", *status, (json11::Json::object{ { "from", from }, { "to", to } }));
            return *status == 0;
        }
    }
    return SecurityStorageUtils::MoveByScript(from, to, {});
}

// mv reports nothing until it ends, so the bar follows how much of the file has reached the other side
bool moveWithProgress(const std::string &from, const std::string &to, SyncProgress &progress, std::optional<FileMover> &mover) {
    auto move = std::async(std::launch::async, [&from, &to, &mover] { return moveFile(from, to, mover); });
    while (move.wait_for(MOVE_POLL_INTERVAL) != std::future_status::ready) {
        std::error_code err;
        if (const auto copied = fs::file_size(to, err); !err)
            progress.moveCopied(copied);
    }
    return move.get();
}

// FD-8523: what a host can have changed on the storage, per sync: with the profile's SMC_SFS_ERA true (dm-era) or bpf
// (FD-9022: smc-sfs-tracker). Even then the storage may record no writes, and every sync hashes every file.
SfsEra::Tracker &writeTracker() {
    static SfsEra::Tracker tracker(
        [] {
            const char *value = std::getenv("SMC_SFS_ERA");
            return value != nullptr && (std::string(value) == "true" || std::string(value) == "bpf");
        }(),
        [](const std::vector<std::string> &args) -> std::optional<std::string> {
            // stdout only: the tools' complaints must not end up in what is parsed
            auto [status, output] = Utils::CallScript(OtgUtils::pathToScripts + "/sfs_era.sh", args, false);
            // CallScript gives pclose's wait status: the script's exit code is in it, not it
            const int result = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
            if (result == static_cast<int>(Utils::ErrorCode::VerNotAvailable)) {
                // The storage was attached without dm-era: the fallback, said once (each sync's note says it again)
                static std::once_flag said;
                std::call_once(said, [] { alwaysLogAsDebug("the security storage records no writes: every sync hashes every file", 0, {}); });
                return std::nullopt;
            }
            if (result != 0) {
                alwaysLogAsError("sfs_era.sh failed", result, (json11::Json::object{ { "command", args.empty() ? "" : args.front() } }));
                return std::nullopt;
            }
            return output;
        },
        [](int partition) { return OtgUtils::GetOtgInfo(OtgDevice::StorageDrive).devNode + "p" + std::to_string(partition); });
    return tracker;
}

// FD-8523: the hash the last pass on this side kept for each file no host can have changed since (SfsEra), at the same
// path, size and inode; an empty hash, to hash it, for every other file. FD-9022: keptHashes decides.
std::vector<Sha256> hashesToKeep(bool onDirty, const std::vector<SyncFile> &files) {
    const SecurityStorage::SideHashes side{
        onDirty ? SecurityStorageGlobal::filesHashOnDirty : SecurityStorageGlobal::filesHashOnClean,
        onDirty ? SecurityStorageGlobal::fileSizesOnDirty : SecurityStorageGlobal::fileSizesOnClean,
        onDirty ? SecurityStorageGlobal::fileInodesOnDirty : SecurityStorageGlobal::fileInodesOnClean
    };
    const std::set<uint64_t> *unchanged = nullptr;
    if (writeTracker().Enabled()) {
        // The device mounted there, not the device table's: the inodes are that partition's
        const auto otg = onDirty ? OtgDevice::StorageDirty : OtgDevice::StorageClean;
        const auto mountPoint = OtgUtils::GetOtgInfo(otg).mountPoint;
        const auto device = OtgUtils::GetPartitionInfo(mountPoint, "source");
        SecurityStorageGlobal::hashedPartitions[device] = onDirty;
        const auto &changes = SecurityStorageGlobal::hostChanges.unchanged;
        if (const auto here = changes.find(device); here != changes.end())
            unchanged = &here->second;
    }
    return SecurityStorage::keptHashes(files, side, SecurityStorageGlobal::movedThisSync, unchanged);
}

// FD-8523: the inodes of the files on this side with a hash, which the next sync may keep: SfsEra reads where they are.
std::set<uint64_t> inodesWithHashes(bool onDirty) {
    const auto &hashes = onDirty ? SecurityStorageGlobal::filesHashOnDirty : SecurityStorageGlobal::filesHashOnClean;
    const auto &inodes = onDirty ? SecurityStorageGlobal::fileInodesOnDirty : SecurityStorageGlobal::fileInodesOnClean;
    std::set<uint64_t> withHashes;
    for (const auto &[path, inode] : inodes) {
        const auto hash = hashes.find(path);
        if (inode != 0 && hash != hashes.end() && !hash->second.empty())
            withHashes.insert(inode);
    }
    return withHashes;
}

// FD-9022: what the port shares now. SfsEra counts from a sync's end, so no host may write from Begin to Complete.
bool hostHasStorage() {
    const auto otg = OtgUtils::getCurrentOtg();
    return otg == OtgDevice::StorageClean || otg == OtgDevice::StorageDirty || otg == OtgDevice::StorageDrive;
}

// FD-8523: a sync's use of the record of writes, made before it touches the storage; complete() once it went through,
// before a host has it again. FD-9022: the start-up syncs too, so the first sync after a host keeps hashes.
class WriteTracking {
public:
    WriteTracking() {
        SecurityStorageGlobal::hashedPartitions.clear();
        if (writeTracker().Enabled() && hostHasStorage()) {
            alwaysLogAsError("a host has the storage during a sync: every file is hashed", 0, {});
            writeTracker().Abandon();
            return;
        }
        SecurityStorageGlobal::hostChanges = writeTracker().Begin();
        if (writeTracker().Enabled()) {
            json11::Json::object unchanged;
            for (const auto &[device, inodes] : SecurityStorageGlobal::hostChanges.unchanged)
                unchanged[device] = static_cast<int>(inodes.size());
            alwaysLogAsDebug("files no host can have changed", 0, (json11::Json::object{ { "inodes", unchanged }, { "hashAll", SecurityStorageGlobal::hostChanges.note } }));
        }
    }
    ~WriteTracking() {
        if (!completed_)
            writeTracker().Abandon();
        SecurityStorageGlobal::hostChanges = {};
        SecurityStorageGlobal::hashedPartitions.clear();
    }
    WriteTracking(const WriteTracking &) = delete;
    WriteTracking &operator=(const WriteTracking &) = delete;

    void complete() {
        if (writeTracker().Enabled()) {
            if (hostHasStorage()) {
                alwaysLogAsError("a host has the storage at the end of a sync: the next sync hashes every file", 0, {});
                return; // not completed: the destructor abandons
            }
            std::map<std::string, std::set<uint64_t>> hashed;
            json11::Json::object counts;
            for (const auto &[device, onDirty] : SecurityStorageGlobal::hashedPartitions) {
                hashed[device] = inodesWithHashes(onDirty);
                counts[device] = static_cast<int>(hashed[device].size());
            }
            const auto note = writeTracker().Complete(hashed);
            alwaysLogAsDebug("where the hashed files are, for the next sync", 0, (json11::Json::object{ { "inodes", counts }, { "hashAllNext", note } }));
        }
        completed_ = true;
    }

private:
    bool completed_ = false;
};

// Moves each file as soon as the background thread has its hash, instead of waiting for the whole
// partition to be hashed. Both partitions must be mounted. Returns the files that stay. Without
// hashFiles every file gets an empty hash (unscanned), which decides it as not Allowed.
std::map<std::string, Sha256> hashAndMoveFiles(bool fromDirty, const std::vector<SyncFile> &files, const MoveCallback &onMoved, bool hashFiles) {
    auto &progress = currentSyncProgress();
    auto &otherSideHashes = fromDirty ? SecurityStorageGlobal::filesHashOnClean : SecurityStorageGlobal::filesHashOnDirty;
    auto &otherSideSizes = fromDirty ? SecurityStorageGlobal::fileSizesOnClean : SecurityStorageGlobal::fileSizesOnDirty;
    // FD-8523: a file moved over gets no inode until a pass on that side lists it (FD-9022: it keeps its hash there)
    auto &otherSideInodes = fromDirty ? SecurityStorageGlobal::fileInodesOnClean : SecurityStorageGlobal::fileInodesOnDirty;
    std::map<std::string, Sha256> stayingHashes;
    std::map<std::string, uint64_t> stayingSizes;
    std::map<std::string, uint64_t> stayingInodes;
    const auto started = std::chrono::steady_clock::now();
    std::chrono::duration<double> waitedForHashes{ 0 };
    int moved = 0;
    int failed = 0;
    int hashesKept = 0;
    std::optional<FileMover> mover; // for the whole pass, from its first move: it ends when the pass returns
    std::optional<BackgroundHasher> hasher;
    if (hashFiles) { // without it the pass plan says nothing is hashed
        auto kept = hashesToKeep(fromDirty, files);
        hashesKept = static_cast<int>(std::count_if(kept.begin(), kept.end(), [](const Sha256 &hash) { return !hash.empty(); }));
        hasher.emplace(files, std::move(kept), progress);
    }
    for (size_t index = 0; index < files.size(); ++index) {
        const auto &file = files[index];
        const auto waitStarted = std::chrono::steady_clock::now();
        const Sha256 hash = hasher ? hasher->waitFor(index) : Sha256{};
        waitedForHashes += std::chrono::steady_clock::now() - waitStarted;

        // Allowed files belong on Clean: Dirty hands them over, Clean keeps them (FD-7106: a file that
        // lost its validation goes back to Dirty)
        const bool isAllowed = FileHashManager::IsValidFile(hash);
        // Index, size and a hash prefix only: file names stay out of debug logs
        json11::Json::object fileLog{ { "file", static_cast<int>(index + 1) }, { "size", static_cast<double>(file.size) }, { "hash", hash.substr(0, HASH_LOG_PREFIX) }, { "allowed", isAllowed } };
        if (const bool belongsOnOtherSide = fromDirty ? isAllowed : !isAllowed; !belongsOnOtherSide) {
            stayingHashes[file.path] = hash;
            stayingSizes[file.path] = file.size;
            stayingInodes[file.path] = file.inode;
            progress.kept(file.size);
            alwaysLogAsDebug("sync keeps file", 0, fileLog);
            continue;
        }

        const auto to = fromDirty ? FileHashManager::ConvertPathFromDirtyToClean(file.path)
                                  : FileHashManager::ConvertPathFromCleanToDirty(file.path);
        const auto moveStarted = std::chrono::steady_clock::now();
        progress.moveStarted(file.size);
        const bool success = moveWithProgress(file.path, to, progress, mover);
        const std::chrono::duration<double> moveSeconds = std::chrono::steady_clock::now() - moveStarted;
        if (success) {
            otherSideHashes[to] = hash;
            otherSideSizes[to] = file.size;
            otherSideInodes.erase(to);
            SecurityStorageGlobal::movedThisSync.insert(to);
        } else {
            stayingHashes[file.path] = hash;
            stayingSizes[file.path] = file.size;
            stayingInodes[file.path] = file.inode;
            // FD-8523: a move that failed may still have written over the file at `to` (cp writes it in place, then
            // fails to remove the source), and the files kept unchanged were told before this sync wrote anything: the
            // next pass on that side hashes it
            otherSideSizes.erase(to);
            otherSideInodes.erase(to);
            SecurityStorageGlobal::movedThisSync.erase(to);
        }
        alwaysLogAsTrace("move file", 0, (json11::Json::object{ { "from", file.path }, { "to", to }, { "success", success } }));
        fileLog["moved"] = success;
        alwaysLogAsDebug("sync moves file", 0, fileLog);
        success ? ++moved : ++failed;
        progress.moved(file.size, moveSeconds.count(), success);
        if (onMoved)
            onMoved(file.path, to, success);
    }
    (fromDirty ? SecurityStorageGlobal::fileSizesOnDirty : SecurityStorageGlobal::fileSizesOnClean) = std::move(stayingSizes);
    (fromDirty ? SecurityStorageGlobal::fileInodesOnDirty : SecurityStorageGlobal::fileInodesOnClean) = std::move(stayingInodes);
    const std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - started;
    alwaysLogAsDebug("hash and move pass finished", 0, (json11::Json::object{ { "from", fromDirty ? "dirty" : "clean" }, { "files", static_cast<int>(files.size()) }, { "moved", moved }, { "failed", failed }, { "kept", static_cast<int>(files.size()) - moved - failed }, { "hashesKept", hashesKept }, { "seconds", elapsed.count() }, { "waitedForHashesSeconds", waitedForHashes.count() } }));
    return stayingHashes;
}

// FD-8165: files the last sync left on this side at the same size, whose hash keeps them here again.
// The estimate expects only the others to move. Without hashes nothing is known: every file counts as
// unscanned, which the pass's expected share already covers.
std::vector<bool> filesExpectedToStay(bool onDirty, const std::vector<SyncFile> &files, bool hashFiles) {
    std::vector<bool> stays(files.size(), false);
    if (!hashFiles)
        return stays;
    const auto &hashes = onDirty ? SecurityStorageGlobal::filesHashOnDirty : SecurityStorageGlobal::filesHashOnClean;
    const auto &sizes = onDirty ? SecurityStorageGlobal::fileSizesOnDirty : SecurityStorageGlobal::fileSizesOnClean;
    for (size_t index = 0; index < files.size(); ++index) {
        const auto hash = hashes.find(files[index].path);
        const auto size = sizes.find(files[index].path);
        if (hash == hashes.end() || hash->second.empty() || size == sizes.end() || size->second != files[index].size)
            continue;
        // Allowed files belong on Clean, the rest on Dirty
        stays[index] = FileHashManager::IsValidFile(hash->second) != onDirty;
    }
    return stays;
}

// Runs action with both partitions mounted read-write. False when either mount failed.
bool runWithBothMounted(OtgDevice outer, OtgDevice inner, const std::function<void(const OtgInfo &outerInfo, const OtgInfo &innerInfo)> &action) {
    bool innerMounted = false;
    const auto withOuterMounted = [&innerMounted, inner, &action](const OtgInfo &outerInfo) {
        const auto withBothMounted = [&action, &outerInfo](const OtgInfo &innerInfo) { action(outerInfo, innerInfo); };
        innerMounted = OtgDeviceManager::RunAfterMountOtgDevice(inner, false, withBothMounted).first;
    };
    const bool outerMounted = OtgDeviceManager::RunAfterMountOtgDevice(outer, false, withOuterMounted).first;
    return outerMounted && innerMounted;
}

// Pass 1 of the Kiosk reconcile: Dirty hands the files the Kiosk allowed over to Clean.
void moveAllowedFilesToClean(const OtgInfo &cleanInfo, const OtgInfo &dirtyInfo, const MoveCallback &onMoved) {
    const auto dirtyFiles = listSyncFiles(dirtyInfo.mountPoint);
    const auto cleanFiles = listSyncFiles(cleanInfo.mountPoint);
    auto &progress = currentSyncProgress();
    progress.beginSyncPasses(SyncProgress::SyncKind::Kiosk);
    const bool hashFiles = scanResultNeedsHashes();
    // Until files are decided, expect the worst: every Dirty file moves (none can without an Allowed
    // scan result), and the Clean re-check moves every Clean file back, but those the last sync left
    // where their hash keeps them. The estimate only drops.
    const double expectedMoveShare = FileHashManager::HasAllowedFile() ? 1.0 : 0.0;
    progress.beginPass({ sizesOf(dirtyFiles), expectedMoveShare, sizesOf(cleanFiles), hashFiles, SyncProgress::Partition::Dirty,
            filesExpectedToStay(true, dirtyFiles, hashFiles), filesExpectedToStay(false, cleanFiles, hashFiles), hashFiles });
    alwaysLogAsDebug("hash and move pass starts", 0, (json11::Json::object{ { "from", "dirty" }, { "files", static_cast<int>(dirtyFiles.size()) }, { "bytes", static_cast<double>(totalBytes(dirtyFiles)) }, { "hashes", hashFiles } }));
    SecurityStorageGlobal::filesHashOnDirty = hashAndMoveFiles(true, dirtyFiles, onMoved, hashFiles);

    // copy manifest files to clean while both partitions are mounted
    FileHashManager::CopyManifestsToClean(
            dirtyInfo.mountPoint + SecurityStorageGlobal::opswatDirectory,
            cleanInfo.mountPoint + SecurityStorageGlobal::opswatDirectory);
    alwaysLogAsDebug("delete empty dir on dirty storage", 0, dirtyInfo.mountPoint);
    SecurityStorageUtils::DeleteEmptyDirsByCmd(dirtyInfo.mountPoint);
}

// Clean hands new and changed files, and files that lost their validation, back to Dirty.
void moveNotAllowedFilesToDirty(const OtgInfo &cleanInfo, bool continuesKioskSync, const MoveCallback &onMoved) {
    const auto cleanFiles = listSyncFiles(cleanInfo.mountPoint);
    const bool hashFiles = scanResultNeedsHashes();
    alwaysLogAsDebug("hash and move pass starts", 0, (json11::Json::object{ { "from", "clean" }, { "files", static_cast<int>(cleanFiles.size()) }, { "bytes", static_cast<double>(totalBytes(cleanFiles)) }, { "continuesKioskSync", continuesKioskSync }, { "hashes", hashFiles } }));
    auto &progress = currentSyncProgress();
    if (!continuesKioskSync)
        progress.beginSyncPasses(SyncProgress::SyncKind::HostComputer); // in the Kiosk reconcile it finishes the bar
    // Until files are decided, expect the worst: every one moves, but those the last sync kept here
    progress.beginPass({ sizesOf(cleanFiles), 1.0, {}, false, SyncProgress::Partition::Clean, filesExpectedToStay(false, cleanFiles, hashFiles), {}, hashFiles });
    SecurityStorageGlobal::filesHashOnClean = hashAndMoveFiles(false, cleanFiles, onMoved, hashFiles);

    alwaysLogAsDebug("delete empty dir on clean storage", 0, cleanInfo.mountPoint);
    SecurityStorageUtils::DeleteEmptyDirsByCmd(cleanInfo.mountPoint);
}
} // namespace

// Maps an absolute storage path to the UI browse path ("Clean Files/..." or
// "Unscanned Files/..."), the same labels ResolveUiPathToStorage understands.
std::string ToUiBrowsePath(const std::string& absPath) {
    auto mapUnderMount = [&absPath](OtgDevice device, const std::string& label) -> std::string {
        std::string root = OtgUtils::GetOtgInfo(device).mountPoint;
        while (!root.empty() && root.back() == '/') root.pop_back();
        if (root.empty() || absPath.compare(0, root.size(), root) != 0)
            return {};
        if (absPath.size() > root.size() && absPath[root.size()] != '/')
            return {};
        return label + absPath.substr(root.size());
    };
    std::string uiPath = mapUnderMount(OtgDevice::StorageClean, "Clean Files");
    if (uiPath.empty())
        uiPath = mapUnderMount(OtgDevice::StorageDirty, "Unscanned Files");
    return uiPath.empty() ? absPath : uiPath;
}

// A move can fail because the disk is truly full (ENOSPC) or because the source file is
// unreadable (e.g. EIO on corrupted NTFS records) — cross-check real free space to tell apart.
// Only a genuinely full disk (no free space) reports ErrorFullDisk, which is the state that
// blocks copying; any remaining free space (Good or Low) means the failure is corrupted files.
// connectedKiosk records whether this ran inside the two-way kiosk reconcile, so the retry
// after the user deletes files uses the same direction (see refreshAfterDeleteFile).
void ReportSyncFilesFailure(const json11::Json::array& failedFiles, bool connectedKiosk) {
    auto spaceState = GetCurrentStorageState(GetFreeSpace());
    if (spaceState == SecurityStorage::SecurityStorageSpaceState::Full) {
        alwaysLogAsError("clean or dirty disk is full", 0, {});
        SetSecurityStorageStatus(SecurityStorage::SecurityStorageState::Error, json11::Json::object {{"error", static_cast<int>(SecurityStorage::SecurityStorageErrorCode::ErrorFullDisk)}, {"detail", "sync files failed"}, {"connectedKiosk", connectedKiosk}});
        return;
    }
    alwaysLogAsError("move failed on unreadable files while disk has free space", 0, (json11::Json::object {{"corrupted_files", failedFiles}}));
    SecurityStorageGlobal::corruptedDeleteRemovedNothing = false; // a new error: no delete tried on it yet
    SetSecurityStorageStatus(SecurityStorage::SecurityStorageState::Error, json11::Json::object {
        {"error", static_cast<int>(SecurityStorage::SecurityStorageErrorCode::ErrorCorruptedFiles)},
        {"detail", "corrupted files detected during sync"},
        {"corrupted_files", failedFiles},
        {"connectedKiosk", connectedKiosk}});
}

// connectedKiosk = true only when called as part of the two-way kiosk reconcile
// (SyncFilesBetweenCleanAndDirty); it is stamped into a sync failure so the later retry
// picks the same direction. SyncFilesFromDirtyToClean only ever runs inside that reconcile.
bool SyncFilesFromDirtyToClean(bool connectedKiosk) {
    alwaysLogAsDebug("hash files on dirty and move valid ones to clean", 0, {});
    SecurityStorageGlobal::movedThisSync.clear(); // FD-9022: this sync's moves only
    bool syncFilesSuccess = true;
    json11::Json::array failedFiles;
    const MoveCallback collectFailure = [&syncFilesSuccess, &failedFiles](const std::string &from, const std::string &, bool success) {
        if (!success) {
            syncFilesSuccess = false;
            failedFiles.push_back(ToUiBrowsePath(from));
        }
    };
    const auto moveFiles = [&collectFailure](const OtgInfo &cleanInfo, const OtgInfo &dirtyInfo) {
        moveAllowedFilesToClean(cleanInfo, dirtyInfo, collectFailure);
    };
    if (!runWithBothMounted(OtgDevice::StorageClean, OtgDevice::StorageDirty, moveFiles)) {
        alwaysLogAsError("mount storages for sync files failed", 0, {});
        SetSecurityStorageStatus(SecurityStorage::SecurityStorageState::Error, json11::Json::object {{"error", static_cast<int>(SecurityStorage::SecurityStorageErrorCode::ErrorMountUmount)}, {"detail", "mount dirty storage for sync files failed"}});
        return false;
    }

    if (!syncFilesSuccess) {
        // ReportSyncFilesFailure decides full-disk vs corrupted-files
        ReportSyncFilesFailure(failedFiles, connectedKiosk);
        return false;
    }
    alwaysLogAsDebug("sync files between clean and dirty success", 0, {});

    return true;
}

// connectedKiosk defaults to false: a standalone clean->dirty sync is the copy-file (user
// computer) path, so its failure retries one-way. Passed true only from the two-way reconcile.
bool SyncFilesFromCleanToDirty(bool connectedKiosk = false) {
    alwaysLogAsDebug("hash files on clean and move new/changed ones to dirty", 0, {});
    // FD-9022: only the Kiosk sync's first pass, just before, leaves moved files here; none outlives this pass
    if (!connectedKiosk)
        SecurityStorageGlobal::movedThisSync.clear();
    struct ForgetMoves {
        ~ForgetMoves() { SecurityStorageGlobal::movedThisSync.clear(); }
    } forgetMoves;
    bool syncFilesSuccess = true;
    json11::Json::array failedFiles;
    const MoveCallback collectFailure = [&syncFilesSuccess, &failedFiles](const std::string &from, const std::string &, bool success) {
        if (!success) {
            syncFilesSuccess = false;
            failedFiles.push_back(ToUiBrowsePath(from));
        }
    };
    const auto moveFiles = [&collectFailure, connectedKiosk](const OtgInfo &, const OtgInfo &cleanInfo) {
        moveNotAllowedFilesToDirty(cleanInfo, connectedKiosk, collectFailure);
    };
    if (!runWithBothMounted(OtgDevice::StorageDirty, OtgDevice::StorageClean, moveFiles)) {
        alwaysLogAsError("mount storages for sync files failed", 0, {});
        SetSecurityStorageStatus(SecurityStorage::SecurityStorageState::Error, json11::Json::object {{"error", static_cast<int>(SecurityStorage::SecurityStorageErrorCode::ErrorMountUmount)}, {"detail", "mount dirty storage for sync files failed"}});
        return false;
    }

    if (!syncFilesSuccess) {
        // ReportSyncFilesFailure decides full-disk vs corrupted-files
        ReportSyncFilesFailure(failedFiles, connectedKiosk);
        return false;
    }
    alwaysLogAsDebug("sync files between clean and dirty success", 0, {});
    return true;
}

bool SyncFilesBetweenCleanAndDirty() {
    // update filehash table and manifest file on dirty storage
    alwaysLogAsDebug("refresh scan report on dirty", 0, {});
    {
        std::lock_guard<std::mutex> lock(SecurityStorageGlobal::waitSyncFilesBetweenCleanAndDirtyFinished.first);
        SecurityStorageGlobal::syncingFilesBetweenCleanAndDirty = true;
    }
    if (!RefreshScanReportOnDirty()) {
        alwaysLogAsError("refresh scan report on dirty failed", 0, {});
        SetSecurityStorageStatus(SecurityStorage::SecurityStorageState::Error, json11::Json::object {{"error", static_cast<int>(SecurityStorage::SecurityStorageErrorCode::ErrorMountUmount)}, {"detail", "mount dirty storage for parse scan report failed"}});
        {
            std::lock_guard lock(SecurityStorageGlobal::waitSyncFilesBetweenCleanAndDirtyFinished.first);
            SecurityStorageGlobal::syncingFilesBetweenCleanAndDirty = false;
        }
        SecurityStorageGlobal::waitSyncFilesBetweenCleanAndDirtyFinished.second.notify_all();
        return false;
    }

    bool syncDirtyToCleanSuccess = SyncFilesFromDirtyToClean(true);
    bool syncCleanToDirtySuccess = SyncFilesFromCleanToDirty(true);

    {
        std::lock_guard lock(SecurityStorageGlobal::waitSyncFilesBetweenCleanAndDirtyFinished.first);
        SecurityStorageGlobal::syncingFilesBetweenCleanAndDirty = false;
    }
    SecurityStorageGlobal::waitSyncFilesBetweenCleanAndDirtyFinished.second.notify_all();
    return syncDirtyToCleanSuccess && syncCleanToDirtySuccess;
}

bool VerifyTokenFile(std::string session) {
    alwaysLogAsDebug("VerifyTokenFile", 0, {});

    // read the special file
    OtgDevice otgDevice = OtgDevice::StorageClean;
    std::string token;
    auto mountSuccess = OtgDeviceManager::RunAfterMountOtgDevice(otgDevice, true, [&token](OtgInfo otg) {
        auto stream = SecurityStorageUtils::OpenFileToStream(otg.mountPoint + SecurityStorageGlobal::pathToTokenFile);
        if (stream.good()) {
            token = std::string(std::istreambuf_iterator<char>(stream.get()), std::istreambuf_iterator<char>());
        }
    });

    if (!mountSuccess.first) {
        alwaysLogAsError("failed to mount otg storage", mountSuccess.second, (json11::Json::object { { "OtgDevice", OtgUtils::GetOtgName(otgDevice) }, { "mountSuccess", mountSuccess.first } }));
        return false;
    }

    if (!SecurityStorageUtils::VarifyToken(session, token)) {
        alwaysLogAsDebug("token is invalid", 0, (json11::Json::object { { "OtgDevice", OtgUtils::GetOtgName(otgDevice) }, { "mountSuccess", mountSuccess.first } }));
        return false;
    }

    alwaysLogAsDebug("token is valid", 0, (json11::Json::object { { "OtgDevice", OtgUtils::GetOtgName(otgDevice) }, { "mountSuccess", mountSuccess.first } }));
    return true;
}

bool WaitToConnectToKiosk(int timeoutSeconds = 30) {
    std::string session = SecurityStorageUtils::MakeUuid();
    if (session.empty()) {
        alwaysLogAsError("session not generated", 0, {});
        return false;
    }

    if (IsCableRemovedOrDisabled()) {
        alwaysLogAsError("cable removed or sd card removed", 0, {});
        return false;
    }
    // polling 10s for detecting connected is kiosk or not
    auto stopTime = chrono::steady_clock::now() + std::chrono::seconds(timeoutSeconds);
    auto connectedKiosk = false;
    while (std::chrono::steady_clock::now() < stopTime) {
        if (IsCableRemovedOrDisabled()) {
            alwaysLogAsDebug("cable removed or sd card removed", 0, {});
            break;
        }

        connectedKiosk=VerifyTokenFile(session);
        if (connectedKiosk) {
            alwaysLogAsDebug("connected to kiosk", 0, {});
            break;
        }
        this_thread::sleep_for(1s); // give cpu a break
    }
    return connectedKiosk;
}

std::pair<bool, json11::Json::object> CheckIfStorageFsTypeIsSupported(bool userAllowedModifyStorages) {
    // The partition checks below read what a host last wrote, possibly through the whole-disk view
    SecurityStorageUtils::flushStorageCaches();
    // fix partitions if needed
    if (!SecurityStorageUtils::FixPartitions(OtgUtils::GetOtgInfo(OtgDevice::StorageDrive).devNode, userAllowedModifyStorages)) {
        alwaysLogAsError("fix partitions failed", 0, {});
        return { false, {} };
    }

    // SystemBusy is not checked: it has no backing image of its own ("closed" parks OTG on the
    // empty-LUN ops-busy gadget), so there is no filesystem to validate.
    auto cleanStorageFsType = OtgUtils::GetOtgInfo(OtgDevice::StorageClean).GetFsType(userAllowedModifyStorages);
    auto dirtyStorageFsType = OtgUtils::GetOtgInfo(OtgDevice::StorageDirty).GetFsType(userAllowedModifyStorages);
    auto configStorageFsType = OtgUtils::GetOtgInfo(OtgDevice::SystemConfig).GetFsType(userAllowedModifyStorages);
    bool cleanStorageValid = cleanStorageFsType != OtgInfo::Type::none && cleanStorageFsType != OtgInfo::Type::unknown;
    bool dirtyStorageValid = dirtyStorageFsType == OtgInfo::Type::ntfs;
    bool configStorageValid = configStorageFsType == OtgInfo::Type::fat32;

    json11::Json::object json = {};
    if (!cleanStorageValid)
        json["clean"] = json11::Json::object { { "fstype", OtgInfo::ConvertToString(cleanStorageFsType) }, { "expected", "ntfs/fat32" } };
    if (!dirtyStorageValid)
        json["dirty"] = json11::Json::object { { "fstype", OtgInfo::ConvertToString(dirtyStorageFsType) }, { "expected", "ntfs" } };
    if (!configStorageValid)
        json["config"] = json11::Json::object { { "fstype", OtgInfo::ConvertToString(configStorageFsType) }, { "expected", "fat32" } };
    alwaysLogAsDebug("check if storage fs type is supported", 0, json);

    return { cleanStorageValid && dirtyStorageValid && configStorageValid, json };
}

// sync changes from clean to dirty and while update filehash on dirty
// if connect kiosk show dirty storage
void SyncFilesWhenCableInserted() {
    // determine sync mode from storageToShow (set by UI via SetStorageToShow)
    auto currentOTGDevice = GetCurrentOtgDevice();
    bool connectedKiosk = currentOTGDevice == OtgDevice::StorageDirty ||
                          currentOTGDevice == OtgDevice::StorageDrive;
    if (connectedKiosk) {
        alwaysLogAsDebug("current show is dirty, will sync files between clean and dirty when cable removed", 0, {});
        SetSecurityStorageStatus(SecurityStorage::SecurityStorageState::ConnectedToKiosk, {});
    } else if (currentOTGDevice == OtgDevice::StorageClean) {
        alwaysLogAsDebug("current show is clean, will sync files from clean to dirty when cable removed", 0, {});
        SetSecurityStorageStatus(SecurityStorage::SecurityStorageState::ConnectedToUserComputer, {});
    }

    alwaysLogAsDebug("waiting for cable remove", 0, {});
    auto reason = WaitForOtgCableRemovedOrDisabled(); // reason : {cable removed, disabled}

    // Refresh after wait: user may have switched storage during the wait, so the local
    // currentOTGDevice captured at the top of this function is stale.
    currentOTGDevice = GetCurrentOtgDevice();
    connectedKiosk = currentOTGDevice == OtgDevice::StorageDirty ||
                     currentOTGDevice == OtgDevice::StorageDrive;

    if (currentOTGDevice == OtgDevice::SystemBusy) {
        alwaysLogAsDebug("current show is busy, no need to sync files, keep current status", 0, {});
        return;
    }

    // If recovering from ErrorFullDisk/ErrorCorruptedFiles (user may have deleted files),
    // reset to Initializing now — after the user has had a chance to interact with storage.
    // This unblocks subsequent CableRemoved/SyncFileFinished status updates which would
    // otherwise be gated by the Error-state guard in SetSecurityStorageStatus.
    {
        auto [errState, errData] = statusSnapshot();
        int errorCode = json11::Json(errData)["error"].int_value();
        bool isRecoverableError = errState == SecurityStorage::SecurityStorageState::Error
            && (errorCode == static_cast<int>(SecurityStorage::SecurityStorageErrorCode::ErrorFullDisk)
                || errorCode == static_cast<int>(SecurityStorage::SecurityStorageErrorCode::ErrorCorruptedFiles));
        if (isRecoverableError) {
            alwaysLogAsDebug("recover from recoverable sync error: reset status to Initializing before retry sync", 0, {});
            SetSecurityStorageStatus(SecurityStorage::SecurityStorageState::Initializing, {});
        }
    }

    // Reported even after a switch to Drive mode disabled it: the UI keeps a certificate import off meanwhile
    SetSecurityStorageStatus(SecurityStorage::SecurityStorageState::CableRemoved, {});
    currentSyncProgress().beginSync(connectedKiosk ? SyncProgress::SyncKind::Kiosk : SyncProgress::SyncKind::HostComputer);
    SyncTicker ticker(currentSyncProgress());
    if (!reason.second) { // make sure SecurityStorage not disabled
        alwaysLogAsDebug("switch otg device to busy", 0, {});
        if (!SecurityStorage::SetStorageToShow(OtgDevice::SystemBusy, false)) {
            alwaysLogAsError("show otg storage to busy fail", 0, {});
            return;
        }
        if (IsSdCardRemoved()) {
            alwaysLogAsError("sd card removed, stop sync files", 0, {});
            OtgManager::getInstance().parkOtgOnBusy();
            return;
        }
    }
    // FD-8523: now that no host can write, and before anything below mounts, fixes or writes the storage
    WriteTracking writeTracking;

    // check storage fs type BEFORE anything else — both free-space probe and sync touch
    // the filesystem (mount, iterate, status) and can throw / crash on a corrupted or
    // unsupported filesystem.
    auto [supported, json] = CheckIfStorageFsTypeIsSupported(false);
    if (!supported) {
        alwaysLogAsDebug("storage fs type not supported", 0, json);
        SetSecurityStorageStatus(SecurityStorage::SecurityStorageState::Error, json11::Json::object {{"error", static_cast<int>(SecurityStorage::SecurityStorageErrorCode::ErrorStorageFormat)}, { "detail", json }});
        return;
    }

    // check free space before sync files
    // Kiosk sync only reorganizes files between dirty and clean (no net new data), so it
    // can proceed even when SFS is full. Only block for non-kiosk path where user may have
    // added data that needs space on dirty.
    UsedSizes usedSizes;
    if (GetFreeSpace(false, &usedSizes) <= 0) {
        RefreshDirtyFileListWithoutHashing();
        alwaysLogAsError(simple_format("no free space on secure storage, can't sync files (freeSpace=%, capacity=%)",
                                       GetFreeSpace(), OtgUtils::GetOtgInfo(OtgDevice::StorageClean).capacity), 0, {});
        SetSecurityStorageStatus(SecurityStorage::SecurityStorageState::Error,
            json11::Json::object{{"error", static_cast<int>(SecurityStorage::SecurityStorageErrorCode::ErrorFullDisk)},
            {"connectedKiosk", connectedKiosk},
            {"detail", "no free space on secure storage to sync files"}});
        return;
    }

    currentSyncProgress().storageMeasured(usedSizes.clean, usedSizes.dirty);

    // sync files based on storage mode
    if (connectedKiosk) {
        setSyncStatus(SecurityStorage::SecurityStorageState::StartSyncFilesFromDirtyToClean);
        alwaysLogAsDebug("sync files between clean and dirty", 0, {});
        if (!SyncFilesBetweenCleanAndDirty()) {
            alwaysLogAsError("sync files between clean and dirty failed", 0, {});
            return;
        }
    } else {
        setSyncStatus(SecurityStorage::SecurityStorageState::StartSyncFilesFromCleanToDirty);
        alwaysLogAsDebug("sync files from clean to dirty", 0, {});
        // Re-evaluate validity BEFORE moving: expiry is time-based and the user may have dropped
        // a new manifest on clean during the PC session, so the move below must use the current
        // manifest state - files that lost validation get moved back to dirty right here (FD-7106)
        if (!RefreshScanReportOnDirty()) {
            alwaysLogAsError("refresh scan report before clean-to-dirty sync failed", 0, {});
        }
        rehashDirtyIfReportNeedsIt();
        if (!SyncFilesFromCleanToDirty()) {
            alwaysLogAsError("sync files from clean to dirty failed", 0, {});
            return;
        }
    }

    // FD-8523: before a host can have the storage again, so where the hashed files are is still what SMC left
    writeTracking.complete();

    finishSyncProgress();
    SetSecurityStorageStatus(SecurityStorage::SecurityStorageState::SyncFileFinished, {});
    showDefaultStorage(); // back to the default mode
}

void SyncFilesThread() {
    alwaysLogAsDebug("ProcessingThread started", 0, {});
    while (!IsCableRemovedOrDisabled()) {
        // sync files
        SyncFilesWhenCableInserted();
    };
    alwaysLogAsDebug("ProcessingThread finished", 0, {});
    SecurityStorageGlobal::syncFilesThreadIsRunning.store(false);
    SecurityStorageGlobal::waitSyncFilesThreadFinished.second.notify_all(); // notify wait thread to finish
}

void StartSyncFilesThread() {
    if (SecurityStorageGlobal::syncFilesThreadIsRunning.load()) { // exit if already running
        alwaysLogAsDebug("StartProcessingThread already running", 0, {});
        return;
    }
    std::lock_guard lk(SecurityStorageGlobal::syncFilesThreadMutex);
    if (SecurityStorageGlobal::syncFilesThread.joinable())
        SecurityStorageGlobal::syncFilesThread.join();
    SecurityStorageGlobal::syncFilesThreadIsRunning.store(true);
    SecurityStorageGlobal::syncFilesThread = std::thread([](){ SyncFilesThread(); });
}

bool WaitForSyncFilesThreadFinished() {
    std::unique_lock<std::mutex> lock(SecurityStorageGlobal::waitSyncFilesThreadFinished.first);
    SecurityStorageGlobal::waitSyncFilesThreadFinished.second.wait(lock, [&]() {
        return !SecurityStorageGlobal::syncFilesThreadIsRunning.load() || !::IsSecurityStorageEnabled();
    });
    return ::IsSecurityStorageEnabled();
}

bool WaitForSyncFilesBetweenCleanAndDirty() {
    std::unique_lock lock(SecurityStorageGlobal::waitSyncFilesBetweenCleanAndDirtyFinished.first);
    SecurityStorageGlobal::waitSyncFilesBetweenCleanAndDirtyFinished.second.wait(lock, [&]() {
        return !SecurityStorageGlobal::syncingFilesBetweenCleanAndDirty || !::IsSecurityStorageEnabled();
    });
    return ::IsSecurityStorageEnabled();
}

// Decides what to do when cable is inserted while in Error state.
// Returns true if caller should stop (non-recoverable error: re-show error, hide storage).
// Returns false if caller should continue normal flow (no error, OR ErrorFullDisk which
// the user can recover from by deleting files — sync will retry on cable remove).
bool ReshowErrorAndStopIfAny() {
    auto [currentState, data] = statusSnapshot();
    if (currentState != SecurityStorage::SecurityStorageState::Error)
        return false;

    // ErrorFullDisk/ErrorCorruptedFiles are recoverable: user can delete files (freeing
    // space or removing corrupted ones). Keep Error status now so UI keeps showing
    // StorageError while user interacts with storage. The Initializing reset (to bypass
    // the Error-state guard) happens later in SyncFilesWhenCableInserted, after wait
    // wakes — right before retry sync.
    int errorCode = json11::Json(data)["error"].int_value();
    if (errorCode == static_cast<int>(SecurityStorage::SecurityStorageErrorCode::ErrorFullDisk)
        || errorCode == static_cast<int>(SecurityStorage::SecurityStorageErrorCode::ErrorCorruptedFiles)) {
        alwaysLogAsDebug("recoverable sync error - allow user to access storage to delete files; sync will retry on cable remove", 0, {});
        return false;
    }

    alwaysLogAsDebug("non-recoverable error state, re-show error and skip sync thread", 0, {});
    SetSecurityStorageStatus(currentState, data); // re-fire so UI shows the error page again
    SecurityStorage::SetStorageToShow(OtgDevice::SystemBusy, false); // hide OTG storage
    return true;
}

void OnCableInsertAsPeripheral() {
    alwaysLogAsDebug("OnCableInsertAsPeripheral", 0, {});
    if (ReshowErrorAndStopIfAny()) return;

    if ( !SecurityStorageUtils::WaitForOtgAvailable(1) ) { // we can't start otg when otg device not available, rebind otg driver can make otg device available, but not sure if any other problem
        alwaysLogAsDebug("otg device not available, inserted power cable", 0, {});
        return;
    }

    SetOtgCableRemoved(false);
    StartSyncFilesThread();
}

// Variant for initial cable state recovery: skip WaitForOtgAvailable.
// Cable was plugged before listener started; init script already ran so OTG is ready.
// Waiting here would open a race window where user can unplug the cable + listener fires
// OnCableRemove during the wait, then SetOtgCableRemoved(false) below overwrites it.
void OnCableInsertAsPeripheralInitial() {
    alwaysLogAsDebug("OnCableInsertAsPeripheralInitial", 0, {});
    if (ReshowErrorAndStopIfAny()) return;
    SetOtgCableRemoved(false);
    StartSyncFilesThread();
}

void OnCableRemove() {
    alwaysLogAsDebug("OnCableRemove", 0, {});
    SetOtgCableRemoved(true);
}

void OnDiskChange() {
    alwaysLogAsDebug("OnDiskChange", 0, {});
}

void OnDiskAdd() {
    alwaysLogAsDebug("OnDiskAdd", 0, {});
}

void OnDiskRemove() {
    alwaysLogAsDebug("OnDiskRemove", 0, {});
}

void InternalStopSecurityStorage() {
    alwaysLogAsDebug("internal stop security storage", 0, {});
    // 1. keep security storage enabled
    // SetSecurityStorageEnabled(true);
    SecurityStorage::SetStorageToShow(OtgDevice::SystemBusy, false);
    // 2. stop disk monitor
    DiskMonitor::I().StopListen();
    // 3. stop sync files thread by cable remove
    SetOtgCableRemoved(true);
    // 4. wait for file sync thread finish
    WaitForSyncFilesThreadFinished();
    // 5. drop a file list's mount before security_storage_init.sh can unmount it (FD-8146)
    OtgDeviceManager::UnmountAllStorage();
    // 6. stop current otg
    OtgManager::getInstance().stopOtg();
}
};

namespace FileHashManager {
std::unordered_map<Sha256, json11::Json::object> filesScanReport;
bool invalidCertConfig = false;
Certificate::ManifestFailure manifestFailure = Certificate::ManifestFailure::None;
std::string manifestFailureDetail;
std::string nextRecheckDeadline;
bool lastCertExists = false;
std::unordered_set<Sha256> unvalidatedScanHashes;
}

namespace Certificate {
const std::string certificateFile = SecurityStorageGlobal::pathToCertificate;
std::atomic<bool> stopSyncCertificateThread = true;
std::atomic<bool> syncCertificateRunning = false;
std::atomic<bool> enabled = false;
std::atomic<bool> requestSyncFiles = false;
std::atomic<bool> invalidCertFromCm = false;
}
//////////////////////////////////////

namespace SecurityStorage {

bool SetStorageToShow(OtgDevice storage, bool updateUI) {
    alwaysLogAsDebug(simple_format("%: %",__FUNCTION__, OtgUtils::GetOtgName(storage)), 0, {});
    OtgDevice otgToShow;
    SecurityStorage::SecurityStorageState status;
    auto cableConnected = !IsCableRemovedOrDisabled();
    switch (storage) {
        case OtgDevice::StorageDirty:
        case OtgDevice::StorageDrive:
            otgToShow = OtgDevice::StorageDrive;
            status = cableConnected ? SecurityStorage::SecurityStorageState::ConnectedToKiosk :
                                SecurityStorage::SecurityStorageState::WaitingForInsertIntoKiosk;
            break;
        case OtgDevice::StorageClean:
            otgToShow = OtgDevice::StorageClean;
            status = cableConnected ? SecurityStorage::SecurityStorageState::ConnectedToUserComputer :
                                SecurityStorage::SecurityStorageState::WaitingForInsertIntoComputer;
            break;
        case OtgDevice::SystemBusy:
            otgToShow = OtgDevice::SystemBusy;
            status = SecurityStorage::SecurityStorageState::WaitingForOpenClean;
            break;
        default:
            alwaysLogAsError(simple_format("%: invalid storage %", __FUNCTION__, static_cast<int>(storage)), 0, {});
            SetSecurityStorageStatus(SecurityStorage::SecurityStorageState::Error, json11::Json::object {{"error", static_cast<int>(SecurityStorage::SecurityStorageErrorCode::ErrorSetupOtgStorage)}, {"detail", "invalid storage in SetStorageToShow"}});
            return false;
    }

    if (!IsSecurityStorageEnabled()) {
        SetCurrentOtgDevice(otgToShow);
        return true;
    }

    if (storage == OtgDevice::SystemBusy){
        // Park on the shared idle gadget: the host sees a device with no media, and it goes through
        // the same switch path as every other mode.
        if (!OtgManager::getInstance().parkOtgOnBusy()) {
            alwaysLogAsError(simple_format("%: failed to park OTG on the idle gadget", __FUNCTION__), 0, {});
            SetSecurityStorageStatus(SecurityStorage::SecurityStorageState::Error, json11::Json::object {{"error", static_cast<int>(SecurityStorage::SecurityStorageErrorCode::ErrorSetupOtgStorage)}, { "detail", "failed to park OTG in SetStorageToShow" }});
            return false;
        }
    } else if (const ShowResult shown = ShowStorage(otgToShow); shown != ShowResult::Shown) {
        // Off here means a certificate import passed the guard above, or Secure Storage stopped mid-call:
        // keep the choice for its next start, as the guard does
        if (shown == ShowResult::Disabled) {
            SetCurrentOtgDevice(otgToShow);
            return true;
        }
        alwaysLogAsError(simple_format("%: switch OTG failed %", __FUNCTION__, OtgUtils::GetOtgName(otgToShow)), 0, {});
        SetSecurityStorageStatus(SecurityStorage::SecurityStorageState::Error, json11::Json::object {{"error", static_cast<int>(SecurityStorage::SecurityStorageErrorCode::ErrorSetupOtgStorage)}, { "detail", "switch OTG failed in SetStorageToShow" }});
        return false;
    }
    SetCurrentOtgDevice(otgToShow);
    alwaysLogAsDebug(simple_format("%: switch OTG success, current show is %", __FUNCTION__, OtgUtils::GetOtgName(otgToShow)), 0, {});
    if (updateUI) {
        SetSecurityStorageStatus(status, {});
    }
    return true;
}

namespace {
// One setup at a time with a remote wipe (FD-5893), which must not delete under a setup's sync.
std::recursive_mutex setupMutex;

// FD-5893: locked from Central Management -- refused before anything is handed to the host.
bool IsRefusedWhileLocked(const char* what) {
    if (!RemoteControl::IsLocked()) {
        return false;
    }
    alwaysLogAsInfo(simple_format("locked by Central Management: % refused", what), 0, {});
    return true;
}
} // namespace

bool SetupSecurityStorage(MsgServer::Message message) {
    std::lock_guard setupLock(setupMutex);
    alwaysLogAsDebug("setup security storage", 0, {});
    SecurityStorageGlobal::message = message;
    //send certificate info to UI
    Certificate::updateUiCertificateInfo();
    SetCurrentOtgDevice(OtgDevice::SystemBusy);

    SetSecurityStorageStatus(SecurityStorage::SecurityStorageState::Initializing, {});
    // Start-up reconciles the partitions like a Kiosk sync, with its bar from here
    currentSyncProgress().beginSync(SyncProgress::SyncKind::Kiosk, SyncProgress::SyncStart::StartUp);
    SyncTicker ticker(currentSyncProgress());
    // setup dirty and clean loop device for otg storage
    alwaysLogAsDebug("setup block images", 0, {});
    if (!OtgDeviceManager::SetupBlockImages()) {
        alwaysLogAsError("Cannot setup block image", 0, {});
        SetSecurityStorageStatus(SecurityStorage::SecurityStorageState::Error, json11::Json::object {{"error", static_cast<int>(SecurityStorage::SecurityStorageErrorCode::ErrorSetupStorage)}, {"detail", "setup block image failed"}});
        return false;
    }

    // FD-9022: the storage is attached and no host has it (SystemBusy): this sync leaves where its hashed files are
    WriteTracking writeTracking;

    // check storage fs type BEFORE anything else — both free-space probe and sync touch
    // the filesystem (mount, iterate, status) and can throw / crash on a corrupted or
    // unsupported filesystem.
    auto [supported, json] = CheckIfStorageFsTypeIsSupported(false);
    if (!supported) {
        alwaysLogAsDebug("storage fs type not supported", 0, json);
        SetSecurityStorageStatus(SecurityStorage::SecurityStorageState::Error, json11::Json::object {{"error", static_cast<int>(SecurityStorage::SecurityStorageErrorCode::ErrorStorageFormat)}, { "detail", json }});
        return false;
    }

    alwaysLogAsDebug("sync files between clean and dirty", 0, {});
    UsedSizes usedSizes;
    if (GetFreeSpace(false, &usedSizes) <= 0) {
        RefreshScanReportOnDirty(); // make sure unscanned/unsafe files are available on list file
        SecurityStorageGlobal::filesHashOnDirty = GetFilesHash(OtgDevice::StorageDirty);
        alwaysLogAsError("no free space on secure storage, can't sync files", 0, {});
        SetSecurityStorageStatus(SecurityStorage::SecurityStorageState::Error,
            json11::Json::object{{"error", static_cast<int>(SecurityStorage::SecurityStorageErrorCode::ErrorFullDisk)},
            {"connectedKiosk", true},// call SyncFilesBetweenCleanAndDirty
            {"detail", "no free space on secure storage to sync files"}});
        return false;
    }
    currentSyncProgress().storageMeasured(usedSizes.clean, usedSizes.dirty);
    if (!SyncFilesBetweenCleanAndDirty()) { // if failed, the function will set error status, so no need to set error status here
        alwaysLogAsError("sync files between clean and dirty failed", 0, {});
        return false;
    }
    writeTracking.complete();

    finishSyncProgress();
    SetSecurityStorageStatus(SecurityStorage::SecurityStorageState::Inited, {});
    SecurityStorageGlobal::isInitialized = true;
    alwaysLogAsDebug("setup security storage success", 0, {});
    return true;
}

void StopWaitStatusChanged(SecurityStorage::SecurityStorageState state) {
    auto currentState = GetSecurityState().first;
    if (currentState < state) {
        ::StopWaitStatusChanged();
        alwaysLogAsDebug("interrupt wait status changed", 0, (json11::Json::object { { "current state", GetSecurityStorageStatusName(currentState) }, { "target state", GetSecurityStorageStatusName(state) } }));
    } else {
        alwaysLogAsDebug("no need interrupt wait status changed", 0, (json11::Json::object { { "current state", GetSecurityStorageStatusName(currentState) }, { "target state", GetSecurityStorageStatusName(state) } }));
    }
}

void InformSDCardRemoved()
{
    ::OnCableRemove();
}

namespace {
// A re-check when Secure Storage starts hashes every file again, so it shows the bar like any other sync
bool resyncBeforeStart() {
    SetSecurityStorageStatus(SecurityStorage::SecurityStorageState::StartSyncFilesFromDirtyToClean, {});
    currentSyncProgress().beginSync(SyncProgress::SyncKind::Kiosk, SyncProgress::SyncStart::Retry);
    SyncTicker ticker(currentSyncProgress());
    WriteTracking writeTracking; // FD-9022: the caller parked the OTG on busy first
    if (!SyncFilesBetweenCleanAndDirty()) // on failure it sets the error status itself
        return false;
    writeTracking.complete();
    finishSyncProgress();
    // Not SyncFileFinished: it allows browsing, and a host may be attached before Clean is shared
    SetSecurityStorageStatus(SecurityStorage::SecurityStorageState::Starting, {});
    return true;
}
} // namespace

bool StartSecurityStorage() {
    if (IsRefusedWhileLocked("start")) {
        return false;
    }
    alwaysLogAsDebug("start security storage", 0, {});
    SetSecurityStorageEnabled(true);

    if (!OtgManager::getInstance().parkOtgOnBusy()) {
        alwaysLogAsError("failed to park otg on the idle gadget", 0, {});
        SetSecurityStorageStatus(SecurityStorage::SecurityStorageState::Error, json11::Json::object {{"error", static_cast<int>(SecurityStorage::SecurityStorageErrorCode::ErrorSetupOtgStorage)}, { "detail", "failed to park otg on the idle gadget" }});
        return false;
    }

    // wait security storage inited, if not inited, wait until inited or interrupt
    if (!IsSecurityStorageInited()) {
        alwaysLogAsDebug("security storage not init", 0, {});
        if (!WaitUntilStatusChanged({SecurityStorage::SecurityStorageState::Inited, SecurityStorage::SecurityStorageState::Error})) {
            SetSecurityStorageStatus(SecurityStorage::SecurityStorageState::Initializing, {});
            alwaysLogAsDebug("wait security storage init interrupt", 0, {});
            return false;
        }
    }
    // A sync that outlived a trip to Drive mode keeps its state: the screen dropped its copy of the
    // status on the way out, so send it again and the bar comes back at once
    if (isSyncState(SecurityStorageGlobal::status.first)) {
        if (!currentSyncProgress().republish())
            SetSecurityStorageStatus(SecurityStorageGlobal::status.first, {});
    } else {
        SetSecurityStorageStatus(SecurityStorage::SecurityStorageState::Starting, {});
    }

    // wait sync files thread finish
    if(!WaitForSyncFilesThreadFinished()) { // make UI wait not show wrong file count
        return false;
    }
    if (!WaitForSyncFilesBetweenCleanAndDirty()) { // make sure not conflict with sync files thread
        return false;
    }
    if (!OtgManager::getInstance().configSecurityStorageOtg()) {
        SetSecurityStorageStatus(SecurityStorage::SecurityStorageState::Error, json11::Json::object {{"error", static_cast<int>(SecurityStorage::SecurityStorageErrorCode::ErrorSetupOtgStorage)}, { "detail", "failed init security storage" }});
        setCertificateEnabled(false);
        return false;
    }

    // setup disk monitor for both disk and otg notification
    alwaysLogAsDebug("setup disk monitor", 0, {});
    if (!DiskMonitor::I().StartListen({
    { DiskMonitor::DiskEventType::OnCableInsertedAsPeripheral, OnCableInsertAsPeripheral },
    { DiskMonitor::DiskEventType::OnCableInsertedAsPeripheralInitial, OnCableInsertAsPeripheralInitial },
    { DiskMonitor::DiskEventType::OnCableRemoved, OnCableRemove } })) {
        alwaysLogAsError("Cannot Start DiskMonitor", 0, {});
        SetSecurityStorageStatus(SecurityStorage::SecurityStorageState::Error, json11::Json::object {{"error", static_cast<int>(SecurityStorage::SecurityStorageErrorCode::ErrorGeneral)}, { "detail", "Cannot Start DiskMonitor" }});
        return false;
    }

    // check if storage fs type is supported
    // make sure file count is correct, before show error page
    // in case user ignore the error and want to continue scan by kiosk
    auto [supported, json] = CheckIfStorageFsTypeIsSupported(false);
    if (!supported) {
        alwaysLogAsDebug("storage fs type not supported", 0, json);
        SetSecurityStorageStatus(SecurityStorage::SecurityStorageState::Error, json11::Json::object {{"error", static_cast<int>(SecurityStorage::SecurityStorageErrorCode::ErrorStorageFormat)}, { "detail", json }});
        return false;
    }

    // in case some error happens during setup, show error page
    if (SecurityStorageGlobal::status.first == SecurityStorage::SecurityStorageState::Error) {
        const auto data = statusSnapshot().second;
        alwaysLogAsDebug("some error happens during setup, show error page", 0, data);
        SetSecurityStorageStatus(SecurityStorage::SecurityStorageState::Error, data);
        return false;
    }

    if (Certificate::requestSyncFiles.load()) {
        alwaysLogAsDebug("sync certificate file requested, sync files between clean and dirty before start", 0, {});
        if (!resyncBeforeStart()) { // if failed, the function already set a specific error status — don't overwrite it
            alwaysLogAsError("sync files between clean and dirty failed", 0, {});
            return false;
        }
        Certificate::requestSyncFiles.store(false);
    } else if (FileHashManager::NeedsManifestRecheck()) {
        // Something crossed its expiry or the certificate was added/removed since the last parse:
        // re-validate AND move files whose validation no longer holds back to dirty (fail-close),
        // so counts/warning stay consistent with where files actually are. Gated by the cached
        // deadline so the normal SFS entry pays no extra mounts (FD-7106).
        alwaysLogAsDebug("manifest recheck needed on SFS entry, resync files", 0, {});
        if (!resyncBeforeStart()) { // on failure it sets the error status itself
            alwaysLogAsError("sync files between clean and dirty failed on SFS entry", 0, {});
            return false;
        }
    }

    if (!showDefaultStorage()) {
        alwaysLogAsError("show default clean storage failed", 0, {});
        SetSecurityStorageStatus(SecurityStorage::SecurityStorageState::Error, json11::Json::object{ { "error", static_cast<int>(SecurityStorage::SecurityStorageErrorCode::ErrorSetupOtgStorage) }, { "detail", "show default clean storage failed" } });
        return false;
    }
    alwaysLogAsDebug("security storage started success", 0, {});
    return true;
}

void StopSecurityStorage() {
    alwaysLogAsDebug("stop security storage", 0, {});
    // A file list left open keeps its partition mounted rw through Drive mode (FD-8146)
    OtgDeviceManager::UnmountAllStorage();
    if (!::IsSecurityStorageEnabled()) {
        alwaysLogAsDebug("security storage not enable", 0, {});
        return;
    }
    DiskMonitor::I().StopListen();
    OtgManager::getInstance().parkOtgOnBusy();
    if (IsCableRemovedOrDisabled()) {
        SetCurrentOtgDevice(OtgDevice::SystemBusy);
    } else {
        OnCableRemove();
    }
    SetSecurityStorageEnabled(false);
    // SetSecurityStorageStatus(SecurityStorage::SecurityStorageState::Stopped, {});
    alwaysLogAsDebug("security storage stoped success", 0, {});
}

// Deliberately outside StopSecurityStorage(): that early-returns when security storage is
// disabled, and the handle can still be joinable on exactly that path.
void JoinSyncFilesThread() {
    std::lock_guard lk(SecurityStorageGlobal::syncFilesThreadMutex);
    if (SecurityStorageGlobal::syncFilesThread.joinable())
        SecurityStorageGlobal::syncFilesThread.join();
}

std::pair<SecurityStorage::SecurityStorageState, json11::Json::object> GetSecurityState() {
    return statusSnapshot();
}

bool IsSecurityStorageEnabled() {
    return ::IsSecurityStorageEnabled() || Certificate::IsCertificateEnabled();
}

bool IsSfsModeActive() {
    return ::IsSecurityStorageEnabled();
}

void SecureStorageNavigateBack() {
    if (SecurityStorageGlobal::status.first == SecurityStorage::SecurityStorageState::Error) {
        const auto data = statusSnapshot().second;
        alwaysLogAsDebug("some error happens during setup, show error page", 0, data);
        SetSecurityStorageStatus(SecurityStorage::SecurityStorageState::Error, data);
    }
    ::OnCableRemove();
}

// Format the clean partition to a fresh NTFS and reset its hash table.
bool FormatCleanPartition() {
    auto info = OtgUtils::GetOtgInfo(OtgDevice::StorageClean);
    // browse/delete leaves a persistent mount; mkfs refuses a mounted device, so unmount first
    OtgDeviceManager::EnsureStorageUnmounted(OtgDevice::StorageClean);
    if (!SecurityStorageUtils::FormatStorage(info.devNode, "ntfs", "-f")) {
        alwaysLogAsError("format clean storage failed", 0, (json11::Json::object { { "devNode", info.devNode } }));
        return false;
    }
    alwaysLogAsDebug("format clean storage success, clean file hash table", 0, {});
    SecurityStorageGlobal::filesHashOnClean = {};
    return true;
}

// Format the dirty partition to a fresh NTFS, preserving the scan report across it.
bool FormatDirtyPartition() {
    auto info = OtgUtils::GetOtgInfo(OtgDevice::StorageDirty);
    FileHashManager::SaveScanReport();
    // browse/delete leaves a persistent mount; mkfs refuses a mounted device, so unmount first
    OtgDeviceManager::EnsureStorageUnmounted(OtgDevice::StorageDirty);
    if (!SecurityStorageUtils::FormatStorage(info.devNode, "ntfs", "-f")) {
        alwaysLogAsError("format dirty storage failed", 0, (json11::Json::object { { "devNode", info.devNode } }));
        return false;
    }
    alwaysLogAsDebug("format dirty storage success, restore scan report", 0, {});
    FileHashManager::RestoreScanReport();
    alwaysLogAsDebug("format dirty storage success, clean file hash table", 0, {});
    SecurityStorageGlobal::filesHashOnDirty = {};
    return true;
}

// Restart security storage after a format, bypassing the sticky Error state.
bool RestartAfterFormat() {
    if (!SecurityStorageGlobal::isInitialized) {
        alwaysLogAsError("security storage not inited, setup again", 0, {});
        SetupSecurityStorage( SecurityStorageGlobal::message );
    } else {
        SetSecurityStorageStatus(SecurityStorage::SecurityStorageState::Inited, {}); //reset to initializing to trigger UI update
        SetSecurityStorageStatus(SecurityStorage::SecurityStorageState::Starting, {});
    }
    return StartSecurityStorage();
}

bool FormatStorage() {
    alwaysLogAsDebug("format storage", 0, {});
    // stop security storage
    InternalStopSecurityStorage();

    // format storage, clean file hash table and restore scan report
    bool success = true;
    auto [supported, json] = CheckIfStorageFsTypeIsSupported(true);
    if (!supported) {
        alwaysLogAsError("storage fs type not supported", 0, json);
        // An empty map means the check bailed out before it could name the bad partitions (fixing
        // the partition table failed). The storage is still unusable, so format both rather than
        // iterate nothing and report success.
        if (json.empty()) {
            alwaysLogAsError("no partition detail, format both clean and dirty", 0, {});
            if (!FormatCleanPartition())
                success = false;
            if (!FormatDirtyPartition())
                success = false;
        }
        for (auto &[key, _] : json) {
            if (key == "clean" && !FormatCleanPartition()) {
                success = false;
            }
            if (key == "dirty" && !FormatDirtyPartition()) {
                success = false;
            }
            if (key == "config") {
                auto info = OtgUtils::GetOtgInfo(OtgDevice::SystemConfig);
                if (!SecurityStorageUtils::FormatStorage(info.devNode, "vfat", "")) {
                    alwaysLogAsError("format config storage failed", 0, (json11::Json::object { { "devNode", info.devNode } }));
                    success = false;
                }
            }
        }
        logDebugOrError("format storage", (success ? 0 : 1), json);
    }

    // start security storage no matter format success or not, but do not mask a failed format:
    // reporting success here left the UI showing the same error screen with nothing in the log.
    bool restarted = RestartAfterFormat();
    logDebugOrError("format storage finished", (success ? 0 : 1), {});
    return success && restarted;
}

// Last-resort cleanup for corrupted (unreadable) files: they can't be deleted per-file
// (any delete needs to read the broken metadata), so rebuild the affected NTFS partition
// from scratch. Only the partition(s) that actually hold corrupted files are formatted —
// the corrupted_files list in the current error status tells which side each file is on
// ("Clean Files/..." = clean, "Unscanned Files/..."/"Unsafe Files/..." = dirty). Unlike
// FormatStorage, this formats unconditionally (a corrupted-but-valid NTFS passes the
// fs-type check and would be skipped there).
bool ForceFormatStorage() {
    auto data = statusSnapshot().second;
    bool formatClean = false;
    bool formatDirty = false;
    for (const auto& item : json11::Json(data)["corrupted_files"].array_items()) {
        const std::string& uiPath = item.string_value();
        if (uiPath.rfind("Clean Files", 0) == 0)
            formatClean = true;
        else // "Unscanned Files"/"Unsafe Files" both live on the dirty partition
            formatDirty = true;
    }
    // fall back to formatting both if the list is somehow empty (shouldn't happen)
    if (!formatClean && !formatDirty)
        formatClean = formatDirty = true;

    alwaysLogAsDebug("force format storage (corrupted files cleanup)", 0,
        (json11::Json::object {{"formatClean", formatClean}, {"formatDirty", formatDirty}}));
    InternalStopSecurityStorage();

    bool cleanOk = !formatClean || FormatCleanPartition();
    bool dirtyOk = !formatDirty || FormatDirtyPartition();
    logDebugOrError("force format storage", ((cleanOk && dirtyOk) ? 0 : 1), {});

    // start security storage no matter format success or not (same policy as FormatStorage)
    return RestartAfterFormat();
}

namespace {

// Erase All Data: everything on both partitions goes, .OPSWAT with its manifests included (FD-5893: they list the
// files' names), as do the hashes kept for them, leaving the storage as a new one is. The storage must be stopped.
// FD-5893's remote wipe runs the same.
bool DeleteAllStorageFiles() {
    // clean dirty storage
    bool cleanDirty = false;
    auto mountDirty = OtgDeviceManager::RunAfterMountOtgDevice(OtgDevice::StorageDirty, false, [&cleanDirty] (OtgInfo otgInfo) {
        cleanDirty = SecurityStorageUtils::CleanDirectory(otgInfo.mountPoint, {});
    });

    if (!mountDirty.first) {
        alwaysLogAsError("mount dirty storage for clean failed", 0, (json11::Json::object { { "error", mountDirty.second } }));
    }

    if (!cleanDirty) {
        alwaysLogAsError("clean dirty storage failed", 0, {});
    } else {
        // The copy a format keeps of Dirty's .OPSWAT (SaveScanReport) lists the same files: it goes too, or the next
        // format would put it back.
        SecurityStorageUtils::DeleteByScript("/tmp/.OPSWAT", "-rf");
    }

    // clean clean storage
    auto cleanClean = false;
    auto mountClean = OtgDeviceManager::RunAfterMountOtgDevice(OtgDevice::StorageClean, false, [&cleanClean] (OtgInfo otgInfo) {
        cleanClean = SecurityStorageUtils::CleanDirectory(otgInfo.mountPoint, {});
    });

    if (!mountClean.first) {
        alwaysLogAsError("mount clean storage for clean failed", 0, (json11::Json::object { { "error", mountClean.second } }));
    }

    if (!cleanClean) {
        alwaysLogAsError("clean clean storage failed", 0, {});
    }
    if (!(cleanDirty && cleanClean && mountClean.first && mountDirty.first)) {
        return false;
    }
    // clean file hash table on dirty storage when success
    alwaysLogAsDebug("clean file hash table on dirty storage success", 0, {});
    SecurityStorageGlobal::filesHashOnDirty = {};
    SecurityStorageGlobal::filesHashOnClean = {};
    return true;
}

} // namespace

bool CleanDirtyStorage(bool* filesDeleted) {
    alwaysLogAsDebug("clean dirty storage", 0, {});
    // FD-5893: not under a setup that is still syncing at boot, as WipeStorage. Released before the start below,
    // which waits for that setup to finish.
    std::unique_lock setupLock(setupMutex);
    // stop security storage
    InternalStopSecurityStorage();

    const bool deleted = DeleteAllStorageFiles();
    if (deleted) {
        alwaysLogAsDebug("clean dirty storage success", 0, {});
        if (!SecurityStorageGlobal::isInitialized) {
            alwaysLogAsError("security storage not inited, setup again", 0, {});
            SetupSecurityStorage( SecurityStorageGlobal::message );
        } else {
            alwaysLogAsDebug("security storage inited, start sync files from clean to dirty", 0, {});
            SetSecurityStorageStatus(SecurityStorage::SecurityStorageState::Inited, {}); // reset to Inited to trigger UI update
            SetSecurityStorageStatus(SecurityStorage::SecurityStorageState::StartSyncFilesFromCleanToDirty, {});
            SyncFilesFromCleanToDirty();
            finishSyncProgress();
        }
    } else {
        alwaysLogAsError("clean dirty storage failed", 0, {});
        SetSecurityStorageStatus(SecurityStorage::SecurityStorageState::Initializing, {});
        SetSecurityStorageStatus(SecurityStorage::SecurityStorageState::Error, json11::Json::object {{"error", static_cast<int>(SecurityStorage::SecurityStorageErrorCode::ErrorFullDisk)}, { "detail", "clean dirty storage failed" }});
    }

    // if any error happens, let set error status in sync files function or start security storage function,
    // so no need to set error status here

    setupLock.unlock();

    if (filesDeleted) {
        *filesDeleted = deleted;  // FD-5893: what the remote wipe is done by
    }
    return StartSecurityStorage();
}

bool WipeStorage() {
    // Not under a setup that is still syncing at boot.
    std::lock_guard setupLock(setupMutex);
    alwaysLogAsInfo("Secure File Storage wiped by Central Management: deleting every file", 0, {});
    // The storage is left already (Drive mode): end its sync. Not InternalStopSecurityStorage, which would also take
    // the MDD gadget from a host. Joined, not waited for: a sync keeps running after a switch to Drive mode, and the
    // wait returns at once once SFS is off. The next start reconciles the storage with what is left.
    SetOtgCableRemoved(true);
    JoinSyncFilesThread();
    return DeleteAllStorageFiles();
}

bool RestartSecurityStorage() {
    alwaysLogAsDebug("restart security storage", 0, {});
    // stop security storage
    InternalStopSecurityStorage();
    // start security storage no matter format success or not
    alwaysLogAsDebug("restart security storage", 0, {});
    return StartSecurityStorage();
}

void IgnoreError(int errorCode) {
    alwaysLogAsDebug("ignore error", 0, errorCode);

    // errors in setup function can be ignored
    // the only block is disk monitor and otg
    // because we don't show file count in error status, so no need sync files
    // disk monitor never failed before so assume it always success
    // otg is the same, assume it already init success
    // so nothing to do here for them

    // Only a full disk or unreadable files can be closed. Back on the page, Share Files lets the
    // operator remove files from a host, as its warning asks (FD-8003).
    const bool isClosable = errorCode == static_cast<int>(SecurityStorage::SecurityStorageErrorCode::ErrorFullDisk) ||
            errorCode == static_cast<int>(SecurityStorage::SecurityStorageErrorCode::ErrorCorruptedFiles);
    if (!isClosable)
        return;
    // A Kiosk sync reports a failed first pass while its second pass still writes Clean
    if (!WaitForSyncFilesBetweenCleanAndDirty())
        return;
    if (!showDefaultStorage())
        alwaysLogAsError("share clean storage after closing the error failed", 0, errorCode);
}

// FD-7236: expose the "Configuration USB Drive" (SystemConfig vfat) to the host WITHOUT
// starting the kiosk certificate watcher. External importers (the Wi-Fi CA cert unit) drive
// their own capture loop on top of this. Same setup StartSyncCertificate does, minus the
// kiosk thread — kept separate so the kiosk flow is untouched.
bool ExposeConfigDrive() {
    if (IsRefusedWhileLocked("config drive")) {
        return false;
    }
    alwaysLogAsDebug("expose config drive", 0, {});
    setCertificateEnabled(true);
    InternalStopSecurityStorage();
    if (!OtgManager::getInstance().configSecurityStorageOtg()) {
        SetSecurityStorageStatus(SecurityStorage::SecurityStorageState::Error, json11::Json::object {{"error", static_cast<int>(SecurityStorage::SecurityStorageErrorCode::ErrorSetupOtgStorage)}, { "detail", "failed init security storage" }});
        setCertificateEnabled(false);
        return false;
    }
    if (!SecurityStorageUtils::FormatStorage(OtgUtils::GetOtgInfo(OtgDevice::SystemConfig).devNode, "vfat", "")) {
        alwaysLogAsError("failed format config storage", 0, {});
        SetSecurityStorageStatus(SecurityStorage::SecurityStorageState::Error, json11::Json::object {{"error", static_cast<int>(SecurityStorage::SecurityStorageErrorCode::ErrorStorageFormat)}, { "detail", "failed format config storage" }});
        setCertificateEnabled(false);
        return false;
    }
    return true;
}

// A sync that outlived a switch to Drive mode runs with Secure Storage off, and the status may not show it yet
bool isSyncBusy() {
    if (isSyncState(statusSnapshot().first))
        return true;
    return !::IsSecurityStorageEnabled() && SecurityStorageGlobal::syncFilesThreadIsRunning.load();
}

bool StartSyncCertificate() {
    if (IsRefusedWhileLocked("certificate import")) {
        return false;
    }
    alwaysLogAsDebug("start sync certificate", 0, {});
    // set flag to true in case otg changed to drive mode
    setCertificateEnabled(true);

    // stop security storage
    InternalStopSecurityStorage();

    if (!OtgManager::getInstance().configSecurityStorageOtg()) {
        SetSecurityStorageStatus(SecurityStorage::SecurityStorageState::Error, json11::Json::object {{"error", static_cast<int>(SecurityStorage::SecurityStorageErrorCode::ErrorSetupOtgStorage)}, { "detail", "failed init security storage" }});
        setCertificateEnabled(false);
        return false;
    }

    alwaysLogAsDebug("setup config storage", 0, {});
    if (!SecurityStorageUtils::FormatStorage(OtgUtils::GetOtgInfo(OtgDevice::SystemConfig).devNode, "vfat", "")) {
        alwaysLogAsError("failed format config storage", 0, {});
        SetSecurityStorageStatus(SecurityStorage::SecurityStorageState::Error, json11::Json::object {{"error", static_cast<int>(SecurityStorage::SecurityStorageErrorCode::ErrorStorageFormat)}, { "detail", "failed format config storage" }});
        setCertificateEnabled(false);
        return false;
    }

    alwaysLogAsDebug("security storage started success", 0, {});
    Certificate::StartSyncCertificate();
    return true;
}

void StopSyncCertificate() {
    alwaysLogAsDebug("stop sync certificate", 0, {});
    OtgManager::getInstance().parkOtgOnBusy();
    Certificate::StopSyncCertificate();
    setCertificateEnabled(false);
}

void setCertificateEnabled(bool enabled) {
    Certificate::enabled.store(enabled);
}

// Serialises every change to the installed certificate. Until this release the UI was the only
// actor and its "not while syncing" guard was enough; the heartbeat now installs and removes
// certificates from its own thread, where that guard cannot reach.
std::mutex& certificateMutex() {
    static std::mutex mutex;
    return mutex;
}

CertificateApply ApplyCertificateFromCm(const std::string& certPath) {
    alwaysLogAsDebug("apply certificate from Central Management", 0, {});
    std::lock_guard lk(certificateMutex());
    // A running import watcher would be writing the same certificate file from the config drive
    // while this writes CM's — stop it first, exactly as removing a certificate does.
    const bool wasSyncingCertificate = Certificate::enabled.load();
    if (wasSyncingCertificate) {
        alwaysLogAsDebug("sync certificate is enabled, stop it before applying certificate", 0, {});
        StopSyncCertificate();
    }

    // Secure Storage validates its files against the installed certificate, so it must not be
    // running while that certificate is swapped underneath it.
    bool wasSecurityStorageEnabled = ::IsSecurityStorageEnabled();
    if (wasSecurityStorageEnabled) {
        alwaysLogAsDebug("security storage is enabled, stop it before applying certificate", 0, {});
        InternalStopSecurityStorage();
    }

    bool notACertificate = false;
    const auto applied = Certificate::ApplyCertificateFromCm(certPath, notACertificate);
    if (!applied && notACertificate) {
        // Keeping the old one would mean validating against what the operator already replaced
        // on CM, so it goes too; the device stays without one until a valid certificate arrives.
        Certificate::invalidCertFromCm.store(true);
        Certificate::RemoveCurrentCertificate();
        Certificate::updateUiCertificateInfo();
    }

    // Restarted whatever the outcome: leaving Secure Storage down because a certificate failed to
    // apply turns one failed update into an unusable device.
    if (wasSecurityStorageEnabled) {
        alwaysLogAsDebug("restart security storage after applying certificate", 0, {});
        StartSecurityStorage();
    }
    // Unlike a removal, nothing here is driven by the UI: the operator may be standing on the Add
    // Certificate screen, which started this watcher and will not restart it on its own.
    if (wasSyncingCertificate) {
        alwaysLogAsDebug("restart sync certificate after applying certificate", 0, {});
        StartSyncCertificate();
    }
    if (applied) {
        return CertificateApply::Applied;
    }
    return notACertificate ? CertificateApply::NotACertificate : CertificateApply::StoreFailed;
}

void ClearInvalidCertificateFromCm() {
    if (!Certificate::invalidCertFromCm.exchange(false)) {
        return;
    }
    alwaysLogAsDebug("central management dropped the rejected certificate, clearing the warning", 0, {});
    Certificate::updateUiCertificateInfo();
}

bool KeepInstalledKioskCertificate(std::string& importedAt) {
    std::lock_guard lk(certificateMutex());
    return Certificate::KeepInstalledCertificate(importedAt);
}

bool HasInstalledKioskCertificate() {
    std::lock_guard lk(certificateMutex());
    return SecurityStorageUtils::FileExists(Certificate::certificateFile);
}

void RemoveCurrentCertificate(bool notifyCm) {
    alwaysLogAsDebug("remove current certificate", 0, {});
    bool hadCertificate = false;
    {
        // Held for the whole teardown so a certificate arriving from CM cannot interleave with it.
        std::lock_guard lk(certificateMutex());
        // Read before anything deletes it: Certificate::RemoveCurrentCertificate reports success when
        // there was nothing to remove, which would otherwise take CM's copy away as well.
        hadCertificate = SecurityStorageUtils::FileExists(Certificate::certificateFile);
        // CM's own removal finds nothing to take down: Secure Storage must not be bounced for it.
        if (!hadCertificate && !notifyCm) {
            return;
        }
        // stop sync certificate to make sure otg storage is not in use
        if (Certificate::enabled.load()) {
            alwaysLogAsDebug("sync certificate is enabled, stop it before remove certificate", 0, {});
            StopSyncCertificate();
        }

        bool wasSecurityStorageEnabled = ::IsSecurityStorageEnabled();
        if (wasSecurityStorageEnabled) {
            alwaysLogAsDebug("security storage is enabled, stop it before remove certificate", 0, {});
            InternalStopSecurityStorage();
        }

        // remove certificate file
        if (!Certificate::RemoveCurrentCertificate()) {
            alwaysLogAsError("failed to remove certificate file", 0, {});
            SetSecurityStorageStatus(SecurityStorage::SecurityStorageState::Error, json11::Json::object {{"error", static_cast<int>(SecurityStorage::SecurityStorageErrorCode::ErrorGeneral)}, { "detail", "failed to remove certificate file" }});
            return;
        }
        // Busy before the key clears, or the screen enables Add Certification until the restart reports in
        if (wasSecurityStorageEnabled) {
            announceStorageRestart();
        }
        Certificate::updateUiCertificateInfo();
        alwaysLogAsDebug("remove current certificate success", 0, {});

        if (wasSecurityStorageEnabled) {
            alwaysLogAsDebug("restart security storage after removing certificate", 0, {});
            StartSecurityStorage();
        }
    }

    // Last, and outside both the storage window and the certificate lock. FD-8598: local only, CM is not called.
    if (hadCertificate && notifyCm) {
        std::string cmError;
        if (!SmcCerts::removeCategory(SmcCerts::kCategoryKiosk, cmError)) {
            alwaysLogAsDebug(simple_format("[kiosk-cert] stored copy removal not recorded: %", cmError), 0, {});
        }
    }
}

void refreshAfterDeleteFile() {
    alwaysLogAsDebug("fresh after delete file", 0, {});
    const auto [currentState, data] = statusSnapshot();
    if (currentState != SecurityStorage::SecurityStorageState::Error ) {
        return;
    }

    json11::Json jsonData(data);
    int errorCode = jsonData["error"].int_value();
    bool isFullDisk = errorCode == static_cast<int>(SecurityStorage::SecurityStorageErrorCode::ErrorFullDisk);
    bool isCorruptedFiles = errorCode == static_cast<int>(SecurityStorage::SecurityStorageErrorCode::ErrorCorruptedFiles);
    if (!isFullDisk && !isCorruptedFiles) {
        return;
    }
    if (isCorruptedFiles && SecurityStorageGlobal::corruptedDeleteRemovedNothing) {
        alwaysLogAsDebug("the delete removed none of the unreadable files: no retry, the error stays for formatting", 0, {});
        return;
    }

    if (GetFreeSpace() <= 0) {
        SetSecurityStorageStatus(SecurityStorage::SecurityStorageState::Error, json11::Json::object{
            { "error", static_cast<int>(SecurityStorage::SecurityStorageErrorCode::ErrorFullDisk) },
            { "detail", "not enough free space" } }); // disk is actually full — re-show the full-disk error
        return;
    }
    // free space is enough (or files were unreadable, not a space issue) — retry the sync
    SetSecurityStorageStatus(SecurityStorage::SecurityStorageState::Initializing, {}); // trigger UI to show syncing status

    bool retryOk;
    const bool connectedKiosk = jsonData["connectedKiosk"].bool_value();
    SetSecurityStorageStatus(connectedKiosk ? SecurityStorage::SecurityStorageState::StartSyncFilesFromDirtyToClean
                                            : SecurityStorage::SecurityStorageState::StartSyncFilesFromCleanToDirty,
                             {});
    currentSyncProgress().beginSync(connectedKiosk ? SyncProgress::SyncKind::Kiosk : SyncProgress::SyncKind::HostComputer,
                                    SyncProgress::SyncStart::Retry);
    SyncTicker ticker(currentSyncProgress());
    if (connectedKiosk) {
        alwaysLogAsDebug("retry sync between clean and dirty after delete file", 0, {});
        retryOk = SyncFilesBetweenCleanAndDirty();
    } else {
        alwaysLogAsDebug("retry sync from clean to dirty after delete file", 0, {});
        retryOk = SyncFilesFromCleanToDirty();
    }

    // On failure the sync already set the specific error status (full-disk / corrupted); on
    // success clear the syncing state so the UI leaves the "calculating" spinner.
    if (retryOk) {
        finishSyncProgress();
        SetSecurityStorageStatus(SecurityStorage::SecurityStorageState::SyncFileFinished, {});
        showDefaultStorage();
    } else {
        alwaysLogAsError("retry sync after delete file failed", 0, {});
    }
}

json11::Json::object GetFileInfoForPath(const std::string& storagePath, const std::string& uiPrefix, const std::string& mountRoot, bool isDirectory) {
    namespace fs = std::filesystem;
    std::error_code ec;
    fs::path p(storagePath);
    std::string sizeStr = "";
    if (!isDirectory && fs::exists(p, ec) && !ec) {
        auto sz = fs::file_size(p, ec);
        if (!ec)
            sizeStr = Utils::FileSizeToString(static_cast<long>(sz));
    }
    std::string name = p.filename().string();
    if (name.empty())
        name = p.string();
    std::string uiPath = uiPrefix;
    if (storagePath.size() > mountRoot.size() && storagePath.compare(0, mountRoot.size(), mountRoot) == 0) {
        std::string relative = storagePath.substr(mountRoot.size());
        while (!relative.empty() && relative.front() == '/') relative.erase(0, 1);
        if (!relative.empty())
            uiPath += "/" + relative;
    }
        return json11::Json::object{
        {"path", uiPath},
        {"name", name},
        {"size", sizeStr},
        {"is_directory", isDirectory}
    };
}

std::pair<std::string, std::string> ResolveUiPathToStorage(const std::string& uiPath) {
    static const std::string cleanPrefixLabel = "Clean Files";
    static const std::string unscannedPrefixLabel = "Unscanned Files";
    static const std::string unsafePrefixLabel = "Unsafe Files";

    std::string cleanRoot = OtgUtils::GetOtgInfo(OtgDevice::StorageClean).mountPoint;
    std::string dirtyRoot = OtgUtils::GetOtgInfo(OtgDevice::StorageDirty).mountPoint;
    while (!cleanRoot.empty() && cleanRoot.back() == '/') cleanRoot.pop_back();
    while (!dirtyRoot.empty() && dirtyRoot.back() == '/') dirtyRoot.pop_back();

    std::string category, resolved, child;
    if (uiPath.compare(0, cleanPrefixLabel.size(), cleanPrefixLabel) == 0) {
        if (uiPath.size() > cleanPrefixLabel.size() && uiPath[cleanPrefixLabel.size()] == '/')
            child = uiPath.substr(cleanPrefixLabel.size() + 1);
        while (!child.empty() && child.front() == '/') child.erase(0, 1);
        category = "clean";
        resolved = child.empty() ? cleanRoot : (cleanRoot + "/" + child);
    } else if (uiPath.compare(0, unscannedPrefixLabel.size(), unscannedPrefixLabel) == 0) {
        if (uiPath.size() > unscannedPrefixLabel.size() && uiPath[unscannedPrefixLabel.size()] == '/')
            child = uiPath.substr(unscannedPrefixLabel.size() + 1);
        while (!child.empty() && child.front() == '/') child.erase(0, 1);
        category = "unscanned";
        resolved = child.empty() ? dirtyRoot : (dirtyRoot + "/" + child);
    } else if (uiPath.compare(0, unsafePrefixLabel.size(), unsafePrefixLabel) == 0) {
        if (uiPath.size() > unsafePrefixLabel.size() && uiPath[unsafePrefixLabel.size()] == '/')
            child = uiPath.substr(unsafePrefixLabel.size() + 1);
        while (!child.empty() && child.front() == '/') child.erase(0, 1);
        category = "unsafe";
        resolved = child.empty() ? dirtyRoot : (dirtyRoot + "/" + child);
    }

    alwaysLogAsDebug("[ResolveUiPathToStorage]", 0, (json11::Json::object{{"uiPath", uiPath}, {"category", category}, {"resolved", resolved}, {"child", child}}));
    return { category, resolved };
}

bool DirHasDescendantInUnscannedOrUnsafe(const std::string& dirAbsPath,
    const std::unordered_set<std::string>& unscanned,
    const std::unordered_set<std::string>& unsafe)
{
    std::string pref = dirAbsPath;
    if (!pref.empty() && pref.back() != '/')
        pref += '/';
    auto hasUnder = [&pref](const std::unordered_set<std::string>& s) -> bool {
        for (const auto& p : s) {
            if (p.size() > pref.size() && p.compare(0, pref.size(), pref) == 0)
                return true;
        }
        return false;
    };
    return hasUnder(unscanned) || hasUnder(unsafe);
}

// Single cache for current folder only. Invalidated when path (folder) changes; reused when only page_index changes (scroll).
std::string cachedCategory;
std::string cachedResolvedPath;
std::vector<json11::Json::object> cachedList;
std::mutex cachedListMutex;

// Dirty file list cache. Only rebuilt when filesHashOnDirty or filesScanReport change (after sync), not on every navigation.
std::unordered_set<std::string> cachedUnscannedSet;
std::unordered_set<std::string> cachedUnsafeSet;
size_t cachedDirtyHashSize = 0;
size_t cachedScanReportSize = 0;

void InvalidateAllSecureStorageBrowseCaches() {
    std::lock_guard lock(cachedListMutex);
    cachedCategory.clear();
    cachedResolvedPath.clear();
    cachedList.clear();
    cachedUnscannedSet.clear();
    cachedUnsafeSet.clear();
    cachedDirtyHashSize = 0;
    cachedScanReportSize = 0;
}

// Rebuild the dirty file-list caches if the underlying hashes changed, then return a
// consistent snapshot of both sets. All cachedUnscannedSet/cachedUnsafeSet/counter access
// is serialized under cachedListMutex so concurrent browse/delete handlers never clear or
// iterate the sets at the same time. Callers iterate the returned copies, not the cache.
static std::pair<std::unordered_set<std::string>, std::unordered_set<std::string>>
SnapshotDirtyFileLists() {
    std::lock_guard lock(cachedListMutex);
    size_t curDirtySize = SecurityStorageGlobal::filesHashOnDirty.size();
    size_t curReportSize = FileHashManager::filesScanReport.size();
    if (curDirtySize != cachedDirtyHashSize || curReportSize != cachedScanReportSize) {
        std::vector<std::string> unscannedPaths, unsafePaths;
        FileHashManager::BuildDirtyFileLists(SecurityStorageGlobal::filesHashOnDirty, unscannedPaths, unsafePaths);
        cachedUnscannedSet.clear();
        cachedUnsafeSet.clear();
        cachedUnscannedSet.insert(unscannedPaths.begin(), unscannedPaths.end());
        cachedUnsafeSet.insert(unsafePaths.begin(), unsafePaths.end());
        cachedDirtyHashSize = curDirtySize;
        cachedScanReportSize = curReportSize;
    }
    return {cachedUnscannedSet, cachedUnsafeSet};
}

json11::Json SecureStorageFileInfo(const std::string& path, size_t pageIndex, size_t pageSize) {
    namespace fs = std::filesystem;

    auto [category, resolvedPath] = ResolveUiPathToStorage(path);

    if (path.empty()) {
        InvalidateAllSecureStorageBrowseCaches();
        OtgDeviceManager::UnmountAllStorage();
        alwaysLogAsDebug("[SecureStorageFileInfo] empty path, unmount all", 0, {});
        const bool wasInError = SecurityStorageGlobal::status.first == SecurityStorage::SecurityStorageState::Error;
        refreshAfterDeleteFile();
        SetSecurityStorageStatus(SecurityStorage::SecurityStorageState::SyncFileFinished, {}); // trigger UI to refresh file list after delete file
        restoreOtgAfterBrowse(wasInError);
        return json11::Json::object{ {"files", json11::Json::array{}}, {"total", 0} };
    }

    if (category.empty() || resolvedPath.empty()) {
        alwaysLogAsError("[SecureStorageFileInfo] invalid path", 0, (json11::Json::object{{"path", path}}));
        return json11::Json::object{ {"files", json11::Json::array{}}, {"total", 0} };
    }

    // Navigated to a different folder → invalidate cache.
    bool cacheInvalidated = false;
    {
        std::lock_guard lock(cachedListMutex);
        if (cachedCategory != category || cachedResolvedPath != resolvedPath) {
            cachedCategory.clear();
            cachedResolvedPath.clear();
            cachedList.clear();
            cacheInvalidated = true;
        }
    }

    {
        std::lock_guard lock(cachedListMutex);
        if (cachedCategory == category && cachedResolvedPath == resolvedPath && !cachedList.empty()) {
            int total = static_cast<int>(cachedList.size());
            size_t start = pageIndex * pageSize;
            json11::Json::array files;
            if (pageSize > 0 && start < cachedList.size()) {
                size_t end = std::min(start + pageSize, cachedList.size());
                for (size_t i = start; i < end; i++)
                    files.push_back(cachedList[i]);
            }
            return json11::Json::object{ {"files", std::move(files)}, {"total", total} };
        }
    }

    OtgDevice otgDevice = (category == "clean") ? OtgDevice::StorageClean : OtgDevice::StorageDirty;

    static const std::string kCleanPrefix  = "Clean Files";
    static const std::string kUnscannedPrefix = "Unscanned Files";
    static const std::string kUnsafePrefix = "Unsafe Files";
    std::string uiPrefix = (category == "clean") ? kCleanPrefix : (category == "unscanned") ? kUnscannedPrefix : kUnsafePrefix;

    std::unordered_set<std::string> dirtyPathSet;   // local snapshot, safe to read without the lock
    bool useDirtySet = false;
    if (category == "unscanned" || category == "unsafe") {
        auto [snapUnscanned, snapUnsafe] = SnapshotDirtyFileLists();
        dirtyPathSet = (category == "unscanned") ? std::move(snapUnscanned) : std::move(snapUnsafe);
        useDirtySet = true;
    }

    if (!parkOtgForBrowse() || !OtgDeviceManager::EnsureStorageMounted(otgDevice)) {
        return json11::Json::object{ {"files", json11::Json::array{}}, {"total", 0} };
    }

    auto otgInfo = OtgUtils::GetOtgInfo(otgDevice);
    std::string mountRoot = otgInfo.mountPoint;
    while (!mountRoot.empty() && mountRoot.back() == '/') mountRoot.pop_back();

    std::vector<json11::Json::object> allFiles;
    int fileSkipped = 0;
    std::error_code ec;
    if (!fs::is_directory(resolvedPath, ec) || ec) {
        alwaysLogAsError("[SecureStorageFileInfo] not a directory", 0, {});
        return json11::Json::object{ {"files", json11::Json::array{}}, {"total", 0} };
    }
    const std::string opswatDir = mountRoot + "/.OPSWAT";
    SecurityStorageUtils::DirScanErrorGuard scanGuard(resolvedPath);
    for (auto it = fs::directory_iterator(resolvedPath, ec); it != fs::directory_iterator(); it.increment(ec)) {
        if (scanGuard.recordAndShouldAbort(ec))
            break;
        if (ec) continue;
        std::string entryPath = it->path().string();
        bool isDir = it->is_directory(ec);
        if ((isDir && entryPath == opswatDir) || isInWindowsSystemFolder(entryPath, mountRoot)) {
            continue;
        }
        if (category == "clean") {
            allFiles.push_back(GetFileInfoForPath(entryPath, uiPrefix, mountRoot, isDir));
        } else {
            if (isDir) {
                allFiles.push_back(GetFileInfoForPath(entryPath, uiPrefix, mountRoot, true));
            } else if (useDirtySet && dirtyPathSet.count(entryPath)) {
                auto entry = GetFileInfoForPath(entryPath, uiPrefix, mountRoot, false);
                // Label files whose hash appears in an unpaired-kiosk manifest (FD-7106 case 6)
                if (category == "unscanned") {
                    auto hashIter = SecurityStorageGlobal::filesHashOnDirty.find(entryPath);
                    if (hashIter != SecurityStorageGlobal::filesHashOnDirty.end() &&
                        FileHashManager::unvalidatedScanHashes.count(hashIter->second) > 0)
                        entry["cannotValidate"] = true;
                }
                allFiles.push_back(entry);
            } else {
                fileSkipped++;
            }
        }
    }

    std::sort(allFiles.begin(), allFiles.end(), [](const json11::Json::object& a, const json11::Json::object& b) {
        bool aDir = a.at("is_directory").bool_value();
        bool bDir = b.at("is_directory").bool_value();
        if (aDir != bDir)
            return aDir > bDir;
        std::string nameA = a.at("name").string_value();
        std::string nameB = b.at("name").string_value();
        std::transform(nameA.begin(), nameA.end(), nameA.begin(), ::tolower);
        std::transform(nameB.begin(), nameB.end(), nameB.begin(), ::tolower);
        return nameA < nameB;
    });

    std::vector<json11::Json::object> pageCopy;
    int total = 0;
    {
        std::lock_guard lock(cachedListMutex);
        cachedCategory = category;
        cachedResolvedPath = resolvedPath;
        cachedList = std::move(allFiles);
        total = static_cast<int>(cachedList.size());
        size_t start = pageIndex * pageSize;
        if (pageSize > 0 && start < cachedList.size()) {
            size_t end = std::min(start + pageSize, cachedList.size());
            for (size_t i = start; i < end; i++)
                pageCopy.push_back(cachedList[i]);
        }
    }

    json11::Json::array files;
    for (auto& o : pageCopy)
        files.push_back(std::move(o));
    return json11::Json::object{ {"files", std::move(files)}, {"total", total}, {"currentPath", path} };
}

json11::Json DeleteFiles(const std::string& currentBrowsePath, bool isSelectAll, const std::vector<std::string>& include, const std::vector<std::string>& exclude) {
    namespace fs = std::filesystem;

    auto [navCategory, folderResolvedPath] = ResolveUiPathToStorage(currentBrowsePath);
    const bool isDirty = (navCategory == "unscanned" || navCategory == "unsafe");

    if (navCategory.empty() || folderResolvedPath.empty()) {
        return json11::Json::object{
            {"deleted", 0},
            {"failed", 1},
            {"errors", json11::Json::array{json11::Json::object{{"path", currentBrowsePath}, {"error", "invalid browse path"}}}}
        };
    }

    std::string cleanRoot = OtgUtils::GetOtgInfo(OtgDevice::StorageClean).mountPoint;
    std::string dirtyRoot = OtgUtils::GetOtgInfo(OtgDevice::StorageDirty).mountPoint;
    while (!cleanRoot.empty() && cleanRoot.back() == '/') cleanRoot.pop_back();
    while (!dirtyRoot.empty() && dirtyRoot.back() == '/') dirtyRoot.pop_back();
    const std::string& mountRoot = isDirty ? dirtyRoot : cleanRoot;
    const OtgDevice otgDevice = isDirty ? OtgDevice::StorageDirty : OtgDevice::StorageClean;
    auto& hashMap = isDirty ? SecurityStorageGlobal::filesHashOnDirty : SecurityStorageGlobal::filesHashOnClean;

    auto pathUnderMount = [](const std::string& path, const std::string& root) -> bool {
        if (path.empty() || root.empty())
            return false;
        if (path.size() < root.size())
            return false;
        if (path.compare(0, root.size(), root) != 0)
            return false;
        return path.size() == root.size() || path[root.size()] == '/';
    };

    if (!pathUnderMount(folderResolvedPath, mountRoot)) {
        return json11::Json::object{
            {"deleted", 0},
            {"failed", 1},
            {"errors", json11::Json::array{json11::Json::object{{"path", currentBrowsePath}, {"error", "browse path does not match storage"}}}}
        };
    }

    auto startsWithDirPrefix = [](const std::string& filePath, const std::string& dirPath) {
        std::string prefix = dirPath;
        if (!prefix.empty() && prefix.back() != '/')
            prefix += '/';
        return filePath.size() >= prefix.size() && filePath.compare(0, prefix.size(), prefix) == 0;
    };

    std::vector<std::string> toDelete;
    int failed = 0;
    json11::Json::array errors;

    if (isSelectAll) {
        std::unordered_set<std::string> excludeSet;
        for (const auto& p : exclude) {
            auto [_, resolvedPath] = ResolveUiPathToStorage(p);
            if (!resolvedPath.empty() && pathUnderMount(resolvedPath, mountRoot))
                excludeSet.insert(resolvedPath);
        }
        auto isExcludedPath = [&excludeSet](const std::string& p) -> bool {
            if (excludeSet.count(p))
                return true;
            for (const auto& ex : excludeSet) {
                std::string pref = ex;
                if (!pref.empty() && pref.back() != '/')
                    pref += '/';
                if (p.size() > pref.size() && p.compare(0, pref.size(), pref) == 0)
                    return true;
            }
            return false;
        };

        if (isDirty) {
            // Dirty: only paths in the current view's matched set (unscanned or unsafe), under browse folder, minus excludes.
            auto [snapUnscanned, snapUnsafe] = SnapshotDirtyFileLists();
            const auto& matchedSet = (navCategory == "unscanned") ? snapUnscanned : snapUnsafe;
            for (const auto& matchedPath : matchedSet) {
                if (!startsWithDirPrefix(matchedPath, folderResolvedPath))
                    continue;
                if (!isExcludedPath(matchedPath))
                    toDelete.push_back(matchedPath);
            }
        } else {
            // Clean: all files under current directory on disk (not only hash map), minus excludes; skip .OPSWAT.
            const std::string opswatDir = mountRoot + "/.OPSWAT";
            std::error_code dec;
            fs::recursive_directory_iterator it(folderResolvedPath, fs::directory_options::skip_permission_denied, dec);
            if (dec) {
                alwaysLogAsDebug("[DeleteFiles] clean select-all walk failed", 0, (json11::Json::object{{"path", folderResolvedPath}, {"error", dec.message()}}));
            } else {
                for (; !dec && it != fs::recursive_directory_iterator(); it.increment(dec)) {
                    if (dec)
                        break;
                    const fs::path& entry = it->path();
                    std::string ps = entry.string();
                    std::error_code decDir;
                    if (fs::is_directory(entry, decDir))
                        continue;
                    if (isExcludedPath(ps))
                        continue;
                    if (ps.size() >= opswatDir.size() && ps.compare(0, opswatDir.size(), opswatDir) == 0)
                        continue;
                    if (isInWindowsSystemFolder(ps, mountRoot))
                        continue;
                    if (!pathUnderMount(ps, mountRoot))
                        continue;
                    toDelete.push_back(std::move(ps));
                }
            }
        }
    } else {
        for (const auto& p : include) {
            auto [cat, resolvedPath] = ResolveUiPathToStorage(p);
            if (resolvedPath.empty()) {
                alwaysLogAsDebug("[DeleteFiles] skip invalid include path", 0, (json11::Json::object{{"path", p}}));
                continue;
            }
            if (cat != navCategory) {
                failed++;
                errors.push_back(json11::Json::object{{"path", p}, {"error", "include path does not match current storage view"}});
                continue;
            }
            toDelete.push_back(resolvedPath);
        }
    }

    alwaysLogAsDebug("[DeleteFiles] selected candidates", 0, (json11::Json::object{
        {"toDeleteCount", static_cast<int>(toDelete.size())}
    }));

    if (!parkOtgForBrowse() || !OtgDeviceManager::EnsureStorageMounted(otgDevice)) {
        for (const auto& deletePath : toDelete) {
            failed++;
            errors.push_back(json11::Json::object{{"path", deletePath}, {"error", "mount failed"}});
        }
        InvalidateAllSecureStorageBrowseCaches();
        SetSecurityStorageStatus(SecurityStorage::SecurityStorageState::SyncFileFinished, {});
        return json11::Json::object{{"deleted", 0}, {"failed", failed}, {"errors", errors}};
    }

    int deleted = 0;

    for (const auto& deletePath : toDelete) {
        if (!pathUnderMount(deletePath, mountRoot)) {
            failed++;
            errors.push_back(json11::Json::object{{"path", deletePath}, {"error", "invalid path"}});
            continue;
        }

        std::error_code ec;
        if (fs::is_directory(deletePath, ec)) {
            if (!isDirty) {
                // Use sudo rm -rf to handle FAT32 (vfat) clean storage where files appear
                // owned by root due to missing uid/gid mount options.
                if (!SecurityStorageUtils::DeleteByScript(deletePath, "-rf")) {
                    failed++;
                    errors.push_back(json11::Json::object{{"path", deletePath}, {"error", "delete failed"}});
                    alwaysLogAsDebug("[DeleteFiles] remove_all failed", 0, (json11::Json::object{{"path", deletePath}}));
                } else {
                    std::string dirPrefix = deletePath + "/";
                    int removedFromMap = 0;
                    for (auto mit = hashMap.begin(); mit != hashMap.end(); ) {
                        if (mit->first.compare(0, dirPrefix.size(), dirPrefix) == 0) {
                            ++removedFromMap;
                            mit = hashMap.erase(mit);
                        } else {
                            ++mit;
                        }
                    }
                    deleted += removedFromMap > 0 ? removedFromMap : 1;
                }
            } else {
                auto [snapUnscanned, snapUnsafe] = SnapshotDirtyFileLists();
                const auto& matchedSet = (navCategory == "unscanned") ? snapUnscanned : snapUnsafe;
                std::string prefix = deletePath;
                if (!prefix.empty() && prefix.back() != '/')
                    prefix += '/';
                std::vector<std::string> filesUnder;
                for (const auto& fp : matchedSet) {
                    if (fp.size() > prefix.size() && fp.compare(0, prefix.size(), prefix) == 0)
                        filesUnder.push_back(fp);
                }
                for (const auto& filePath : filesUnder) {
                    std::error_code ecFile;
                    fs::remove(filePath, ecFile);
                    if (ecFile) {
                        failed++;
                        errors.push_back(json11::Json::object{{"path", filePath}, {"error", ecFile.message()}});
                        alwaysLogAsDebug("[DeleteFiles] failed", 0, (json11::Json::object{{"path", filePath}, {"error", ecFile.message()}}));
                    } else {
                        deleted++;
                        auto it = hashMap.find(filePath);
                        if (it != hashMap.end())
                            hashMap.erase(it);
                    }
                }
                auto [snapUnscanned2, snapUnsafe2] = SnapshotDirtyFileLists();
                if (!DirHasDescendantInUnscannedOrUnsafe(deletePath, snapUnscanned2, snapUnsafe2)) {
                    SecurityStorageUtils::DeleteEmptyDirsUnderPrefix(deletePath);
                    std::error_code ecRm;
                    fs::remove(deletePath, ecRm);
                }
            }
            continue;
        }
        // Use sudo rm for clean storage (FAT32/vfat mounts to root-owned files by default).
        bool fileDeleted;
        if (!isDirty) {
            fileDeleted = SecurityStorageUtils::DeleteByScript(deletePath, "");
        } else {
            fs::remove(deletePath, ec);
            fileDeleted = !ec;
        }

        if (!fileDeleted) {
            failed++;
            std::string errMsg = ec ? ec.message() : "delete failed";
            errors.push_back(json11::Json::object{{"path", deletePath}, {"error", errMsg}});
            alwaysLogAsDebug("[DeleteFiles] failed", 0, (json11::Json::object{{"path", deletePath}, {"error", errMsg}}));
        } else {
            deleted++;

            auto it = hashMap.find(deletePath);
            if (it != hashMap.end()) {
                hashMap.erase(it);
            } else {
                std::string dirPrefix = deletePath + "/";
                for (auto mit = hashMap.begin(); mit != hashMap.end(); ) {
                    if (mit->first.compare(0, dirPrefix.size(), dirPrefix) == 0)
                        mit = hashMap.erase(mit);
                    else
                        ++mit;
                }
            }
        }
    }

    SecurityStorageUtils::DeleteEmptyDirsUnderPrefix(folderResolvedPath);
    InvalidateAllSecureStorageBrowseCaches();

    SecurityStorageGlobal::corruptedDeleteRemovedNothing = deleted == 0 && failed > 0;
    SetSecurityStorageStatus(SecurityStorage::SecurityStorageState::SyncFileFinished, {});
    alwaysLogAsDebug("[DeleteFiles] done", 0, (json11::Json::object{{"total", static_cast<int>(toDelete.size())}, {"deleted", deleted}, {"failed", failed}}));
    return json11::Json::object{{"deleted", deleted}, {"failed", failed}, {"errors", errors}};
}

// FD-7117: parse Debian control text into fields. dpkgInfoFormat=true expects
// `dpkg --info` output (fields indented by one space, archive summary skipped);
// false expects a raw control file (fields at column 0). Continuation lines are
// folded into the previous field with newlines.
static void ParseControlText(const std::string& text, bool dpkgInfoFormat, std::map<std::string, std::string>& fields) {
    std::istringstream stream(text);
    std::string line;
    std::string lastName;
    while (std::getline(stream, line)) {
        if (dpkgInfoFormat) {
            if (line.size() < 2 || line[0] != ' ')
                continue;
            line.erase(0, 1);
        }
        if (line.empty())
            continue;
        if (line[0] == ' ' || line[0] == '\t') { // continuation line
            if (!lastName.empty())
                fields[lastName] += "\n" + line.substr(line.find_first_not_of(" \t"));
            continue;
        }
        auto sep = line.find(':');
        // a name containing a space is `dpkg --info` archive-summary noise, not a field
        if (sep == std::string::npos || sep == 0 || line.substr(0, sep).find(' ') != std::string::npos)
            continue;
        auto value = line.substr(sep + 1);
        if (!value.empty() && value[0] == ' ')
            value.erase(0, 1);
        lastName = line.substr(0, sep);
        fields[lastName] = value;
    }
}

// FD-7117: the platform dpkg (1.20, PureOS byzantium) cannot read
// control.tar.zst, the default compression of Ubuntu >= 21.10 packages. When it
// gives up, extract the control member ourselves: a .deb is an ar(1) archive.
static bool ExtractDebControlTarZst(const std::string& debPath, std::string& zstData) {
    std::ifstream f(debPath, std::ios::binary);
    char magic[8];
    if (!f.read(magic, sizeof(magic)) || std::memcmp(magic, "!<arch>\n", 8) != 0)
        return false;

    char hdr[60];
    while (f.read(hdr, sizeof(hdr))) {
        std::string name(hdr, 16);
        long size = std::strtol(std::string(hdr + 48, 10).c_str(), nullptr, 10);
        if (size < 0)
            return false;
        auto end = name.find_last_not_of(' ');
        name = (end == std::string::npos) ? "" : name.substr(0, end + 1);
        if (!name.empty() && name.back() == '/')
            name.pop_back();
        if (name.rfind("control.tar", 0) == 0) {
            if (name != "control.tar.zst")
                return false; // gz/xz/plain are dpkg's job; if it failed, the file is bad
            static constexpr long kMaxControlMember = 4L * 1024 * 1024;
            if (size == 0 || size > kMaxControlMember)
                return false;
            zstData.resize(static_cast<size_t>(size));
            return static_cast<bool>(f.read(&zstData[0], size));
        }
        f.seekg(size + (size & 1), std::ios::cur); // ar members are 2-byte aligned
    }
    return false;
}

// Streaming zstd decompress via the system libzstd.so.1 through dlopen — the lib
// ships on the device (apt depends on it) but no zstd CLI or dev headers do.
static bool ZstdDecompress(const std::string& in, std::string& out, size_t maxOut) {
    struct InBuf { const void* src; size_t size; size_t pos; };  // = ZSTD_inBuffer
    struct OutBuf { void* dst; size_t size; size_t pos; };       // = ZSTD_outBuffer

    void* lib = dlopen("libzstd.so.1", RTLD_LAZY | RTLD_LOCAL);
    if (!lib)
        return false;
    auto createDCtx = reinterpret_cast<void* (*)()>(dlsym(lib, "ZSTD_createDCtx"));
    auto freeDCtx = reinterpret_cast<size_t (*)(void*)>(dlsym(lib, "ZSTD_freeDCtx"));
    auto decompressStream = reinterpret_cast<size_t (*)(void*, OutBuf*, InBuf*)>(dlsym(lib, "ZSTD_decompressStream"));
    auto isError = reinterpret_cast<unsigned (*)(size_t)>(dlsym(lib, "ZSTD_isError"));
    if (!createDCtx || !freeDCtx || !decompressStream || !isError) {
        dlclose(lib);
        return false;
    }

    void* dctx = createDCtx();
    if (!dctx) {
        dlclose(lib);
        return false;
    }

    bool ok = true;
    InBuf inBuf{ in.data(), in.size(), 0 };
    std::vector<char> chunk(64 * 1024);
    while (inBuf.pos < inBuf.size) {
        OutBuf outBuf{ chunk.data(), chunk.size(), 0 };
        auto ret = decompressStream(dctx, &outBuf, &inBuf);
        if (isError(ret)) {
            ok = false;
            break;
        }
        out.append(chunk.data(), outBuf.pos);
        if (out.size() > maxOut) {
            ok = false; // decompression-bomb guard
            break;
        }
        if (ret == 0)
            break; // frame complete
        if (outBuf.pos == 0)
            break; // no progress — truncated input
    }
    freeDCtx(dctx);
    dlclose(lib);
    return ok && !out.empty();
}

// Return the bytes of the first matching member of an in-memory tar archive.
static std::string FindTarMember(const std::string& tar, const std::string& nameA, const std::string& nameB) {
    size_t off = 0;
    while (off + 512 <= tar.size()) {
        const char* hdr = tar.data() + off;
        if (hdr[0] == '\0')
            break; // end-of-archive zero block
        std::string name(hdr, strnlen(hdr, 100));
        long size = std::strtol(std::string(hdr + 124, 12).c_str(), nullptr, 8);
        if (size < 0)
            break;
        size_t dataOff = off + 512;
        if (name == nameA || name == nameB) {
            if (dataOff + static_cast<size_t>(size) > tar.size())
                break;
            return tar.substr(dataOff, static_cast<size_t>(size));
        }
        off = dataOff + ((static_cast<size_t>(size) + 511) / 512) * 512;
    }
    return {};
}

// FD-7117: "trust no file" — surface whatever metadata we can fetch. A Debian
// package carries no PE version-info, so exiftool leaves most detail fields empty;
// fetch the package's control fields so the caller can fill the similar ones.
// Primary path is `dpkg --info`; when the platform dpkg can't read the package
// (control.tar.zst), fall back to native extraction via the system libzstd.
// Best-effort: any failure (renamed non-deb, corrupt archive, unreadable file)
// returns an empty map and the detail stays as exiftool produced it.
static std::map<std::string, std::string> GetDebControlFields(const std::string& fsPath, const std::string& escapedPath) {
    std::map<std::string, std::string> fields;

    std::string ext = std::filesystem::path(fsPath).extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);
    if (ext != ".deb")
        return fields;

    // cap what we parse — a crafted package can carry an arbitrarily large control file
    static constexpr size_t kMaxControlOutput = 16 * 1024;

    auto cmdResult = execCommand("dpkg --info '" + escapedPath + "' 2>/dev/null");
    if (cmdResult.exitCode == Utils::ErrorCode::Success && !cmdResult.output.empty()) {
        ParseControlText(cmdResult.output.substr(0, kMaxControlOutput), true, fields);
        return fields;
    }

    // dpkg 1.20 chokes on control.tar.zst (Ubuntu >= 21.10 debs) — go native
    std::string zst, controlTar;
    static constexpr size_t kMaxControlTar = 8 * 1024 * 1024;
    if (ExtractDebControlTarZst(fsPath, zst) && ZstdDecompress(zst, controlTar, kMaxControlTar)) {
        auto control = FindTarMember(controlTar, "./control", "control");
        if (!control.empty())
            ParseControlText(control.substr(0, kMaxControlOutput), false, fields);
    }
    return fields;
}

json11::Json SecureStorageFileDetail(const std::string& uiPath) {
    auto [category, fsPath] = ResolveUiPathToStorage(uiPath);
    if (category.empty() || fsPath.empty()) {
        return json11::Json::object{};
    }

    // Escape single quotes in the path for the shell command
    std::string escapedPath = fsPath;
    std::string::size_type pos = 0;
    while ((pos = escapedPath.find('\'', pos)) != std::string::npos) {
        escapedPath.replace(pos, 1, "'\\''");
        pos += 4;
    }

    // -FileSize# returns raw byte count; -FileVersionNumber/-ProductVersionNumber use the
    // binary VS_FIXEDFILEINFO struct (e.g. 3.3071.1639.0) instead of the string field which
    // can carry git-hash suffixes.
    auto cmd = "exiftool -j"
               " -FileDescription -FileType -FileVersionNumber"
               " -ProductName -ProductVersionNumber -LegalCopyright"
               " -FileSize# -FileModifyDate -LanguageCode -OriginalFileName"
               " -d \"%m/%d/%Y %l:%M %p\""
               " '" + escapedPath + "'";

    auto cmdResult = execCommand(cmd);

    std::string err;
    auto parsed = json11::Json::parse(cmdResult.output, err);
    if (!err.empty() || !parsed.is_array() || parsed.array_items().empty()) {
        return json11::Json::object{};
    }

    const auto& item = parsed.array_items()[0];
    auto get = [&](const char* key) -> std::string {
        return item[key].string_value();
    };

    std::string sizeStr;
    if (item["FileSize"].is_number()) {
        sizeStr = Utils::FileSizeToString(static_cast<long>(item["FileSize"].number_value()));
    }

    json11::Json::object detail{
        {"file_description",  get("FileDescription")},
        {"type",              get("FileType")},
        {"version",           get("FileVersionNumber")},
        {"product_name",      get("ProductName")},
        {"product_version",   get("ProductVersionNumber")},
        {"copyright",         get("LegalCopyright")},
        {"size",              sizeStr},
        {"date_modified",     get("FileModifyDate")},
        {"language",          get("LanguageCode")},
        {"original_filename", get("OriginalFileName")},
    };

    // FD-7117: for a Debian package, fill the empty PE-oriented fields from the
    // control data (Package → product name, Version → version, Maintainer →
    // copyright, Description's first line → file description).
    auto debFields = GetDebControlFields(fsPath, escapedPath);
    if (!debFields.empty()) {
        auto deb = [&](const char* name) -> std::string {
            auto it = debFields.find(name);
            return it == debFields.end() ? std::string{} : it->second;
        };
        auto fillIfEmpty = [&](const char* key, const std::string& value) {
            if (!value.empty() && detail[key].string_value().empty())
                detail[key] = value;
        };
        auto description = deb("Description");
        fillIfEmpty("file_description", description.substr(0, description.find('\n')));
        fillIfEmpty("version", deb("Version"));
        fillIfEmpty("product_name", deb("Package"));
        fillIfEmpty("product_version", deb("Version"));
        fillIfEmpty("copyright", deb("Maintainer"));
        // control fields parsed → it really is a Debian package; exiftool only sees
        // the ar container and calls it "Static library"
        detail["type"] = "Debian Package";
    }

    return detail;
}

} // end namespace SecurityStorage
