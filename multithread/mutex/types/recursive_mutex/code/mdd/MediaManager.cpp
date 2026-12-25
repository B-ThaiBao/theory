#include "MediaManager.h"

#include "../../xplat/utils/Logging.h"
#include "../../xplat/utils/StringUtils.h"
#include <sys/ioctl.h>
#include <fstream>
#include <regex>
#include <string>

#include "DeviceLayout.h"
#include "Utils.h"

using namespace std;
using namespace Utils;
using namespace json11;

// Returns empty on error or emtpy file
string MediaManager::ReadFile(string filePath, ios::openmode mode) {
    ifstream ifs(filePath.c_str(), mode);
    if (!ifs)
        return {};

    stringstream ss;
    ss << ifs.rdbuf();
    string buff = ss.str();

    if (buff.size() <= 0)
        return {};

    return buff;
}

// Returns empty on error or emtpy file
string MediaManager::ReadFile(string filePath, size_t size,
        ios::openmode mode) {
    ifstream ifs(filePath.c_str(), mode);
    if (!ifs || !size)
        return {};

    char bytes[size];
    if (ifs.is_open()) {
        ifs.read(bytes, size);
        ifs.close();
    } else {
        return {};
    }

    return string(bytes, size);
}

bool MediaManager::IsUtf8Bom(string utf8Str) {
    // Should make a general stream and string func that returns utf type
    return (utf8Str.substr(0, 3) == "\xef\xbb\xbf");
}

u16string MediaManager::MakeUtf16FromBuffer(string buff) {
    return u16string(
            reinterpret_cast<const u16string::value_type *>(&(buff.front())),
            buff.size() / sizeof(char16_t));
}

string MediaManager::EatUtfBom(string utf8Str) {
    if (!IsUtf8Bom(utf8Str))
        return utf8Str;

    // Eat BOM; should make a general stream and string func that returns utf type
    if (utf8Str.substr(0, 3) == "\xef\xbb\xbf")
        utf8Str = utf8Str.substr(3);

    return utf8Str;
}

void MediaManager::ProcessVolume(Volume volume) {
    alwaysLogAsTrace("Entering ProcessVolume", 0, (Json::object{ { "empty password", volume._password.empty() } }));
    alwaysLogAsTrace("mediaType:", 0, (Json::object{ { "mediaType", volume.GetMediaTypeStr() } }));

    if (volume.GetMediaType() == mediaEnum::InTheClear) {
        MountDrive(volume);
        volume = GetVolumeByDev(volume.GetDevNode());
    }
    // hack for now... empty password should not be allowed for all types except FileVault
    else if (volume.GetMediaType() == mediaEnum::FileVault || volume.GetMediaType() == mediaEnum::ZFS ||
            (!volume._password.empty() && volume.GetMediaType() != mediaEnum::InTheClear) ||
            (volume._password.empty() && mediaEnum::BitLocker == volume.GetMediaType())) {
        alwaysLogAsTrace("Decrypting Volume...", 0, {});
        volume.Decrypt(); // Decrypt and auto mount
    }

    // Detect for FileVault inserts children into _volume so don't add
    if (volume.GetMediaType() != mediaEnum::FileVault) {
        alwaysLogAsTrace("Adding Volume...", 0, {});
        UpdateAddVolume(volume);
    }
}
/* UpdateUuidMountPoint: should be ordered as following:
[
        {
            "mpoint": "/media/Disk7/volume-0",
            "uuid": "61A93B27-5AF9-4A9A-A0D9-F23E6D2C053A"
        },
        {
            "mpoint": "/media/Disk7/volume-1",
            "uuid": "8428ABAB-A64C-4950-BC30-15739820023A"
        },
        {
            "mpoint": "/media/Disk7/volume-2",
            "uuid": "EB13FA64-2802-4175-BA8A-86337B2C8B60"
        },
        {
            "mpoint": "/media/Disk7/volume-3",
            "uuid": "90E58CAD-5237-414B-BC35-99D1A2D87A0E"
        },
        {
            "mpoint": "/media/Disk7/volume-4",
            "uuid": "2C972D2F-978E-4065-9AD4-AD77F0DFBA86"
        },
        {
            "mpoint": "/media/Disk7",
            "uuid": "b44c30dc-8e75-420c-a14a-f9a6b474302d"
        }
]
*/
void MediaManager::UpdateUuidMntPnts(std::string uuid, std::string mpoint) {
    if (uuid.empty() || mpoint.empty())
        return;

    std::lock_guard<std::mutex> lock(_uuidMntPntsMutex);
    _nonStandardUuidMntPnts[uuid] = mpoint;
}

MediaManager::MediaDictionary MediaManager::WithListedMounts(MediaDictionary known, const MediaDictionary &listed) {
    for (const auto &[uuid, mpoint] : listed) {
        known.insert_or_assign(uuid, mpoint);
    }
    return known;
}

void MediaManager::UpdateObservedUuidMntPnts(const MediaDictionary &listed) {
    std::lock_guard<std::mutex> lock(_uuidMntPntsMutex);
    _observedUuidMntPnts = WithListedMounts(std::move(_observedUuidMntPnts), listed);
}

MediaManager::MediaDictionary MediaManager::MergeUuidMntPnts(const MediaDictionary &observed, const MediaDictionary &nonStandard) {
    auto merged = observed;
    for (const auto &[uuid, mpoint] : nonStandard) {
        merged[uuid] = mpoint;
    }
    return merged;
}

MediaManager::MediaDictionary MediaManager::UuidMntPnts() const {
    std::lock_guard<std::mutex> lock(_uuidMntPntsMutex);
    return MergeUuidMntPnts(_observedUuidMntPnts, _nonStandardUuidMntPnts);
}

Volume MediaManager::GetVolumeForUuid(const std::string &uuid) {
    const auto mpoints = UuidMntPnts();
    auto found = FindVolumeForUuid(_volumes.lock(), mpoints, uuid);
    _volumes.unlock();
    return found.value_or(Volume{});
}

bool MediaManager::IsDevMounted(std::string dev) {
    auto volume = GetVolumeByDev(dev);
    return (!volume.IsEmpty() && !volume.GetMountPoint().empty() && volume._driveState == Volume::driveState::in_clear);
}

std::map<std::string, std::string> MediaManager::GetDevMounts(json11::Json dev) {
    std::map<std::string, std::string> devs;
    auto children = dev["children"].array_items();
    if (children.empty()) {
        std::string mountPoint = dev["mountpoint"].string_value();
        if (!mountPoint.empty())
            mountPoint += "/";
        devs[dev["path"].string_value()] = mountPoint;
    } else {
        for (auto child : children) {
            auto grandChildren = GetDevMounts(child);
            devs.insert(grandChildren.begin(), grandChildren.end());
        }
    }
    return devs;
}

std::map<std::string, std::string> MediaManager::GetDevMounts() {
    auto blockInfo = GetBlockInfo();
    traceJson("GetDevMounts blockInfo: ", blockInfo);
    // list exist device and mountpoint
    std::map<std::string, std::string> devs;
    for (auto dev : blockInfo["blockdevices"].array_items()) {
        if (dev["type"].string_value() == "disk" || dev["type"].string_value() == "rom") {
            auto children = GetDevMounts(dev);
            devs.insert(children.begin(), children.end());
        }
    }
    traceJson("GetDevMounts devs: ", devs);
    return devs;
}

std::set<std::string> MediaManager::BlockDevicePaths(const json11::Json::object &blockInfo) {
    std::set<std::string> paths;
    std::function<void(const json11::Json &)> collect = [&](const json11::Json &devs) {
        for (const auto &dev : devs.array_items()) {
            if (!dev["path"].string_value().empty())
                paths.insert(dev["path"].string_value());
            collect(dev["children"]);
        }
    };
    const auto it = blockInfo.find("blockdevices");
    if (it != blockInfo.end())
        collect(it->second);
    return paths;
}

bool MediaManager::IsDeviceGone(const std::string &devNode, const std::set<std::string> &presentPaths) {
    // An lsblk listing without devices is a failed observation, not proof that every medium is gone.
    // A volume without a devnode is keyed by PARTUUID only and has nothing to compare.
    return !presentPaths.empty() && !devNode.empty() && presentPaths.count(devNode) == 0;
}

#ifdef _MDD_
void MediaManager::RemoveVolumesWithoutDevice(const std::set<std::string> &presentPaths) {
    std::vector<Volume> gone;
    auto &volumes = _volumes.lock();
    for (auto volIter = volumes.begin(); volIter != volumes.end();) {
        const auto devNode = volIter->GetDevNode();
        if (IsDeviceGone(devNode, presentPaths)) {
            alwaysLogAsInfo(simple_format("Volume % no longer exists, removing...", devNode), 0, {});
            gone.push_back(*volIter);
            volIter = volumes.erase(volIter);
            continue;
        }
        volIter++;
    }
    _volumes.unlock();

    // A pulled stick that was mounted leaves its mount behind (ntfs-3g keeps the FUSE mount after the
    // device node is gone), and GetAvailableUsbVolumes would keep offering it. Tear it down the way the
    // volume's media type mounted it (lazy umount; BitLocker also closes its mapper).
    for (auto &vol : gone) {
        if (vol.GetMountPoint().empty())
            continue;
        alwaysLogAsInfo("Unmounting the volume of a removed device", 0,
                (json11::Json::object{ { "devNode", vol.GetDevNode() }, { "mountPoint", vol.GetMountPoint() } }));
        vol.Unmount();
    }
}

void MediaManager::RemoveDanglingVolumes() {
    RemoveDanglingVolumes(GetBlockInfo());
}

void MediaManager::RemoveDanglingVolumes(const json11::Json::object &blockInfo) {
    // FD-8725: a volume that never mounted (a locked BitLocker partition) has no mount point to
    // lose, so only the device's disappearance ends it; otherwise the next medium on that
    // devnode inherits it.
    RemoveVolumesWithoutDevice(BlockDevicePaths(blockInfo));

    // auto cmd = simple_format("lsblk -o mountpoint | tail -n +2 | xargs");
    // zfs mountpoint is not shown in lsblk, so use df -h instead
    auto cmd = simple_format("df -h | awk '{print $6}' | tail -n +2 | xargs");
    std::string mountPointList;
    auto ret = Utils::SimpleSpawn(cmd, mountPointList);
    if (ret != 0 || mountPointList.empty())
        return;
    // df -h can miss FUSE mounts (ntfs-3g via /dev/mapper/*) when the daemon
    // is under I/O pressure. /proc/mounts is the kernel's authoritative table
    // and always reflects the true mount state for these devices.
    std::string procMountList;
    Utils::SimpleSpawn("awk '{print $2}' /proc/mounts | xargs", procMountList);
    auto &volumes = _volumes.lock();
    for (auto volIter = volumes.begin(); volIter != volumes.end();) {
        auto mntPnt = Utils::RemoveTrailingSlash(volIter->GetMountPoint());
        const bool inDf = mntPnt.empty() || mountPointList.find(mntPnt) != std::string::npos;
        const bool inProcMounts = !procMountList.empty() && procMountList.find(mntPnt) != std::string::npos;
        if (!inDf && !inProcMounts) {
            alwaysLogAsInfo(simple_format("Volume % no longer mounted, removing...", volIter->GetDevNode()), 0, {});
            volIter = volumes.erase(volIter);
            continue;
        }
        volIter++;
    }
    _volumes.unlock();
}

bool MediaManager::ShouldExcludeVolume(const Volume &vol) {
    // skip usb use to transfer file which mounted with rw
    auto mountPoint = vol.GetMountPoint();
    auto isUsb = (vol._busType.empty() ? Utils::DeviceBusType(vol._ancestor) == "usb" : vol._busType == "usb");
    auto isMountedAsRw = !mountPoint.empty() && Utils::IsReadWriteMountPoint(Utils::RemoveTrailingSlash(mountPoint));
    auto valid = (isUsb && isMountedAsRw);
    return valid;
}

std::vector<std::string> MediaManager::GetRwMountedUSB() {
    std::vector<std::string> mountedUsb;
    for (const auto &volume : _volumes.no_lock()) {
        if (ShouldExcludeVolume(volume))
            mountedUsb.push_back(volume.GetMountPoint());
        else
            continue;
    }
    return mountedUsb;
}

std::vector<std::string> MediaManager::GetRoMountedUSB() {
    // usb-bus volumes mounted read-only (e.g. mounted as scan targets before the
    // transfer flow started) — candidates to remount rw as transfer destinations
    std::vector<std::string> mountedUsb;
    for (const auto &volume : _volumes.no_lock()) {
        auto mountPoint = volume.GetMountPoint();
        auto isUsb = (volume._busType.empty() ? Utils::DeviceBusType(volume._ancestor) == "usb" : volume._busType == "usb");
        auto isMountedAsRo = !mountPoint.empty() && !Utils::IsReadWriteMountPoint(Utils::RemoveTrailingSlash(mountPoint));
        if (isUsb && isMountedAsRo)
            mountedUsb.push_back(mountPoint);
    }
    return mountedUsb;
}

std::string MediaManager::BootUsbKey(const Volume &vol) {
    // devnode + partition UUID (filesystem UUID for a disk without a partition table): a different
    // USB that later gets the same devnode (e.g. a boot disk unplugged, another one plugged in)
    // does not match
    auto uuid = vol.GetPartUUID();
    if (uuid.empty())
        uuid = vol.GetUUID();
    return vol.GetDevNode() + "|" + uuid;
}

void MediaManager::InitBootUsbSnapshot(const std::function<bool(const Volume &)> &isUsb) {
    // copy first: the usb checks query the device, don't hold _volumes meanwhile
    auto volumes = _volumes.lock();
    _volumes.unlock();
    // every USB volume, mounted or not: a locked BitLocker USB attached at boot is target media too.
    // A volume either check calls USB is recorded: the caller's check (Forensics) and the bus check
    // GetRoMountedUSB uses, so the transfer flow never sees a boot volume this snapshot missed.
    std::unordered_set<std::string> keys;
    for (const auto &vol : volumes) {
        auto isUsbBus = (vol._busType.empty() ? Utils::DeviceBusType(vol._ancestor) == "usb" : vol._busType == "usb");
        if (!vol.GetDevNode().empty() && (isUsbBus || isUsb(vol)))
            keys.insert(BootUsbKey(vol));
    }
    std::lock_guard<std::mutex> lg(_bootUsbMutex);
    if (_bootUsbSnapshotTaken)
        return;
    _bootUsbSnapshotTaken = true;
    _bootUsbKeys = std::move(keys);
    alwaysLogAsInfo("InitBootUsbSnapshot: boot-time USB volumes recorded", 0, json11::Json::array(_bootUsbKeys.begin(), _bootUsbKeys.end()));
}

bool MediaManager::IsBootUsbKey(const Volume &vol) const {
    if (vol.GetDevNode().empty())
        return false;
    std::lock_guard<std::mutex> lg(_bootUsbMutex);
    return _bootUsbKeys.count(BootUsbKey(vol)) > 0;
}

bool MediaManager::IsBootUsbVolume(const Volume &vol) {
    if (IsBootUsbKey(vol))
        return true;
    // a volume stacked on a boot-time partition, e.g. the LUKS mapper of a USB attached at boot
    // and unlocked afterwards: the mapper is a new volume, its partition is the one recorded
    return !vol._parent.empty() && vol._parent != vol.GetDevNode() && IsBootUsbKey(GetVolumeByDev(vol._parent));
}

bool MediaManager::IsBootUsbDevice(const std::string &commonDevNode) {
    auto isBoot = false;
    for (const auto &volume : _volumes.lock()) {
        auto belongs = volume._ancestor == commonDevNode || volume._parent == commonDevNode || volume.GetDevNode() == commonDevNode;
        if (belongs && IsBootUsbKey(volume)) { // key only: GetVolumeByDev would re-lock _volumes
            isBoot = true;
            break;
        }
    }
    _volumes.unlock();
    return isBoot;
}

std::vector<std::string> MediaManager::GetUnmountedUSBDeviceNode() {
    std::set<std::string> usbDevNode;
    auto &volumes = _volumes.lock();
    for (const auto &volume : volumes) {
        auto isUSB = (volume.GetSubsystem().rfind("usb") != std::string::npos);
        auto isNotMounted = volume.GetMountPoint().empty();
        auto isEncrypted = (volume._driveState != Volume::driveState::in_clear);
        auto parent = volume._parent;
        auto ancestor = volume._ancestor;
        auto devNode = volume.GetDevNode();
        if (isUSB && isNotMounted && isEncrypted)
            usbDevNode.insert(ancestor.empty() ? (parent.empty() ? devNode : parent) : ancestor);
    }
    _volumes.unlock();
    return { usbDevNode.begin(), usbDevNode.end() };
}

std::vector<std::string> MediaManager::GetAllChildrens(std::string parentDevNode) {
    std::vector<std::string> devNodeList;
    auto &volumes = _volumes.lock();
    for (const auto &volume : volumes) {
        if (volume._ancestor == parentDevNode) {
            devNodeList.push_back(volume.GetDevNode());
        }
    }
    _volumes.unlock();
    return devNodeList;
}

void MediaManager::DecryptAllPartBelongToDevNode(std::string commonDevNode, std::string encryptionType, std::string password, std::string key) {
    // auto& volumes = _volumes.lock();
    for (auto &volume : _volumes.no_lock()) {
        auto isUSB = (volume.GetSubsystem().rfind("usb") != std::string::npos);
        auto isNotMounted = volume.GetMountPoint().empty();
        auto belongToDevNode = (volume.GetDevNode().find(commonDevNode) != std::string::npos);
        auto validFsType = (volume.GetFsTypeInfo().size() > 0);
        if (isUSB && isNotMounted && belongToDevNode && validFsType) {
            volume._password = password;
            volume.SetKey(key);
            if (encryptionType != volume.GetMediaTypeStr()) {
                volume.SetMediaType(encryptionType); //override the media type to user's choice
            }
            volume.Decrypt();
            logTraceOrError(simple_format("Decrypt info, disk: %, devnode: %", volume.GetDriveId(), volume.GetDevNode()),
                    (volume.GetDecryptFailureUiMsg().empty() ? 0 : 1), volume.GetDecryptFailureUiMsg());
        }
    }
    // _volumes.unlock();
    // UpdateObjectModel();
}

void MediaManager::RemoveVolume(Volume vol) {
    auto hwid = vol.GetHwid();
    auto &volumes = _volumes.lock();
    for (auto volIter = volumes.begin(); volIter != volumes.end(); volIter++) {
        if ((0 == volIter->GetHwid().compare(hwid)) && (vol.GetDevNode() == volIter->GetDevNode())) {
            volumes.erase(volIter);
            break;
        }
    }
    _volumes.unlock();
}

void MediaManager::ParseCombineBitlockerFile() {
    if (!_combineBitlockerKeys.empty())
        return;

    std::string output;
#ifndef MDD_DEBUG
    auto cmd = simple_format("% %", mdd::DeviceLayout::Scripts("extract-bitlocker-keys.sh"), mdd::DeviceLayout::Data("tools/bitlocker/"));
#else
    auto cmd = simple_format("../../scripts/prod-scripts/extract-bitlocker-keys.sh %", mdd::DeviceLayout::Data("tools/bitlocker/"));
#endif
    auto err = Utils::SimpleSpawn(cmd, output);
    logTraceOrError(simple_format("Command: %, output: %, error code %", cmd, output, err), err, {});
    if (err != 0 || output.empty())
        return;

    std::stringstream ss(output);
    std::string line;
    while (std::getline(ss, line)) {
        auto parts = split(line, ':');
        if (parts.size() != 2)
            continue;
        _combineBitlockerKeys.insert({ trim(parts.at(0)), trim(parts.at(1)) });
    }
}

void MediaManager::DetectAvailableZPool() {
    //     auto sampleCmdOutput = R"(
    //    pool: rpool
    //      id: 17642503795901101164
    //   state: ONLINE
    //  action: The pool can be imported using its name or numeric identifier.
    //  config:

    //         rpool          ONLINE
    //           b5817dab-07  ONLINE

    //    pool: bpool
    //      id: 17879233588565373482
    //   state: ONLINE
    //  status: Some supported features are not enabled on the pool.
    //  action: The pool can be imported using its name or numeric identifier, though
    //         some features will not be available without an explicit 'zpool upgrade'.
    //  config:

    //         bpool          ONLINE
    //           b5817dab-06  ONLINE
    //     )";
    auto command = "zpool import";
    std::string output;
    auto ret = Utils::SimpleSpawn(command, output);
    logTraceOrError(simple_format("Command: %, output: %, error code %", command, output, ret), ret, {});
    if (ret != 0 || output.empty())
        return;

    std::stringstream ss(output);
    std::string line;
    std::string currentPool;
    while (std::getline(ss, line)) {
        auto parts = split(line, ':');
        if (parts.size() < 2)
            continue;
        auto key = ::trim(parts.at(0));
        auto value = ::trim(parts.at(1));
        if (key == "pool") { //poolname
            currentPool = value;
            _zpoolInfo.insert({ currentPool, json11::Json::object{} });
        } else {
            if (_zpoolInfo.at(currentPool).object_items().empty())
                _zpoolInfo.at(currentPool) = json11::Json::object{ { key, value } };
            else {
                auto cpObj = _zpoolInfo.at(currentPool).object_items();
                cpObj.insert({ key, value });
                _zpoolInfo.at(currentPool) = cpObj;
            }
        }
    }
    // parse the zpool config
    ss.seekg(0, std::ios_base::beg);
    std::regex configPattern(R"([a-zA-Z0-9_-]+\s+ONLINE)");
    std::smatch matchs;
    auto fullOutput = ss.str();
    while (std::regex_search(fullOutput, matchs, configPattern)) {
        auto match = matchs.str();
        fullOutput = matchs.suffix();
        auto trimName = match.substr(0, match.find(" "));
        if (_zpoolInfo.count(trimName))
            currentPool = trimName;
        else {
            if (_zpoolInfo[currentPool]["config"].is_null()) {
                auto copy = _zpoolInfo.at(currentPool).object_items();
                copy.insert({ "config", trimName });
                _zpoolInfo[currentPool] = copy;
            } else {
                auto copy = _zpoolInfo[currentPool].object_items();
                copy["config"] = copy["config"].string_value() + '|' + trimName;
                _zpoolInfo[currentPool] = copy;
            }
        }
    }
}

// void MediaManager::UpdateObjectModel()
// {
//     auto systemDevice = GetSystemDevice();
//     auto blockInfo = GetBlockInfo();

//     for (auto dev : blockInfo["blockdevices"].array_items()) {
//         if (dev["type"].string_value() == "disk") {
//             auto kname = dev["kname"].string_value();
//             traceJson("checking ", json11::Json(kname));

//             if (!systemDevice.empty() && kname.find(systemDevice) != std::string::npos) {
//                 traceJson("skipping system drive", json11::Json(kname));
//                 continue; // skip system devices
//             }

//             Populate(dev.object_items(), false);
//         }
//     }
// }
#else

void MediaManager::RemoveDanglingVolumes() {
    auto devs = GetDevMounts();
    traceJson("GetDevMounts devs: ", devs);
    // To Clean Volume list (_volume) we do not care about ghosted mount and DiskX dirs.
    // We remove Volume objects that have a devnode on the system or those
    // with a mount point that no longer appears in lsblk
    std::vector<Volume> unmount;

    bool notify = false;
    auto &volumes = _volumes.lock();
    for (auto volumesIter = volumes.begin(); volumesIter != volumes.end();) {
        auto devsIter = devs.find(volumesIter->GetDevNode());
        bool notFound = (devsIter == devs.end());
        bool mountChanges = (devsIter->second != volumesIter->GetMountPoint() && !volumesIter->IsSelfMount());
        if (notFound || mountChanges) {
            traceJson("remove volume: ", volumesIter->GetVolumeInfo());
            // ignore mount failed volume
            bool failedVol = volumesIter->_driveState != Volume::driveState::failed;
            notify |= notFound && failedVol;
            // unmount the volume
            unmount.push_back(*volumesIter);
            volumesIter = volumes.erase(volumesIter);
        } else
            volumesIter++;
    }
    _volumes.unlock();

    // clean
    for (auto volume : unmount)
        volume.Unmount();

    if (notify && !_handlers.empty())
        _handlers[MediaEventType::OnRemove]();
}
#endif

void MediaManager::UpdateObjectModel() {
    std::lock_guard<std::recursive_mutex> rebuilding(_topologyMutex); // FD-8909: not in the middle of a remount
    auto blockInfo = GetBlockInfo();
#ifdef _MDD_
    RemoveDanglingVolumes(blockInfo);
#else
    RemoveDanglingVolumes();
#endif

    auto systemDevice = GetSystemDevice();
    alwaysLogAsInfo("Blockdevices", 0, blockInfo["blockdevices"]);

    // save the old driveCount
    int oldDriveCount = _driveCount;

    // update or create dev
    for (auto dev : blockInfo["blockdevices"].array_items()) {
        if (dev["type"].string_value() == "disk" || dev["type"].string_value() == "rom") {
            auto kname = dev["kname"].string_value();
            traceJson("checking ", json11::Json(kname));

            if (!systemDevice.empty() && kname.find(systemDevice) != std::string::npos) {
                traceJson("skipping system drive", json11::Json(kname));
                continue; // skip system devices
            }

            Populate(dev.object_items(), false);
        }
    }

    // check if driveCount changes
    if (_driveCount != oldDriveCount && !_handlers.empty()) {
        _handlers[MediaEventType::OnChange]();
    }
    UpdateObservedUuidMntPnts(Utils::GetUUIDMountPointMap());
}

//void MediaManager::Populate(json11::Json::object dev, bool scan /*= true*/)
void MediaManager::Populate(json11::Json::object dev, bool scan /*= true*/, string parent /*= ""*/, string ancestor) {
    auto kname = dev["kname"].string_value();
    traceJson("checking ", json11::Json(kname));

    auto isMounted = !dev["mountpoint"].string_value().empty();
    if (isMounted)
        return; // skip already mounted

    auto children = dev["children"].array_items();

    if (children.empty()) { // Disk no children and not mounted yet
        auto existing = GetVolumeByDev(dev["path"].string_value());
        if (!existing.IsEmpty() && existing.IsSameMedium(dev)) {
            ProcessVolume(existing);
            return;
        }
        if (!existing.IsEmpty()) {
            alwaysLogAsInfo("Medium on devnode changed, detecting it again",
                    0,
                    (json11::Json::object{ { "devNode", existing.GetDevNode() },
                            { "was", json11::Json::object{ { "fstype", existing.GetFsTypeInfo() }, { "uuid", existing.GetUUID() } } },
                            { "now", json11::Json::object{ { "fstype", dev["fstype"].string_value() }, { "uuid", dev["uuid"].string_value() } } } }));
        }

        Volume volume(dev);
        volume.PlaceOnDisk(parent, ancestor);
        volume._busType = Utils::DeviceBusType(volume._ancestor);
        ProcessVolume(volume);
        return;
    }

    // There are children belong to dev
    auto path = dev["path"].string_value();
    auto localAncestor = ancestor.empty() ? path : ancestor;
    for (auto child : children) {
        Populate(child.object_items(), false, path, localAncestor);
    }
}

void MediaManager::UpdateAddVolume(Volume vol) {
#ifdef _MDD_
    _volumes.lock();
    UpdateAddVolumeNoLocking(vol);
    _volumes.unlock();
#else
    std::lock_guard lock(_volumes);
    UpdateAddVolumeNoLocking(vol);
#endif
}

void MediaManager::DecryptAndMount(Volume volume) {
    MediaManager::I().UpdateAddVolume(volume);

    if (volume._driveState != Volume::driveState::in_clear) {
        volume.Decrypt();
    }

    volume = MediaManager::I().GetVolumeByDev(volume.GetDevNode());
    MediaManager::I().UpdateAddVolume(volume);

    if (volume._driveState == Volume::driveState::in_clear) {
        MediaManager::I().UpdateObjectModel();
    }
}

void MediaManager::Unmount(Volume volume) {
    auto mpoint = volume.GetMountPoint();
    auto devnode = volume.GetDevNode();
    {
        auto cmd = simple_format("fuser -m '%' 2>&1", mpoint);
        std::string output;
        auto ret = Utils::SimpleSpawn(cmd, output);
        json11::Json::object tmp_log{ { "cmd", cmd }, { "ret", ret }, { "output", output } };
        alwaysLogAsInfo(simple_format("[MediaManager::Unmount] %", cmd), 0, tmp_log);
    }
    {
        auto cmd = simple_format("fuser '%' 2>&1", devnode);
        std::string output;
        auto ret = Utils::SimpleSpawn(cmd, output);
        json11::Json::object tmp_log{ { "cmd", cmd }, { "ret", ret }, { "output", output } };
        alwaysLogAsInfo(simple_format("[MediaManager::Unmount] %", cmd), 0, tmp_log);
    }
    {
        auto cmd = simple_format("pidof dislocker 2>&1");
        std::string output;
        auto ret = Utils::SimpleSpawn(cmd, output);
        json11::Json::object tmp_log{ { "cmd", cmd }, { "ret", ret }, { "output", output } };
        alwaysLogAsInfo(simple_format("[MediaManager::Unmount] %", cmd), 0, tmp_log);
    }
    {
        auto cmd = simple_format("fuser '%' 2>/dev/null | tr ' ' '\n' | xargs -r ps -p | column -t", devnode);
        std::string output;
        auto ret = Utils::SimpleSpawn(cmd, output);
        json11::Json::object tmp_log{ { "cmd", cmd }, { "ret", ret }, { "output", output } };
        alwaysLogAsInfo(simple_format("[MediaManager::Unmount] %", cmd), 0, tmp_log);
    }
    alwaysLogAsInfo(simple_format("[MediaManager::Unmount] kill process occupy: %", devnode), 0, {});
    {
        auto cmd = simple_format("fuser -k '%' 2>&1", devnode);
        std::string output;
        auto ret = Utils::SimpleSpawn(cmd, output);
        json11::Json::object tmp_log{ { "cmd", cmd }, { "ret", ret }, { "output", output } };
        alwaysLogAsInfo(simple_format("[MediaManager::Unmount] %", cmd), 0, tmp_log);
    }

    volume.Unmount();
    volume.SetMountPoint("");
    UpdateAddVolume(volume);
}

bool MediaManager::MountDrive(Volume volume, bool readonly) {
    std::lock_guard lock(_volumes);

    if (!volume.GetMountPoint().empty()) {
        return false; // Already mounted
    }

    // double check to see if the volume already mount in other thread
    std::vector<Volume> &volumes = _volumes.no_lock();
    auto find = std::find_if(volumes.begin(), volumes.end(), [&](const Volume &vol) -> bool {
        return (vol.GetDevNode() == volume.GetDevNode());
    });
    if (find != volumes.end() && !find->GetMountPoint().empty()) {
        return false;
    }

    auto volumeDesc = volume.GetVolumeInfo();
    auto volumeName = volumeDesc["name"].string_value();
    auto volumeType = volumeDesc["type"].string_value();
    auto debug = json11::Json(volumeDesc).dump();

    traceJson("Volume Info", json11::Json(volumeDesc));
    auto mountPoint = simple_format("%/%/", mdd::DeviceLayout::Media(), volume.GetDriveId());
    Filesystem::MakePath(mountPoint);
    std::string mountRwOpts;
    if (GetMountRwFlag())
        readonly = false;
    else
        readonly = true;

    /* string cmd = readonly ? simple_format("mount -t ufsd -o ro % % 2>&1", volume.GetDevNode(), mountPoint) : simple_format("mount -t ufsd -o rw % % 2>&1", volume.GetDevNode(), mountPoint);
    std::string mountFailureMessage;
    auto error = Utils::SimpleSpawn(cmd, mountFailureMessage);
    volume.SetMountFailureMessage(mountFailureMessage);

    volume._driveState = (error == 0 ? Volume::driveState::in_clear : Volume::driveState::failed);
    alwaysLogAsInfo(cmd, error, volume.GetVolumeInfo()); */

    std::string cmd;
    std::string mountFailureMessage;
    int error;

    if (volume._driveState != Volume::driveState::in_clear) {
        cmd = readonly ? simple_format("mount -o ro,iocharset=utf8 % % 2>&1", volume.GetDevNode(), mountPoint) : simple_format("mount -o rw,iocharset=utf8 % % 2>&1", volume.GetDevNode(), mountPoint);
        error = Utils::SimpleSpawn(cmd, mountFailureMessage);
        volume.SetMountFailureMessage(mountFailureMessage);
        volume._driveState = (error == 0 ? Volume::driveState::in_clear : Volume::driveState::failed);
        alwaysLogAsInfo(cmd, error, volume.GetVolumeInfo());
        alwaysLogAsInfo("Falling back to trying all fs types: " << cmd, error, {});
    }

    if (volume._driveState != Volume::driveState::in_clear) {
        cmd = readonly ? simple_format("mount -o ro % % 2>&1", volume.GetDevNode(), mountPoint) : simple_format("mount -o rw % % 2>&1", volume.GetDevNode(), mountPoint);
        error = Utils::SimpleSpawn(cmd, mountFailureMessage);
        volume.SetMountFailureMessage(mountFailureMessage);
        volume._driveState = (error == 0 ? Volume::driveState::in_clear : Volume::driveState::failed);
        alwaysLogAsInfo(cmd, error, volume.GetVolumeInfo());
        alwaysLogAsInfo("Falling back to trying all fs types: " << cmd, error, {});
    }

    if (volume._driveState == Volume::driveState::in_clear) {
        volume.SetMountPoint(mountPoint);
        // volume.SetMountFailureMessage({}); // should not have to clear this as it should be any allowd status
        alwaysLogAsInfo("successfully mounted", 0, (json11::Json::object{ { "dev", volume.GetDevNode() }, { "name", volumeName }, { "mount", mountPoint } }));
    }

    // save it
    UpdateAddVolumeNoLocking(volume);

    return volume._driveState == Volume::driveState::in_clear;
}

void MediaManager::AcvtivateLvmGourps() {
    string cmd = simple_format("bash -c '%' 2>&1", mdd::DeviceLayout::Scripts("vg-uuids.sh"));
    string uuids_output;
    auto error = Utils::SimpleSpawn(cmd, uuids_output);
    logTraceOrError(cmd, error, uuids_output);

    if (error != 0)
        return;

    auto uuids = Explode(uuids_output, '\n');

    for (auto uuid : uuids) {
        cmd = simple_format("% % 2>&1", mdd::DeviceLayout::Scripts("lv-activate-uuid.sh"), trim(uuid));
        error = Utils::SimpleSpawn(cmd, uuids_output);
        logTraceOrError(cmd, error, uuids_output);
    }
}

void MediaManager::UpdateAddVolumeNoLocking(Volume vol) {
    // string hwid = vol.GetHwid();
    auto partUuid = vol.GetPartUUID();
    string devnode = vol.GetDevNode();

    // hwid or devnode must have at least one contains value
    if (partUuid.empty() && devnode.empty())
        return;

    auto &volumes = _volumes.no_lock();
    for (auto volumesIter = volumes.begin(); volumesIter != volumes.end(); volumesIter++) {
        if (volumesIter->GetDevNode() == devnode || (!partUuid.empty() && volumesIter->GetPartUUID() == partUuid)) {
            *volumesIter = vol;
            return;
        }
    }
    volumes.push_back(vol);
}

void MediaManager::SortVolumesByHierarchy() {
    if (is_disk_already_sorted) {
        return;
    }
    is_disk_already_sorted = true;
    std::string system_device = GetSystemDevice();
    json11::Json::object block_info = GetBlockInfo();
    alwaysLogAsInfo("SortVolumesByHierarchy", 0, block_info["blockdevices"]);

    std::vector<Volume> &volumes = _volumes.no_lock();
    std::unordered_map<std::string, Volume *> volume_map;
    int32_t disk_index = 0;

    for (size_t i = 0; i < volumes.size(); ++i) {
        volume_map[volumes[i].GetDevName()] = &volumes[i];
    }

    // Recursive function to inspect device hierarchy
    std::function<void(const json11::Json::object &)> inspect_dev_node = [&](const json11::Json::object &dev_node) {
        std::string name = dev_node.at("kname").string_value();

        if (volume_map.find(name) != volume_map.end()) {
            Volume &vol = *volume_map[name];
            vol.disk_index = disk_index++;

            bool has_mountpoint = !vol.GetMountPoint().empty();
            Volume::driveState state = vol._driveState;
            bool is_known_type = mediaEnum::InTheClear != vol.GetMediaType();

            if (has_mountpoint || state == Volume::driveState::in_clear) {
                vol.mount_status = Volume::MountStatus::MOUNTED;
            } else if (is_known_type) {
                vol.mount_status = Volume::MountStatus::MOUNTABLE;
            } else {
                vol.mount_status = Volume::MountStatus::NOT_MOUNTABLE;
            }
        } else {
            alwaysLogAsInfo("Volume not found in volume map", 0, (json11::Json::object{ { "name", name } }));
        }

        if (dev_node.find("children") != dev_node.end()) {
            for (const json11::Json &child : dev_node.at("children").array_items()) {
                if (child.is_object()) {
                    inspect_dev_node(child.object_items());
                }
            }
        }
    };

    std::function<bool(const Volume &lhs, const Volume &rhs)> compare_volumes = [&](const Volume &lhs, const Volume &rhs) {
        if (lhs.mount_status != rhs.mount_status) {
            return lhs.mount_status < rhs.mount_status;
        }
        return lhs.disk_index < rhs.disk_index;
    };

    // Traverse the block device tree
    for (const json11::Json &dev : block_info["blockdevices"].array_items()) {
        if (dev["type"].string_value() == "disk" || dev["type"].string_value() == "rom") {
            std::string kname = dev["kname"].string_value();
            if (!system_device.empty() && kname.find(system_device) != std::string::npos) {
                continue; // Skip system devices
            }
            inspect_dev_node(dev.object_items());
        }
    }

    std::sort(volumes.begin(), volumes.end(), compare_volumes);
}
