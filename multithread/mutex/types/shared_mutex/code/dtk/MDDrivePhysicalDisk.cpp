#include "precomp.h"
#include "MDDrivePhysicalDisk.h"
#include "USBUtils.h"
#include "Activation.h"

#include "FilesystemUtils.h"
#include "utils.h"
#include "LogicalDisk.h"
#include "CopyWithProgress.h"
#include "Upgrade.h"
#include "sqlitedb.h"
#include "HCurl.h"
#include "DriveDeviceType.h"
#include <chrono>
#include <ctime>
#include <fstream>
#include <optional>

using namespace std::chrono;
namespace fs = std::filesystem;
using namespace HCurl;
extern std::atomic_bool g_should_keep_running;

namespace {
/** Subfolder under toolkit _backup_folder: ext4 hashdb copies before flash. */
constexpr char kHashdbWinTmpDir[] = "hashdb_win_tmp";

fs::path HashdbExt4Dir(const std::string& ext4_drive)
{
	return Utils::DriveRelativePath(ext4_drive, fs::path("rw") / "opt" / "ometadefender-drive" / "hash_cache");
}

bool FileHasDb3Extension(const fs::path& path)
{
	std::string ext = path.extension().string();
	for (char& c : ext)
		c = static_cast<char>(::tolower(static_cast<unsigned char>(c)));
	return ext == ".db3";
}

/** Subfolder under toolkit _backup_folder: ext4 log copies before flash. */
constexpr char kLogWinTmpDir[] = "log_win_tmp";

/** ext4-relative log items (files and dirs) to back up before flash. */
static const char* const kLogExt4Items[] = {
	"rw/opt/ometadefender-drive/Log",
	"rw/var/log/opd-start.log",
	"rw/var/log/ometascan",
	"rw/var/crash",
	"rw/var/log/atop",
};

/** Rotated log files matched by glob "<prefix>*" inside an ext4-relative parent dir. */
struct LogGlobItem {
	const char* parent;
	const char* prefix;
};
static const LogGlobItem kLogExt4GlobItems[] = {
	{ "rw/var/log", "syslog" },
	{ "rw/var/log", "kernel.log" },
	{ "rw/var/log", "dmesg" },
};

/** Destination-relative path for a log item: strip leading "rw/" so it lands under backup/log/... */
fs::path LogItemRelDest(const std::string& ext4_rel_item)
{
	const std::string prefix = "rw/";
	if (ext4_rel_item.rfind(prefix, 0) == 0)
		return fs::path(ext4_rel_item.substr(prefix.size()));
	return fs::path(ext4_rel_item);
}

constexpr char NetworkWinTmpDir[] = "network_win_tmp";

bool IsWiredNetworkProfile(const fs::path& file)
{
	if (file.extension() != ".nmconnection")
		return false;
	std::ifstream in(file);
	bool in_connection = false;
	for (std::string line; std::getline(in, line);) {
		line = trim(line);
		if (!line.empty() && line.front() == '[') {
			in_connection = line == "[connection]";
			continue;
		}
		const auto eq = line.find('=');
		if (in_connection && eq != std::string::npos && trim(line.substr(0, eq)) == "type") {
			const auto type = trim(line.substr(eq + 1));
			return type == "ethernet" || type == "802-3-ethernet";
		}
	}
	return false;
}

/* FD-6681.1: the volume a dos_drive names ("X:"), or empty when it names none. A mount folder ("C:\mnt\drive", or a
   CreatorTest folder drive) also has ':' at index 1, and taking its first two characters opened the volume the folder
   sits on -- the machine's own C: -- for the flush, the dirty check and chkdsk. Same rule as Utils::FlushDriveVolume. */
std::string VolumeLetterOf(const std::string& dos_drive)
{
	const auto root = Utils::DriveRelativePath(dos_drive, {}).string();
	const bool is_letter_root = root.size() == 3 && root[1] == ':' && root[2] == '\\' &&
		std::isalpha(static_cast<unsigned char>(root[0]));
	return is_letter_root ? root.substr(0, 2) : std::string{};
}

/** Copy a file or directory (recursive) src -> dest, creating parent dirs. Missing src is not an error. */
bool CopyFileOrDirRecursive(const fs::path& src, const fs::path& dest)
{
	std::error_code ec;
	if (!fs::exists(src, ec))
		return true;
	if (fs::is_directory(src, ec)) {
		fs::create_directories(dest, ec);
		if (ec)
			return false;
		std::error_code copy_ec;
		fs::copy(src, dest, fs::copy_options::recursive | fs::copy_options::overwrite_existing, copy_ec);
		return !copy_ec;
	}
	fs::create_directories(dest.parent_path(), ec);
	std::error_code copy_ec;
	fs::copy_file(src, dest, fs::copy_options::overwrite_existing, copy_ec);
	return !copy_ec;
}
} // namespace

/* Empty when _dos_drive is empty (drive not mounted): every caller must treat that as "skip".
   The previous form used EnsurePathEnding(""), which returns "", so an unmounted drive produced
   "settings\settings.json" -- relative to the process CWD, not to the drive. That both spammed
   the log and pointed a *write* path at the local disk (FD-7517/FD-7518 log scan). */
#define SETTINGS_PATH (Utils::DriveRelativePath(_dos_drive, fs::path("settings") / "settings.json"))
#define CONFIGURATION_PATH (Utils::DriveRelativePath(_dos_drive, fs::path("configuration") / "configuration.json"))

namespace {

static std::string ReadTextFileTrimmed(const fs::path& path)
{
	std::error_code ec;
	if (!fs::exists(path, ec) || ec)
		return {};
	std::ifstream ifs(path, std::ios::binary);
	if (!ifs.good())
		return {};
	std::string content((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
	return trim(content);
}

static json11::Json::object DefaultLicenseObject()
{
	return Utils::GetDefaultSettings()["license"].object_items();
}

/** Sync settings["license"] from license.yml and deployment_id.txt (FD-6744). */
static json11::Json::object BuildLicenseSettingsForDrive(
	const std::string& dos_drive,
	const json11::Json::object& existing,
	const std::string& fallback_deployment_id)
{
	auto license = existing;
	const auto defaults = DefaultLicenseObject();
	for (const auto& entry : defaults) {
		if (license.find(entry.first) == license.end())
			license[entry.first] = entry.second;
	}

	std::string deployment_id = fallback_deployment_id;
	const auto deployment_txt = Utils::DriveRelativePath(dos_drive, "deployment_id.txt");
	if (auto from_file = ReadTextFileTrimmed(deployment_txt); !from_file.empty())
		deployment_id = from_file;
	if (!deployment_id.empty())
		license["deployment_id"] = json11::Json(deployment_id);

	const auto license_yml = Utils::DriveRelativePath(dos_drive, fs::path("license") / "license.yml");
	std::error_code ec;
	if (!fs::exists(license_yml, ec) || ec)
		return license;

	try {
		YAML::Node root = YAML::LoadFile(license_yml.string());
		if (root["deployment"] && root["deployment"].IsScalar()) {
			auto from_yaml = trim(root["deployment"].as<std::string>());
			if (!from_yaml.empty())
				license["deployment_id"] = json11::Json(from_yaml);
		}
		if (root["product_name"] && root["product_name"].IsScalar())
			license["product_name"] = json11::Json(trim(root["product_name"].as<std::string>()));
		if (root["licensed_to"] && root["licensed_to"].IsScalar())
			license["license_type"] = json11::Json(trim(root["licensed_to"].as<std::string>()));
		if (root["expiration"] && root["expiration"].IsScalar())
			license["expiration"] = json11::Json(trim(root["expiration"].as<std::string>()));
		license["first_activation"] = json11::Json(false);
		const auto activation_key_it = license.find("activation_key");
		if (activation_key_it == license.end() || activation_key_it->second.string_value().empty())
			license["activation_key"] = json11::Json("Offline activated");
		logWrite(LogLevel::info, 0,
			simple_format("[UpdateDriveVersionIntoSettings] synced license from %", license_yml.string()),
			nullptr);
	} catch (const YAML::Exception& e) {
		logError(simple_format("[UpdateDriveVersionIntoSettings] failed to parse %: %",
			license_yml.string(), e.what()),
			0);
	}
	return license;
}

uint64_t NtfsVolumeTotalMbOrZero(const std::string &dos_drive)
{
	if (dos_drive.size() < 2 || dos_drive[1] != ':')
		return 0;
	const std::wstring root = Utils::ToWString(dos_drive.substr(0, 2)) + L"\\";
	ULARGE_INTEGER avail{}, total{}, free{};
	if (!GetDiskFreeSpaceExW(root.c_str(), &avail, &total, &free))
		return 0;
	return static_cast<uint64_t>(total.QuadPart / (1024ULL * 1024ULL));
}

std::string ParseVersionFromDebStem(const std::string& stem)
{
    auto parts = split(stem, '-');
    if (parts.size() < 3)
        return std::string{};
    const auto& v = parts[2];
    // Accept only digit-and-dot version strings (e.g. "4.4.5.10614")
    if (v.empty() || v.find_first_not_of("0123456789.") != std::string::npos)
        return std::string{};
    return v;
}

} // namespace

MDDrivePhysicalDisk::MDDrivePhysicalDisk(const json11::Json &disk_info) :
		_model(disk_info["Model"].string_value()),
		_physical_name(disk_info["DeviceID"].string_value()),
		_media_type(disk_info["MediaType"].string_value()),
		_logical_drive(disk_info["LogicalDrives"].string_value()),
		_dos_drive(DriveUtils::GetNtfsDriveLetter(LogicalDrive::Instance().GetLogicalDiskInfo(), disk_info["LogicalDrives"].string_value())),
		_serial(disk_info["SerialNumber"].string_value()),
		_deployment_id(disk_info["DeploymentID"].string_value()),
		_total_size(disk_info["Size"].string_value()),
		_partition_count(disk_info["Partitions"].string_value()),
		_interface_type(disk_info["InterfaceType"].string_value()),
		_drive_status(),
		_current_version(),
		_backup_folder(),
		_license(),
		_totalBackupBytes(0),
		_backupProgressData(),
        _settings(SETTINGS_PATH),
        _configuration(CONFIGURATION_PATH)
{
	_drive_status = GetDriveStatus();
    _current_version = GetDriveCurrentVersion();
    for (const auto& item : BACKUP_ITEMS) {
        _backupProgressData.insert({ item, 0});
    }
}

json11::Json MDDrivePhysicalDisk::GetMetadata() const
{
    json11::Json::object meta;
    try {
        meta["model"] = _model;
        meta["physical_name"] = _physical_name;
        meta["media_type"] = _media_type;
		meta["logical_drive"] = _logical_drive;
        meta["dos_drive"] = _dos_drive;
        // FD-7252: DTK's status marker lives on the drive's 2nd partition
        // (FAT32) at boot/md-drive.ctl. The toolkit intentionally does NOT
        // mount that partition, so use the volume GUID path -- Windows
        // exposes the volume through the mount manager whether or not it
        // has a drive letter, and CreateFileW works on it directly.
        meta["boot_drive"] = DriveUtils::GetFat32VolumePath(_physical_name);
        meta["serial"] = _serial;
		meta["deployment_id"] = _deployment_id;
        meta["capacity"] = std::stod(_total_size); //bytes
        meta["status"] = _drive_status;
        meta["current_version"] = _current_version;
        meta["interface_type"] = _interface_type;
        meta["partition_count"] = _partition_count;
		meta["error_message"] = _last_error;
        long long modified_date = 0;
        if (!_dos_drive.empty()) {
            auto setting_file = SETTINGS_PATH;
            auto setting_file_str = setting_file.string();
            std::error_code ec;
            if (fs::exists(setting_file_str, ec)) {
                modified_date = Utils::getLastModifiedTimeEpoch(setting_file_str);
            }
        }
        meta["modified_date"] = static_cast<double>(modified_date);
    }
    catch (std::exception& e) {
        logError(e.what(), 0);
    }
    return meta;
}

MDDrivePhysicalDisk::PhysicalName MDDrivePhysicalDisk::GetPhysicalName() const
{
    return _physical_name;
}

MDDrivePhysicalDisk::SerialNumber MDDrivePhysicalDisk::GetSerialNumber() const
{
    return _serial;
}

MDDrivePhysicalDisk::DeploymentID MDDrivePhysicalDisk::GetDeploymentID() const {
	return _deployment_id;
}

void MDDrivePhysicalDisk::SetDosDrive(const json11::Json& disk_info)
{
	_logical_drive = disk_info["LogicalDrives"].string_value();
    _dos_drive = DriveUtils::GetNtfsDriveLetter(LogicalDrive::Instance().GetLogicalDiskInfo(), disk_info["LogicalDrives"].string_value());
    _partition_count = disk_info["Partitions"].string_value();
    UpdateDriveStatus();
}

void MDDrivePhysicalDisk::SetErrorMessage(const std::string &error_message) {
	_last_error = error_message;
}

bool MDDrivePhysicalDisk::SetSettingsJson(const json11::Json &input) {
    if (_dos_drive.empty()) {
        logError("[SetSettingsJson] skipped: drive not mounted", 0);
        return false;
    }
    _settings.Replace(input);
    /* FD-7665: deliberately NOT flushed here. The CM heartbeat rewrites settings.json every 15 s
       just to refresh last_seen, so flushing in this setter would commit the whole volume cache
       twice a beat for bookkeeping that is regenerated on the next beat anyway. Callers whose
       write matters -- enrollment, restore, flash -- flush at their own operation boundary. */
    return _settings.SaveToFile(SETTINGS_PATH);
}

bool MDDrivePhysicalDisk::MergeSettingsJson(const json11::Json &input) {
    if (_dos_drive.empty()) {
        logError("[MergeSettingsJson] skipped: drive not mounted", 0);
        return false;
    }
    return _settings.MergeAndSave(input, SETTINGS_PATH); // FD-7665: see SetSettingsJson
}

/* FD-8233: measures this drive's type into settings.json -- before an enrollment or a postback
 * publishes the file, and after a CM apply has written over it. Writes only when something changed.
 * A volume that cannot be measured leaves the file alone and is not a failure. */
std::string MDDrivePhysicalDisk::MeasureDeviceType() const {
	return DriveDeviceType::FromNtfsVolumeMb(NtfsVolumeTotalMbOrZero(_dos_drive));
}

bool MDDrivePhysicalDisk::RefreshDeviceTypeInSettings() {
	const auto measured = MeasureDeviceType();
	if (measured.empty()) {
		logWrite(LogLevel::info, 0, "[RefreshDeviceTypeInSettings] NTFS volume size unavailable, scan.device_type left as is", _dos_drive);
		return true;
	}
	auto scan = GetSettingsJson()["scan"].object_items();
	const auto stored = scan["device_type"].string_value();
	if (!DriveDeviceType::Reclassify(scan, measured)) {
		return true;
	}
	logWrite(LogLevel::info, 0, "[RefreshDeviceTypeInSettings] scan.device_type re-measured",
			json11::Json::object({ { "stored", stored }, { "measured", measured }, { "days", scan["days"] } }));
	if (!MergeSettingsJson(json11::Json::object{ { "scan", scan } })) {
		logError("[RefreshDeviceTypeInSettings] failed to write the re-measured scan.device_type", 0);
		return false;
	}
	return true;
}

bool MDDrivePhysicalDisk::SetConfigurationJson(const json11::Json &input) {
    if (_dos_drive.empty()) {
        logError("[SetConfigurationJson] skipped: drive not mounted", 0);
        return false;
    }
    _configuration.Replace(input);
    return _configuration.SaveToFile(CONFIGURATION_PATH); // FD-7665: see SetSettingsJson
}

/* FD-8011: configuration.json's counterpart to MergeSettingsJson, and for the same two reasons.
 *
 * It re-reads the file under the lock, so a caller that read, edited one key and wrote the whole
 * object back cannot undo what another writer stored in between -- the Drive's own backend writes
 * this file too. And it touches only the keys handed to it: a Replace of the whole document turns
 * every key the caller did not think to carry forward into a deletion. */
bool MDDrivePhysicalDisk::MergeConfigurationJson(const json11::Json &input) {
    if (_dos_drive.empty()) {
        logError("[MergeConfigurationJson] skipped: drive not mounted", 0);
        return false;
    }
    return _configuration.MergeAndSave(input, CONFIGURATION_PATH); // FD-7665: see SetSettingsJson
}

bool MDDrivePhysicalDisk::MergeOperatorSettingsJson(const json11::Json &input) {
	if (_dos_drive.empty()) {
		logError("[MergeOperatorSettingsJson] skipped: drive not mounted", 0);
		return false;
	}
	return _operator_settings.MergeAndSave(input, OperatorSettingsPath()); // FD-7665: see SetSettingsJson
}

void MDDrivePhysicalDisk::ReloadJsonFromDrive() {
	const auto reload = [](JsonDatabase &cache, const fs::path &path) {
		if (path.empty() || path.is_relative()) {
			return;
		}
		std::error_code ec;
		if (!fs::exists(path, ec)) {
			cache.Replace(json11::Json::object{}); // a file the restore removed: the copy must be empty too
			return;
		}
		if (auto read = Utils::ReadJsonFromFile(path); read.has_value() && read->is_object()) {
			cache.Replace(*read);
		}
		// Present but unreadable: keep what the copy holds rather than replace it with nothing.
	};
	reload(_settings, SETTINGS_PATH);
	reload(_configuration, CONFIGURATION_PATH);
	reload(_operator_settings, OperatorSettingsPath());
}

/* FD-5805 / FD-7838: the customer's Skip by Hash import is a plain file, <drive>/settings/
 * whitelist.csv, that the MDD backend reads on boot. Same DriveRelativePath guard as
 * SETTINGS_PATH: an empty _dos_drive would otherwise let the write escape onto the DTK host disk. */
namespace {

fs::path WhitelistPath(const std::string &dos_drive) {
    return Utils::DriveRelativePath(dos_drive, MDDrivePhysicalDisk::kWhitelistRelativePath);
}

} // namespace

MDDrivePhysicalDisk::WhitelistWriteResult MDDrivePhysicalDisk::WriteWhitelist(const std::string &csv, int64_t rows) {
    WhitelistWriteResult result;
    if (_dos_drive.empty()) {
        result.error = "drive not mounted";
        logError("[WriteWhitelist] skipped: drive not mounted", 0);
        return result;
    }
    const auto path = WhitelistPath(_dos_drive);
    if (path.empty()) {
        result.error = "drive not mounted";
        return result;
    }

    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    if (ec) {
        result.error = "cannot create settings folder: " + ec.message();
        logError(simple_format("[WriteWhitelist] mkdir failed for %: %", path.string(), ec.message()), 0);
        return result;
    }
    result.replaced = fs::exists(path, ec) && !ec;

    /* Temp file beside the target, then rename over it. On NTFS the rename is atomic, so a drive
       pulled mid-write leaves either the previous whitelist.csv or the new one -- never a
       truncated file for the MDD backend to trip over on boot. */
    const auto tmp = fs::path(path).concat(".tmp");
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) {
            result.error = "cannot write whitelist.csv";
            logError(simple_format("[WriteWhitelist] cannot open % for writing", tmp.string()), 0);
            return result;
        }
        out.write(csv.data(), static_cast<std::streamsize>(csv.size()));
        out.flush();
        if (!out) {
            result.error = "cannot write whitelist.csv";
            logError(simple_format("[WriteWhitelist] write failed for %", tmp.string()), 0);
            out.close();
            fs::remove(tmp, ec);
            return result;
        }
    }
    fs::rename(tmp, path, ec);
    if (ec) {
        result.error = "cannot write whitelist.csv";
        logError(simple_format("[WriteWhitelist] rename % -> % failed: %", tmp.string(), path.string(), ec.message()), 0);
        fs::remove(tmp, ec);
        return result;
    }
    /* FD-7665: the write-temp-then-rename above is only atomic once the data AND the rename have
       reached media. ofstream::flush() pushes the stream's own buffer into the OS and says nothing
       about that, and on an RMB=0 drive Windows applies the write-back cache policy -- so a drive
       pulled here can leave NEITHER file, not "either the previous one or the new one". Commit
       both before reporting success. */
    if (!FlushVolume()) {
        result.error = "could not confirm whitelist.csv reached the drive";
        logError(simple_format("[WriteWhitelist] wrote % but could not confirm it reached the drive", path.string()), 0);
        return result;
    }

    result.rows = rows;
    // One placeholder per argument: "%%" swallowed the path in the previous version of this line.
    logWrite(LogLevel::info, 0,
            simple_format("[WriteWhitelist] wrote % rows to %", rows,
                    path.string() + (result.replaced ? " (replaced previous file)" : "")),
            nullptr);
    return result;
}

MDDrivePhysicalDisk::WhitelistStatus MDDrivePhysicalDisk::GetWhitelistStatus() const {
    WhitelistStatus status;
    if (_dos_drive.empty()) {
        return status;
    }
    const auto path = WhitelistPath(_dos_drive);
    std::error_code ec;
    if (path.empty() || !fs::exists(path, ec) || ec) {
        return status;
    }
    status.file_present = true;

    const auto written = fs::last_write_time(path, ec);
    if (!ec) {
        // file_time_type has no portable clock in C++17; the offset from now is what matters.
        const auto age = fs::file_time_type::clock::now() - written;
        status.modified_at = static_cast<int64_t>(std::time(nullptr))
                - std::chrono::duration_cast<std::chrono::seconds>(age).count();
    }

    // Data rows = non-blank lines after the header. Cheap enough to do on every poll: the file is
    // capped at 100,000 rows by WhitelistCsv (FD-7627).
    std::ifstream in(path, std::ios::binary);
    std::string line;
    int64_t lines = 0;
    while (std::getline(in, line)) {
        if (!trim(line).empty()) {
            ++lines;
        }
    }
    status.rows = lines > 0 ? lines - 1 : 0;
    return status;
}

MDDrivePhysicalDisk::DosDrive MDDrivePhysicalDisk::GetDosDrive() const
{
    return _dos_drive;
}

std::string MDDrivePhysicalDisk::GetDriveStatus() const
{
    //status: "Not installed", "Flashed", "Activated"
    auto constexpr partitionCount = 3;

    if (_partition_count != std::to_string(partitionCount) || _dos_drive.empty())
        return StatusNotInstalled;

    //check partition fstype
    auto logicalDriveInfo = LogicalDrive::Instance().GetLogicalDiskInfo();
    auto matchFsCount = 0;

    auto match = std::find_if(logicalDriveInfo.begin(), logicalDriveInfo.end(), [this](json11::Json obj) {
            auto matchDriveLetter = (obj["DeviceID"].string_value() == _dos_drive);
            return (matchDriveLetter && (obj["FileSystem"].string_value() == "NTFS"));
            });
    if (match != logicalDriveInfo.end())
            matchFsCount++;


    if (matchFsCount < 1) { //DTK-73: windows not support fstype ext4, FAT32 is not necessary to mounted, so match only NTFS is ok
        return StatusNotInstalled;
    }

    //check ometascan.deb and ometadefender-drive.deb
    auto ometascan_path = Utils::DriveRelativePath(_dos_drive, "mdcore/ometascan*.deb").string();
    auto mdd_path = Utils::DriveRelativePath(_dos_drive, "updates/ometadefender-drive*.deb").string();
    std::vector<std::string> foundOmetascan;
    std::vector<std::string> foundMdd;

    auto retOmetascanFind = Utils::FindFilesUseSearchPattern(ometascan_path, foundOmetascan, false);
    auto retMddFind = Utils::FindFilesUseSearchPattern(mdd_path, foundMdd, false);
    if (!retOmetascanFind || !retMddFind || foundOmetascan.empty() || foundMdd.empty()) {
        return StatusNotInstalled;
    }

    //check license.yml
    if (this->IsDriveActivated())
        return StatusActivated;
    return StatusInstalled;
}

std::string MDDrivePhysicalDisk::ResolveCurrentPhysicalName() const
{
    /* FD-7499.1: PhysicalDriveN indices go stale when the device re-enumerates (e.g.
       Paragon mount events from this or a concurrent flash, see refreshPhysicalName in
       DDFlash.cpp). A stale index makes GetExt4DriveLetter target another drive's ext4
       volume, which silently skips the hashdb/log backup ("no ext4 dir"). Re-resolve
       by serial right before every lookup. */
    auto driveList = DriveUtils::GetDriveInfo();
    auto iter = std::find_if(driveList.begin(), driveList.end(), [this](const json11::Json &d) {
        return d["SerialNumber"].string_value() == _serial;
    });
    /* FD-8238: not found is "no name", never the cached one: after a renumbering that number can be another disk, and its
       ext4 volume would be read as this drive's (the hash cache and logs a flash backs up). */
    if (iter == driveList.end()) {
        logWrite(LogLevel::info, 0, simple_format("[flash][%] drive not found while re-resolving physical name, not using the cached %", _serial, _physical_name), {});
        return std::string{};
    }
    auto fresh = (*iter)["DeviceID"].string_value();
    if (fresh.empty())
        return std::string{};
    if (fresh != _physical_name) {
        logWrite(LogLevel::info, 0, simple_format("[flash][%] physical drive re-resolved before ext4 lookup", _serial),
                json11::Json::object({ {"from", _physical_name}, {"to", fresh} }));
    }
    return fresh;
}

std::string MDDrivePhysicalDisk::ReadInstalledVersionFromDpkg() const
{
    // FD-6501: read the actually-installed package version from the drive's ext4
    // rootfs dpkg database.
    if (!Utils::IsParagonInstalled()) {
        return std::string{};
    }
    // Hold the ref-counted lease for the whole read so another feature releasing the
    // mounter cannot dismount the volume mid-read; nested acquisition is cheap when the
    // caller (e.g. EnrollDrive) already holds it.
    Utils::ParagonMounterLease paragon_lease;
    std::string ext4_drive;
    constexpr int kExt4LetterAttempts = 12;
    constexpr int kExt4LetterDelayMs = 350;
    for (int i = 0; i < kExt4LetterAttempts; ++i) {
        const auto physical_name = ResolveCurrentPhysicalName();
        /* FD-8038: no name to look the volume up by, so no number of retries can produce one --
           and each of them is a full WMI enumeration. Give up on the answer that is already
           known rather than spending 12 of them on it. */
        if (physical_name.empty()) {
            return std::string{};
        }
        ext4_drive = DriveUtils::GetExt4DriveLetter(physical_name);
        if (!ext4_drive.empty())
            break;
        std::this_thread::sleep_for(std::chrono::milliseconds(kExt4LetterDelayMs));
    }
    if (ext4_drive.empty()) {
        return std::string{};
    }
    auto statusPath = fs::path(ext4_drive) / "rw/var/lib/dpkg/status";
    std::error_code ec;
    if (!fs::exists(statusPath, ec) || (fs::file_size(statusPath, ec) == 0)) {
        return std::string{};
    }
    std::ifstream ifs(statusPath);
    if (!ifs.good()) {
        return std::string{};
    }
    auto trim = [](std::string value) {
        const auto first = value.find_first_not_of(" \t");
        if (first == std::string::npos) {
            return std::string{};
        }
        const auto last = value.find_last_not_of(" \t\r");
        return value.substr(first, last - first + 1);
    };
    // dpkg status is a list of stanzas separated by blank lines. Find the
    // "Package: ometadefender-drive" stanza and return its "Version:" field.
    std::string line;
    bool inTargetStanza = false;
    while (std::getline(ifs, line)) {
        if (trim(line).empty()) { // stanza boundary
            inTargetStanza = false;
            continue;
        }
        if (line.rfind("Package:", 0) == 0) {
            inTargetStanza = (trim(line.substr(8)) == "ometadefender-drive");
        }
        else if (inTargetStanza && line.rfind("Version:", 0) == 0) {
            auto version = trim(line.substr(8));
            logWrite(LogLevel::info, 0, "[GetDriveCurrentVersion] from dpkg status", version);
            return version;
        }
    }
    return std::string{};
}

/* FD-7725: MDD's self-upgrade rewrites settings.json but leaves the .deb it upgraded FROM staged in
 * updates/, so after 4.4.8 -> 4.4.9 the drive holds a 4.4.9 settings.json beside a 4.4.8 .deb. The
 * order below used to read that .deb second and settings.json only as a last resort, so the DTK
 * reported the version the drive had upgraded away from.
 *
 * The order is now what each source is actually worth:
 *
 *   1. the dpkg database on ext4 -- what is really installed, and the only source that cannot be
 *      left behind by an upgrade. It needs the Paragon mounter, which is acquired HERE and released
 *      when this returns, so every caller gets the authoritative answer rather than only those that
 *      happened to hold the mounter already.
 *   2. settings.json -- rewritten by the upgrade, so it is right about the running version.
 *   3. the staged .deb -- the installer, not the installation. Right only until an upgrade, which
 *      is precisely the case this ticket is about.
 *
 * The lease is ref-counted and nests, so a caller that already holds one (EnrollDrive) pays
 * nothing.
 */
std::string MDDrivePhysicalDisk::GetDriveCurrentVersion(bool preferInstalledPackage) const
{
    try {
        /* FD-8038: asked for, not assumed. The two sources below disagree only about which of
           them is stale, and taking the newer settles that without touching ext4 -- so the
           enumeration path, which builds one of these per drive per pass, does not need this and
           cannot afford it. Callers already holding the partition open ask for it by name. */
        if (preferInstalledPackage) {
            // Held for the whole read so the volume cannot be dismounted mid-read by another
            // feature releasing the mounter, and dropped on every exit.
            std::optional<Utils::ParagonMounterLease> paragon_lease;
            if (Utils::IsParagonInstalled()) {
                paragon_lease.emplace();
            }
            if (auto installedVersion = ReadInstalledVersionFromDpkg(); !installedVersion.empty()) {
                return installedVersion;
            }
        }

        /* FD-8001: resolved from the serial, not read from _dos_drive. That field is a cache, and
           a flash leaves it wrong in both directions: UpdateMountPoint keeps the pre-wipe letter
           when the disk is missing from its enumeration, so a drive whose volume has not come back
           still claims "D:"; and UpdateAvailUsbs writes "" over a good letter whenever its disk
           list was taken before the volume returned. Either way the two reads below were pointed
           at the wrong place -- at nothing, or at a path that no longer exists -- and the finished
           drive reported no version. The serial is the one thing about the drive that does not
           change across a flash, so the volume is found through that instead. */
        const std::string dos_drive = ResolveDosDriveBySerial();
        if (dos_drive.empty())
            return std::string{};

        // settings.json, on the NTFS partition, rewritten by the upgrade.
        std::string settingsVersion;
        auto settingsPath = Utils::DriveRelativePath(dos_drive, fs::path("settings") / "settings.json").string();
        std::error_code ec;
        if (fs::exists(settingsPath, ec) && !ec && (fs::file_size(settingsPath, ec) > 0)) {
            std::ifstream ifs(settingsPath);
            if (ifs.good()) {
                std::stringstream buffer;
                buffer << ifs.rdbuf();
                ifs.close();
                std::string parseErr;
                auto parsedSettings = json11::Json::parse(buffer.str(), parseErr);
                if (parseErr.empty() && parsedSettings["general"].object_items().count("version") > 0) {
                    settingsVersion = parsedSettings["general"]["version"].string_value();
                    /* FD-8001: the file may still hold the image's factory placeholder --
                       "<release-version-placeholder>" -- either because MDD has not booted yet or
                       because UpdateDriveVersionIntoSettings is mid-write. Dropping it here is
                       what lets the .deb below be used instead: the "newest wins" rule runs on
                       IsNewer, which answers false for an unparsable string and would otherwise
                       hand the placeholder the win over a perfectly good version. */
                    if (!Utils::IsParsableVersion(settingsVersion)) {
                        logWrite(LogLevel::info, 0,
                            "[GetDriveCurrentVersion] ignoring unusable settings.json version",
                            settingsVersion);
                        settingsVersion.clear();
                    }
                }
            }
        }

        // The staged .deb, newest wins. Stale the moment MDD upgrades itself.
        std::string debVersion;
        auto mdd_path = Utils::DriveRelativePath(dos_drive, "updates/ometadefender-drive*.deb").string();
        std::vector<std::string> foundMdd;
        if (Utils::FindFilesUseSearchPattern(mdd_path, foundMdd, false) && !foundMdd.empty()) {
            for (const auto& candidate : foundMdd) {
                auto v = ParseVersionFromDebStem(fs::path(candidate).stem().string());
                if (!v.empty() && (debVersion.empty() || Utils::IsNewer(v, debVersion, false)))
                    debVersion = v;
            }
        }

        /* FD-7962: neither source is trustworthy on its own -- settings.json still holds the
           image's factory value until MDD first boots and rewrites it, the .deb goes stale the
           moment MDD upgrades itself. Whichever is newer is the one written most recently. */
        if (!debVersion.empty() && (settingsVersion.empty() || Utils::IsNewer(debVersion, settingsVersion, false))) {
            logWrite(LogLevel::info, 0, "[GetDriveCurrentVersion] from the staged .deb", debVersion);
            return debVersion;
        }
        if (!settingsVersion.empty()) {
            logWrite(LogLevel::info, 0, "[GetDriveCurrentVersion] from settings.json", settingsVersion);
            return settingsVersion;
        }
        return std::string{};
    }
    catch (const std::exception& ex) {
        logWrite(LogLevel::error, 0, "[GetDriveCurrentVersion]", ex.what());
        return std::string{};
    }
}

json11::Json::object MDDrivePhysicalDisk::GetLicenseStatus() const
{
    using namespace std::chrono;
    using namespace std::chrono_literals;
    auto const licenseTierMap = std::map<std::string, std::string>{
        { "ADV", "Advanced" },
        { "BUS", "Business" },
        { "COM", "Community" },
        { "ENT", "Enterprise" },
        { "PRO", "Professional" },
        { "PRE", "Premium" }
    };
    auto licenseStatus = json11::Json::object{
        {"status", StatusUnlicensed},
        {"tier", "Not Applicable"},
        {"display_status", StatusUnlicensed}
    };
    auto constexpr skuPrefixOld = "MSCL-MDD-";
    auto constexpr skuPrefixNew = "MD-DRIVE-";
    auto prefixSize = std::string{skuPrefixNew}.size();
    if (!IsDriveActivated())
        return licenseStatus;
    try {
        YAML::Node root = YAML::LoadFile(LicensePath());
        auto expiredDate = root["expiration"].as<std::string>(); //format: mm/dd/yy
        auto productId = root["product_id"].as<std::string>(); //eg: MSCL-MDD-ADV-B
        auto productIdPrefix = productId.substr(0, prefixSize);
        auto licenseTier = ((productIdPrefix == skuPrefixOld) || (productIdPrefix == skuPrefixNew)) ? productId.substr(prefixSize, 3) : "";
        if (licenseTierMap.count(licenseTier) > 0)
            licenseStatus["tier"] = licenseTierMap.at(licenseTier);
        std::stringstream ss;
        std::tm t = {};
        ss << expiredDate;
        ss >> std::get_time(&t, "%m/%d/%Y");
        if (ss.fail()) {
            logError("License expire time parse failed", 0);
            return licenseStatus;
        }
        auto licensedTimet = std::mktime(&t);
        auto thirtyDaysTimet = duration_cast<seconds>(24h * 30).count();
        auto now = system_clock::to_time_t(system_clock::now());
        if (licensedTimet < now) {
            licenseStatus["status"] = StatusExpiredLicensed;
            licenseStatus["display_status"] = "Expired";
            return licenseStatus;
        }
        else if (licensedTimet < now + thirtyDaysTimet) {
            std::string displayMsg;
            auto daylefts = static_cast<int>(std::floor(duration_cast<hours>(seconds(licensedTimet - now)).count() / 24));
            if (daylefts > 1)
                displayMsg = simple_format("% (% days left)", "Expiring soon", std::to_string(daylefts));
            else
                displayMsg = simple_format("% (% day left)", "Expiring soon", std::to_string(daylefts));
            licenseStatus["status"] = StatusExpiredSoon;
            licenseStatus["display_status"] = displayMsg;
            return licenseStatus;
        }
        else {
            licenseStatus["status"] = StatusLicensed;
            licenseStatus["display_status"] = "Good";
            return licenseStatus;
        }
    }
    catch (std::exception& ec) {
        logError(simple_format("exception: % %", LicensePath(), ec.what()), 0);
        return licenseStatus;
    }
}

bool MDDrivePhysicalDisk::IsDriveActivated() const
{
    if (_dos_drive.empty())
        return false;
    std::error_code ec;
    auto isExist = fs::exists(this->LicensePath(), ec);
    return (isExist && !ec);
}
json11::Json MDDrivePhysicalDisk::GetEnrollmentInfo() const {
	/* _dos_drive is a member of a const method: the old loop just slept 3s and re-read the same
	   empty string, so it could only ever fall through to "not mounted after retries". Re-resolve
	   the letter from the live logical-disk table instead -- that is the value that actually
	   changes while Paragon/Windows finishes mounting the partition. */
	auto dos_drive = _dos_drive;
	if (dos_drive.empty()) {
		constexpr unsigned int maxRetries = 3;
		for (unsigned int i = 0; i < maxRetries && dos_drive.empty(); ++i) {
			logWrite(LogLevel::info, 0, simple_format("[GetEnrollmentInfo] Drive not mounted, retrying (%/%)", i + 1, maxRetries), nullptr);
			std::this_thread::sleep_for(std::chrono::seconds(1));
			LogicalDrive::Instance().UpdateLogicalDisksInfo();
			dos_drive = DriveUtils::GetNtfsDriveLetter(LogicalDrive::Instance().GetLogicalDiskInfo(), _logical_drive);
		}
		if (dos_drive.empty()) {
			logError(simple_format("[GetEnrollmentInfo] Drive not mounted after retries (logical_drives=%)", _logical_drive), 0);
			return {};
		}
		logWrite(LogLevel::info, 0, simple_format("[GetEnrollmentInfo] Drive mounted %", dos_drive), nullptr);
	}
	return ReadEnrollmentInfo(dos_drive);
}

json11::Json MDDrivePhysicalDisk::ReadEnrollmentInfo(const std::string &dos_drive) {
	if (dos_drive.empty())
		return {};
	auto check_in_file = [](fs::path file_path) -> std::pair<bool, json11::Json::object> {
		logWrite(LogLevel::info, 0, simple_format("[GetEnrollmentInfo] Checking enrollment info in file: %", file_path.string()), nullptr);
        auto root_opt = Utils::ReadJsonFromFile(file_path);
		if (!root_opt.has_value()) {
            logError(simple_format("Failed to read json from file: %", file_path.string()), 0);
            return { false, {} };
        }
		// Seek enrollment info
		const json11::Json::object &obj = root_opt->object_items();
		const auto it = obj.find("central_mgmt");
		if (it == obj.end() || !it->second.is_object()) {
			logError(simple_format("Missing or invalid 'central_mgmt' section in: %", file_path.string()), 0);
			return { false, {} };
		}
		return { true, it->second.object_items() };
	};

    const auto setting_file_path = Utils::DriveRelativePath(dos_drive, fs::path("settings") / "settings.json");
	const auto configuration_file_path = Utils::DriveRelativePath(dos_drive, fs::path("configuration") / "configuration.json");

    logWrite(LogLevel::info, 0, simple_format("[GetEnrollmentInfo] Loading enrollment info from drive: %", dos_drive), nullptr);

    if (const auto [success, info] = check_in_file(setting_file_path); !success) {
		return check_in_file(configuration_file_path).second;
	} else {
		return info;
	}
	return {}; //Never reach here
}
json11::Json MDDrivePhysicalDisk::GetSettingsJson() const {
	if (!_settings.Get().object_items().empty()) {
        return _settings.Get();
    }
    if (_dos_drive.empty())
        return {};
    logWrite(LogLevel::info, 0, simple_format("[GetSettingsJson] Loading settings.json from drive: %", _dos_drive), nullptr);
    const auto setting_file_path = fs::path(SETTINGS_PATH);
    auto root_opt = Utils::ReadJsonFromFile(setting_file_path);
    if (!root_opt.has_value()) {
        logError(simple_format("Failed to read settings.json from path: %", setting_file_path.string()), 0);
        return {};
	}
	return root_opt.value();
}

json11::Json MDDrivePhysicalDisk::GetConfigurationJson() const {
	if (!_configuration.Get().object_items().empty()) {
        return _configuration.Get();
    }
    if (_dos_drive.empty())
        return {};
    logWrite(LogLevel::info, 0, simple_format("[GetConfigurationJson] Loading configuration.json from drive: %", _dos_drive), nullptr);
    const auto configuration_file_path = fs::path(CONFIGURATION_PATH);
    auto root_opt = Utils::ReadJsonFromFile(configuration_file_path);
    if (!root_opt.has_value()) {
        logError(simple_format("Failed to read configuration.json from path: %", configuration_file_path.string()), 0);
        return {};
	}
	return root_opt.value();
}

json11::Json MDDrivePhysicalDisk::GetOperatorSettingsJson() const {
	if (!_operator_settings.Get().object_items().empty()) {
		return _operator_settings.Get();
	}
	const auto operator_settings_path = OperatorSettingsPath();
	std::error_code ec;
	// An image without the In-Session UI ships no such file, so its absence is not an error.
	if (operator_settings_path.empty() || !fs::exists(operator_settings_path, ec))
		return {};
	auto root_opt = Utils::ReadJsonFromFile(operator_settings_path);
	if (!root_opt.has_value()) {
		logError(simple_format("Failed to read operator_settings.json from path: %", operator_settings_path.string()), 0);
		return {};
	}
	return root_opt.value();
}

/* FD-5895: what the drive says about operator_settings.json, the body of slot 4. GetOperatorSettingsJson cannot tell these apart
 * -- it returns {} for a file that is not there and for one that cannot be read -- and they must not be published alike: {}
 * for a drive with no file is the right answer to give CM, while {} for a file that failed to read would erase CM's copy. */
cm_slot_logic::OperatorSettingsState MDDrivePhysicalDisk::OperatorSettingsFileState() const {
	const auto path = OperatorSettingsPath();
	if (path.empty() || path.is_relative()) {
		return cm_slot_logic::OperatorSettingsState::Unreadable; // not mounted: nothing can be said about the file
	}
	std::error_code ec;
	if (!fs::exists(path, ec)) {
		return ec ? cm_slot_logic::OperatorSettingsState::Unreadable : cm_slot_logic::OperatorSettingsState::Absent;
	}
	const auto read = Utils::ReadJsonFromFile(path);
	return (read.has_value() && read->is_object()) ? cm_slot_logic::OperatorSettingsState::Present
	                                               : cm_slot_logic::OperatorSettingsState::Unreadable;
}

std::string MDDrivePhysicalDisk::LicensePath() const
{
    auto path = Utils::DriveRelativePath(_dos_drive, fs::path("license") / "license.yml");
    return path.string();
}

std::filesystem::path MDDrivePhysicalDisk::OperatorSettingsPath() const {
	return Utils::DriveRelativePath(_dos_drive, fs::path("tools") / "CTR" / "config" / "operator_settings.json");
}

MDDrivePhysicalDisk::LicenseContent MDDrivePhysicalDisk::GetLicense() const
{
    return _license;
}

std::filesystem::path MDDrivePhysicalDisk::GetEngineFolder() const
{
	if (_dos_drive.empty())
		return {};
	return Utils::DriveRelativePath(_dos_drive, fs::path("updates") / "defs");
}

std::filesystem::path MDDrivePhysicalDisk::GetWinsDatabaseFolder() const
{
	if (_dos_drive.empty())
		return {};
	return Utils::DriveRelativePath(_dos_drive, fs::path("updates") / "wins_defs");
}

std::filesystem::path MDDrivePhysicalDisk::GetBackupPath(){
	if (_backup_folder.empty()) {
		_backup_folder = "dummy";
	}
	return std::filesystem::path(_backup_folder);
}

void MDDrivePhysicalDisk::UpdateDriveStatus()
{
    _drive_status = GetDriveStatus();
    _current_version = GetDriveCurrentVersion();
}

std::string MDDrivePhysicalDisk::ResolveDosDriveBySerial() const
{
    /* Mounts first: right after a flash the NTFS partition exists but Windows has not lettered it
       yet, and GetLogicalDiskInfo only reports what is already mounted -- so without this the
       lookup would faithfully report "no letter" for a volume that is merely waiting to be given
       one. Falls back to the cached _dos_drive whenever the live lookup cannot answer, so this is
       never worse than what the caller had before.
       The cached letter is trusted while its settings folder is there: the constructor and
       SetDosDrive reach this on every enumeration pass, and the live lookup runs a PowerShell
       mount script, so it is kept for the case the cache is actually wrong. */
    std::error_code cacheEc;
    if (!_dos_drive.empty() && fs::is_directory(Utils::DriveRelativePath(_dos_drive, "settings"), cacheEc) && !cacheEc)
        return _dos_drive;
    try {
        LogicalDrive::Instance().MountAllNTFSPartitions();
        /* FD-8001.1: this drive passed as already known, so the lookup only FINDS the letter.
           Without it GetDriveInfo ran EnsureNtfsLetter and re-lettered a drive whose letter the
           user had removed (FD-7305.1 deliberately leaves a known drive unlettered), while the
           result only fed the version lookup: Windows showed D: again, _dos_drive stayed empty,
           and the drive read "Not installed" next to a valid version until the next USB event.
           A freshly flashed drive is still lettered -- by UpdateMountPoint, which runs first. */
        const auto disks = DriveUtils::GetDriveInfo(std::set<std::string>{ _serial });
        const auto it = std::find_if(disks.begin(), disks.end(), [this](const json11::Json &disk) {
            return disk["SerialNumber"].string_value() == _serial;
        });
        if (it == disks.end())
            return _dos_drive;
        auto letter = DriveUtils::GetNtfsDriveLetter(LogicalDrive::Instance().GetLogicalDiskInfo(),
                                                     (*it)["LogicalDrives"].string_value());
        return letter.empty() ? _dos_drive : letter;
    }
    catch (const std::exception &ex) {
        logWrite(LogLevel::error, 0, "[ResolveDosDriveBySerial]", ex.what());
        return _dos_drive;
    }
}

void MDDrivePhysicalDisk::UpdateMountPoint()
{
    //Mount NTFS partition and refresh logical disk list atomically
    LogicalDrive::Instance().MountAllNTFSPartitions();
    auto physicalDriveInfo = DriveUtils::GetDriveInfo();
    auto iter = std::find_if(physicalDriveInfo.begin(), physicalDriveInfo.end(), [serial = this->_serial](const json11::Json& drive){
        return (drive["SerialNumber"].string_value() == serial);
    });
    if (iter == physicalDriveInfo.end()) {
        logError("Failed to update logical drive letter", 0);
        return;
    }
    _dos_drive = DriveUtils::GetNtfsDriveLetter(LogicalDrive::Instance().GetLogicalDiskInfo(), (*iter)["LogicalDrives"].string_value());
    _partition_count = (*iter)["Partitions"].string_value();
}

std::pair<bool, json11::Json> MDDrivePhysicalDisk::Activate(const std::string& license_key)
{
    json11::Json::object error;
    auto license = Activation::Activate(_deployment_id, license_key, _serial, error);
    if (!license.has_value()) {
        logWrite(LogLevel::error, 0, _serial, error);
		return {false, json11::Json(error)};
    }
    _license = license.value();
    WriteDownActivationInfo();
    UpdateDriveVersionIntoSettings(Utils::DriveRelativePath(_dos_drive, "settings"));
    /* FD-7665: flush once for the whole activation, not inside the two helpers. They write
       deployment_id.txt and license.yml, but UpdateDriveVersionIntoSettings above writes the
       activation/version/license state into settings.json afterwards -- flushing in the helpers
       would commit the first two and leave the one that matters cached. FlushVolume rather than
       Utils::FlushDriveVolume because it re-resolves the drive letter and verifies the volume is
       not left dirty. */
    if (!FlushVolume()) {
        logError(simple_format("[%] activation written but could not be confirmed on the drive", _serial), 0);
    }
    UpdateDriveStatus();
	return {true, {}};
}

bool MDDrivePhysicalDisk::GetBitlockerRocoverKey()
{
    if (_dos_drive.empty())
        return false;
    try
    {
        constexpr auto RECOVERY_FILE = "bitlocker.key";
        constexpr auto PS_SCRIPT = "scripts\\unlock_bitlocker.ps1";
        constexpr auto SCRIPT_FOLDER = "";
        boost::asio::io_context io;
        boost::process::v2::basic_process<> proc(io, Utils::SystemProgram(L"powershell.exe").wstring(),
            {std::string("-ExecutionPolicy"), std::string("Bypass"), std::string("-File"), std::string(PS_SCRIPT)});
        boost::system::error_code wait_ec;
        int exit_code = proc.wait(wait_ec);
        if (wait_ec || exit_code != 0) {
            return false;
        }
        fs::rename(fs::path(SCRIPT_FOLDER) / RECOVERY_FILE, Utils::DriveRelativePath(_dos_drive, fs::path("tools/bitlocker") / RECOVERY_FILE));
        return exit_code == 0;
    }
    catch (const std::exception& e)
    {
        logError(e.what(), 0);
    }
    return false;
}

uint64_t MDDrivePhysicalDisk::GetBackupTotalBytes() const
{
    return _totalBackupBytes;
}



uint64_t MDDrivePhysicalDisk::GetBackupTransferBytes() const
{
    uint64_t totalBytes = 0;
    for (const auto& [dirName, transferByte] : _backupProgressData) {
        totalBytes += transferByte;
    }
    return totalBytes;
}

const std::vector<std::string>& MDDrivePhysicalDisk::GetBackupFailedFiles() const
{
    return _backup_failed_files;
}

void MDDrivePhysicalDisk::RepairNtfsVolumeIfDirty()
{
	if (_dos_drive.empty())
		return;

	/* FD-7506.1: re-resolve the letter by serial right before repairing. Letters can go
	   stale if the device re-enumerated (e.g. a Paragon service bounce from a concurrent
	   flash), and a chkdsk /x aimed at a reassigned letter would force-dismount another
	   drive's volume mid-backup. Same defense as refreshPhysicalName in DDFlash.cpp. */
	LogicalDrive::Instance().UpdateLogicalDisksInfo();
	auto driveList = DriveUtils::GetDriveInfo();
	auto iter = std::find_if(driveList.begin(), driveList.end(), [this](const json11::Json &d) {
		return d["SerialNumber"].string_value() == _serial;
	});
	if (iter == driveList.end()) {
		logWrite(LogLevel::error, 0, simple_format("[flash][%] drive not found while re-resolving letter, skipping ntfs repair", _serial), {});
		return;
	}
	auto fresh_dos_drive = DriveUtils::GetNtfsDriveLetter(LogicalDrive::Instance().GetLogicalDiskInfo(), (*iter)["LogicalDrives"].string_value());
	if (fresh_dos_drive.empty()) {
		logWrite(LogLevel::error, 0, simple_format("[flash][%] no NTFS letter resolved for drive, skipping ntfs repair", _serial), {});
		return;
	}
	if (fresh_dos_drive != _dos_drive) {
		logWrite(LogLevel::info, 0, simple_format("[flash][%] drive letter re-resolved before ntfs repair", _serial),
				json11::Json::object({ {"from", _dos_drive}, {"to", fresh_dos_drive} }));
		_dos_drive = fresh_dos_drive;
	}

	// "X:\" -> "X:"; nothing for a mount folder (FD-6681.1).
	const std::string letter = VolumeLetterOf(_dos_drive);
	if (letter.empty()) {
		logWrite(LogLevel::info, 0, simple_format("[flash][%] % is not a drive-letter volume, skipping ntfs repair", _serial, _dos_drive), {});
		return;
	}

	bool is_dirty = false;
	{
		std::wstring volume_path = L"\\\\.\\" + std::wstring(letter.begin(), letter.end());
		HANDLE volume = CreateFileW(volume_path.c_str(), GENERIC_READ,
				FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
		if (volume == INVALID_HANDLE_VALUE) {
			logWrite(LogLevel::error, 0, simple_format("[flash][%] cannot open volume % for dirty check: %", _serial, letter, Utils::GetLastErrorAsString()), {});
			return;
		}
		ULONG dirty_flags = 0;
		DWORD returned = 0;
		if (DeviceIoControl(volume, FSCTL_IS_VOLUME_DIRTY, nullptr, 0, &dirty_flags, sizeof(dirty_flags), &returned, nullptr))
			is_dirty = (dirty_flags & VOLUME_IS_DIRTY) != 0;
		else
			logWrite(LogLevel::error, 0, simple_format("[flash][%] FSCTL_IS_VOLUME_DIRTY failed on %: %", _serial, letter, Utils::GetLastErrorAsString()), {});
		CloseHandle(volume);
	}
	if (!is_dirty)
		return;

	logWrite(LogLevel::info, 0, simple_format("[flash][%] volume % is dirty (unclean removal), running chkdsk /f /x before backup", _serial, letter), {});
	// /x forces a dismount; open handles to the data volume are expendable here because the
	// partition is about to be wiped anyway. `echo y|` answers any residual confirmation
	// prompt — ExecuteCommand gives the child no stdin, so an unanswered prompt makes
	// chkdsk abort immediately with exit code 3 (seen in the field, FD-7506).
	std::string chkdsk_output;
	uint64_t chkdsk_pid = 0;
	int64_t exit_code = -1;
	std::error_code ec;
	Utils::ExecuteCommand(simple_format("% /c echo y| % % /f /x", Utils::QuotedUtf8(Utils::SystemProgram(L"cmd.exe")),
			Utils::QuotedUtf8(Utils::SystemProgram(L"chkdsk.exe")), letter),
			[&chkdsk_output](const std::string &line) {
				constexpr size_t kMaxCapturedOutput = 8 * 1024;
				if (chkdsk_output.size() < kMaxCapturedOutput) {
					chkdsk_output += line;
					chkdsk_output += '\n';
				}
				return false;
			}, chkdsk_pid, exit_code, ec);
	// chkdsk: 0 = no errors, 1 = errors found and fixed
	if (ec || exit_code > 1)
		logWrite(LogLevel::error, 0, simple_format("[flash][%] chkdsk on % failed (exit=%, ec=%)", _serial, letter, exit_code, ec.message()), chkdsk_output);
	else
		logWrite(LogLevel::info, 0, simple_format("[flash][%] chkdsk on % finished (exit=%)", _serial, letter, exit_code), chkdsk_output);
}

bool MDDrivePhysicalDisk::BackupData() {
	constexpr int32_t max_retries = 1;
	constexpr int32_t retry_delay_ms = 200;

	_backup_failed_files.clear();

	/* FD-7506: a drive unplugged without Shutdown leaves the NTFS partition dirty and
	   individual files unreadable — repair it before trying to read them. */
	RepairNtfsVolumeIfDirty();

	if (!_dos_drive.empty()) {
		std::error_code ec;
		_backup_folder = "tmp\\" +
				std::to_string(std::hash<std::string>{}(_dos_drive)) +
				std::to_string(GetTickCount64());
		fs::remove_all(_backup_folder, ec);
		fs::create_directories(_backup_folder, ec);
	}

	if (_backup_folder.empty())
		return false;

	for (const auto &item : BACKUP_ITEMS) {
		auto fullPath = Utils::DriveRelativePath(_dos_drive, item);
		try {
			_totalBackupBytes += Utils::GetDirectoryTotalSize(fullPath.string());
		} catch (const std::exception &size_e) {
			/* FD-7506: GetDirectoryTotalSize iterates without error codes and throws on a
			   corrupt directory (dirty NTFS). Progress totals will undercount; the copy loop
			   below records the exact unreadable files. */
			logWrite(LogLevel::error, 0, simple_format("[flash] size scan of % failed: %", fullPath.string(), size_e.what()), {});
		}
	}

	int32_t attempt = 0;
	while (attempt < max_retries) {
		try {
			bool all_success = true;
			for (const auto &item : BACKUP_ITEMS) {
				auto fullPath = Utils::DriveRelativePath(_dos_drive, item);
				auto destPath = fs::path(_backup_folder) / item;
				/* FD-7506: skip + collect per-item/per-file failures instead of aborting the
				   whole backup; the caller decides (with the user) whether to flash without the
				   failed files. The try covers exists() too — it throws on a corrupt entry. */
				bool is_success = false;
				try {
					if (!fs::exists(fullPath)) {
						logMessage(simple_format("Folder: % not exists, skipping", fullPath.string()));
						continue;
					}
					if (!fs::exists(destPath)) {
						std::error_code ec;
						auto ret = fs::create_directories(destPath, ec);
						if (!ret || ec) {
							logMessage(simple_format("Failed to create dest path, %", destPath.string()));
							continue;
						}
					}
					logMessage("Backup item in path: " + fullPath.string());
					is_success = CopyWithProgress::CopyDirectoryWithProcess(fullPath, destPath, _backupProgressData[item], g_should_keep_running, &_backup_failed_files);
				} catch (const std::exception &copy_e) {
					logWrite(LogLevel::error, 0, simple_format("[flash] backup of % threw: %", fullPath.string(), copy_e.what()), {});
					_backup_failed_files.push_back(fullPath.string() + " (" + copy_e.what() + ")");
					is_success = true; // recorded as failed files; keep going with the other items
				}
				if (!is_success) {
					logWrite(LogLevel::error, 0, simple_format("[flash] backup failed for %", fullPath.string()), {});
					all_success = false;
					break; // canceled or destination unusable
				}
			}
			if (all_success) {
				Utils::ParagonMounterLease paragon_lease;
				// : ext4 hashdb -> Windows temp; after flash -> NTFS backup/hashdb; Linux boot -> rw/opt/ometadefender-drive/hashdb.
				/* FD-7506: the hashdb is a scan-performance cache (FD-6399) — losing it must not
				   kill the flash. Record it with the other unpreserved files so the user sees it
				   in the backup-incomplete warning and decides. */
				if (!BackupHashdbExt4ToWinTemp()) {
					logWrite(LogLevel::error, 0, "[flash] hashdb backup ext4->Windows temp failed", nullptr);
					_backup_failed_files.push_back("rw/opt/ometadefender-drive/hash_cache (scan-result cache, backup failed)");
				}
				// Logs are diagnostic; failure must not abort flashing.
				if (!BackupLogExt4ToWinTemp())
					logWrite(LogLevel::error, 0, "[flash] log backup ext4->Windows temp failed", nullptr);
				if (!BackupNetworkProfilesExt4ToWinTemp())
					_backup_failed_files.push_back("rw/etc/NetworkManager/system-connections (wired network settings, backup failed)");
				if (!_backup_failed_files.empty())
					logWrite(LogLevel::error, 0, simple_format("[flash] backup to staging completed with % file(s) that could not be preserved", _backup_failed_files.size()), json11::Json(_backup_failed_files));
				logWrite(LogLevel::info, 0, simple_format("[flash] backup to staging completed (attempt_index=%)", attempt), nullptr);
				return true;
			}
			else
				throw std::runtime_error("One or more backup items failed to copy.");
		} catch (const std::exception &e) {
			++attempt;
			if (attempt >= max_retries) {
				auto tmp = to_json().object_items();
				tmp["error"] = e.what();
				logWrite(LogLevel::error, 0, "[flash] backup data before flashing failed after retries", tmp);
				return false;
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(retry_delay_ms));
			logWrite(LogLevel::error, 0, simple_format("[flash] backup data attempt % failed, retrying: %", attempt, e.what()), {});
		}
	}
	return false;
}

void MDDrivePhysicalDisk::RestoreBackupData()
{
    if (_dos_drive.empty()) {
        logError("Failed to restore data, no mountpoint found", 0);
        return;
    }

    const auto settings_dir = Utils::DriveRelativePath(_dos_drive, "settings");

    if (_backup_folder.empty()) {
        UpdateDriveVersionIntoSettings(settings_dir);
        return;
    }

    /* FD-8234.1: the version of the image just written, read before the backup goes back. The backup's settings.json
       is the old image's and says the old version; read after it, the newer of that and the staged .deb won, so a drive
       flashed DOWN (4.4.10 -> 4.4.9) was labelled with the version it no longer runs -- and CM was told it was up to
       date. Empty when it cannot be read: the drive is then asked again after the restore, as before. */
    const std::string flashed_version = GetDriveCurrentVersion(/*preferInstalledPackage=*/true);

    //total restore size is the same with total backup size
    for (auto& [backupDir, transferBytes] : _backupProgressData) {
        transferBytes = 0;
    }

    // after creating, mount point _dos_drive is reseted through UpdateMountPoint
    try {
        for (const auto& backup_item : BACKUP_ITEMS) {
            auto sourcePath = fs::path(_backup_folder) / backup_item;
            auto destPath = Utils::DriveRelativePath(_dos_drive, backup_item);
            if (!fs::exists(sourcePath))
                continue;
            if (!fs::exists(destPath)) {
                std::error_code ec;
                auto ret = fs::create_directories(destPath, ec);
            }
            logMessage(simple_format("[%]Restore backup item from: % to: %", _serial,sourcePath.string(), destPath.string()));

            CopyWithProgress::CopyDirectoryWithProcess(sourcePath, destPath, _backupProgressData[backup_item], g_should_keep_running);
        }
        RestoreHashdbWinTempToNtfsBackup();
        RestoreLogWinTempToNtfsBackup();
        RestoreNetworkProfilesWinTempToNtfsBackup();
        /* FD-7665: this used to flush and then delete _backup_folder here. It no longer does
           either, because FD-7717 already owns durability for both callers -- DDFlash::FormatImage
           and RestoreAfterFailure each call FlushVolume() immediately after Restore(), and
           FormatImage fails the flash when it cannot.
           Deleting the backup here was the dangerous part. _backup_folder is host-side
           ("tmp\<hash><ticks>"), so remove_all succeeds even when the drive has just been pulled --
           exactly when the data is still only in the volume cache. It also could not be undone:
           RestoreBackupData guards on _backup_folder being an empty STRING, which it still is not
           after a remove_all, so the restore-after-failure path would iterate a directory that no
           longer exists and silently restore nothing.
           The caller now discards the backup (DiscardBackup) only once FlushVolume has confirmed
           the data reached the media, which also means a transient flush failure retains it and a
           later success still cleans it up. */
        UpdateDriveVersionIntoSettings(settings_dir, flashed_version);
    }
    catch (const std::exception& e) {
        logError(e.what(), 0);
        return;
    }
}

/* FD-7717: RestoreBackupData() copies through the Windows cache (CopyFileEx), and nothing in the
   flash flow flushed or dismounted the volume before "write image successful" was shown. A stick
   pulled a few seconds after that message left with the tail of the NTFS metadata still in RAM:
   zeroed index blocks for configuration/ and reports/, an MFT that ended before the records the
   directories referenced, restored folders missing from the root index. The Drive booted into an
   mdd crash loop on the unreadable /data partition. FlushFileBuffers on the volume handle writes
   the dirty file data, the NTFS metadata and the log, and sends a cache flush to the device, so
   the volume is consistent even if the user unplugs the drive right after the success message.
   The dirty-bit check afterwards is the cheapest read-back that NTFS itself considers the volume
   sound; a failure here is reported as a flash failure rather than a good drive. */
/* FD-7665: drop the host-side backup taken before the flash. Called only once the caller has
   CONFIRMED the restored data reached the drive (FD-7717's FlushVolume), because until then this
   folder is the only recoverable copy of the user's data. Safe to call when no backup was taken. */
void MDDrivePhysicalDisk::DiscardBackup()
{
	if (_backup_folder.empty())
		return;
	std::error_code ec;
	fs::remove_all(_backup_folder, ec);
	if (ec) {
		logError(simple_format("[%] could not remove the backup folder %: %", _serial, _backup_folder, ec.message()), 0);
		return;
	}
	logWrite(LogLevel::info, 0, simple_format("[%] backup folder % discarded after a confirmed flush", _serial, _backup_folder), {});
}

bool MDDrivePhysicalDisk::FlushVolume(bool require_clean)
{
	/* Re-resolve the letter by serial right before opening the volume, the same defense as
	   RepairNtfsVolumeIfDirty() and refreshPhysicalName() in DDFlash.cpp. _dos_drive was set by
	   UpdateMountPoint() before the restore; a device re-enumeration since then (Paragon service
	   bounce, a concurrent flash) can move the letter, and a flush aimed at the cached letter would
	   either open the wrong volume or fail and turn a good flash into a Failed one.
	   Use a local snapshot of the logical disks rather than the LogicalDrive cache: its getter
	   returns the shared array without taking the mutex, so reading it while the USB
	   device-change thread refreshes it is a data race. */
	const auto logicalDisks = DriveUtils::GetLogicalDiskInfo();
	auto driveList = DriveUtils::GetDriveInfo();
	auto iter = std::find_if(driveList.begin(), driveList.end(), [this](const json11::Json &d) {
		return d["SerialNumber"].string_value() == _serial;
	});
	if (iter == driveList.end()) {
		logWrite(LogLevel::error, 0, simple_format("[flash][%] drive not found while re-resolving letter for flush", _serial), {});
		return false;
	}
	auto fresh_dos_drive = DriveUtils::GetNtfsDriveLetter(logicalDisks, (*iter)["LogicalDrives"].string_value());
	if (fresh_dos_drive.empty()) {
		logWrite(LogLevel::error, 0, simple_format("[flash][%] no NTFS letter resolved for drive, cannot flush data volume", _serial), {});
		return false;
	}
	if (fresh_dos_drive != _dos_drive) {
		logWrite(LogLevel::info, 0, simple_format("[flash][%] drive letter re-resolved before flush", _serial),
				json11::Json::object({ {"from", _dos_drive}, {"to", fresh_dos_drive} }));
		_dos_drive = fresh_dos_drive;
	}
	// "X:\" -> "X:"; nothing for a mount folder (FD-6681.1).
	const std::string letter = VolumeLetterOf(_dos_drive);
	if (letter.empty()) {
		logWrite(LogLevel::error, 0, simple_format("[flash][%] cannot flush data volume, bad mountpoint %", _serial, _dos_drive), {});
		return false;
	}
	std::wstring volume_path = L"\\\\.\\" + std::wstring(letter.begin(), letter.end());
	// FlushFileBuffers on a volume needs GENERIC_WRITE; sharing stays open so a concurrent
	// device-change scan of the same letter does not fail the flush.
	HANDLE volume = CreateFileW(volume_path.c_str(), GENERIC_READ | GENERIC_WRITE,
			FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
	if (volume == INVALID_HANDLE_VALUE) {
		logWrite(LogLevel::error, 0, simple_format("[flash][%] cannot open volume % for flush: %", _serial, letter, Utils::GetLastErrorAsString()), {});
		return false;
	}
	bool ok = true;
	if (!FlushFileBuffers(volume)) {
		logWrite(LogLevel::error, 0, simple_format("[flash][%] FlushFileBuffers on % failed: %", _serial, letter, Utils::GetLastErrorAsString()), {});
		ok = false;
	} else {
		/* FlushFileBuffers succeeded: the cached writes are on the media, which is what every
		   caller needs to know. The dirty bit below is a different thing -- NTFS's persisted
		   "needs chkdsk" flag from an unclean dismount (drive booted into MDD and pulled). A flush
		   cannot clear it, so on such a drive failing here would report every later write as lost
		   although it is on the disk (FD-7906.1: whitelist.csv, activation). Only the flash flow,
		   which formatted the volume moments ago, treats a set bit as a defect (require_clean). */
		ULONG dirty_flags = 0;
		DWORD returned = 0;
		if (!DeviceIoControl(volume, FSCTL_IS_VOLUME_DIRTY, nullptr, 0, &dirty_flags, sizeof(dirty_flags), &returned, nullptr)) {
			logWrite(require_clean ? LogLevel::error : LogLevel::warn, 0,
					simple_format("[flash][%] FSCTL_IS_VOLUME_DIRTY after flush failed on %: %", _serial, letter, Utils::GetLastErrorAsString()), {});
			ok = !require_clean;
		} else if (dirty_flags & VOLUME_IS_DIRTY) {
			if (require_clean) {
				logWrite(LogLevel::error, 0, simple_format("[flash][%] volume % is still dirty after flush", _serial, letter), {});
				ok = false;
			} else {
				logWrite(LogLevel::warn, 0, simple_format(
						"[flash][%] volume % flushed to media; its NTFS dirty flag is set (unclean dismount earlier, run chkdsk to clear)",
						_serial, letter), {});
			}
		} else {
			logWrite(LogLevel::info, 0, simple_format("[flash][%] volume % flushed to media and clean", _serial, letter), {});
		}
	}
	CloseHandle(volume);
	return ok;
}

bool MDDrivePhysicalDisk::BackupHashdbExt4ToWinTemp()
{
	if (_backup_folder.empty() || _physical_name.empty())
		return true;

	// Ref-counted: a concurrent flash/backup/support-package task may be using the mounter;
	// the service is stopped only when the last user releases it.
	Utils::ParagonMounterLease paragon_lease;

	const std::string ext4_drive = FindExt4Drive();
	if (ext4_drive.empty()) {
		logWrite(LogLevel::info, 0, "[flash]  hashdb: ext4 not available, skip ext4->temp", nullptr);
		return true;
	}

	const fs::path src_dir = HashdbExt4Dir(ext4_drive);
	std::error_code ec;
	if (!fs::exists(src_dir, ec)) {
		logWrite(LogLevel::info, 0, simple_format("[flash]  hashdb: no ext4 dir %", src_dir.string()), nullptr);
		return true;
	}

	const fs::path dest_dir = fs::path(_backup_folder) / kHashdbWinTmpDir;
	fs::create_directories(dest_dir, ec);
	if (ec) {
		logWrite(LogLevel::error, 0, simple_format("[flash]  hashdb: mkdir failed %", dest_dir.string()), {});
		return false;
	}

	try {
		for (const auto& entry : fs::directory_iterator(src_dir)) {
			if (!entry.is_regular_file())
				continue;
			const fs::path& p = entry.path();
			if (!FileHasDb3Extension(p))
				continue;
			const fs::path dest_file = dest_dir / p.filename();
			std::error_code copy_ec;
			fs::copy_file(p, dest_file, fs::copy_options::overwrite_existing, copy_ec);
			if (copy_ec) {
				logWrite(LogLevel::error, 0, simple_format("[flash]  hashdb: ext4->temp failed % -> % (%)", p.string(), dest_file.string(), copy_ec.message()), {});
				return false;
			}
			logMessage(simple_format("[flash]  hashdb ext4->temp: %", p.filename().string()));
		}
	}
	catch (const std::exception& e) {
		logWrite(LogLevel::error, 0, simple_format("[flash]  hashdb ext4->temp: %", e.what()), {});
		return false;
	}
	return true;
}

void MDDrivePhysicalDisk::RestoreHashdbWinTempToNtfsBackup()
{
	if (_backup_folder.empty() || _dos_drive.empty())
		return;

	const fs::path src_dir = fs::path(_backup_folder) / kHashdbWinTmpDir;
	std::error_code ec;
	if (!fs::exists(src_dir, ec))
		return;

	const fs::path dest_dir = Utils::DriveRelativePath(_dos_drive, fs::path("backup") / "hash_cache");
	fs::create_directories(dest_dir, ec);
	if (ec) {
		logWrite(LogLevel::error, 0, simple_format("[flash]  hashdb: mkdir NTFS failed %", dest_dir.string()), {});
		return;
	}

	try {
		for (const auto& entry : fs::directory_iterator(src_dir)) {
			if (!entry.is_regular_file())
				continue;
			if (!FileHasDb3Extension(entry.path()))
				continue;
			const fs::path dest_file = dest_dir / entry.path().filename();
			std::error_code copy_ec;
			fs::copy_file(entry.path(), dest_file, fs::copy_options::overwrite_existing, copy_ec);
			if (copy_ec) {
				logWrite(LogLevel::error, 0, simple_format("[flash]  hashdb: temp->NTFS failed %", entry.path().string()), {});
				continue;
			}
			logMessage(simple_format("[][%] hashdb temp->NTFS %", _serial, dest_file.string()));
		}
	}
	catch (const std::exception& e) {
		logWrite(LogLevel::error, 0, simple_format("[flash]  hashdb temp->NTFS: %", e.what()), {});
	}
}

bool MDDrivePhysicalDisk::BackupLogExt4ToWinTemp()
{
	if (_backup_folder.empty() || _physical_name.empty())
		return true;

	// Ref-counted: a concurrent flash/backup/support-package task may be using the mounter;
	// the service is stopped only when the last user releases it.
	Utils::ParagonMounterLease paragon_lease;

	const std::string ext4_drive = FindExt4Drive();
	if (ext4_drive.empty()) {
		logWrite(LogLevel::info, 0, "[flash]  log: ext4 not available, skip ext4->temp", nullptr);
		return true;
	}

	const fs::path ext4_root = Utils::DriveRelativePath(ext4_drive, "");
	const fs::path tmp_root = fs::path(_backup_folder) / kLogWinTmpDir;
	std::error_code ec;
	fs::create_directories(tmp_root, ec);
	if (ec) {
		logWrite(LogLevel::error, 0, simple_format("[flash]  log: mkdir failed %", tmp_root.string()), {});
		return false;
	}

	for (const auto& item : kLogExt4Items) {
		const fs::path src = ext4_root / item;
		std::error_code exist_ec;
		if (!fs::exists(src, exist_ec)) {
			logWrite(LogLevel::info, 0, simple_format("[flash]  log: no ext4 item %", src.string()), nullptr);
			continue;
		}
		const fs::path dest = tmp_root / LogItemRelDest(item);
		if (!CopyFileOrDirRecursive(src, dest)) {
			logWrite(LogLevel::error, 0, simple_format("[flash]  log: ext4->temp failed % -> %", src.string(), dest.string()), {});
			return false;
		}
		logMessage(simple_format("[flash]  log ext4->temp: %", std::string(item)));
	}

	// Rotated log files (syslog*, kernel.log*, dmesg*): enumerate the parent dir and copy by prefix.
	for (const auto& glob : kLogExt4GlobItems) {
		const fs::path parent = ext4_root / glob.parent;
		std::error_code dir_ec;
		if (!fs::exists(parent, dir_ec) || !fs::is_directory(parent, dir_ec))
			continue;
		const std::string prefix = glob.prefix;
		for (const auto& entry : fs::directory_iterator(parent, dir_ec)) {
			if (!entry.is_regular_file())
				continue;
			const std::string name = entry.path().filename().string();
			if (name.rfind(prefix, 0) != 0)
				continue;
			const fs::path dest = tmp_root / LogItemRelDest(glob.parent) / name;
			if (!CopyFileOrDirRecursive(entry.path(), dest)) {
				logWrite(LogLevel::error, 0, simple_format("[flash]  log: ext4->temp glob failed % -> %", entry.path().string(), dest.string()), {});
				return false;
			}
			logMessage(simple_format("[flash]  log ext4->temp: %", (std::string(glob.parent) + "/" + name)));
		}
	}
	return true;
}

void MDDrivePhysicalDisk::RestoreLogWinTempToNtfsBackup()
{
	if (_backup_folder.empty() || _dos_drive.empty())
		return;

	const fs::path src_root = fs::path(_backup_folder) / kLogWinTmpDir;
	std::error_code ec;
	if (!fs::exists(src_root, ec))
		return;

	// temp tree already mirrors the destination layout (rw/ stripped), so a single
	// recursive copy restores everything, including rotated log files matched by glob.
	const fs::path dest_root = Utils::DriveRelativePath(_dos_drive, fs::path("backup") / "log");
	if (!CopyFileOrDirRecursive(src_root, dest_root)) {
		logWrite(LogLevel::error, 0, simple_format("[flash]  log: temp->NTFS failed % -> %", src_root.string(), dest_root.string()), {});
		return;
	}
	logMessage(simple_format("[][%] log temp->NTFS %", _serial, dest_root.string()));
}

std::string MDDrivePhysicalDisk::FindExt4Drive() const
{
	constexpr int Ext4LetterAttempts = 12;
	constexpr int Ext4LetterDelayMs = 350;
	for (int i = 0; i < Ext4LetterAttempts; ++i) {
		const auto physical_name = ResolveCurrentPhysicalName();
		if (!physical_name.empty()) {
			auto ext4_drive = DriveUtils::GetExt4DriveLetter(physical_name);
			if (!ext4_drive.empty())
				return ext4_drive;
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(Ext4LetterDelayMs));
	}
	return {};
}

bool MDDrivePhysicalDisk::BackupNetworkProfilesExt4ToWinTemp()
{
	if (_backup_folder.empty() || _physical_name.empty())
		return true;

	Utils::ParagonMounterLease paragon_lease;

	const std::string ext4_drive = FindExt4Drive();
	if (ext4_drive.empty())
		return true;

	const fs::path src_dir = Utils::DriveRelativePath(ext4_drive, fs::path("rw") / "etc" / "NetworkManager" / "system-connections");
	std::error_code ec;
	if (!fs::exists(src_dir, ec))
		return true;

	const fs::path dest_dir = fs::path(_backup_folder) / NetworkWinTmpDir;
	int copied = 0;
	try {
		for (const auto& entry : fs::directory_iterator(src_dir)) {
			if (!entry.is_regular_file() || !IsWiredNetworkProfile(entry.path()))
				continue;
			fs::create_directories(dest_dir);
			fs::copy_file(entry.path(), dest_dir / entry.path().filename(), fs::copy_options::overwrite_existing);
			++copied;
		}
	}
	catch (const std::exception&) {
		logWrite(LogLevel::error, 0, simple_format("[flash]  network profiles ext4->temp failed after % copied", copied), {});
		return false;
	}
	logMessage(simple_format("[flash]  network profiles ext4->temp: % copied", copied));
	return true;
}

void MDDrivePhysicalDisk::RestoreNetworkProfilesWinTempToNtfsBackup()
{
	if (_backup_folder.empty() || _dos_drive.empty())
		return;

	const fs::path src_dir = fs::path(_backup_folder) / NetworkWinTmpDir;
	const fs::path dest_dir = Utils::DriveRelativePath(_dos_drive, fs::path("backup") / "network");
	if (!CopyFileOrDirRecursive(src_dir, dest_dir))
		logWrite(LogLevel::error, 0, simple_format("[%] network profiles temp->NTFS failed", _serial), {});
}

bool MDDrivePhysicalDisk::Eject()
{
#ifdef DEBUG
    // do not normally eject in debug since it requires reinsert or reboot if remote.
    return true;
#endif
    auto usb_handler = USBUtils::OpenDrive(_physical_name, false);
    if (usb_handler == INVALID_HANDLE_VALUE)
        return false;

    DWORD bytes = 0;
    if (DeviceIoControl(usb_handler, IOCTL_STORAGE_EJECT_MEDIA, NULL, 0, NULL, 0, &bytes, NULL) == FALSE)
        return false;

    CloseHandle(usb_handler);
    return true;
}

json11::Json MDDrivePhysicalDisk::to_json() const
{
    return GetMetadata();
}

std::set<std::string> MDDrivePhysicalDisk::GetLicensedEngineRegex() const
{
    if (!IsDriveActivated())
        return {};
    try {
        YAML::Node root = YAML::LoadFile(this->LicensePath());
        auto enginesRegexStr = root["licensed_engines"].as<std::string>();
        auto regexList = split(enginesRegexStr, ' ');
        if (regexList.size() > 0)
            return { regexList.begin(), regexList.end() };
        return {};
    }
    catch (YAML::Exception& ec) {
        logError(simple_format("yaml exception: %", ec.what()), 0);
        return {};
    }
}

void MDDrivePhysicalDisk::WriteDownActivationInfo() const
{
    WriteDownDeploymentID();
    WriteDownLicense();
}

void MDDrivePhysicalDisk::WriteDownDeploymentID() const
{
    if (_dos_drive.empty())
        return;
    // Windows has different line break character so we open file as binary instead of text
    // so that Linux can verify and read correctly
    auto deploymentIDFile = simple_format(R"(%\deployment_id.txt)", _dos_drive);
    std::ofstream file(deploymentIDFile, std::ios::binary | std::ios::out);
    file << _deployment_id;
    /* FD-7665: ofstream::flush() only pushes the stream's own buffer into the OS -- it says
       nothing about whether the OS wrote it to media. Close the stream; Activate() flushes the
       volume once for the whole activation sequence. */
    file.close();
}

void MDDrivePhysicalDisk::WriteDownLicense() const
{
    if (_dos_drive.empty())
        return;
    // Windows has different line break character so we open file as binary instead of text
    // so that Linux can verify and read correctly
    fs::create_directory(simple_format(R"(%\license)", _dos_drive));
    auto license_file = simple_format(R"(%\license\license.yml)", _dos_drive);
    std::ofstream file(license_file, std::ios::binary | std::ios::out);
	file << _license;
    // FD-7665: see WriteDownDeploymentID -- ofstream::flush() is not a durability guarantee.
    file.close();
}

void MDDrivePhysicalDisk::UpdateDriveVersionIntoSettings(const std::filesystem::path& settings_dir, const std::string& known_version) {
	if (_dos_drive.empty())
		return;

	std::error_code ec;
	fs::create_directories(settings_dir, ec);

	/* FD-8045: the drive's version comes from the drive.
	 *
	 * This used to ask current/mdd-dd.yml first -- the manifest of the image THIS TOOLKIT holds,
	 * which describes the drive only in the moments just after it flashed one. That folder always
	 * exists, so the two sources behind it were effectively unreachable, and every caller wrote the
	 * toolkit's image version into the drive's settings.json no matter what the drive was running.
	 * Activating a licence on a drive running 4.4.10.14432 from a toolkit holding 4.4.9.13544
	 * relabelled the drive 4.4.9.13544, after which the UI called a newer drive outdated and
	 * offered to "update" it backwards.
	 *
	 * Nothing is lost in the case it used to be right about: right after a flash the drive's own
	 * dpkg carries the version of the image it has just received, so asking the drive gives the
	 * same answer there and the truth everywhere else.
	 *
	 * preferInstalledPackage, because this is not the enumeration path FD-8038 was protecting --
	 * it runs once per activation or restore, where mounting ext4 to read dpkg is affordable and
	 * is the only source that cannot be stale.
	 * FD-8234.1: `known_version`, when the caller read it at a better moment (RestoreBackupData: before the backup's
	 * settings.json, which names the old image, was put back). */
	auto mdd_version = known_version.empty() ? GetDriveCurrentVersion(/*preferInstalledPackage=*/true) : known_version;

    auto settings_json_path = settings_dir / "settings.json";

    /* FD-8001: a missing settings.json is seeded in memory, never by copying the image's default
       into place first. That default carries general.version = "<release-version-placeholder>",
       so a copy leaves the placeholder readable on the drive for as long as this function takes
       to reach SetSettingsJson below -- and GetDriveCurrentVersion, which any /flash/status poll
       can reach meanwhile, caches whatever it finds. Building the file in memory means the only
       one ever written is the finished one. */
    auto parsed_settings = Utils::ReadJsonFromFile(settings_json_path).value_or(json11::Json());
	if (parsed_settings.object_items().empty()) {
		if (!mdd_version.empty() && Utils::IsNewer(mdd_version, "4.4.5", true)) {
			logWrite(LogLevel::info, 0, mdd_version, nullptr);
			auto default_settings_json_path = settings_dir.parent_path() / "configuration" / "default_settings.json";
			parsed_settings = Utils::ReadJsonFromFile(default_settings_json_path).value_or(json11::Json());
			if (parsed_settings.object_items().empty())
				logError(simple_format("[UpdateDriveVersionIntoSettings] missing or unreadable %", default_settings_json_path.string()), 0);
		}
		/* Whichever way the seed above was missed, the drive still has to end up with a
		   settings.json. Returning here empty-handed is what left the flashed drive with no
		   version to report at all, and nothing revisits it until the next USB event. */
		if (parsed_settings.object_items().empty()) {
			logWrite(LogLevel::info, 0, "[UpdateDriveVersionIntoSettings] seeding built-in defaults", mdd_version);
			parsed_settings = Utils::GetDefaultSettings();
		}
	}

	auto settings_obj = parsed_settings.object_items();
	auto scan = (settings_obj["scan"].is_object() ? settings_obj["scan"].object_items()
	                                              : Utils::GetDefaultSettings()["scan"].object_items());
	// FD-8233: measured as before, but the period is now kept unless the type changed -- this used to
	// reset it to 30/3 on every activation and flash. See DriveDeviceType::Reclassify.
	DriveDeviceType::Reclassify(scan, DriveDeviceType::FromNtfsVolumeMb(NtfsVolumeTotalMbOrZero(_dos_drive)));
	settings_obj["scan"] = json11::Json(scan);

	auto general = (settings_obj["general"].is_object() ? settings_obj["general"].object_items()
	                                                      : Utils::GetDefaultSettings()["general"].object_items());
	/* FD-8001: an unusable version is written out as "not known" rather than left standing. The
	   seeds both carry one -- the image default's "<release-version-placeholder>", and
	   GetDefaultSettings()' "4.5.5.999", which outranks every real version in IsNewer and so
	   reads as up to date forever. A version already in the file is only replaced by one we can
	   actually parse, so a good value is never traded for a worse one. */
	if (Utils::IsParsableVersion(mdd_version))
		general["version"] = mdd_version;
	else if (!Utils::IsParsableVersion(general["version"].string_value()))
		general["version"] = std::string{};
	settings_obj["general"] = json11::Json(general);

	auto existing_license = (settings_obj["license"].is_object() ? settings_obj["license"].object_items()
	                                                             : json11::Json::object{});
	settings_obj["license"] = json11::Json(
		BuildLicenseSettingsForDrive(_dos_drive, existing_license, _deployment_id));

	if (!SetSettingsJson(json11::Json(std::move(settings_obj)))) {
		logError(simple_format("[UpdateDriveVersionIntoSettings] failed to write %", settings_json_path.string()), 0);
		return;
	}

	std::string deployment_id_log;
	const auto settings_after = GetSettingsJson().object_items();
	if (const auto lic_it = settings_after.find("license");
		lic_it != settings_after.end() && lic_it->second.is_object()) {
		const auto& license_obj = lic_it->second.object_items();
		if (const auto dep_it = license_obj.find("deployment_id"); dep_it != license_obj.end())
			deployment_id_log = dep_it->second.string_value();
	}
	logWrite(LogLevel::info, 0,
		simple_format("[UpdateDriveVersionIntoSettings] wrote settings version=% deployment_id=%",
			mdd_version,
			deployment_id_log),
		nullptr);
}

bool MDDrivePhysicalDisk::SetDriveCreationInfoDB(const std::string &presetSecretKey) {
	std::filesystem::path otp_database_path = DriveUtils::get_database_path(_serial);
    auto metaData = GetMetadata().object_items();
    std::string dtkAdmin = trim(Utils::SimpleSpawn(Utils::QuotedAnsi(Utils::SystemProgram(L"whoami.exe"))).value());
    std::string datetime = trim(Utils::SimpleSpawn("date /t").value()) + " " + trim(Utils::SimpleSpawn("time /t").value());
    bool updateDriveDatabaseSuccess = true;

    auto secretKeys = json11::Json::array{
        presetSecretKey.empty() ? Utils::GenerateSecretKey() : presetSecretKey };
	bool dbNotExisting = !fs::exists(otp_database_path);
    if (dbNotExisting) {
        // Note: do not call func() priot to check fs::exists() because func() always creates db file if not existing
        // drive db not existing, just make new drive db with currrent logged admin and current time.
        //OTPDatabase& drive_otp_databse = func();
		OTPDatabase drive_otp_databse(otp_database_path);
        int count = 10;
        while (!drive_otp_databse.NewDriveMade(dtkAdmin, secretKeys, datetime, {{"serial", metaData["serial"].string_value()}}) &&
                count-- > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            drive_otp_databse.Clear("Approvers");
            drive_otp_databse.Clear("DriveAdmin");
            logError(simple_format("[OTP] SetDriveCreationInfoDB NewDriveMade Failed % % %", dtkAdmin, metaData["serial"].string_value(), count), 0);
        }
        for (auto secretKey : secretKeys) {
            auto key = secretKey.string_value();
            updateDriveDatabaseSuccess &= drive_otp_databse.NewEnrollment(
                "",
                key,
                Utils::Base64_encode(drive_otp_databse.MakeApprover
                    (Utils::Base64_encode(metaData["serial"].string_value()).substr(0, 10),
                    Utils::Base64_encode(key).substr(0, 10))),
                "");
        }
        //drive_otp_databse.SyncDatabaseToUsb();
    }
    else {
		OTPDatabase drive_otp_databse(otp_database_path);
        auto createdInfo = drive_otp_databse.GetCreatedDrivesInfo(metaData["serial"].string_value());
        if (!createdInfo.empty()) {
            if (!createdInfo[0]["dtkAdmin"].string_value().empty()) {
                dtkAdmin = createdInfo[0]["dtkAdmin"].string_value(); // use drive's admin
            }
            if (!createdInfo[0]["createdTime"].string_value().empty()) {
                datetime = createdInfo[0]["createdTime"].string_value(); // use drive's datetime
            }
        }
        if (drive_otp_databse.BlankDB()) {
            // Note: do not call func() priot to check fs::exists() because func() always creates db file if not existing
            // drive db not existing, just make new drive db with currrent logged admin and current time.
            //OTPDatabase& drive_otp_databse = func();
            int count = 10;
            while (!drive_otp_databse.NewDriveMade(dtkAdmin, secretKeys, datetime, { {"serial", metaData["serial"].string_value()} }) &&
                count-- > 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                    drive_otp_databse.Clear("Approvers");
                    drive_otp_databse.Clear("DriveAdmin");
                logError(simple_format("[OTP] SetDriveCreationInfoDB NewDriveMade Failed % % %", dtkAdmin, metaData["serial"].string_value(), count), 0);
            }
            for (auto secretKey : secretKeys) {
                auto key = secretKey.string_value();
                updateDriveDatabaseSuccess &= drive_otp_databse.NewEnrollment(
                    "",
                    key,
                    Utils::Base64_encode(drive_otp_databse.MakeApprover
                    (Utils::Base64_encode(metaData["serial"].string_value()).substr(0, 10),
                        Utils::Base64_encode(key).substr(0, 10))),
                    "");
            }
        }
        // if AdminModeRequired == false, do not correct the database, just keep it
        // use case: upgrade from non-OTP to OTP version inside mdd app, the adminmode surely is not available, then flash it with DTK. The db here now should be unchanged,
        // so comment out following
        //if (!drive_otp_databse.AdminModeRequired(metaData["serial"].string_value())) {
        //    drive_otp_databse.Clear("Approvers");
        //    drive_otp_databse.Clear("DriveAdmin");
        //    // create drive db again, with this logged on user
        //    int count = 10;
        //    while (!drive_otp_databse.NewDriveMade(dtkAdmin, secretKeys, datetime, metaData) &&
        //            count-- > 0) {
        //        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        //        drive_otp_databse.Clear("Approvers");
        //        drive_otp_databse.Clear("DriveAdmin");
        //        logError(simple_format("[OTP] SetDriveCreationInfoDB NewDriveMade Failed % % %", dtkAdmin, metaData["serial"].string_value(), count), 0);
        //    }
        //}
        // drive db existing, dont not make new drive db, just modify dtk db with admin and time from drive db
        auto formerSecretKeys = drive_otp_databse.GetSecretKeys(metaData["serial"].string_value());
        if (!formerSecretKeys.empty()) {
            secretKeys = formerSecretKeys; // use existing secret keys from drive db
            updateDriveDatabaseSuccess = true;
        }
        else {
            int count = 10;
            while (updateDriveDatabaseSuccess &&
                    !drive_otp_databse.NewDriveMade(dtkAdmin, secretKeys, datetime, metaData) &&
                    count-- > 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                drive_otp_databse.Clear("Approvers");
                drive_otp_databse.Clear("DriveAdmin");
                updateDriveDatabaseSuccess = false;
                logError(simple_format("[OTP] SetDriveCreationInfoDB NewDriveMade Failed % % %", dtkAdmin, metaData["serial"].string_value(), count), 0);
            }
        }
    }
    // do not enroll into dtk db if this is a fake db, so that dtk does not display it as enrolled unmounted
    if (!dbNotExisting && updateDriveDatabaseSuccess) {
        OTPDatabase& dtk_otp_database(DriveUtils::GetDTKOTPDatabase());
        dtk_otp_database.NewDriveMade(dtkAdmin, secretKeys, datetime, metaData); // dtkadmin, datetime, secretkeys might be newly created or got from drive db
		OTPDatabase drive_otp_databse(otp_database_path);
        auto drive_enrollInfo = drive_otp_databse.GetDriveEnrollmentInfo(metaData["serial"].string_value());
        for (auto enroll : drive_enrollInfo) {
            if (!enroll["approver"].string_value().empty() && !enroll["dtkAdmin"].string_value().empty()) {
                dtk_otp_database.NewEnrollment(enroll["dtkAdmin"].string_value(), enroll["secretKey"].string_value(), enroll["approver"].string_value(), enroll["lastUpdatedTime"].string_value());
            }
        }
    }
    return true;
}
