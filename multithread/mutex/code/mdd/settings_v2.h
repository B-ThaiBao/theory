#pragma once

#include <atomic>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <sstream>
#include <string>
#include <vector>

#include "../../xplat/3rdparty/Simple-Web-Server/crypto.hpp"
#include "../../xplat/3rdparty/json11/json11.hpp"
#include "../Utils.h"
#include "../scan.h"
#include "../smartscan/SmartScanProfile.h"
#include "../vault/VaultServerProfile.h"
#include "FiletypeAnalysis.h"
#include "LogLevel.h"
#include "configuration.h"

using namespace json11;

#define NORMAL_SETTINGS_FILE "/data/settings/settings.json"

// thread-safe, re-entrant guarantee
// single write, multiple read support
class JsonDatabase {
    Json _settings;
    mutable std::shared_mutex _lock;

public:
    JsonDatabase() :
            _settings{},
            _lock{} {}

    ~JsonDatabase() = default;
    bool MergeJson(Json source) {
        std::unique_lock<std::shared_mutex> guard(_lock);
        // write to json
        _settings = Merge(source.object_items(), _settings.object_items());

        return true;
    }

    Json Get() const {
        std::shared_lock<std::shared_mutex> guard(_lock);
        return _settings;
    }

    void Replace(Json source) {
        std::unique_lock<std::shared_mutex> guard(_lock);
        _settings = std::move(source);
    }

    /* READ-MODIFY-REPLACE UNDER THE WRITE LOCK. MergeJson cannot remove a key -- a key absent from
     * the source survives -- so a writer that must DELETE something (FD-8026: EnrollmentStore
     * ending an enrollment) needs this, and needs it atomic against every concurrent merge. */
    void Update(const std::function<void(json11::Json::object &)> &mutate) {
        std::unique_lock<std::shared_mutex> guard(_lock);
        auto root = _settings.object_items();
        mutate(root);
        _settings = std::move(root);
    }

public:
    static json11::Json::object Merge(json11::Json::object from, json11::Json::object to) {
        for (auto &element : from) {
            if (to.end() == to.find(element.first)) {
                to.insert(element);
            } else {
                if (element.second.is_object()) {
                    to[element.first] = Merge(element.second.object_items(), to[element.first].object_items());
                } else {
                    to[element.first] = element.second;
                }
            }
        }

        return to;
    }
};

enum class SettingsComponent {
    kUi,
};

enum class MDCoreCertaintyThreshold {
    LOW = 1,
    MEDIUM = 2,
    HIGH = 3,
};

class SettingsV2 {
    enum class DefaultCertainty { VERY_LOW,
        LOW,
        MEDIUM,
        HIGH,
        VERY_HIGH };
    std::shared_ptr<JsonDatabase> _settings;
    mutable std::mutex _save_lock; // FD-8221

protected:
    SettingsV2() :
            _settings{ std::make_shared<JsonDatabase>() } {}

public:
    virtual ~SettingsV2() = default;

    static SettingsV2 *GlobalSettings() {
        static SettingsV2 settings;
        return &settings;
    }

    /* FD-8193: the DLP normalisation touches only what the write carries. It used to build `dlp`
     * from scratch whatever the source was, so a write without a `dlp` section -- a storage
     * refresh, a forensic-only save -- stored `regex.regexlist: []` and the default hit limit over
     * the operator's (or Central Management's) list and limit. Settings writes merge; a section the
     * source does not carry is not being written, and must come out of here not carried either. */
    json11::Json InterceptSettings(json11::Json::object settings) {
        if (const auto found = settings.find("dlp"); found != settings.end()) {
            auto dlp = found->second.object_items();
            if (const auto regex_found = dlp.find("regex"); regex_found != dlp.end() && regex_found->second["regexlist"].is_array()) {
                auto regex = regex_found->second.object_items();
                json11::Json::array modified_regex_list;
                const std::string prefix = ".^";
                for (const auto &item : regex["regexlist"].array_items()) {
                    std::string value = item["value"].string_value();
                    if (value.rfind(prefix, 0) == 0) {
                        value = value.substr(prefix.length());
                    }

                    json11::Json::object regex_item{
                        { "allow", false },
                        { "certainty", int(DefaultCertainty::HIGH) },
                        { "keywords", "" },
                        { "name", item["name"].string_value() },
                        { "redact", false },
                        { "validation.beginning", "" },
                        { "validation.delimiter", "" },
                        { "validation.duplicate", false },
                        { "validation.ending", "" },
                        { "validation.prefix", "" },
                        { "validation.suffix", "" },
                        { "value", value }
                    };
                    modified_regex_list.push_back(regex_item);
                }
                regex["regexlist"] = modified_regex_list;
                dlp["regex"] = regex;
            }
            if (dlp.count("hitlimit") != 0 && (!dlp["hitlimit"].is_number() || dlp["hitlimit"].int_value() == 5)) {
                dlp["hitlimit"] = DLP_OPT_DEFAULT_HITLIMIT;
            }
            settings["dlp"] = dlp;
        }

        {
            std::optional<int32_t> available_space_in_mb = Utils::SafeStoi(Utils::GetTotalSpace("/os", Utils::SizeUnit::Megabytes));
            if (available_space_in_mb.has_value()) {
                int32_t max_disk_usage = 80 * available_space_in_mb.value() / 100;
                json11::Json::object scan = settings["scan"].object_items();
                scan["limit_max_file_size"] = max_disk_usage;
                settings["scan"] = scan;

            } else {
                alwaysLogAsError("Failed to get available space of /os in MB", 0, {});
            }
        }
        {
            std::optional<int32_t> available_space_in_mb = Utils::SafeStoi(Utils::GetAvailableSpace("/os", Utils::SizeUnit::Megabytes));
            int32_t minimum_disk_available = 1536; // 1.5 GB minimum disk space available. FD-4003
            int32_t max_disk_archive_handling_usage = std::max(available_space_in_mb.value_or(0) - minimum_disk_available, 0);
            json11::Json::object archive_handling = settings["archive_handling"].object_items();
            archive_handling["limit_max_file_size"] = max_disk_archive_handling_usage;
            settings["archive_handling"] = archive_handling;
        }

        {
            json11::Json::object engine_policy = settings["engine_policy"].object_items();
            json11::Json::object engine_outdated_number = engine_policy["engine_outdated_number"].object_items();
            json11::Json::object license_advance = engine_outdated_number["ADV"].object_items();
            license_advance["max"] = 8;
            engine_outdated_number["ADV"] = license_advance;
            json11::Json::object license_enterprise = engine_outdated_number["ENT"].object_items();
            license_enterprise["max"] = 6;
            engine_outdated_number["ENT"] = license_enterprise;
            engine_policy["engine_outdated_number"] = engine_outdated_number;
            settings["engine_policy"] = engine_policy;
        }
        return settings;
    }

    void LoadSettings() {
        // To make old settings compatible with new version
        auto CleanOldSettings = [](json11::Json::object &settings) {
            // Clean archive_engine settings to avoid issues caused by config structure changes
            if (settings.find("archive_engine") != settings.end()) {
                auto old_config = settings["archive_engine"]["config"].object_items();
                json11::Json::object new_config{
                    { "cli_extraction", old_config["cli_extraction"].bool_value() },
                    { "cli_extraction.cli_file_path", old_config["cli_extraction.cli_file_path"].string_value() },
                    { "gpg_asymmetric_enable", old_config["gpg_asymmetric_enable"].bool_value() },
                    { "gpg_asymmetric_enable.gpg_homedir", old_config["gpg_asymmetric_enable.gpg_homedir"].string_value() },
                    { "gpg_path", old_config["gpg_path"].string_value() },
                    { "log_level", old_config["log_level"].string_value() }
                };
                settings["archive_engine"] = json11::Json::object{ { "config", new_config } };
            }
            // Add more cleaning steps here if needed in future
            logWrite(LogLevel::info, 0, "Cleaned settings", settings);
        };

        // load settings.json file
        std::string error{};
        json11::Json::object settings = LoadPersistedSettings(error);
        // Before the Merge below, which would otherwise fill in the default instead.
        mdd::SeedFiletypeAnalysisFromArchive(settings);
        settings = JsonDatabase::Merge(settings, InterceptSettings(DefaultSettings().object_items()).object_items());
        CleanOldSettings(settings);
        // A null/missing dlp.hitlimit persisted from older builds wins over the default in the
        // Merge above (the "==5" migration runs on the default only), so coerce it back here.
        {
            auto dlp = settings["dlp"].object_items();
            if (!dlp["hitlimit"].is_number()) {
                dlp["hitlimit"] = DLP_OPT_DEFAULT_HITLIMIT;
                settings["dlp"] = dlp;
            }
        }
        // FD-6501: settings.json is preserved across self-upgrade, so the merged
        // general.version can be stale (the persisted value wins over the default).
        // Always refresh it from the installed package version on boot.
        auto general = settings["general"].object_items();
        general["version"] = Utils::GetMddVersion();
        settings["general"] = general;
        if (const auto drive_serial = Utils::GetDriveSerialNumberAndMpoint().first; !drive_serial.empty()) {
            settings["serial_number"] = drive_serial;
        }
        MigrateQuickScanSettingsKey(settings);
        /* FD-7929: Configuration owns these. A copy here -- a Central Management apply from a
         * build that merged them through -- is read by nothing and would be published back to CM
         * as if it were the device's. */
        settings.erase(mdd::vault::kVaultServersKey);
        settings.erase(mdd::kLogLevelSettingsKey);
        if (settings.find(kSmartScanSettingsKey) == settings.end() || !settings[kSmartScanSettingsKey].is_object() || settings[kSmartScanSettingsKey].object_items().empty()) {
            const auto legacy = Configuration::Instance()->TakeLegacyQuickScanSettings();
            if (legacy.is_object() && !legacy.object_items().empty()) {
                settings[kSmartScanSettingsKey] = legacy.object_items();
            }
        }
        settings.erase(kLegacyQuickScanSettingsKey);
        _settings->Replace(std::move(settings));
        Save(); // save clean settings
    }

protected:
    Json::object InternalGetSettings() { return _settings->Get().object_items(); }
    bool InternalSetSettings(SettingsComponent /*comp*/, Json source) {
        if (_settings->MergeJson(InterceptSettings(source.object_items()))) {
            Save();
            return true;
        }

        return false;
    }

    void InternalUpdateSettings(const std::function<void(json11::Json::object &)> &mutate) {
        _settings->Update(mutate);
        Save();
    }

    /* FD-8195 -- WHAT A WRITE WOULD LEAVE, WITHOUT MAKING IT. Exactly the transformation
     * InternalSetSettings applies (intercept, then merge over the stored document), so a guard that
     * judges this result judges what would really be stored -- including the DLP regex reshaping a
     * resent, unchanged list goes through. */
    Json::object InternalPreviewSettings(Json source) {
        return JsonDatabase::Merge(InterceptSettings(source.object_items()).object_items(), _settings->Get().object_items());
    }

    /* The document, wholesale -- a revert to defaults, which a merge cannot express because a merge
     * never removes a key. */
    void InternalReplaceSettings(Json source) {
        _settings->Replace(InterceptSettings(source.object_items()));
        Save();
    }

    Json::object InternalDefaultSettings() {
        return InterceptSettings(DefaultSettings().object_items()).object_items();
    }

    bool InternalApplyFromCentralManagement(Json source) {
        if (_settings->MergeJson(InterceptSettings(source.object_items()))) {
            Save();
            return true;
        }

        return false;
    }

private:
    json11::Json DefaultSettings() {
        auto deploymentId = Utils::GetDeploymentId();
        auto sha256Hex = [](const std::string &input) {
            return SimpleWeb::Crypto::to_hex_string(SimpleWeb::Crypto::sha256(input));
        };
        return json11::Json::object{
            { deploymentId, sha256Hex(deploymentId + sha256Hex(deploymentId)) },
            { "serial_number", Utils::GetDriveSerialNumberAndMpoint().first },
            { "system_policy", json11::Json::object{ { "version_outdated", json11::Json::object{ { "enable", false }, { "days", 90 } } }, { "enforce_engines_ready", false } } },
            { "engine_policy", json11::Json::object{ { "engine_outdated_days", 14 }, { "engine_outdated_number", json11::Json::object{ { "ADV", json11::Json::object{ { "min", 0 }, { "input", 0 }, { "max", 8 } } }, { "ENT", json11::Json::object{ { "min", 0 }, { "input", 0 }, { "max", 6 } } }, { "PRO", json11::Json::object{ { "min", 0 }, { "input", 0 }, { "max", 3 } } } } } } },
            { "coo", json11::Json::object{ { "enable", false }, { "active", false }, { "forbidden_list", json11::Json::array() } } },
            // FD-2454: in-place quarantine after a scan. `auto` quarantines every detection;
            // without it the user picks the files before the report is written.
            { "quarantine", json11::Json::object{ { "enable", false }, { "auto", false } } },
            { mdd::kFiletypeAnalysisSettingsKey, json11::Json::object{ { "enable", true } } },
            /* FD-8026: only the enrollment CONFIGURATION, the managed preferences and the device's
             * min_cm_version are seeded. The enrollment record (`enrollment`) is EnrollmentStore's
             * and is created on first load; the old flat keys (`is_managed`, `enrollment_status`,
             * `protocol_kind`, `last_seen`, `last_config_import`) are retired -- seeding them here
             * would put them back on every boot through the defaults merge. See
             * OCM/model/CentralMgmtSchema.h. */
            { "central_mgmt", json11::Json::object{
                                      { "registration_code", "" },
                                      { "url", "" },
                                      { "update_from_cm", json11::Json::object{ { "engine_update", false }, { "drive_update", false } } },
                                      { "auto_sync_report_after_scan", false },
                                      { "auto_sync_settings", false },
                                      { "min_cm_version", "" },
                              } },
            { "general", json11::Json::object{ { "language", "en" }, { "keyboard", "en" }, { "version", Utils::GetMddVersion() }, { "sample_sharing", false }, { "sample_sharing_apikey", "" }, { "eula_accepted", false } } }, { "scan", json11::Json::object{ { "max_file_size", 200 }, // Max File scan size in MBs
                                                                                                                                                                                                                                                  { "global_scan_timeout", 120 }, // Mins
                                                                                                                                                                                                                                                  { "per_engine_scan_timeout", 15 }, // Mins
                                                                                                                                                                                                                                                  { "external_scanner_timeout", 15 }, { "diff_scan", false }, { "days", 3 }, { "device_type", Utils::get_device_type() },
                                                                                                                                                                                                                                                  /* FD-5530: lets the operator drop one file that is holding a scan up, from the
                                                                                                                                                                                                                                                   * live in-progress list. Off by default -- it is a deliberate weakening of the
                                                                                                                                                                                                                                                   * scan, so it has to be turned on knowingly. The reasons are the fixed set the
                                                                                                                                                                                                                                                   * Skip dialog offers: a dropdown rather than free text so a report's skip
                                                                                                                                                                                                                                                   * reasons stay comparable across operators and across scans. Five slots,
                                                                                                                                                                                                                                                   * matching the settings form; blank ones are simply not offered. */
                                                                                                                                                                                                                                                  { "operator_skip_files", false }, { "operator_skip_reasons", json11::Json::array{ "", "", "", "", "" } } } },
            { "scan_results_settings", json11::Json::object{
                                               { "bios_vulnerabilities", true },
                                               { "cancelled_scans", true },
                                               /* Files the SYSTEM could not scan -- an encrypted archive, a file over the
                                                * size limit, a read error. Named `skipped_files` on the wire since before
                                                * the operator kind existed; the UI now labels it "System Skipped Files". */
                                               { "skipped_files", true },
                                               /* FD-5530: files the OPERATOR chose to skip mid-scan. Default false, unlike
                                                * every other entry here: the operator skipped these knowingly, having been
                                                * told what it means, so treating that decision as evidence the device is
                                                * unsafe would be arguing with them. Kept separate from `skipped_files`
                                                * precisely so the two can be answered differently. */
                                               { "operator_skipped_files", false },
                                       } },
            { "vulnerability", json11::Json::object{ { "enable", false }, { "active", false }, { "severity", "IMPORTANT" }, //  'LOW', 'MODERATE', 'IMPORTANT', 'CRITICAL', 'NOT_AVAILABLE', 'UNKNOWN'
                                       { "timeout_scanning", 1 } } },
            { "license", json11::Json::object{ { "first_activation", true }, { "license_type", "" }, { "product_name", "" }, { "expiration", 0 }, { "deployment_id", "" }, { "activation_key", "" } } }, { "archive_handling", json11::Json::object{ { "enable", ARCHIVE_OPT_DEFAULT_ACTIVE }, { "extract_office", ARCHIVE_OPT_DEFAULT_EXTRACT_OFFICE }, { "extract_task_failed", ARCHIVE_OPT_DEFAULT_EXTRACT_TASK_FAILED }, { "extract_task_failed.extracted_partially", ARCHIVE_OPT_DEFAULT_EXTRACTED_PARTIALLY }, { "max_recursion_level", ARCHIVE_OPT_DEFAULT_MAX_RECURSION_LEVEL }, { "max_number_files", ARCHIVE_OPT_DEFAULT_MAX_NUM_FILES }, { "max_size_files", ARCHIVE_OPT_DEFAULT_MAX_FILES_SIZE }, { "scan_archive", ARCHIVE_OPT_DEFAULT_SCAN_ARCHIVE }, { "extract_office", ARCHIVE_OPT_DEFAULT_EXTRACT_OFFICE }, { "timeout", ARCHIVE_OPT_DEFAULT_TIME_OUT }, { "skipped_extraction.file_type", ARCHIVE_OPT_DEFAULT_SKIPPED_EXTRACTION_FILE_TYPE } } }, { "dlp", json11::Json::object{ { "interrupt", true }, { "hitlimit", DLP_OPT_DEFAULT_HITLIMIT }, { "active", DLP_ENG_DEFAULT_ACTIVE }, { "enable", DLP_OPT_DEFAULT_ENABLE }, { "certainty_threshold", DLP_OPT_DEFAULT_CERTAINTY }, { "timeout", DLP_OPT_DEFAULT_TIMEOUT }, { "nameformat", DLP_OPT_DEFAULT_NAMEFORMAT }, { "detect", json11::Json::object{ { "enable", DLP_OPT_DEFAULT_DETECT }, { "certainty_threshold", static_cast<int32_t>(MDCoreCertaintyThreshold::HIGH) }, { "ssn", DLP_OPT_DEFAULT_DETECT_SSN }, { "ccn", DLP_OPT_DEFAULT_DETECT_CCN }, { "ipv4", DLP_OPT_DEFAULT_DETECT_IPV4 }, { "cidr", DLP_OPT_DEFAULT_DETECT_CIDR }, { "context", DLP_OPT_DEFAULT_DETECT_CONTEXT } } }, { "regex", json11::Json::object{ { "enable", DLP_OPT_DEFAULT_REGEX }, { "regexlist", json11::Json::array{} } } } } }, { "reports", json11::Json::object{ { "remove_report_after_sync", false }, { "report_path", "/data/reports/" }, { "cm_server", "" }, { "formats", json11::Json::object{ { "json", true }, { "text", true }, { "pdf", true }, { "csv", true }, { "clean_file_report", false } } } } }, { "storage", json11::Json::object{ { "space_used", 0 }, { "total_space", 0 }, { "percent", 0 } } }, { "autoUpdateSystemTime", true }, { "archive_engine", json11::Json::object{
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                      /* [GET] http://localhost:8008/admin/engine/7z_17_linux/config */
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                      { "config", json11::Json::object{ { "cli_extraction", false }, { "cli_extraction.cli_file_path", "" }, { "gpg_asymmetric_enable", false }, { "gpg_asymmetric_enable.gpg_homedir", "" }, { "gpg_path", "" }, { "log_level", "info" } } },
                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                              } },
            { "forensic_collection", json11::Json::object{
                                             { "artifacts", json11::Json::object{
                                                                    { "browserHistory", true },
                                                                    { "eventLogs", true },
                                                                    { "jumpLists", true },
                                                                    { "ntfs", true },
                                                                    { "prefetch", true },
                                                                    { "quarantine", true }, // FD-8155
                                                                    { "recycleBin", true },
                                                                    { "registry", true },
                                                                    { "selected_directories", false },
                                                            } },
                                             { "target_directories", json11::Json::array{} },
                                     } },
            { "smart_scan", DefaultSmartScanSettings() }
        };
    }

    Json Load(std::string path, std::string &error) const {
        std::ifstream stream(path);
        std::stringstream buffer;
        buffer << stream.rdbuf();
        auto data = Json::parse(buffer.str(), error);
        stream.close();
        return error.empty() ? std::move(data) : Json();
    }

    /* FD-7831: settings.json carries the Central Management enrollment. This used to open the
     * live file with trunc and close it without fsync, so a reboot or an unplug before writeback
     * left it NUL-filled or half-written -- and the loader then fell back to defaults, dropping
     * the Drive back to "not_enrolled" after a successful enrollment. The data partition is
     * NTFS-over-FUSE on a device users physically unplug, so the write is staged and published
     * durably (Utils::WriteFileDurably). */
    void Save() const {
        // FD-8221: concurrent saves shared settings.json.tmp, and an older snapshot could land last.
        std::lock_guard lock(_save_lock);
        Utils::WriteFileDurably(NORMAL_SETTINGS_FILE, _settings->Get().dump());
    }

    /* FD-7831: the durable Save() above is what keeps settings.json intact across a reboot, so
     * this only has to report the damage when it still happens. No sidecar copy is kept: a .bak
     * or a .corrupt beside settings.json is not on cleanup_drive_data()'s keep list (Utils.h) and
     * would be deleted at the top of the next RunMdd anyway, and renaming the primary away would
     * hand DTK's SetExistSettingsBefore() a missing file on the boot after that. So the damaged
     * file is left in place and log loudly: LoadSettings() merges defaults over the gap and
     * Save()s them straight back over it, which costs the Central Management enrollment, and
     * this error line is the only trace of that left in the support package. */
    json11::Json::object LoadPersistedSettings(std::string &error) const {
        auto settings = Load(NORMAL_SETTINGS_FILE, error).object_items();
        if (error.empty()) {
            return settings;
        }

        /* A missing settings.json is a first boot, not a fault: Load() reports a parse error for
         * the empty stream too, so only complain when the file is actually there. */
        std::error_code existsEc;
        if (fs::exists(NORMAL_SETTINGS_FILE, existsEc)) {
            alwaysLogAsError("settings.json could not be parsed - starting from defaults, enrollment must be redone", 0,
                    json11::Json::object({ { "path", std::string{ NORMAL_SETTINGS_FILE } }, { "error", error } }));
        }
        return settings;
    }
};
