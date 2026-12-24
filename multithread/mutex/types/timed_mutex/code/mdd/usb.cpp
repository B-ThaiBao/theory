#include <cerrno>
#include <clocale>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <iostream>

#include "storage_v2.h"

namespace fs = std::filesystem;

using namespace TransferFiles;
HandleRAII::HandleRAII(std::weak_ptr<BigFileHandles> manager, int handle) :
    _manager(manager),
    _handle(handle) {
    if(auto ptr = _manager.lock()) {
        ptr->Add(_handle);
    }
}

HandleRAII::~HandleRAII() {
    if(auto ptr = _manager.lock()) {
        ptr->Remove(_handle);
    }
}

BigFileHandles::BigFileHandles() :
    _handles{},
    _lock{} {}

std::unique_ptr<HandleRAII> BigFileHandles::HandleFile(int handle) {
    return std::make_unique<HandleRAII>(this->shared_from_this(), handle);
}

void BigFileHandles::Interrupt() {
    _lock.lock();
    for(auto h : _handles) {
        const auto cmd = simple_format("kill -15 %", h);
        std::string output;
        auto ret = Utils::SimpleSpawn(cmd, output);
    }
    _lock.unlock();
}

void BigFileHandles::Add(int h) {
    _lock.lock();
    _handles.push_back(h);
    _lock.unlock();
}
void BigFileHandles::Remove(int h) {
    _lock.lock();
    _handles.remove(h);
    _lock.unlock();
}

Usb::Usb(Path root) :
    DestStorage(),
    _root(StringUtils::RemoveForwardSplashEnding(root)),
    _big_files(std::make_shared<BigFileHandles>()) {}

bool Usb::CopyToUSB(Path path, std::string& err) {
    auto dst = _root + path;
    if(!CopyTo_impl(path, dst, err)) {
        // retry here. do something miracle ....
        return CopyTo_impl(path, dst, err);
    }
    return true;
}

Path Usb::GetDestinationRootPath() {
    return _root;
}

uint64_t Usb::GetDstSize([[maybe_unused]] json11::Json::object& error) const{
    try{
        fs::space_info diskSpace = fs::space(fs::path(_root));
        return diskSpace.available;
    }
    catch(const std::exception& ec){
        json11::Json::object tmp{{"path", _root}, {"error", ec.what()}};
        alwaysLogAsError("Cannot get size of directory", 0, tmp);
        return 0;
    }
}
// Vault functions
std::string Usb::GetStorageUrl() const {
    return "";
}

void Usb::Interrupt() {
    _interrupted = true;
    _big_files->Interrupt();
}

static bool IsFileExisting(Path path) {
    try {
        return fs::exists(path);
    } catch(...) {
        return false;
    }
}

/* FD-8900: every call is checked, so a failure reports its own cause. A destination that could not be
 * opened (read-only, no permission) used to reach sendfile as fd -1, and every file of the transfer
 * was reported as "Bad file descriptor" -- shown as "USB is ejected", with the USB still in place. */
bool Usb::CopySmallFile(Path path, Path dst, std::string& err) {
    auto failed = [&err](const char* step) {
        err = simple_format("%: %", step, std::strerror(errno));
        return false;
    };
    int source = open(path.c_str(), O_RDONLY);
    if(source < 0)
        return failed("cannot open the source file");
    // struct required, rationale: function stat() exists also
    struct stat stat_source;
    if(fstat(source, &stat_source) != 0) {
        failed("cannot read the source file");
        close(source);
        return false;
    }
    int dest = open(dst.c_str(), O_WRONLY | O_CREAT /*| O_TRUNC/**/, 0644);
    if(dest < 0) {
        failed("cannot open the destination file");
        close(source);
        return false;
    }

    bool copied = true;
    for(off_t remaining = stat_source.st_size; remaining > 0;) {
        auto sent = sendfile(dest, source, nullptr, remaining);
        if(sent < 0) {
            copied = failed("cannot write the destination file");
            break;
        }
        if(sent == 0) {
            err = "the source file ended before its size";
            copied = false;
            break;
        }
        remaining -= sent;
    }
    close(source);
    close(dest);
    return copied;
}

bool Usb::CopyBigFile(Path path, Path dst, std::string& err) {
    FILE* fpStdin;
    FILE* fpStdout;
    FILE* fpStderr;
    auto pid = Utils::Spawn("", "cp", { path, dst }, fpStdin, fpStdout, fpStderr);

    if(pid == -1) {
        return false;
    }
    file_ptr raii[3] = { file_ptr(fpStdin), file_ptr(fpStdout), file_ptr(fpStderr) };
    auto handle = _big_files->HandleFile(pid);
    auto retCode = Utils::WaitForSpawn(pid);
    char line[256];
    while(fgets(line, sizeof(line), fpStderr) != nullptr) {
        err += line;
    }
    return err.empty();
}

bool Usb::CopyTo_impl(Path path, Path dst, std::string& err) {
    bool ret = true;
    try {
        auto dstFolder = _root + Filesystem::Basename(path);

        if(!fs::exists(dstFolder)) {
            fs::create_directories(dstFolder);
        }

        ret = fs::file_size(path) > BIG_FILE_SIZE_LIMIT ? CopyBigFile(path, dst, err) : CopySmallFile(path, dst, err);
    } catch(fs::filesystem_error& e) {
        ret = false;
        err = e.what();
    } catch(...) {
        alwaysLogAsError(simple_format("Undefined error when copy file %", path), 0, {});
        ret = false;
    }

    if(ret) {
        return IsSameFiles(path, dst);
    } else {
        alwaysLogAsError(simple_format("Failed to copy file %: %", path, err), 0, {});
        if(!err.empty()) {
            if(std::string::npos != err.find("Read-only file system"))
                err = "Read-only file system";
            else if(std::string::npos != err.find("Input/output error"))
                err = "Input/output error";
            else if(std::string::npos != err.find("No space left on device"))
                err = "No space left on device";
            else if(std::string::npos != err.find("Bad file descriptor"))
                err = "USB is ejected";
        }
        return false;
    }
}

Usb2::Usb2(Path path, TransferPrompt& prompt) :
    Usb(path),
    _func{ &Usb2::CopyWithConfirmation },
    _ignore{ false },
    _overwrite(false),
    _lock{},
    _prompt(prompt) {}

bool Usb2::CopyTo(Path path, std::string& err) {
    return (this->*_func)(path, err);
}

bool Usb2::CopyWithConfirmation(Path path, std::string& err) {
    if(IsFileExisting(_root + path)) {
        {
            std::lock_guard<std::mutex> guard(_lock);
            // Do confirmation here
            if(!_ignore) {
                auto resp = _prompt.Ask("OverWriteExistedFiles",
                                        json11::Json::object{ { "file_name", path }, { "file_size", static_cast<double>(Utils::GetFileSize(::ConvertPath(path))) } },
                                                           [this]() { return Interrupted(); });
                if(!resp)
                    return true; // FD-8900: cancelled while asking -- the existing file stays as it is
                _overwrite = (*resp)["overwrite"].bool_value();
                _ignore = (*resp)["skip_confirm"].bool_value();
                if(_overwrite && _ignore)
                    _func = &Usb::CopyToUSB;
            }
        }
        if(!_overwrite) {
            return true;
        }
    }

    return Usb::CopyToUSB(path, err);
}

bool RestorationDst::CopyWithConfirmation(const Path& src, const Path& dst, std::string& err) {
    if(IsFileExisting(dst)) {
        {
            std::lock_guard<std::mutex> guard(_lock);
            // Do confirmation here
            if(!_ignore) {
                auto resp = TransferPrompt::Instance().Ask("OverWriteExistedFiles",
                                                           json11::Json::object{ { "file_name", dst }, { "file_size", static_cast<double>(Utils::GetFileSize(::ConvertPath(dst))) } },
                                                           [this]() { return Interrupted(); });
                if(!resp)
                    return true; // FD-8900: cancelled while asking -- the existing file stays as it is
                _overwrite = (*resp)["overwrite"].bool_value();
                _ignore = (*resp)["skip_confirm"].bool_value();
                if(_overwrite && _ignore)
                    _func = &RestorationDst::CopyWithRetry;
            }
        }
        if(!_overwrite) {
            return true;
        }
    }

    return RestorationDst::CopyWithRetry(src, dst, err);
}

// bool RestorationDst::MountVolume(const Path& path) {
//     auto encryptVolumes = MediaManager::I().GetEncryptVolume();
//     for(const auto& volume : encryptVolumes) {
//         auto uuid = volume["partuuid"].string_value();
//         auto test = volume["device_path"].string_value();
//         if((path.find(uuid) != path.npos) &&
//            std::find(_skip_volumes.begin(), _skip_volumes.end(), uuid) == _skip_volumes.end()) {
//             // Mount encrypted volumes
//             std::lock_guard<std::mutex> guard(_lock);
//             // loopping for enter password
//             auto outPayload = json11::Json::object{ { "dev_node", volume["device_path"].string_value() },
//                                                     { "media_type", volume["media_type"].string_value() } };
//             while(true) {
//                 auto resp = WaitingResponse::Instance().Waiting("DecryptAndMountTargetVolume", outPayload);
//                 if(resp["cancel"].bool_value()) {
//                     // store uuid of skip volumes
//                     _skip_volumes.push_back(uuid);
//                     return false;
//                 }
//                 auto ret = DecryptVolume(resp);
//                 if(!ret["success"].bool_value()) {
//                     outPayload["error_msg"] = ret["message"].string_value();
//                     continue;
//                 }
//                 break;
//             }
//             return true;
//         }
//     }
//     return false;
// }

bool RestorationDst::RemountVolumeAsRw(std::string mountpoint) {
    std::lock_guard<std::mutex> lock(_rw_mountpoints_lock);
    auto it = std::find(_rw_mountpoints.begin(), _rw_mountpoints.end(), mountpoint);
    if(it != _rw_mountpoints.end())
        return true; // Adready remount
    std::string err;
    MediaManager::I().SetMountRwFlag(true);
    MediaManager::I().RemountVolumeByMountPoint(mountpoint, err, false);
    if(err.empty()) {
        auto msg = "Your target volumes are being mounted as writable";
        MsgServer::SendToAllConnection("RemountNotification", json11::Json::object{ { "Types", 0 }, { "message", msg } });
        _rw_mountpoints.push_back(mountpoint);
        return true;
    }
    alwaysLogAsError(simple_format("Could not remount as writable the volume: %, error: %", mountpoint, err), 0, {});
    return false;
}

json11::Json RestorationDst::DecryptVolume(const json11::Json& volume) {
    MediaManager::I().DecryptAllPartBelongToDevNode(volume["dev_node"].string_value(),
                                                    volume["media_type"].string_value(),
                                                    volume["password"].string_value(),
                                                    volume["key"].string_value());
    MediaManager::I().UpdateObjectModel();
    auto devNodes = MediaManager::I().GetAllChildrens(volume["dev_node"].string_value());
    for(const auto& devNode : devNodes) {
        auto vol = MediaManager::I().GetVolumeByDev(devNode);
        auto failureMsg = vol.GetDecryptFailureUiMsg();
        if(!failureMsg.empty()) // return only the first partitions decrypt failure message
            return json11::Json::object{ { "success", false }, { "message", ::trim(failureMsg) } };
    }
    return json11::Json::object{ { "success", true }, { "message", "" } };
}