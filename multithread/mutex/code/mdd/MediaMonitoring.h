#pragma once

#include <atomic>
#include <list>
#include <mutex>

#include "../DiskMonitor.h"
#include "../FSM/DriveFSM.h"
#include "../FSM/transfer_file_observer.h"
#include "../MdCoreFuncs.h"
#include "../MediaManager.h"
#include "../MsgServer.h"
#include "../TaskController.h"
#include "../UpdateService.h"
#include "../database/ReportInstance.h"
#include "../update/domain/EngineId.h"
#include "../utils/file_utilities.h"
#include "../vault/Vault.h"
#include "../vault/VaultStatusMonitor.h"
#include "FileClassification.h"

namespace TransferFiles {
class DetectVolume {
    using callbackFn = std::function<void(json11::Json::array, std::string)>;
    std::mutex _mDest;
    std::list<std::string> _dests;
    std::list<std::string> _existingVols;

public:
    DetectVolume() = default;
    ~DetectVolume() {
        StopDetectUsb();
    };

    void InitDiskHandler(callbackFn detectMediaHandler = nullptr) {
        using namespace std::placeholders;
        MediaManager::I().RemoveDanglingVolumes();
        // MediaManager::I().RemoveNonExistingVolume();
        auto mounts = MediaManager::I().GetMountedMedia();
        for (auto &mnt : mounts) {
            _existingVols.emplace_back(mnt.string_value());
        }

        DiskMonitor::HandlersMap handlers;
        if (DiskMonitor::I().IsListening()) {
            StopDetectUsb();
        }
        handlers[DiskMonitor::DiskEventType::OnChange] = std::bind(&DetectVolume::UpdateVolumes, this, detectMediaHandler, _1);
        DiskMonitor::I().AddHandlers(handlers);
    }

    void DoDetection() {
        auto success = DiskMonitor::I().StartListen();
    }

    void StopDetectUsb(bool clear_handler = true) {
        DiskMonitor::I().StopListen();
        if (clear_handler) {
            DiskMonitor::I().ClearHandlers();
        }
    }

private:
    static bool ShouldSkipVolume(DiskMonitor::EventData event) {
        auto name = event["DEVNAME"];
        auto type = event["DEVTYPE"];
        auto skipDevices = { "dm-", "loop" };
        auto isSkipDevice = std::any_of(skipDevices.begin(), skipDevices.end(), [name](const std::string &item) {
            return name.find(item) != std::string::npos;
        });
        return isSkipDevice || ((type == "disk") && Utils::HavePartitions(name));
    }

    inline void CleanupVolume(std::string devName) {
        auto vol = MediaManager::I().GetVolumeByDev(devName);
        if (vol.IsEmpty())
            return;
        if (!vol.GetMountPoint().empty()) {
            vol.Unmount();
        }
        MediaManager::I().RemoveVolume(vol);
    }

    inline void CleanupLuksDevice() {
        // unplugged luks encryption device can leave mapper device behind, so try to clean up its here
        std::string out;
        auto ret = Utils::SimpleSpawn("dmsetup remove_all", out);
    }

    inline std::string GetCommonDeviceName(std::string deviceName) {
        auto skipDevices = { "dm", "loop", "mapper" }; // these devices will be handle by media manager
        auto isSkipDevice = std::any_of(skipDevices.begin(), skipDevices.end(), [deviceName](const std::string &item) {
            return deviceName.find(item) != std::string::npos;
        });
        if (isSkipDevice)
            return deviceName;
        deviceName.erase(std::remove_if(deviceName.begin(), deviceName.end(), [](unsigned char c) {
            return std::isdigit(c);
        }),
                deviceName.end());
        return deviceName;
    }

    void UpdateVolumes(callbackFn detectMediaHandler, DiskMonitor::EventData event) {
        alwaysLogAsTrace("OnChange", 0, {});
        auto devName = "/dev/" + event["DEVNAME"];
        auto name = event["DEVNAME"];
        auto commonDevName = GetCommonDeviceName(devName);
        if (event["ACTION"] == "add") {
            if (ShouldSkipVolume(event)) {
                alwaysLogAsInfo(simple_format("Skipping volume, devname: %, event type: %", name, event["DEVTYPE"]), 0, {});
                return;
            }
            {
                // synchronize with udev
                std::string out;
                auto ret = Utils::SimpleSpawn("udevadm settle", out);
            }
            auto cmd = simple_format("lsblk -OJ %", devName);
            std::string devInf;
            auto ret = Utils::SimpleSpawn(cmd, devInf);
            if (ret != 0 || devInf.empty()) {
                alwaysLogAsError(simple_format("command failed: %, output: %", cmd, devInf), 0, {});
                return;
            }
            std::string error;
            auto parsedInfo = json11::Json::parse(devInf, error);
            if (!error.empty()) {
                alwaysLogAsError("parsed failed", 0, {});
                return;
            }
            auto devices = parsedInfo["blockdevices"].array_items();
            for (auto &dev : devices) {
                Volume vol(dev.object_items());
                vol._parent = commonDevName;
                vol._ancestor = commonDevName;
                vol._busType = Utils::DeviceBusType(vol._ancestor);
                MediaManager::I().UpdateAddVolume(vol);
                auto volNew = MediaManager::I().GetVolumeByDev(devName);
                MediaManager::I().MountDrive(volNew, false);
                auto volAfterMnt = MediaManager::I().GetVolumeByDev(devName);
                auto mountPoint = volAfterMnt.GetMountPoint();
                if (!mountPoint.empty()) {
                    std::lock_guard<std::mutex> lock(_mDest);
                    _dests.push_back(mountPoint);
                    MediaManager::I().UpdateUuidMntPnts(volAfterMnt.GetPartUUID(), mountPoint);
                }
                if ((event["DEVTYPE"] == "disk") && !Utils::HavePartitions(name) && detectMediaHandler) {
                    // bitlocker disk can have only disk without any partitions, so manually add it here
                    detectMediaHandler({ _dests.begin(), _dests.end() }, commonDevName);
                    return;
                }
                if ((event["PARTN"] == Utils::GetPartitionsNumber(commonDevName)) && detectMediaHandler) {
                    // mount finish, callback should be triggered
                    detectMediaHandler({ _dests.begin(), _dests.end() }, commonDevName);
                }
            }
        } else if (event["ACTION"] == "remove") {
            if (event["DEVTYPE"] == "partition") {
                CleanupVolume(devName);
                std::lock_guard<std::mutex> lock(_mDest);
            } else if ((event["DEVTYPE"] == "disk") && detectMediaHandler) {
                // virtual devices like dm-1 (/dev/mapper/luks_DiskX) need to be clean here
                auto childDevNodes = MediaManager::I().GetAllChildrens(devName);
                for (auto iter = childDevNodes.rbegin(); iter != childDevNodes.rend(); iter++) {
                    CleanupVolume(*iter);
                    std::lock_guard<std::mutex> lock(_mDest);
                    _dests.remove(MediaManager::I().GetVolumeByDev(devName).GetMountPoint());
                }
                CleanupLuksDevice();
                detectMediaHandler({ _dests.begin(), _dests.end() }, commonDevName);
            }
            MediaManager::I().UpdateObjectModel();
        } else {
            alwaysLogAsError(simple_format("unknown event action: %, skipping", event["ACTION"]), 0, {});
        }
        return;
    }
};

using UpdateMediaFn = std::function<void()>;
class MediaMonitoring {
public:
    MediaMonitoring() :
            _updateMediaCb(nullptr) {}

    virtual json11::Json GetAvailableMediaList() = 0;
    void SetUpdateMediaCallback(UpdateMediaFn callback) {
        _updateMediaCb = callback;
    };

protected:
    UpdateMediaFn _updateMediaCb;
};

using UsbLists = std::map<std::string, std::vector<std::string>>;

class UsbMonitoring : public MediaMonitoring {
    std::unique_ptr<DetectVolume> _detectVolume;
    json11::Json::array _mediaData;
    UsbLists _usbMap;
    std::string _selectedMountPoint;
    std::set<std::string> _scanSources; // mount points of the scan being transferred, never a destination

    // FD-7991: a USB volume attached at boot (target-machine media) or a source of the scan being
    // transferred is never a destination. Remounting it rw would also drop it from GetMediaStatus,
    // so the next scan loses its label (falls back to the DiskN mount name).
    bool IsExcludedDestination(const Volume &vol) const {
        return MediaManager::I().IsBootUsbVolume(vol) ||
                (!vol.GetMountPoint().empty() && _scanSources.count(Filesystem::EnsurePathEnding(vol.GetMountPoint())) > 0);
    }

public:
    explicit UsbMonitoring(json11::Json::array scanPaths = {}) :
            _detectVolume(std::make_unique<DetectVolume>()), _selectedMountPoint("") {
        for (const auto &mntPnt : Utils::GetMountPointFromPaths(scanPaths))
            _scanSources.insert(mntPnt.string_value());
        ListAvailableDestination();
    }

    void StartDetectDstUSB() {
        _detectVolume->DoDetection();
    }

    void Rescan() {
        ListAvailableDestination();
    }

    void StopDetectDstUSB() {
        _detectVolume->StopDetectUsb(false);
    }

    void SetSelectedMountPoint(std::string mountPoint) {
        _selectedMountPoint = mountPoint;
    }

    json11::Json::object ListDestinationDirectoryTree(std::string selectedDevice) {
        if (_usbMap.find(selectedDevice) == _usbMap.end()) {
            return json11::Json::object{
                { "error_header", "Transfer error" },
                { "error_msg", "Invalid device name" }
            };
        }
        json11::Json::object volumesData;
        json11::Json::array volumes;
        for (const auto &mntPnt : _usbMap[selectedDevice]) {
            volumes.push_back(json11::Json::object{
                    { "id", mntPnt },
                    { "isDir", true },
                    { "path", mntPnt },
                    { "label", Utils::LableForPath(mntPnt) } });
        }
        volumesData["copy_to_vault"] = false;
        volumesData["volumes"] = volumes;
        return volumesData;
    }

    json11::Json GetAvailableMediaList() override {
        return _mediaData;
    }

    json11::Json DecryptAndMountUSB(json11::Json::object payload) {
        auto devNode = payload["dev_node"].string_value();
        auto encryptionType = payload["encryption_type"].string_value();
        auto password = payload["password"].string_value();
        auto key = payload["key"].string_value();
        if (_usbMap.find(devNode) == _usbMap.end()) {
            return json11::Json::object{
                { "error_header", "Transfer error" },
                { "error_msg", "Invalid device name" }
            };
        }
        MediaManager::I().DecryptAllPartBelongToDevNode(devNode, encryptionType, password, key);
        MediaManager::I().UpdateObjectModel();
        auto mountedUsb = MediaManager::I().GetRwMountedUSB();
        UpdateMediaList({ mountedUsb.begin(), mountedUsb.end() });
        auto devNodes = MediaManager::I().GetAllChildrens(devNode);
        for (const auto &devNode : devNodes) {
            auto vol = MediaManager::I().GetVolumeByDev(devNode);
            auto failureMsg = vol.GetDecryptFailureUiMsg();
            if (!failureMsg.empty()) // return only the first partitions decrypt failure message
                return json11::Json::object{ { "success", false }, { "message", ::trim(failureMsg) } };
        }
        return json11::Json::object{ { "success", true }, { "message", "" } };
    }

private:
    bool IsAllDevNodeMouted(std::string ancestorDevNode) {
        auto childDevNodes = MediaManager::I().GetAllChildrens(ancestorDevNode);
        if (childDevNodes.empty())
            return false;
        auto skipFsType = { "swap" };
        auto isAllMounted = std::all_of(childDevNodes.begin(), childDevNodes.end(), [skipFsType](std::string devNode) -> bool {
            auto volume = MediaManager::I().GetVolumeByDev(devNode);
            auto fsType = volume.GetFsTypeInfo();
            auto validFs = fsType.size() > 0;
            auto isTreatAsMounted = std::find(skipFsType.begin(), skipFsType.end(), fsType) != skipFsType.end();
            auto isCleared = volume._driveState == Volume::driveState::in_clear;
            return (!validFs || (validFs && (isTreatAsMounted || isCleared)));
        });
        return isAllMounted;
    }

    std::string GetSingleEncryptionType(std::string ancestorDevNode) {
        auto childDevNodes = MediaManager::I().GetAllChildrens(ancestorDevNode);
        if (childDevNodes.empty())
            return MediaManager::I().GetVolumeByDev(ancestorDevNode).GetMediaTypeStr();
        auto encrTypesStrMap = std::map<mediaEnum, std::string>{
            { mediaEnum::BitLocker, "BitLocker (Password)" },
            { mediaEnum::Luks, "Luks (Password)" },
            { mediaEnum::FileVault, "FileVault (Password)" }
        };
        for (const auto &devNode : childDevNodes) {
            auto vol = MediaManager::I().GetVolumeByDev(devNode);
            auto encrType = vol.GetMediaType();
            if (encrTypesStrMap.count(encrType) > 0)
                return encrTypesStrMap.at(encrType);
        }
        return _mediaEnumMap.at(mediaEnum::InTheClear);
    }

    void UpdateMediaList(json11::Json::array mountPoints, std::string commonDevNode = "") {
        alwaysLogAsInfo(simple_format("[UpdateMediaList] Starting - mountPoints: %, commonDevNode: %",
                                mountPoints.size(), commonDevNode.empty() ? "EMPTY" : commonDevNode),
                0, mountPoints);

        json11::Json::array usb_dest;
        for (auto &mntPntObj : mountPoints) {
            auto mntPnt = mntPntObj.string_value();
            auto volume = MediaManager::I().GetVolumeByMount(mntPnt);
            auto devNode = volume.GetDevNode();
            if (devNode.empty() || IsExcludedDestination(volume)) {
                continue;
            }
            auto commonDevNode = volume._ancestor.empty() ? volume._parent : volume._ancestor;
            auto iter = _usbMap.find(commonDevNode);
            if (iter != _usbMap.end()) {
                if (std::find(iter->second.begin(), iter->second.end(), mntPnt) == iter->second.end())
                    iter->second.push_back(mntPnt);
            } else
                _usbMap.insert({ commonDevNode, std::vector<std::string>{ mntPnt } });
        }
        // FD-7991: not for a boot-time USB replugged while the popup is open — its mount points were
        // skipped above, this would list the disk anyway (with no mount point)
        if (!commonDevNode.empty() && !Utils::IsDirectoryMounted(commonDevNode) && !MediaManager::I().IsBootUsbDevice(commonDevNode)) {
            // no mount point found, so we manually add it here
            _usbMap.insert({ commonDevNode, {} });
        }

        for (auto iter = _usbMap.begin(); iter != _usbMap.end();) {
            auto devNode = iter->first;
            auto &mntPntsVec = iter->second;
            std::uint64_t size = 0;
            auto command = simple_format("lsblk %", devNode);
            std::string output;
            auto retVal = Utils::SimpleSpawn(command, output);
            if (retVal != 0) {
                alwaysLogAsInfo(simple_format("[UpdateMediaList] Device no longer exists: %, removing from map", devNode), 0, {});
                std::string selected = Filesystem::EnsurePathEnding(_selectedMountPoint);
                for (auto &mntPnt : mntPntsVec) {
                    if ((mntPnt == selected) && !_selectedMountPoint.empty() && _updateMediaCb) {
                        alwaysLogAsInfo(simple_format("[UpdateMediaList] Selected mount point % was removed, triggering callback", mntPnt), 0, {});
                        _updateMediaCb();
                        break;
                    }
                }
                iter = _usbMap.erase(iter);
                continue;
            }
            for (auto &mntPnt : mntPntsVec) {
                std::string cmd = simple_format("df -k '%' --output=avail | grep -E '[0-9]+'", ConvertPath(mntPnt));
                std::string output;
                auto ret = Utils::SimpleSpawn(cmd, output);
                size += (ret != 0) ? 0 : std::stoul(output);
            }
            auto vol = MediaManager::I().GetVolumeByDev(devNode + '1'); // hack for disk device name like /dev/sdb
            if (vol.IsEmpty())
                vol = MediaManager::I().GetVolumeByDev(devNode);
            auto label = (vol.GetLabel().substr(0, 4) == "Disk") ? "" : vol.GetLabel(); // skip if the label is DiskX
            auto partUuid = vol.GetHwid().substr(0, 10);
            usb_dest.push_back(json11::Json::object{
                    { "id", partUuid.empty() ? "Extended Drive" : partUuid },
                    { "label", label },
                    { "device_name", devNode },
                    { "size", double(size) }, // [SHOULD CHECK AGAIN] sometime size is calculated wrong
                    { "mounted", IsAllDevNodeMouted(devNode) },
                    { "encryptionType", GetSingleEncryptionType(devNode) } });
            iter++;
        }
        _mediaData = usb_dest;
        alwaysLogAsInfo("Detect media, info:", 0, usb_dest);
        // callback to send back data to UI
        if (_updateMediaCb) {
            if (_selectedMountPoint.empty())
                _updateMediaCb();
        }
    }

    void ListAvailableDestination() {
        using namespace std::placeholders;
        auto constexpr mountFailedWarning = "Failed to read/write the destination disk(s). Please fix the error then try again or use another USB disk.";

        json11::Json::array volumes;
        _detectVolume->InitDiskHandler(std::bind(&UsbMonitoring::UpdateMediaList, this, _1, _2));

        {
            auto media_list = MediaManager::I().GetMediaStatus()["mediaStatus"].array_items();
            json11::Json::array mpoints{};
            for (const auto &ele : media_list) {
                mpoints.push_back(ele["mount"].string_value());
            }
            alwaysLogAsInfo("ListAvailableDestination mount point", 0, mpoints);
            alwaysLogAsInfo("ListAvailableDestination media", 0, media_list);
        }
        // USB drives inserted while the hotplug listener was off (before the transfer
        // flow started) never produced a uevent — rebuild the model to pick them up.
        MediaManager::I().UpdateObjectModel();
        // USB drives inserted after boot but before the transfer flow started were mounted
        // read-only; a transfer destination must be mounted rw (same as the hotplug insert path).
        // Boot-time drives and the scan's own sources stay read-only (FD-7991).
        for (const auto &mntPnt : MediaManager::I().GetRoMountedUSB()) {
            if (IsExcludedDestination(MediaManager::I().GetVolumeByMount(Filesystem::EnsurePathEnding(mntPnt)))) {
                alwaysLogAsInfo(simple_format("keep boot-time/scan source USB read-only, mount point: %", mntPnt), 0, {});
                continue;
            }
            std::string err;
            MediaManager::I().RemountVolumeByMountPoint(mntPnt, err, false);
            if (!err.empty())
                alwaysLogAsError(simple_format("remount rw failed, mount point: %, error: %", mntPnt, err), 0, {});
        }
        _detectVolume->DoDetection();
        auto mountedUsb = MediaManager::I().GetRwMountedUSB();
        alwaysLogAsInfo("rw mounted usb list at PREPARE_TRANSFER", 0, mountedUsb);
        auto encryptedUsbDev = MediaManager::I().GetUnmountedUSBDeviceNode();
        if (mountedUsb.size() > 0) {
            volumes.insert(volumes.end(), mountedUsb.begin(), mountedUsb.end());
        }
        // encrypted (or unmountable) USBs plugged in before the transfer flow started:
        // list them with no mount point so the UI offers the unlock flow, same as an
        // encrypted USB inserted while the popup is open
        for (const auto &devNode : encryptedUsbDev) {
            if (MediaManager::I().IsBootUsbDevice(devNode))
                continue; // FD-7991: a locked USB attached at boot is not a destination either
            if (_usbMap.find(devNode) == _usbMap.end())
                _usbMap.insert({ devNode, {} });
        }
        UpdateMediaList(volumes);
    }
};

class VaultMonitoring : public MediaMonitoring {
public:
    VaultMonitoring() = default;
    ~VaultMonitoring() = default;
    json11::Json GetAvailableMediaList() override {
        return ValidateVaultServer();
    }
    json11::Json::object ListDestinationDirectoryTree(std::string url, std::string apiKey) {
        auto vault = Vault(url, apiKey);
        json11::Json::object retObject;
        json11::Json::array volumesData;
        json11::Json::object error;
        if (!vault.Validate(error)) {
            retObject["error_header"] = "Login failed";
            retObject["error_msg"] = "";
            retObject["logged_in"] = false;
            return retObject;
        }

        retObject["logged_in"] = true;
        json11::Json rootID = vault.GetRootFolder(error);
        json11::Json::object volData;
        volData["id"] = rootID["folder_id"].string_value();
        volData["isDir"] = true;
        volData["path"] = rootID["path"].string_value();
        volData["label"] = "root";
        volumesData.push_back(volData);

        retObject["volumes"] = volumesData;
        return retObject;
    }

private:
    /* Checks every configured integration and RECORDS what it found. It never writes the list:
     * the check takes seconds per server, and a profile that replaced the list meanwhile must not
     * be undone by the list this started from (FD-7929). What it reports back is the list as it
     * stands once the statuses are in. */
    json11::Json::object ValidateVaultServer() {
        json11::Json::object validateStatus;
        const auto vaults = Configuration::Instance()->GetVaultServers();
        if (vaults.empty()) {
            validateStatus["success"] = false;
            validateStatus["error"] = "Does not have any vault";
            return validateStatus;
        }

        std::vector<std::future<mdd::vault::ServerStatus>> checks;
        checks.reserve(vaults.size());
        for (const auto &configured : vaults) {
            checks.push_back(std::async(std::launch::async, mdd::vault::CheckServer,
                    configured[mdd::vault::kServerUrl].string_value(), configured[mdd::vault::kServerApiKey].string_value()));
        }
        std::vector<mdd::vault::ServerStatus> statuses;
        statuses.reserve(checks.size());
        for (auto &check : checks) {
            statuses.push_back(check.get());
        }
        Configuration::Instance()->RecordVaultStatus(statuses);

        const auto validated = Configuration::Instance()->GetVaultServers();
        json11::Json::array connectedVaults;
        std::copy_if(validated.begin(), validated.end(), std::back_inserter(connectedVaults), [](const json11::Json &server) {
            return server[mdd::vault::kServerLoggedIn].bool_value();
        });
        validateStatus["connected_vault_servers"] = connectedVaults;
        validateStatus["validated_vaults"] = validated;
        return validateStatus;
    }
};

class MonitoringManager {
    std::unique_ptr<UsbMonitoring> _usbMonitor;
    std::unique_ptr<VaultMonitoring> _vaultMonitor;
    std::string _fileType;
    std::unique_ptr<FileClassification> _fileClassification;
    json11::Json::array _srcRootTree;
    std::mutex _rescanMutex;
    std::atomic_bool _rescanPending{ false };

public:
    // scanPaths: ScanPath() of the scan being transferred; its drives are kept read-only (FD-7991)
    explicit MonitoringManager(json11::Json::array scanPaths = {}) :
            _fileType("clean") {
        // rw flag must be set before UsbMonitoring enumerates destinations —
        // MountDrive ignores its readonly argument and uses this flag
        MediaManager::I().SetMountRwFlag(true);
        _usbMonitor = std::make_unique<UsbMonitoring>(std::move(scanPaths));
        _vaultMonitor = std::make_unique<VaultMonitoring>();
        _usbMonitor->SetUpdateMediaCallback(std::bind(&MonitoringManager::SendAvailableMediaList, this));
    }

    ~MonitoringManager() {
        MediaManager::I().SetMountRwFlag(false);
    }

    void DetectUsbEjectedHandling(UpdateMediaFn callback, std::string mountPoint) {
        alwaysLogAsInfo(simple_format("[DetectUsbEjectedHandling] Setting up eject detection - mountPoint: %, callback: %",
                                mountPoint, callback ? "SET" : "NULL"),
                0, {});
        _usbMonitor->SetSelectedMountPoint(mountPoint);
        _usbMonitor->SetUpdateMediaCallback(callback);
    }

    json11::Json GetAvailableSrcAndDestDirectory(std::string uuid, bool isCleansing = false) {
        if (_fileClassification)
            _fileClassification.reset();
        _fileClassification = std::make_unique<ScannedFileClassfication>(uuid);
        _usbMonitor->StopDetectDstUSB();
        _srcRootTree = ListSourceDirectoryTree(uuid, isCleansing);
        _usbMonitor->StartDetectDstUSB();
        return json11::Json::object{
            { "clean_files", _srcRootTree },
            { "usb_dest", _usbMonitor->GetAvailableMediaList() },
            { "vault_servers", _vaultMonitor->GetAvailableMediaList().object_items() },
        };
    }

    json11::Json GetSelectedUsbDirectoryTree(std::string selectedDevice) {
        return _usbMonitor->ListDestinationDirectoryTree(selectedDevice);
    }

    json11::Json GetSelectedVaultDirectoryTree(std::string url, std::string apiKey) {
        auto vault = Configuration::Instance()->GetVault(url, apiKey);
        alwaysLogAsInfo("Vault Server: " + url, 0, {});
        json11::Json::object retObject{};
        if (vault["transfer_as_guest"].bool_value()) {
            json11::Json::array volumesData;
            json11::Json::object volData;
            volData["id"] = "";
            volData["isDir"] = true;
            volData["path"] = "";
            volData["label"] = "guest";
            volumesData.push_back(volData);
            retObject["volumes"] = volumesData;
        } else {
            retObject = _vaultMonitor->ListDestinationDirectoryTree(url, apiKey);
        }
        return retObject;
    }

    // FD-7991: one rescan at a time. A rescan takes ~2 s, and every Refresh handler holds the FSM
    // counter while it runs, so a burst of Refresh clicks used to queue a rescan per click and block
    // the next state change (e.g. reopening Transfer Clean Files) until all of them finished. Requests
    // that arrive during a rescan return at once (the caller sends the current list) and are folded
    // into one follow-up rescan by the thread already running.
    void RescanUsbDestinations() {
        if (!_usbMonitor)
            return;
        _rescanPending = true;
        while (true) {
            std::unique_lock<std::mutex> lock(_rescanMutex, std::try_to_lock);
            if (!lock.owns_lock())
                return; // the running rescan picks this request up
            while (_rescanPending.exchange(false))
                _usbMonitor->Rescan();
            lock.unlock();
            if (!_rescanPending) // a request that came in after the last exchange and failed try_lock
                return;
        }
    }

    void SendAvailableMediaList() {
        if (_vaultMonitor && _usbMonitor) {
            json11::Json::object payload;
            auto vault = _vaultMonitor->GetAvailableMediaList();
            payload["vault_servers"] = vault["validated_vaults"].array_items();
            auto media_list = _usbMonitor->GetAvailableMediaList().array_items();
            json11::Json::array usbs;
            for (int i = 0; i < media_list.size(); i++) {
                auto usb_obj = media_list[i].object_items();
                usb_obj["name"] = simple_format("USB %", i + 1);
                usbs.push_back(usb_obj);
            }
            payload["usb_dest"] = usbs; //_usbMonitor->GetAvailableMediaList();

            MsgServer::SendToAllConnection("RefreshMediaList", payload);
            return;
        }
        alwaysLogAsError(simple_format("is _vaultMonitor null: %, is _usbMonitor null: %", (_vaultMonitor == nullptr), (_usbMonitor == nullptr)), 0, {});
    }

    bool IsIncluded(std::string path) {
        return _fileClassification->IsIncluded(path, _fileType);
    }

    json11::Json DecryptAndMountUSB(json11::Json::object payload) {
        return _usbMonitor->DecryptAndMountUSB(payload);
    }

    json11::Json::array SetSelectTransferType(std::string fileType) {
        _fileType = fileType;
        return _srcRootTree; // Send it to UI to refresh source tree
    }

private:
    json11::Json::array ListSourceDirectoryTree(std::string uuid, bool isCleansing = false) {
        return GetRootOfSrc(uuid, isCleansing).array_items();
    }

    json11::Json GetRootOfSrc(std::string uuid, bool isCleansing = false) {
        auto scanPaths = GetScanPaths(uuid);
        return GetSubFolderAndFilesOfSrc(Utils::GetUniqueDiskScanPaths(scanPaths), isCleansing);
    }

    static void check_rw_with_retry(bool &rw_mountable, std::string &err, std::string path) {
        json11::Json::object tmp{ { "rw_mountable", rw_mountable }, { "err", err }, { "path", path } };
        alwaysLogAsInfo("[before validate] ValidateMountAsWritable", 0, tmp);
        {
            auto media_list = MediaManager::I().GetMediaStatus()["mediaStatus"].array_items();
            json11::Json::array mpoints;
            for (const auto &ele : media_list) {
                mpoints.push_back(ele["mount"].string_value());
            }
            alwaysLogAsInfo("[before validate] check_rw_with_retry mount point", 0, mpoints);
            alwaysLogAsInfo("[before validate] check_rw_with_retry media", 0, media_list);
        }

        rw_mountable = MediaManager::I().ValidateMountAsWritable(path, err);
        {
            auto media_list = MediaManager::I().GetMediaStatus()["mediaStatus"].array_items();
            json11::Json::array mpoints;
            for (const auto &ele : media_list) {
                mpoints.push_back(ele["mount"].string_value());
            }
            alwaysLogAsInfo("[after validate] check_rw_with_retry mount point", 0, mpoints);
            //alwaysLogAsInfo("[after validate] check_rw_with_retry media", 0, media_list);
        }
        json11::Json::object tmp1{ { "rw_mountable", rw_mountable }, { "err", err }, { "path", path } };
        alwaysLogAsInfo("[after validate] ValidateMountAsWritable", 0, tmp1);
        if (!rw_mountable) { /* debug log */
            {
                auto cmd = simple_format(R"END(fuser -m '%' | awk '{print $2}' | xargs -I {} ps -p {} -o pid,command)END", path);
                std::string output;
                auto ret = Utils::SimpleSpawn(cmd, output);
                if (ret == 0) {
                    alwaysLogAsInfo(cmd, 0, output);
                } else {
                    alwaysLogAsError(simple_format("% failed: %", cmd, ret), 0, output);
                }
            }

            {
                auto cmd = simple_format(R"END(fuser -m '%')END", path);
                std::string output;
                auto ret = Utils::SimpleSpawn(cmd, output);
                if (ret == 0) {
                    alwaysLogAsInfo(cmd, 0, output);
                } else {
                    alwaysLogAsError(simple_format("% failed: %", cmd, ret), 0, output);
                }
            }
        }
        return;
    }

    json11::Json GetSubFolderAndFilesOfSrc(std::vector<std::string> scanPaths, bool isCleansing = false) {
        alwaysLogAsInfo("scanPaths", 0, scanPaths);
        json11::Json::array folders;
        try {
            for (auto &path : scanPaths) {
                auto data = json11::Json::object{
                    { "id", path },
                    { "isDir", IsDir(path) },
                    { "label", Utils::LableForPath(path) },
                    { "hibernated", false }
                };
                // Check disk can be mount writable in case of cleansing
                if (isCleansing && Engine::Instance()->IsEngineKindActive(mdd::update::EngineKind::Archive)) {
                    const auto archive_engine_id = Engine::Instance()->ResolveCoreEngineId(mdd::update::EngineKind::Archive);
                    {
                        auto cmd = simple_format(R"END(fuser -m '%' | awk '{print $2}' | xargs -I {} ps -p {} -o pid,command)END", path);
                        std::string output;
                        auto ret = Utils::SimpleSpawn(cmd, output);
                        if (ret == 0) {
                            alwaysLogAsInfo(cmd, 0, output);
                        } else {
                            alwaysLogAsError(simple_format("% failed: %", cmd, ret), 0, output);
                        }
                    }

                    {
                        std::string devNode;
                        {
                            auto vol = MediaManager::I().GetVolumeByMount(Filesystem::EnsurePathEnding(path));
                            devNode = vol.GetDevNode();
                        }
                        auto cmd = simple_format(R"END(fuser -m '%' | awk '{print $2}' | xargs -I {} ps -p {} -o pid,command)END", devNode);
                        std::string output;
                        auto ret = Utils::SimpleSpawn(cmd, output);
                        if (ret == 0) {
                            alwaysLogAsInfo(cmd, 0, output);
                        } else {
                            alwaysLogAsError(simple_format("% failed: %", cmd, ret), 0, output);
                        }
                    }

                    {
                        auto cmd = simple_format(R"END(fuser -m '%')END", path);
                        std::string output;
                        auto ret = Utils::SimpleSpawn(cmd, output);
                        if (ret == 0) {
                            alwaysLogAsInfo(cmd, 0, output);
                        } else {
                            alwaysLogAsError(simple_format("% failed: %", cmd, ret), 0, output);
                        }
                    }
                    {
                        (void)UpdateService::Instance().Lifecycle().Disable(mdd::update::EngineId(archive_engine_id));
                        alwaysLogAsInfo("disable archive before check rw", 0, {});
                        {
                            auto cmd = simple_format("ps -aux | grep %", archive_engine_id);
                            std::string output;
                            auto ret = Utils::SimpleSpawn(cmd, output);
                            alwaysLogAsInfo(simple_format("archive state before wait, cmd %, ret: %", cmd, ret), 0, output);
                        }

                        auto IsArchiveDisable = [&archive_engine_id]() -> bool {
                            auto packages = UpdateEngineStat().array_items();
                            auto iter = std::find_if(packages.begin(), packages.end(), [&archive_engine_id](const auto &ele) -> bool { return ((archive_engine_id == ele["eng_id"].string_value()) && ele["active"].bool_value()); });
                            return (iter == packages.end());
                        };

                        auto start = high_resolution_clock::now();
                        if (false == WaitFor(10, 1, IsArchiveDisable).Wait()) {
                            alwaysLogAsError(simple_format("[NOK] IsArchiveDisable, timeout duration: % s", 10), 0, {});
                        } else {
                            auto stop = high_resolution_clock::now();
                            auto duration = duration_cast<seconds>(stop - start);
                            alwaysLogAsInfo(simple_format("[OK] IsArchiveDisable, waiting duration: % s", std::to_string(duration.count())), 0, {});
                        }
                        {
                            auto cmd = simple_format("ps -aux | grep %", archive_engine_id);
                            std::string output;
                            auto ret = Utils::SimpleSpawn(cmd, output);
                            alwaysLogAsInfo(simple_format("archive state after wait, cmd %, ret: %", cmd, ret), 0, output);
                        }
                    }
                }

                //     // {
                //     //         /* kill 7z, core will auto turn on again */
                //     //         auto cmd = simple_format("kill -9 $(ps -aux | grep 7z_13_linux | awk '{print $2}' | head -n 1)");
                //     //         std::string output;
                //     //         auto ret = Utils::SimpleSpawn(cmd, output);
                //     //         alwaysLogAsInfo(simple_format("kill 7z process, cmd %, ret: %", cmd, ret), 0, output);
                //     // }
                //     std::string err;
                //     bool rw_mountable = true;
                //     check_rw_with_retry(rw_mountable, err, path);
                //     if(!rw_mountable) {
                //         { /* debug log */
                //             auto cmd = simple_format(R"END(fuser -m '%' | awk '{print $2}' | xargs -I {} ps -p {} -o pid,command)END", path);
                //             std::string output;
                //             auto ret = Utils::SimpleSpawn(cmd, output);
                //             if (ret == 0){
                //                 alwaysLogAsInfo(cmd, 0, output);
                //             }
                //             else{
                //                 alwaysLogAsError(simple_format("% failed: %", cmd, ret), 0, output);
                //             }
                //         }
                //         {
                //             std::string jsonText;
                //             const std::string lsblkCMD = "lsblk -o MOUNTPOINT,UUID,PTUUID,LABEL,RO,TYPE -J";
                //             Utils::SimpleSpawn(lsblkCMD, jsonText);

                //             std::string parsedErr;
                //             auto parsed = json11::Json::parse(jsonText, parsedErr);
                //             if (parsedErr.size() > 0)
                //             {
                //                 alwaysLogAsError(simple_format("Failed to parse json, cmd %, output: %", lsblkCMD, jsonText), 0, {});
                //             }
                //             alwaysLogAsInfo(simple_format("can not mount rw, path: %", path), 0, parsed);
                //         }
                //         if(err.find("Please resume and shutdown Windows fully (no hibernation\nor fast restarting.)\n") != err.npos){
                //             err = simple_format("Windows is hibernated, threat removal is not allowed at %", path) ;
                //             data["hibernated"] = true;
                //             //FatalNotification(err).Action();
                //         }

                //         alwaysLogAsError(simple_format("can not mount rw path: %, error: %", path, err), 0, {});
                //     }
                //     data["rw_mountable"] = rw_mountable;
                //     data["error_msg"] = err;
                // }

                folders.push_back(data);
            }
        } catch (const std::exception &e) {
            alwaysLogAsError(e.what(), 0, "");
        }
        return folders;
    }
};
} // namespace TransferFiles
