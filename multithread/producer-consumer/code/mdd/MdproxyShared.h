#pragma once

#include "../utils/Closer.h"
#ifdef _WIN32
#include "../utils/os_spec/WinUtils.h"
#endif
#include "../utils/json11help.h"
#include "../utils/string_cast.h"
#include "Mdproxy.h"
#include <assert.h>

namespace Oesis {

inline json11::Json::object UninstallWaDriver(Mdproxy &detect) {
    using namespace json11;
    Json::object request{ { "input", Json::object{ { "method", WAAPI_MID_DRIVER_UNINSTALL } } } };

    return detect.invokeSync(request);
}

inline json11::Json::object ConnectWaDriver(Mdproxy &detect) {
    using namespace json11;
    Json::object request{ { "input", Json::object{ { "method", WAAPI_MID_DRIVER_CONNECT } } } };

    return detect.invokeSync(request);
}

inline json11::Json::object EnableAutoBlocking(Mdproxy &detect, bool enable = true) {
    using namespace json11;
    Json::object request{ { "input", Json::object{ { "method", WAAPI_MID_DRIVER_AUTOBLOCK }, { "enable", enable } } } };

    return detect.invokeSync(request);
}

typedef string JobId;

inline Json::object QueryInfectionScanStatusById(Mdproxy &detect, JobId job_id) {
    using namespace json11;
    Json::object request{ { "input", Json::object{ { "method", 180005 }, { "job_id", job_id } } } };
    return detect.invokeSync(request);
}

/* FD-6260: the same query, started but not waited for: the answer comes through the future. For a caller that holds something
 * while it waits (ScanFile::PullData holds the FSM) and so cannot wait for ever on an MD Core that has hung. MD Core hands each
 * finished file's result over once, so the future must be kept until it is ready, not abandoned. */
inline std::future<Json::object> QueryInfectionScanStatusByIdAsync(Mdproxy &detect, JobId job_id) {
    using namespace json11;
    Json::object request{ { "input", Json::object{ { "method", 180005 }, { "job_id", job_id } } } };
    return detect.invokeFuture(request);
}

inline Json::object TriggerGetRunningProcesses(Mdproxy &detect) {
    using namespace json11;
    Json::object request{ { "input", Json::object{ { "method", 180103 } } } };
    return detect.invokeSync(request);
}

inline Json::object GetJobDesc(Mdproxy &detect, JobId job_id) {
    using namespace json11;
    Json::object request{ { "input", Json::object{ { "method", 180102 }, { "job_id", job_id } } } };
    return detect.invokeSync(request);
}

inline Json::object AbortInfectionScanById(Mdproxy &detect, JobId job_id) {
    using namespace json11;
    Json::object request{ { "input", Json::object{ { "method", 180006 }, { "job_id", job_id } } } };
    return detect.invokeSync(request);
}

/* Skip one file of a running scan at the operator's request. `data_id` is the value
 * QueryInfectionScanStatusById reported the file under in `inprogress_tasks`; `reason` is the
 * operator's wording, stored verbatim in the file's result. See
 * JobController::SkipInfectionScanFile for what comes back. */
inline Json::object SkipInfectionScanFile(Mdproxy &detect, JobId job_id, const std::string &data_id,
        const std::string &reason) {
    using namespace json11;
    Json::object request{ { "input", Json::object{ { "method", 180007 }, { "job_id", job_id }, { "data_id", data_id }, { "reason", reason } } } };
    return detect.invokeSync(request);
}

/* FD-8541: hold back a running scan's next files from MD Core for at most `lease_ms`
 * (`paused` true), or let them go again (`paused` false). See JobController::PauseInfectionScanById. */
inline Json::object PauseInfectionScanById(Mdproxy &detect, JobId job_id, bool paused, long long lease_ms) {
    using namespace json11;
    Json::object request{ { "input", Json::object{ { "method", 180008 }, { "job_id", job_id }, { "paused", paused }, { "lease_ms", static_cast<double>(lease_ms) } } } };
    return detect.invokeSync(request);
}

/* FD-8951: the operator's answer to the archive password prompt `request_id` of a running scan: "open" with `archivepwd`
 * (the password as MD Core takes it, percent-encoded; with `remember`, for the scan's other encrypted archives too once it
 * opened this one), "skip" or "skip_all". See JobController::AnswerArchivePassword. */
inline Json::object AnswerArchivePassword(Mdproxy &detect, JobId job_id, const std::string &request_id,
        const std::string &action, const std::string &archivepwd, bool remember = false) {
    using namespace json11;
    Json::object input{ { "method", 180009 }, { "job_id", job_id }, { "request_id", request_id }, { "action", action } };
    if (!archivepwd.empty())
        input["archivepwd"] = archivepwd;
    if (remember)
        input["remember"] = true;
    Json::object request{ { "input", input } };
    return detect.invokeSync(request);
}

inline Json::object TriggerInfectionSpecificPath(Mdproxy &detect, Json::object input) {
    using namespace json11;
    input["method"] = 180003;
    Json::object request{ { "input", input } };
    return detect.invokeSync(request);
}

inline Json::object GetActiveServerForJob(Mdproxy &detect, JobId job_id) {
    using namespace json11;
    Json::object request{ { "input", Json::object{ { "method", 180100 }, { "job_id", job_id } } } };
    return detect.invokeSync(request);
}

inline bool IsDriveBlocked(Mdproxy &detect, std::string volumeId) {
    using namespace json11;
    Json::object request{ { "input", Json::object{ { "method", 180191 }, { "volume_id", volumeId } } } };

    auto response = detect.invokeSync(request);
    return response["result"]["blocked"].bool_value();
}

inline json11::Json::object DriverDeleteFile(Mdproxy &detect, std::string path) {
    using namespace json11;
    Json::object request{ { "input", json11::Json::object{ { "method", WAAPI_MID_DRIVER_DELETE_FILE }, { "path", path } } } };

    return detect.invokeSync(request);
}

inline json11::Json::object DriverCopyFile(Mdproxy &detect, string filePath, string destPath) {
    using namespace json11;
    Json::object request{ { "input", json11::Json::object{ { "method", WAAPI_MID_DRIVER_COPY_FILE }, { "path", filePath }, { "destination", destPath } } } };

    return detect.invokeSync(request);
}

#define WAAPI_MID_DRIVER_RENAME_FILE 29022

inline json11::Json::object DriverRenameFile(Mdproxy *detect, string filePath, string name) {
    string separator = "\\";
    if (std::equal(separator.rbegin(), separator.rend(), filePath.rbegin()))
        filePath = RemoveEnding(filePath, separator); // only remove slash if there is one at the end of filePath

    name = RemoveEnding(name, separator);
    auto renameArgs = json11::Json::object{ { "input",
            json11::Json::object{ { "method", WAAPI_MID_DRIVER_RENAME_FILE },
                    { "path", filePath },
                    { "name", name } } } };

    return detect->invokeSync(renameArgs);
}

inline json11::Json::object ListSubdirectory(Mdproxy &detect, std::string path, json11::Json::array includeList = { { "size" } }) {
    assert(path.size() > 0 && path[path.size() - 1] == '\\');

    // pay attention to "size", "last_modified_time", etc later. for now we only filter "hash"

    Json::object input{ { "method", WAAPI_MID_DRIVER_LIST_DIRECTORY }, { "path", path } };

    set<json11::Json> lookup(includeList.begin(), includeList.end());
    if (lookup.find("sha256") != lookup.end())
        input["hash"] = "sha256";

    Json::object request{ { "input", input } };

    return detect.invokeSync(request);
}

inline json11::Json::object DriverMakeDirectory(Mdproxy &detect, std::string path) {
    assert(path.size() > 0 && path[path.size() - 1] == '\\');

    if (Filesystem::IsDirectoryString(path))
        path.resize(path.length() - 1); // oesis cant take path with slash on end

    using namespace json11;
    Json::object request{ { "input", Json::object{ { "method", WAAPI_MID_DRIVER_MAKE_DIRECTORY }, { "path", path }, { "recursive", false } } } };

    return detect.invokeSync(request);
}

inline json11::Json::object MakeDirectoryRecursively(Mdproxy &detect, std::string path) {
    assert(path.length() > 0 && path[path.length() - 1] == L'\\');

    if (!Filesystem::IsDirectoryString(path))
        path += R"(\)"; // protect release mode until all dir endings are fixed

    auto results = ListSubdirectory(detect, path);

    if (!results["error"].is_null()) {
        static const std::string separator(R"(\/)");
        auto nearestSlash = path.substr(0, path.length() - 1).find_last_of(separator);
        if (nearestSlash != std::string::npos) {
            auto recursivePath = path.substr(0, nearestSlash) + R"(\)";
            if (recursivePath.length() > 3)
                MakeDirectoryRecursively(detect, recursivePath);
        }

        return DriverMakeDirectory(detect, path);
    }

    return results;
}

inline json11::Json::object DriverBlockDrive(Mdproxy &detect, std::string drive, bool enable) {
    assert(drive.length() >= 2 && isalpha(drive[0]));

    using namespace json11;
    Json::object request{ { "input", Json::object{ { "method", WAAPI_MID_DRIVER_BLOCK }, { "path", drive }, { "enable", enable } } } };

    return detect.invokeSync(request);
}

inline std::string GetSystemDrive(Mdproxy &detect) {
    using namespace json11;
    Json::object request{ { "input", Json::object{ { "method", 30010 } } } };

    auto response = detect.invokeSync(request);
    return response["result"]["specifier"].string_value();
}

inline json11::Json::object GetPCComponents(Mdproxy &detect) {
    using namespace json11;
    Json::object request{ { "input", Json::object{ { "method", WAAPI_MID_GET_PC_COMPONENTS } } } };

    return detect.invokeSync(request);
}

inline json11::Json::object GetActiveUserInfo(Mdproxy &detect) {
    using namespace json11;
    Json::object request{ { "input", Json::object{ { "method", WAAPI_MID_GET_ACTIVE_USER_INFO } } } };

    return detect.invokeSync(request);
}

}; // namespace Oesis

class FilterGroupBuilder {
private:
    static pair<bool, bool> IsOesisVolumeInFilterItem(Mdproxy &detect, json11::Json::object vol, json11::Json::object filterItem) {
        bool result = true;

        for (auto filterPair : filterItem) {
            auto key = filterPair.first;
            auto val = filterPair.second.string_value();

            if (key == "inclusion") //Ignore inclusion key, but check everything else
                continue;

            if (key == "system") { //Ask OESIS where the system drive is located.
                auto systemVol = Oesis::GetSystemDrive(detect);
                if (systemVol[systemVol.length()] != '\\')
                    systemVol += '\\';

                bool match = false;
                for (auto path : vol["paths"].array_items())
                    match = match || (fscmp(systemVol, path.string_value()) == 0);

                result = result && match;
            } else if (fscmp(vol[key].string_value(), val) != 0)
                result = false;

            if (!result)
                break; // no point continueing after one non match
        }

        result = result && vol["accessible"].bool_value();

        return make_pair(filterItem.at("inclusion").bool_value(), result);
    }

    static json11::Json::array GetVolumesInfoByInclusionFilter(Mdproxy &oesis, json11::Json::array filterGroup) {
        using namespace json11;
        auto volumes = Oesis::GetPCComponents(oesis)["result"]["volumes"].array_items();
        Json::array results;

        for (auto vol : volumes) {
            bool addVol = false;
            for (auto filter : filterGroup) {
                auto filterResult = IsOesisVolumeInFilterItem(oesis, vol.object_items(), filter.object_items());
                if (!filterResult.second) // skip no match
                    continue;

                addVol = true;
                if (!filterResult.first) { // break on exclude
                    addVol = false;
                    break;
                }
            }

            if (addVol)
                results.push_back(vol);
        }

        return results;
    }

    static set<string> GetVolumesByInclusionFilter(Mdproxy &oesis, json11::Json::array filterGroup) {
        set<string> drives;
        auto volumes = GetVolumesInfoByInclusionFilter(oesis, filterGroup);

        for (auto vol : volumes) {
            auto paths = vol["paths"].array_items();
            for (auto pathItem : paths) {
                //TODO: This assumes all drives are of form E:\\<whatever>, so we only capture E:, maybe rethink this for other
                //OS types later, -FDye
                auto path = pathItem.string_value();
                if (path.length() < 3)
                    continue;
                auto driveLetter = path.substr(0, 3);
#ifdef WIN32
                StringCast::toUpper(driveLetter);
#endif
                drives.insert(driveLetter);
            }
        }

        return drives;
    }

    static json11::Json::array ConstructInclusionFilter(json11::Json::array scanTypes) {
        using namespace json11;
        Json::array filterGroup;
        bool allTypes = false;

        for (auto entry : scanTypes) {
            if (entry.string_value() == "all") {
                allTypes = true;
                break;
            }
        }

        for (auto entry : scanTypes) {
            auto type = entry.string_value();
            if (allTypes || type == "physical") { //Include Hard Disk
                filterGroup.push_back(Json::object{ { "inclusion", true }, { "type", "Hard Disk" } });
                filterGroup.push_back(Json::object{ { "inclusion", true }, { "interface", "SAS" } });

                if (!allTypes) // no exclutions for all request
                    filterGroup.push_back(Json::object{ { "inclusion", false }, { "interface", "USB" } });
            }

            if (allTypes || type == "system") //Include System Drive
                filterGroup.push_back(Json::object{ { "inclusion", true }, { "type", "Hard Disk" }, { "system", true } });

            if (allTypes || type == "remote") //Include Remote drives
                filterGroup.push_back(Json::object{ { "inclusion", true }, { "type", "Remote" } });

            if (allTypes || type == "removable") { //Include all removable drives
                                                   // volType == "Hard Disk" && volInterface != "USB" => Unlocked bitlocker encrypted HD partitions will get insertion event, so filter them out here
                                                   // volType == "Hard Disk" && volInterface != "other" => google drive
                filterGroup.push_back(Json::object{ { "inclusion", true }, { "type", "CD-ROM" } });
                filterGroup.push_back(Json::object{ { "inclusion", true }, { "type", "Floppy" } });
                filterGroup.push_back(Json::object{ { "inclusion", true }, { "type", "Generic Storage" } });
                filterGroup.push_back(Json::object{ { "inclusion", true }, { "interface", "USB" } });

                if (!allTypes)
                    filterGroup.push_back(Json::object{ { "inclusion", false }, { "interface", "SAS" } });
            }

            if (allTypes)
                break;
        }

        filterGroup.push_back(json11::Json::object{ { "inclusion", false }, { "type", "Mobile" } }); // exclude Mobile, it is just non existent within app

        return filterGroup;
    }

public:
    static set<string> GetVolumesByScanType(Mdproxy &oesis, json11::Json::array scanTypes) {
        auto inclusionFilter = FilterGroupBuilder::ConstructInclusionFilter(scanTypes);
        return GetVolumesByInclusionFilter(oesis, inclusionFilter);
    }

    static set<string> GetVolumesByScanType(Mdproxy &oesis, std::string scanType) {
        return GetVolumesByScanType(oesis, json11::Json::array{ scanType });
    }

    static json11::Json::array GetVolumesInfoByScanType(Mdproxy &oesis, json11::Json::array scanTypes) {
        auto inclusionFilter = FilterGroupBuilder::ConstructInclusionFilter(scanTypes);
        return GetVolumesInfoByInclusionFilter(oesis, inclusionFilter);
    }

    static json11::Json::array GetVolumesInfoByScanType(Mdproxy &oesis, std::string scanType) {
        return GetVolumesInfoByScanType(oesis, json11::Json::array{ scanType });
    }

    static bool IsRemovableDrive(Mdproxy &oesis, string driveLetter) {
        assert(!driveLetter.empty());
        assert(isupper(driveLetter[0])); // should always be uppercase

        StringCast::toUpper(driveLetter); // just in case, until all tolower is fixed

        if (driveLetter.empty())
            return false;

        auto removable = FilterGroupBuilder::GetVolumesByScanType(oesis, "removable");
        return removable.count(driveLetter) > 0;
    }
};

namespace Oesis {

inline std::set<std::string> GetAllBlockedDrives(Mdproxy &oesis) {
    std::set<std::string> volumeIds;

    auto volumes = FilterGroupBuilder::GetVolumesInfoByScanType(oesis, "removable");

    for (auto vol : volumes) {
        auto guid = vol["volume_id"].string_value();
        guid = guid.substr(guid.find("Volume{"));
        bool blocked = Oesis::IsDriveBlocked(oesis, guid);
        if (blocked)
            volumeIds.insert(guid);
    }

    return volumeIds;
}

inline std::set<std::string> EnableAllDrivesAutoblocking(Mdproxy &detect, bool enabled) {
    std::set<std::string> blocked;

    Oesis::EnableAutoBlocking(detect, enabled);

    auto drives = FilterGroupBuilder::GetVolumesByScanType(detect, enabled ? "removable" : "all"); // unblock all seems harmless, but we only block removable
    for (auto drive : drives) {
        auto result = DriverBlockDrive(detect, drive, enabled);
        if (!WAAPI_FAILED(result["result"]["code"].int_value()))
            blocked.insert(drive);
    }

    return blocked;
}

inline Mdproxy *GetLocalMdproxy(Mdproxy *updater = nullptr) {
    static Mdproxy *mdproxy = nullptr;
    if (updater != nullptr)
        mdproxy = updater;
    return mdproxy;
}

}; // namespace Oesis
