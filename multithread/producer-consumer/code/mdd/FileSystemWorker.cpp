#include <precomp.h>

#include "../../utils/FilesystemUtils.h"
#include "FileSystemWorker.h"
#ifdef _WIN32
#include "../../utils/os_spec/WinUtils.h"
#include "VerifySignature.h"
#endif

void AllowThisThread(bool);

FileSystemWorker::FileSystemWorker(shared_ptr<json11::Json> inTaskConfig) {
    _taskConfig = inTaskConfig;
    _allStop = false;
    _totalFiles = 0;
    _currentFileCount = 0;
    _scheduledFileScans = 0;
    _fileScanLimit = 0;
}

FileSystemWorker::~FileSystemWorker() {
    _allStop = true;
    _totalFiles = 0;
    _currentFileCount = 0;
}

void FileSystemWorker::SetTaskConfig(shared_ptr<json11::Json> inTaskConfig) {
    _taskConfig = inTaskConfig;
}

void FileSystemWorker::StopProcessing() {
    _allStop = true;
}

void FileSystemWorker::StartFileScan(shared_ptr<FileSystemWorker> worker, shared_ptr<TaskProcessor> localTp, shared_ptr<json11::Json::array> errors) {
    std::thread(&FileSystemWorker::ScheduleWorkerThread, worker, localTp, errors).detach();
}

bool FileSystemWorker::FileLimitReached() {
    if (_fileScanLimit <= 0)
        return false;

    if (_scheduledFileScans >= _fileScanLimit)
        return true;

    return false;
}

void FileSystemWorker::RemoveExcludedPaths(std::vector<std::string> &paths) {
    auto configObj = _taskConfig->object_items();
    auto excludePaths = configObj["exclude_path"].array_items();
    auto removeExcludedFunc = [this, &excludePaths](json11::Json path) {
        return IsPathExcluded(excludePaths, path.string_value());
    };

    paths.erase(std::remove_if(paths.begin(), paths.end(), removeExcludedFunc), paths.end());
}

bool FileSystemWorker::IsPathExcluded(std::vector<json11::Json> excludePaths, std::string path) {
    for (const auto &excludePath : excludePaths) {
        if (path.find(excludePath.string_value()) == 0)
            return true;
    }

    return false;
}

void FileSystemWorker::ScheduleWorkerThread(shared_ptr<FileSystemWorker> worker, shared_ptr<TaskProcessor> localTp, shared_ptr<json11::Json::array> job_errors) {
    worker->ScheduleThread(localTp, job_errors);
}

void FileSystemWorker::ScheduleThread(shared_ptr<TaskProcessor> localTp, shared_ptr<json11::Json::array> job_errors) {
    AllowThisThread(true);

    auto configObj = _taskConfig->object_items();
    auto scanPaths = configObj["target_path"].array_items();
    //auto offline = configObj["offline_mode"].bool_value();
    _fileScanLimit = configObj["file_scan_limit"].int_value();
    _manifestExpired = false;

#ifdef _WIN32
    if (configObj["cert"].bool_value()) {
        string driveLetter = scanPaths[0].string_value().substr(0, 3);

        if (MediaManifestData::SetupVerifyForUse(driveLetter, configObj["manifest_settings"].object_items()))
            _cert = MediaManifestData::GetCertificateFiles();
        else if (configObj["manifest_settings"]["enabled"].bool_value() && !MediaManifestData::GetVerifyFailed() && !MediaManifestData::IsVerifyConfigTimoutRipe())
            _manifestExpired = true;
    }
#endif

    //ExploreFilePaths();

    for (auto path : scanPaths) {
        if (_allStop)
            return;

        ScheduleFilePaths(localTp, string_cast<string>(path.string_value()));
    }

    localTp->SchedulingDone();

    for (auto err : _errors)
        job_errors->push_back(err);

    AllowThisThread(false);
    return;
}

void FileSystemWorker::Schedule(shared_ptr<TaskProcessor> localTp, string path) {
    if (FileLimitReached())
        return;

    if (!localTp || !_taskConfig || _allStop)
        return;

#ifdef _WIN32
    if (fscmp(path.c_str(), MediaManifestData::GetFullSignaturePath().c_str()) == 0) // don't schedule a scan task for the signature file
        return;
#endif

    if (!localTp->WaitForScheduleSlot(_allStop))
        return;

    vector<string> splitArg = split(path, Filesystem::Separator());
    auto fileName = splitArg[splitArg.size() - 1];

    // if (_exploredPaths.find(path) != _exploredPaths.end())
    // 	_currentFileCount--;

    json11::Json::object taskObj = _taskConfig->object_items();
    taskObj["cert_files"] = _cert;
    taskObj["file_path"] = path;
    taskObj["filename"] = fileName;
    //taskObj["complete_percentage"] = GetPercentage(_currentFileCount);
    if (_manifestExpired)
        taskObj["manifest_expired"] = _manifestExpired;

    shared_ptr<json11::Json> taskDesc = make_shared<json11::Json>(taskObj);

    shared_ptr<FileScanTask> newTask = make_shared<FileScanTask>(TASK_TYPE::FILE_SCAN, TASK_STATUS::NOT_STARTED, taskDesc);

    localTp->Schedule(newTask);
    ++_scheduledFileScans;
}

bool can_access(const std::string &fileName) {
    std::ifstream file(fileName, std::ios::binary); // Open the file in binary mode
    if (!file) {
        logWrite(LogLevel::error, 0, "Error opening file", fileName);
        return false;
    }

    // Create a buffer to store 1 bytes
    std::vector<char> buffer(1);

    // Read 1 byte from the file
    file.read(buffer.data(), buffer.size());

    // Check how many bytes were actually read
    std::streamsize bytesRead = file.gcount();
    if (bytesRead <= 0) {
        file.close();
        //logWrite(LogLevel::error, 0, "Error reading file or file is empty", fileName);
        std::ofstream mdproxy_db("mdproxy_db", std::ofstream::out | std::ofstream::app);
        mdproxy_db << fileName;
        mdproxy_db << std::endl;
        mdproxy_db.close();
        return false;
    }
    file.close();
    return true;
}

void FileSystemWorker::ScheduleFilePaths(shared_ptr<TaskProcessor> localTp, std::string rootPath) {
    if (_allStop)
        return;

    if (FileLimitReached())
        return;

    auto configObj = _taskConfig->object_items();

    auto excludePaths = configObj["exclude_path"].array_items();
    auto foundCallback = [this, localTp, &excludePaths](const Filesystem::FileStat &stat) {
        if (IsPathExcluded(excludePaths, stat.name))
            return;

        if (stat.type == Filesystem::FileType::empty)
            localTp->AddEmptyPath(string_cast<wstring>(stat.name));
        else if (stat.type == Filesystem::FileType::directory)
            ScheduleFilePaths(localTp, stat.name + Filesystem::Separator());
        else if (stat.type == Filesystem::FileType::regular) {
            Schedule(localTp, stat.name);
        }
    };

    if (BlockPath::IsBlockPath(rootPath))
        foundCallback({ rootPath, Filesystem::FileType::regular });
    else {
        logWrite(LogLevel::error, 0, "FileSystemWorker::ScheduleFilePaths ", rootPath);
        Filesystem::FindFiles(rootPath, foundCallback, _allStop);
    }
}

double FileSystemWorker::GetPercentage(uint64_t fileDoneCount) {
    return (1.0 - ((double)_currentFileCount / ((double)_totalFiles + 1))) * 100.0; // always leave one extra so never 100%
}

void FileSystemWorker::ExploreFilePaths() {
    const uint64_t DEFAULT_MAX_FILE_COUNT = 2500;
    auto configObj = _taskConfig->object_items();
    auto targetPaths = configObj["target_path"].array_items();
    logWrite(LogLevel::error, 0, "FileSystemWorker::ExploreFilePaths", targetPaths);

    int depthMin = 2; // make sure reach certain depth
    const size_t pathsLimit = 10000; // limit (aside from depth) of paths

    std::list<std::string> paths;

    for (auto singlePathEntry : targetPaths) {
        auto singlePath = singlePathEntry.string_value();

        if (!singlePath.empty() && singlePath[singlePath.length() - 1] == L':')
            singlePath += Filesystem::SeparatorW();

        paths.push_back(singlePath);
    }

    while (true) {
        size_t recursiveIndex = paths.size();
        size_t i = paths.size();

        for (auto it = paths.begin(); it != paths.end() && i > 0; ++it, --i) {
            auto path = *it;
            if (!Filesystem::IsDirectoryString(path))
                continue;

            std::vector<std::string> found_paths;

            FindFilesForSearchPattern(path + "*", found_paths);
            RemoveExcludedPaths(found_paths);

            if (paths.size() > pathsLimit && depthMin < 1)
                break;

            for (auto found_path : found_paths) {
#ifdef _WIN32
                if (fscmp(path + found_path, MediaManifestData::GetFullSignaturePath().c_str()) != 0) // don't add signature file to paths
#endif
                    paths.push_back(path + found_path);
            }
        }

        if (recursiveIndex == paths.size() || (paths.size() > pathsLimit && depthMin < 1))
            break;

        // remove directories that already have a file list
        for (auto it = paths.begin(); recursiveIndex > 0 && it != paths.end(); --recursiveIndex) {
            auto &path = *it;

            if (path.length() <= 0 || Filesystem::IsDirectoryString(path)) {
                it = paths.erase(it);
                continue;
            }

            ++it; // only advance if *it above is reset by erase
        }

        --depthMin;
    }

    if (paths.size() > 0) {
        paths.resize(paths.size());

        for (auto path : paths)
            _exploredPaths.insert(path);

        _currentFileCount = paths.size();
        _totalFiles = paths.size();
    } else
        _totalFiles = DEFAULT_MAX_FILE_COUNT;
}

json11::Json::array FileSystemWorker::GetErrors() {
    return _errors;
}

void FileSystemWorker::FindFilesForSearchPattern(std::string input_path, std::vector<std::string> &found_files) {
    if (!Filesystem::FindFilesForSearchPattern(input_path, found_files, _allStop)) {
        string error_msg;

#ifdef WIN32
        int error = GetLastError();
        error_msg = "Native error";
        if (error == ERROR_ACCESS_DENIED)
#endif
            error_msg = "Access Denied";

        if (Filesystem::IsSymlink(input_path.substr(0, input_path.length() - 2)))
            error_msg = "Symbolic Link";

        _errors.push_back(Json::object{
                { input_path, Json::object{ { "infect_error", Json::object{ { "error_msg", error_msg },
#ifdef WIN32
                                                                      { "error_num", error }
#endif
                                                              } } } } });
    }
}
