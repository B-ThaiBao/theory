#pragma once

#include "../../xplat/3rdparty/json11/json11.hpp"
#include "../Utils.h"
#include "../vault/VaultServerProfile.h"

#include <functional>
#include <mutex>

namespace fs = std::filesystem;
constexpr const char *CONFIGURATION_ROOT = "/data/configuration";
constexpr const char *CONFIGURATION_FILE = "/data/configuration/configuration.json";
constexpr const char *DEFAULT_SETTINGS = "/data/configuration/default_settings.json";
// FD-8180: the defaults Central Management config slots 2-4 hold when nothing was written to them.
constexpr const char *CM_DEFAULT_SETTINGS = "/data/configuration/cm_default_settings.json";
// FD-8180: the In-Session Scan settings, CM config slot 4 -- the DTK's <drive>\tools\CTR\config\operator_settings.json.
constexpr const char *OPERATOR_SETTINGS = "/data/tools/CTR/config/operator_settings.json";
constexpr const char *PREDEFINED_QUICKPATHS = "/data/configuration/predefined_quick_paths.json";
// FD-7386: where DTK provisions the customer hash allowlist (<drive>/settings/whitelist.csv, which
// the booted device sees here). Overridable via configuration.json's "whitelist" section.
constexpr const char *DEFAULT_WHITELIST_FILE = "/data/settings/whitelist.csv";
/* FD-7810: hashes the allowlist import has written but Central Management has not served back yet
   -- see WhitelistImport.h. Beside configuration.json rather than inside it: it holds up to a
   thousand hashes and Configuration rewrites its whole file on every setter. */
constexpr const char *WHITELIST_PENDING_CM_FILE = "/data/configuration/whitelist_pending_cm.json";

enum class ScanMode {
    FULL_SCAN,
    CUSTOM_SCAN,
    SMART_SCAN = 2, // formerly QUICK_SCAN; customScan payload value unchanged
    WORKFLOW_SCAN,
    SHUTDOWN, // for MVP
};

enum class LogSettingLevel {
    Default = 1, /* INFO (Optimized) */
    Debug = 2 /* DEBUG */
}; //FD-3758 Log Level

const std::unordered_map<int, std::string> ScanModeMap = {
    { static_cast<int>(ScanMode::FULL_SCAN), "FullScan" },
    { static_cast<int>(ScanMode::CUSTOM_SCAN), "CustomScan" },
    { static_cast<int>(ScanMode::SMART_SCAN), "SmartScan" },
    { static_cast<int>(ScanMode::WORKFLOW_SCAN), "WorkflowScan" },
};

const std::unordered_map<int, std::string> LogLevelMap = {
    { static_cast<int>(LogSettingLevel::Default), "info" },
    { static_cast<int>(LogSettingLevel::Debug), "debug" },
};

inline constexpr const char AutorunScanTypeFull[] = "full_scan";
inline constexpr const char AutorunScanTypeSmart[] = "smart_scan";

class Configuration {
private:
#include "../smartscan/predefined_quick_paths.h"
public:
    Configuration(const Configuration &) = delete;
    const Configuration &operator=(Configuration) = delete;

    static Configuration *Instance();
    void LoadConfig();

    bool IsSmartScan() const;
    bool IsStop() const;
    void Stop(bool stop);

    void SetScanMode(int scanMode);
    void SetEngineBaseHw(bool engine_base_hw);
    bool GetEngineBaseHw() const;
    void InterruptReadyToScan(bool interrupt);
    bool ReadyToScanInterrupted() const;
    std::string ScanMode() const;

    void SetEngineList(const json11::Json::array &engine_list);
    json11::Json GetEngineList() const;

    bool GetSkippedEula() const;

    void SetSkippedEula(bool skip);

    bool SetLowHardware(bool lowhardware);

    bool IsLowHardware() const;
    bool IsSelectiveEngine(const std::string &eng_id) const;

    bool DoesExclude(std::string engine_id);
    void MergeConfiguration(json11::Json::object from);
    void RemoveOcmInstance();
    json11::Json::object GetOcmInstance() const;

    /* FD-7929 -- THE MFT INTEGRATIONS, AND THE TWO WAYS THEY CHANGE.
     *
     * Each entry holds configuration (name, url, apikey, expire_time, transfer_as_guest) and
     * runtime status (logged_in, last_seen), and the two have different owners. Configuration is
     * set by an operator -- through the local tab or a Central Management profile -- and is only
     * ever replaced as a whole. Status is learned by checking a server, and only ever recorded
     * against a server that is still configured. Neither operation can do the other's job, which
     * is what stops a validator that started before a profile arrived from writing back the list
     * the profile just replaced.
     *
     * ReplaceVaultServers keeps an entry's status when the entry's (url, apikey) is unchanged, and
     * starts it disconnected otherwise. Returns false, without writing, when nothing changed. */
    bool ReplaceVaultServers(const json11::Json::array &servers);
    /* Told, after a replacement is stored, which servers it introduced -- a new endpoint, or a new
     * key for an old one -- and so have no status yet. The runtime consumer that connects to them
     * (vault::VaultStatusMonitor) is the one listener; an empty function removes it. Called outside
     * this object's lock, on the thread that made the replacement. */
    using VaultServersListener = std::function<void(const json11::Json::array &unverified)>;
    void SetVaultServersListener(VaultServersListener listener);
    /* Statuses for servers that are not configured are ignored. */
    void RecordVaultStatus(const std::vector<mdd::vault::ServerStatus> &statuses);
    json11::Json::array GetVaultServers() const;
    json11::Json TakeLegacyQuickScanSettings();
    void SetScanOptions(const json11::Json &scan_options);
    json11::Json GetScanOptions() const;
    // Returns the hard-coded predefined paths from predefined_quick_paths.h
    json11::Json GetPredefinedPathsData() const;
    json11::Json GetVault(const std::string &url, const std::string &apikey) const;
    void SaveWorkflowBaseline(std::string workflowUuid, std::string reportName);
    void SaveWorkflowBaseline(json11::Json::object baseline_reports);
    std::string GetBaseLineRptOfWorkflow(std::string workflow_id) const;
    json11::Json GetWorkflowBaseline() const;
    void DeleteBaseline(const std::string &workflow_id);
    bool NoAvEnginesSelected() const;
    /* FD-2515: Automation */
    void SetAutopilot(const json11::Json &autopilot);
    json11::Json GetAutopilot() const;
    json11::Json DefaultAutoPilotSettings() const;

    void SetNavigation(bool navigation);
    bool GetNavigation() const;

    void SetDuration(int duration);
    int GetDuration() const;

    void AutomationEnable(bool enable);
    bool IsAutomationEnable() const;

    void SetTriggeredScan(bool triggered);
    bool GetTriggeredScan() const;

    std::string GetAutorunScanType() const;
    bool IsSmartScanAutorun() const;

    int GetLogLevel() const; //FD-3758
    void SetLogLevel(int log_level); //FD-3758

    bool GetOutdated() const;
    void SetOutdated(bool value);

    /* FD-7386 / FD-7810: DTK-provisioned hash allowlist merged into the skip-by-hash list at boot.
       See WhitelistImport.h. */
    bool IsWhitelistImportEnabled() const;
    std::string GetWhitelistPath() const;
    /* What the allowlist file looked like when it was last imported successfully -- its SHA-256,
       mtime (seconds since the epoch) and size -- so an unchanged file is not re-imported on every
       boot, while a file the DTK rewrote with the same bytes is (FD-7907; see WhitelistFileStamp in
       WhitelistImport.h). The hash is empty, and the numbers 0, until the first successful import. */
    std::string GetImportedWhitelistHash() const;
    int64_t GetImportedWhitelistMtime() const;
    int64_t GetImportedWhitelistSize() const;
    void SetImportedWhitelist(const std::string &hash, int64_t mtime, int64_t size);
    // Forgets the record, so the next file at the path is imported whatever it looks like.
    void ClearImportedWhitelist();

private:
    /* FD-7810: `_configuration` is read and rewritten from more than one thread -- the Central
     * Management thread applies settings while a websocket handler answers the UI, and the
     * boot-time allowlist import now records its marker from the session thread. Every one of those
     * paths mutates this object and then rewrites the whole file through SaveToFile, so without a
     * lock they interleave: a lost setting, or a configuration.json truncated by one writer while
     * another is halfway through it.
     *
     * RECURSIVE because the public methods call each other freely (a setter's last act is
     * SaveToFile, and several read through a getter on the way), and re-entering a plain mutex from
     * the same thread is undefined. Nothing here calls out to another subsystem while holding it,
     * so it cannot take part in a lock-order inversion. */
    mutable std::recursive_mutex _mutex;
    /* Its own lock: the listener is called with _mutex released, so it may read this object. */
    std::mutex _vault_listener_mutex;
    VaultServersListener _vault_listener;
    bool _outdated = false;
    std::string _configPath;
    json11::Json::object _configuration;
    Configuration(std::string inputPath);
    void Init();

    json11::Json::object Validate(json11::Json::object configuration);

    json11::Json::object MergeConfig(json11::Json::object from, json11::Json::object to);

    void SaveToFile() const;
    json11::Json::object DefaultConfiguration() const;
};
