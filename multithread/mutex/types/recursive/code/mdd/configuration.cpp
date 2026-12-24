#include "configuration.h"

Configuration *Configuration::Instance() {
    static Configuration instance(CONFIGURATION_FILE);
    return &instance;
}

void Configuration::Init() {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    if (!fs::exists(CONFIGURATION_ROOT)) {
        fs::create_directories(CONFIGURATION_ROOT);
    }

    LoadConfig();
}

void Configuration::SaveToFile() const {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    /* FD-7929: durable, like settings.json (FD-7831). Central Management now writes MFT API keys
     * here unattended, and an in-place truncate interrupted by an unplug would lose them along with
     * everything else this file holds. */
    Utils::WriteFileDurably(_configPath, json11::Json(_configuration).dump());
}

void Configuration::LoadConfig() {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    ifstream stream(_configPath);
    stringstream buffer;
    buffer << stream.rdbuf();
    std::string err;
    auto parsedConfig = json11::Json::parse(buffer.str(), err);

    if (err.size() > 0) {
        alwaysLogAsError(simple_format("Could not parse configuration.json file! Contents: % ,default configuration will be used", buffer.str()), 0, {});
    }

    _configuration = Validate(parsedConfig.object_items());
    SaveToFile();
}

bool Configuration::IsSmartScan() const {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    if (_configuration.find("scan_mode") != _configuration.end()) {
        return (_configuration.at("scan_mode").int_value() == static_cast<int>(ScanMode::SMART_SCAN));
    }
    return false;
}

bool Configuration::IsStop() const {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    if (_configuration.find("restoration") != _configuration.end()) {
        auto restoration = _configuration.at("restoration").object_items();
        if (restoration.find("stop") != restoration.end()) {
            return restoration.at("stop").bool_value();
        }
    }
    return false;
}

void Configuration::Stop(bool stop) {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    _configuration["restoration"] = json11::Json::object{ { "stop", stop } };
    this->SaveToFile();
}

void Configuration::SetScanMode(int scanMode) {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    _configuration["scan_mode"] = scanMode;
    this->SaveToFile();
}

void Configuration::SetEngineBaseHw(bool engine_base_hw) {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    _configuration["engine_base_hw"] = engine_base_hw;
    this->SaveToFile();
}

bool Configuration::GetEngineBaseHw() const {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    if (_configuration.find("engine_base_hw") != _configuration.end()) {
        return _configuration.at("engine_base_hw").bool_value();
    }
    return false;
}

std::string Configuration::ScanMode() const {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    if (_configuration.find("scan_mode") != _configuration.end()) {
        return ScanModeMap.at(_configuration.at("scan_mode").int_value());
    }
    return "";
}

void Configuration::InterruptReadyToScan(bool interrupt) {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    _configuration["interrupt_ready_to_scan"] = interrupt;
    this->SaveToFile();
}

bool Configuration::ReadyToScanInterrupted() const {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    if (_configuration.find("interrupt_ready_to_scan") != _configuration.end()) {
        return _configuration.at("interrupt_ready_to_scan").bool_value();
    }
    return false;
}

void Configuration::SetEngineList(const json11::Json::array &engine_list) {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    _configuration["engine_list"] = engine_list;
    this->SaveToFile();
}

json11::Json Configuration::GetEngineList() const {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    if (_configuration.find("engine_list") != _configuration.end()) {
        return _configuration.at("engine_list").array_items();
    }
    return {};
}

bool Configuration::IsSelectiveEngine(const std::string &eng_id) const {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    if (_configuration.find("engine_list") != _configuration.end()) {
        auto engine_list = _configuration.at("engine_list").array_items();
        auto iter = std::find_if(engine_list.cbegin(), engine_list.cend(), [&eng_id](const auto &engine) -> bool {
            return (engine["eng_id"].string_value() == eng_id);
        });

        if (iter != engine_list.cend()) {
            return (*iter)["selective"].bool_value();
        }
    }
    return false;
}

bool Configuration::GetSkippedEula() const {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    if (_configuration.find("general_settings") != _configuration.end()) {
        auto general_settings = _configuration.at("general_settings").object_items();
        if (general_settings.find("skipped_eula") != general_settings.end()) {
            return general_settings.at("skipped_eula").bool_value();
        }
    }
    return false;
}

void Configuration::SetSkippedEula(bool skip) {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    json11::Json::object general_settings = _configuration["general_settings"].object_items();
    general_settings["skipped_eula"] = skip;
    _configuration["general_settings"] = general_settings;
    this->SaveToFile();
}

bool Configuration::SetLowHardware(bool lowhardware) {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    json11::Json::object general_settings = _configuration["general_settings"].object_items();
    general_settings["low_hardware"] = lowhardware;
    _configuration["general_settings"] = general_settings;
    this->SaveToFile();
    return true;
}

bool Configuration::IsLowHardware() const {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    if (_configuration.find("general_settings") != _configuration.end()) {
        auto general_settings = _configuration.at("general_settings").object_items();
        if (general_settings.find("low_hardware") != general_settings.end()) {
            return general_settings.at("low_hardware").bool_value();
        }
    }
    return false;
}

bool Configuration::DoesExclude(std::string engine_id) {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    json11::Json::array engines = _configuration["exclude"].array_items();
    if (engines.empty()) {
        return false;
    }
    toLower(engine_id);
    for (auto &element : engines) {
        std::string engine = element.string_value();
        toLower(engine);
        if (engine.find(engine_id) != std::string::npos) {
            return true;
        }
    }
    return false;
}
void Configuration::MergeConfiguration(json11::Json::object from) {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    _configuration = MergeConfig(from, _configuration);
    this->SaveToFile();
}

void Configuration::RemoveOcmInstance() {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    _configuration.erase("central_mgmt");
    this->SaveToFile();
}

json11::Json::object Configuration::GetOcmInstance() const {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    if (_configuration.find("central_mgmt") != _configuration.end()) {
        return _configuration.at("central_mgmt").object_items();
    }
    return json11::Json::object{};
}

bool Configuration::ReplaceVaultServers(const json11::Json::array &servers) {
    json11::Json::array unverified;
    {
        std::lock_guard<std::recursive_mutex> lock(_mutex);
        const auto current = GetVaultServers();
        json11::Json::array next;
        next.reserve(servers.size());
        for (const auto &server : servers) {
            auto entry = mdd::vault::ConfigurationOf(server);
            const auto &url = entry[mdd::vault::kServerUrl].string_value();
            const auto &apikey = entry[mdd::vault::kServerApiKey].string_value();
            const auto known = std::find_if(current.begin(), current.end(), [&url, &apikey](const json11::Json &stored) {
                return mdd::vault::IsSameServer(stored, url, apikey);
            });
            entry[mdd::vault::kServerLoggedIn] = known != current.end() && (*known)[mdd::vault::kServerLoggedIn].bool_value();
            if (known != current.end() && (*known)[mdd::vault::kServerLastSeen].is_number()) {
                entry[mdd::vault::kServerLastSeen] = (*known)[mdd::vault::kServerLastSeen];
            }
            if (known == current.end()) {
                unverified.push_back(entry);
            }
            next.push_back(std::move(entry));
        }
        if (next == current) {
            return false;
        }
        _configuration[mdd::vault::kVaultServersKey] = std::move(next);
        SaveToFile();
    }

    if (!unverified.empty()) {
        VaultServersListener listener;
        {
            std::lock_guard<std::mutex> lock(_vault_listener_mutex);
            listener = _vault_listener;
        }
        if (listener) {
            listener(unverified);
        }
    }
    return true;
}

void Configuration::SetVaultServersListener(VaultServersListener listener) {
    std::lock_guard<std::mutex> lock(_vault_listener_mutex);
    _vault_listener = std::move(listener);
}

void Configuration::RecordVaultStatus(const std::vector<mdd::vault::ServerStatus> &statuses) {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    auto servers = GetVaultServers();
    bool changed = false;
    for (auto &server : servers) {
        const auto status = std::find_if(statuses.begin(), statuses.end(), [&server](const mdd::vault::ServerStatus &checked) {
            return mdd::vault::IsSameServer(server, checked.url, checked.apikey);
        });
        if (status == statuses.end()) {
            continue;
        }
        auto entry = server.object_items();
        entry[mdd::vault::kServerLoggedIn] = status->logged_in;
        if (status->last_seen.has_value()) {
            entry[mdd::vault::kServerLastSeen] = static_cast<double>(*status->last_seen);
        }
        if (json11::Json(entry) != server) {
            server = std::move(entry);
            changed = true;
        }
    }
    if (changed) {
        _configuration[mdd::vault::kVaultServersKey] = std::move(servers);
        SaveToFile();
    }
}

// void Configuration::SaveWorkflowBaseline(json11::Json workflow_baseline){
void Configuration::SaveWorkflowBaseline(std::string workflowUuid, std::string reportName) {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    auto editConf = _configuration["baseline"].object_items();
    editConf[workflowUuid] = reportName;
    _configuration["baseline"] = editConf;
    this->SaveToFile();
}

void Configuration::SaveWorkflowBaseline(json11::Json::object baseline_reports) {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    _configuration["baseline"] = baseline_reports;
    this->SaveToFile();
}

std::string Configuration::GetBaseLineRptOfWorkflow(std::string workflow_id) const {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    if (_configuration.find("baseline") != _configuration.end()) {
        auto baselineObj = _configuration.at("baseline").object_items();
        if (baselineObj.find(workflow_id) != baselineObj.end()) {
            return baselineObj.at(workflow_id).string_value();
        }
    }
    return std::string{};
}

void Configuration::DeleteBaseline(const std::string &workflow_id) {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    auto baselineObj = _configuration["baseline"].object_items();
    baselineObj.erase(workflow_id);
    _configuration["baseline"] = baselineObj;
    this->SaveToFile();
}

json11::Json::array Configuration::GetVaultServers() const {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    if (_configuration.find(mdd::vault::kVaultServersKey) != _configuration.end()) {
        return _configuration.at(mdd::vault::kVaultServersKey).array_items();
    }
    return json11::Json::array{};
}

json11::Json Configuration::TakeLegacyQuickScanSettings() {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    const auto it = _configuration.find("quick_scan");
    if (it == _configuration.end()) {
        return json11::Json::object{};
    }
    const auto legacy = it->second;
    _configuration.erase("quick_scan");
    SaveToFile();
    return legacy;
}

void Configuration::SetScanOptions(const json11::Json &scan_options) {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    _configuration["scan_options"] = scan_options;
    this->SaveToFile();
}

json11::Json Configuration::GetScanOptions() const {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    if (_configuration.find("scan_options") != _configuration.end()) {
        return _configuration.at("scan_options").object_items();
    }
    return json11::Json::object{ { "useBootSector", false }, { "useCOO", false }, { "useFirmware", false } };
}

json11::Json Configuration::GetPredefinedPathsData() const {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    // Parse the raw _data string directly — compile-time predefined path tree.
    std::string err;
    auto parsed = json11::Json::parse(_data, err);
    if (!err.empty() || !parsed.is_array()) {
        alwaysLogAsError("GetPredefinedPathsData: parse error", 0, err);
        return json11::Json::array{};
    }
    return parsed;
}

json11::Json Configuration::GetVault(const std::string &url, const std::string &apikey) const {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    if (_configuration.find(mdd::vault::kVaultServersKey) == _configuration.end())
        return json11::Json();
    auto vaults = _configuration.at(mdd::vault::kVaultServersKey).array_items();
    auto iter = std::find_if(vaults.begin(), vaults.end(), [&url, &apikey](const json11::Json &ele) {
        return mdd::vault::IsSameServer(ele, url, apikey);
    });
    if (vaults.end() != iter)
        return (*iter);
    return json11::Json();
}

json11::Json Configuration::GetWorkflowBaseline() const {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    if (_configuration.find("baseline") != _configuration.end()) {
        return _configuration.at("baseline");
    }
    return json11::Json{};
}

Configuration::Configuration(std::string inputPath) {
    _configPath = inputPath;
    Init();
}

json11::Json::object Configuration::DefaultConfiguration() const {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    return json11::Json::object{
        { "auto_pilot", json11::Json::object{ { "enable", false }, { "duration", 2 }, { "navigation", false }, { "triggered_scan", false }, { "scan_type", AutorunScanTypeFull } } },
        { "scan_mode", static_cast<int>(ScanMode::CUSTOM_SCAN) },
        { "baseline", json11::Json::object{} },
        { "exclude", json11::Json::array{} },
        { "general_settings", json11::Json::object{ { "log_level", static_cast<int>(LogSettingLevel::Default) }, //FD-3758
                                      { "low_hardware", false }, { "skipped_eula", false } } },
        { "scan_options", json11::Json::object{ { "useBootSector", false }, { "useCOO", false }, { "useFirmware", false } } },
        { "restoration", json11::Json::object{ { "stop", false } } },
        { "interrupt_ready_to_scan", false },
        { "engine_base_hw", false }
    };
}

json11::Json Configuration::DefaultAutoPilotSettings() const {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    return json11::Json::object{ { "enable", false }, { "duration", 2 }, { "navigation", false }, { "triggered_scan", false }, { "scan_type", AutorunScanTypeFull } };
}

json11::Json::object Configuration::Validate(json11::Json::object configuration) {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    return MergeConfig(configuration, DefaultConfiguration());
}

json11::Json::object Configuration::MergeConfig(json11::Json::object from, json11::Json::object to) {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    for (auto &element : from) {
        if (element.first == "exclude") {
            // get both exclude engine name in 2 configs
            std::set<json11::Json> excludeEng_s;
            auto excludeTo = to[element.first].array_items();
            auto excludeFrom = element.second.array_items();
            excludeEng_s.insert(excludeFrom.begin(), excludeFrom.end());
            excludeEng_s.insert(excludeTo.begin(), excludeTo.end());
            to[element.first] = json11::Json::array(excludeEng_s.begin(), excludeEng_s.end());
        } else if (element.first == "general_settings") {
            // element.second must be a json object
            to[element.first] = MergeConfig(element.second.object_items(), to[element.first].object_items());
        } else {
            if (to.end() == to.find(element.first)) {
                to.insert(element);
            } else {
                to[element.first] = element.second;
            }
        }
    }
    return to;
}

bool Configuration::NoAvEnginesSelected() const {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    if (_configuration.find("engine_list") != _configuration.end()) {
        auto engine_list = _configuration.at("engine_list").array_items();
        auto iter = std::find_if(engine_list.cbegin(), engine_list.cend(), [](const auto &engine) -> bool {
            return engine["selective"].bool_value();
        });

        return (iter == engine_list.cend());
    }
    return true;
}

void Configuration::SetAutopilot(const json11::Json &autopilot) {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    _configuration["auto_pilot"] = autopilot.object_items();
    this->SaveToFile();
}

json11::Json Configuration::GetAutopilot() const {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    if (_configuration.find("auto_pilot") != _configuration.end()) {
        return _configuration.at("auto_pilot").object_items();
    }
    return DefaultAutoPilotSettings();
}

void Configuration::SetNavigation(bool navigation) {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    if (_configuration.find("auto_pilot") != _configuration.end()) {
        auto auto_pilot = _configuration.at("auto_pilot").object_items();
        auto_pilot["navigation"] = navigation;
        _configuration["auto_pilot"] = auto_pilot;
    } else {
        _configuration["auto_pilot"] = json11::Json::object{ { "enable", false }, { "duration", 2 }, { "navigation", navigation }, { "triggered_scan", false }, { "scan_type", AutorunScanTypeFull } };
    }

    this->SaveToFile();
}

bool Configuration::GetNavigation() const {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    if (_configuration.find("auto_pilot") != _configuration.end()) {
        auto auto_pilot = _configuration.at("auto_pilot").object_items();
        if (auto_pilot.find("navigation") != auto_pilot.end()) {
            return auto_pilot["navigation"].bool_value();
        }
    }
    return false;
}

void Configuration::SetDuration(int duration) {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    if (_configuration.find("auto_pilot") != _configuration.end()) {
        auto auto_pilot = _configuration.at("auto_pilot").object_items();
        auto_pilot["duration"] = duration;
        _configuration["auto_pilot"] = auto_pilot;
    } else {
        _configuration["auto_pilot"] = json11::Json::object{ { "enable", false }, { "duration", duration }, { "navigation", false }, { "triggered_scan", false }, { "scan_type", AutorunScanTypeFull } };
    }

    this->SaveToFile();
}

int Configuration::GetDuration() const {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    if (_configuration.find("auto_pilot") != _configuration.end()) {
        auto auto_pilot = _configuration.at("auto_pilot").object_items();
        if (auto_pilot.find("duration") != auto_pilot.end()) {
            return auto_pilot["duration"].int_value();
        }
    }
    return 2;
}

int Configuration::GetLogLevel() const { //FD-3758
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    if (_configuration.find("general_settings") != _configuration.end()) {
        auto general_settings = _configuration.at("general_settings").object_items();
        if (general_settings.find("log_level") != general_settings.end()) {
            return general_settings["log_level"].int_value();
        }
    }
    return static_cast<int>(LogSettingLevel::Default);
}

void Configuration::SetLogLevel(int log_level) { //FD-3758
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    if (_configuration.find("general_settings") != _configuration.end()) {
        //_configuration["log_level"] = log_level;
        auto general_settings = _configuration.at("general_settings").object_items();
        general_settings["log_level"] = log_level;
        _configuration["general_settings"] = general_settings;
    } else {
        return;
    }
    this->SaveToFile();
}

bool Configuration::GetOutdated() const {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    return _outdated;
}
void Configuration::SetOutdated(bool value) {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    _outdated = value;
}

/* FD-7386: DTK-provisioned hash allowlist.
 * The section is absent on every existing device, so each getter has to stand on its own
 * default -- "on, at the standard path" -- and the file's presence is what actually decides
 * whether an import happens. MergeConfig keeps top-level sections it does not know, so the
 * section survives a reload once written. */
bool Configuration::IsWhitelistImportEnabled() const {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    if (_configuration.find("whitelist") != _configuration.end()) {
        auto whitelist = _configuration.at("whitelist").object_items();
        if (whitelist.find("enable") != whitelist.end()) {
            return whitelist.at("enable").bool_value();
        }
    }
    return true;
}

std::string Configuration::GetWhitelistPath() const {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    if (_configuration.find("whitelist") != _configuration.end()) {
        auto whitelist = _configuration.at("whitelist").object_items();
        if (const auto path = whitelist.find("path"); path != whitelist.end() && !path->second.string_value().empty()) {
            return path->second.string_value();
        }
    }
    return DEFAULT_WHITELIST_FILE;
}

std::string Configuration::GetImportedWhitelistHash() const {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    if (_configuration.find("whitelist") != _configuration.end()) {
        auto whitelist = _configuration.at("whitelist").object_items();
        if (whitelist.find("imported_sha256") != whitelist.end()) {
            return whitelist.at("imported_sha256").string_value();
        }
    }
    return {};
}

int64_t Configuration::GetImportedWhitelistMtime() const {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    if (_configuration.find("whitelist") != _configuration.end()) {
        auto whitelist = _configuration.at("whitelist").object_items();
        if (whitelist.find("imported_mtime") != whitelist.end()) {
            return static_cast<int64_t>(whitelist.at("imported_mtime").number_value());
        }
    }
    return 0;
}

int64_t Configuration::GetImportedWhitelistSize() const {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    if (_configuration.find("whitelist") != _configuration.end()) {
        auto whitelist = _configuration.at("whitelist").object_items();
        if (whitelist.find("imported_size") != whitelist.end()) {
            return static_cast<int64_t>(whitelist.at("imported_size").number_value());
        }
    }
    return 0;
}

void Configuration::SetImportedWhitelist(const std::string &hash, int64_t mtime, int64_t size) {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    json11::Json::object whitelist = _configuration["whitelist"].object_items();
    whitelist["imported_sha256"] = hash;
    // Doubles in json11; seconds and bytes are far inside the 2^53 they represent exactly.
    whitelist["imported_mtime"] = static_cast<double>(mtime);
    whitelist["imported_size"] = static_cast<double>(size);
    _configuration["whitelist"] = whitelist;
    this->SaveToFile();
}

void Configuration::ClearImportedWhitelist() {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    json11::Json::object whitelist = _configuration["whitelist"].object_items();
    whitelist.erase("imported_sha256");
    whitelist.erase("imported_mtime");
    whitelist.erase("imported_size");
    _configuration["whitelist"] = whitelist;
    this->SaveToFile();
}

void Configuration::AutomationEnable(bool enable) {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    if (_configuration.find("auto_pilot") != _configuration.end()) {
        auto auto_pilot = _configuration.at("auto_pilot").object_items();
        auto_pilot["enable"] = enable;
        _configuration["auto_pilot"] = auto_pilot;
    } else {
        _configuration["auto_pilot"] = json11::Json::object{ { "enable", enable }, { "duration", 2 }, { "navigation", false }, { "triggered_scan", false }, { "scan_type", AutorunScanTypeFull } };
    }

    this->SaveToFile();
}

bool Configuration::IsAutomationEnable() const {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    if (_configuration.find("auto_pilot") != _configuration.end()) {
        auto auto_pilot = _configuration.at("auto_pilot").object_items();
        if (auto_pilot.find("enable") != auto_pilot.end()) {
            return auto_pilot["enable"].bool_value();
        }
    }
    return false;
}

void Configuration::SetTriggeredScan(bool triggered) {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    if (_configuration.find("auto_pilot") != _configuration.end()) {
        auto auto_pilot = _configuration.at("auto_pilot").object_items();
        auto_pilot["triggered_scan"] = triggered;
        _configuration["auto_pilot"] = auto_pilot;
    } else {
        _configuration["auto_pilot"] = json11::Json::object{ { "enable", false }, { "duration", 2 }, { "navigation", false }, { "triggered_scan", triggered }, { "scan_type", AutorunScanTypeFull } };
    }

    this->SaveToFile();
}

bool Configuration::GetTriggeredScan() const {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    if (_configuration.find("auto_pilot") != _configuration.end()) {
        auto auto_pilot = _configuration.at("auto_pilot").object_items();
        if (auto_pilot.find("triggered_scan") != auto_pilot.end()) {
            return auto_pilot["triggered_scan"].bool_value();
        }
    }
    return false;
}

std::string Configuration::GetAutorunScanType() const {
    std::lock_guard<std::recursive_mutex> lock(_mutex);
    if (_configuration.find("auto_pilot") != _configuration.end()) {
        auto auto_pilot = _configuration.at("auto_pilot").object_items();
        if (auto_pilot["scan_type"].string_value() == AutorunScanTypeSmart) {
            return AutorunScanTypeSmart;
        }
    }
    return AutorunScanTypeFull;
}

bool Configuration::IsSmartScanAutorun() const {
    return GetAutorunScanType() == AutorunScanTypeSmart;
}
