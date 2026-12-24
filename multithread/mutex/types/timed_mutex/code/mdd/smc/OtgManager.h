#pragma once
#include "OtgUtils.h"
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>

// MddOtgPauseGuard frees the MDD image while a write is in progress by parking OTG on the shared
// ops-busy gadget: smc_otg_start.sh clears the MDD LUNs on the way out, so the kernel releases the
// image, and resume is a plain re-bind of ops-mdd. Unbinding the UDC alone would NOT be enough —
// lun.0/file would still point at the image and the kernel would keep it open.
// No gadget is ever destroyed: smc_otg_setup.sh runs once at daemon start and nothing recreates a
// gadget at runtime, so a destroyed one could not be re-bound until the next restart.

class OtgManager {

public:
    static OtgManager& getInstance() {
        static OtgManager instance;
        return instance;
    }

    OtgManager(const OtgManager&) = delete;
    OtgManager& operator=(const OtgManager&) = delete;
    OtgManager(OtgManager&&) = delete;
    OtgManager& operator=(OtgManager&&) = delete;

private:
    OtgManager() = default;
    // Retire the watch thread here too: a joinable std::thread at destruction would std::terminate.
    ~OtgManager() { stopMddOsWatch(); }
    // Serializes all OTG operations so each method's check-then-act is atomic and the underlying
    // scripts never interleave. Not held across MddOtgPauseGuard, so SS can still switch mid-write.
    // Plain (non-recursive) std::mutex: methods that call another OTG op internally use the *Locked()
    // helpers below instead of re-locking.
    mutable std::mutex otgMutex_;
    // MDD-OTG pause
    mutable int mddOtgPauseDepth_ = 0;
    // FD-8971: how many of those pauses are counted cut-offs (countHostCutOff), which are not image writes.
    mutable int hostCutOffDepth_ = 0;
    // FD-8274 (NF-1b): the MDD bind gate. False from smc-be's start, and again from the moment an Init takes its
    // InitScope, until that Init allows MDD OTG, past its image check (with or without a verdict) and its startup writes
    // to the image. While false no MDD gadget is bound: a pause or a lock released, an image placed, a mode switch, an
    // NCM switch or revert, a LUN re-assert all leave OTG parked. Under otgMutex_, like every bind decision. An Init that
    // stops short (a stop, an SD-card error) leaves it false. Read through isMddBindOpenLocked(), which also keeps it
    // closed once smc-be is stopping.
    mutable bool mddBindAllowed_ = false;
    // FD-8274 (r4449475703): the gate as every bind decision reads it, under otgMutex_: open only while Init has allowed
    // it and smc-be is not stopping (Utils::shutdownStarted, set first thing on SIGTERM). A stop landing anywhere after
    // Init's last check -- during initMddState, between the gate and the bind, after both -- leaves the bind refused;
    // a bind decided before it finishes under otgMutex_, ahead of the teardown's stopAndCleanOtg, which takes it too.
    bool isMddBindOpenLocked() const;
    // One Init at a time (InitScope).
    mutable std::timed_mutex initMutex_;
    void allowMddBind() const;
    void denyMddBind() const;
    bool stopOtgLocked() const;
    bool stopAndCleanOtgLocked() const;
    // Pause: bind ops-busy so the MDD LUNs are cleared (image released) without tearing any gadget
    // down. Resume re-binds ops-mdd via configAndStartMddOtg().
    bool parkOtgOnBusyLocked() const;

    // FD-7296: OS-shutdown watch, live only while the NCM gadget is bound. Own thread because both
    // probes block (ICMP up to its timeout) and must not sit on the cable-session worker.
    static constexpr auto OS_WATCH_POLL_INTERVAL = std::chrono::seconds(2);
    // Consecutive dead probes before reverting. A booted OS that reboots in-session, and the NCM
    // link's own re-enumeration, both look dead for a moment; reverting there would kill a live
    // session, so trade detection latency (3 * interval) for not acting on a blip.
    static constexpr int OS_WATCH_DEAD_PROBES = 3;
    // ~5 min at OS_WATCH_POLL_INTERVAL: past any plausible GRUB/boot delay, so one report of a
    // watch that never got an answer.
    static constexpr int OS_WATCH_SILENT_PROBES_WARN = 150;
    mutable std::thread osWatchThread_;
    mutable std::atomic<bool> osWatchStop_{true};
    // FD-7575: set when the watch reverts because an OS that HAD answered went away, so the cable
    // session can end its boot leg off the same detection instead of adding a second one.
    mutable std::atomic<bool> mddOsShutDown_{false};
    mutable std::mutex osWatchMutex_;             // serializes start/stop of the watch thread
    mutable std::condition_variable osWatchWake_; // interruptible sleep so stop() joins immediately
    void osWatchWorker() const;
    // Bind ops-mdd from ops-mdd-ncm. Not expressible via configAndStartMddOtg() — see the definition.
    bool revertMddOtgFromNcm() const;

public:
    // Destroys the gadget. Only for paths that never bind again: the SD-card reset and main()'s exit.
    // smc_otg_setup.sh runs once at daemon start, so a destroyed gadget stays gone until a restart —
    // every other caller wants parkOtgOnBusy() instead.
    bool stopAndCleanOtg() const;
    // Bind the shared idle gadget: releases whatever image/partition was exposed and leaves every
    // gadget configured, so any later switch is a plain re-bind.
    bool parkOtgOnBusy() const;
    bool stopOtg() const;
    bool configAndStartMddOtg() const;
    // FD-7296: while the MDD boots on the host (active_entity Boot), switch the running MDD gadget
    // to ops-mdd-ncm so a USB-ethernet (NCM) link comes up for the SMC<->MDD ws channel. No-op while
    // an image write/flash holds MDD OTG paused. Driven by MddReader::onMddStartBoot.
    bool switchMddOtgToNcm() const;
    // FD-7296: watch the OS booted from the image and revert the gadget to plain ops-mdd once it is
    // gone, so the next boot starts from mass storage only. Neither existing signal detects a shutdown
    // that leaves the cable in: the host control record's Boot flag is written on the host's own
    // schedule (not on shutdown), and a plugged cable produces no USB remove event (FD-6999) — so the
    // gadget would otherwise stay on NCM until the next OTG event. Stops itself after reverting.
    void startMddOsWatch() const;
    void stopMddOsWatch() const;
    // FD-7575: true once the watch confirmed the booted image OS is gone; false while no OS ever
    // answered, so a host in GRUB never reads as shut down. Cleared by the next switchMddOtgToNcm().
    bool hasMddOsShutDown() const { return mddOsShutDown_.load(); }
    // Cable-removal teardown: retire the watch, then put the gadget back on plain ops-mdd. Safe when
    // the watch already reverted on its own (the revert is a no-op off NCM).
    bool resetMddOtg() const;
    // Single entry point for "what should the host see now". Parks on ops-busy first so the outgoing
    // function releases its backing image/partition, then brings the requested one up. Returns false
    // if the target failed to start (OTG is then left parked, not half-switched).
    bool switchOtgFunction(OtgFunction function) const;
    bool configSecurityStorageOtg() const;
    bool switchSecurityStorageOtg(OtgDevice otg) const;
    bool isMddOtgRunning() const;
    bool isMddOtgConfigured() const;
    // FD-7760: a host eject (SCSI START STOP UNIT) unloads the removable MDD LUN with no SMC-side
    // event; the gadget stays bound with no medium and reads as "not running". Re-point the image
    // when an MDD gadget is selected but holds nothing. No-op while paused or when the LUN is set.
    bool reassertMddLun() const;
    // True while MDD OTG is paused for an image write/flash.
    bool isMddOtgPaused() const;
    // FD-8971: paused for an image write, not only for a cut-off; and whether a cut-off holds the computer off the Drive.
    bool isMddOtgPausedForWrite() const;
    bool isHostCutOff() const;
    bool isMddBindAllowed() const;

    // FD-8274 (NF-1b): what an Init holds from before its installs to its end, so that Inits run one at a time. Every UI
    // connection sends one, each on its own thread (a page reload, a debug client), and a second one must not open the
    // bind gate while the first is still checking, re-flashing, re-seeding or reconciling the image. Taking it closes
    // the gate; only its holder opens it again (allowMddBind), right before Init's own bind. A second Init waits for
    // the first to end. Once smc-be is stopping no Init runs (ok() false, the lock let go): one asked for then, one
    // waiting, and one that gets the lock as the Init ahead ends.
    class InitScope {
    public:
        InitScope();
        bool ok() const { return lock_.owns_lock(); }
        void allowMddBind() const;

    private:
        std::unique_lock<std::timed_mutex> lock_;
    };

    void pauseMddOtg() const;
    void resumeMddOtg() const;
    // FD-8971: park OTG for an action the operator was warned would interrupt the computer (Enroll, Unenroll). False:
    // the park did not take, the computer still has the Drive; restoreHost() all the same.
    bool cutOffHost() const;
    // FD-8971: the park reads as an image write, so other writers wait, until the action counts it as a cut-off.
    void countHostCutOff() const;
    // withNcm: a booting MDD took the park as its NCM switch, so the Drive comes back on ops-mdd-ncm, not ops-mdd.
    void restoreHost(bool isCounted, bool withNcm = false) const;
};

// RAII: parks OTG on ops-busy (image freed) while alive, re-binds ops-mdd on scope exit. Keyed off
// isMddOtgConfigured (lun.0/file == MDD), not the UDC: a cable removal unbinds the UDC but leaves the
// image held, so it must still be freed before SMC writes.
class MddOtgPauseGuard {
public:
    MddOtgPauseGuard() { OtgManager::getInstance().pauseMddOtg(); }
    ~MddOtgPauseGuard() { OtgManager::getInstance().resumeMddOtg(); }
    MddOtgPauseGuard(const MddOtgPauseGuard&) = delete;
    MddOtgPauseGuard& operator=(const MddOtgPauseGuard&) = delete;
    MddOtgPauseGuard(MddOtgPauseGuard&&) = delete;
    MddOtgPauseGuard& operator=(MddOtgPauseGuard&&) = delete;
};

// FD-8971: RAII cut-off: the computer on the cable has lost the Drive (OTG parked) once the constructor returns, and
// gets it back on scope exit. Writes inside still pause and resume as usual, without giving the Drive back early.
class MddHostCutOffGuard {
public:
    MddHostCutOffGuard() : isParked_(OtgManager::getInstance().cutOffHost()) {}
    ~MddHostCutOffGuard() { OtgManager::getInstance().restoreHost(isCounted_, isRestoredWithNcm_); }
    bool ok() const { return isParked_; }
    // Once the action has checked the record: from then on, writers waiting for the computer may write (isDriveBusy).
    void countAsCutOff() {
        if (isParked_ && !isCounted_) {
            OtgManager::getInstance().countHostCutOff();
            isCounted_ = true;
        }
    }
    void restoreWithNcm() { isRestoredWithNcm_ = true; }
    MddHostCutOffGuard(const MddHostCutOffGuard&) = delete;
    MddHostCutOffGuard& operator=(const MddHostCutOffGuard&) = delete;
    MddHostCutOffGuard(MddHostCutOffGuard&&) = delete;
    MddHostCutOffGuard& operator=(MddHostCutOffGuard&&) = delete;

private:
    const bool isParked_;
    bool isCounted_ = false;
    bool isRestoredWithNcm_ = false;
};
