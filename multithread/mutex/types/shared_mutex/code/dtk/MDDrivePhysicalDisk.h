#pragma once
#include <array>
#include <cstdint>
#include <set>
#include <filesystem>
#include <shared_mutex>
#include <string>
#include <vector>
#include "utils.h"
#include "CmSlotLogic.h"
#include "../../xplat/3rdparty/json11/json11.hpp"

// drive status
constexpr auto StatusNotInstalled = "Not installed";
constexpr auto StatusInstalled = "Flashed";
constexpr auto StatusActivated = "Flashed and activated";
// license status
constexpr auto StatusUnlicensed = "Unlicensed";
constexpr auto StatusExpiredLicensed = "Expired license";
constexpr auto StatusExpiredSoon = "Expired soon";
constexpr auto StatusLicensed = "Licensed";

class JsonDatabase
{
    json11::Json _settings{};
    mutable std::shared_mutex _lock{};
public:

    JsonDatabase() = default;
    JsonDatabase(const std::filesystem::path &path)
    {
        // Empty/relative == drive not mounted yet; leave the cache empty and let the getters
        // re-read once a drive letter is known, instead of reading a CWD-relative path.
        if (path.empty() || path.is_relative())
            return;
        auto json_opt = Utils::ReadJsonFromFile(path);
        if (json_opt.has_value() && json_opt.value().is_object()) {
            _settings = json_opt.value();
        }
    }

    ~JsonDatabase() = default;

    JsonDatabase(const JsonDatabase& other) {
        std::unique_lock<std::shared_mutex> guard(_lock, std::defer_lock);
        std::unique_lock<std::shared_mutex> other_guard(other._lock, std::defer_lock);
        std::lock(guard, other_guard);
        _settings = other._settings;
    }

    JsonDatabase& operator=(const JsonDatabase& other) {
        if (this != &other) {
            std::unique_lock<std::shared_mutex> guard(_lock, std::defer_lock);
            std::unique_lock<std::shared_mutex> other_guard(other._lock, std::defer_lock);
            std::lock(guard, other_guard);
            _settings = other._settings;
        }
        return *this;
    }

    bool MergeJson(json11::Json source)
    {
        std::unique_lock<std::shared_mutex> guard(_lock);
        // write to json
        _settings = Utils::MergeJson(source.object_items(), _settings.object_items(), 10);

        return true;
    }

    json11::Json Get() const
    {
        std::shared_lock<std::shared_mutex> guard(_lock);
        return _settings;
    }

    void Replace(json11::Json source)
    {
        std::unique_lock<std::shared_mutex> guard(_lock);
        _settings = std::move(source);
    }

    bool MergeAndSave(json11::Json source, const std::filesystem::path &path)
    {
        if (path.empty() || path.is_relative())
            return false;
        std::unique_lock<std::shared_mutex> guard(_lock);
        auto on_disk = Utils::ReadJsonFromFile(path);
        auto base = on_disk.has_value() ? on_disk->object_items() : _settings.object_items();
        _settings = Utils::MergeJson(source.object_items(), base, 10);
        return Utils::WriteJsonToFile(path, _settings);
    }

    bool SaveToFile(const std::filesystem::path &path) const
    {
        if (path.empty() || path.is_relative())
            return false;
        std::unique_lock<std::shared_mutex> guard(_lock);
		return Utils::WriteJsonToFile(path, _settings);
    }
};

class MDDrivePhysicalDisk
{
public:
    static constexpr std::array<const char*, 9> BACKUP_ITEMS = { "license", "workflows", "reports", "certificates", "configuration", "settings", "tools", "backup", "state"};

public:
    using Model = std::string;
    using PhysicalName = std::string;
    using MediaType = std::string;
    using DosDrive = std::string;
    using SerialNumber = std::string;
    using BackupFolder = std::string;
    using DeploymentID = std::string;
    using LicenseContent = std::string;

public:
    MDDrivePhysicalDisk(const json11::Json& disk_info);
    // Get methods
    json11::Json GetMetadata() const;
    PhysicalName GetPhysicalName() const;
    SerialNumber GetSerialNumber() const;
	DeploymentID GetDeploymentID() const;
	std::set<std::string> GetLicensedEngineRegex() const;
	json11::Json::object GetLicenseStatus() const;
	json11::Json GetEnrollmentInfo() const;
	// FD-8234.1: the central_mgmt section GetEnrollmentInfo reads, from the drive mounted at `dos_drive` ("E:");
	// null when `dos_drive` is empty. Needs no MDDrivePhysicalDisk, so it can be read without claiming the drive.
	static json11::Json ReadEnrollmentInfo(const std::string &dos_drive);
	json11::Json GetSettingsJson() const;
	json11::Json GetConfigurationJson() const;
	// FD-8006: the In-Session Scan settings CM slot 4 carries. Empty when the drive has no such file.
	json11::Json GetOperatorSettingsJson() const;
	// FD-5895: absent / unreadable / present, which GetOperatorSettingsJson cannot say (it returns {} for the first two).
	cm_slot_logic::OperatorSettingsState OperatorSettingsFileState() const;
	uint64_t GetBackupTransferBytes() const;
	uint64_t GetBackupTotalBytes() const;
	/** FD-7506: files BackupData() could not copy (each entry: "<path> (<reason>)"). */
	const std::vector<std::string>& GetBackupFailedFiles() const;
	DosDrive GetDosDrive() const;
	/** FD-7717 / FD-7665: push every cached write for the NTFS data volume to the media.
	 *  Returns false only when the volume could not be opened or FlushFileBuffers failed -- the
	 *  cases where durability is genuinely unknown.
	 *
	 *  The NTFS dirty bit (FSCTL_IS_VOLUME_DIRTY) is the "needs chkdsk" flag left by an unclean
	 *  dismount -- a drive booted into MDD and pulled has it set -- and a flush never clears it.
	 *  By default it is logged as a warning and does not fail the flush (FD-7906.1: WriteWhitelist
	 *  and Activate were reporting a successfully written file as failed on such drives). Pass
	 *  require_clean=true only where the volume was just formatted and a set bit really is a
	 *  defect: the flash flow, after RestoreBackupData() and before the flash is reported done. */
	bool FlushVolume(bool require_clean = false);
	/** FD-7665: drop the host-side backup taken before the flash. Call ONLY after FlushVolume()
	 *  has confirmed the restored data reached the drive -- until then this folder is the only
	 *  recoverable copy. No-op when no backup was taken. */
	void DiscardBackup();
	std::string GetDriveStatus() const;
	bool IsDriveActivated() const;
	/* FD-7725: the installed version, from the dpkg database first and settings.json second --
	 * the staged .deb is the installer, not the installation, and goes stale on self-upgrade.
	 * Acquires the Paragon mounter itself, so no caller has to hold it first. */
	/* FD-8038: `preferInstalledPackage` reads the version out of the drive's ext4 dpkg database,
	   which costs a PowerShell registry scan, a Paragon mount and a WMI re-enumeration per retry.
	   Only for callers that already hold the ext4 partition open -- enrollment and CM reporting.
	   Off by default, because the enumeration path builds one of these per drive per pass and
	   paying it there is what made detection take over a minute. */
	std::string GetDriveCurrentVersion(bool preferInstalledPackage = false) const;
	LicenseContent GetLicense() const;
	std::filesystem::path GetEngineFolder() const;
	std::filesystem::path GetWinsDatabaseFolder() const;
	std::filesystem::path GetBackupPath();
	bool GetBitlockerRocoverKey();
	// Set methods
    void SetDosDrive(const json11::Json& disk_info); /* FD-3048 */
	void SetErrorMessage(const std::string &error_message);
	bool SetSettingsJson(const json11::Json& input);
	bool MergeSettingsJson(const json11::Json& input);
	// FD-8233: re-measures scan.device_type (and bounds scan.days) in settings.json. See DriveDeviceType.h.
	bool RefreshDeviceTypeInSettings();
	// FD-8233: "lcd" / "usb" from the NTFS volume, or empty when it cannot be measured. See DriveDeviceType.h.
	std::string MeasureDeviceType() const;
	bool SetConfigurationJson(const json11::Json &input);
	// FD-8011: merges the given keys into configuration.json instead of replacing the document.
	bool MergeConfigurationJson(const json11::Json &input);
	bool MergeOperatorSettingsJson(const json11::Json &input);
	/* FD-8142: reads settings.json, configuration.json and operator_settings.json from the drive into the
	 * in-memory copies. After files were put back byte for byte (drive_files::Backup) the copies still hold
	 * what was written before, and the next save of one of them would write that back over the restore. */
	void ReloadJsonFromDrive();

	/* FD-5805 / FD-7838: customer hash allowlist (Skip by Hash import). The DTK validates
	 * the operator's CSV and writes it, normalized, to <drive>/settings/whitelist.csv --
	 * /data/settings/whitelist.csv on the booted drive, where the MDD backend imports it
	 * into its Skip-by-Hash list. The DTK never touches the drive's hash database, and
	 * never edits or removes individual entries (Binh, FD-5805, 2026-09-22): a new import
	 * replaces the file.
	 *
	 * Both operations are no-ops (return the "no file" state) when _dos_drive is empty,
	 * matching how Set/GetSettingsJson handle an unmounted drive. */
	static constexpr const char kWhitelistRelativePath[] = "settings/whitelist.csv";

	struct WhitelistStatus {
		bool file_present{false};
		// Data rows in the file (header excluded). 0 when there is no file.
		int64_t rows{0};
		// Unix seconds of the file's last write. 0 when there is no file.
		int64_t modified_at{0};
	};
	struct WhitelistWriteResult {
		// Empty on success; otherwise an operator-facing message (drive not mounted, could
		// not create the settings folder, could not write the file).
		std::string error;
		// Data rows written.
		int64_t rows{0};
		// A previous whitelist.csv was on the drive and has been replaced.
		bool replaced{false};
	};

	/* Write `csv` -- the normalized output of WhitelistCsv::Serialize -- to
	 * settings/whitelist.csv, replacing any previous file. Written to a temporary file
	 * beside it and renamed into place, so a pull mid-write leaves the old file intact
	 * rather than a truncated one. `rows` is the data-row count, for the result and the log. */
	WhitelistWriteResult WriteWhitelist(const std::string &csv, int64_t rows);
	WhitelistStatus GetWhitelistStatus() const;

    std::string LicensePath() const;
    // FD-8006: <drive>\tools\CTR\config\operator_settings.json, read by the In-Session UI. Empty when unmounted.
    std::filesystem::path OperatorSettingsPath() const;
    void UpdateDriveStatus();
    /* FD-8001: the drive's NTFS letter looked up live from its serial, mounting the partition
       first. Used instead of the cached _dos_drive by readers that must not be misled by it
       across a flash, which leaves it stale in both directions. Returns _dos_drive when the
       lookup cannot answer. */
    std::string ResolveDosDriveBySerial() const;
    void UpdateMountPoint();
    std::pair<bool, json11::Json> Activate(const std::string& license_key);
    bool BackupData();
    void RestoreBackupData();
    bool SetDriveCreationInfoDB(const std::string &presetSecretKey = {});
    void RepairNtfsVolumeIfDirty();
    bool Eject();
    json11::Json to_json() const;

private:
    void WriteDownActivationInfo() const;
    void WriteDownDeploymentID() const;
    void WriteDownLicense() const;
    /** FD-6744: Refresh general.version, scan, and license in settings.json after flash. */
    void UpdateDriveVersionIntoSettings(const std::filesystem::path& settings_dir, const std::string& known_version = {});
    /** FD-6399: Paragon-mounted ext4 rw/.../hash_cache -> Windows temp under _backup_folder. */
    bool BackupHashdbExt4ToWinTemp();
    /** FD-6399: Windows temp -> NTFS drive backup/hash_cache (after flash). */
    void RestoreHashdbWinTempToNtfsBackup();
    /** Paragon-mounted ext4 logs/crash -> Windows temp under _backup_folder (before flash). */
    bool BackupLogExt4ToWinTemp();
    /** Windows temp -> NTFS drive backup/log (after flash). */
    void RestoreLogWinTempToNtfsBackup();
    bool BackupNetworkProfilesExt4ToWinTemp();
    void RestoreNetworkProfilesWinTempToNtfsBackup();
    std::string FindExt4Drive() const;
	std::string ReadInstalledVersionFromDpkg() const; /* FD-6501 */
    /** FD-7499.1: current PhysicalDriveN path re-resolved by serial (falls back to the
     *  cached _physical_name); indices go stale when Paragon mount events re-enumerate USB. */
    std::string ResolveCurrentPhysicalName() const;

private:
    Model _model;
    PhysicalName _physical_name;
    MediaType _media_type;
	DosDrive _logical_drive; //should be updated after flashed
    DosDrive _dos_drive; //should be updated after flashed
    DosDrive _ext4_drive; //should be updated after flashed
    SerialNumber _serial;
    DeploymentID _deployment_id;
    std::string _total_size;
    std::string _partition_count; //should be updated after flashed
    std::string _interface_type;
    std::string _drive_status; //should be updated after flashed
    std::string _current_version; //should be updated after flashed
    BackupFolder _backup_folder;
    LicenseContent _license;
    uint64_t _totalBackupBytes;
    std::vector<std::string> _backup_failed_files; /* FD-7506 */
	std::string _last_error;
    std::map<std::string, uint64_t> _backupProgressData;
    JsonDatabase _settings;
    JsonDatabase _configuration;
    // FD-8006: not preloaded like _settings -- an image may ship no such file, and reading a missing one logs errors.
    JsonDatabase _operator_settings;
};
