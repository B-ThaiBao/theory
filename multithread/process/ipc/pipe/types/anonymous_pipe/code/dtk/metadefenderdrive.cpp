#include "mddrive/metadefenderdrive.h"
#include "dllmain.h"
#include "../sharedlog.h"
#include "../../xplat/3rdparty/json11/json11.hpp"
#include <yaml-cpp/yaml.h>
#include <regex>
#include <filesystem>
#include <fstream>
#include <algorithm>
#include <thread>
#include <chrono>
#include <vector>
#include <array>
#include <atomic>
#include <mutex>
#include <unordered_map>
#include <memory>
#include <future>
#include <istream>
#include <sstream>
#include <iomanip>
#include <cstdio>
#include <cstring>
#include <cctype>
#include <ctime>
#include <optional>
#include <winioctl.h>
#include <iphlpapi.h>
#include <lm.h>
#include <shlobj.h>
#include <initguid.h>
#include <ntddstor.h>
#include <setupapi.h>
#include <cfgmgr32.h>
#include <openssl/sha.h>
#include "../../xplat/3rdparty/json11/json11.hpp"
#pragma comment(lib, "Iphlpapi.lib")
#pragma comment(lib, "Netapi32.lib")
#pragma comment(lib, "Shell32.lib")
#pragma comment(lib, "SetupAPI.lib")
#pragma comment(lib, "Cfgmgr32.lib")
#pragma comment(lib, "Advapi32.lib")

namespace MetadefenderDriveShared {
static std::mutex g_extractDbMutex;
static std::mutex g_compliancePolicyMutex;
static constexpr const char *kCompliancePolicyKey = "compliance_policy";
static constexpr unsigned long long KB = 1024ULL;
static constexpr unsigned long long MB = 1024ULL * KB;
static constexpr unsigned long long GB = 1024ULL * MB;
static std::vector<std::string> engineList{ "eset", "bitdefender", "agatha" };

enum class SizeUnit {
	Bytes,
	KB,
	MB,
	GB
};
/*
 * brief Convert bytes to specified unit
 * param _TO Unit to convert to
 * return Converted value
 */
template <SizeUnit _TO>
inline double ConvertTo(unsigned long long Bytes) {
	if constexpr (_TO == SizeUnit::Bytes) {
		return Bytes;
	} else if constexpr (_TO == SizeUnit::KB) {
		return static_cast<double>(Bytes) / KB;
	} else if constexpr (_TO == SizeUnit::MB) {
		return static_cast<double>(Bytes) / MB;
	} else if constexpr (_TO == SizeUnit::GB) {
		return static_cast<double>(Bytes) / GB;
	}
}
using space_t = unsigned long long;
/**
 * @brief Structure to hold drive space information
 */
struct DriveSpace {
	space_t total;
	space_t used;
	space_t available;
};

struct DriveInfo {
	std::string deviceId; // \\?\PhysicalDriveX
	std::string interfaceType; // USB / SCSI / IDE
	std::string mediaType;
	std::string model;
	std::string pnpDeviceId;
	std::string serialNumber;
	uint64_t size = 0;
	uint32_t partitions = 0;

	std::string logicalDrives; // e.g. "E:,F:"
	std::string deploymentId;
};

std::string WCharToUtf8(const wchar_t *wstr);

namespace {
struct DiskStatusEntry {
	std::string driveState;
	std::string type;
	std::string fsType;
	std::string size;
	std::string uuid;
	std::string mountpoint;
	std::string devNode;
};

std::string TrimAscii(std::string value) {
	auto isSpace = [](unsigned char ch) {
		return std::isspace(ch) != 0;
	};
	value.erase(value.begin(), std::find_if(value.begin(), value.end(), [&](unsigned char ch) {
		return !isSpace(ch);
	}));
	value.erase(std::find_if(value.rbegin(), value.rend(), [&](unsigned char ch) {
		return !isSpace(ch);
	}).base(), value.end());
	return value;
}

std::string MapDriveType(const std::string &deviceName) {
	static const std::vector<std::pair<std::string, std::string>> deviceNames = {
		{"Kanguru", "MetaDefender Drive USB"},
		{"OPSWAT", "MetaDefender Drive Digital Display"},
		{"Opswat", "MetaDefender Drive Digital Display"},
		{"MD Drive", "MD Drive with Smart Touch"},
	};

	for (const auto &[needle, label] : deviceNames) {
		if (deviceName.find(needle) != std::string::npos) {
			return label;
		}
	}

	return "Unknown";
}

std::optional<unsigned long> GetDiskNumberForDrive(const std::wstring &driveRoot) {
	if (driveRoot.size() < 2) {
		return std::nullopt;
	}

	const std::wstring volumePath = L"\\\\.\\" + driveRoot.substr(0, 2);
	HANDLE volumeHandle = CreateFileW(
		volumePath.c_str(),
		0,
		FILE_SHARE_READ | FILE_SHARE_WRITE,
		nullptr,
		OPEN_EXISTING,
		0,
		nullptr);
	if (volumeHandle == INVALID_HANDLE_VALUE) {
		return std::nullopt;
	}

	VOLUME_DISK_EXTENTS extents{};
	DWORD bytesReturned = 0;
	const BOOL ok = DeviceIoControl(
		volumeHandle,
		IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS,
		nullptr,
		0,
		&extents,
		sizeof(extents),
		&bytesReturned,
		nullptr);
	CloseHandle(volumeHandle);

	if (!ok || extents.NumberOfDiskExtents == 0) {
		return std::nullopt;
	}

	return extents.Extents[0].DiskNumber;
}

std::optional<std::string> QueryStorageDescriptorName(unsigned long diskNumber) {
	const std::wstring physicalDrivePath = LR"(\\.\PhysicalDrive)" + std::to_wstring(diskNumber);
	HANDLE diskHandle = CreateFileW(
		physicalDrivePath.c_str(),
		0,
		FILE_SHARE_READ | FILE_SHARE_WRITE,
		nullptr,
		OPEN_EXISTING,
		0,
		nullptr);
	if (diskHandle == INVALID_HANDLE_VALUE) {
		return std::nullopt;
	}

	STORAGE_PROPERTY_QUERY query{};
	query.PropertyId = StorageDeviceProperty;
	query.QueryType = PropertyStandardQuery;

	std::vector<std::byte> buffer(1024);
	DWORD bytesReturned = 0;
	const BOOL ok = DeviceIoControl(
		diskHandle,
		IOCTL_STORAGE_QUERY_PROPERTY,
		&query,
		sizeof(query),
		buffer.data(),
		static_cast<DWORD>(buffer.size()),
		&bytesReturned,
		nullptr);
	CloseHandle(diskHandle);

	if (!ok || bytesReturned < sizeof(STORAGE_DEVICE_DESCRIPTOR)) {
		return std::nullopt;
	}

	const auto *descriptor = reinterpret_cast<const STORAGE_DEVICE_DESCRIPTOR *>(buffer.data());
	std::string combined;
	auto appendField = [&](DWORD offset) {
		if (offset == 0 || offset >= bytesReturned) {
			return;
		}
		const char *field = reinterpret_cast<const char *>(buffer.data()) + offset;
		const std::string trimmed = TrimAscii(field);
		if (trimmed.empty()) {
			return;
		}
		if (!combined.empty()) {
			combined.push_back(' ');
		}
		combined += trimmed;
	};

	appendField(descriptor->VendorIdOffset);
	appendField(descriptor->ProductIdOffset);

	if (combined.empty()) {
		return std::nullopt;
	}

	return combined;
}

std::string JsonEscape(const std::string &value) {
	std::string escaped;
	escaped.reserve(value.size());
	for (unsigned char ch : value) {
		switch (ch) {
		case '\\':
			escaped += "\\\\";
			break;
		case '"':
			escaped += "\\\"";
			break;
		case '\b':
			escaped += "\\b";
			break;
		case '\f':
			escaped += "\\f";
			break;
		case '\n':
			escaped += "\\n";
			break;
		case '\r':
			escaped += "\\r";
			break;
		case '\t':
			escaped += "\\t";
			break;
		default:
			if (ch < 0x20) {
				std::ostringstream oss;
				oss << "\\u" << std::hex << std::setw(4) << std::setfill('0') << static_cast<int>(ch);
				escaped += oss.str();
			} else {
				escaped.push_back(static_cast<char>(ch));
			}
		}
	}
	return escaped;
}

std::string FormatSizeString(unsigned long long bytes) {
	std::ostringstream oss;
	oss << std::fixed << std::setprecision(1);
	if (bytes >= GB) {
		oss << ConvertTo<SizeUnit::GB>(bytes) << "GB";
	} else if (bytes >= MB) {
		oss << ConvertTo<SizeUnit::MB>(bytes) << "MB";
	} else if (bytes >= KB) {
		oss << ConvertTo<SizeUnit::KB>(bytes) << "KB";
	} else {
		oss << bytes << "B";
	}
	return oss.str();
}

std::optional<DiskStatusEntry> BuildDiskStatusEntry(const std::wstring &driveRoot) {
	DWORD attrs = GetFileAttributesW(driveRoot.c_str());
	if (attrs == INVALID_FILE_ATTRIBUTES || !(attrs & FILE_ATTRIBUTE_DIRECTORY)) {
		return std::nullopt;
	}

	wchar_t fsName[MAX_PATH]{};
	DWORD serialNumber = 0;
	if (!GetVolumeInformationW(
			driveRoot.c_str(),
			nullptr,
			0,
			&serialNumber,
			nullptr,
			nullptr,
			fsName,
			MAX_PATH)) {
		return std::nullopt;
	}

	ULARGE_INTEGER freeBytesAvailable{};
	ULARGE_INTEGER totalNumberOfBytes{};
	ULARGE_INTEGER totalNumberOfFreeBytes{};
	if (!GetDiskFreeSpaceExW(
			driveRoot.c_str(),
			&freeBytesAvailable,
			&totalNumberOfBytes,
			&totalNumberOfFreeBytes)) {
		return std::nullopt;
	}

	DiskStatusEntry entry;
	entry.driveState = "mounted";
	entry.type = "Partition";
	entry.fsType = WCharToUtf8(fsName);
	entry.size = FormatSizeString(totalNumberOfBytes.QuadPart);

	std::ostringstream uuidStream;
	uuidStream << std::uppercase << std::hex << std::setw(8) << std::setfill('0') << serialNumber;
	entry.uuid = uuidStream.str();
	entry.mountpoint = WCharToUtf8(driveRoot.c_str());

	const auto diskNumber = GetDiskNumberForDrive(driveRoot);
	entry.devNode = diskNumber.has_value() ? (R"(\\.\PhysicalDrive)" + std::to_string(*diskNumber)) : "";

	return entry;
}

std::string DiskStatusEntryToJson(const DiskStatusEntry &entry) {
	std::ostringstream oss;
	oss << "{"
		<< "\"driveState\":\"" << JsonEscape(entry.driveState) << "\","
		<< "\"type\":\"" << JsonEscape(entry.type) << "\","
		<< "\"fstype\":\"" << JsonEscape(entry.fsType) << "\","
		<< "\"size\":\"" << JsonEscape(entry.size) << "\","
		<< "\"uuid\":\"" << JsonEscape(entry.uuid) << "\","
		<< "\"mountpoint\":\"" << JsonEscape(entry.mountpoint) << "\","
		<< "\"devNode\":\"" << JsonEscape(entry.devNode) << "\""
		<< "}";
	return oss.str();
}

std::pair<std::string, std::string> GetPrimaryIpAndMac() {
	ULONG bufferSize = 0;
	DWORD ret = GetAdaptersInfo(nullptr, &bufferSize);
	if (ret != ERROR_BUFFER_OVERFLOW || bufferSize == 0) {
		return {"", ""};
	}

	std::vector<unsigned char> buffer(bufferSize);
	auto *adapters = reinterpret_cast<IP_ADAPTER_INFO *>(buffer.data());
	ret = GetAdaptersInfo(adapters, &bufferSize);
	if (ret != NO_ERROR) {
		return {"", ""};
	}

	for (auto *adapter = adapters; adapter != nullptr; adapter = adapter->Next) {
		if (adapter->Type == MIB_IF_TYPE_LOOPBACK) {
			continue;
		}
		if (adapter->AddressLength == 0) {
			continue;
		}
		const std::string ip = adapter->IpAddressList.IpAddress.String;
		const std::string mask = adapter->IpAddressList.IpMask.String;
		if (ip.empty() || ip == "0.0.0.0") {
			continue;
		}

		std::string mac;
		for (UINT i = 0; i < adapter->AddressLength; ++i) {
			if (!mac.empty()) {
				mac += ":";
			}
			std::ostringstream part;
			part << std::uppercase << std::hex << std::setw(2) << std::setfill('0') << static_cast<int>(adapter->Address[i]);
			mac += part.str();
		}

		int prefix = 0;
		if (!mask.empty() && mask != "0.0.0.0") {
			unsigned int a = 0, b = 0, c = 0, d = 0;
			if (sscanf_s(mask.c_str(), "%u.%u.%u.%u", &a, &b, &c, &d) == 4) {
				const unsigned int octets[4] = {a, b, c, d};
				for (unsigned int octet : octets) {
					for (int bit = 7; bit >= 0; --bit) {
						if ((octet >> bit) & 1U) {
							++prefix;
						}
					}
				}
			}
		}
		return {ip + "/" + std::to_string(prefix), mac};
	}

	return {"", ""};
}

std::string CapturedBytesToUtf8(const std::vector<unsigned char> &bytes) {
	if (bytes.empty()) {
		return "";
	}
	// PowerShell often writes UTF-16 LE with BOM when stdout is redirected to a pipe.
	if (bytes.size() >= 2 && bytes[0] == 0xFF && bytes[1] == 0xFE) {
		const size_t byteLen = bytes.size() - 2;
		if (byteLen < sizeof(wchar_t) || (byteLen % sizeof(wchar_t)) != 0) {
			return "";
		}
		const size_t wcharCount = byteLen / sizeof(wchar_t);
		std::wstring w(wcharCount, L'\0');
		std::memcpy(w.data(), bytes.data() + 2, byteLen);
		while (!w.empty() && w.back() == L'\0') {
			w.pop_back();
		}
		if (w.empty()) {
			return "";
		}
		const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
		if (n <= 0) {
			return "";
		}
		std::string out(static_cast<size_t>(n), '\0');
		WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), out.data(), n, nullptr, nullptr);
		return out;
	}
	return std::string(reinterpret_cast<const char *>(bytes.data()), bytes.size());
}

std::string RunCommandCapture(const std::string &command) {
	if (command.empty()) {
		return "";
	}

	SECURITY_ATTRIBUTES sa{};
	sa.nLength = sizeof(sa);
	sa.lpSecurityDescriptor = nullptr;
	sa.bInheritHandle = TRUE;

	HANDLE hReadPipe = nullptr;
	HANDLE hWritePipe = nullptr;
	if (!CreatePipe(&hReadPipe, &hWritePipe, &sa, 0)) {
		return "";
	}
	if (!SetHandleInformation(hReadPipe, HANDLE_FLAG_INHERIT, 0)) {
		CloseHandle(hReadPipe);
		CloseHandle(hWritePipe);
		return "";
	}

	const HANDLE hNulIn = CreateFileW(
			L"NUL",
			GENERIC_READ,
			FILE_SHARE_READ | FILE_SHARE_WRITE,
			&sa,
			OPEN_EXISTING,
			0,
			nullptr);
	if (hNulIn == INVALID_HANDLE_VALUE) {
		CloseHandle(hReadPipe);
		CloseHandle(hWritePipe);
		return "";
	}

	STARTUPINFOW si{};
	si.cb = sizeof(si);
	si.dwFlags = STARTF_USESHOWWINDOW | STARTF_USESTDHANDLES;
	si.wShowWindow = SW_HIDE;
	si.hStdInput = hNulIn;
	si.hStdOutput = hWritePipe;
	si.hStdError = hWritePipe;

	PROCESS_INFORMATION pi{};

	const int wlen = MultiByteToWideChar(CP_UTF8, 0, command.c_str(), -1, nullptr, 0);
	if (wlen <= 0) {
		CloseHandle(hNulIn);
		CloseHandle(hReadPipe);
		CloseHandle(hWritePipe);
		return "";
	}
	std::vector<wchar_t> cmdLine(static_cast<size_t>(wlen));
	MultiByteToWideChar(CP_UTF8, 0, command.c_str(), -1, cmdLine.data(), wlen);

	const DWORD creationFlags = CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT;
	const BOOL ok = CreateProcessW(
			nullptr,
			cmdLine.data(),
			nullptr,
			nullptr,
			TRUE,
			creationFlags,
			nullptr,
			nullptr,
			&si,
			&pi);

	CloseHandle(hWritePipe);
	CloseHandle(hNulIn);

	if (!ok) {
		CloseHandle(hReadPipe);
		return "";
	}

	CloseHandle(pi.hThread);

	std::vector<unsigned char> raw;
	char buffer[1024]{};
	DWORD bytesRead = 0;
	while (ReadFile(hReadPipe, buffer, sizeof(buffer), &bytesRead, nullptr) && bytesRead > 0) {
		raw.insert(raw.end(), buffer, buffer + bytesRead);
	}
	CloseHandle(hReadPipe);

	WaitForSingleObject(pi.hProcess, INFINITE);
	CloseHandle(pi.hProcess);

	return TrimAscii(CapturedBytesToUtf8(raw));
}

std::string GetJsonValue(const std::string &json, const std::string &key) {
	{
		const std::regex quotedPattern("\\\"" + key + "\\\"\\s*:\\s*\\\"(.*?)\\\"");
		std::smatch match;
		if (std::regex_search(json, match, quotedPattern) && match.size() >= 2) {
			return match[1].str();
		}
	}
	{
		const std::regex numberPattern("\\\"" + key + "\\\"\\s*:\\s*(-?[0-9]+(?:\\.[0-9]+)?)");
		std::smatch match;
		if (std::regex_search(json, match, numberPattern) && match.size() >= 2) {
			return match[1].str();
		}
	}
	return "";
}

struct LocationInfo {
	std::string country;
	std::string countryCode;
	std::string region;
	std::string regionName;
	std::string city;
	std::string latitude;
	std::string longitude;
	std::string zip;
};

LocationInfo GetLocationInfo() {
	// Online-only; returns empty fields when blocked/offline.
	const std::string command = "powershell -NoProfile -WindowStyle Hidden -Command \"(Invoke-RestMethod -UseBasicParsing -Uri 'http://ip-api.com/json/?fields=status,country,countryCode,region,regionName,city,lat,lon,zip,query' -TimeoutSec 5 | ConvertTo-Json -Compress)\"";
	const std::string output = RunCommandCapture(command);
	if (output.empty()) {
		return {};
	}

	if (GetJsonValue(output, "status") != "success") {
		return {};
	}

	LocationInfo location;
	location.country = GetJsonValue(output, "country");
	location.countryCode = GetJsonValue(output, "countryCode");
	location.region = GetJsonValue(output, "region");
	location.regionName = GetJsonValue(output, "regionName");
	location.city = GetJsonValue(output, "city");
	location.latitude = GetJsonValue(output, "lat");
	location.longitude = GetJsonValue(output, "lon");
	location.zip = GetJsonValue(output, "zip");
	return location;
}

struct BiosInfo {
	std::string biosName;
	std::string biosVersion;
	std::string biosReleaseDate;
	std::string firmwareUpdateAvai;
};

std::string ReadRegistryString(HKEY root, const char *subKey, const char *valueName) {
	HKEY key = nullptr;
	if (RegOpenKeyExA(root, subKey, 0, KEY_READ, &key) != ERROR_SUCCESS) {
		return "";
	}
	char buffer[512]{};
	DWORD bufferSize = sizeof(buffer);
	const LONG query = RegQueryValueExA(key, valueName, nullptr, nullptr, reinterpret_cast<LPBYTE>(buffer), &bufferSize);
	RegCloseKey(key);
	if (query != ERROR_SUCCESS) {
		return "";
	}
	return TrimAscii(buffer);
}

BiosInfo GetBiosInfo() {
	BiosInfo bios;
	bios.biosName = ReadRegistryString(HKEY_LOCAL_MACHINE, "HARDWARE\\DESCRIPTION\\System\\BIOS", "BIOSVendor");
	bios.biosVersion = ReadRegistryString(HKEY_LOCAL_MACHINE, "HARDWARE\\DESCRIPTION\\System\\BIOS", "BIOSVersion");
	bios.biosReleaseDate = ReadRegistryString(HKEY_LOCAL_MACHINE, "HARDWARE\\DESCRIPTION\\System\\BIOS", "BIOSReleaseDate");
	bios.firmwareUpdateAvai = "No";
	return bios;
}

std::string GetCpuName() {
	HKEY key = nullptr;
	if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, "HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", 0, KEY_READ, &key) != ERROR_SUCCESS) {
		return "";
	}
	char buffer[256]{};
	DWORD bufferSize = sizeof(buffer);
	const LONG query = RegQueryValueExA(key, "ProcessorNameString", nullptr, nullptr, reinterpret_cast<LPBYTE>(buffer), &bufferSize);
	RegCloseKey(key);
	if (query != ERROR_SUCCESS) {
		return "";
	}
	return TrimAscii(buffer);
}

std::string GetMemoryGiBString() {
	MEMORYSTATUSEX memStatus{};
	memStatus.dwLength = sizeof(memStatus);
	if (!GlobalMemoryStatusEx(&memStatus)) {
		return "";
	}
	const auto gib = static_cast<unsigned long long>(std::llround(ConvertTo<SizeUnit::GB>(memStatus.ullTotalPhys)));
	return std::to_string(gib) + "G";
}

std::string ExtractDiskStatusArrayJson(const std::string &diskStatusJson) {
	const auto left = diskStatusJson.find('[');
	const auto right = diskStatusJson.rfind(']');
	if (left == std::string::npos || right == std::string::npos || right < left) {
		return "[]";
	}
	return diskStatusJson.substr(left, right - left + 1);
}

// ---------------------------------------------------------------------------
// Device inventory collectors: local user groups, local user accounts (with
// privilege level), network shares, and startup items. All use native Win32
// (NetAPI32 / registry / shell) so collection works offline. Each collector is
// best-effort: on an API failure it returns what it has rather than throwing.
// ---------------------------------------------------------------------------
struct LocalGroupEntry {
	std::string name;
	std::string comment;
	std::vector<std::string> members;
};

struct UserAccountEntry {
	std::string name;
	std::string comment;
	std::string privilege; // "Admin" / "Standard" / "Guest"
	bool disabled = false;
	bool lockout = false;
};

struct NetworkShareEntry {
	std::string name;
	std::string path;
	std::string type; // "Disk" / "Print" / "Device" / "IPC"
	std::string remark;
	bool special = false; // default admin/IPC shares (C$, ADMIN$, IPC$)
};

struct StartupItemEntry {
	std::string name;
	std::string command;
	std::string location; // registry key path or startup folder path
	std::string scope;    // "all_users" / "current_user"
};

struct InstalledAppEntry {
	std::string name;            // DisplayName
	std::string version;         // DisplayVersion
	std::string publisher;       // Publisher
	std::optional<long long> installedTimeMs; // InstallDate as epoch milliseconds
	std::string installLocation; // InstallLocation
	std::string userScope;       // "All users", or the account name for a per-user install
	std::optional<unsigned long> estimatedSizeKb; // EstimatedSize, in KB as the registry stores it
};

std::vector<std::string> CollectLocalGroupMembers(const wchar_t *groupName) {
	std::vector<std::string> members;
	LOCALGROUP_MEMBERS_INFO_3 *buffer = nullptr;
	DWORD entriesRead = 0;
	DWORD totalEntries = 0;
	DWORD_PTR resumeHandle = 0;
	NET_API_STATUS status = NERR_Success;
	do {
		status = NetLocalGroupGetMembers(
			nullptr, groupName, 3,
			reinterpret_cast<LPBYTE *>(&buffer),
			MAX_PREFERRED_LENGTH,
			&entriesRead, &totalEntries, &resumeHandle);
		if ((status == NERR_Success || status == ERROR_MORE_DATA) && buffer != nullptr) {
			for (DWORD i = 0; i < entriesRead; ++i) {
				members.push_back(WCharToUtf8(buffer[i].lgrmi3_domainandname));
			}
		}
		if (buffer != nullptr) {
			NetApiBufferFree(buffer);
			buffer = nullptr;
		}
	} while (status == ERROR_MORE_DATA);
	return members;
}

std::vector<LocalGroupEntry> CollectLocalGroups() {
	std::vector<LocalGroupEntry> groups;
	LOCALGROUP_INFO_1 *buffer = nullptr;
	DWORD entriesRead = 0;
	DWORD totalEntries = 0;
	DWORD_PTR resumeHandle = 0;
	NET_API_STATUS status = NERR_Success;
	do {
		status = NetLocalGroupEnum(
			nullptr, 1,
			reinterpret_cast<LPBYTE *>(&buffer),
			MAX_PREFERRED_LENGTH,
			&entriesRead, &totalEntries, &resumeHandle);
		if ((status == NERR_Success || status == ERROR_MORE_DATA) && buffer != nullptr) {
			for (DWORD i = 0; i < entriesRead; ++i) {
				LocalGroupEntry entry;
				entry.name = WCharToUtf8(buffer[i].lgrpi1_name);
				entry.comment = WCharToUtf8(buffer[i].lgrpi1_comment);
				entry.members = CollectLocalGroupMembers(buffer[i].lgrpi1_name);
				groups.push_back(std::move(entry));
			}
		}
		if (buffer != nullptr) {
			NetApiBufferFree(buffer);
			buffer = nullptr;
		}
	} while (status == ERROR_MORE_DATA);
	return groups;
}

std::vector<UserAccountEntry> CollectLocalUsers() {
	std::vector<UserAccountEntry> users;
	USER_INFO_1 *buffer = nullptr;
	DWORD entriesRead = 0;
	DWORD totalEntries = 0;
	DWORD resumeHandle = 0;
	NET_API_STATUS status = NERR_Success;
	do {
		status = NetUserEnum(
			nullptr, 1, FILTER_NORMAL_ACCOUNT,
			reinterpret_cast<LPBYTE *>(&buffer),
			MAX_PREFERRED_LENGTH,
			&entriesRead, &totalEntries, &resumeHandle);
		if ((status == NERR_Success || status == ERROR_MORE_DATA) && buffer != nullptr) {
			for (DWORD i = 0; i < entriesRead; ++i) {
				UserAccountEntry entry;
				entry.name = WCharToUtf8(buffer[i].usri1_name);
				entry.comment = WCharToUtf8(buffer[i].usri1_comment);
				switch (buffer[i].usri1_priv) {
				case USER_PRIV_ADMIN: entry.privilege = "Admin"; break;
				case USER_PRIV_USER:  entry.privilege = "Standard"; break;
				case USER_PRIV_GUEST: entry.privilege = "Guest"; break;
				default:              entry.privilege = "Unknown"; break;
				}
				entry.disabled = (buffer[i].usri1_flags & UF_ACCOUNTDISABLE) != 0;
				entry.lockout = (buffer[i].usri1_flags & UF_LOCKOUT) != 0;
				users.push_back(std::move(entry));
			}
		}
		if (buffer != nullptr) {
			NetApiBufferFree(buffer);
			buffer = nullptr;
		}
	} while (status == ERROR_MORE_DATA);
	return users;
}

void ClassifyShareType(DWORD shareType, NetworkShareEntry &entry) {
	entry.special = (shareType & (STYPE_SPECIAL | STYPE_TEMPORARY)) != 0;
	switch (shareType & ~(STYPE_SPECIAL | STYPE_TEMPORARY)) {
	case STYPE_DISKTREE: entry.type = "Disk"; break;
	case STYPE_PRINTQ:   entry.type = "Print"; break;
	case STYPE_DEVICE:   entry.type = "Device"; break;
	case STYPE_IPC:      entry.type = "IPC"; break;
	default:             entry.type = "Unknown"; break;
	}
}

std::vector<NetworkShareEntry> CollectNetworkShares() {
	std::vector<NetworkShareEntry> shares;
	DWORD entriesRead = 0;
	DWORD totalEntries = 0;
	DWORD resumeHandle = 0;

	// Level 2 exposes the local path but requires administrative rights.
	PSHARE_INFO_2 buffer2 = nullptr;
	NET_API_STATUS status = NetShareEnum(
		nullptr, 2, reinterpret_cast<LPBYTE *>(&buffer2),
		MAX_PREFERRED_LENGTH, &entriesRead, &totalEntries, &resumeHandle);
	if ((status == NERR_Success || status == ERROR_MORE_DATA) && buffer2 != nullptr) {
		for (DWORD i = 0; i < entriesRead; ++i) {
			NetworkShareEntry entry;
			entry.name = WCharToUtf8(buffer2[i].shi2_netname);
			entry.path = WCharToUtf8(buffer2[i].shi2_path);
			entry.remark = WCharToUtf8(buffer2[i].shi2_remark);
			ClassifyShareType(buffer2[i].shi2_type, entry);
			shares.push_back(std::move(entry));
		}
		NetApiBufferFree(buffer2);
		return shares;
	}
	if (buffer2 != nullptr) {
		NetApiBufferFree(buffer2);
		buffer2 = nullptr;
	}

	// Fallback for non-administrative callers: level 1 omits the path.
	PSHARE_INFO_1 buffer1 = nullptr;
	entriesRead = totalEntries = resumeHandle = 0;
	status = NetShareEnum(
		nullptr, 1, reinterpret_cast<LPBYTE *>(&buffer1),
		MAX_PREFERRED_LENGTH, &entriesRead, &totalEntries, &resumeHandle);
	if ((status == NERR_Success || status == ERROR_MORE_DATA) && buffer1 != nullptr) {
		for (DWORD i = 0; i < entriesRead; ++i) {
			NetworkShareEntry entry;
			entry.name = WCharToUtf8(buffer1[i].shi1_netname);
			entry.remark = WCharToUtf8(buffer1[i].shi1_remark);
			ClassifyShareType(buffer1[i].shi1_type, entry);
			shares.push_back(std::move(entry));
		}
	}
	if (buffer1 != nullptr) {
		NetApiBufferFree(buffer1);
	}
	return shares;
}

void CollectRunKeyItems(HKEY root, const wchar_t *subKey, REGSAM extraSam,
		const std::string &location, const std::string &scope,
		std::vector<StartupItemEntry> &items) {
	HKEY key = nullptr;
	if (RegOpenKeyExW(root, subKey, 0, KEY_READ | extraSam, &key) != ERROR_SUCCESS) {
		return;
	}
	wchar_t valueName[512];
	BYTE data[4096];
	for (DWORD index = 0;; ++index) {
		DWORD valueNameLen = sizeof(valueName) / sizeof(valueName[0]);
		DWORD dataLen = sizeof(data);
		DWORD type = 0;
		const LONG ret = RegEnumValueW(key, index, valueName, &valueNameLen, nullptr,
			&type, data, &dataLen);
		if (ret == ERROR_NO_MORE_ITEMS) {
			break;
		}
		if (ret != ERROR_SUCCESS) {
			continue; // e.g. value larger than our buffer; skip it
		}
		if (type != REG_SZ && type != REG_EXPAND_SZ) {
			continue;
		}
		// dataLen is a byte count; the value may not be NUL-terminated.
		const wchar_t *wdata = reinterpret_cast<const wchar_t *>(data);
		std::wstring command(wdata, dataLen / sizeof(wchar_t));
		const size_t nul = command.find(L'\0');
		if (nul != std::wstring::npos) {
			command.resize(nul);
		}
		StartupItemEntry entry;
		entry.name = WCharToUtf8(valueName);
		entry.command = TrimAscii(WCharToUtf8(command.c_str()));
		entry.location = location;
		entry.scope = scope;
		items.push_back(std::move(entry));
	}
	RegCloseKey(key);
}

void CollectStartupFolderItems(int csidl, const std::string &scope,
		std::vector<StartupItemEntry> &items) {
	wchar_t folderPath[MAX_PATH] = {};
	if (FAILED(SHGetFolderPathW(nullptr, csidl, nullptr, SHGFP_TYPE_CURRENT, folderPath))) {
		return;
	}
	std::error_code ec;
	const std::filesystem::path dir(folderPath);
	if (!std::filesystem::exists(dir, ec)) {
		return;
	}
	const std::string location = WCharToUtf8(folderPath);
	for (const auto &dirEntry : std::filesystem::directory_iterator(dir, ec)) {
		if (ec) {
			break;
		}
		if (!dirEntry.is_regular_file(ec)) {
			continue;
		}
		const std::string filename = WCharToUtf8(dirEntry.path().filename().wstring().c_str());
		if (_stricmp(filename.c_str(), "desktop.ini") == 0) {
			continue;
		}
		StartupItemEntry entry;
		entry.name = filename;
		entry.command = WCharToUtf8(dirEntry.path().wstring().c_str());
		entry.location = location;
		entry.scope = scope;
		items.push_back(std::move(entry));
	}
}

std::vector<StartupItemEntry> CollectStartupItems() {
	std::vector<StartupItemEntry> items;

	// Registry Run / RunOnce keys. HKLM is read through the native 64-bit view
	// (KEY_WOW64_64KEY); the WOW6432Node paths add 32-bit apps and are absent on
	// 32-bit Windows, so no duplicates arise. HKCU Run keys are not redirected.
	CollectRunKeyItems(HKEY_LOCAL_MACHINE,
		L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Run", KEY_WOW64_64KEY,
		"HKLM\\SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Run", "all_users", items);
	CollectRunKeyItems(HKEY_LOCAL_MACHINE,
		L"SOFTWARE\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Run", KEY_WOW64_64KEY,
		"HKLM\\SOFTWARE\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Run", "all_users", items);
	CollectRunKeyItems(HKEY_LOCAL_MACHINE,
		L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\RunOnce", KEY_WOW64_64KEY,
		"HKLM\\SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\RunOnce", "all_users", items);
	CollectRunKeyItems(HKEY_LOCAL_MACHINE,
		L"SOFTWARE\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\RunOnce", KEY_WOW64_64KEY,
		"HKLM\\SOFTWARE\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\RunOnce", "all_users", items);
	CollectRunKeyItems(HKEY_CURRENT_USER,
		L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Run", 0,
		"HKCU\\SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Run", "current_user", items);
	CollectRunKeyItems(HKEY_CURRENT_USER,
		L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\RunOnce", 0,
		"HKCU\\SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\RunOnce", "current_user", items);

	// Startup folders (per-machine and per-user).
	CollectStartupFolderItems(CSIDL_COMMON_STARTUP, "all_users", items);
	CollectStartupFolderItems(CSIDL_STARTUP, "current_user", items);
	return items;
}

std::string ReadRegistryStringValue(HKEY key, const wchar_t *valueName) {
	wchar_t buffer[1024]{};
	DWORD bufferSize = sizeof(buffer) - sizeof(wchar_t); // leave room for NUL
	DWORD type = 0;
	const LONG query = RegQueryValueExW(key, valueName, nullptr, &type,
		reinterpret_cast<LPBYTE>(buffer), &bufferSize);
	if (query != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ)) {
		return "";
	}
	return TrimAscii(WCharToUtf8(buffer));
}

DWORD ReadRegistryDwordValue(HKEY key, const wchar_t *valueName, DWORD defaultValue) {
	DWORD value = defaultValue;
	DWORD valueSize = sizeof(value);
	DWORD type = 0;
	if (RegQueryValueExW(key, valueName, nullptr, &type,
			reinterpret_cast<LPBYTE>(&value), &valueSize) != ERROR_SUCCESS || type != REG_DWORD) {
		return defaultValue;
	}
	return value;
}

// Entries under HKLM are registered for the machine, so every account sees them.
constexpr const char *kAllUsersScope = "All users";

// Names the account an HKCU entry belongs to. HKEY_CURRENT_USER resolves through
// the token this code runs under, so the name reported here is by construction the
// owner of the hive that was just read -- if MDD ever collects the inventory as a
// service, both the hive and this label move to that service account together.
// A generic label stands in when the name cannot be read, so the field is never
// silently blank.
std::string CurrentUserScopeLabel() {
	wchar_t userName[UNLEN + 1]{};
	DWORD userNameLen = sizeof(userName) / sizeof(userName[0]);
	if (GetUserNameW(userName, &userNameLen) == 0) {
		return "Current user";
	}
	return WCharToUtf8(userName);
}

// The registry records InstallDate as a bare calendar date with no time or
// timezone, while CM wants milliseconds since the epoch. The date is therefore
// anchored at UTC midnight -- the same reading ISO-8601 gives a date-only string,
// and the only one that does not make the value depend on the timezone of the
// host that reported it. Anything that cannot be read as a real date yields no
// timestamp at all, which CM renders as "N/A".
std::optional<long long> ParseInstallDateToEpochMs(const std::string &installDate) {
	// A few installers pad the fields, e.g. Splashtop's "2026/ 7/11".
	std::string compact;
	for (const unsigned char ch : installDate) {
		if (std::isspace(ch) == 0) {
			compact.push_back(static_cast<char>(ch));
		}
	}

	int year = 0;
	int month = 0;
	int day = 0;
	if (compact.size() == 8 && std::all_of(compact.begin(), compact.end(),
			[](unsigned char ch) { return std::isdigit(ch) != 0; })) {
		// YYYYMMDD, the canonical form and the one MSI writes.
		year = std::stoi(compact.substr(0, 4));
		month = std::stoi(compact.substr(4, 2));
		day = std::stoi(compact.substr(6, 2));
	} else {
		// Separated year-first forms such as "2026/7/11" and "2026-07-11". Only
		// year-first is accepted: "07/11/2026" cannot be told apart from
		// "11/07/2026", so month-first values are left untimestamped rather than
		// guessed at and silently shown as the wrong day.
		static const std::regex yearFirstDate(R"(^(\d{4})[/-](\d{1,2})[/-](\d{1,2})$)");
		std::smatch fields;
		if (!std::regex_match(compact, fields, yearFirstDate)) {
			return std::nullopt;
		}
		year = std::stoi(fields[1].str());
		month = std::stoi(fields[2].str());
		day = std::stoi(fields[3].str());
	}

	std::tm utc{};
	utc.tm_year = year - 1900;
	utc.tm_mon = month - 1;
	utc.tm_mday = day;
	const std::time_t seconds = _mkgmtime(&utc);
	// _mkgmtime() normalises rather than rejects out-of-range fields (Feb 30 slides
	// to Mar 2), so the round-tripped fields are compared back against the input to
	// weed out dates that never existed. It reports -1 for years it cannot represent.
	if (seconds == static_cast<std::time_t>(-1) || utc.tm_year != year - 1900 ||
			utc.tm_mon != month - 1 || utc.tm_mday != day) {
		return std::nullopt;
	}
	return static_cast<long long>(seconds) * 1000LL;
}

void CollectInstalledAppsFromKey(HKEY root, const wchar_t *subKey, REGSAM extraSam,
		const std::string &userScope, std::vector<InstalledAppEntry> &apps) {
	HKEY uninstallKey = nullptr;
	if (RegOpenKeyExW(root, subKey, 0, KEY_READ | extraSam, &uninstallKey) != ERROR_SUCCESS) {
		return;
	}
	wchar_t subKeyName[256];
	for (DWORD index = 0;; ++index) {
		DWORD subKeyNameLen = sizeof(subKeyName) / sizeof(subKeyName[0]);
		const LONG ret = RegEnumKeyExW(uninstallKey, index, subKeyName, &subKeyNameLen,
			nullptr, nullptr, nullptr, nullptr);
		if (ret == ERROR_NO_MORE_ITEMS) {
			break;
		}
		if (ret != ERROR_SUCCESS) {
			continue; // e.g. subkey name larger than our buffer; skip it
		}
		HKEY appKey = nullptr;
		if (RegOpenKeyExW(uninstallKey, subKeyName, 0, KEY_READ | extraSam, &appKey) != ERROR_SUCCESS) {
			continue;
		}
		const std::string displayName = ReadRegistryStringValue(appKey, L"DisplayName");
		const DWORD systemComponent = ReadRegistryDwordValue(appKey, L"SystemComponent", 0);
		// Match the "Programs and Features" view: real apps have a name and are
		// not flagged as system components.
		if (!displayName.empty() && systemComponent != 1) {
			InstalledAppEntry entry;
			entry.name = displayName;
			entry.version = ReadRegistryStringValue(appKey, L"DisplayVersion");
			entry.publisher = ReadRegistryStringValue(appKey, L"Publisher");
			// Only the timestamp is reported; the raw registry string stays internal.
			entry.installedTimeMs = ParseInstallDateToEpochMs(
				ReadRegistryStringValue(appKey, L"InstallDate"));
			entry.installLocation = ReadRegistryStringValue(appKey, L"InstallLocation");
			entry.userScope = userScope;
			// 0 means the installer never wrote one -- nothing reports a real zero.
			if (const DWORD estimatedSizeKb = ReadRegistryDwordValue(appKey, L"EstimatedSize", 0); estimatedSizeKb != 0) {
				entry.estimatedSizeKb = estimatedSizeKb;
			}
			apps.push_back(std::move(entry));
		}
		RegCloseKey(appKey);
	}
	RegCloseKey(uninstallKey);
}

std::vector<InstalledAppEntry> CollectInstalledApps() {
	std::vector<InstalledAppEntry> apps;
	// HKLM is read through the native 64-bit view; the WOW6432Node path adds
	// 32-bit apps and is absent on 32-bit Windows, so no duplicates arise.
	CollectInstalledAppsFromKey(HKEY_LOCAL_MACHINE,
		L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall", KEY_WOW64_64KEY,
		kAllUsersScope, apps);
	CollectInstalledAppsFromKey(HKEY_LOCAL_MACHINE,
		L"SOFTWARE\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Uninstall", KEY_WOW64_64KEY,
		kAllUsersScope, apps);
	CollectInstalledAppsFromKey(HKEY_CURRENT_USER,
		L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall", 0,
		CurrentUserScopeLabel(), apps);
	return apps;
}

json11::Json LocalGroupsToJson(const std::vector<LocalGroupEntry> &groups) {
	json11::Json::array result;
	for (const auto &group : groups) {
		json11::Json::array members;
		for (const auto &member : group.members) {
			members.push_back(member);
		}
		result.push_back(json11::Json::object{
			{ "name", group.name },
			{ "comment", group.comment },
			{ "members", members },
		});
	}
	return result;
}

json11::Json UserAccountsToJson(const std::vector<UserAccountEntry> &users) {
	json11::Json::array result;
	for (const auto &user : users) {
		result.push_back(json11::Json::object{
			{ "name", user.name },
			{ "comment", user.comment },
			{ "privilege", user.privilege },
			{ "disabled", user.disabled },
			{ "lockout", user.lockout },
		});
	}
	return result;
}

json11::Json NetworkSharesToJson(const std::vector<NetworkShareEntry> &shares) {
	json11::Json::array result;
	for (const auto &share : shares) {
		result.push_back(json11::Json::object{
			{ "name", share.name },
			{ "path", share.path },
			{ "type", share.type },
			{ "special", share.special },
			{ "remark", share.remark },
		});
	}
	return result;
}

json11::Json StartupItemsToJson(const std::vector<StartupItemEntry> &items) {
	json11::Json::array result;
	for (const auto &item : items) {
		result.push_back(json11::Json::object{
			{ "name", item.name },
			{ "command", item.command },
			{ "location", item.location },
			{ "scope", item.scope },
		});
	}
	return result;
}

json11::Json InstalledAppsToJson(const std::vector<InstalledAppEntry> &apps) {
	json11::Json::array result;
	for (const auto &app : apps) {
		json11::Json::object entry{
			{ "name", app.name },
			{ "version", app.version },
			{ "publisher", app.publisher },
			{ "install_location", app.installLocation },
			{ "user_scope", app.userScope },
		};
		// Omitted when the registry date is missing or malformed, which puts those
		// apps on the same path CM already takes for agents that predate the field.
		if (app.installedTimeMs.has_value()) {
			entry["installed_time"] = static_cast<double>(*app.installedTimeMs);
		}
		// Omitted when absent, for the same reason as installed_time above.
		if (app.estimatedSizeKb.has_value()) {
			entry["size"] = static_cast<double>(*app.estimatedSizeKb);
		}
		result.push_back(std::move(entry));
	}
	return result;
}

std::optional<std::wstring> QueryDeviceInstanceId(unsigned long diskNumber) {
	const HDEVINFO deviceInfo = SetupDiGetClassDevsW(&GUID_DEVINTERFACE_DISK, nullptr, nullptr,
													DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
	if (deviceInfo == INVALID_HANDLE_VALUE) {
		return std::nullopt;
	}

	std::optional<std::wstring> instanceId;
	SP_DEVICE_INTERFACE_DATA interfaceData{};
	interfaceData.cbSize = sizeof(interfaceData);
	for (DWORD index = 0; SetupDiEnumDeviceInterfaces(deviceInfo, nullptr, &GUID_DEVINTERFACE_DISK,
													  index, &interfaceData); ++index) {
		DWORD required = 0;
		SetupDiGetDeviceInterfaceDetailW(deviceInfo, &interfaceData, nullptr, 0, &required, nullptr);
		if (required == 0) {
			continue;
		}

		std::vector<std::byte> buffer(required);
		auto *detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W *>(buffer.data());
		detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
		SP_DEVINFO_DATA deviceData{};
		deviceData.cbSize = sizeof(deviceData);
		if (!SetupDiGetDeviceInterfaceDetailW(deviceInfo, &interfaceData, detail, required, nullptr, &deviceData)) {
			continue;
		}

		HANDLE device = CreateFileW(detail->DevicePath, 0, FILE_SHARE_READ | FILE_SHARE_WRITE,
									nullptr, OPEN_EXISTING, 0, nullptr);
		if (device == INVALID_HANDLE_VALUE) {
			continue;
		}
		STORAGE_DEVICE_NUMBER deviceNumber{};
		DWORD returned = 0;
		const BOOL ok = DeviceIoControl(device, IOCTL_STORAGE_GET_DEVICE_NUMBER, nullptr, 0,
										&deviceNumber, sizeof(deviceNumber), &returned, nullptr);
		CloseHandle(device);
		if (!ok || deviceNumber.DeviceNumber != diskNumber) {
			continue;
		}

		wchar_t id[MAX_DEVICE_ID_LEN] = {};
		if (SetupDiGetDeviceInstanceIdW(deviceInfo, &deviceData, id, MAX_DEVICE_ID_LEN, nullptr)) {
			instanceId = id;
		}
		break;
	}

	SetupDiDestroyDeviceInfoList(deviceInfo);
	return instanceId;
}

// DTK rewrites the serial of SCSI-attached drives to the USB serial of the enclosure
// (USBUtils.cpp GetBriefDriveInfo). Every OTP record is keyed by that value, so the same
// substitution has to happen here or none of the lookups match.
std::optional<std::string> QueryUsbEnclosureSerial(const std::wstring &deviceInstanceId) {
	DEVINST devInst = 0;
	if (CM_Locate_DevNodeW(&devInst, const_cast<DEVINSTID_W>(deviceInstanceId.c_str()),
						   CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS) {
		return std::nullopt;
	}

	for (int depth = 0; depth < 8; ++depth) {
		DEVINST parent = 0;
		if (CM_Get_Parent(&parent, devInst, 0) != CR_SUCCESS) {
			break;
		}
		wchar_t parentId[MAX_DEVICE_ID_LEN] = {};
		if (CM_Get_Device_IDW(parent, parentId, MAX_DEVICE_ID_LEN, 0) != CR_SUCCESS) {
			break;
		}

		std::wstring id(parentId);
		if (id.rfind(L"USB\\", 0) == 0) {
			const size_t separator = id.find_last_of(L'\\');
			std::wstring serial = (separator == std::wstring::npos) ? id : id.substr(separator + 1);
			if (serial.rfind(L"MSFT30", 0) == 0) {
				serial = serial.substr(6);
			}
			if (serial.empty()) {
				return std::nullopt;
			}
			return WCharToUtf8(serial.c_str());
		}
		devInst = parent;
	}
	return std::nullopt;
}

std::optional<std::string> QueryStorageDescriptorSerial(unsigned long diskNumber) {
	const std::wstring physicalDrivePath = LR"(\\.\PhysicalDrive)" + std::to_wstring(diskNumber);
	HANDLE diskHandle = CreateFileW(
		physicalDrivePath.c_str(),
		0,
		FILE_SHARE_READ | FILE_SHARE_WRITE,
		nullptr,
		OPEN_EXISTING,
		0,
		nullptr);
	if (diskHandle == INVALID_HANDLE_VALUE) {
		return std::nullopt;
	}

	STORAGE_PROPERTY_QUERY query{};
	query.PropertyId = StorageDeviceProperty;
	query.QueryType = PropertyStandardQuery;

	std::vector<std::byte> buffer(1024);
	DWORD bytesReturned = 0;
	const BOOL ok = DeviceIoControl(
		diskHandle,
		IOCTL_STORAGE_QUERY_PROPERTY,
		&query,
		sizeof(query),
		buffer.data(),
		static_cast<DWORD>(buffer.size()),
		&bytesReturned,
		nullptr);
	CloseHandle(diskHandle);

	if (!ok || bytesReturned < sizeof(STORAGE_DEVICE_DESCRIPTOR)) {
		return std::nullopt;
	}

	const auto *descriptor = reinterpret_cast<const STORAGE_DEVICE_DESCRIPTOR *>(buffer.data());
	const DWORD offset = descriptor->SerialNumberOffset;
	if (offset == 0 || offset >= bytesReturned) {
		return std::nullopt;
	}

	const std::string serial = TrimAscii(reinterpret_cast<const char *>(buffer.data()) + offset);
	if (serial.empty()) {
		return std::nullopt;
	}
	return serial;
}

} // namespace

std::string GetDriveSerialNumber() {
	const std::wstring driveRoot = GetDriveLetter();
	if (driveRoot.empty()) {
		return {};
	}
	const auto diskNumber = GetDiskNumberForDrive(driveRoot);
	if (!diskNumber.has_value()) {
		return {};
	}

	const auto instanceId = QueryDeviceInstanceId(*diskNumber);
	if (instanceId.has_value() && instanceId->rfind(L"SCSI\\", 0) == 0) {
		const auto enclosureSerial = QueryUsbEnclosureSerial(*instanceId);
		if (enclosureSerial.has_value()) {
			return *enclosureSerial;
		}
	}
	return QueryStorageDescriptorSerial(*diskNumber).value_or(std::string());
}

std::string WCharToUtf8(const wchar_t *wstr) {
	if (!wstr)
		return {};

	int size = WideCharToMultiByte(
			CP_UTF8, 0,
			wstr, -1,
			nullptr, 0,
			nullptr, nullptr);

	std::string result(size - 1, '\0'); // exclude null terminator

	WideCharToMultiByte(
			CP_UTF8, 0,
			wstr, -1,
			result.data(), size,
			nullptr, nullptr);

	return result;
}

DriveException::DriveException(const wchar_t *message) :
		std::exception((std::string("Drive error: ") + WCharToUtf8(message)).c_str()) {}
/**
 * @brief Validate drive path (Ex: "C:\\")
 * @param drivePath Drive path to validate
 * @param errorMessage Error message if validation fails
 */
bool IsValidDrivePath(const wchar_t *drivePath, std::optional<std::wstring>& errorMessage) {
	if (drivePath == nullptr || drivePath[0] == L'\0') {
		errorMessage = L"Drive path is empty.";
		return false;
	}

	// Normalize: must end with backslash
	size_t len = wcslen(drivePath);
	if (drivePath[len - 1] != L'\\') {
		errorMessage = L"Drive path \"" + std::wstring(drivePath) + L"\" must end with a backslash.";
		return false;
	}

	// Check path exists
	DWORD attrs = GetFileAttributesW(drivePath);
	if (attrs == INVALID_FILE_ATTRIBUTES) {
		errorMessage = L"Drive path \"" + std::wstring(drivePath) + L"\" does not exist.";
		return false;
	}

	// Must be a directory
	if (!(attrs & FILE_ATTRIBUTE_DIRECTORY)) {
		errorMessage = L"Drive path \"" + std::wstring(drivePath) + L"\" is not a directory.";
		return false;
	}

	// Check that this path is a root drive or mount point
	wchar_t volumeName[MAX_PATH]{};
	wchar_t fsName[MAX_PATH]{};

	if (!GetVolumeInformationW(
				drivePath,
				volumeName,
				MAX_PATH,
				nullptr,
				nullptr,
				nullptr,
				fsName,
				MAX_PATH)) {
		errorMessage = L"Failed to get volume information for drive path.";
		return false;
	}

	std::regex ntfsRegex("NTFS");
	std::wcmatch match;
	if (!std::regex_match(WCharToUtf8(fsName), ntfsRegex)) {
		errorMessage = L"Drive path \"" + std::wstring(drivePath) + L"\" is not NTFS.";
		return false;
	}

	return true;
}
/**
 * @brief Get drive space information
 * @param drivePath Drive path
 * @param out Output drive space information (total, used, available)
 * @throw DriveException if drive path is invalid or information cannot be retrieved
 */
bool GetDriveSpace(const wchar_t *drivePath, DriveSpace &out) {
	
	std::optional<std::wstring> errorMessage;
	if (!IsValidDrivePath(drivePath, errorMessage)) {
		if (errorMessage.has_value()) {
			throw DriveException(errorMessage->c_str());
		} else {
			throw DriveException(L"Drive path is not valid");
		}
	}
	
	ULARGE_INTEGER freeBytesAvailable{};
	ULARGE_INTEGER totalNumberOfBytes{};
	ULARGE_INTEGER totalNumberOfFreeBytes{};

	if (!GetDiskFreeSpaceExW(
				drivePath,
				&freeBytesAvailable, // Available to caller
				&totalNumberOfBytes, // Total size
				&totalNumberOfFreeBytes)) // Total free
	{
		return false;
	}

	out.total = totalNumberOfBytes.QuadPart;
	out.available = freeBytesAvailable.QuadPart;
	out.used = out.total - totalNumberOfFreeBytes.QuadPart;

	return true;
}
MDDSpaceWarningLevel ShouldWarnDriveCleaning(std::optional<std::wstring> drivePath) {

	std::wstring pathStr(drivePath.value_or(GetDriveLetter()));
	
	DriveSpace space{};
	if (!GetDriveSpace(pathStr.c_str(), space)) {
		throw DriveException(L"Failed to get drive space information.");
	}

	std::error_code erc;
	bool stateDirExists = false;
	if (std::filesystem::exists(pathStr + L"\\tools\\state")) {
		stateDirExists = true;
	}

	if (stateDirExists && ConvertTo<SizeUnit::GB>(space.available) < 1.5) {
		return MDDSpaceWarningLevel::Warning;
	} else if (!stateDirExists && ConvertTo<SizeUnit::MB>(space.available) < 3.0) {
		return MDDSpaceWarningLevel::Critical;
	}
	return MDDSpaceWarningLevel::Normal;
}
MDDSpaceWarningLevel ShouldWarnDriveCleaning(const wchar_t *drivePath) {
	if (drivePath != nullptr) {
		return ShouldWarnDriveCleaning(std::optional<std::wstring>(std::wstring(drivePath)));
	}
	return ShouldWarnDriveCleaning();
}

std::string GetCurrentDriveType() {
	const std::wstring driveRoot = GetDriveLetter();
	if (driveRoot.empty()) {
		return "Developer Mode";
	}

	const auto diskNumber = GetDiskNumberForDrive(driveRoot);
	if (!diskNumber.has_value()) {
		return "Unknown";
	}

	const auto deviceName = QueryStorageDescriptorName(*diskNumber);
	if (!deviceName.has_value()) {
		return "Unknown";
	}

	return MapDriveType(*deviceName);
}

std::string GetDiskStatusJson() {
	const DWORD logicalDrives = GetLogicalDrives();
	std::vector<std::string> entries;

	for (wchar_t driveLetter = L'A'; driveLetter <= L'Z'; ++driveLetter) {
		if ((logicalDrives & (1UL << (driveLetter - L'A'))) == 0) {
			continue;
		}

		const std::wstring driveRoot = std::wstring(1, driveLetter) + L":\\";
		const UINT driveType = GetDriveTypeW(driveRoot.c_str());
		if (driveType != DRIVE_FIXED && driveType != DRIVE_REMOVABLE) {
			continue;
		}

		const auto entry = BuildDiskStatusEntry(driveRoot);
		if (!entry.has_value()) {
			continue;
		}
		entries.push_back(DiskStatusEntryToJson(*entry));
	}

	std::ostringstream oss;
	oss << "{\"disk_status\":[";
	for (size_t i = 0; i < entries.size(); ++i) {
		if (i > 0) {
			oss << ",";
		}
		oss << entries[i];
	}
	oss << "]}";
	return oss.str();
}

std::string GetSummaryInformationJson() {
	const auto [ip, mac] = GetPrimaryIpAndMac();
	const std::string cpuName = GetCpuName();
	SYSTEM_INFO systemInfo{};
	GetNativeSystemInfo(&systemInfo);
	const std::string memory = GetMemoryGiBString();
	const std::string driveType = GetCurrentDriveType();
	const std::string diskStatusArray = ExtractDiskStatusArrayJson(GetDiskStatusJson());
	const LocationInfo locationInfo = GetLocationInfo();
	const BiosInfo biosInfo = GetBiosInfo();

	std::ostringstream oss;
	oss << "{"
		<< "\"ip\":\"" << JsonEscape(ip) << "\","
		<< "\"mac\":\"" << JsonEscape(mac) << "\","
		<< "\"cpu\":\"" << JsonEscape(cpuName) << "\","
		<< "\"cpu_cores\":\"" << JsonEscape(std::to_string(systemInfo.dwNumberOfProcessors)) << "\","
		<< "\"memory\":\"" << JsonEscape(memory) << "\","
		<< "\"location\":{"
		<< "\"country\":\"" << JsonEscape(locationInfo.country) << "\","
		<< "\"country_code\":\"" << JsonEscape(locationInfo.countryCode) << "\","
		<< "\"region\":\"" << JsonEscape(locationInfo.region) << "\","
		<< "\"region_name\":\"" << JsonEscape(locationInfo.regionName) << "\","
		<< "\"city\":\"" << JsonEscape(locationInfo.city) << "\","
		<< "\"latitude\":\"" << JsonEscape(locationInfo.latitude) << "\","
		<< "\"longitude\":\"" << JsonEscape(locationInfo.longitude) << "\","
		<< "\"zip\":\"" << JsonEscape(locationInfo.zip) << "\""
		<< "},"
		<< "\"bios_info\":{"
		<< "\"bios_name\":\"" << JsonEscape(biosInfo.biosName) << "\","
		<< "\"bios_version\":\"" << JsonEscape(biosInfo.biosVersion) << "\","
		<< "\"bios_release_date\":\"" << JsonEscape(biosInfo.biosReleaseDate) << "\","
		<< "\"firmware_update_avai\":\"" << JsonEscape(biosInfo.firmwareUpdateAvai) << "\""
		<< "},"
		<< "\"drive_type\":\"" << JsonEscape(driveType) << "\","
		<< "\"disk_status\":" << diskStatusArray
		<< "}";
	return oss.str();
}

std::string GetInventoryInformationJson() {
	const json11::Json inventory = json11::Json::object{
		{ "user_groups", LocalGroupsToJson(CollectLocalGroups()) },
		{ "user_privileges", UserAccountsToJson(CollectLocalUsers()) },
		{ "network_shares", NetworkSharesToJson(CollectNetworkShares()) },
		{ "startup_items", StartupItemsToJson(CollectStartupItems()) },
		{ "installed_apps", InstalledAppsToJson(CollectInstalledApps()) },
	};
	return inventory.dump();
}

std::filesystem::path GetExeDir() {
	wchar_t buf[MAX_PATH];
	GetModuleFileNameW(nullptr, buf, MAX_PATH);
	return std::filesystem::path(buf).parent_path();
}

std::string sha256File(const std::filesystem::path &path) {
	std::ifstream file(path, std::ios::binary);
	if (!file)
		return {};

	SHA256_CTX ctx;
	SHA256_Init(&ctx);

	char buffer[8192];
	while (file.read(buffer, sizeof(buffer)) || file.gcount()) {
		SHA256_Update(&ctx, buffer, file.gcount());
	}

	unsigned char hash[SHA256_DIGEST_LENGTH];
	SHA256_Final(hash, &ctx);

	std::ostringstream oss;
	for (unsigned char c : hash)
		oss << std::hex << std::setw(2) << std::setfill('0') << (int)c;

	return oss.str();
}

int RunHidden(const std::wstring &cmdLine) {
	// When the host is a GUI process without a console, console children (e.g. 7z) can
	// flash or allocate a console if default std handles are used. Redirect stdio to NUL
	// and inherit that handle so no terminal window appears.
	SECURITY_ATTRIBUTES sa{};
	sa.nLength = sizeof(sa);
	sa.lpSecurityDescriptor = nullptr;
	sa.bInheritHandle = TRUE;

	const HANDLE hNul = CreateFileW(
			L"NUL",
			GENERIC_READ | GENERIC_WRITE,
			FILE_SHARE_READ | FILE_SHARE_WRITE,
			&sa,
			OPEN_EXISTING,
			0,
			nullptr);
	if (hNul == INVALID_HANDLE_VALUE) {
		return -1;
	}

	STARTUPINFOW si{};
	si.cb = sizeof(si);
	si.dwFlags = STARTF_USESHOWWINDOW | STARTF_USESTDHANDLES;
	si.wShowWindow = SW_HIDE;
	si.hStdInput = hNul;
	si.hStdOutput = hNul;
	si.hStdError = hNul;

	PROCESS_INFORMATION pi{};

	// CreateProcess requires writable buffer
	std::wstring mutableCmd = cmdLine;

	const DWORD creationFlags = CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT;
	const BOOL ok = CreateProcessW(
			nullptr,
			mutableCmd.data(),
			nullptr,
			nullptr,
			TRUE,
			creationFlags,
			nullptr,
			nullptr,
			&si,
			&pi);

	CloseHandle(hNul);

	if (!ok) {
		return -1;
	}

	WaitForSingleObject(pi.hProcess, INFINITE);

	DWORD exitCode = 0;
	GetExitCodeProcess(pi.hProcess, &exitCode);

	CloseHandle(pi.hProcess);
	CloseHandle(pi.hThread);

	return static_cast<int>(exitCode);
}

/* FD-7796: engine manifests (files[].name in the YAML) come from a signed
   update bundle but are still attacker-controlled input for the purposes of
   this function -- lexically_normal alone does not stop a name of
   "..\..\Windows\System32\evil.dll" or an absolute path from resolving
   outside extractDir. Verify that the final destination is a descendant of
   extractDir. Used by RenameExtractedFiles (rename target) and
   extractionNeeded (hash-check target) below. */
static bool IsPathWithin(const std::filesystem::path &base, const std::filesystem::path &target) {
	namespace fs = std::filesystem;
	std::error_code ec;
	fs::path absBase = fs::absolute(base, ec).lexically_normal();
	if (ec) return false;
	fs::path absTarget = fs::absolute(target, ec).lexically_normal();
	if (ec) return false;
	auto b = absBase.wstring();
	auto t = absTarget.wstring();
	if (!b.empty() && b.back() != fs::path::preferred_separator) {
		b.push_back(fs::path::preferred_separator);
	}
	return t.size() >= b.size() && std::equal(b.begin(), b.end(), t.begin());
}

void RenameExtractedFiles(const std::filesystem::path &extractDir, const std::filesystem::path &yamlFile) {
	namespace fs = std::filesystem;
	YAML::Node root = YAML::LoadFile(yamlFile.string());
	if (!root || !root.IsMap())
		throw std::runtime_error("Invalid YAML root");

	YAML::Node files = root["files"];
	if (!files || !files.IsSequence())
		throw std::runtime_error("YAML files node is missing or not a sequence");

	std::unordered_map<std::string, size_t> hashCount;
	for (const auto &node : files) {
		hashCount[node["hash"].as<std::string>()]++;
	}

	for (const auto &node : files) {
		std::string hash = node["hash"].as<std::string>();
		std::string name = node["name"].as<std::string>();

		fs::path dst = (extractDir / fs::path(name)).lexically_normal().make_preferred();
		if (!IsPathWithin(extractDir, dst)) {
			throw std::runtime_error("YAML entry escapes extraction directory: " + name);
		}
		fs::create_directories(dst.parent_path());

		fs::path src = extractDir / hash;

		auto &counter = hashCount[hash];

		if (!fs::exists(src)) {
			continue;
		}

		if (counter > 1) {
			fs::copy_file(src, dst, fs::copy_options::overwrite_existing);
		} else {
			fs::rename(src, dst);
		}

		counter--;
	}
}

// The database folder location differs per engine (eset/database, bitdefender/x64/database, ...),
// so locate it by name under the engine folder instead of hardcoding the path
static std::filesystem::path FindDatabaseFolder(const std::filesystem::path &root) {
	namespace fs = std::filesystem;
	std::error_code ec;
	for (auto it = fs::recursive_directory_iterator(root, fs::directory_options::skip_permission_denied, ec);
			!ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
		std::error_code dirEc;
		if (it->is_directory(dirEc) && it->path().filename() == "database")
			return it->path();
	}
	return {};
}

// updates\wins_defs, where the toolkit stages the Windows engine packages. Resolved from the
// calling exe's folder, the convention the rest of this file follows: MDE's In-Session exe runs
// from <drive>\tools\CTR, two levels below the drive root.
static std::filesystem::path WinsDefsFolder() {
	return GetExeDir() / ".." / ".." / "updates" / "wins_defs";
}

// The package carrying <engineName>'s database: updates\wins_defs\<engineName>*.zip.
// Empty when wins_defs is missing or holds no package for this engine.
static std::filesystem::path FindEnginePackage(const std::string &engineName) {
	namespace fs = std::filesystem;
	const fs::path engineFolder = WinsDefsFolder();
	const std::regex re("^" + engineName + ".*\\.zip$", std::regex_constants::icase);

	std::error_code ec;
	for (const auto &entry : fs::directory_iterator(engineFolder, ec)) {
		if (!entry.is_regular_file())
			continue;

		if (std::regex_match(entry.path().filename().string(), re))
			return entry.path();
	}
	return {};
}

bool ExtractWith7Zip(const std::string& engineName, const std::string &outDir, std::string *errorMsg, bool *incomplete = nullptr) {
	namespace fs = std::filesystem;
	fs::path exeDir = GetExeDir();
	fs::path sevenZip = exeDir / "7z.exe";

	// build paths properly
	fs::path engineFolder = WinsDefsFolder();
	fs::path outPath = exeDir / outDir;
	
	if (!fs::exists(engineFolder)) {
		if (errorMsg)
			*errorMsg = "wins_defs folder not exists";
		return false;
	}

	fs::path zipPath = FindEnginePackage(engineName);

	if (!fs::exists(sevenZip)) {
		if (errorMsg)
			*errorMsg = "7z.exe not found";
		return false;
	}

	if (!fs::exists(zipPath)) {
		if (errorMsg)
			*errorMsg = "ZIP file not found: " + zipPath.string();
		return false;
	}

	// Remove only the stale database folder before extracting, leave the rest of the engine folder untouched.
	// dbDir may point at the engine folder (eset, agatha) or at the database folder itself (bitdefender)
	fs::path dbPath;
	if (outPath.lexically_normal().filename() == "database")
		dbPath = outPath;
	else
		dbPath = FindDatabaseFolder(outPath);
	if (!dbPath.empty()) {
		std::error_code ec;
		fs::remove_all(dbPath, ec);
		if (ec) {
			if (errorMsg)
				*errorMsg = "Failed to clean the database folder: " + ec.message();
			return false;
		}
	}

	std::wstring cmd = L"\"" + sevenZip.wstring() + L"\" x \"" + zipPath.wstring() + L"\" -o\"" + outPath.wstring() + L"\" -y";
	int rc = RunHidden(cmd);

	if (rc == -1) {
		if (errorMsg)
			*errorMsg = "Failed to launch 7-Zip" ;
		return false;
	}

	if (rc != 0 && rc != 1) {
		if (errorMsg)
			*errorMsg = "The engine database could not be extracted (7-Zip error, code " + std::to_string(rc) + ").\nPlease use MetaDefender Toolkit to recopy the engine and try again.";
		return false;
	}

	if (rc == 1) {
		// 7-Zip's rc == 1 means some files could not be unpacked, so the engine folder may be
		// incomplete. The caller has to know: it must then keep the package, which is the only
		// copy of whatever is missing.
		if (incomplete)
			*incomplete = true;
		if (errorMsg)
			*errorMsg = "Extraction completed with warnings";
	}

	//Rename extracted file
	fs::path ymlPath;
	std::regex ymlRe("^" + engineName + ".*\\.yml$", std::regex_constants::icase);
	if (!fs::exists(engineFolder) || !fs::is_directory(engineFolder)) {
		throw std::runtime_error("Folder does not exist: " + engineFolder.string());
	}

	//find .yml file of engine in wins_defs
	for (const auto &entry : fs::directory_iterator(engineFolder)) {
		if (!entry.is_regular_file())
			continue;

		const fs::path &p = entry.path();
		const std::string filename = p.filename().string();

		if (std::regex_match(filename, ymlRe)) {
			ymlPath = p;
			break;
		}
	}
	RenameExtractedFiles(outPath, ymlPath);
	return true;
}

bool needExtract(const std::string &engineName, const std::string &dbDir, std::string *errorMsg) {
	namespace fs = std::filesystem;
	try {
		fs::path exeDir = GetExeDir();
		fs::path engineFolder = WinsDefsFolder();

		if (!fs::exists(engineFolder) || !fs::is_directory(engineFolder)) {
			throw std::runtime_error("Folder does not exist: " + engineFolder.string());
		}

		// find engine YAML
		std::regex re("^" + engineName + ".*\\.ya?ml$",std::regex_constants::icase);

		fs::path ymlPath;
		for (const auto &entry : fs::directory_iterator(engineFolder)) {
			if (!entry.is_regular_file())
				continue;

			const fs::path &p = entry.path();
			if (std::regex_match(p.filename().string(), re)) {
				ymlPath = p;
				break;
			}
		}

		if (ymlPath.empty()) {
			throw std::runtime_error("yml path is empty");
		}

		fs::path extractFolder = exeDir / dbDir;

		auto checkFile = [&](const std::string &name, const std::string &expectedHash) -> bool {
			fs::path filePath = (extractFolder / fs::path(name)).lexically_normal().make_preferred();
			// FD-7796: same guard as RenameExtractedFiles -- treat an escaping
			// manifest entry as "extraction needed" so the write step above
			// re-runs and its throw stops the update from ever succeeding.
			if (!IsPathWithin(extractFolder, filePath)) {
				return false;
			}
			if (!fs::exists(filePath)) {
				return false;
			}

			std::string computed = sha256File(filePath);

			return _stricmp(computed.c_str(), expectedHash.c_str()) == 0;
		};

		YAML::Node root = YAML::LoadFile(ymlPath.string());
		YAML::Node files = root["files"];

		if (!files || !files.IsSequence()) {
			throw std::runtime_error("Invalid YAML: 'files' is missing or not a sequence");
		}

		// check every file
		for (const auto &f : files) {
			std::string hash = f["hash"].as<std::string>();
			std::string name = f["name"].as<std::string>();

			if (!checkFile(name, hash)) {
				return true; // extraction needed
			}
		}

		return false; // everything present and valid
	} catch (const std::exception &e) {
		if (errorMsg)
			*errorMsg = e.what();
		return true; // safest behavior: re-extract
	}
}

/* FD-8015: the package in updates\wins_defs is only needed until the engine folder holds the
   unpacked, hash-verified files. Past that it is dead weight on a volume the reports and the
   support package already compete for, so extractEngineDB drops it once the engine is ready.

   Only the .zip. The matching .yml stays behind on purpose: needExtract() hash-checks every
   extracted file against that manifest at the start of each scan, so deleting it would make the
   next run throw "yml path is empty", fall into the catch that answers "re-extract", and then
   fail with "ZIP file not found" -- engines would look broken from the second scan onwards. The
   manifest is a few KB; the package is hundreds of MB.

   Never fails the caller. The engine is extracted and usable whether or not the package goes
   away, so a read-only volume or a locked file is logged, not reported as an extraction error. */
static void RemoveEnginePackage(const std::string &engineName) {
	namespace fs = std::filesystem;
	try {
		const fs::path zipPath = FindEnginePackage(engineName);
		if (zipPath.empty()) {
			return; // already removed by an earlier scan, or never staged
		}

		std::error_code ec;
		if (fs::remove(zipPath, ec) && !ec) {
			logging::Write(logging::Level::Info,
					"[RemoveEnginePackage] removed " + zipPath.filename().string());
		} else {
			logging::Write(logging::Level::Warn,
					"[RemoveEnginePackage] could not remove " + zipPath.string() +
							(ec ? ": " + ec.message() : " (already gone)"));
		}
	} catch (const std::exception &e) {
		logging::Write(logging::Level::Warn,
				std::string("[RemoveEnginePackage] could not look for the package: ") + e.what());
	}
}

bool extractEngineDB(std::string engineName, std::string dbDir, std::string *errorMsg) {
	std::lock_guard<std::mutex> lock(g_extractDbMutex);
	// Validate inputs
	namespace fs = std::filesystem;
	if (engineName.empty()) {
		if (errorMsg)
			*errorMsg = "Engine name is empty";
		return false;
	}

	// Normalize to lowercase so the engine name and folder are canonical (e.g. ESET -> eset)
	std::transform(engineName.begin(), engineName.end(), engineName.begin(),
			[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	std::transform(dbDir.begin(), dbDir.end(), dbDir.begin(),
			[](unsigned char c) { return static_cast<char>(std::tolower(c)); });

	if (std::find(engineList.begin(), engineList.end(), engineName) == engineList.end()) {
		if (errorMsg)
			*errorMsg = "Not support";
		return false;
	}

	if (dbDir.empty()) {
		if (errorMsg)
			*errorMsg = "Destination directory is empty";
		return false;
	}
	
	auto res = needExtract(engineName, dbDir, errorMsg);
	if (res) {
		bool incompleteExtract = false;
		auto isExtractSuccess =  ExtractWith7Zip(engineName, dbDir, errorMsg, &incompleteExtract);
		fs::path lastUpdateFile = fs::path(dbDir) / "last_update_db_time";
		std::ofstream lastUpdateDB(lastUpdateFile, std::ios::out);
		if (!lastUpdateDB.is_open()) {
			return false;
		}
		if (isExtractSuccess) {
			lastUpdateDB <<std::time(nullptr) << "\n";
			// FD-8015: the engine folder now holds the unpacked files, so the package has served
			// its purpose -- unless 7-Zip reported a partial extraction, in which case it is the
			// only copy of the files it could not unpack and has to stay.
			if (!incompleteExtract) {
				RemoveEnginePackage(engineName);
			}
			return true;
		} else {
			lastUpdateDB << "\n";
			return false;
		}
	} else {
		fs::path lastupdatefile = fs::path(dbDir) / "last_update_db_time";
		if (!fs::exists(lastupdatefile)) {
			std::ofstream lastupdatedb(lastupdatefile, std::ios::out);
			if (!lastupdatedb.is_open()) {
				return false;
			}
			lastupdatedb << std::time(nullptr) << "\n";
		}
		// FD-8015: nothing to extract -- needExtract() just hash-verified every file in the
		// manifest against the engine folder, so the package has already served its purpose. This
		// is the path a drive extracted by an earlier build takes, and it is how a package left
		// behind before this fix finally gets cleaned up.
		RemoveEnginePackage(engineName);
		return true;
	}
	return false; //should not be here
}
// <drive root>\configuration\configuration.json -- the drive configuration file shared with the Creator app
static std::filesystem::path GetConfigurationJsonPath() {
	return GetExeDir().root_path() / "configuration" / "configuration.json";
}

// compliance_status issue values (matching the MDE format)
static constexpr int kComplianceOk = 0;
static constexpr int kComplianceIssue = 1;
static constexpr int kComplianceIgnored = -1; // category disabled by policy

static const char *const kComplianceCategories[] = {"Antivirus", "Operating_System", "Hard_Disk_Encryption"};

// Policy format: {"Antivirus": bool, "Operating_System": bool, "Hard_Disk_Encryption": bool}
// true = assess the category, false = ignore it (issue -1 in the compliance status)
static bool IsValidCompliancePolicy(const json11::Json &policy, std::string *errorMsg) {
	if (!policy.is_object()) {
		if (errorMsg)
			*errorMsg = "policy must be a JSON object";
		return false;
	}
	for (const char *category : kComplianceCategories) {
		if (!policy[category].is_bool()) {
			if (errorMsg)
				*errorMsg = std::string("key \"") + category + "\" is missing or not a boolean";
			return false;
		}
	}
	return true;
}

bool SaveCompliancePolicy(const json11::Json &policy, std::string *errorMsg) {
	namespace fs = std::filesystem;
	try {
		std::string policyErr;
		if (!IsValidCompliancePolicy(policy, &policyErr)) {
			if (errorMsg)
				*errorMsg = "Invalid policy format: " + policyErr;
			return false;
		}

		std::lock_guard<std::mutex> lock(g_compliancePolicyMutex);
		const fs::path configurationPath = GetConfigurationJsonPath();

		// Load existing configuration.json (if any) so the other settings are preserved
		std::string parseErr;
		json11::Json::object root;
		if (fs::exists(configurationPath)) {
			std::ifstream in(configurationPath, std::ios::in | std::ios::binary);
			if (!in.is_open()) {
				if (errorMsg)
					*errorMsg = "Cannot open for reading: " + configurationPath.string();
				return false;
			}
			const std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
			in.close();
			if (!content.empty()) {
				const json11::Json existing = json11::Json::parse(content, parseErr);
				if (!parseErr.empty() || !existing.is_object()) {
					// Refuse to overwrite a file we cannot parse: the other settings would be lost
					if (errorMsg)
						*errorMsg = "Existing configuration.json is not a valid JSON object: " + parseErr;
					return false;
				}
				root = existing.object_items();
			}
		} else {
			std::error_code ec;
			fs::create_directories(configurationPath.parent_path(), ec);
			if (ec) {
				if (errorMsg)
					*errorMsg = "Cannot create configuration directory: " + ec.message();
				return false;
			}
		}

		root[kCompliancePolicyKey] = policy;

		// Write to a temp file first, then rename, so configuration.json is never half-written
		const fs::path tmpPath = configurationPath.string() + ".tmp";
		{
			std::ofstream out(tmpPath, std::ofstream::trunc | std::ofstream::out | std::ofstream::binary);
			if (!out.is_open()) {
				if (errorMsg)
					*errorMsg = "Cannot open for writing: " + tmpPath.string();
				return false;
			}
			out << json11::Json(root).dump();
			out.close();
			if (out.fail()) {
				if (errorMsg)
					*errorMsg = "Failed to write: " + tmpPath.string();
				return false;
			}
		}
		fs::rename(tmpPath, configurationPath); // throws on failure
		return true;
	} catch (const std::exception &e) {
		if (errorMsg)
			*errorMsg = e.what();
		return false;
	}
}

static json11::Json MakeCategory(const std::string &categoryId, int issue) {
	return json11::Json::object{
		{"category_id", categoryId},
		{"issue", issue},
	};
}

// Pass if at least one antivirus product is running and up-to-date
static json11::Json EvaluateAntivirus(const json11::Json &avProducts, bool enabled) {
	if (!enabled)
		return MakeCategory("Antivirus", kComplianceIgnored);

	bool anyHealthy = false;
	for (const auto &av : avProducts.array_items()) {
		const bool running = av["Running"].int_value() == 1;
		const bool upToDate = av["count_behind"].int_value() <= 0; // 0 = current, <0 = not tracked
		anyHealthy = anyHealthy || (running && upToDate);
	}
	return MakeCategory("Antivirus", anyHealthy ? kComplianceOk : kComplianceIssue);
}

// Pass if the OS reports no missing patches
static json11::Json EvaluateOperatingSystem(const json11::Json &osInfoList, bool enabled) {
	if (!enabled)
		return MakeCategory("Operating_System", kComplianceIgnored);

	int issue = kComplianceIssue; // no OS info = non-compliant
	if (!osInfoList.array_items().empty()) {
		const json11::Json &missingPatches = osInfoList.array_items().front()["OS_Missing_Patches"];
		issue = (missingPatches.is_array() && missingPatches.array_items().empty()) ? kComplianceOk : kComplianceIssue;
	}
	return MakeCategory("Operating_System", issue);
}

// Pass if the system volume (e.g. C:) is fully encrypted by at least one product
static json11::Json EvaluateHardDiskEncryption(const json11::Json &hde, bool enabled) {
	if (!enabled)
		return MakeCategory("Hard_Disk_Encryption", kComplianceIgnored);

	// Derive the system drive letter from "SystemVolume" (e.g. "C:\WINDOWS\system32" -> "C:")
	std::string systemDrive = "C:";
	const std::string &systemVolume = hde["SystemVolume"].string_value();
	if (systemVolume.size() >= 2 && systemVolume[1] == ':')
		systemDrive = systemVolume.substr(0, 2);

	bool systemDriveEncrypted = false;
	for (const auto &product : hde["products"].array_items()) {
		const json11::Json &volume = product["Encrypted_Volumes"][systemDrive];
		systemDriveEncrypted = systemDriveEncrypted
			|| (volume.is_object() && volume["Encryption_State"]["ENCRYPTIONSTATE"].int_value() == 2); // 2 = fully encrypted
	}
	return MakeCategory("Hard_Disk_Encryption", systemDriveEncrypted ? kComplianceOk : kComplianceIssue);
}

std::string CheckCompliance(const std::string &sohReport, std::string *errorMsg) {
	namespace fs = std::filesystem;
	try {
		if (sohReport.empty()) {
			if (errorMsg)
				*errorMsg = "SoH report is empty";
			return {};
		}

		std::string parseErr;
		const json11::Json report = json11::Json::parse(sohReport, parseErr);
		if (!parseErr.empty()) {
			if (errorMsg)
				*errorMsg = "Invalid SoH report JSON: " + parseErr;
			return {};
		}

		const json11::Json &oesis = report["soh"]["OESIS"];
		if (!oesis.is_object()) {
			if (errorMsg)
				*errorMsg = "SoH report has no soh.OESIS object";
			return {};
		}

		// Load the policy saved by SaveCompliancePolicy
		json11::Json policy;
		{
			std::lock_guard<std::mutex> lock(g_compliancePolicyMutex);
			const fs::path configurationPath = GetConfigurationJsonPath();
			std::ifstream in(configurationPath, std::ios::in | std::ios::binary);
			if (!in.is_open()) {
				if (errorMsg)
					*errorMsg = "No compliance policy has been saved (cannot open " + configurationPath.string() + ")";
				return {};
			}
			const std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
			in.close();
			const json11::Json configuration = json11::Json::parse(content, parseErr);
			if (!parseErr.empty()) {
				if (errorMsg)
					*errorMsg = "Invalid configuration.json: " + parseErr;
				return {};
			}
			policy = configuration[kCompliancePolicyKey];
		}

		std::string policyErr;
		if (!IsValidCompliancePolicy(policy, &policyErr)) {
			if (errorMsg)
				*errorMsg = "Invalid compliance policy in configuration.json: " + policyErr;
			return {};
		}

		const json11::Json::array categories{
			EvaluateAntivirus(oesis["Antivirus"], policy["Antivirus"].bool_value()),
			EvaluateOperatingSystem(oesis["Operating_System_Info"], policy["Operating_System"].bool_value()),
			EvaluateHardDiskEncryption(oesis["Hard_Disk_Encryption"], policy["Hard_Disk_Encryption"].bool_value()),
		};

		return json11::Json(json11::Json::object{{"categories", categories}}).dump();
	} catch (const std::exception &e) {
		if (errorMsg)
			*errorMsg = e.what();
		return {};
	}
}
} //namespace MetadefenderDriveShared