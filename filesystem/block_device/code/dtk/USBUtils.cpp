#include "precomp.h"
#include "USBUtils.h"
#include "PredefinedUSBs.h"
#include "utils.h"
#include "string_utils.h"
#include "LogicalDisk.h"

std::mutex LogicalDrive::diskpart_mutex;
#include "msapi_utf8.h"
#include "sqlitedb.h"
#include "Fusion/Fusion.h"
#include "USBUtils.h"

//#include <windows.h>
#include <Unknwn.h>
#include <InitGuid.h>
#include <openssl/rand.h>

#include <vds.h>
#include <winioctl.h>
#include <Ntddvol.h>
#include <bitset>
#include <atlcomcli.h>
#include <filesystem>
#include <fstream>
#include <regex>
#include <vector>
#include <boost/algorithm/string.hpp>
#include "MatchPatterns.h"
#include <string_view>
#include <charconv>
#include <mutex>
#include <atomic>

namespace fs = std::filesystem;
extern bool g_no_ui;
struct DiskVolume {
	std::string disk;
	std::string volume;
	std::string size;
	std::string drive;
};

//using namespace string_utils;

class AutoHandle : public Closer<HANDLE, decltype(CloseHandle), &CloseHandle, INVALID_HANDLE_VALUE> { using Closer::Closer; };

using namespace std;

enum class ProcessPartitionsActions {
    doNothing,
    deletePartitions
};

namespace USBUtils {
#define safe_strlen(str) ((((char*)(str))==NULL)?0:strlen(str))

    std::map<std::string, std::string> PhysicalToDosDrive()
    {
        std::map<std::string, std::string> ret;
        bitset<32> logicalDrives(GetLogicalDrives());
        for (char logicalDrive = 'A'; logicalDrive <= 'Z'; ++logicalDrive)
        {
            if (!logicalDrives[logicalDrive - 'A'])
                continue;

            auto drive = string(R"(\\.\)") + logicalDrive + ":";
            AutoHandle h = CreateFile(string_cast<wstring>(drive).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                NULL, OPEN_EXISTING, 0, NULL);

            if (!h.isValid())
                continue;

            DWORD bytesReturned;
            VOLUME_DISK_EXTENTS vde;
            if (!DeviceIoControl(h, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, NULL, 0, &vde, sizeof(vde), &bytesReturned, NULL))
                continue;

            if (vde.NumberOfDiskExtents <= 0)
                continue;

            ret.insert(make_pair(simple_format(R"(\\?\PhysicalDrive%)", vde.Extents[0].DiskNumber), simple_format("%:", logicalDrive)));
        }

        return ret;
    }

    bool ProcessPartitions(std::function<ProcessPartitionsActions(json11::Json::object)> performAction)
    {
        // Setting up COM interface
        if (FAILED(CoInitializeEx(NULL, COINIT_APARTMENTTHREADED)))
            return false;

        // Setting up COM Security
        CoInitializeSecurity(NULL, -1, NULL, NULL, RPC_C_AUTHN_LEVEL_CONNECT, RPC_C_IMP_LEVEL_IMPERSONATE, NULL, 0, NULL);

        // Creating interface to Virtual Disk Service (VDS)
        CComPtr<IVdsServiceLoader> vdsServiceLoader;
        if (FAILED(vdsServiceLoader.CoCreateInstance(CLSID_VdsLoader, NULL, CLSCTX_LOCAL_SERVER | CLSCTX_REMOTE_SERVER)))
            return false;

        // Loading Virtual Disk Service (VDS)
        CComPtr<IVdsService> vdsService;
        if (FAILED(vdsServiceLoader->LoadService(NULL, &vdsService)))
            return false;

        // Waiting for Virtual Disk Service (VDS) to startup
        if (FAILED(vdsService->WaitForServiceReady()))
            return false;

        // Finding VDS Providers
        CComPtr<IEnumVdsObject> enumVdsProviders;
        if (FAILED(vdsService->QueryProviders(VDS_QUERY_SOFTWARE_PROVIDERS, &enumVdsProviders)))
            return false;

        ULONG fetched;
        CComPtr<IUnknown> unknown;
        while (enumVdsProviders->Next(1, &unknown, &fetched) == S_OK)
        {
            // Get VDS Provider interface
            CComPtr <IVdsProvider> vdsProvider;
            if (FAILED(unknown.QueryInterface(&vdsProvider)))
                return false;

            unknown.Release();

            // Finding VDS SW Provider
            CComPtr <IVdsSwProvider> vdsSwProvider;
            if (FAILED(vdsProvider->QueryInterface(&vdsSwProvider)))
                return false;

            // Getting VDS Packs
            IEnumVdsObject* enumVdsPacks;
            if (FAILED(vdsSwProvider->QueryPacks(&enumVdsPacks)))
                return false;

            CComPtr<IUnknown> vdsPacksUnknown;
            while (enumVdsPacks->Next(1, &vdsPacksUnknown, &fetched) == S_OK)
            {
                // Getting VDS Pack Interface
                CComPtr <IVdsPack> vdsPack;
                if (FAILED(vdsPacksUnknown.QueryInterface(&vdsPack)))
                    return false;

                vdsPacksUnknown.Release();

                // Getting VDS Disks
                CComPtr <IEnumVdsObject> enumVdsDisks;
                if (FAILED(vdsPack->QueryDisks(&enumVdsDisks)))
                    return false;

                CComPtr<IUnknown> disksUnknown;
                while (enumVdsDisks->Next(1, &disksUnknown, &fetched) == S_OK)
                {
                    // Getting VDS Disk
                    CComPtr <IVdsDisk> vdsDisk;
                    if (FAILED(disksUnknown.QueryInterface(&vdsDisk)))
                        return false;

                    disksUnknown.Release();

                    // Getting VDS Disk Properties
                    VDS_DISK_PROP diskProp;
                    if (FAILED(vdsDisk->GetProperties(&diskProp)))
                        return false;

                    // Getting VDS Disk Advanced Interface
                    CComPtr<IVdsAdvancedDisk> vdsAdvancedDisk;
                    if (FAILED(vdsDisk->QueryInterface(&vdsAdvancedDisk)))
                        return false;

                    json11::Json::object info{
                        {"PhysicalName", string_cast<std::string>(diskProp.pwszName)},
                        {"AdaptorName", string_cast<std::string>(diskProp.pwszAdaptorName)},
                        {"FriendlyName", string_cast<std::string>(diskProp.pwszFriendlyName)},
                        {"DevicePath", string_cast<std::string>(diskProp.pwszDevicePath)}
                    };

                    auto action = performAction(info);
                    if (action == ProcessPartitionsActions::deletePartitions)
                    {
                        VDS_PARTITION_PROP* vdsPartitionProperty;
                        LONG vdsPartitionPropertySize;
                        if (vdsAdvancedDisk->QueryPartitions(&vdsPartitionProperty, &vdsPartitionPropertySize) == S_OK)
                        {
                            // if not S_OK there are prob no partitions
                            for (int i = 0; i < vdsPartitionPropertySize; ++i)
                            {
                                auto result = vdsAdvancedDisk->DeletePartition(vdsPartitionProperty[i].ullOffset, TRUE, TRUE);
                                // return instantly if VDS deletes first partition failed. It will be handled by Diskpart
                                if (FAILED(result))
                                {
                                    return false;
                                }
                            }
                            CoTaskMemFree(vdsPartitionProperty);
                        }
                    }
                    CoTaskMemFree(diskProp.pwszDiskAddress);
                    CoTaskMemFree(diskProp.pwszName);
                    CoTaskMemFree(diskProp.pwszFriendlyName);
                    CoTaskMemFree(diskProp.pwszDevicePath);

                    // only delete one drive at a time
                    if (action == ProcessPartitionsActions::deletePartitions)
                        return true;
                }
            }
        }

        return true;
    }

    bool DeletePartitions(std::string physicalName)
    {
        auto performAction = [physicalName](json11::Json::object drive) {
            auto test = drive["PhysicalName"].string_value();
            if (physicalName == drive["PhysicalName"].string_value()) {
                return ProcessPartitionsActions::deletePartitions;
            }
            return ProcessPartitionsActions::doNothing;
        };

        return ProcessPartitions(performAction);
    }

    /*Fix for FD-1922: Clean USB partition by diskpart script*/
    bool DeletePartitionsByDiskpart(std::string physicalName)
    {
        std::lock_guard<std::mutex> lock(LogicalDrive::diskpart_mutex);

		logWrite(LogLevel::info, 0, "[DeletePartitionsByDiskpart] physicalName", physicalName);
        string sucessfulMessage = "DiskPart succeeded in cleaning the disk";
        string cmd = "powershell.exe -ExecutionPolicy Bypass -File scripts\\clean-usb.ps1 " + physicalName.substr(physicalName.find_first_of("0123456789"));
		auto output = Utils::SimpleSpawn(cmd).value();
		logWrite(LogLevel::info, 0, "[DeletePartitionsByDiskpart] output", output);
		return output.find(sucessfulMessage) != std::string::npos;
    }

    int get_physical_drive_number_fast(std::string_view s) noexcept {
		constexpr size_t num_pos = sizeof("\\\\?\\PhysicalDrive") - 1;

		if (s.size() <= num_pos)
			return -1;

		int value = 0;
		auto [ptr, ec] = std::from_chars(
				s.data() + num_pos,
				s.data() + s.size(),
				value);

		if (ec != std::errc())
			return -1;

		return value;
	}

    inline int SimpleSpawn(std::string cmd, std::string& output)
    {
        FILE* pipe = _popen(cmd.c_str(), "rt");
        if (pipe != NULL) {
            char line[256];
            output = "";
            while (fgets(line, sizeof(line), pipe) != NULL)
                output += line;
        }
        else
            return errno;

        return _pclose(pipe);
    }

    json11::Json ToJson(string s, bool arrayAllBraces = false)
    {
        using namespace json11;

        if (s.empty())
            return Json(nullptr);

        if (stricmp(s, "false") == 0)
            return Json(false);

        if (stricmp(s, "true") == 0)
            return Json(true);

        {	// try if json can nicely parse

            string err;
            auto parsed = json11::Json::parse(s, err);
            if (err.empty())
                return parsed;
        }

        if (arrayAllBraces && (s[0] == '{' && s[s.length() - 1] == '}') || (s[0] == '(' && s[s.length() - 1] == ')'))
        {
            // if it is bookend-ed and can be parsed into array

            auto altered = s;
            altered[0] = '[';
            altered[altered.length() - 1] = ']';

            string err;
            auto parsed = json11::Json::parse(altered, err);
            if (err.empty())
                return parsed;
        }

        return Json(s);		// make a string
    }

    std::stringstream SimpleSpawn(std::string cmd)
    {
        string output;
        int error = SimpleSpawn(cmd, output);
        std::stringstream ss(output);
        return std::move(ss);
    }

    enum class ToJsonStrategy {
        SpacedColumnHeaders			// First line is column names spaced out with data line having same spacing; attempts to json all fields including array
    };

    json11::Json ToJson(stringstream ss, ToJsonStrategy, json11::Json::object strategeyInfo = {})
    {
        // find title offset from first line
        vector<pair<string, int>> titles;
        {
            string title;
            std::getline(ss, title);

            for (size_t pos = 0, end = 0; ; pos = end) {
                string field = title.substr(pos);
                end = field.find_first_of(' ');
                end = field.find_first_not_of(' ', end);

                if (end == string::npos)
                    break;

                end += pos;
                field = trim(title.substr(pos, end - pos));

                titles.push_back(make_pair(field, end));
            }
        }

        json11::Json::array rows;

        while (!ss.eof()) {
            string line;
            std::getline(ss, line);

            if (trim(line).empty())
                break;

            json11::Json::object row;
            {
                size_t next = 0;
                for (auto title : titles) {
                    auto json = ToJson(trim(line.substr(next, title.second - next)), true);
                    if (!json.is_null())
                        row[title.first] = json;
                    next = title.second;
                }
            }

            rows.push_back(row);
        }

        return rows;
    }

    json11::Json::object ToJsonObject(json11::Json::array array, string key)
    {
        json11::Json::object object;
        for (auto el : array)
        {
            auto arrayObject = el.object_items();
            auto value = arrayObject[key].string_value();
            arrayObject.erase(key);
            object[value] = arrayObject;
        }
        return object;
    }

    /*json11::Json::array DriveList()
    {
        auto ss = SimpleSpawn("wmic diskdrive list");
        return ToJson(std::move(ss), ToJsonStrategy::SpacedColumnHeaders).array_items();
    }*/

    /*json11::Json::array GetDiskInfo() //FD-2674
    {
        json11::Json::array drives;
        auto performAction = [&drives](json11::Json::object drive) {
            drives.push_back(drive);
            return ProcessPartitionsActions::doNothing;
        };
        if (!ProcessPartitions(performAction))
            return {};

        auto dosDisks = PhysicalToDosDrive();
        auto driveList = ToJsonObject(DriveList(), "DeviceID");

        for (auto& driveRef : drives)
        {
            auto drive = driveRef.object_items();
            auto physicalName = drive["PhysicalName"].string_value();

            if (dosDisks.count(physicalName) > 0)
                drive["DosDrive"] = dosDisks[physicalName];

            physicalName = s2upper(simple_format(R"(\\.\%)", physicalName.substr(4)).c_str());
            if (driveList.count(physicalName) > 0) {
                auto list = driveList[physicalName].object_items();
                drive.insert(list.begin(), list.end());
            }

            driveRef = drive;
        }
        return drives;
    }*/


    HANDLE OpenDrive(std::string path, bool buffered)
    {
        using namespace std;
        if (path.length() < 5 || path[0] != '\\' || path[1] != '\\' || path[3] != '\\')
            return INVALID_HANDLE_VALUE;

        //  | FILE_SHARE_WRITE
        auto h = CreateFile(string_cast<wstring>(path).c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, NULL, OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL | (buffered ? 0 : FILE_FLAG_NO_BUFFERING | FILE_FLAG_WRITE_THROUGH), NULL);

        if (h == INVALID_HANDLE_VALUE)
            return h;

        DWORD dw;
        if (DeviceIoControl(h, FSCTL_ALLOW_EXTENDED_DASD_IO, NULL, 0, NULL, 0, &dw, NULL)) {
            CloseHandle(h);
            return INVALID_HANDLE_VALUE;
        }
        return h;
    }

    bool JsonObjectContainedWithin(json11::Json::object smaller, json11::Json::object bigger)
    {
        for (auto prop : smaller)
        {
            if (bigger.count(prop.first) <= 0 || bigger[prop.first] != prop.second)
                return false;
        }

        return true;
    }

    /*std::vector<MDDrivePhysicalDisk> GetInfo() //FD-2674
    {
        using namespace std;
        json11::Json::array driveList = USBUtils::GetDiskInfo();

        std::string err;
        auto json = json11::Json::parse(_approvedDrives, err);
        if (!err.empty()) {
            return {};
        }
        auto approvedDrives = json.array_items();

        std::vector<MDDrivePhysicalDisk> drive_usbs;
        for (auto drive : driveList)
        {
            for (auto approvedDrive : approvedDrives)
            {
                if (JsonObjectContainedWithin(approvedDrive.object_items(), drive.object_items()))
                {
                    drive_usbs.push_back(MDDrivePhysicalDisk(drive));
                }
            }
        }
        return drive_usbs;
    }*/

 /*
 * Return the next unused drive letter from the system or NUL on error.
 */
    char GetUnusedDriveLetter(void)
    {
        DWORD size;
        char drive_letter, * drive, drives[26 * 4 + 1];	/* "D:\", "E:\", etc., plus one NUL */

        size = GetLogicalDriveStringsA(sizeof(drives), drives);
        if (size == 0) {
            ////uprintf("GetLogicalDriveStrings failed: %s", WindowsErrorString());
            return 0;
        }
        if (size > sizeof(drives)) {
            ////uprintf("GetLogicalDriveStrings: Buffer too small (required %d vs. %d)", size, sizeof(drives));
            return 0;
        }

        for (drive_letter = 'C'; drive_letter <= 'Z'; drive_letter++) {
            for (drive = drives; *drive; drive += safe_strlen(drive) + 1) {
                if (!isalpha(*drive))
                    continue;
                if (drive_letter == (char)toupper((int)*drive))
                    break;
            }
            if (!*drive)
                break;
        }

        return (drive_letter > 'Z') ? 0 : drive_letter;
    }

	// Removes all drive letters associated with the specific drive, and return
	// either the first or last letter that was removed, according to bReturnLast.
	char RemoveDriveLetters(DWORD DriveIndex, BOOL bReturnLast, BOOL bSilent)
	{
		int i, len;
		char drive_letters[27] = { 0 }, drive_name[4] = "#:\\";

		auto drive_index_letters = DriveUtils::PhysicalDriveLetterMap();
		logWrite(LogLevel::info, 0, "[RemoveDriveLetters] drive_index_letters", drive_index_letters);
		std::string physical_drive = simple_format(R"(\\?\PhysicalDrive%)", DriveIndex);
		auto iter = drive_index_letters.find(physical_drive);
		if (iter != drive_index_letters.end()) {
			auto letters = iter->second;
			for (int i = 0; i < letters.size(); i++) {
				if (isalpha(letters[i])) {
					drive_letters[i] = letters[i];
				}
			}
		}

		if (drive_letters[0] == 0) {
			//suprintf("No drive letter was assigned...");
			return GetUnusedDriveLetter();
		}
		len = (int)strlen(drive_letters);
		if (len == 0)
			return 0;

		// Unmount all mounted volumes that belong to this drive
		for (i = 0; i < len; i++) {
			drive_name[0] = drive_letters[i];
			// DefineDosDevice() cannot have a trailing backslash...
			drive_name[2] = 0;
			DefineDosDeviceA(DDD_REMOVE_DEFINITION, drive_name, NULL);
			// ... but DeleteVolumeMountPoint() requires one. Go figure...
			drive_name[2] = '\\';
			if (!DeleteVolumeMountPointA(drive_name)) {
				logError(simple_format("[RemoveDriveLetters] Failed to delete mountpoint %: %", drive_name, GetLastError()), 0);
			}
		}
		return drive_letters[bReturnLast ? (len - 1) : 0];
	}

}

namespace DriveUtils {
    static json11::Json GetPhysicalUSBDiskDrive()
    {
        // This command return object instead of array when there is only one USB
        // auto cmd = R"(Get-CimInstance Win32_DiskDrive | Where-Object {$_.InterfaceType -like 'USB'} | ConvertTo-Json)";
        auto cmd = R"(Get-CimInstance Win32_DiskDrive | ConvertTo-Json)";
        auto res = Utils::PowerShell(cmd);
        if (!res.has_value()) {
            return json11::Json();
        }
        auto devices = Utils::ParseJson(res.value()).value_or(json11::Json{}).array_items();
        json11::Json::array usbs;
        for (const auto& device : devices) {
            if (device["InterfaceType"].string_value() == "USB") {
                usbs.push_back(device);
            }
        }
        return usbs;
    }

    std::map<std::string, std::string> PhysicalDriveLetterMap()
    {
        struct RaiiHandler {
            HANDLE _handle = INVALID_HANDLE_VALUE;
            ~RaiiHandler() {
                if (_handle != INVALID_HANDLE_VALUE) {
                    CloseHandle(_handle);
                }
            }
        };
        std::map<std::string, std::string> ret;
        std::bitset<32> logicalDrives(GetLogicalDrives());
        for (char logicalDrive = 'A'; logicalDrive <= 'Z'; ++logicalDrive)
        {
            if (!logicalDrives[logicalDrive - 'A'])
                continue;

            auto drive = string_cast<std::wstring>(simple_format(R"(\\.\%:)", logicalDrive));
            RaiiHandler handle;
            handle._handle = CreateFileW(
                drive.c_str(),
                GENERIC_READ,
                FILE_SHARE_READ | FILE_SHARE_WRITE,
                NULL,
                OPEN_EXISTING,
                0,
                NULL
            );

            if (handle._handle == INVALID_HANDLE_VALUE) {
                std::string message = std::system_category().message(GetLastError());
                //throw std::logic_error(message); //maybe cannot create file in network share folder because of access denied
                continue;
            }

            DWORD bytesReturned;
            VOLUME_DISK_EXTENTS vde;
            if (!DeviceIoControl(handle._handle, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, NULL, 0, &vde, sizeof(vde), &bytesReturned, NULL))
                continue;

            if (vde.NumberOfDiskExtents <= 0)
                continue;

            std::string physical_drive = simple_format(R"(\\?\PhysicalDrive%)", vde.Extents[0].DiskNumber);
            std::string drive_letter = simple_format("%:", logicalDrive);
            auto [iter, success] = ret.insert(std::make_pair(physical_drive, drive_letter));
            if (!success)
                //this logical drive letter belong to partition 2 (FAT32) and 3 (ext4)
                iter->second = iter->second + '|' + drive_letter;
        }
        return ret;
    }

    bool IsValidUSBVendor(const std::string& vendor)
    {
        //return true;
        logWrite(LogLevel::info, 0, "[IsValidUSBVendor], vendor", vendor);
        constexpr std::array<const char*, 7> driveVendors = { "OPSWAT", "Opswat", "Kanguru", "KINGSTON", "Linux File-Stor Gadget USB Device", "MD Drive", "QEMU QEMU HARDDISK USB Device"};
        auto match = std::find_if(driveVendors.begin(), driveVendors.end(), [vendor](const char* driveVendor) {
            return vendor.find(driveVendor) != std::string::npos;
        });
        return (match != driveVendors.end());
    }

    static std::optional<std::string> GetUSBDeploymentID(const std::string& serial_number)
    {
        /*auto drivelicense = std::filesystem::current_path() / "drive-license/drivelicense.exe";
        auto deployment_id = Utils::SimpleSpawn(simple_format("% % %", drivelicense, "usb", serial_number));
        if (!deployment_id.has_value()) {
            return std::nullopt;
        }
        return trim(deployment_id.value());*/

        /* FD-7796: serial_number originates from Win32 device enumeration but
           reaches _popen -> cmd.exe unquoted, so a serial containing a shell
           metacharacter (` & | > < ^ " ` etc.) becomes an arbitrary-command
           execution primitive on the toolkit host. Windows USB serials are
           always printable ASCII from a small alphabet; anything outside that
           alphabet cannot be a real device serial, so we refuse to spawn on
           it instead of trying to quote around cmd.exe's parser quirks. */
        auto is_safe = [](const std::string& s) {
            if (s.empty() || s.size() > 128) return false;
            for (char c : s) {
                unsigned char u = static_cast<unsigned char>(c);
                if (!std::isalnum(u) && c != '_' && c != '-' && c != '.') return false;
            }
            return true;
        };
        if (!is_safe(serial_number)) {
            logWrite(LogLevel::warn, 0,
                simple_format("GetUSBDeploymentID: rejecting unsafe serial: %", serial_number), {});
            return std::nullopt;
        }

        auto exePath = std::filesystem::current_path() / "tools" / "GetDeploymentID.exe";
        // Quote the exe path so a Program Files-style path with spaces still
        // resolves. The serial is validated above and needs no quoting.
        auto deployment_id = Utils::SimpleSpawn(simple_format("\"%\" %", exePath.string(), serial_number));
        if (!deployment_id.has_value()) {
            return std::nullopt;
        }
        auto temp = deployment_id.value();
        return trim(deployment_id.value());
    }

  //  json11::Json::array GetAllMDDriveUSB()
  //  {
  //      json11::Json::array MDDriveUSBs;
  //      auto USBDrives = DriveUtils::GetPhysicalUSBDiskDrive().array_items();
		//std::cout << "++++++++USBDrives 1: " << json11::Json(USBDrives).dump() << std::endl;
  //      auto physical2letter = DriveUtils::PhysicalDriveLetterMap();
  //      for (const auto& USBDrive : USBDrives) {
		//	std::cout << "++++++++USBDrives: " << json11::Json(USBDrives).dump() << std::endl;
		//	if (!IsMDDriveSerial(USBDrive["SerialNumber"].string_value(), USBDrive["Model"].string_value())) {
  //              continue;
  //          }
  //          auto USBObject = USBDrive.object_items();
  //          auto raw_physical_code_name = USBObject.at("DeviceID").string_value();
  //          // Windows can only open \\?\PhysicalDrive...
  //          auto real_physical_code_name = string_utils::replace(raw_physical_code_name, R"(\\.\PHYSICALDRIVE)", R"(\\?\PhysicalDrive)");
  //          auto letter_iter = physical2letter.find(real_physical_code_name);
  //          if (letter_iter == physical2letter.end()) {
  //              continue;
  //          }
  //          USBObject["DeploymentID"] = GetUSBDeploymentID(USBDrive["SerialNumber"].string_value()).value_or("");
  //          USBObject["DeviceID"] = real_physical_code_name;
  //          USBObject["LogicalDrives"] = letter_iter->second;
  //          MDDriveUSBs.push_back(USBObject);
  //      }
  //      return MDDriveUSBs;
  //  }

    bool IsValidDriveForFlashing(json11::Json driveInfo){

        if (!DriveUtils::IsValidUSBVendor(driveInfo["Model"].string_value())) {
			logWrite(LogLevel::info, 0, "IsValidDriveForFlashing failed, invalid vendor", driveInfo["Model"].string_value());
			return false;
		}

        if (driveInfo["InterfaceType"].string_value() == "USB") {
			logWrite(LogLevel::info, 0, "IsValidDriveForFlashing, InterfaceType USB", driveInfo["InterfaceType"].string_value());
			return true;
        }

        if (driveInfo["MediaType"].string_value().find("External") != std::string::npos) {
			logWrite(LogLevel::info, 0, "IsValidDriveForFlashing, MediaType External", driveInfo["MediaType"].string_value());
			return true;
		}

		return false;
    }

#ifdef CREATORTEST // FD-6681.1: test build only; the Toolkit has no way to call this
    namespace {
        std::atomic_bool g_drive_list_reads_only{ false };
    }
    void SetDriveListReadsOnly(bool readsOnly) { g_drive_list_reads_only = readsOnly; }
    static bool DriveListMayChangeDrives() { return !g_drive_list_reads_only; }
#else
    static bool DriveListMayChangeDrives() { return true; }
#endif

    std::string ExtractOnlyNTFSPartition(std::string driveLetterList)
    {
        //DTK-53: Unmount the partitions which are not NTFS to release the letters to use for multiple drives.
        auto logicalDrives = split(driveLetterList, '|');
        if (logicalDrives.size() == 1)
        {
            //The letter list only has 1 letter of NTFS partition that was mounted (by windows or mount-usb-volume.ps1 script)
            return driveLetterList;
        }
        auto dosDrive = DriveUtils::GetNtfsDriveLetter(LogicalDrive::Instance().GetLogicalDiskInfo(), driveLetterList);
		if (!g_no_ui && DriveListMayChangeDrives()) {
			logicalDrives.erase(std::remove(logicalDrives.begin(), logicalDrives.end(), dosDrive), logicalDrives.end());
			for (auto &driveLetter : logicalDrives) {
				driveLetter += "\\";
				//Unmount mounted letter
				DeleteVolumeMountPointW(s2ws(driveLetter).c_str());
			}
		}

		return dosDrive;
    }

    json11::Json scsi_device() {
        //auto ss = USBUtils::SimpleSpawn("wmic path Win32_SCSIControllerDevice get Antecedent, Dependent /format:csv");
		//FD-2674 powershell command
		auto ss = USBUtils::SimpleSpawn(R"(powershell -Command "(\"`n\" + (Get-WmiObject Win32_SCSIControllerDevice | Select-Object __SERVER, Antecedent, Dependent  | ConvertTo-Csv -NoTypeInformation -Delimiter ',' | Out-String | ForEach-Object {$_ -replace '\"',''}).TrimEnd()))");
		//logMessage(simple_format("[scsi_device] raw output: %", ss.str()));
        auto jsonOutput = Utils::CsvToJson_1(ss);
        if (!jsonOutput.has_value()) {
            logError("[scsi_device] Failed to convert csv to json", 0);
            return json11::Json::array();
        }
        logWrite(LogLevel::info, 0, "[scsi_device] json output", jsonOutput.value());
        return jsonOutput.value();
    }

bool EnsureNtfsLetter(int diskNumber)
{
	if (diskNumber < 0)
		return false;

	/* FD-8117: on a host that does not mount new volumes, partition 1 comes up IsOffline with its
	   volume reporting FileSystemType "Unknown" (measured in FD-7695), so the NTFS filter below never
	   matched it: the drive showed as "Not installed" and was left out of the support package list.
	   Clear the offline flag first -- only on partition 1 with the MDD layout's MBR type 0x07 -- and
	   give Windows up to 5s to mount the filesystem; then the letter is assigned as before. */
	auto script = simple_format(
		"$ErrorActionPreference='SilentlyContinue'; $r=''; "
		"$p1 = Get-Partition -DiskNumber % -PartitionNumber 1; "
		"if ($p1 -and $p1.IsOffline -and $p1.MbrType -eq 7) { "
		"Set-Partition -DiskNumber % -PartitionNumber 1 -IsOffline $false; $r+='online;'; "
		"for ($i = 0; $i -lt 10; $i++) { if ((Get-Partition -DiskNumber % -PartitionNumber 1 | Get-Volume).FileSystemType -eq 'NTFS') { break }; Start-Sleep -Milliseconds 500 } }; "
		"$p = Get-Partition -DiskNumber % | Where-Object { -not $_.DriveLetter -and (($_ | Get-Volume -ErrorAction SilentlyContinue).FileSystemType -eq 'NTFS') } | Select-Object -First 1; "
		"if ($p) { Add-PartitionAccessPath -DiskNumber % -PartitionNumber $p.PartitionNumber -AssignDriveLetter | Out-Null; $r+='assigned' } else { $r+='noop' }; $r",
		diskNumber, diskNumber, diskNumber, diskNumber, diskNumber);

	auto output = Utils::PowerShell(script);
	if (!output.has_value()) {
		logError(simple_format("[EnsureNtfsLetter] failed to assign letter for disk %", diskNumber), 0);
		return false;
	}
	logWrite(LogLevel::info, 0, simple_format("[EnsureNtfsLetter] disk % result", diskNumber), output.value());
	/* "online" alone also counts: with automount on, Windows letters the volume itself once it is
	   online, and the caller must re-read the letters either way. */
	return output.value().find("assigned") != std::string::npos || output.value().find("online") != std::string::npos;
}

json11::Json::array GetDriveInfo(const std::set<std::string>& knownSerials)
{
	return LogicalDrive::ListPhysicalDrives(knownSerials); // FD-6681: GetDriveInfoFromWindows unless a test replaced it
}

json11::Json::array GetDriveInfoFromWindows(const std::set<std::string>& knownSerials)
{
	//auto ss = USBUtils::SimpleSpawn("wmic diskdrive get mediaType,model,deviceID,serialNumber,interfaceType,size,partitions,pnpdeviceid /format:csv");
	//FD-2674 powershell command
	auto ss = USBUtils::SimpleSpawn(R"(powershell -Command "(\"`n\" + (Get-WmiObject Win32_DiskDrive | Select-Object SystemName, DeviceID, InterfaceType, MediaType, Model, Partitions, PNPDeviceID, SerialNumber, Size | ConvertTo-Csv -NoTypeInformation -Delimiter ',' | Out-String | ForEach-Object {$_ -replace '\"',''}).TrimEnd())"")");
	//logMessage(simple_format("[diskdrive] raw output: %", ss.str()));
	auto jsonOutput = Utils::CsvToJson(ss);
	if (!jsonOutput.has_value()) {
		logError("[diskdrive] Failed to convert csv to json", 0);
		return json11::Json::array();
	}
	//logWrite(LogLevel::info, 0, "[diskdrive] json output", jsonOutput.value());
	auto driveInfoList = jsonOutput.value().array_items();
	/* scsi */
	auto scsi_devices = scsi_device().array_items();
	for (const auto& ele : scsi_devices) {
		auto ele_obj = ele.object_items();
	}
	for (auto& ele : driveInfoList) {
		auto ele_obj = ele.object_items();
		if (ele_obj["InterfaceType"].string_value() == "SCSI") {
			auto deviceid = ele_obj["PNPDeviceID"].string_value();
			auto iter = std::find_if(scsi_devices.begin(), scsi_devices.end(), [deviceid](const auto& item) {
			auto origin_deviceid = item["device_id"].string_value();
			/*origin_deviceid.erase(std::remove_if(origin_deviceid.begin(), origin_deviceid.end(), [](auto c) {
				return (c == '\\'); }), origin_deviceid.end()); FD-2674*/

			auto format_origin_device_id = [&](std::string& origin_deviceid) { //FD-2674
				size_t pos = 0;
				while ((pos = origin_deviceid.find(R"(\\)", pos)) != std::string::npos) {
					origin_deviceid.replace(pos, 2, R"(\)");
					pos +=1;
				}
				return;
			};
			format_origin_device_id(origin_deviceid);
			auto result = (origin_deviceid == deviceid);
			logWrite(LogLevel::info, 0, "PNPDeviceID from diskdrive", deviceid);
			logWrite(LogLevel::info, 0, "PNPDeviceID from scsi raw", item["device_id"].string_value());
			logWrite(LogLevel::info, 0, "PNPDeviceID from scsi after remove double quote", origin_deviceid);
			logWrite(LogLevel::info, 0, "PNPDeviceID compare result", result);
			return result; });

		if (iter != scsi_devices.end()) {
			auto origin_serial = (*iter)["serial"].string_value();
			/*origin_serial.erase(std::remove_if(origin_serial.begin(), origin_serial.end(), [](auto c) {
				return (c == '"'); }), origin_serial.end()); FD-2674*/
			logWrite(LogLevel::info, 0, "serial number from scsi raw", (*iter)["serial"].string_value());
			logWrite(LogLevel::info, 0, "serial number from scsi after remove double quote", origin_serial);
			ele_obj["SerialNumber"] = origin_serial;
			ele = ele_obj;
		}
	}
}

        auto physical2letter = PhysicalDriveLetterMap();

for (auto iter = driveInfoList.begin(); iter != driveInfoList.end();) {
	if (!IsValidDriveForFlashing(*iter)) {
		iter = driveInfoList.erase(iter);
		continue;
	}
	auto driveObj = iter->object_items();
	//mapping drive letter
	auto raw_physical_code_name = driveObj.at("DeviceID").string_value();
	// Windows can only open \\?\PhysicalDrive...
	auto real_physical_code_name = string_utils::replace(raw_physical_code_name, R"(\\.\PHYSICALDRIVE)", R"(\\?\PhysicalDrive)");

	// FD-7130: Win32_DiskDrive (WMI) keeps reporting a disk after the user ejects it from
	// Windows Explorer/systray instead of through our own EjectDrive() -- the disk's PnP device
	// interface stays enumerable either way, so that isn't a usable signal. What does change is
	// Size: WMI can no longer read the disk's geometry once ejected, so Size comes back empty,
	// whereas a genuinely present drive (even a blank/unformatted one with 0 partitions) always
	// reports its real capacity. Confirmed live: an ejected Kanguru drive reports
	// Partitions=0, Size="" while still passing every other WMI/PnP presence check.
	if (driveObj["Size"].string_value().empty()) {
		logWrite(LogLevel::info, 0, simple_format("[GetDriveInfo] Dropping stale/ejected drive % (no Size reported)", real_physical_code_name), {});
		iter = driveInfoList.erase(iter);
		continue;
	}

	driveObj["DeviceID"] = real_physical_code_name;
	auto letter_iter = physical2letter.find(real_physical_code_name);
	std::string logical_drives = (letter_iter != physical2letter.end()) ? letter_iter->second : "";

	bool isKnownDrive = knownSerials.count(driveObj["SerialNumber"].string_value()) > 0;
	if (!isKnownDrive && DriveListMayChangeDrives() && GetNtfsDriveLetter(LogicalDrive::Instance().GetLogicalDiskInfo(), logical_drives).empty()) {
		if (EnsureNtfsLetter(USBUtils::get_physical_drive_number_fast(real_physical_code_name))) {
			LogicalDrive::Instance().UpdateLogicalDisksInfo();
			physical2letter = PhysicalDriveLetterMap();
			letter_iter = physical2letter.find(real_physical_code_name);
			logical_drives = (letter_iter != physical2letter.end()) ? letter_iter->second : "";
		}
	}

	driveObj.insert({ "LogicalDrives", logical_drives.empty() ? std::string{} : ExtractOnlyNTFSPartition(logical_drives) });
	driveObj.insert({ "DeploymentID", GetUSBDeploymentID(driveObj["SerialNumber"].string_value()).value_or("") });
	*iter = driveObj;
	iter++;
}
//logWrite(LogLevel::info, 0, "[diskdrive] after parsing and filtering driveInfoList", driveInfoList);
return driveInfoList;
}

    std::string GetTempScriptPath() {
	    char tempDir[MAX_PATH];
	    GetTempPathA(MAX_PATH, tempDir);

	    std::random_device rd;
	    std::mt19937 gen(rd());
	    std::uniform_int_distribution<> dist(100000, 999999);

	    return std::string(tempDir) + "DriveInfo_" + std::to_string(dist(gen)) + ".ps1";
    }

    json11::Json::array GetBriefDriveInfo() {
	    const std::string psScript = R"PS(
$assoc=Get-WmiObject Win32_SCSIControllerDevice|%{
    if($_.Antecedent -match '\\([^\\]+)$'){ $inst=$matches[1];$clean=($inst -replace '^MSFT30','').TrimEnd('"') }
    if($_.Dependent -match 'DeviceID="(.*)"'){ $pnp=$matches[1] -replace '\\\\','\' }
    [pscustomobject]@{PNP=$pnp;Clean=$clean}
}

$drv=Get-WmiObject Win32_DiskDrive|Select-Object InterfaceType,PNPDeviceID,@{n="Orig";e={$_.SerialNumber.Trim()}},SerialNumber

foreach($d in $drv){
    $m=$assoc|?{$_.PNP -eq $d.PNPDeviceID}
    if($d.InterfaceType -eq "SCSI" -and $m -and $m.Clean){$d.SerialNumber=$m.Clean}
}

$out=foreach($d in $drv){
    [pscustomobject]@{
        PNPDeviceID=$d.PNPDeviceID
        OriginalSerial=$d.Orig
        SerialNumber=$d.SerialNumber
    }
}

$j=$out|ConvertTo-Json -Compress
$j=$j -replace '\\\\','\\'
$j=$j -replace '\\u0026','&'
$j
    )PS";

	    std::string scriptPath = GetTempScriptPath();

	    std::ofstream file(scriptPath);
	    if (!file) {
		    logError("[GetBriefDriveInfo] Failed to create temp script", 0);
		    return json11::Json::array();
	    }
	    file << psScript;
	    file.close();

	    std::string cmd = "powershell.exe -NoProfile -ExecutionPolicy Bypass -File \"" + scriptPath + "\"";

	    auto result = Utils::SimpleSpawn(cmd);

	    std::error_code ec;
	    std::filesystem::remove(scriptPath, ec);

	    if (!result.has_value() || result->empty()) {
		    logError("[GetStaGetStandardDriveInfondardizedDriveInfo] No output from PowerShell", 0);
		    return json11::Json::array();
	    }

	    return json11::JsonParse(result.value()).array_items();
    }

	json11::Json::array GetLogicalDiskInfo()
	{
		return LogicalDrive::ListLogicalDisks(); // FD-6681: GetLogicalDiskInfoFromWindows unless a test replaced it
	}

	json11::Json::array GetLogicalDiskInfoFromWindows()
	{
		//auto command = "wmic logicalDisk list /format:csv";
		//auto command = "wmic logicalDisk get deviceID,fileSystem /format:csv";
		//FD-2674 powershell command
		auto command = R"(powershell -Command "(\"`n\" + (Get-WmiObject Win32_LogicalDisk | Select-Object SystemName, DeviceID, FileSystem | ConvertTo-Csv -NoTypeInformation -Delimiter ',' | Out-String | ForEach-Object {$_ -replace '\"',''}).TrimEnd()))";
		auto ss = USBUtils::SimpleSpawn(command);
		logMessage(simple_format("[logicalDisk] raw logical disk: %", ss.str()));
		auto jsonOutput = Utils::CsvToJson(ss);

		if (!jsonOutput.has_value()) {
			logError("[logicalDisk] Failed to convert csv to json" + ss.str(), 0);
			return json11::Json::array();
		}
		logWrite(LogLevel::info, 0, "[logicalDisk] logical disk in json", jsonOutput.value());
		return jsonOutput.value().array_items();
	}

	std::string GetNtfsDriveLetter(const json11::Json::array& logicalInfo, std::string driveLetterList) //"E:|F:|G:"
	{
		auto logicalDrives = split(driveLetterList, '|');
		for (const auto& driveLetter : logicalDrives) {
			auto iter = std::find_if(logicalInfo.begin(), logicalInfo.end(), [driveLetter](const json11::Json& drive) {
				return ((drive["DeviceID"].string_value() == driveLetter) && (drive["FileSystem"].string_value() == "NTFS"));
			});
			if (iter != logicalInfo.end())
				return driveLetter;
		}
		return std::string{};
	}

	std::string GetExt4DriveLetter(std::string device_id)
	{
		std::string device_disk = "";
		{
			std::regex pattern("\\d+");
			std::smatch match;
			if (std::regex_search(device_id, match, pattern)) {
				device_disk = match.str();
			}
		}
		// FD-6681: through LogicalDrive's source, which a test replaces; the app's default is the function below.
		return LogicalDrive::Ext4VolumeOf(device_disk);
	}

	std::string GetExt4DriveLetterFromExtmounter(const std::string &device_disk)
	{
		std::string command = R"("C:\Program Files (x86)\Paragon Software\LinuxFS for Windows\extmounter.exe" /list)";
		std::string output = Utils::SimpleSpawn(command).value();
		// Regex pattern to match disk lines
		std::regex pattern(R"(disk(\d+)\s+volume(\d+)\s+(\d+\.\d+ Gb)\s+(\w:\\))");

		std::smatch matches;
		std::vector<DiskVolume> disks;

		// Iterate over each line in the output
		auto lines_begin = std::sregex_iterator(output.begin(), output.end(), pattern);
		auto lines_end = std::sregex_iterator();

		for (std::sregex_iterator it = lines_begin; it != lines_end; ++it) {
			std::smatch match = *it;
			if (match.size() == 5) { // Ensure correct number of captured groups
				DiskVolume dv;
				dv.disk = match[1].str();
				dv.volume = match[2].str();
				dv.size = match[3].str();
				dv.drive = match[4].str();
				disks.push_back(dv);
			}
		}

		for (const DiskVolume& disk : disks) {
			if (disk.disk == device_disk) {
				std::string drive_letter = disk.drive;
				return drive_letter.erase(drive_letter.size() - 1);
			}
		}
		return std::string{};
    }


	std::string GetFat32VolumePath(std::string device_id)
	{
		// Extract the disk number from strings like "\\.\PHYSICALDRIVE2".
		int target_disk = -1;
		{
			std::regex pattern("\\d+");
			std::smatch match;
			if (std::regex_search(device_id, match, pattern)) {
				try { target_disk = std::stoi(match.str()); } catch (...) { return {}; }
			}
		}
		if (target_disk < 0) return {};

		// FindFirstVolumeW returns paths like "\\?\Volume{GUID}\" -- these
		// work directly with CreateFileW for files under the volume, whether
		// or not a drive letter has been assigned.
		wchar_t volume[MAX_PATH];
		HANDLE it = FindFirstVolumeW(volume, ARRAYSIZE(volume));
		if (it == INVALID_HANDLE_VALUE) return {};
		std::string result;
		do {
			// GetVolumeInformationW / IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS both
			// require the "\\?\Volume{...}" form without the trailing backslash
			// when opening a HANDLE, but with the trailing backslash for the
			// GetVolumeInformationW path argument. Prep both forms.
			const size_t len = std::wcslen(volume);
			if (len == 0 || volume[len - 1] != L'\\') continue;
			std::wstring guid_open(volume, len - 1); // no trailing '\'

			wchar_t fs_name[16] = {};
			if (!GetVolumeInformationW(volume, nullptr, 0, nullptr, nullptr,
			                           nullptr, fs_name, ARRAYSIZE(fs_name))) {
				continue;
			}
			if (std::wcscmp(fs_name, L"FAT32") != 0 &&
			    std::wcscmp(fs_name, L"FAT")   != 0) continue;

			HANDLE h = CreateFileW(guid_open.c_str(), 0,
			                       FILE_SHARE_READ | FILE_SHARE_WRITE,
			                       nullptr, OPEN_EXISTING, 0, nullptr);
			if (h == INVALID_HANDLE_VALUE) continue;
			VOLUME_DISK_EXTENTS vde{};
			DWORD bytes = 0;
			const bool ok = DeviceIoControl(h, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS,
			                                nullptr, 0, &vde, sizeof(vde), &bytes, nullptr) != 0
			                && vde.NumberOfDiskExtents > 0;
			CloseHandle(h);
			if (!ok) continue;
			if (static_cast<int>(vde.Extents[0].DiskNumber) != target_disk) continue;

			// Narrow-string copy of "\\?\Volume{GUID}\" for the caller. Volume
			// GUIDs are ASCII-safe, so a byte-for-byte narrowing is fine.
			result.assign(volume, volume + len);
			break;
		} while (FindNextVolumeW(it, volume, ARRAYSIZE(volume)));
		FindVolumeClose(it);
		return result;
	}

	std::string GetFat32DriveLetter(std::string device_id)
	{
		std::string device_disk = "";
		{
			std::regex pattern("\\d+");
			std::smatch match;
			if (std::regex_search(device_id, match, pattern)) {
				device_disk = match.str();
			}
		}

		std::vector<VolumeInfo> volumes = GetFAT32RemovableVolumesInfo();
		for (VolumeInfo& volume : volumes)
		{
			if (volume.diskNumber == device_disk) {
				return volume.driveLetter + ":";
			}
		}

		return "";
	}

	void MountFat32Partition(std::string device_id) {
		std::this_thread::sleep_for(std::chrono::milliseconds(100));
		std::string device_disk = "";
		{
			std::regex pattern("\\d+");
			std::smatch match;
			if (std::regex_search(device_id, match, pattern)) {
				device_disk = match.str();
			}
		}

		std::vector<char> letters_available = Utils::GetAvailableDriveLetters();
		if (letters_available.size())
		{
			std::string drive_letter = std::string(1, letters_available[0]) + ":\\";
			std::vector<VolumeInfo> volumes = GetFAT32RemovableVolumesInfo();
			for (int32_t i = 0; i != volumes.size(); ++i)
			{
				if (volumes[i].diskNumber != device_disk) {
					continue;
				}

				if (volumes[i].driveLetter == "") {
					std::string command = simple_format(R"(Add-PartitionAccessPath -DiskNumber % -PartitionNumber % -AccessPath %)", volumes[i].diskNumber, volumes[i].partitionNumber, drive_letter);
					Utils::PowerShell(command);
				}
				return;
			}

		}

	}

	void UmountFat32Partition(std::string device_id) {
		std::string device_disk = "";
		{
			std::regex pattern("\\d+");
			std::smatch match;
			if (std::regex_search(device_id, match, pattern)) {
				device_disk = match.str();
			}
		}

		std::optional<std::vector<VolumeInfo>> volumes = GetFAT32RemovableVolumesInfo();
		if (volumes.has_value())
		{
			for (auto& volume : *volumes)
			{
				if (volume.diskNumber != device_disk) {
					continue;
				}

				if (volume.driveLetter != "") {
					std::string drive_letter = volume.driveLetter + ":\\";
					std::string command = simple_format(R"(Remove-PartitionAccessPath -DiskNumber % -PartitionNumber % -AccessPath %)", volume.diskNumber, volume.partitionNumber, drive_letter);
					Utils::PowerShell(command);
				}
				return;
			}
		}

	}

	std::vector<VolumeInfo> GetFAT32RemovableVolumesInfo()
	{
		std::string powershellCmd = R"((Get-Volume | Where-Object {$_.FileSystemType -eq 'FAT32' -and $_.DriveType -eq 'Removable'} | ForEach-Object {
			$volume = $_;
			$partition = Get-Partition -Volume $volume
			[PSCustomObject]@{
				DriveLetter = $volume.DriveLetter
				FriendlyName = $volume.FriendlyName
				FileSystemType = $volume.FileSystemType
				DiskNumber = $partition.DiskNumber
				PartitionNumber = $partition.PartitionNumber
			}
		}) | ConvertTo-Json)";
		std::string powershellOutput = Utils::PowerShell(powershellCmd).value_or("");

		std::vector<VolumeInfo> volumes;

		try {
			logWrite(LogLevel::info, 0, "GetFAT32RemovableVolumesInfo output", powershellOutput);

			json11::Json jsonOutput = json11::JsonParse(powershellOutput);

			if (jsonOutput.is_array()) {
				for (const auto &item : jsonOutput.array_items()) {
					VolumeInfo volume;
					auto obj = item.object_items();
					volume.driveLetter = obj["DriveLetter"].string_value();
					volume.fileSystemType = obj["FileSystemType"].string_value();
					volume.diskNumber = std::to_string(obj["DiskNumber"].int_value());
					volume.partitionNumber = std::to_string(obj["PartitionNumber"].int_value());
					volumes.push_back(volume);
				}
			} else if (jsonOutput.is_object()) {
				VolumeInfo volume;
				auto obj = jsonOutput.object_items();
				volume.driveLetter = obj["DriveLetter"].string_value();
				volume.fileSystemType = obj["FileSystemType"].string_value();
				volume.diskNumber = std::to_string(obj["DiskNumber"].int_value());
				volume.partitionNumber = std::to_string(obj["PartitionNumber"].int_value());
				volumes.push_back(volume);
			}
		} catch (const std::exception &e) {
			logError(std::string("Failed to log GetFAT32RemovableVolumesInfo output: ") + e.what(), 0);
		}

		return volumes;

	}

	VolumeInfo ParseVolumeInfo(const std::string& volumeInfoString)
	{
		VolumeInfo volume;

		std::istringstream iss(volumeInfoString);
		std::string line;
		while (std::getline(iss, line, '\r'))
		{
			if (line.empty() || line.find_first_not_of(" \t\v\f\r") == std::string::npos)
				continue;

			size_t pos = line.find(':');
			if (pos == std::string::npos)
				continue;

			// Extract key and value
			std::string key = line.substr(0, pos);
			std::string value = line.substr(pos + 1);

			// Remove leading and trailing whitespace from value
			boost::trim_left(key);
			boost::trim_right(key);
			boost::trim_left(value);
			boost::trim_right(value);

			if (key == "DriveLetter")
				volume.driveLetter = value;
			else if (key == "FileSystemType")
				volume.fileSystemType = value;
			else if (key == "DiskNumber")
				volume.diskNumber = value;
			else if (key == "PartitionNumber")
				volume.partitionNumber = value;
		}

		return volume;
	}

	DEVINST GetDriveDevInstance(long device_number) {
		const GUID *guid = &GUID_DEVINTERFACE_DISK;

		HDEVINFO devinfo = SetupDiGetClassDevsA(guid, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
		if (devinfo == INVALID_HANDLE_VALUE) {
			logError(simple_format("Failed to SetupDiGetClassDevsA(). Last error: %", GetLastError()), 0);
			return 0;
		}

		SP_DEVICE_INTERFACE_DATA sp_device_interface_data;
		sp_device_interface_data.cbSize = sizeof(sp_device_interface_data);
		DWORD index = 0;

		BYTE buffer[1024];
		PSP_DEVICE_INTERFACE_DETAIL_DATA psp_device_interface_detail_data = (PSP_DEVICE_INTERFACE_DETAIL_DATA)buffer;
		psp_device_interface_detail_data->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA);

		SP_DEVINFO_DATA sp_devinfo_data;
		sp_devinfo_data.cbSize = sizeof(SP_DEVINFO_DATA);

		while (SetupDiEnumDeviceInterfaces(devinfo, NULL, guid, index++, &sp_device_interface_data)) {
			DWORD required_size = 0;
			if (!SetupDiGetDeviceInterfaceDetail(devinfo, &sp_device_interface_data, NULL, 0, &required_size, NULL) &&
				GetLastError() != ERROR_INSUFFICIENT_BUFFER) {
				logError(simple_format("Failed to get device interface detail buffer size. Last error: %", GetLastError()), 0);
				continue;
			}

			if (sizeof(buffer) < required_size) {
				logError("Buffer too small for device interface details", 0);
				continue;
			}

			if (!SetupDiGetDeviceInterfaceDetail(devinfo, &sp_device_interface_data, psp_device_interface_detail_data, required_size, &required_size, &sp_devinfo_data)) {
				logError(simple_format("Failed to retrieve device interface details. Last error: %", GetLastError()), 0);
				continue;
			}

			HANDLE device_handle = CreateFile(psp_device_interface_detail_data->DevicePath, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
			if (device_handle == INVALID_HANDLE_VALUE) {
				logError(simple_format("Failed to open device handle. Last error: %", GetLastError()), 0);
				continue;
			}

			STORAGE_DEVICE_NUMBER storage_device_number = {};
			DWORD bytes_returned = 0;
			if (DeviceIoControl(device_handle, IOCTL_STORAGE_GET_DEVICE_NUMBER, NULL, 0, &storage_device_number, sizeof(storage_device_number), &bytes_returned, NULL)) {
				if (static_cast<long>(storage_device_number.DeviceNumber) == device_number) {
					CloseHandle(device_handle);
					SetupDiDestroyDeviceInfoList(devinfo);
					return sp_devinfo_data.DevInst;
				}
			}
			else {
				logError(simple_format("Failed to query device number. Last error: %", GetLastError()), 0);
			}

			CloseHandle(device_handle);
		}

		SetupDiDestroyDeviceInfoList(devinfo);

		return 0;
	}

	std::string GetDeviceID(DEVINST devinst) {
		char device_id[MAX_DEVICE_ID_LEN];
		CONFIGRET res = CM_Get_Device_IDA(devinst, device_id, MAX_DEVICE_ID_LEN, 0);
		if (res != CR_SUCCESS) {
			logError("Failed to retrieve device ID.", res);
			return "";
		}
		return std::string(device_id);
	}

	bool EjectDrive(const std::string &device_path) {
		HANDLE device_handle = CreateFileW(Utils::ToWString(device_path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
		if (device_handle == INVALID_HANDLE_VALUE) {
			logError(simple_format("Failed to open physical drive. Last error: %", GetLastError()), 0);
			return false;
		}

		STORAGE_DEVICE_NUMBER storage_device_number = { 0 };
		DWORD bytes_returned = 0;

		BOOL get_device_number_result = DeviceIoControl(
			device_handle,
			IOCTL_STORAGE_GET_DEVICE_NUMBER,
			NULL,
			0,
			&storage_device_number,
			sizeof(storage_device_number),
			&bytes_returned,
			NULL);

		if (!get_device_number_result) {
			logError(simple_format("Failed to get device number. Last error: %", GetLastError()), 0);
			CloseHandle(device_handle);
			return false;
		}

		DEVINST devinst = GetDriveDevInstance(storage_device_number.DeviceNumber);

		if (devinst == 0) {
			return false;
		}
		std::string device_id = GetDeviceID(devinst);
		if (device_id.empty()) {
			logError(simple_format("Failed to retrieve device ID. Last error code: %", GetLastError()), 0);
		}

		if (!DeviceIoControl(device_handle, FSCTL_LOCK_VOLUME, 0, 0, 0, 0, &bytes_returned, 0)) {
			logError("Failed to lock volume.", GetLastError());
		}
		if (!DeviceIoControl(device_handle, FSCTL_DISMOUNT_VOLUME, 0, 0, 0, 0, &bytes_returned, 0)) {
			logError("Failed to dismount volume.", GetLastError());
		}
		if (!DeviceIoControl(device_handle, IOCTL_STORAGE_EJECT_MEDIA, 0, 0, 0, 0, &bytes_returned, 0)) {
			logError("Failed to eject media.", GetLastError());
		}
		if (!CloseHandle(device_handle)) {
			logError("Failed to close device handle.", GetLastError());
		}

		/*std::regex pattern(R"(\d+)");
		std::smatch match;
		if (std::regex_search(device_path, match, pattern)) {

			Utils::PowerShell(simple_format("Set-Disk -Number % -IsOffline $true", match.str()));
		}*/

		logWrite(LogLevel::info, 0, "[EjectDrive]", Utils::SimpleSpawn("pnputil /remove-device \"" + device_id + "\" /force").value());
		return true;
	}

    OTPDatabase& GetDTKOTPDatabase()
    {
        /* FD-7254 | opening a corrupt db here throws out of a static initializer and kills the service */
        static const bool validated = [] {
            const auto path = Utils::GetToolkitDtkDrivesDatabasePath();
            std::error_code ec;
            if (std::filesystem::exists(path, ec) && !Utils::IsValidSQLiteDatabase(path))
                Utils::QuarantineCorruptDatabase(path);
            return true;
        }();
        (void)validated;
        static OTPDatabase database(Utils::GetToolkitDtkDrivesDatabasePath());
        return database;
    }

	std::filesystem::path get_database_path(const std::string &p_serial_number) {
		std::filesystem::path database_path = Utils::GetToolkitUsbWorkspaceRoot() / p_serial_number;
		std::error_code ec;
		std::filesystem::create_directories(database_path, ec);

		if (ec) {
			logError("Failed to create database directory: " + database_path.string() + " (" + ec.message() + ")", 0);
		}

		auto database_file = database_path / "drives.db3";
		/* FD-7254 | a corrupt workspace db must look like "no db" to every caller, so it
		   gets recreated instead of throwing SQLITE_NOTADB (which failed flashing after
		   the wipe and crashed the service at startup) */
		if (std::filesystem::exists(database_file, ec) && !Utils::IsValidSQLiteDatabase(database_file))
			Utils::QuarantineCorruptDatabase(database_file);

		return database_file;
	}

	bool delete_local_database(const std::string &p_serial_number) {
		std::filesystem::path database_path = Utils::GetToolkitUsbWorkspaceRoot() / p_serial_number;
		std::error_code ec;
		fs::remove_all(fs::path(database_path), ec);

		if (ec) {
			logError("Failed to delete database: " + database_path.string() + " (" + ec.message() + ")", 0);
			return false;
		}

		return true;
	}
	}
