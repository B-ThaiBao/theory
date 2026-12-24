#pragma once

#include "../DiskMonitor.h"
#include "../MddCoreApi/reports.h"
#include "../MediaManager.h"
#include "../WaitingResponse.h"
#include "../database/ReportInstance.h"
#include "../spin_lock.h"
#include "../utils/StringUtils.h"
#include "../utils/file_utilities.h"
#include "../vault/Vault.h"
#include "transfer_prompt.h"

#include <errno.h>
#include <fcntl.h> // open
#include <sys/sendfile.h> // sendfile
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h> // close
#include <atomic>
#include <filesystem>
#include <iostream>
#include <list>
#include <string>

typedef std::string Path;
typedef std::list<Path> Paths;
typedef std::string ZipPass;
extern MediaManager::MediaDictionary GetAllUuidMountPoint();
namespace TransferFiles {
namespace fs = std::filesystem;
class SrcStorage {
public:
    SrcStorage() = default;
    virtual ~SrcStorage() = default;

    virtual Path Next() = 0;
    virtual bool IsDone() const = 0;
    virtual SrcStorage *Fragment() = 0;
};

class RegularFile : public SrcStorage {
    Paths _paths;

public:
    RegularFile(Paths paths) :
            SrcStorage(),
            _paths{ paths } {}

    Path Next() override {
        if (IsDone()) {
            return Path();
        }
        auto path = _paths.back();
        _paths.pop_back();
        return path;
    }

    bool IsDone() const override { return _paths.empty(); }
    SrcStorage *Fragment() override {
        if (IsDone())
            return nullptr;

        auto iter = _paths.begin();
        std::advance(iter, _paths.size() / 2);

        Paths splice{};
        splice.splice(splice.begin(), _paths, iter, _paths.end());

        if (!splice.empty())
            return new RegularFile(splice);

        return nullptr;
    }
};

class FolderSrc : public SrcStorage {
    typedef Path (FolderSrc::*NextImpl)();
    fs::recursive_directory_iterator _iter;
    NextImpl _impl;
    Path _last_file;

public:
    FolderSrc(Path path) :
            SrcStorage(),
            _iter{ fs::recursive_directory_iterator(path) },
            _impl(&FolderSrc::GetOther),
            _last_file(Worker()) {}

    virtual ~FolderSrc() = default;

    Path Next() override {
        return (this->*_impl)();
    }

    bool IsDone() const override { return _iter == fs::end(_iter); }

    SrcStorage *Fragment() override {
        Paths paths{};
        for (int i = 0; i < 128 && !IsDone(); i++) {
            paths.push_back((this->*_impl)());
        }

        return paths.empty() ? nullptr : new RegularFile(std::move(paths));
    }

private:
    Path Worker() {
        for (auto &path : _iter) {
            if (IsRegFile(path.path()))
                return path.path().string();
        }
        _iter = fs::end(_iter); // Come to the end of iter
        _impl = &FolderSrc::Null;
        return std::move(_last_file);
    }

    Path Null() { return Path(); }

    Path GetOther() {
        ++_iter;
        return Worker();
    }
};

/// @brief Iterator though local path and list all copy-able files
class BundleSrc : public SrcStorage {
    std::list<SrcStorage *> _sources;
    BundleSrc(SrcStorage *impl) :
            _sources({ impl }) {}

public:
    BundleSrc(Paths paths) :
            _sources{} {
        paths.remove_if([this](auto &path) {
            if (fs::is_directory(path)) {
                this->_sources.push_back(new FolderSrc(path));
                return true;
            }

            return false;
        });

        if (!paths.empty())
            _sources.push_back(new RegularFile(std::move(paths)));
    }

    BundleSrc(std::list<SrcStorage *> sources) :
            SrcStorage(),
            _sources{ std::move(sources) } {}

    virtual Path Next() override {
        auto path = _sources.back()->Next();
        if (_sources.back()->IsDone())
            _sources.pop_back();
        return path;
    }

    bool IsDone() const override {
        return _sources.empty();
    }

    SrcStorage *Fragment() override {
        if (IsDone())
            return nullptr;

        auto src = _sources.back();
        if (1 == _sources.size())
            return src->Fragment();

        _sources.pop_back();
        return src;
    }
};

/// @brief Iterate all infected files
class InfectedSrcStorage : public SrcStorage {
    std::unique_ptr<SrcStorage> _sources;
    Paths _srcs;

public:
    InfectedSrcStorage(Paths paths, std::string fileType, std::string sessionId) :
            _sources(nullptr), _srcs{} {
        for (const auto &path : paths) {
            if (IsRegFile(path) && std::filesystem::exists(path)) {
                _srcs.push_back(path);
            } else {
                auto fileArr = ReportManager::Instance().CurrentReport()->GetAllFilesByPrefixPathAndOptions(sessionId, path, json11::Json::array{ { fileType } }).array_items();
                for (const auto &ele : fileArr) {
                    if (std::filesystem::exists(ele.string_value())) {
                        _srcs.push_back(ele.string_value());
                    }
                }
            }
        }
        _sources = std::make_unique<RegularFile>(_srcs);
    }

    virtual Path Next() override {
        return _sources->Next();
    }

    bool IsDone() const override {
        return _sources->IsDone();
    }

    SrcStorage *Fragment() override {
        return _sources->Fragment();
    }

    int GetTotalFiles() const {
        return _srcs.size();
    }
};

/// @brief Destination storage, only support copy local file into
class DestStorage {
public:
    virtual bool CopyTo(Path path, std::string &err) = 0;
    virtual Path GetDestinationRootPath() = 0;
    virtual std::string GetStorageUrl() const = 0;
    virtual uint64_t GetDstSize(json11::Json::object &error) const = 0;
    virtual void Interrupt() = 0;
};

class BigFileHandles;
class HandleRAII {
    std::weak_ptr<BigFileHandles> _manager;
    int _handle;

public:
    HandleRAII(std::weak_ptr<BigFileHandles> manager, int handle);
    ~HandleRAII();
};

class BigFileHandles : public std::enable_shared_from_this<BigFileHandles> {
    std::list<int> _handles;
    SpinLock _lock;

public:
    BigFileHandles();
    std::unique_ptr<HandleRAII> HandleFile(int handle);

    void Interrupt();

private:
    friend class HandleRAII;
    void Add(int h);
    void Remove(int h);
};

#define BIG_FILE_SIZE_LIMIT (100 * 1024 * 1024)
static bool IsSameFiles(const Path &src, const Path &dst) {
    std::ifstream fsrc(src, std::ios::binary);
    std::ifstream fdest(dst, std::ios::binary);
    char bsrc[1024 * sizeof(char)];
    char bdest[1024 * sizeof(char)];
    while (bool(fsrc.read(bsrc, 1024)) + bool(fdest.read(bdest, 1024))) {
        int sum = 0;
        for (int i = 0; i < 1024; i++) {
            sum |= bsrc[i] ^ bdest[i];
        }
        if (sum) {
            alwaysLogAsError(simple_format("Integrity check is failed: %", src), 0, {});
            std::error_code ec;
            fs::remove(dst, ec);
            alwaysLogAsInfo(simple_format("remove file, path: %, ec: %", dst, ec.message()), 0, {});
            return false;
        }
    }
    return true;
}
class Usb : public DestStorage {
    std::shared_ptr<BigFileHandles> _big_files; // handle for files, which is greater than 100Mb
    std::atomic_bool _interrupted{ false }; // FD-8900: set by Interrupt(); a question in progress gives up
protected:
    Path _root;

    bool Interrupted() const { return _interrupted; }

public:
    Usb(Path root);
    virtual ~Usb() = default;

    bool CopyToUSB(Path path, std::string &err);

    Path GetDestinationRootPath();
    uint64_t GetDstSize(json11::Json::object &error) const override;

    // Vault functions
    std::string GetStorageUrl() const override;
    virtual void Interrupt() override;

    bool CopyTo(Path path, std::string &err) override { return CopyToUSB(path, err); }

private:
    bool CopySmallFile(Path path, Path dst, std::string &err);
    bool CopyBigFile(Path path, Path dst, std::string &err);

protected:
    bool CopyTo_impl(Path path, Path dst, std::string &err);
};

class RestorationDst : public Usb {
    typedef bool (RestorationDst::*CopyFunc)(const Path &, const Path &, std::string &);
    CopyFunc _func;
    bool _ignore;
    bool _overwrite;
    mutable std::mutex _lock;
    std::list<string> _skip_volumes;

    mutable std::mutex _rw_mountpoints_lock;
    std::list<string> _rw_mountpoints;

private:
    bool CopyWithConfirmation(const Path &src, const Path &dst, std::string &err);

    std::string MakeDstPath(const Path &path) {
        /* replace uuid by mpoint */
        auto uuid_mpoints = GetAllUuidMountPoint();
        for (const auto &[uuid, mpoint] : uuid_mpoints) {
            auto iter = path.find(uuid);
            if (iter != std::string::npos) {
                //If mountpoint is valid, remount as writable
                // std::lock_guard<std::mutex> lock(_lock);
                // if (!RemountVolumeAsRw(mpoint)) {
                //     return "";
                // }
                return (mpoint + path.substr(iter + uuid.size()));
            }
        }
        alwaysLogAsError(simple_format("Cannot replace uuid from path: % because of no uuid-mpoint found", path), 0, {});
        return "";
    }

    bool MountVolume(const std::string &path);
    json11::Json DecryptVolume(const json11::Json &volume);

    bool CopyWithRetry(const Path &path, const Path &dst, Path &err) {
        if (!CopyTo_impl(path, dst, err)) {
            return CopyTo_impl(path, dst, err);
        }
        return true;
    }

public:
    bool RemountVolumeAsRw(std::string mountpoint);
    bool CopyTo(Path src, std::string &err) override {
        auto dst = MakeDstPath(src);
        if (dst.empty()) {
            err = "Target mountpoint is not found";
            return false;
            // Temporarily comment out these codes for decrypt drive. use later
            // if(MountVolume(src)) {
            //     //try to make dst path again
            //     dst = MakeDstPath(src);
            //     if(dst.empty())
            //         return false;
            // }
        }
        return (this->*_func)(src, dst, err);
    }
    RestorationDst(Path root) :
            Usb(root),
            _func{ &RestorationDst::CopyWithConfirmation },
            _ignore{ false },
            _overwrite(false),
            _lock{},
            _skip_volumes{},
            _rw_mountpoints{} {}

    ~RestorationDst() {
        try {
            //Remount all destinations as read-only
            auto msg = "Your target volumes are being mounted as readable only";
            MsgServer::SendToAllConnection("RemountNotification", json11::Json::object{ { "Types", 1 }, { "message", msg } });
            MediaManager::I().SetMountRwFlag(false);
            for (const auto &mpoint : _rw_mountpoints) {
                std::string err;
                MediaManager::I().RemountVolumeByMountPoint(mpoint, err, true);
            }
            _rw_mountpoints.clear();
        } catch (...) {
            (void)0;
        }
    }
};

class VaultStorage : public DestStorage {
    Path _root;
    std::unique_ptr<Vault> _vault;
    bool _transfer_as_guest;

public:
    VaultStorage(std::string url, std::string apikey, Path dest) :
            _root(StringUtils::RemoveForwardSplashEnding(dest)), _transfer_as_guest(false) {
        auto vault = Configuration::Instance()->GetVault(url, apikey);
        std::unique_ptr<IUser> user = nullptr;
        _transfer_as_guest = vault["transfer_as_guest"].bool_value();
        if (!_transfer_as_guest)
            user = std::make_unique<Root>(apikey);
        else {
            auto expire_time = vault["expire_time"].int_value();
            user = std::make_unique<Guest>(url, apikey, expire_time);
        }

        _vault = std::make_unique<Vault>(url, apikey, std::move(user));
    }

    std::string GuestID() const {
        return _vault->GuestID();
    }

    /* FD-7546: set once, before the first CopyTo, by the caller that knows which scan session
       this transfer belongs to. */
    void SetClientIdentity(std::string clientIdentity) {
        _vault->SetClientIdentity(std::move(clientIdentity));
    }

    uint64_t GetDstSize(json11::Json::object &error) const override {
        auto ret = _vault->CheckStorage(error);
        double space = 0;
        if (!ret.is_null()) {
            for (auto &e : ret["items"].array_items()) {
                if (e["storage_availability"].string_value() == "Active" && e["purpose"].string_value() == "permanent") {
                    space += e["free_size"].number_value();
                }
            }
        }
        return uint64_t(space * 1024 * 1024);
    }

    std::string GetStorageUrl() const override {
        return _vault->VaultUrl();
    }

    Path GetDestinationRootPath() {
        return _root;
    }

    virtual void Interrupt() override {
    }

    bool CopyTo(Path path, std::string &output) override {
        if (_transfer_as_guest && GuestID().empty()) {
            output = "Cannot create guest ID";
            return false;
        }
        json11::Json::object error;
        std::string groupID = _vault->InitializeGroupTransfer(error);
        if (groupID.empty()) {
            alwaysLogAsError("Cannot create group_id", 0, {});
            output = error["error_header"].string_value() + "|" + error["error_msg"].string_value();
            return false;
        }
        Path vaultPath = _root;
        if (path.find_last_of('/') != std::string::npos) {
            vaultPath += path.substr(0, path.find_last_of('/')) + "/";
        }

        auto file_size = Utils::GetFileSize(path);
        std::string fileID = _vault->InitializeFileTransfer(groupID, path, std::to_string(file_size), vaultPath, error);
        if (fileID.empty()) {
            alwaysLogAsError("Cannot create file_id for " + path, 0, {});
            output = error["error_header"].string_value() + "|" + error["error_msg"].string_value();
            return false;
        }
        if (!_vault->UploadFileChunk(path, groupID, fileID, 5 * 1024 * 1024, error)) {
            alwaysLogAsError("Cannot upload file" + path, 0, {});
            output = error["error_header"].string_value() + "|" + error["error_msg"].string_value();
            return false;
        }
        if (!_vault->CompleteFileTransfer(groupID, fileID, std::to_string(file_size), error)) {
            alwaysLogAsError("Cannot complete file transfer " + path, 0, {});
            output = error["error_header"].string_value() + "|" + error["error_msg"].string_value();
            return false;
        }
        if (!_vault->CompleteGroupTransfer(groupID, error)) {
            alwaysLogAsError("Cannot complete group transfer " + path, 0, {});
            output = error["error_header"].string_value() + "|" + error["error_msg"].string_value();
            return false;
        }
        // Return file ID as output in case of success.
        output = fileID;
        return true;
    }

    bool InitUser() {
        return _vault->InitUser();
    }
};

class Usb2 : public Usb {
    typedef bool (Usb2::*CopyFunc)(Path, std::string &);
    CopyFunc _func;
    bool _ignore;
    bool _overwrite;
    std::mutex _lock;
    TransferPrompt &_prompt; // FD-8900: asks the operator whether to overwrite

public:
    explicit Usb2(Path path, TransferPrompt &prompt = TransferPrompt::Instance());
    bool CopyTo(Path path, std::string &err) override;

private:
    bool CopyWithConfirmation(Path path, std::string &err);
};
} // namespace TransferFiles
