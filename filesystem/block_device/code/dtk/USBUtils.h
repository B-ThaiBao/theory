#pragma once

#include <windows.h>
#include <string>
#include <functional>
#include <optional>
#include <set>

#include "MDDrivePhysicalDisk.h"
#include <Setupapi.h>
#include <winioctl.h>
#include <winioctl.h>
#include <cfgmgr32.h>
#include "sqlitedb.h"
#pragma comment(lib, "setupapi.lib")

namespace USBUtils {
    bool DeletePartitions(std::string physicalName);
    //json11::Json::array GetDiskInfo(); FD-2674
    bool DeletePartitionsByDiskpart(std::string physicalName);
	int get_physical_drive_number_fast(std::string_view s) noexcept;
    std::map<std::string, std::string> PhysicalToDosDrive();
    HANDLE OpenDrive(std::string path, bool buffered);
    bool JsonObjectContainedWithin(json11::Json::object smaller, json11::Json::object bigger);
    //std::vector<MDDrivePhysicalDisk> GetInfo(); FD-2674
    std::stringstream SimpleSpawn(std::string cmd);

    /*
     * Return the next unused drive letter from the system or NUL on error.
     */
	char GetUnusedDriveLetter(void);

	// Could have used a #define, but this is clearer
	BOOL GetDriveLetters(DWORD DriveIndex, char* drive_letters);

	// Removes all drive letters associated with the specific drive, and return
	// either the first or last letter that was removed, according to bReturnLast.
	char RemoveDriveLetters(DWORD DriveIndex, BOOL bReturnLast, BOOL bSilent);
}

struct VolumeInfo {
	std::string driveLetter;
	std::string friendlyName;
	std::string fileSystemType;
	std::string diskNumber;
	std::string partitionNumber;
};

std::string ComputeOtpWarning(const std::string &dos_drive, const std::string &serial,
		const std::string &deployment_id, const std::string &version,
		const std::string &status, const std::filesystem::path &temp_path);

namespace DriveUtils {
std::filesystem::path get_database_path(const std::string &p_serial_number);
bool delete_local_database(const std::string &p_serial_number);

    const std::filesystem::path DRIVE_OTP_DATABASE_PATH = std::filesystem::path("settings") / "drive.db3";
    std::map<std::string, std::string> PhysicalDriveLetterMap();
    //json11::Json::array GetAllMDDriveUSB();
    json11::Json::array GetDriveInfo(const std::set<std::string>& knownSerials = {});
	json11::Json::array GetBriefDriveInfo();
    json11::Json::array GetLogicalDiskInfo();
    /* FD-6681: GetDriveInfo and GetLogicalDiskInfo ask LogicalDrive's source, which a test replaces; these are the
     * app's default answers, from Windows (Win32_DiskDrive and Win32_LogicalDisk). */
    json11::Json::array GetDriveInfoFromWindows(const std::set<std::string>& knownSerials);
    json11::Json::array GetLogicalDiskInfoFromWindows();
#ifdef CREATORTEST // FD-6681.1: test build only; the Toolkit has no way to call this
    /* GetDriveInfoFromWindows unmounts an MD Drive's letters other than its NTFS one and letters one it does not know.
     * Set, it does neither: CreatorTest's real-drive suite reads the machine's drive list without changing any drive. */
    void SetDriveListReadsOnly(bool readsOnly);
#endif
    std::string GetNtfsDriveLetter(const json11::Json::array& logicalInfo, std::string driveLetterList);
    bool EnsureNtfsLetter(int diskNumber);
    std::string GetExt4DriveLetter(std::string device_id);
    // FD-6681: what GetExt4DriveLetter asks LogicalDrive's source by default: Paragon's `extmounter.exe /list`.
    std::string GetExt4DriveLetterFromExtmounter(const std::string &disk_number);
	std::string GetFat32DriveLetter(std::string device_id);
	// FD-7252: Return the "\\?\Volume{GUID}\" path of the FAT32/FAT partition
	// backing the physical device (e.g. "\\.\PHYSICALDRIVE2"). Works whether
	// or not that partition has a drive letter -- Windows still surfaces
	// unmounted volumes via the mount manager, so CreateFileW against the
	// returned path opens files on the FAT partition without ever needing
	// to assign a drive letter. Empty string if no matching FAT volume.
	std::string GetFat32VolumePath(std::string device_id);
	void MountFat32Partition(std::string device_id);
	void UmountFat32Partition(std::string device_id);
	std::vector<VolumeInfo> GetFAT32RemovableVolumesInfo();
	VolumeInfo ParseVolumeInfo(const std::string& volumeInfoString);
	std::string GetDeviceID(DEVINST devinst);
	DEVINST GetDriveDevInstance(long device_number);
	bool EjectDrive(const std::string &device_path);
    OTPDatabase& GetDTKOTPDatabase();

	bool IsValidUSBVendor(const std::string &vendor);
	}
