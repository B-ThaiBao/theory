
#include "json11.hpp"
#include "platform.h"
#include "systemInfo.h"
#include "shell.h"
#include <algorithm>
#include <chrono>
#include <ctime>
#include <thread>
#include <condition_variable>
#include <unordered_set>
#include "Logging.h"
#include <filesystem>
#include "UpdateMdd.h"
#include "ActivateMddLicense.h"
#include "UpdateSmc.h"
#include "SupportPackageExporter.h"
#include <libudev.h>
#include <sdbus-c++/sdbus-c++.h>
#include <sys/inotify.h>
#include <unistd.h>
#include <fcntl.h>
#include <iostream>
#include <vector>
#include <sstream>
#include <cctype>
#include <cstdlib>
#include "DiskMonitor.h"
#include "ActivateMddLicense.h"
#include "TaskScheduler.h"
#include "EnrollService.h"
#include "OtgManager.h"
#include "CMEnrollService.h"
#include "OCM/RemoteControl.h"
#include "CurlUtils.h"
#include "MddSync/MddWriter.h"
#include "MddSync/MddImageAccess.h"
#include "MddSync/MddReader.h"
#include "Time/TimeZones.h"

extern bool IsSdCardRemoved();
namespace fs = std::filesystem;

SystemInfo& SystemInfo::getInstance() {
    static SystemInfo instance;
    return instance;
}

void SystemInfo::stopWorkers(bool osTask) {
    // FD-8423: the marker below is an engineer's aid, so it follows SMC_LOG_LEVEL=debug, not the update channel.
    const bool isDebugLogging = GetLogLevel() == LogLevel::debug;
    if (!osTask) {
        alwaysLogAsDebug("wait for all threads to be cleared", 0, {});
    } else {
        // this is a redundant design in case removing the SystemInfo::getInstance().stopWorkers(false); in main()
        if (isDebugLogging) {
            system("sudo rm -f /run/systemInfo && sudo touch /run/systemInfo");
        }
    }
    instanceAvail.store(false);
    sleepInterruptor.interrupt();
    for (auto& wake : allThreadWakes) {
        wake->wake();
    }
    for (auto &t : workingThreads) {
        if (t.joinable()) {
            t.join();
        }
    }
    if (!osTask) {
        alwaysLogAsDebug("all threads in SystemInfo cleared", 0, {});
    } else {
        // this is a redundant design in case removing the SystemInfo::getInstance().stopWorkers(false); in main()
        if (isDebugLogging) {
            system("echo safe | sudo tee /run/systemInfo");
        }
    }
}

SystemInfo::~SystemInfo() {
    stopWorkers(true);
}

SystemInfo::SystemInfo() {
    instanceAvail.store(true);
    // mark smc alive for scripts to work
    auto smc_alive_path = Utils::GetEnvVar("SMC_ALIVE");
    if (!fs::exists(fs::path(smc_alive_path))) {
        std::string cmd = "touch " + smc_alive_path;
        system(cmd.c_str());
    }
    //////////////////////////////////////////////////////////////////////////////////////
    // event installation guideline
    // 1. for disk-based filesystem changes, use startFilesystemFileChangeWatcherThread()
    // 2. for dev filesystem changes, use startFilesystemFileChangeWatcherThread()
    // 3. for something must rely on dbus, refer startInternetWatcherThread()
    //////////////////////////////////////////////////////////////////////////////////////
    // pc off detection. use libudev
    // charge state. use libudev
    startDevSubSystemWatcherThread({"typec"}, // subsystems
                                    {"port0-partner"}, // sysnames
                                    POLLIN,
                                    {"add", "remove"}, // actions
                                    {}, // properties
                                    [this]() {
                                        this->updateReadyToScan();
                                    },
                                    [](const std::vector<std::string>&) {});
    // charge state + battery level: UPower over dbus — the Type-C data-role heuristic
    // this replaces misread a plugged USB stick as a charger, and the battery level
    // no longer needs a get_battery_level.sh fork per event/period (FD-7469).
    startChargeWatcherThread();
    // internet
    startInternetWatcherThread(); // use dbus
    // mddversion
    startFilesystemFileChangeWatcherThread({Utils::GetEnvVar("MDDVERSIONFILE")},
                                            IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE | IN_DELETE,
                                            []() {},
                                            [this](const std::string& lastRead) {
                                                alwaysLogAsDebug("handler for mddversion change is triggered", 0, {});
                                                this->updateMddVersionFromFile();
                                                this->updateReadyToScan();
                                            }
    );

    // mdd image presence: event-detect create/delete of the image file (presence-only — never read its GBs).
    startFilesystemFileChangeWatcherThread({Utils::GetEnvVar("OTG_IMG_PATH")},
                                            IN_CREATE | IN_DELETE | IN_MOVED_TO | IN_MOVED_FROM,
                                            [this]() {
                                                // Image gone → wipe the now-orphaned local mirror + reset state.
                                                // FD-7426: before the screen refresh, which needs the Missing verdict it records.
                                                if (!MddSync::MddImageAccess::imagePresent()) {
                                                    this->onImageRemoved();
                                                    this->updateReadyToScan();
                                                    return;
                                                }
                                                this->updateReadyToScan();
                                                if (!MddSync::MddReader::isListening() &&
                                                    !SecurityStorage::IsSecurityStorageEnabled()) {
                                                    // Image present and the reader isn't running → arm it. Covers both the
                                                    // "image returned after removal" case AND cold boot where the image was
                                                    // absent at startup. Skip in SS mode — the reader shares DiskMonitor with it.
                                                    MddSync::MddReader::startListening();
                                                    // Start CM heartbeat so the UI reflects the enrollment state pushed
                                                    // from MDD/DTK without requiring a reboot or cable reconnect (FD-7019).
                                                    // Detached: UpdateCMConnection probes the network; no sleep needed
                                                    // since IN_CLOSE_WRITE guarantees the file is flushed and
                                                    // processEnrollmentAction has already settled the local state.
                                                    ::UpdateCMConnection();
                                                }
                                            },
                                            []() {},   // lastReadHandler (unused for presence-only)
                                            []() {},   // postPollLoopHandler
                                            true);     // presenceOnly

    // thermal. sysfs not generating event and no dbus service exposes it, so manual
    // polling is unavoidable — but it is a fork-free in-process sysfs read.
    // (battery level moved to the UPower watcher, FD-7469)
    workingThreads.emplace_back([this]() {
        auto wake = std::make_shared<WakeFD>();
        WakeFD* wakePtr = wake.get();
        {
            std::lock_guard lk(threadMutex);
            ++activeWorkerThreads;
            allThreadWakes.push_back(wake); // do not std::move(wake), use later
        }
        while (instanceAvail.load()) {
            // set thermal level
            setPhoneThermal(Utils::getPhoneThermal());

            sleepInterruptor.wait_for(std::chrono::seconds(30));
        }
        onWorkerThreadExit();
        cv.notify_all();
    });
}

template<typename StateChangeHandler, typename LastReadHandler, typename PostPollLoopHandler>
void SystemInfo::startFilesystemFileChangeWatcherThread(const std::vector<std::string>& filesChanged, uint32_t mask, StateChangeHandler stateChangeHandler, LastReadHandler lastReadHandler, PostPollLoopHandler postPollLoopHandler, bool presenceOnly)
{
    workingThreads.emplace_back([this, mask, filesChanged, stateChangeHandler, lastReadHandler, postPollLoopHandler, presenceOnly]() {

        struct WatchedFile {
            std::string fullPath;
            std::string fileName;
            std::string dir;
            std::string lastContent;
        };

        auto wake = std::make_shared<WakeFD>();
        WakeFD* wakePtr = wake.get();
        {
            std::lock_guard lk(threadMutex);
            ++activeWorkerThreads;
            allThreadWakes.push_back(wake); // do not std::move(wake), use later
        }

        auto readFileChanged = [presenceOnly](const std::string& path) -> std::string {
            if (presenceOnly) {
                // Never read content (the file may be gigabytes, e.g. the MDD image): "1" present, "" absent.
                std::error_code ec;
                return fs::exists(path, ec) ? std::string("1") : std::string();
            }
            std::ifstream in(path);
            if (!in.is_open()) {
                int err = errno;
                alwaysLogAsError(simple_format("Failed to open file: %, error code: %. Dont worry, it might be removed by your logic, but at least,i caught that event", path, err), 0, {});
                return {};
            }

            // Read the full file. Reading only the first line breaks change-detection
            // for multi-line files (e.g. settings.json starts with "{" on every write).
            std::stringstream ss;
            ss << in.rdbuf();
            std::string content = ss.str();

            const char* ws = " \t\r\n";
            auto start = content.find_first_not_of(ws);
            auto end   = content.find_last_not_of(ws);

            if (start == std::string::npos) {
                return {};
            }

            return content.substr(start, end - start + 1);
        };

        int inotifyFd = inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
        if (inotifyFd < 0) {
            alwaysLogAsError("inotify_init1 failed", 0, {});
            onWorkerThreadExit();
            return;
        }

        // Build watched files
        std::vector<WatchedFile> watchedFiles;
        for (const auto& file : filesChanged) {
            fs::path p(file);
            watchedFiles.push_back({
                file,
                p.filename().string(),
                p.parent_path().string(),
                ""
            });
        }

        // ----------------------------
        // Watch maps
        // ----------------------------
        std::unordered_map<std::string, int> dirToWd;
        std::unordered_map<int, std::string> wdToDir;

        auto rebuildWatches = [&]() {
            for (auto& [dir, wd] : dirToWd) {
                inotify_rm_watch(inotifyFd, wd);
            }
            dirToWd.clear();
            wdToDir.clear();

            for (const auto& wf : watchedFiles) {
                if (dirToWd.count(wf.dir)) continue;

                int wd = inotify_add_watch(inotifyFd, wf.dir.c_str(), mask);
                if (wd < 0) {
                    alwaysLogAsError("inotify_add_watch failed for " + wf.dir, 0, {});
                    continue;
                }

                dirToWd[wf.dir] = wd;
                wdToDir[wd] = wf.dir;
            }
        };

        rebuildWatches();

        std::vector<pollfd> fds = {
            { inotifyFd, POLLIN, 0 },
            { wakePtr->fd(), POLLIN, 0 }
        };

        // ----------------------------
        // Initial read (ALL files)
        // ----------------------------
        for (auto& wf : watchedFiles) {
            auto content = readFileChanged(wf.fullPath);
            if (!content.empty()) {
                wf.lastContent = content;

                if constexpr (std::is_invocable_v<LastReadHandler, const std::string&, const std::string&>) {
                    lastReadHandler(wf.fullPath, content);
                } else if constexpr (std::is_invocable_v<LastReadHandler, const std::string&>) {
                    lastReadHandler(content);
                } else if constexpr (std::is_invocable_v<LastReadHandler>) {
                    lastReadHandler();
                }
            }
        }

        // ----------------------------
        // Debounce map
        // ----------------------------
        std::unordered_map<std::string, std::chrono::steady_clock::time_point> lastEventTime;
        const auto debounceMs = std::chrono::milliseconds(200);

        // Dispatch the expensive handlers from a dedicated worker thread so the poll loop stays free
        // to drain the kernel inotify buffer (FD-6591). One worker per watcher preserves handler order,
        // coalesces bursts, and bounds concurrency (no thread-per-event storm).
        std::mutex pendingMutex;
        std::condition_variable pendingCv;
        std::unordered_set<size_t> pendingFiles;
        bool workerStop = false;

        auto dispatchFile = [&](size_t i) {
            auto& wf = watchedFiles[i];
            auto newContent = readFileChanged(wf.fullPath);
            if (newContent != wf.lastContent || newContent.empty()) {
                wf.lastContent = newContent;
                stateChangeHandler();

                if constexpr (std::is_invocable_v<LastReadHandler, const std::string&, const std::string&>) {
                    lastReadHandler(wf.fullPath, newContent);
                } else if constexpr (std::is_invocable_v<LastReadHandler, const std::string&>) {
                    lastReadHandler(newContent);
                } else if constexpr (std::is_invocable_v<LastReadHandler>) {
                    lastReadHandler();
                }
            }
        };

        std::thread dispatchWorker([&]() {
            while (true) {
                std::unordered_set<size_t> batch;
                {
                    std::unique_lock lk(pendingMutex);
                    pendingCv.wait(lk, [&] { return workerStop || !pendingFiles.empty(); });
                    if (workerStop) {
                        return; // shutting down: drop any pending work, don't delay shutdown
                    }
                    batch.swap(pendingFiles);
                }
                for (size_t i : batch) {
                    // A handler must never escape this thread: an uncaught exception would
                    // std::terminate the daemon. Log it and keep serving the other files. (FD-6591)
                    try {
                        dispatchFile(i);
                    } catch (const std::exception& e) {
                        alwaysLogAsError(simple_format("watched-file handler threw: %", e.what()), 0, {});
                    } catch (...) {
                        alwaysLogAsError("watched-file handler threw a non-std exception", 0, {});
                    }
                }
            }
        });

        // Backstop: stop + join the worker on EVERY exit path (incl. an exception out of the poll
        // loop) — destroying a joinable std::thread would std::terminate the daemon. (FD-6591)
        struct WorkerJoiner {
            std::thread& t;
            std::mutex& m;
            std::condition_variable& cv;
            bool& stop;
            ~WorkerJoiner() {
                {
                    std::lock_guard lk(m);
                    stop = true;
                }
                cv.notify_one();
                if (t.joinable()) {
                    t.join();
                }
            }
        } workerJoiner{dispatchWorker, pendingMutex, pendingCv, workerStop};

        PollLoop loop(instanceAvail);
        loop.run(fds, [&](pollfd& pfd) {
            if (pfd.fd == wakePtr->fd()) {
                wakePtr->drain();
                return;
            }
            if (!(pfd.revents & POLLIN)) {
                return;
            }
            // Drain the kernel inotify buffer first (read until EAGAIN), then dispatch
            // handlers. Keeps the kernel queue from overflowing under bursts even though
            // the per-file handlers (readFileChanged, stateChangeHandler, lastReadHandler)
            // can take non-trivial time.
            std::unordered_set<size_t> filesToProcess;
            alignas(struct inotify_event) char buffer[4096];
            while (true) {
                ssize_t len = read(pfd.fd, buffer, sizeof(buffer));
                if (len <= 0) {
                    break;
                }
                for (char* ptr = buffer; ptr < buffer + len; ) {
                    auto* ev = reinterpret_cast<inotify_event*>(ptr);

                    // Rebuild watches if needed (mount/unmount etc.)
                    if (ev->mask & (IN_IGNORED | IN_DELETE_SELF | IN_MOVE_SELF)) {
                        rebuildWatches();
                        ptr += sizeof(inotify_event) + ev->len;
                        continue;
                    }

                    if (ev->len == 0) {
                        ptr += sizeof(inotify_event) + ev->len;
                        continue;
                    }

                    auto itDir = wdToDir.find(ev->wd);
                    if (itDir == wdToDir.end()) {
                        ptr += sizeof(inotify_event) + ev->len;
                        continue;
                    }

                    const std::string& dir = itDir->second;
                    std::string fileName = ev->name;

                    for (size_t i = 0; i < watchedFiles.size(); ++i) {
                        const auto& wf = watchedFiles[i];
                        if (wf.dir != dir || wf.fileName != fileName)
                            continue;

                        auto now = std::chrono::steady_clock::now();
                        if (now - lastEventTime[wf.fullPath] < debounceMs) {
                            break;
                        }
                        lastEventTime[wf.fullPath] = now;
                        filesToProcess.insert(i);
                        break;
                    }
                    ptr += sizeof(inotify_event) + ev->len;
                }
            }

            // Hand the coalesced set to the worker thread; the poll loop stays free to keep draining.
            if (!filesToProcess.empty()) {
                {
                    std::lock_guard lk(pendingMutex);
                    pendingFiles.insert(filesToProcess.begin(), filesToProcess.end());
                }
                pendingCv.notify_one();
            }
        }, postPollLoopHandler);

        // Stop the dispatch worker and join it before watchedFiles (captured by reference) goes away.
        {
            std::lock_guard lk(pendingMutex);
            workerStop = true;
        }
        pendingCv.notify_one();
        if (dispatchWorker.joinable()) {
            dispatchWorker.join();
        }

        for (auto& [dir, wd] : dirToWd) {
            inotify_rm_watch(inotifyFd, wd);
        }
        close(inotifyFd);
        onWorkerThreadExit();
    });
}

CommandResult SystemInfo::genMddImagePathHelper() {
    auto mddImagePath = Utils::GetEnvVar("OTG_IMG_PATH");
    if (mddImagePath.empty())
        return {"", Utils::ErrorCode::VerNotAvailable};
    return {mddImagePath, Utils::ErrorCode::Success};
}

bool SystemInfo::canStartMddOtg() const {
    if (IsSdCardRemoved()) {
        alwaysLogAsInfo("canStartMddOtg: sd card removed, MDD OTG not allowed", 0, {});
        return false;
    }
    if (SecurityStorage::IsSecurityStorageEnabled()) {
        alwaysLogAsInfo("canStartMddOtg: security storage active, MDD OTG not allowed", 0, {});
        return false;
    }
    if (SupportPackageExporter::getInstance().isAwaitingUnplug()) {
        alwaysLogAsInfo("canStartMddOtg: support package session active, MDD OTG not allowed", 0, {});
        return false;
    }
    if (RemoteControl::IsLocked()) {
        alwaysLogAsInfo("canStartMddOtg: locked by Central Management, MDD OTG not allowed", 0, {});
        return false;
    }
    return true;
}

// FD-7740: "1.2.3" or "1.2.3.4" (2-4 dotted numeric components), nothing else.
static bool isVersionString(const std::string& s) {
    int components = 1;
    bool digitSeen = false;
    for (char c : s) {
        if (c >= '0' && c <= '9') {
            digitSeen = true;
        } else if (c == '.' && digitSeen) {
            ++components;
            digitSeen = false;
        } else {
            return false;
        }
    }
    return digitSeen && components >= 2 && components <= 4;
}

void SystemInfo::updateMddVersionFromFile() {
    auto result = execCommand("/usr/lib/smc-linux/scripts/current_mdd_version.sh get");
    auto version = result.output;
    version.erase(0, version.find_first_not_of(" \t\r\n"));
    version.erase(version.find_last_not_of(" \t\r\n") + 1);
    if (result.exitCode != Utils::ErrorCode::Success) {
        // FD-7740: the script aborted (e.g. common.sh could not be sourced); its stdout is not a
        // version. Keep the cached value rather than flashing junk or "no image" on a transient error.
        auto detail = json11::Json::object{{"output", result.output}};
        alwaysLogAsError("current_mdd_version.sh failed, keeping cached MDD version",
                         static_cast<int>(result.exitCode), detail);
        return;
    }
    if (!version.empty() && !isVersionString(version)) {
        auto detail = json11::Json::object{{"output", result.output}};
        alwaysLogAsError("current_mdd_version.sh returned a non-version string, treating as no version", 0, detail);
        version.clear();
    }
    setMddImgVersion(version);
    setMddUpdateNeeded(!mddVersionUpToSmcHelper() || version.empty());
}

void SystemInfo::clearMddVersionHelper() {
    alwaysLogAsError("Clear mdd version", 0, {});
    std::error_code ec;
    fs::remove(fs::path(Utils::GetEnvVar("MDDVERSIONFILE")), ec);
    setMddImgVersion("");
    setMddUpdateNeeded(true);
}

bool SystemInfo::isScriptRunning(std::string scriptName) {
    return execCommand("/usr/lib/smc-linux/scripts/smc_check_script_running.sh " + scriptName).exitCode == Utils::ErrorCode::TRUE;
}

bool SystemInfo::mddVersionUpToSmcHelper() {
    return execCommand("/usr/lib/smc-linux/scripts/mdd_version_up_to_smc.sh").exitCode == Utils::ErrorCode::TRUE;
}

bool SystemInfo::imageAvailable(std::string imagePath) {
    try {
        return !imagePath.empty() && std::filesystem::exists(imagePath);
    } catch (const std::filesystem::filesystem_error& e) {
        auto error = json11::Json::object {{"info", e.what()}};
        alwaysLogAsError(imagePath, 0, error);
        return false;
    }
}

bool SystemInfo::udcAvailable() {
    static auto sameStateLogged = false;
    std::string udc = "/sys/class/udc";
    // Check if the path exists and is a directory
    // if (!fs::exists("udc") || !fs::is_directory(udc) || fs::directory_iterator(udc) == fs::end(fs::directory_iterator())) {
    //     alwaysLogAsError("/sys/class/udc not existing. Checking if in SPP phase", 0, {});
    //     if (Utils::ErrorCode::TRUE == execCommand("sudo /usr/lib/smc-linux/scripts/smc_detect_hw_error.sh --force-reset").exitCode) {
    //         alwaysLogAsError("/sys/class/udc not existing but not in SPP phase. Reload udc driver", 0, {});
    //         system("sudo /usr/lib/smc-linux/scripts/smc_handle_udc_driver.sh --force-reset");
    //         if (!fs::exists(udc) || !fs::is_directory(udc)) {
    //             alwaysLogAsError("/sys/class/udc still not existing", 0, {});
    //             return false;
    //         }
    //     } else {
    //         // USB stick found
    //         return false;
    //     }
    // }

    // Iterate once to check for at least one entry
    auto udcEmpty = false;
    const int CHECK_UDC_WITHIN=30; //3s
    for(auto count = 0; count < CHECK_UDC_WITHIN; count++) {
        if (Utils::IsDirectoryNotEmpty(udc)) {
            udcEmpty = false; // reset it here because it might be set true at udcEmpty = true;
            break;
        }
        udcEmpty = true;
        sleepInterruptor.wait_for(std::chrono::milliseconds(100));
    }

    if (udcEmpty) {
        alwaysLogAsError(simple_format("/sys/class/udc still empty after % tries, 100ms each", CHECK_UDC_WITHIN), 0, {});
        if (!sameStateLogged) {
            sameStateLogged = true;
            alwaysLogAsError("/sys/class/udc empty !!!!!!!!!! Checking if in SPP phase", 0, {});
            if (Utils::ErrorCode::TRUE == execCommand("sudo /usr/lib/smc-linux/scripts/smc_detect_hw_error.sh").exitCode) {
                alwaysLogAsError("/sys/class/udc not existing but not in SPP phase. Reload udc driver", 0, {});
                system("sudo /usr/lib/smc-linux/scripts/smc_handle_udc_driver.sh --force-reset");

                if (!Utils::IsDirectoryNotEmpty(udc)) {
                    alwaysLogAsError("/sys/class/udc finally still empty", 0, nullptr);
                    return false;
                }
            } else {
                // USB stick found
                return false;
            }
        }
    }
    return !udcEmpty;
}

std::pair<bool, Utils::ErrorCode> SystemInfo::enoughSpace(Utils::ErrorCode genImagePathExitCode) {
    // $ErrorCode_NotEnoughSpace or $ErrorCode_NoRemovable or Format indicate SD error
    bool isEnoughSpace = genImagePathExitCode != Utils::ErrorCode::NoRemovable &&
                        genImagePathExitCode != Utils::ErrorCode::Format &&
                        genImagePathExitCode != Utils::ErrorCode::NotEnoughSpace;
    return std::make_pair(isEnoughSpace, genImagePathExitCode);
}

bool SystemInfo::isMddImageAvailable(bool* interrupted) {
    //system("sudo /usr/lib/smc-linux/scripts/rescan-block.sh");
    CommandResult mddImagePath = genMddImagePathHelper();
    if (interrupted) *interrupted = false;
    if (mddImagePath.output.empty()) { // exit smc, let system restart it, this should never happens
        alwaysLogAsError("${OTG_IMG_PATH} empty. Restart or re-install smc.", 0, {});
        assert(!"should never reach here!!");
        return false;
    }
    // note: sometimes the SD is not avail or not decrypted but the mdd path still existing. Stale!
    const auto exists = execCommand("/usr/lib/smc-linux/scripts/smc_check_file_existing.sh " + mddImagePath.output);
    // FD-8274 (Copilot #4): no answer when the script was killed, or could not tell (SystemBusy: the file is there but
    // unreadable, or its presence cannot be told). The caller must not take that for a missing image, which Init
    // re-flashes. False with no flag only for an image confirmed absent.
    if (interrupted) *interrupted = exists.signal != 0 || exists.exitCode == Utils::ErrorCode::SystemBusy;
    if (exists.exitCode != Utils::ErrorCode::TRUE) {
        alwaysLogAsError(mddImagePath.output + " not available", 0, {});
        return false;
    }
    return true;
}

json11::Json::object SystemInfo::getDateTimeInfo() {
    return json11::Json::object{
        {"iana", execCommand("timedatectl show -p Timezone --value").output},
        {"date", execCommand("LC_ALL=C date +'%b %-d %Y'").output},
    };
}

json11::Json::object SystemInfo::getTimeSyncInfo() {
    std::string out = execCommand("timedatectl show -p NTP -p NTPSynchronized").output;
    bool ntpEnabled = out.find("NTP=yes") != std::string::npos;
    std::string epoch = execCommand("stat -c %Y /var/lib/systemd/timesync/clock 2>/dev/null").output;
    std::string lastSynced = epoch.empty()
        ? ""
        : execCommand("LC_ALL=C date -d @" + epoch + " +'%b %-d %Y, %H:%M'").output;
    return json11::Json::object{
        {"ntpEnabled", ntpEnabled},
        {"synced", out.find("NTPSynchronized=yes") != std::string::npos},
        {"syncStatus", getSyncStatus()},
        {"lastSynced", lastSynced},
        {"syncError", getSyncError()},
    };
}

json11::Json::array SystemInfo::getTimeZoneList() {
    json11::Json::array zones;
    for (const auto& tz : TimeZones::list()) {
        if (isKnownTimeZone(tz)) zones.push_back(tz);
    }
    return zones;
}

bool SystemInfo::isKnownTimeZone(const std::string& tz) {
    if (tz.empty() || tz.size() > 64) return false;
    if (tz.front() == '/' || tz.find("//") != std::string::npos) return false;
    for (char c : tz) {
        if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '/' || c == '_' || c == '+' || c == '-')) {
            return false;
        }
    }
    std::error_code ec;
    return fs::is_regular_file("/usr/share/zoneinfo/" + tz, ec);
}

std::string SystemInfo::detectTimeZoneByIp() {
    static constexpr char kGeoIpUrl[] = "http://ip-api.com/json/?fields=status,timezone";
    static constexpr uint16_t kGeoIpTimeoutSec = 5;

    Curl::headers_t headers;
    auto res = CurlUtils::PerformCurlRequest("GET", kGeoIpUrl, headers, kGeoIpTimeoutSec);
    if (res.httpRes.respCode != 200) {
        alwaysLogAsDebug(simple_format("[datetime] geo-ip lookup failed: http=%", res.httpRes.respCode), 0, {});
        return "";
    }
    if (res.jsonRes["status"].string_value() != "success") {
        alwaysLogAsDebug("[datetime] geo-ip lookup returned a non-success status", 0, {});
        return "";
    }
    const std::string tz = res.jsonRes["timezone"].string_value();
    if (!isKnownTimeZone(tz)) {
        alwaysLogAsDebug(simple_format("[datetime] geo-ip time zone rejected: %", tz), 0, {});
        return "";
    }
    return tz;
}

// FD-7246: OS-upgrade status for the SystemUpdate UI. Everything here is decided
// by os_upgrade.sh before this daemon starts (platform_setup.sh runs it at boot,
// main.cpp::main runs platform_setup before Init), so the answer is per-boot
// static — computed once, never on the 500ms UI-update tick.
// States mirror smc/src/pages/SystemUpdate/OsUpgrade.tsx:
//   0 up-to-date · 1 pending restart · 2 awaiting bundle · 3 failed attempt
static json11::Json::object getOsUpgradeInfo() {
    static const json11::Json::object info = [] {
        std::string current = execCommand(". /etc/os-release 2>/dev/null; echo -n \"$VERSION_CODENAME\"").output;
        std::string target = execCommand("tr -d '[:space:]' < '" + (osUpgradeDir() / "OS_TARGET").string() + "' 2>/dev/null").output;
        std::string wanted = execCommand("tr -d '[:space:]' < '" + (osUpgradeDir() / "BUNDLE_VERSION").string() + "' 2>/dev/null").output;
        std::string applied = execCommand("tr -d '[:space:]' < /etc/smc-os-upgrade.applied 2>/dev/null").output;
        // A refresh is due when this smc release pins a newer snapshot than the
        // unit applied (os_upgrade.sh adopts a baseline when applied is empty).
        bool refreshDue = !wanted.empty() && !applied.empty() &&
            execCommand("dpkg --compare-versions '" + applied + "' lt '" + wanted + "' && echo -n 1").output == "1";
        // Gate the UI "Operating System" tab: only units outside OPD (which
        // upgrades by its OPD package) on byzantium (the from-state) — or an
        // already-on-target unit with a newer snapshot pinned — offer the
        // upgrade. OPD and up-to-date units hide the tab.
        bool applies = !isOpd() && ((current == "byzantium" && !target.empty()) || refreshDue);
        int state = 0;
        if (applies) {
            std::string smcDir = Utils::GetEnvVar("SMC_DIR");
            bool attempted = execCommand("test -f '" + smcDir + "/.os_upgrade_attempted' && echo -n 1").output == "1";
            bool staged = execCommand("test -f '" + smcDir + "/smc-os-upgrade/repo/Packages' && echo -n 1").output == "1";
            bool embedded = execCommand("test -f '" + (osUpgradeDir() / "repo" / "Packages").string() + "' && echo -n 1").output == "1";
            state = attempted ? 3 : (staged || embedded) ? 1 : 2;
        }
        return json11::Json::object{{"current", current}, {"target", target}, {"state", state},
                                    {"applies", applies},
                                    {"wantedBundle", wanted}, {"appliedBundle", applied}};
    }();
    return info;
}

json11::Json::object SystemInfo::get() {
    json11::Json::object json;
    {
        std::string topHomeMsg, bottomHomeMsg;
        SystemInfo::HomeState currentState = SystemInfo::HomeState::Ready;
        getHomeMessage(topHomeMsg, bottomHomeMsg, currentState);
        json = {
            {"mddImage", json11::Json::object{  {"imgVersion", getMddImgVersion()},},},
            {"osUpgrade", getOsUpgradeInfo()},
            {"internet", json11::Json::object{  {"state", getInternetConnectedCached()},
                                                {"networkConnected", getNetworkConnectedCached()},
                                                {"message" , Utils::formatMessage(Utils::errorType(Utils::ErrorCode::Internet), Utils::errorMessage(getInternetConnectedCached() ? Utils::ErrorCode::Success : Utils::ErrorCode::Internet)),},},},
            {"readyToScan", json11::Json::object{   {"isLicenseInvalid", !ActivateMddLicense::getInstance().isLicenseValid()},
                                                    {"state", static_cast<int>(currentState)},
                                                    {"highlight", mddUpdateNeeded.load()},
                                                    {"message",Utils::formatMessage(topHomeMsg, bottomHomeMsg)},},},
            {"sdCard", json11::Json::object{    {"enoughSpace", true},
                                                {"errorType", 0},},},
            // strftime, not a `date` shell-out: this runs every 500ms on the UI-update
            // loop, and popen'ing sh+date twice a second was ~80% of the daemon's fork
            // churn (measurable in the load average without using real CPU).
            {"currentTime", [] {
                tzset();
                time_t now = time(nullptr);
                struct tm local {};
                localtime_r(&now, &local);
                char hhmm[6];
                strftime(hhmm, sizeof(hhmm), "%H:%M", &local);
                return std::string(hhmm);
            }()},
            {"batteryLevel", getBatteryLevel() },
            {"chargingStatus", getChargingStatus() },
            {"syncMddReports", json11::Json::object{    {"syncStatus", int(ReportManager::getInstance().getSyncStatus())},
                                                        {"message", ReportManager::getInstance().getSyncMessage()},
                                                        {"progress", ReportManager::getInstance().getProgressCount()},
                                                        {"total", ReportManager::getInstance().getUnSyncedReportsCount()},},},
            {"phoneThermal", getPhoneThermal() },
        };
    }
    return json;
}

void SystemInfo::onImageRemoved() {
    // FD-7426: license / OTP / enrollment stay — a missing image is not a deactivation, so their
    // consumers read the same thing as before and need no re-seed. Only what the image derived goes.
    UpdateMdd::getInstance().markMddImageMissing(); // first: the version clear wakes the UI watcher
    clearMddVersionHelper();
    dropImageDerivedState();
    // with no image the mirror is orphaned, but a damaged
    // image still owns reports that have not reached CM yet.
    ReportManager::getInstance().removeAllLocalReports();
    // No image to read now → stop the reader; the image-present watcher re-arms it (if not in SS
    // mode) when an image reappears.
    MddSync::MddReader::stopListening();
}

void SystemInfo::dropImageDerivedState() {
    // .mddversion is already cleared by the verdict itself (checkMddImageStatusHelper).
    std::error_code ec;
    fs::remove(fs::path(Utils::GetEnvVar("SMC_MDD_ENGINES_DIR")) / "des/metadescriptor_tmp", ec);
    // The engine list was derived from that metadescriptor, so it has to be re-derived.
    TaskScheduler::getInstance().restartTask(TaskName::UpdateEngines);
}

void SystemInfo::initMddState(MsgServer::pConnection connection) {
    // Startup has no cable event to drive the reader handlers, so pull every watched file once and
    // force-seed each consumer's state directly (settings->enrollment would otherwise stay unset).
    // FD-7426: an unusable image is not a source to pull from — drop what it derived instead.
    if (UpdateMdd::getInstance().isMddImageUsable()) {
        std::error_code ec;
        fs::remove(fs::path(Utils::GetEnvVar("SMC_MDD_ENGINES_DIR")) / "des/metadescriptor_tmp", ec);
        MddSync::MddReader::syncFilesFromImage();
        // FD-8958: an older SMC build's "usb" device family, put right before the next host session reads the image.
        CMEnrollService::getInstance().CorrectDeviceFamilyAtStart();
    } else {
        dropImageDerivedState();
    }
    ActivateMddLicense::getInstance().initVerifyLicenseService(); // blocks until license is verified
    EnrollService::getInstance().SetNewEnrollmentInfo(/*reconcileWithImage=*/true);
    ReportManager::getInstance().syncMddReportsToCM();
    EngineManager::getInstance().initEngineServices(connection);
}

void SystemInfo::startInternetWatcherThread()
{
    workingThreads.emplace_back([this]() {
        auto wake = std::make_shared<WakeFD>();
        WakeFD* wakePtr = wake.get();
        {
            std::lock_guard lk(threadMutex);
            ++activeWorkerThreads;
            allThreadWakes.push_back(wake); // do not std::move(wake), use later
        }
        // register dbus service to get internet notification. The initial probe runs
        // AFTER the signal handler is registered (below): probing first left a window
        // in which Wi-Fi finished activating between the probe and the subscription -
        // the probe said "not connected", the State/Connectivity change was never seen,
        // and the unit stayed "no internet" until the next NM event (seen on a lab
        // unit right after an app-update reboot: backend and Wi-Fi came up together).
        std::unique_ptr<sdbus::IConnection> connection;
        try {
            connection = sdbus::createSystemBusConnection();
        } catch (const sdbus::Error& e) {
            alwaysLogAsError(simple_format("Failed to create D-Bus connection: %", e.what()), 0, {});
            onWorkerThreadExit();
            return;
        }
        auto* connPtr = connection.get();
        std::thread releaseEventLoop([connPtr, wakePtr]() {
            pollfd pfd{ wakePtr->fd(), POLLIN, 0 };
            if (poll(&pfd, 1, -1) > 0) {
                wakePtr->drain();
                connPtr->leaveEventLoop();
            }
        });

        try {
            // Create proxy for NetworkManager
            auto nmProxy = sdbus::createProxy(
                *connection,
                "org.freedesktop.NetworkManager",
                "/org/freedesktop/NetworkManager");

            // Register PropertiesChanged signal handler
            nmProxy->uponSignal("PropertiesChanged")
                .onInterface("org.freedesktop.DBus.Properties")
                .call([this](const std::string& iface,
                             const std::map<std::string, sdbus::Variant>& changed,
                             const std::vector<std::string>& /*invalidated*/) {
                    if (iface != "org.freedesktop.NetworkManager") {
                        return;
                    }
                    if (changed.find("State") == changed.end() &&
                        changed.find("Connectivity") == changed.end()) {
                        return;
                    }
                    // Run the probe off the DBus event loop so the loop is not blocked while the
                    // shell script executes.
                    // FD-8181: an event arriving while a probe is in flight must re-arm, not be
                    // dropped. The in-flight probe can be racing NM's own settle transition
                    // (nmcli's cached connectivity flips to "full" only after the reactivated
                    // link regains its default route), and with NM's periodic connectivity
                    // check off, a dropped settle event leaves the daemon latched on "no
                    // internet" until the next NM event or a restart.
                    if (internetProbeRunning.exchange(true)) {
                        internetProbePending.store(true);
                        return;
                    }
                    std::thread([this]() {
                        do {
                            internetProbePending.store(false);
                            handleInternetStateChanged();
                            internetProbeRunning.store(false);
                            // A pending event means someone saw us still running; take the
                            // token back if no fresh worker grabbed it, and probe once more.
                            if (!internetProbePending.exchange(false) ||
                                internetProbeRunning.exchange(true)) {
                                break;
                            }
                        } while (true);
                    }).detach();
                });

            nmProxy->finishRegistration();
            // internet initial check - now that no change can slip past unnoticed
            internetConnectedCached = Utils::ErrorCode::Success == execCommand("/usr/lib/smc-linux/scripts/internetConnected.sh").exitCode;
            networkConnectedCached = probeNetworkConnected();
            connection->enterEventLoop();
        } catch (const sdbus::Error& e) {
            alwaysLogAsError(simple_format("Internet watcher event loop failed: %", e.what()), 0, {});
        }

        // Always wake the release thread so it exits before `connection` is destroyed
        wake->wake();
        releaseEventLoop.join();
        onWorkerThreadExit();
    });
}

// FD-8166: the status bar asks "is Wi-Fi joined", not "is the Internet reachable". The NM
// connectivity check is off on this image, so NM says "full" only with a default route; an
// air-gapped network (no gateway) is "limited" yet fully usable for an on-prem CM. usb0 (the
// MDD NCM link) is NM-unmanaged, so it cannot make this true on its own.
bool SystemInfo::probeNetworkConnected() {
    const auto out = execCommand("nmcli networking connectivity").output;
    return out.rfind("full", 0) == 0 || out.rfind("limited", 0) == 0;
}

void SystemInfo::handleInternetStateChanged() {
    // Runs on a detached thread; stopWorkers() flips instanceAvail on shutdown. Bail before
    // touching members/singletons so we don't use *this after ~SystemInfo has started.
    if (!instanceAvail.load()) {
        return;
    }
    try {
        auto connected = Utils::ErrorCode::Success == execCommand("/usr/lib/smc-linux/scripts/internetConnected.sh").exitCode;
        if (connected != internetConnectedCached) {
            internetConnectedCached = connected;
            alwaysLogAsInfo(simple_format("internet state changed: connected=%", connected ? "true" : "false"), 0, {});
        }
        auto network = probeNetworkConnected();
        if (network != networkConnectedCached) {
            networkConnectedCached = network;
            alwaysLogAsInfo(simple_format("network state changed: connected=%", network ? "true" : "false"), 0, {});
        }
        // Re-check before the long enrollment/report sync in case shutdown started mid-work.
        if (!instanceAvail.load()) {
            return;
        }
        ReportManager::getInstance().syncMddReportsToCM();
    } catch (const std::exception& e) {
        // Never let an exception escape this detached thread: it would std::terminate the daemon
        // and leave internetProbeRunning stuck. syncReports can rethrow. (FD-6590)
        alwaysLogAsError(simple_format("handleInternetStateChanged failed: %", e.what()), 0, {});
    } catch (...) {
        alwaysLogAsError("handleInternetStateChanged failed with a non-std exception", 0, {});
    }
}

void SystemInfo::startChargeWatcherThread()
{
    workingThreads.emplace_back([this]() {
        auto wake = std::make_shared<WakeFD>();
        WakeFD* wakePtr = wake.get();
        {
            std::lock_guard lk(threadMutex);
            ++activeWorkerThreads;
            allThreadWakes.push_back(wake); // do not std::move(wake), use later
        }
        std::unique_ptr<sdbus::IConnection> connection;
        try {
            connection = sdbus::createSystemBusConnection();
        } catch (const sdbus::Error& e) {
            alwaysLogAsError(simple_format("Failed to create D-Bus connection: %", e.what()), 0, {});
            onWorkerThreadExit();
            return;
        }
        auto* connPtr = connection.get();
        std::thread releaseEventLoop([connPtr, wakePtr]() {
            pollfd pfd{ wakePtr->fd(), POLLIN, 0 };
            if (poll(&pfd, 1, -1) > 0) {
                wakePtr->drain();
                connPtr->leaveEventLoop();
            }
        });

        // UPower Device.State: 1=charging, 4=fully-charged, 5=pending-charge — all
        // three mean external power is present; everything else is battery-only.
        auto applyState = [this](uint32_t state) {
            this->setChargingStatus(state == 1 || state == 4 || state == 5);
        };
        auto applyPercentage = [this](double pct) {
            this->setBatteryLevel(std::to_string(static_cast<int>(std::lround(pct))));
        };

        try {
            // The aggregate DisplayDevice tracks the charger the same way the kernel
            // power_supply does, so a plugged USB stick can never read as "charging".
            auto upProxy = sdbus::createProxy(
                *connection,
                "org.freedesktop.UPower",
                "/org/freedesktop/UPower/devices/DisplayDevice");

            upProxy->uponSignal("PropertiesChanged")
                .onInterface("org.freedesktop.DBus.Properties")
                .call([applyState, applyPercentage](const std::string& iface,
                             const std::map<std::string, sdbus::Variant>& changed,
                             const std::vector<std::string>& /*invalidated*/) {
                    if (iface != "org.freedesktop.UPower.Device") {
                        return;
                    }
                    auto it = changed.find("State");
                    if (it != changed.end()) {
                        applyState(it->second.get<uint32_t>());
                    }
                    it = changed.find("Percentage");
                    if (it != changed.end()) {
                        applyPercentage(it->second.get<double>());
                    }
                });
            upProxy->finishRegistration();

            try {
                sdbus::Variant state = upProxy->getProperty("State")
                    .onInterface("org.freedesktop.UPower.Device");
                applyState(state.get<uint32_t>());
                sdbus::Variant pct = upProxy->getProperty("Percentage")
                    .onInterface("org.freedesktop.UPower.Device");
                applyPercentage(pct.get<double>());
            } catch (const sdbus::Error& e) {
                alwaysLogAsError(simple_format("UPower initial State/Percentage read failed: %", e.what()), 0, {});
            }

            connection->enterEventLoop();
        } catch (const sdbus::Error& e) {
            alwaysLogAsError(simple_format("Charge watcher event loop failed: %", e.what()), 0, {});
        }

        // Always wake the release thread so it exits before `connection` is destroyed
        wake->wake();
        releaseEventLoop.join();
        onWorkerThreadExit();
    });
}

template<typename InitializeHandler, typename LastReadHandler>
void SystemInfo::startDevSubSystemWatcherThread(const std::vector<std::string>& devSubsystems,
                                            const std::vector<std::string>& sysNames,
                                            u_int8_t events,
                                            const std::vector<std::string>& actions,
                                            const std::vector<std::string>& properties,
                                            InitializeHandler initializeHandler,
                                            LastReadHandler lastReadHandler) {
    workingThreads.emplace_back([this, devSubsystems, sysNames, events, actions, properties, initializeHandler, lastReadHandler]() {
        auto wake = std::make_shared<WakeFD>();
        WakeFD* wakePtr = wake.get();
        {
            std::lock_guard lk(threadMutex);
            ++activeWorkerThreads;
            allThreadWakes.push_back(wake); // do not std::move(wake), use later
        }
        struct udev* udev = udev_new();
        if (!udev) {
            alwaysLogAsError("udev_new failed", 0, {});
            onWorkerThreadExit();
            return;
        }

        struct udev_monitor* mon = udev_monitor_new_from_netlink(udev, "udev");

        if (!mon) {
            udev_unref(udev);
            onWorkerThreadExit();
            return;
        }
        for (auto subsystem : devSubsystems) {
            udev_monitor_filter_add_match_subsystem_devtype(mon, subsystem.c_str(), nullptr);
        }

        udev_monitor_enable_receiving(mon);
        int udevFd = udev_monitor_get_fd(mon);

        // ---- Initial state ----
        initializeHandler();
        std::vector<pollfd> fds = {
            { udevFd, events, 0 },
            { wakePtr->fd(), POLLIN, 0 }
        };
        PollLoop loop(instanceAvail, std::chrono::milliseconds{500});
        loop.run(fds, [&](pollfd& pfd) {
            if (pfd.fd == wakePtr->fd()) {
                wakePtr->drain();
                return;
            }
            if (pfd.fd != udevFd || !(pfd.revents & POLLIN)) {
                return;
            }
            while (auto* dev = udev_monitor_receive_device(mon)) {
                const char* subsystem = udev_device_get_subsystem(dev);
                const char* sysname   = udev_device_get_sysname(dev);
                const char* action    = udev_device_get_action(dev);
                // check subsystem match
                bool subsystemMatch = false;
                if (subsystem) {
                    for (const auto& s : devSubsystems) {
                        if (s == subsystem) {
                            subsystemMatch = true;
                            break;
                        }
                    }
                }
                if (!subsystemMatch) {
                    udev_device_unref(dev);
                    continue;
                }
                // check action match
                bool actionMatch = actions.empty();
                if (!actionMatch && action) {
                    for (const auto& act : actions) {
                        if (act == action) {
                            actionMatch = true;
                            break;
                        }
                    }
                }
                if (!actionMatch) {
                    udev_device_unref(dev);
                    continue;
                }

                auto foundSource = false;
                if (sysname) {
                    for (const auto& sysName : sysNames) {
                        if (sysName == sysname) {
                            foundSource = true;
                            break;
                        }
                    }
                }
                if (foundSource) {
                    // check properties
                    std::vector<std::string> propertyValues;
                    for (const auto& property : properties) {
                        const char* propertyValue = udev_device_get_property_value(dev, property.c_str());
                        if (propertyValue) {
                            propertyValues.push_back(std::string(propertyValue));
                        }
                    }
                    lastReadHandler(propertyValues);
                    udev_device_unref(dev);
                    return; // done, stop as well
                }
                udev_device_unref(dev);
            }
        });
        udev_monitor_unref(mon);
        udev_unref(udev);
        onWorkerThreadExit();
    });
}

// IMEI is 15 digits; some modems report the 14-digit body or the 16-digit IMEISV instead.
constexpr size_t IMEI_MIN_DIGITS = 14;
constexpr size_t IMEI_MAX_DIGITS = 16;
constexpr int MMCLI_TIMEOUT_SEC = 5;

static std::string trimWhitespace(const std::string &value) {
    const auto first = value.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        return {};
    }
    const auto last = value.find_last_not_of(" \t\r\n");
    return value.substr(first, last - first + 1);
}

static bool isImei(const std::string &value) {
    return value.size() >= IMEI_MIN_DIGITS && value.size() <= IMEI_MAX_DIGITS &&
            std::all_of(value.begin(), value.end(), [](unsigned char c) { return std::isdigit(c) != 0; });
}

std::string SystemInfo::getIMEI() {
    if (Utils::GetEnvVar("SMC_MODEM") != "true")
        return {}; // FD-8717: the device profile has no modem (OPD's boards), so no mmcli wait
    std::lock_guard lock(imeiMutex);
    if (!imei.empty()) {
        return imei;
    }
    // FD-8097: read on demand, never poll. RAM, then the cache file, then the modem.
    const std::string cacheFile = Utils::GetEnvVar("IMEI_BACKUP_FILE");
    if (auto cached = trimWhitespace(Utils::readFromFile(cacheFile)); isImei(cached)) {
        imei = cached;
        return imei;
    }
    const auto modemImei = trimWhitespace(execCommand("timeout " + std::to_string(MMCLI_TIMEOUT_SEC) + " mmcli -m any 2>/dev/null | awk -F': *' '/equipment id/ {print $2}'").output);
    if (!isImei(modemImei)) {
        if (logStateChanged("imei-source", "unavailable")) {
            alwaysLogAsDebug("IMEI not available: no cached value and the modem did not report one", 0, {});
        }
        return {};
    }
    imei = modemImei;
    if (!cacheFile.empty()) {
        Utils::writeToFile(cacheFile, imei);
    }
    alwaysLogAsDebug("IMEI read from the modem and cached", 0, {});
    return imei;
}

template<typename StateChangeHandler, typename PostPollLoopHandler>
void PollLoop::run(std::vector<pollfd>& fds, StateChangeHandler stateChangeHandler, PostPollLoopHandler postPollLoopHandler) {
    while (running_.load()) {
        int ret = poll(fds.data(), fds.size(), -1);
        if (ret < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        // if (watcher.tooShort()) {
        //     continue;
        // }
        // wake FD always last
        if (fds.back().revents & POLLIN) {
            stateChangeHandler(fds.back()); // let handler drain it
            fds.back().revents = 0;
            continue;
        }
        for (auto& pfd : fds) {
            if (pfd.revents != 0) {
                stateChangeHandler(pfd);
                pfd.revents = 0;
            }
        }
    }
    alwaysLogAsError("should not reach here except program actively terminated", 0, {});
    postPollLoopHandler();
}

void SystemInfo::setHomeMessage(const std::string& topMsg, const std::string& bottomMsg, SystemInfo::HomeState state) {
    homeState.store(state);
    std::lock_guard<std::mutex> lock(homeMessageMutex);
    topHomeMessage = topMsg;
    bottomHomeMessage = bottomMsg;
}

void SystemInfo::updateReadyToScan() {
    auto ssEnabled = SecurityStorage::IsSecurityStorageEnabled();
    if (ssEnabled) {
        setHomeMessage("Internal service busy", "Internal service busy. Please wait for a while", SystemInfo::HomeState::NotReady);
        return;
    }

    if (auto sppDone = SupportPackageExporter::getInstance().isAwaitingUnplug(); sppDone) {
        setHomeMessage("Support Package Generated", "Please safely eject the USB", SystemInfo::HomeState::SppDone);
        return;
    }

    if (getMddImgVersion().empty()) { // no image, blank image or damaged image — all need a re-flash
        setMddUpdateNeeded(true);
        const auto imageState = UpdateMdd::getInstance().getMddImageState();
        // FD-7273: a damaged image is NOT the same as a missing one. It still looks like a drive, so
        // the user must be told not to boot it and how to recover. Wording per the ticket.
        if (imageState == UpdateMdd::MddImageState::Corrupted) {
            setHomeMessage("Corrupted Drive Image Detected",
                           "The Drive image is corrupted and cannot be booted. Please connect Smart Touch to the "
                           "internet and run System Update, or connect Smart Touch to a computer running "
                           "MetaDefender Drive Toolkit and reflash the Drive image.",
                           SystemInfo::HomeState::NotReady);
            return;
        }
        // FD-7458: mdd_image_check.sh clears the version before the caller records WHY the image is
        // unusable, so an Ok verdict here means "verdict pending" — keep the screen, don't flash.
        if (imageState == UpdateMdd::MddImageState::Ok) {
            return;
        }
        setHomeMessage("Not Ready To Scan", "No Drive image existing, please check update", SystemInfo::HomeState::NotReady);
        return;
    }

    // Any MDD image write in progress (routine SMC->image write via MddOtgPauseGuard, or the update
    // flow) → the drive is being modified. Cheap early return BEFORE the device probes below, because
    // udcAvailable() loops ~3s and can force-reset the UDC driver while OTG is unbound for the write.
    if (MddSync::MddImageAccess::isImageBeingModified()) {
        setHomeMessage("Not Ready To Scan", "MetaDefender Drive Image is being updated", SystemInfo::HomeState::NotReady);
        return;
    }

    auto mddVersionUpToSmc = mddVersionUpToSmcHelper();
    auto otgStarted = OtgManager::getInstance().isMddOtgRunning();
    auto udcAvail = udcAvailable();
    alwaysLogAsDebug(simple_format("Calling %: ss:% verUpToSmc:% otg:% udc:%!",
                                    __FUNCTION__, ssEnabled, mddVersionUpToSmc, otgStarted, udcAvail), 0, {});
    const char* topHomeMsg = "";
    const char* bottomHomeMsg = "";
    auto currentState = SystemInfo::HomeState::NotReady;
    if (!mddVersionUpToSmc) {
        topHomeMsg = "Not Ready To Scan";
        bottomHomeMsg = "MetaDefender Drive Image needs to be upgraded";
        currentState = SystemInfo::HomeState::NotReady;
    } else if (!otgStarted) {
        if (!udcAvail) {
            topHomeMsg = "Ready To Scan";
            bottomHomeMsg = "Please remove the connected device and connect a device to scan";
            currentState = SystemInfo::HomeState::Ready;
        } else {
            topHomeMsg = "Not Ready To Scan";
            bottomHomeMsg = "MetaDefender Drive Image mounting failed.";
            currentState = SystemInfo::HomeState::NotReady;
            setHomeMessage(topHomeMsg, bottomHomeMsg, SystemInfo::HomeState::NotReady);
            return;
        }
    } else {
        topHomeMsg = "Ready To Scan";
        bottomHomeMsg = "Connect to your device and reboot to start a scan";
        currentState = SystemInfo::HomeState::Ready;
    }
    setHomeMessage(topHomeMsg, bottomHomeMsg, currentState);
    return;
}
