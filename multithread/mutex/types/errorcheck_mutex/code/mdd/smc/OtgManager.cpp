#include "OtgManager.h"
#include "MddListener.h" // MddListener::respondsToPing — image-OS liveness
#include "MsgServer.h" // SecurityStorage.h declares MsgServer::Message without including it
#include "OCM/RemoteControl.h" // FD-5893: nothing for the host while locked
#include "SecurityStorage/SecurityStorage.h" // switchOtgFunction targets
#include "ShutdownFlag.h" // Utils::shutdownStarted: an Init waiting for another gives up
#include "systemInfo.h"

void OtgManager::startMddOsWatch() const {
    std::lock_guard lk(osWatchMutex_);
    if (!osWatchStop_.exchange(false)) {
        return; // already watching this NCM window
    }
    if (osWatchThread_.joinable()) {
        osWatchThread_.join(); // reap the previous window's thread
    }
    osWatchThread_ = std::thread(&OtgManager::osWatchWorker, this);
    alwaysLogAsDebug("MDD OS watch started", 0, {});
}

void OtgManager::stopMddOsWatch() const {
    std::unique_lock lk(osWatchMutex_);
    const bool wasWatching = !osWatchStop_.exchange(true);
    osWatchWake_.notify_all(); // cut the poll sleep short so join() returns promptly
    // Join even when the flag was already set: a worker that reverted on its own cleared the flag
    // itself and left its thread joinable, and destroying a joinable std::thread would terminate.
    if (osWatchThread_.joinable()) {
        auto watcher = std::move(osWatchThread_);
        // Dropped so a worker still inside its revert can take osWatchMutex_ without deadlocking join.
        lk.unlock();
        watcher.join();
    }
    if (wasWatching) {
        alwaysLogAsDebug("MDD OS watch stopped", 0, {});
    }
}

bool OtgManager::resetMddOtg() const {
    stopMddOsWatch(); // outside otgMutex_: the watch needs that lock to revert (see below)
    return revertMddOtgFromNcm();
}

bool OtgManager::revertMddOtgFromNcm() const {
    bool reverted = false;
    {
        std::lock_guard lock(otgMutex_);
        if (mddOtgPauseDepth_ > 0) {
            return false; // a write/flash holds MDD OTG parked; its resume re-binds ops-mdd
        }
        if (OtgUtils::getSelectedGadgetName() != OtgUtils::OTG_GADGET_MDD_NCM) {
            return true; // already off NCM
        }
        // FD-5893: locked from Central Management -- the image goes nowhere, so the gadget parks instead. FD-8274
        // (NF-1b): so does it before Init allows MDD OTG.
        if (RemoteControl::IsLocked() || !isMddBindOpenLocked()) {
            return parkOtgOnBusyLocked();
        }
        // Bind ops-mdd directly rather than via configAndStartMddOtg(): the OS-shutdown revert must
        // happen even when canStartMddOtg() would defer it, and we already know the target gadget.
        reverted = execCommand("sudo /usr/lib/smc-linux/scripts/smc_otg_start.sh mdd").exitCode ==
                   Utils::ErrorCode::TRUE;
    }
    if (reverted) {
        alwaysLogAsInfo("MDD OTG reverted from NCM to mass-storage only (mdd)", 0, {});
    } else {
        alwaysLogAsError("failed to revert MDD OTG from NCM", 0, {});
    }
    SystemInfo::getInstance().updateReadyToScan();
    return reverted;
}

void OtgManager::osWatchWorker() const {
    // "Has not booted yet" and "has shut down" look identical to a probe, and the watch arms on the
    // MddBooting flag — the moment the OS STARTS booting. So a revert is only allowed once the OS has
    // answered at least once (sawOsUp): before that a dead probe just means the host is still in GRUB.
    // No timeout on that wait: a host can take minutes, or never boot at all, and a cable removal or a
    // mode switch ends the session instead.
    bool sawOsUp = false;
    int deadProbes = 0;
    int silentProbes = 0;
    while (!osWatchStop_.load()) {
        {
            std::unique_lock lk(osWatchMutex_);
            // Predicate guards against a spurious wake and against a stop that raced in before we
            // started waiting; either way we re-check osWatchStop_ at the top of the loop.
            if (osWatchWake_.wait_for(lk, OS_WATCH_POLL_INTERVAL, [this] { return osWatchStop_.load(); })) {
                return;
            }
        }
        // Left the NCM gadget by another path (write/flash pause, SS switch, a cable event): nothing
        // to revert and the next boot re-arms the watch, so just retire this thread. Clear the flag on
        // the way out or startMddOsWatch() would take this thread for a live watch and never restart.
        if (OtgUtils::getSelectedGadgetName() != OtgUtils::OTG_GADGET_MDD_NCM) {
            alwaysLogAsInfo("MDD OS watch: no longer on the NCM gadget, exiting", 0, {});
            osWatchStop_.store(true);
            return;
        }
        if (OtgUtils::isNcmCarrierUp() && MddListener::respondsToPing()) {
            if (!sawOsUp) {
                alwaysLogAsInfo("MDD OS watch: image OS is up, watching for shutdown", 0, {});
                sawOsUp = true;
            }
            deadProbes = 0;
            continue;
        }
        if (!sawOsUp) {
            // A host may sit in GRUB for minutes, but a watch that never gets an answer leaves the
            // SMC pinned on the NCM gadget and every later boot fails (FD-7575). Report it once
            // instead of stalling silently.
            if (++silentProbes == OS_WATCH_SILENT_PROBES_WARN) {
                alwaysLogAsWarn(simple_format("MDD OS watch: no answer from the image OS after % probes "
                                               "(ncmCarrier=%, ping=%); staying on NCM until it replies or the cable is pulled",
                                               silentProbes, OtgUtils::isNcmCarrierUp() ? "up" : "down",
                                               MddListener::respondsToPing() ? "ok" : "no reply"), 0, {});
            }
            continue; // still booting — nothing to revert yet
        }
        if (++deadProbes < OS_WATCH_DEAD_PROBES) {
            continue; // a reboot or a link blip, not a shutdown — wait for confirmation
        }
        alwaysLogAsInfo(simple_format("MDD OS watch: image OS gone after % dead probes, reverting the "
                                       "gadget to mass-storage only", deadProbes), 0, {});
        // Retire the watch before reverting so a stopMddOsWatch() racing in behind us never tries to
        // join this thread while it is still running.
        osWatchStop_.store(true);
        mddOsShutDown_.store(true); // FD-7575: publish the verdict before the revert, so the session sees it
        revertMddOtgFromNcm();
        return;
    }
}

// Unlocked: caller must already hold otgMutex_. Used by other locked methods to avoid re-locking.
bool OtgManager::stopOtgLocked() const {
    auto [code, message] = OtgUtils::CallScriptOtgStop({});
    logInfoOrError("stop otg", code, message);
    if (code != 0)
        return false;
    return true;
}

bool OtgManager::stopOtg() const {
    std::lock_guard lock(otgMutex_);
    return stopOtgLocked();
}

// Unlocked: caller must already hold otgMutex_.
bool OtgManager::stopAndCleanOtgLocked() const {
    // Configured, not active: a plain stopOtg() unbinds the UDC but leaves lun.0/file set, so we
    // must still clean to free the image — getConfiguredOtg() sees it where getCurrentOtg() wouldn't.
    if (OtgUtils::getConfiguredOtg() == OtgDevice::None) {
        return true;
    }
    if (!stopOtgLocked()) {
        alwaysLogAsError("failed to stop otg", 0, {});
        return false;
    }
    auto [cleanResult, cleanMessage] = OtgUtils::CallScriptOtgClean({});
    if (cleanResult != 0) {
        alwaysLogAsError("failed to clean otg", cleanResult, cleanMessage);
        return false;
    }
    return true;
}

bool OtgManager::stopAndCleanOtg() const {
    std::lock_guard lock(otgMutex_);
    return stopAndCleanOtgLocked();
}

bool OtgManager::parkOtgOnBusy() const {
    std::lock_guard lock(otgMutex_);
    return parkOtgOnBusyLocked();
}

// Unlocked: caller must already hold otgMutex_.
bool OtgManager::parkOtgOnBusyLocked() const {
    // Bind the shared empty-LUN gadget instead of destroying the MDD one. smc_otg_start.sh clears the
    // MDD LUNs when it leaves them, so the kernel releases the image exactly as --clean did, but every
    // gadget stays configured — which is what lets resume just re-bind (smc_otg_setup.sh runs once, at
    // daemon start, and there is no runtime path that recreates a destroyed gadget).
    const auto result = execCommand("sudo /usr/lib/smc-linux/scripts/smc_otg_start.sh busy");
    if (result.exitCode == Utils::ErrorCode::TRUE) {
        alwaysLogAsInfo("OTG parked on the idle gadget (backing image/partition freed)", 0, {});
        return true;
    }
    // FileNotFound = the gadget is gone, which is what `smc-linux terminate` leaves behind. Nothing is
    // exposed to the host in that state, so treat it as parked instead of reporting a teardown failure.
    if (result.exitCode == Utils::ErrorCode::FileNotFound) {
        alwaysLogAsDebug("OTG gadgets already torn down, nothing to park", 0, {});
        return true;
    }
    alwaysLogAsError("failed to park OTG on the idle gadget", (int)result.exitCode, result.output);
    return false;
}

bool OtgManager::configAndStartMddOtg() const {
    bool started = false;
    {
        std::lock_guard lock(otgMutex_);
        if (!isMddBindOpenLocked()) {
            return false; // FD-8274 (NF-1b): before Init allows it, even when ops-mdd reads as bound already; or stopping
        }
        if (mddOtgPauseDepth_ > 0) {
            return false; // a write/flash holds MDD OTG paused; resume restarts it on scope exit
        }
        if (OtgUtils::getCurrentOtg() == OtgDevice::MetaDefenderDrive &&
            OtgUtils::getSelectedGadgetName() == OtgUtils::OTG_GADGET_MDD) {
            return true; // getCurrentOtg alone can't tell ops-mdd from ops-mdd-ncm (same image)
        }
        if (!SystemInfo::getInstance().canStartMddOtg()) {
            return false;
        }
        // No stop/clean first: smc_otg_start.sh already unbinds whatever is bound and re-points the
        // MDD LUN, and cleaning would destroy the very gadget the next line has to bind.
        started = execCommand("sudo /usr/lib/smc-linux/scripts/smc_start_otg_if.sh").exitCode == Utils::ErrorCode::TRUE;
    }
    if (started) {
        alwaysLogAsInfo("MDD OTG started", 0, {});
    } else {
        alwaysLogAsError("failed to start MDD OTG", 0, {});
    }
    SystemInfo::getInstance().updateReadyToScan();
    return started;
}

bool OtgManager::switchMddOtgToNcm() const {
    // A new boot leg: forget the previous verdict. Cleared even if the switch below fails (no watch
    // armed then, so the session must keep waiting rather than tear down).
    mddOsShutDown_.store(false);
    bool switched = false;
    {
        std::lock_guard lock(otgMutex_);
        if (!isMddBindOpenLocked()) {
            return false; // FD-8274 (NF-1b): Init has not allowed MDD OTG yet, or smc-be is stopping
        }
        if (mddOtgPauseDepth_ > 0) {
            return false; // a write/flash holds MDD OTG paused; its resume restarts mass-storage
        }
        if (RemoteControl::IsLocked()) {
            // FD-5893: locked from Central Management -- a PC booting MDD does not get it back. Its boot is over
            // as far as the session is concerned, which then retires it and clears the Boot claim.
            mddOsShutDown_.store(true);
            return false;
        }
        // FD-7575: the initrd waits for the block device to VANISH, and smc_otg_start.sh short-circuits
        // when the target gadget is already bound — park first so the host really sees the disconnect.
        if (OtgUtils::getSelectedGadgetName() == OtgUtils::OTG_GADGET_MDD_NCM &&
            !parkOtgOnBusyLocked()) {
            // Still bound to the target: the bind below would exit "already active" and report a
            // success the host never saw, leaving the initrd to time out on its disconnect wait.
            return false;
        }
        // smc_otg_start.sh binds the pre-configured ops-mdd-ncm gadget (mass storage + NCM),
        // re-enumerating the host with a USB-ethernet function.
        switched = execCommand("sudo /usr/lib/smc-linux/scripts/smc_otg_start.sh mdd-ncm").exitCode ==
                   Utils::ErrorCode::TRUE;
    }
    if (switched) {
        alwaysLogAsInfo("MDD OTG switched to NCM (mdd-ncm)", 0, {});
        // Only now is there a usb-net link to probe; the watch reverts the gadget when the OS goes.
        startMddOsWatch();
    } else {
        alwaysLogAsError("failed to switch MDD OTG to NCM", 0, {});
    }
    SystemInfo::getInstance().updateReadyToScan();
    return switched;
}

bool OtgManager::isMddOtgRunning() const {
    std::lock_guard lock(otgMutex_);
    return OtgUtils::getCurrentOtg() == OtgDevice::MetaDefenderDrive;
}

// MDD image is held (lun.0/file == MDD) even if the UDC is unbound — use this, not isMddOtgRunning(),
// to decide whether the image must be freed before SMC writes.
bool OtgManager::reassertMddLun() const {
    {
        std::lock_guard lock(otgMutex_);
        if (mddOtgPauseDepth_ > 0) {
            return true; // a write holds the image; resume re-binds ops-mdd with the LUN set
        }
        const auto selected = OtgUtils::getSelectedGadgetName();
        if (selected != OtgUtils::OTG_GADGET_MDD && selected != OtgUtils::OTG_GADGET_MDD_NCM) {
            return true; // not the MDD gadget: nothing of ours to re-assert
        }
        // Configured (lun.0/file), not running: a cable removal unbinds the UDC on the Librem 5 but
        // leaves the image held, and that is fine — only an emptied LUN needs action.
        if (OtgUtils::getConfiguredOtg() == OtgDevice::MetaDefenderDrive) {
            return true;
        }
    }
    alwaysLogAsWarn("MDD gadget selected but its LUN holds no medium (host eject?), re-asserting the image (FD-7760)", 0, {});
    // smc_otg_start.sh re-points the LUN in place on a bound gadget (FD-7760), or rebinds when unbound.
    return configAndStartMddOtg();
}

bool OtgManager::isMddOtgConfigured() const {
    std::lock_guard lock(otgMutex_);
    return OtgUtils::getConfiguredOtg() == OtgDevice::MetaDefenderDrive;
}

bool OtgManager::isMddOtgPaused() const {
    std::lock_guard lock(otgMutex_);
    return mddOtgPauseDepth_ > 0;
}

bool OtgManager::isMddOtgPausedForWrite() const {
    std::lock_guard lock(otgMutex_);
    return mddOtgPauseDepth_ > hostCutOffDepth_;
}

bool OtgManager::isHostCutOff() const {
    std::lock_guard lock(otgMutex_);
    return hostCutOffDepth_ > 0;
}

bool OtgManager::cutOffHost() const {
    pauseMddOtg(); // read as a write until countHostCutOff(), so nothing else writes meanwhile
    // Cut off once no MDD gadget shows the image: parked, or another function (security storage) is bound.
    if (isMddOtgRunning()) {
        alwaysLogAsWarn("MDD OTG: the Drive could not be taken from the computer on the cable", 0, {});
        return false;
    }
    alwaysLogAsInfo("MDD OTG: the computer on the cable is cut off for an action the operator confirmed", 0, {});
    return true;
}

void OtgManager::countHostCutOff() const {
    std::lock_guard lock(otgMutex_);
    ++hostCutOffDepth_;
}

void OtgManager::restoreHost(bool isCounted, bool withNcm) const {
    if (isCounted) {
        std::lock_guard lock(otgMutex_);
        if (hostCutOffDepth_ > 0) {
            --hostCutOffDepth_;
        }
    }
    if (!withNcm) {
        resumeMddOtg();
        return;
    }
    bool fullyResumed = false;
    {
        std::lock_guard lock(otgMutex_);
        fullyResumed = mddOtgPauseDepth_ > 0 && --mddOtgPauseDepth_ == 0;
    }
    // From the park, so the initrd sees one disconnect. A failed switch gives the Drive back as resume does.
    if (fullyResumed && !switchMddOtgToNcm()) {
        configAndStartMddOtg();
    }
}

bool OtgManager::isMddBindOpenLocked() const {
    return mddBindAllowed_ && !Utils::shutdownStarted;
}

void OtgManager::allowMddBind() const {
    std::lock_guard lock(otgMutex_);
    // FD-8274 (r4449475703): a stop that landed after Init's last check (during initMddState) opens nothing.
    if (Utils::shutdownStarted) {
        alwaysLogAsInfo("MDD OTG not allowed: smc-be is stopping", 0, {});
        return;
    }
    if (!mddBindAllowed_) {
        mddBindAllowed_ = true;
        alwaysLogAsInfo("MDD OTG allowed: Init is past its image check and its startup writes", 0, {});
    }
}

void OtgManager::denyMddBind() const {
    std::lock_guard lock(otgMutex_);
    if (mddBindAllowed_) {
        mddBindAllowed_ = false;
        alwaysLogAsInfo("MDD OTG held back until this Init is past its image check and its startup writes", 0, {});
    }
}

OtgManager::InitScope::InitScope() :
        lock_(getInstance().initMutex_, std::defer_lock) {
    // In steps, so a stop is noticed: the Init being waited for can take minutes (a re-flash).
    bool logged = false;
    while (!lock_.try_lock_for(std::chrono::milliseconds(200))) {
        if (Utils::shutdownStarted) {
            alwaysLogAsInfo("Init: smc-be is stopping; this Init does not run", 0, {});
            return;
        }
        if (!logged) {
            alwaysLogAsInfo("Init: another Init is still running; this one waits for it to end", 0, {});
            logged = true;
        }
    }
    // FD-8274 (r4449475719): the loop looks only while another Init holds the lock. A stop that began before this took
    // it -- before this Init was asked for, or while it waited and the one ahead let go -- is seen here: the lock is
    // let go again and this Init does not run.
    if (Utils::shutdownStarted) {
        lock_.unlock();
        alwaysLogAsInfo("Init: smc-be is stopping; this Init does not run", 0, {});
        return;
    }
    getInstance().denyMddBind();
}

void OtgManager::InitScope::allowMddBind() const {
    if (ok()) {
        getInstance().allowMddBind();
    }
}

bool OtgManager::isMddBindAllowed() const {
    std::lock_guard lock(otgMutex_);
    return isMddBindOpenLocked();
}

void OtgManager::pauseMddOtg() const {
    bool becamePaused = false;
    // Outside otgMutex_ (the watch thread needs that lock to revert, so joining under it would
    // deadlock): parking leaves no NCM link to probe, so the watch would
    // otherwise read "the image OS is gone" and re-bind the gadget under the write.
    stopMddOsWatch();
    {
        std::lock_guard lock(otgMutex_);
        if (mddOtgPauseDepth_++ == 0) {
            // Only park what we are actually holding: parking a security-storage gadget here would
            // drop the LUN the host is using. Resume restarts unconditionally, so this is not
            // captured for later.
            if (OtgUtils::getConfiguredOtg() == OtgDevice::MetaDefenderDrive) {
                parkOtgOnBusyLocked();
            }
            becamePaused = true;
        }
    }
    // Outside the lock (updateReadyToScan re-locks via isMddOtgRunning): the image is now being
    // modified (isMddOtgPaused() true) → re-render so the UI shows "being updated" and skips the
    // device probes (the MDD gadget does not hold the image while parked).
    if (becamePaused) {
        SystemInfo::getInstance().updateReadyToScan();
    }
}

void OtgManager::resumeMddOtg() const {
    bool fullyResumed = false;
    {
        std::lock_guard lock(otgMutex_);
        if (mddOtgPauseDepth_ > 0 && --mddOtgPauseDepth_ == 0) {
            fullyResumed = true;
        }
    }
    // Restart unconditionally rather than only when we parked it ourselves: a failed MDD update
    // leaves OTG parked before the pause even starts, so "did we park it" would keep it down for
    // good (there is no periodic re-arm). configAndStartMddOtg() is the gate — it declines while a
    // pause is in flight, when ops-mdd is already bound, and on canStartMddOtg() (SD/SS/SPP).
    // FD-8274 (NF-1b): before Init allows MDD OTG it stays parked by design; Init binds it.
    if (fullyResumed && !configAndStartMddOtg() && isMddBindAllowed()) {
        alwaysLogAsWarn("resumeMddOtg: MDD OTG not restarted after the image write, the drive stays parked until the next OTG event", 0, {});
    }
    // Write done (pause depth back to 0) → recompute readiness (reflects the real OTG state, restarted
    // or not). This is what unsticks the "being updated" screen after an update/write finishes.
    if (fullyResumed) {
        SystemInfo::getInstance().updateReadyToScan();
    }
}

bool OtgManager::switchOtgFunction(OtgFunction function) const {
    // Whatever we switch to, the NCM link is gone, so retire the OS watch. Not under otgMutex_: the
    // watch needs that lock to revert, and every target below re-enters OtgManager anyway.
    stopMddOsWatch();
    // No park in between: smc_otg_start.sh already unbinds every gadget and clears the MDD LUNs before
    // binding its target, so each branch releases the outgoing function itself. Parking here would only
    // cost the host an extra enumerate cycle (MDD -> busy -> target instead of MDD -> target).
    switch (function) {
    case OtgFunction::None:
        // FD-5893: a lock takes the image from an MDD already running on the host. With the watch gone no
        // verdict would come, so it is given here: the session retires that boot and clears its Boot claim.
        if (RemoteControl::IsLocked()) {
            mddOsShutDown_.store(true);
        }
        return parkOtgOnBusy(); // parking IS the destination here
    case OtgFunction::Mdd:
        return configAndStartMddOtg();
    case OtgFunction::SecureStorage:
        return SecurityStorage::StartSecurityStorage();
    case OtgFunction::SecureStorageConfig:
        return SecurityStorage::StartSyncCertificate();
    }
    alwaysLogAsError("switchOtgFunction: unknown OTG function", static_cast<int>(function), {});
    return false;
}

// these functions are used for security storage
bool OtgManager::configSecurityStorageOtg() const {
    std::lock_guard lock(otgMutex_);
    // Park (not clean) before the fsck/umount pass: it frees whatever was exposed and, unlike --clean,
    // leaves every gadget configured so the caller can bind the SS LUN it wants next.
    if (!parkOtgOnBusyLocked()) {
        alwaysLogAsError("failed to park OTG before security storage init", 0, {});
        return false;
    }
    alwaysLogAsDebug("starting security_storage_init.sh", 0, {});
    auto [initResult, message] = Utils::CallScript(OtgUtils::pathToScripts + "/security_storage_init.sh", {});
    if (initResult != 0) {
        alwaysLogAsError("failed init security storage", 0, (json11::Json::object { { "init otg result", initResult }, { "initResult error", message } }));
        return false;
    }
    return true;
}

bool OtgManager::switchSecurityStorageOtg(OtgDevice otg) const {
    std::lock_guard lock(otgMutex_);
    // FD-5893: locked from Central Management. The one place a storage or config gadget is bound, so whatever
    // passed its own check before the lock landed is still refused here.
    if (RemoteControl::IsLocked()) {
        alwaysLogAsInfo("locked by Central Management: storage not shown to the host", 0,
                        (json11::Json::object{ {"device", OtgUtils::GetOtgName(otg)} }));
        return false;
    }
    // configSecurityStorageOtg() parks on ops-busy before running the init pass, so the selected
    // gadget marks SS as initialised: either still parked, or already on one of the SS LUNs. One read,
    // reused below — each call shells out to a sudo script.
    const std::string selected = OtgUtils::getSelectedGadgetName();
    if (selected != OtgUtils::OTG_GADGET_BUSY && !OtgUtils::isSecurityStorageGadget(selected)) {
        alwaysLogAsError("OTG hasn't been configured for security storage", 0,
                         (json11::Json::object{ {"selectedGadget", selected} }));
        return false;
    }
    const std::string gadget(OtgUtils::securityStorageGadget(otg));
    if (gadget.empty()) {
        alwaysLogAsError("no security storage gadget for this device", 0,
                         (json11::Json::object{ {"device", OtgUtils::GetOtgName(otg)} }));
        return false;
    }
    if (selected == gadget) {
        return true; // already on it
    }
    // Bind the pre-configured gadget rather than rewriting a LUN in place: smc_otg_start.sh keeps the
    // $OPS_UMS symlink in step with the UDC, which is what getSelectedGadgetName() — and therefore
    // every park/switch decision — reads.
    const bool bound =
        execCommand("sudo /usr/lib/smc-linux/scripts/smc_otg_start.sh " + gadget).exitCode ==
        Utils::ErrorCode::TRUE;
    if (!bound) {
        alwaysLogAsError("failed to switch security storage OTG", 0,
                         (json11::Json::object{ {"device", OtgUtils::GetOtgName(otg)},
                                                {"gadget", gadget} }));
        return false;
    }
    alwaysLogAsDebug(simple_format("security storage OTG switched to % (%)",
                                  OtgUtils::GetOtgName(otg), gadget), 0, {});
    return true;
}
