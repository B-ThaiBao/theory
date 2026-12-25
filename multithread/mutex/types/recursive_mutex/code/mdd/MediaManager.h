#pragma once

// clang-format off
// BlockPath.h depends on split() from StringUtils.h — order is load-bearing
#include "../xplat/utils/FilesystemUtils.h"
#include "../xplat/utils/Logging.h"
#include "../xplat/utils/OsUtils.h"
#include "../xplat/utils/StringUtils.h"
#include "../xplat/utils/atomic_container.h"
#include "../xplat/utils/json11help.h"
#include "../xplat/utils/string_cast.h"
#include "../xplat/client/infection/BlockPath.h"
// clang-format on

#include "Utils.h"

#include <wait.h>
#include <boost/asio/post.hpp>
#include <boost/asio/thread_pool.hpp>
#include <cassert>
#include <chrono>
#include <filesystem>
#include <functional>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

#include "DeviceLayout.h"
#include "MountOutcome.h"
#include "WaitingResponse.h"
#include "media.h"
#include "volume.h"
using namespace std::chrono;

class MediaManager {
public:
    using MediaDictionary = std::unordered_map<std::string, std::string>;

private:
    //MediaManager() = default;
    MediaManager() {
        _crowd_strike_done = false;
    }
    MediaManager(const MediaManager &) = delete;
    MediaManager &operator=(const MediaManager &) = delete;
    MediaManager(MediaManager &&) = delete;
    MediaManager &operator=(MediaManager &&) = delete;

    void UpdateAddVolumeNoLocking(Volume);
    void SortVolumesByHierarchy();

    MediaDictionary _combineBitlockerKeys;
    MediaDictionary _observedUuidMntPnts; // lsblk's, see WithListedMounts
    MediaDictionary _nonStandardUuidMntPnts; // filevault, zfs and transfer targets: mounts lsblk does not show
    mutable std::mutex _uuidMntPntsMutex;
    bool _mountAsRw = false;
    // Tracks devnodes currently mounted with show_sys_files (ntfs-3g option).
    // /proc/mounts does NOT expose show_sys_files (kernel sees generic fuseblk),
    // so we track this in-process. Used by forensic collection (skip guard) and
    // scan start (cleanup remount). Protected by _showSysFilesMutex because
    // multiple EvaluateForensicSelection background threads can call
    // RemountNtfsDevnodeShowSysFiles concurrently.
    std::unordered_set<std::string> _showSysFilesDevNodes;
    mutable std::mutex _showSysFilesMutex;
    json11::Json::object _zpoolInfo;
    /* FD-3326 CrowdStrike */
    json11::Json::array _crowd_strike_paths;
    mutable std::mutex _crowd_strike_mutex;
    std::atomic_bool _crowd_strike_done;
    bool is_disk_already_sorted = false;
    // USB volumes attached when MDD started, see InitBootUsbSnapshot
    std::unordered_set<std::string> _bootUsbKeys;
    bool _bootUsbSnapshotTaken = false;
    mutable std::mutex _bootUsbMutex;
    /* FD-8909: held while a volume is unmounted and mounted again, and while the volume list is
     * rebuilt from the block devices. Unmounting a BitLocker volume removes its /dev/mapper device;
     * the hotplug listener then rebuilt the list in the middle of the remount, took the volume for a
     * new one and decrypted it under the next DiskN, and the remount found its device taken. */
    std::recursive_mutex _topologyMutex;
    static std::string BootUsbKey(const Volume &vol);
    bool IsBootUsbKey(const Volume &vol) const; // this volume itself was recorded

public:
    static MediaManager &I() {
        static MediaManager singleton;
        return singleton;
    }
    ~MediaManager() = default;
    void CleanUp() {
        for (auto &vol : _volumes.lock()) {
            vol.Unmount();
        }
        _volumes.unlock();
    }

    // Returns devnodes currently tracked as mounted with show_sys_files and
    // clears the set. Called at scan start to remount them to plain read-only.
    std::unordered_set<std::string> TakeShowSysFilesDevNodes() {
        std::lock_guard<std::mutex> lg(_showSysFilesMutex);
        return std::move(_showSysFilesDevNodes);
    }

    // FD-8543: the mount command for a volume's clear-text filesystem. `options` are the
    // caller's (ro, or ro,show_sys_files); the source adds what its own device needs,
    // such as loop,sizelimit=N for a dislocker image.
    static std::string NtfsMountCommand(const Volume::ClearTextSource &source, const std::string &options, const std::string &mountPoint) {
        auto allOptions = source.mountOptions.empty() ? options : options + "," + source.mountOptions;
        return simple_format("mount -o % % % 2>&1", allOptions, source.device, mountPoint);
    }

    // Remount every volume a forensic collection left mounted with show_sys_files back
    // to plain read-only, so a scan does not walk NTFS metafiles ($MFT, $AttrDef, $Boot,
    // $LogFile, ...) and the custom-scan picker does not list them. Safe at scan start:
    // the last forensic mount cycle is minutes behind, so a FUSE daemon such as
    // dislocker is idle. Clears the tracking set.
    void RemountShowSysFilesVolumesPlainRo(const std::string &context) {
        for (const auto &devNode : TakeShowSysFilesDevNodes()) {
            auto vol = GetVolumeByDev(devNode);
            if (vol.IsEmpty())
                continue;
            auto mountPoint = vol.GetMountPoint();
            if (mountPoint.empty())
                continue;
            if (mountPoint.back() == '/')
                mountPoint.pop_back();
            auto source = vol.GetClearTextSource();
            alwaysLogAsInfo(context + ": remounting show_sys_files volume to plain ro",
                    0,
                    (json11::Json::object{ { "devNode", devNode }, { "source", source.device }, { "mountPoint", mountPoint } }));
            if (Utils::UnMount(mountPoint)) {
                std::string out;
                Utils::SimpleSpawn(NtfsMountCommand(source, "ro", mountPoint), out);
            }
        }
    }

    bool MountDrive(Volume volume, bool readonly = true);
    void UpdateAddVolume(Volume volume);
    void ProcessVolume(Volume volume);
    void UpdateUuidMntPnts(std::string uuid, std::string mpoint);
    void UpdateObservedUuidMntPnts(const MediaDictionary &listed);
    // UUID -> mount point of every volume seen mounted; a mount lsblk does not show wins for its UUID
    MediaDictionary UuidMntPnts() const;
    static MediaDictionary MergeUuidMntPnts(const MediaDictionary &observed, const MediaDictionary &nonStandard);
    /* FD-8212: the known mounts once lsblk listed `listed`. A listed UUID takes the mount point it has
       now -- a volume mounted again as another /media/DiskN (a stick replugged, BitLocker unlocked
       again) is there, not at its first one. An unlisted UUID keeps its last mount point, by which a
       report still resolves the saved paths of a volume since unplugged. */
    static MediaDictionary WithListedMounts(MediaDictionary known, const MediaDictionary &listed);

    /* FD-8212: the volume a scan path's UUID (a key of UuidMntPnts) names. A BitLocker volume is keyed
       there by the UUID of its unlocked filesystem, but its Volume carries the partition's, so it is
       found by where that UUID is mounted; else by HWID (e.g. a volume that is attached but locked). */
    Volume GetVolumeForUuid(const std::string &uuid);

    template <typename VolumeT>
    static std::optional<VolumeT> FindVolumeForUuid(const std::vector<VolumeT> &volumes, const MediaDictionary &uuidMntPnts, const std::string &uuid) {
        if (uuid.empty()) {
            return std::nullopt;
        }
        if (const auto it = uuidMntPnts.find(uuid); it != uuidMntPnts.end()) {
            const auto mount = Filesystem::EnsurePathEnding(it->second);
            for (const auto &volume : volumes) {
                if (volume.GetMountPoint() == mount) {
                    return volume;
                }
            }
        }
        for (const auto &volume : volumes) {
            if (volume.GetHwid() == uuid) {
                return volume;
            }
        }
        return std::nullopt;
    }

    bool RemountVolumesOfSelectedPaths(std::list<std::string> paths, std::string &err, bool isReadOnly = true) {
        auto mounts = GetMountedMedia();
        for (const auto &mnt : mounts) {
            auto disk = mnt.string_value();
            for (const auto &ele : paths) {
                auto path = Filesystem::EnsurePathEnding(ele); // Ensure path is ended with "/"
                if (path.find(disk) == 0) {
                    RemountVolumeByMountPoint(mnt.string_value(), err, isReadOnly);
                    break;
                }
            }
        }
        if (!err.empty()) {
            return false;
        }
        return true;
    }

    void RemountVolumeByMountPoint(std::string mountpoint, std::string &err, bool isReadOnly) {
        std::lock_guard<std::recursive_mutex> remounting(_topologyMutex); // FD-8909
        const auto wantedMount = Filesystem::EnsurePathEnding(mountpoint);
        auto vol = GetVolumeByMount(wantedMount);
        if (isReadOnly) {
            if (!vol.IsReadWriteMode())
                return;
        } else {
            if (vol.IsReadWriteMode())
                return;
        }
        json11::Json::object tmp{ { "isReadOnly", isReadOnly }, { "_mountAsRw", MediaManager::I().GetMountRwFlag() } };
        alwaysLogAsInfo("RemountVolumeByMountPoint", 0, tmp);
        Unmount(vol);
        vol = GetVolumeByDev(vol.GetDevNode());
        if (vol._mediaType == mediaEnum::InTheClear) {
            MountDrive(vol, isReadOnly);
        } else {
            DecryptAndMount(vol);
        }
        vol = GetVolumeByDev(vol.GetDevNode());
        UpdateAddVolume(vol);
        // FD-8909: a BitLocker volume that is not decrypted again, or not where it was, or not
        // writable when asked to be, is not a remounted volume, even when no mount helper failed.
        const auto mountedAt = vol.GetMountPoint().empty() ? std::string{} : Filesystem::EnsurePathEnding(vol.GetMountPoint());
        auto problem = MountOutcome::RemountProblem(wantedMount, !isReadOnly, mountedAt, !mountedAt.empty() && vol.IsReadWriteMode(),
                vol.GetMountFailureMessage(), vol.GetDecryptFailureMessage());
        if (!problem.empty())
            err = problem;
    }

    // return error message and mount point
    std::pair<std::string, std::string> RemountNtfsDevnodeShowSysFiles(std::string devnode) {
        auto vol = GetVolumeByDev(devnode);
        if (vol.IsEmpty()) {
            alwaysLogAsInfo("devnode not found", 0, devnode);
            return std::make_pair("devnode not found", "");
        }

        auto fstype = vol.GetFsTypeInfo();
        std::transform(fstype.begin(), fstype.end(), fstype.begin(), ::tolower);
        if (fstype != "ntfs" && fstype != "bitlocker") {
            alwaysLogAsInfo("volume not ntfs or bitLocker", 0, fstype);
            return std::make_pair("volume not ntfs or bitLocker", "");
        }

        if (vol._driveState != Volume::driveState::in_clear) {
            alwaysLogAsInfo("volume is encrypted", 0, vol.GetVolumeInfo());
            DecryptAndMount(vol);
            vol = GetVolumeByDev(vol.GetDevNode());
            if (!vol.GetDecryptFailureMessage().empty()) {
                alwaysLogAsInfo("decrypt failed", 0, vol.GetDecryptFailureMessage());
                return std::make_pair("decrypt failed", "");
            }
            // FD-8909: a mounted volume can carry the mount helper's notes (ntfs-3g mounting a
            // hibernated volume read-only); only a missing mount point means it did not mount.
            if (vol.GetMountPoint().empty()) {
                alwaysLogAsInfo("decrypt and mount failed", 0, vol.GetVolumeInfo());
                return std::make_pair("decrypt and mount failed", "");
            }
        }

        // FD-8543: mount from the device the volume was actually decrypted to - the
        // dislocker image of a clear-key volume, /dev/mapper for cryptsetup, the devnode
        // for plain NTFS - and track the volume by its devnode so the plain-ro remount
        // at scan start finds it again.
        auto devNode = vol.GetDevNode();
        auto source = vol.GetClearTextSource();
        auto mountPoint = vol.GetMountPoint();
        if (mountPoint.empty()) {
            alwaysLogAsInfo("failed to remount volume", 0, vol.GetVolumeInfo());
            return std::make_pair("failed to remount volume", "");
        }
        if (mountPoint.back() == '/') {
            mountPoint.pop_back();
        }

        // NOTE: /proc/mounts does NOT expose show_sys_files for ntfs-3g mounts —
        // the kernel sees generic "fuseblk" options only. Track the state in-process.
        // If already mounted with show_sys_files, skip the unmount/remount cycle.
        // Repeated unmount+remount of FUSE-backed devices (e.g. dislocker for
        // BitLocker volumes) can corrupt the FUSE daemon state, causing EIO on
        // all subsequent reads (observed: Collection 3 = 0 bytes after 2 cycles).
        {
            std::lock_guard<std::mutex> lg(_showSysFilesMutex);
            if (_showSysFilesDevNodes.count(devNode)) {
                alwaysLogAsInfo("source already mounted with show_sys_files, skipping remount",
                        0, (json11::Json::object{ { "mountPoint", mountPoint }, { "devNode", devNode } }));
                return std::make_pair("", mountPoint);
            }
        }

        alwaysLogAsInfo("remount ntfs volume", 0, (json11::Json::object{ { "mountPoint", mountPoint }, { "devNode", devNode }, { "source", source.device } }));

        if (!Utils::UnMount(mountPoint)) {
            alwaysLogAsInfo("failed to unmount volume", 0, mountPoint);
            return std::make_pair("failed to unmount volume", "");
        }

        auto cmd = NtfsMountCommand(source, "ro,show_sys_files", mountPoint);
        std::string mountFailureMessage;
        auto error = Utils::SimpleSpawn(cmd, mountFailureMessage);

        vol.SetMountFailureMessage(mountFailureMessage);
        if (error != 0) {
            alwaysLogAsError("failed to mount volume with show_sys_files", 0, mountPoint);
            vol.SetMountPoint("");
            vol._driveState = Volume::driveState::failed;
        } else {
            std::lock_guard<std::mutex> lg(_showSysFilesMutex);
            _showSysFilesDevNodes.insert(devNode);
        }
        UpdateAddVolume(vol);
        alwaysLogAsInfo("mounted volume with show_sys_files", 0, (json11::Json::object{ { "cmd", cmd }, { "error", error }, { "mountPoint", mountPoint }, { "devNode", devNode } }));
        return std::make_pair("", vol.GetMountPoint());
    }

    bool ValidateMountAsWritable(std::string disk, std::string &err) {
        std::lock_guard<std::recursive_mutex> remounting(_topologyMutex); // FD-8909
        auto previousState = GetMountRwFlag();
        auto vol = GetVolumeByMount(Filesystem::EnsurePathEnding(disk));
        if (vol.IsReadWriteMode())
            return true; // already mount as rw

        // Umount and mount as rw to validate
        { /* FD-2405 add log for debug */
            auto cmd = simple_format(R"END(cat /proc/mounts | grep '%\|%')END", disk, vol.GetDevNode());
            std::string output;
            auto ret = Utils::SimpleSpawn(cmd, output);
            if (ret == 0) {
                alwaysLogAsInfo(simple_format("before umount, cmd: %", cmd), 0, output);
            } else {
                alwaysLogAsError(simple_format("before umount, cmd: % failed: %", cmd, ret), 0, output);
            }
        }
        alwaysLogAsInfo("starting un-mount", 0, disk);
        Unmount(vol);
        { /* FD-2405 add log for debug */
            auto cmd = simple_format(R"END(cat /proc/mounts | grep '%\|%')END", disk, vol.GetDevNode());
            std::string output;
            auto ret = Utils::SimpleSpawn(cmd, output);
            if (ret == 0) {
                alwaysLogAsInfo(simple_format("after umount, cmd: %", cmd), 0, output);
            } else {
                alwaysLogAsError(simple_format("after umount, cmd: % failed: %", cmd, ret), 0, output);
            }
        }
        vol = GetVolumeByDev(vol.GetDevNode());
        SetMountRwFlag(true);
        if (vol._mediaType == mediaEnum::InTheClear) {
            alwaysLogAsInfo("mount volume rw", 0, {}); /* FD-2405 add log for debug */
            MountDrive(vol, false);
        } else {
            alwaysLogAsInfo("DecryptAndMount", 0, {}); /* FD-2405 add log for debug */
            DecryptAndMount(vol);
        }
        vol = GetVolumeByDev(vol.GetDevNode());
        { /* FD-2405 add log for debug */
            auto cmd = simple_format(R"END(cat /proc/mounts | grep '%\|%')END", disk, vol.GetDevNode());
            std::string output;
            auto ret = Utils::SimpleSpawn(cmd, output);
            if (ret == 0) {
                alwaysLogAsInfo(simple_format("after re-mount, cmd: %", cmd), 0, output);
            } else {
                alwaysLogAsError(simple_format("after re-mount, cmd: % failed: %", cmd, ret), 0, output);
            }
        }
        err = vol.GetMountFailureMessage();
        //UpdateAddVolume(vol);

        // Mount command will retry to mount read-only in case of cannot mount rw, check if it succeeds.
        if (vol.IsReadWriteMode() || vol.GetMountPoint().empty()) {
            alwaysLogAsInfo("rollback ro", 0, {}); /* FD-2405 add log for debug */
            // Remount as read only
            Unmount(vol);
            vol = GetVolumeByDev(vol.GetDevNode());
            SetMountRwFlag(false);
            if (vol._mediaType == mediaEnum::InTheClear) {
                MountDrive(vol, true);
            } else {
                DecryptAndMount(vol);
            }
            vol = GetVolumeByDev(vol.GetDevNode());
            //UpdateAddVolume(vol);
        }
        SetMountRwFlag(previousState);
        if (!err.empty()) {
            return false;
        }
        return true;
    }

    // File processing
    static std::string ReadFile(std::string filePath, std::ios::openmode mode = std::ios::binary);
    static std::string ReadFile(std::string filePath, size_t size, std::ios::openmode mode = std::ios::binary);
    static bool IsUtf8Bom(std::string utf8Str);
    static std::u16string MakeUtf16FromBuffer(std::string buff);
    static std::string EatUtfBom(std::string utf8Str);

    json11::Json::object GetBlockInfoDirect() {
        using namespace std;
        using namespace json11;

        Json::object blockInfo;
        string output;
        string cmd = "lsblk -OJ";
        auto error = Utils::SimpleSpawn(cmd, output);

        if (error == 0) {
            std::string parse_error;
            blockInfo = Json::parse(output, parse_error).object_items();

            if (!parse_error.empty()) {
                alwaysLogAsError(parse_error, error, output);
                blockInfo.clear();
            }
        }

        //logInfoOrError(cmd, error, blockInfo);

        return blockInfo;
    }

    json11::Json::object GetBlockInfo() {
        using namespace std::chrono;
        using namespace json11;

        std::function<bool(Json)> areBlockChildrenUpdated;
        areBlockChildrenUpdated = [&areBlockChildrenUpdated](Json dev) {
            for (auto part : dev["children"].array_items()) {
                if (part["group"] == "root") // All storage block devices must belong to "disk" group
                    return false;

                if (!areBlockChildrenUpdated(part))
                    return false;
            }

            return true;
        };

        auto hangCheckPoint = system_clock::now() + 3s;
        while (true) {
            auto blockInfo = GetBlockInfoDirect();
            bool failed = false;
            auto devs = blockInfo["blockdevices"].array_items();

            for (auto dev : devs) {
                failed = (dev["group"] == "root") || (!areBlockChildrenUpdated(dev));
                if (failed)
                    break;
            }

            if (!failed)
                return blockInfo;

            std::this_thread::sleep_for(200ms);
            if (hangCheckPoint < system_clock::now()) {
                alwaysLogAsError("Failed to query BlkInfo. The system is hanging...", 0, nullptr);
                hangCheckPoint = system_clock::time_point::max(); // Log message once
            }
        };

        // Intentionally will never return here
    }

    std::string GetSystemDevice() // returns empty on error or something like 'sdb'
    {
        using namespace std;

        static string output_root_drive;
        if (!output_root_drive.empty())
            return trim(output_root_drive);
        string cmd = mdd::DeviceLayout::Scripts("find_root_drive.sh");
        auto error = Utils::SimpleSpawn(cmd, output_root_drive);
        logInfoOrError(cmd, error, output_root_drive);
        return (error == 0 ? trim(output_root_drive) : "");
    }

    std::string GetDeviceTotalSpace(std::string name) {
        using namespace std;

        string output;
        auto cmd = simple_format(R"(lsblk -l | awk '$1~/^%$/ {print $4}')", name);
        auto error = Utils::SimpleSpawn(cmd, output);
        output = trim(output);
        if (0 != error) {
            alwaysLogAsError(simple_format("Failed: {%}, output={%}", cmd, output), error, {});
            output = "";
        } else {
            logMessage(simple_format("Succeeded: {%}", cmd));
        }

        return output;
    }

    std::string GetDeviceUsedSpace(std::string name) {
        using namespace std;

        string output;
        auto cmd = simple_format(R"(df -h | sed 1d | awk '$1~/^\/dev\/%$/ {print $4}')", name);
        auto error = Utils::SimpleSpawn(cmd, output);
        output = trim(output);
        if (0 != error) {
            alwaysLogAsError(simple_format("Failed: {%}, output={%}", cmd, output), error, {});
            output = "";
        } else {
            logMessage(simple_format("Succeeded: {%}", cmd));
        }

        return output;
    }

    std::string GetPartitionTotalSpace(std::string name) {
        using namespace std;

        string output;
        auto cmd = simple_format(R"(df -h | sed 1d | awk '$1~/^\/dev\/%$/ {print $2}')", name);
        auto error = Utils::SimpleSpawn(cmd, output);
        output = trim(output);
        if (0 != error) {
            alwaysLogAsError(simple_format("Failed: {%}, output={%}", cmd, output), error, {});
            output = "";
        } else {
            logMessage(simple_format("Succeeded: {%}", cmd));
        }

        return output;
    }

    bool IsDevMounted(std::string dev);
    std::map<std::string, std::string> GetDevMounts(json11::Json blockInfo);
    std::map<std::string, std::string> GetDevMounts();
    void RemoveDanglingVolumes();
#ifdef _MDD_
    void RemoveDanglingVolumes(const json11::Json::object &blockInfo);
    void RemoveVolumesWithoutDevice(const std::set<std::string> &presentPaths);
#endif
    // Every block device path in an `lsblk -OJ` result, at any depth (partitions, mapper nodes).
    static std::set<std::string> BlockDevicePaths(const json11::Json::object &blockInfo);
    static bool IsDeviceGone(const std::string &devNode, const std::set<std::string> &presentPaths);
    void UpdateObjectModel();
    bool ShouldExcludeVolume(const Volume &vol);
    std::vector<std::string> GetRwMountedUSB();
    std::vector<std::string> GetRoMountedUSB();
    // Boot-time USB volumes are target-machine media: scan sources only, never a transfer or
    // forensic destination. Recorded once, right after the first UpdateObjectModel() at startup.
    void InitBootUsbSnapshot(const std::function<bool(const Volume &)> &isUsb);
    bool IsBootUsbVolume(const Volume &vol); // recorded, or stacked on a recorded partition (LUKS mapper)
    bool IsBootUsbDevice(const std::string &commonDevNode); // any volume of this disk is a boot-time USB volume
    std::vector<std::string> GetUnmountedUSBDeviceNode();
    std::vector<std::string> GetAllChildrens(std::string devNode);
    void DecryptAllPartBelongToDevNode(std::string commonDevNode, std::string encryptionType, std::string password, std::string key);
    void SetMountRwFlag(bool mountAsRw) {
        _mountAsRw = mountAsRw;
    }
    bool GetMountRwFlag() const {
        return _mountAsRw;
    }
    void ParseCombineBitlockerFile();
    std::unordered_map<std::string, std::string> GetCombineBitlockerKeys() {
        if (!_combineBitlockerKeys.empty())
            return _combineBitlockerKeys;
        ParseCombineBitlockerFile();
        return _combineBitlockerKeys;
    };
    void DetectAvailableZPool();
    json11::Json::object GetZpoolInfo() {
        if (_zpoolInfo.empty())
            DetectAvailableZPool();
        return _zpoolInfo;
    };
#ifdef _MDD_
    void RemoveVolume(Volume vol);
#endif
    //    void Populate(json11::Json::object dev, bool scan = true);
    void Populate(json11::Json::object dev, bool scan = true, std::string parent = "", std::string ancestor = "");
    void DecryptAndMount(Volume volume);
    void Unmount(Volume volume);
    void AcvtivateLvmGourps();

    // detect the volume by driveID rather than devnode because a devnode
    // might contain multiple APFS volumes inside
    Volume GetVolume(std::string drive) {
        if (drive.empty()) {
            return {};
        }

        Volume vol = {};
        for (auto &volume : _volumes.lock()) {
            if (drive == volume.GetDriveId() || drive == volume.GetHwid()) {
                vol = volume;
                break;
            }
        }
        _volumes.unlock();

        return vol;
    }

    Volume GetVolumeByDev(std::string dev) {
        if (dev.empty()) {
            return {};
        }

        if (dev.substr(0, 5) != "/dev/")
            dev = "/dev/" + dev;

        Volume vol = {};
        for (auto &volume : _volumes.lock()) {
            if (dev == volume.GetDevNode()) {
                vol = volume;
            }
        }
        _volumes.unlock();

        return vol;
    }

    Volume GetVolumeByMount(std::string mount) {
        if (mount.empty()) {
            return {};
        }

        Volume vol = {};
        for (auto &volume : _volumes.lock()) {
            if (mount == volume.GetMountPoint()) {
                vol = volume;
            }
        }
        _volumes.unlock();

        return vol;
    }

    // used in OnPlugin to check to call EncryptedMediaInserted or MediaInserted
    json11::Json::array GetEncryptVolume() {
        json11::Json::array mediaList;
        for (auto &volume : _volumes.lock()) {
            if (volume._mediaType != mediaEnum::InTheClear && volume._driveState == Volume::driveState::raw_or_enc) {
                mediaList.push_back(json11::Json::object{ { "device_path", volume.GetDevNode() },
                        { "media_type", volume.GetMediaTypeStr() },
                        { "partuuid", volume.GetPartUUID() },
                        { "uuid", volume.GetUUID() } });
            }
        }
        _volumes.unlock();
        return mediaList;
    }

    json11::Json::object GetMediaStatus() {
        std::vector<json11::Json::object> mediaStatus;
        SortVolumesByHierarchy();

        for (auto &volume : _volumes.lock()) {
            if (ShouldExcludeVolume(volume))
                continue;
            auto volumeInfo = volume.GetVolumeInfo();
            mediaStatus.push_back(volume.SanitizeVolumeInfo(volumeInfo));
        }
        _volumes.unlock();

        return json11::Json::object{ { "mediaStatus", mediaStatus } };
    }

    json11::Json GetMountPoints() {
        auto media_list = GetMediaStatus()["mediaStatus"].array_items();
        json11::Json::array mpoints;
        for (const auto &ele : media_list) {
            if (!ele["mount"].string_value().empty()) {
                mpoints.push_back(ele["mount"].string_value());
            }
        }
        return mpoints;
    }

    /* A path as reports show it (`label_filepath`): the volume's label in place of its mount
     * point, "/media/Disk3/a/b.exe" -> "<label>/a/b.exe". Unchanged when no mount point matches.
     * The one rule for scan reports and for what is sent to CM about the same files (FD-8185). */
    static std::string ToLabelPath(const std::string &filepath, const std::map<std::string, std::string, std::less<>> &labels) {
        std::string labelPath = filepath;
        for (const auto &[mountpoint, label] : labels) {
            if (labelPath.rfind(mountpoint, 0) == 0) {
                labelPath.replace(0, mountpoint.length() - 1, label);
                return labelPath;
            }
        }
        return filepath;
    }

    static std::string UuidPathToLabelPath(const std::string &uuidPath, const MediaDictionary &uuidMntPnts, const std::map<std::string, std::string, std::less<>> &labels) {
        const auto slash = uuidPath.find('/');
        if (slash == std::string::npos) {
            return uuidPath;
        }
        const auto mount = uuidMntPnts.find(uuidPath.substr(0, slash));
        if (mount == uuidMntPnts.end()) {
            return uuidPath;
        }
        return ToLabelPath(Filesystem::EnsurePathEnding(mount->second) + uuidPath.substr(slash + 1), labels);
    }

    std::map<std::string, std::string, std::less<>> CreateMountPointLabelMap() const {
        std::map<std::string, std::string, std::less<>> mountPointLabelMap;
        auto media_list = MediaManager::I().GetMediaStatus()["mediaStatus"].array_items();
        for (const auto &ele : media_list) {
            const auto &mount = ele["mountpoint"].string_value();
            const auto &label = ele["label"].string_value();
            if (!mount.empty() && !label.empty()) {
                mountPointLabelMap.emplace(mount, label);
            }
        }
        return mountPointLabelMap;
    }

    void CrowdStrikeCleanCache() {
        std::lock_guard<std::mutex> lg(_crowd_strike_mutex);
        _crowd_strike_paths.clear();
    }
    bool is_crowd_strike_done() const {
        return _crowd_strike_done;
    }

    void GetCrowdStrikeAndNotify() {
        {
            MsgServer::Message message;
            message.connection = WaitingResponse::Instance().GetConnection();
            message.type = "CrowdStrikeFinding";
            message.Send();
        }
        // notify UI
        {
            std::lock_guard<std::mutex> lg(_crowd_strike_mutex);
            MsgServer::Message message;
            message.connection = WaitingResponse::Instance().GetConnection();
            message.type = "CrowdStrikeDetect";
            message.outPayload["path"] = _crowd_strike_paths;
            message.Send();
            return;
        }
    }

    void CrowdStrikeFinding(std::string mpoint, bool send_to_ui = false) {
        if (!mpoint.empty()) {
            std::lock_guard<std::mutex> lg(_crowd_strike_mutex);
            if (send_to_ui) {
                MsgServer::Message message;
                message.connection = WaitingResponse::Instance().GetConnection();
                message.type = "CrowdStrikeFinding";
                message.Send();
            }
            auto crowd_strike_paths = Utils::CrowdStrikeGet(mpoint).array_items();
            _crowd_strike_paths = crowd_strike_paths;
            if (send_to_ui) {
                MsgServer::Message message;
                message.connection = WaitingResponse::Instance().GetConnection();
                message.type = "CrowdStrikeDetect";
                message.outPayload["path"] = _crowd_strike_paths;
                message.Send();
            }
        } else {
            std::lock_guard<std::mutex> lg(_crowd_strike_mutex);
            auto mpoints = GetMountPoints().array_items();
            alwaysLogAsInfo("CrowdStrikeFinding mpoint", 0, mpoints);
            boost::asio::thread_pool local_worker(1);
            json11::Json::array local_paths;
            std::mutex local_mutex;
            for (auto mpoint : mpoints) {
                auto func = [mpoint, &local_paths, &local_mutex, this]() {
                    auto crowd_strike_paths = Utils::CrowdStrikeGet(mpoint.string_value()).array_items();
                    {
                        std::lock_guard<std::mutex> lg(local_mutex);
                        local_paths.insert(local_paths.end(), crowd_strike_paths.begin(), crowd_strike_paths.end());
                    }
                };
                boost::asio::post(local_worker, func);
            }
            local_worker.join();
            _crowd_strike_paths = local_paths;
            _crowd_strike_done = true;
        }
    }

    json11::Json GetCrowdStrikePath() const {
        std::lock_guard<std::mutex> lg(_crowd_strike_mutex);
        return _crowd_strike_paths;
    }

    json11::Json GetMediaStatusBrief() {
        auto media_list = GetMediaStatus()["mediaStatus"].array_items();
        json11::Json::array devices;
        for (const auto &ele : media_list) {
            json11::Json::object device{};
            device["label"] = ele["label"].string_value();
            device["type"] = ele["type"].string_value();
            device["fstype"] = ele["fstype"].string_value();
            device["size"] = ele["size"].string_value();
            device["uuid"] = ele["uuid"].string_value();
            device["mountpoint"] = ele["mountpoint"].string_value();
            device["devNode"] = ele["devNode"].string_value();
            device["disk_serial"] = Utils::GetDiskSerialForDevNode(ele["devNode"].string_value());
            device["driveState"] = ele["driveState"].string_value() == "in_clear" ? "mounted" : "unmounted";
            if (!ele["os"].is_null()) {
                device["os"] = ele["os"].string_value();
            }
            devices.push_back(device);
        }
        return devices;
    }

    json11::Json::array GetMountedMedia() {
        json11::Json::array mediaList;

        for (auto &volume : _volumes.lock()) {
            auto mountPoint = volume.GetMountPoint();
            auto driveState = volume.GetDriveState();

            if (Volume::driveState::in_clear == driveState && (!mountPoint.empty())) {
                mediaList.push_back(mountPoint);
            }
        }
        _volumes.unlock();

        return mediaList;
    }
    /* Boot sector paths (eg. //dev/sda//block/0/1) of devNode and of each device it sits on.
       FD-8900.1: a filesystem on the whole disk is its own parent, so the walk stops at a devnode it has seen. */
    template <typename LookupVolume>
    static std::set<std::string> BootSectorPathsFrom(Volume::devnode devNode, LookupVolume lookupVolume) {
        const std::string firstBlock = BlockPath::MakeBlockString(0, 1);
        std::set<std::string> paths;
        while (!devNode.empty() && paths.insert("/" + devNode + firstBlock).second) {
            alwaysLogAsInfo("Get boot sector path on devnode", 0, devNode);
            const Volume vol = lookupVolume(devNode);
            if (vol.IsEmpty()) {
                alwaysLogAsTrace("Can't get volume from devnode", 0, devNode);
                break;
            }
            devNode = vol._parent;
        }
        return paths;
    }

    static std::set<std::string> GetBootSectorPath(const Volume::devnode &devNode) {
        return BootSectorPathsFrom(devNode, [](const Volume::devnode &dev) { return MediaManager::I().GetVolumeByDev(dev); });
    }

    // only accept mount points from MediaManager
    static json11::Json::array GetBootSectorPath(json11::Json::array mountPaths) {
        std::set<std::string> bootSectorPath;
        for (auto mount : mountPaths) {
            Volume vol = MediaManager::I().GetVolumeByMount(mount.string_value());
            if (vol.IsEmpty()) {
                alwaysLogAsTrace("Can't get volume from mount point", 0, mount);
                continue;
            }
            auto paths = GetBootSectorPath(vol.GetDevNode());
            bootSectorPath.insert(paths.begin(), paths.end());
        }

        json11::Json::array bootSectorArray{ bootSectorPath.begin(), bootSectorPath.end() };

        alwaysLogAsInfo("Get boot sector paths", 0, bootSectorArray);
        return bootSectorArray;
    }

    /* FD-9142: the mount points of the FAT volumes on the disks that hold `mountPaths`: where the
     * firmware finds those disks' boot loaders. A scan of the Windows volume alone does not name the
     * EFI System Partition beside it. */
    static std::vector<std::string> FatMountsOnDisksOf(const json11::Json::array &mountPaths, const std::vector<Volume> &volumes) {
        std::set<Volume::devnode> disks;
        for (const auto &mount : mountPaths) {
            if (mount.string_value().empty()) {
                continue;
            }
            const auto wanted = Filesystem::EnsurePathEnding(mount.string_value());
            for (const Volume &volume : volumes) {
                if (!volume._ancestor.empty() && !volume.GetMountPoint().empty() && Filesystem::EnsurePathEnding(volume.GetMountPoint()) == wanted) {
                    disks.insert(volume._ancestor);
                }
            }
        }

        std::vector<std::string> mounts;
        for (const Volume &volume : volumes) {
            if (disks.count(volume._ancestor) != 0 && volume.GetFsTypeInfo() == "vfat" && !volume.GetMountPoint().empty()) {
                mounts.push_back(volume.GetMountPoint());
            }
        }
        return mounts;
    }

    std::vector<std::string> FatMountsOnDisksOf(const json11::Json::array &mountPaths) {
        const std::vector<Volume> volumes = _volumes.lock();
        _volumes.unlock();
        return FatMountsOnDisksOf(mountPaths, volumes);
    }

    json11::Json::object GetMediaEncTypes() {
#ifdef _MDD_
        json11::Json::object mediaEncTypes = json11::Json::object{
            { "mediaEncTypes", json11::Json::array{ "BitLocker (Recovery Key)", "BitLocker (Password)", "FileVault (Password)", "Luks (Password)" } }
        };
#else
        json11::Json::object mediaEncTypes = json11::Json::object{
            { "mediaEncTypes", json11::Json::array{ "BitLocker (Recovery Key)", "BitLocker (Password)", "FileVault (Password)", "Luks (Password)", "KingstonDtvp (Password)", "KingstonIkd300 (Password)", "KanguruKdm2000 (Password)" } }
        };
#endif
        // add FileVault and TrueCrypt once support is in
        return mediaEncTypes;
    }

    json11::Json::object GetMediaDriveStatus(Volume::devnode dn) {
        traceInfo("not implemented", 0);
        return {};
    }

    int _driveCount = 0;
    int IncreaseDriveCount() {
        return ++_driveCount;
    }

    typedef atomic_struct<std::vector<Volume>, std::mutex> Volumes;
    Volumes _volumes;

#ifdef _MDD_
    std::map<mediaEnum, Media *> _mediaTypes{
        std::make_pair(mediaEnum::InTheClear, new InTheClear()),
        std::make_pair(mediaEnum::BitLocker, new BitLocker()),
        std::make_pair(mediaEnum::FileVault, new FileVault()),
        std::make_pair(mediaEnum::Luks, new Luks()),
        std::make_pair(mediaEnum::ZFS, new ZFS())
    };
#else
    std::map<mediaEnum, Media *> _mediaTypes{
        std::make_pair(mediaEnum::InTheClear, new InTheClear()),
        std::make_pair(mediaEnum::BitLocker, new BitLocker()),
        std::make_pair(mediaEnum::FileVault, new FileVault()),
        std::make_pair(mediaEnum::Luks, new Luks()),
        std::make_pair(mediaEnum::TrueCrypt, new TrueCrypt()),
        std::make_pair(mediaEnum::KingstonDtvp, new KingstonDtvp()),
        std::make_pair(mediaEnum::KingstonIkd300, new KingstonIkd300()),
        std::make_pair(mediaEnum::KanguruKdm2000, new KanguruKdm2000()),
    };
#endif
    enum class MediaEventType {
        OnRemove,
        OnChange
    };
    // using MediaEventHandler = void (*)();
    using MediaEventHandler = std::function<void()>;
    typedef std::unordered_map<MediaEventType, MediaEventHandler> HandlersMap;
    HandlersMap _handlers;
    void AddHandlers(HandlersMap handlers) {
        _handlers.insert(handlers.begin(), handlers.end());
    }

    void RemoveHandler(MediaEventType type) {
        auto handler = _handlers.find(type);
        if (_handlers.end() != handler) {
            _handlers.erase(handler);
        }
    }

    void ClearHandlers() {
        _handlers.clear();
    }
};
