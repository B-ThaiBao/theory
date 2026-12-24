#include "InPlaceQuarantine.h"

#include "AesZip.h"
#include "Passphrase.h"
#include "QuarantineIo.h"

#include <openssl/rand.h>

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <algorithm>
#include <cctype>
#include <cerrno>
#include <ctime>
#include <filesystem>

#ifndef RENAME_NOREPLACE
#define RENAME_NOREPLACE (1 << 0)
#endif

namespace fs = std::filesystem;

namespace Quarantine {

namespace {

constexpr const char *kZipSuffix = ".zip";
constexpr const char *kRecordSuffix = ".txt";
constexpr const char *kPartialSuffix = ".partial";
constexpr const char *kRestoreTempPrefix = ".restore-";
/* Every file name we create must fit the 255-byte limit of ext4 and the
 * 255-UTF-16-unit limit of NTFS/exFAT. A UTF-8 byte count never undercounts
 * UTF-16 units, so bytes are the safe measure for both. */
constexpr std::size_t kMaxNameBytes = 255;
constexpr int kMaxNameSuffix = 9999;
constexpr int kZipAttempts = 3;
constexpr std::size_t kMaxRecordBytes = 1 << 20;
constexpr std::size_t kMaxKeptExtensionBytes = 16;
/* Free space wanted beyond the file itself: the record, ZIP headers and the deflate
 * overhead of data that does not compress (~5 bytes per 16 KiB, covered by size/1000). */
constexpr uint64_t kQuarantineSpaceMargin = 1u << 20;

std::string Join(const std::string &dir, const std::string &name) {
    return dir.empty() || dir.back() == '/' ? dir + name : dir + "/" + name;
}

bool EndsWith(const std::string &s, const std::string &suffix) {
    return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

std::string AsciiLower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return s;
}

/* Cuts s to at most max bytes without splitting a UTF-8 sequence. */
std::string TruncateUtf8(const std::string &s, std::size_t max) {
    if (s.size() <= max)
        return s;
    std::size_t len = max;
    while (len > 0 && (static_cast<unsigned char>(s[len]) & 0xC0) == 0x80)
        --len;
    return s.substr(0, len);
}

/* "<name>" or "<name>(n)", with the original file name shortened if the longest
 * name built from it ("<stem>.txt.partial") would not fit. The extension is kept
 * when short, so a truncated "...dll" stays recognisable. */
std::string StemFor(const std::string &file_name, int n) {
    const std::string counter = n ? "(" + std::to_string(n) + ")" : "";
    const std::size_t budget = kMaxNameBytes - std::string(kRecordSuffix).size() - std::string(kPartialSuffix).size() - counter.size();
    if (file_name.size() <= budget)
        return file_name + counter;
    const std::size_t dot = file_name.find_last_of('.');
    if (dot != std::string::npos && dot > 0 && file_name.size() - dot <= kMaxKeptExtensionBytes) {
        const std::string ext = file_name.substr(dot);
        return TruncateUtf8(file_name.substr(0, dot), budget - ext.size()) + ext + counter;
    }
    return TruncateUtf8(file_name, budget) + counter;
}

/* Relative, '/'-separated, and free of ".", ".." and empty components: a record
 * comes from the scanned volume and must not steer a restore outside it. */
bool IsSafeRelativePath(const std::string &p) {
    if (p.empty() || p.front() == '/' || p.find('\0') != std::string::npos)
        return false;
    std::size_t start = 0;
    for (;;) {
        const std::size_t slash = p.find('/', start);
        const std::string part = p.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
        if (part.empty() || part == "." || part == "..")
            return false;
        if (slash == std::string::npos)
            return true;
        start = slash + 1;
    }
}

/* file relative to volume_root, '/'-separated; empty when it is not under it. */
std::string RelativeUnder(const std::string &volume_root, const std::string &file) {
    const fs::path root = fs::path(volume_root).lexically_normal();
    const fs::path rel = fs::path(file).lexically_normal().lexically_relative(root);
    const std::string s = rel.generic_string();
    return IsSafeRelativePath(s) ? s : std::string();
}

std::string BaseName(const std::string &relative_path) {
    const auto slash = relative_path.find_last_of('/');
    return slash == std::string::npos ? relative_path : relative_path.substr(slash + 1);
}

std::string ParentDir(const std::string &path) {
    return fs::path(path).parent_path().string();
}

/* 0 on success, otherwise an errno. Never replaces an existing `to`. */
int MoveNoReplace(const std::string &from, const std::string &to) {
#ifdef SYS_renameat2
    if (::syscall(SYS_renameat2, AT_FDCWD, from.c_str(), AT_FDCWD, to.c_str(), RENAME_NOREPLACE) == 0)
        return 0;
    if (errno != EINVAL && errno != ENOSYS && errno != ENOTSUP)
        return errno;
#endif
    // FUSE filesystems (ntfs-3g) may not take RENAME_NOREPLACE; link() fails on an existing target.
    if (::link(from.c_str(), to.c_str()) == 0) {
        ::unlink(from.c_str());
        return 0;
    }
    if (errno != EPERM && errno != ENOTSUP && errno != ENOSYS)
        return errno;
    /* FAT and exFAT have no hard links either. Check, then rename: a file created
     * at `to` in between would be replaced, which nothing on an offline volume does. */
    struct stat st {};
    if (::lstat(to.c_str(), &st) == 0)
        return EEXIST;
    return ::rename(from.c_str(), to.c_str()) == 0 ? 0 : errno;
}

bool ReadSmallFile(const std::string &path, std::string &content, std::string &err) {
    UniqueFd fd(::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC));
    if (!fd.valid()) {
        err = ErrnoReason(errno);
        return false;
    }
    content.clear();
    char buf[8192];
    for (;;) {
        long n = ReadSome(fd.get(), buf, sizeof(buf), err);
        if (n < 0)
            return false;
        if (n == 0)
            return true;
        content.append(buf, std::size_t(n));
        if (content.size() > kMaxRecordBytes) {
            err = "Record is too large";
            return false;
        }
    }
}

/* Lowercased names already in the directory. NTFS and exFAT are case-insensitive
 * for Windows even when Linux created the names, so "Bob.dll.zip" and
 * "bob.dll.zip" must not both be handed out. */
std::set<std::string> LowercaseNamesIn(const std::string &dir) {
    std::set<std::string> names;
    if (DIR *d = ::opendir(dir.c_str())) {
        while (dirent *e = ::readdir(d))
            names.insert(AsciiLower(e->d_name));
        ::closedir(d);
    }
    return names;
}

bool IsRegularFile(const std::string &path) {
    struct stat st {};
    return ::lstat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

/* Fails unless <volume_root>/OPSWAT_Quarantine is a real directory (not a symlink
 * that could point off the volume); creates it when absent. */
bool EnsureQuarantineDir(const std::string &dir, std::string &err) {
    if (::mkdir(dir.c_str(), 0755) != 0 && errno != EEXIST) {
        err = "Cannot create " + std::string(kQuarantineDirName) + ": " + ErrnoReason(errno);
        return false;
    }
    struct stat st {};
    if (::lstat(dir.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) {
        err = std::string(kQuarantineDirName) + " is not a directory";
        return false;
    }
    return true;
}

struct ReservedNames {
    std::string zip; // absolute; created empty and still open
    std::string record; // absolute; does not exist yet
    std::string partial; // absolute; does not exist yet
    UniqueFd zip_fd;
};

bool ReserveNames(const std::string &dir, const std::string &file_name, ReservedNames &out, std::string &err) {
    const std::set<std::string> taken = LowercaseNamesIn(dir);
    for (int n = 0; n <= kMaxNameSuffix; ++n) {
        const std::string stem = StemFor(file_name, n);
        const std::string zipName = stem + kZipSuffix, recordName = stem + kRecordSuffix;
        const std::string partialName = recordName + kPartialSuffix;
        if (taken.count(AsciiLower(zipName)) || taken.count(AsciiLower(recordName)) || taken.count(AsciiLower(partialName)))
            continue;
        // O_EXCL makes the reservation atomic against a concurrent quarantine.
        UniqueFd fd(::open(Join(dir, zipName).c_str(), O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644));
        if (!fd.valid()) {
            if (errno == EEXIST)
                continue;
            err = ErrnoReason(errno);
            return false;
        }
        if (IsRegularFile(Join(dir, recordName)) || IsRegularFile(Join(dir, partialName))) {
            fd = UniqueFd();
            ::unlink(Join(dir, zipName).c_str());
            continue;
        }
        out.zip = Join(dir, zipName);
        out.record = Join(dir, recordName);
        out.partial = Join(dir, partialName);
        out.zip_fd = std::move(fd);
        return true;
    }
    err = "No free quarantine file name";
    return false;
}

/* Puts a ZIP's content back at `target`, which must not exist. Used to roll back
 * a quarantine whose last step failed after the original was removed. */
bool ExtractTo(const std::string &zip, const std::string &password, const std::string &target, std::string &err) {
    UniqueFd in(::open(zip.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC));
    if (!in.valid()) {
        err = ErrnoReason(errno);
        return false;
    }
    UniqueFd out(::open(target.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644));
    if (!out.valid()) {
        err = ErrnoReason(errno);
        return false;
    }
    AesZip::EntryInfo info;
    const int outFd = out.get();
    bool ok = AesZip::ReadSingleEntry(
                      in.get(), password, [outFd](const unsigned char *p, std::size_t n, std::string &e) { return WriteAll(outFd, p, n, e); },
                      info, err) &&
            FsyncFd(outFd, err) && out.close(err);
    if (!ok)
        ::unlink(target.c_str());
    return ok;
}

/* One pass of steps 3-4: zip the file, verify the ZIP, and confirm the file on
 * disk still holds what the ZIP holds. `changed` reports a mid-way change. */
bool ZipAndVerify(const std::string &file, ReservedNames &names, const std::string &entry_name, const std::string &password,
        std::string &zipSha256, bool &changed, std::string &err, const CancelCheck &cancelled) {
    changed = false;
    if (::ftruncate(names.zip_fd.get(), 0) != 0 || ::lseek(names.zip_fd.get(), 0, SEEK_SET) != 0) {
        err = ErrnoReason(errno);
        return false;
    }
    UniqueFd src(::open(file.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC));
    struct stat srcStat {};
    if (!src.valid() || ::fstat(src.get(), &srcStat) != 0) {
        err = ErrnoReason(errno);
        return false;
    }
    if (!S_ISREG(srcStat.st_mode)) {
        err = "Not a regular file";
        return false;
    }
    if (!AesZip::WriteSingleEntry(src.get(), names.zip_fd.get(), entry_name, password, err, cancelled)) {
        // Written to while it was archived: the caller zips it again, as for a change seen below.
        if (err == AesZip::kSourceChanged) {
            changed = true;
            return true;
        }
        return false;
    }
    if (!FsyncFd(names.zip_fd.get(), err))
        return false;

    AesZip::EntryInfo info;
    std::string verifyErr;
    // A sink only so a cancel can stop the verification pass between chunks; it keeps nothing.
    AesZip::Sink checkCancel;
    if (cancelled) {
        checkCancel = [&cancelled](const unsigned char *, std::size_t, std::string &e) {
            if (!cancelled())
                return true;
            e = kCancelled;
            return false;
        };
    }
    if (!AesZip::ReadSingleEntry(names.zip_fd.get(), password, checkCancel, info, verifyErr)) {
        err = verifyErr == kCancelled ? verifyErr : "ZIP verification failed: " + verifyErr;
        return false;
    }
    zipSha256 = info.sha256;

    /* Re-open by path: an editor that saves by writing a new file and renaming it
     * over the old one leaves `src` on the old inode, and it is the path that is
     * about to be removed. */
    UniqueFd now(::open(file.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC));
    struct stat nowStat {};
    if (!now.valid() || ::fstat(now.get(), &nowStat) != 0) {
        err = ErrnoReason(errno);
        return false;
    }
    std::string diskSha256;
    if (!Sha256OfFd(now.get(), diskSha256, err, cancelled))
        return false;
    changed = nowStat.st_ino != srcStat.st_ino || nowStat.st_dev != srcStat.st_dev || diskSha256 != zipSha256;
    return true;
}

bool WriteRecord(const std::string &path, const std::string &content, std::string &err) {
    UniqueFd fd(::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644));
    if (!fd.valid()) {
        err = ErrnoReason(errno);
        return false;
    }
    if (WriteAll(fd.get(), content.data(), content.size(), err) && FsyncFd(fd.get(), err) && fd.close(err))
        return true;
    ::unlink(path.c_str());
    return false;
}

QuarantineResult Failed(std::string reason) {
    QuarantineResult r;
    r.outcome = Outcome::Failed;
    r.reason = std::move(reason);
    return r;
}

QuarantineResult Cancelled() {
    QuarantineResult r;
    r.outcome = Outcome::Cancelled;
    return r;
}

} // namespace

std::string QuarantineResult::ReportText() const {
    switch (outcome) {
        case Outcome::Success:
            return "Success";
        case Outcome::SuccessFileChanged:
            return "Success - File changed since scan";
        case Outcome::Failed:
            return "Failed - " + reason;
        case Outcome::NotQuarantined:
        case Outcome::Cancelled: // nothing was changed on the volume
        default:
            return "Not Quarantined";
    }
}

bool IsQuarantinedReportEntry(const json11::Json &report_json) {
    return !report_json["quarantine_path"].string_value().empty();
}

json11::Json ReportJson(const QuarantineResult &result, const std::string &volume_root) {
    json11::Json::object entry{ { "result", result.ReportText() } };
    if (result.outcome == Outcome::Success || result.outcome == Outcome::SuccessFileChanged) {
        entry["quarantine_path"] = RelativeUnder(volume_root, result.zip_path);
        entry["quarantined_sha256"] = result.quarantined_sha256;
    }
    return entry;
}

namespace {

QuarantineResult QuarantineFileOnto(const QuarantineRequest &req) {
    const std::string rel = RelativeUnder(req.volume_root, req.file);
    if (rel.empty())
        return Failed("File is not on the scanned volume");
    struct stat st {};
    if (::lstat(req.file.c_str(), &st) != 0)
        return Failed(ErrnoReason(errno));
    if (!S_ISREG(st.st_mode))
        return Failed("Not a regular file");

    const std::string dir = Join(req.volume_root, kQuarantineDirName);
    std::string err;
    if (!EnsureQuarantineDir(dir, err))
        return Failed(err);

    const std::string fileName = BaseName(rel);
    ReservedNames names;
    if (!ReserveNames(dir, fileName, names, err))
        return Failed(err);
    auto discardZip = [&names]() {
        names.zip_fd = UniqueFd();
        ::unlink(names.zip.c_str());
    };

    const std::string password = GeneratePassphrase(err);
    if (password.empty()) {
        discardZip();
        return Failed(err);
    }

    std::string zipSha256;
    bool changed = true;
    for (int attempt = 0; attempt < kZipAttempts && changed; ++attempt) {
        if (!ZipAndVerify(req.file, names, fileName, password, zipSha256, changed, err, req.cancelled)) {
            discardZip();
            return err == kCancelled ? Cancelled() : Failed(err);
        }
    }
    if (changed) {
        discardZip();
        return Failed("File kept changing during quarantine");
    }
    if (!names.zip_fd.close(err)) {
        ::unlink(names.zip.c_str());
        return Failed(err);
    }

    QuarantineRecord record;
    record.original_path = rel;
    record.quarantine_path = std::string(kQuarantineDirName) + "/" + BaseName(names.zip);
    record.scan_result = req.scan_result;
    record.scan_sha256 = LowerHex(req.scan_sha256);
    record.quarantined_sha256 = zipSha256;
    record.zip_password = password;
    record.quarantine_time = FormatUtc(req.now ? req.now : (long long)std::time(nullptr));
    record.engines = req.engines;
    record.scan_type = req.scan_type;
    record.engines_detected = req.engines_detected;
    record.engines_total = req.engines_total;

    if (!WriteRecord(names.partial, RenderRecord(record), err) || !FsyncDir(dir, err)) {
        ::unlink(names.partial.c_str());
        ::unlink(names.zip.c_str());
        return Failed("Cannot write the quarantine record: " + err);
    }

    /* FD-8320: the last point a cancel can still undo everything. Past the unlink the file
     * IS quarantined, and the rest runs to the end so it has its record. */
    if (req.cancelled && req.cancelled()) {
        ::unlink(names.partial.c_str());
        ::unlink(names.zip.c_str());
        return Cancelled();
    }
    if (::unlink(req.file.c_str()) != 0) {
        const std::string reason = ErrnoReason(errno);
        ::unlink(names.partial.c_str());
        ::unlink(names.zip.c_str());
        return Failed("Cannot remove the original file: " + reason);
    }
    std::string ignored;
    FsyncDir(ParentDir(req.file), ignored);

    if (int e = MoveNoReplace(names.partial, names.record)) {
        /* The original is gone and the ZIP is its only copy: put it back. If even
         * that fails, keep the ZIP and the .partial record (it has the password)
         * rather than lose the file. */
        const std::string reason = "Cannot finalize the quarantine record: " + ErrnoReason(e);
        if (ExtractTo(names.zip, password, req.file, err)) {
            ::unlink(names.partial.c_str());
            ::unlink(names.zip.c_str());
            return Failed(reason);
        }
        return Failed(reason + "; the file is kept in " + names.zip + " with its password in " + names.partial);
    }
    FsyncDir(dir, ignored);

    QuarantineResult result;
    result.outcome = record.scan_sha256.empty() || record.scan_sha256 == zipSha256 ? Outcome::Success : Outcome::SuccessFileChanged;
    result.zip_path = names.zip;
    result.record_path = names.record;
    result.quarantined_sha256 = zipSha256;
    return result;
}

} // namespace

bool HasRoomToQuarantine(const std::string &volume_root, uint64_t file_size, std::string &err) {
    struct statvfs vfs {};
    if (::statvfs(volume_root.c_str(), &vfs) != 0) {
        err = ErrnoReason(errno);
        return false;
    }
    const uint64_t available = uint64_t(vfs.f_bavail) * uint64_t(vfs.f_frsize);
    if (available < file_size + file_size / 1000 + kQuarantineSpaceMargin) {
        err = "Insufficient free space";
        return false;
    }
    return true;
}

QuarantineResult QuarantineFile(const QuarantineRequest &req) {
    /* Room first: a volume that cannot take the ZIP gets no OPSWAT_Quarantine either. The
     * check is an estimate (stored, not compressed); if the volume fills up anyway, a
     * directory this call created is taken away again below. */
    struct stat st {};
    if (::lstat(req.file.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
        std::string err;
        if (!HasRoomToQuarantine(req.volume_root, uint64_t(st.st_size), err))
            return Failed(err);
    }
    const std::string dir = Join(req.volume_root, kQuarantineDirName);
    struct stat dirStat {};
    const bool dirExisted = ::lstat(dir.c_str(), &dirStat) == 0;

    QuarantineResult result = QuarantineFileOnto(req);
    if ((result.outcome == Outcome::Failed || result.outcome == Outcome::Cancelled) && !dirExisted)
        ::rmdir(dir.c_str()); // only succeeds while empty: nothing else is ever removed
    return result;
}

namespace {

QuarantineItem InspectRecord(const std::string &volume_root, const std::string &record_path, bool verify_contents) {
    QuarantineItem item;
    item.record_path = record_path;
    std::string content, err;
    if (!ReadSmallFile(record_path, content, err) || !ParseRecord(content, item.record, err)) {
        item.detail = err;
        return item;
    }
    const QuarantineRecord &r = item.record;
    const std::string prefix = std::string(kQuarantineDirName) + "/";
    if (!IsSafeRelativePath(r.original_path) || !IsSafeRelativePath(r.quarantine_path) || r.quarantine_path.compare(0, prefix.size(), prefix) != 0 ||
            r.quarantine_path.find('/', prefix.size()) != std::string::npos) {
        item.detail = "Record points outside the volume or outside " + std::string(kQuarantineDirName);
        return item;
    }
    item.zip_path = Join(volume_root, r.quarantine_path);
    item.original_file = Join(volume_root, r.original_path);
    struct stat st {};
    item.original_exists = ::lstat(item.original_file.c_str(), &st) == 0;
    if (!IsRegularFile(item.zip_path)) {
        item.state = ItemState::ZipMissing;
        item.detail = "Quarantined ZIP is missing";
        return item;
    }
    item.state = ItemState::Valid;
    if (!verify_contents)
        return item;

    UniqueFd fd(::open(item.zip_path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC));
    AesZip::EntryInfo info;
    if (!fd.valid() || !AesZip::ReadSingleEntry(fd.get(), r.zip_password, nullptr, info, err)) {
        item.state = ItemState::ZipMismatch;
        item.detail = fd.valid() ? err : ErrnoReason(errno);
    } else if (info.sha256 != LowerHex(r.quarantined_sha256)) {
        item.state = ItemState::ZipMismatch;
        item.detail = "Quarantined file does not match the recorded SHA256";
    } else if (info.name != BaseName(r.original_path)) {
        item.state = ItemState::ZipMismatch;
        item.detail = "Quarantined file name does not match the record";
    }
    return item;
}

} // namespace

QuarantineItem InspectQuarantineRecord(const std::string &volume_root, const std::string &record_path, bool verify_contents) {
    return InspectRecord(volume_root, record_path, verify_contents);
}

std::vector<QuarantineItem> ListQuarantine(const std::string &volume_root, bool verify_contents) {
    std::vector<QuarantineItem> items;
    const std::string dir = Join(volume_root, kQuarantineDirName);
    std::vector<std::string> records;
    if (DIR *d = ::opendir(dir.c_str())) {
        while (dirent *e = ::readdir(d)) {
            const std::string name = e->d_name;
            if (EndsWith(AsciiLower(name), kRecordSuffix) && IsRegularFile(Join(dir, name)))
                records.push_back(Join(dir, name));
        }
        ::closedir(d);
    }
    std::sort(records.begin(), records.end());
    for (auto &path : records)
        items.push_back(InspectRecord(volume_root, path, verify_contents));
    return items;
}

std::vector<std::string> QuarantineFilesToCollect(const std::string &volume_root) {
    std::vector<std::string> files;
    for (const auto &item : ListQuarantine(volume_root, false)) {
        if (item.state != ItemState::Valid && item.state != ItemState::ZipMissing)
            continue; // not a Quarantine Record: nothing it names is trusted
        files.push_back(item.record_path);
        if (item.state == ItemState::Valid)
            files.push_back(item.zip_path);
    }
    std::sort(files.begin(), files.end());
    return files;
}

std::set<std::string> ValidQuarantineZips(const std::string &volume_root) {
    std::set<std::string> zips;
    for (auto &item : ListQuarantine(volume_root, true))
        if (item.state == ItemState::Valid)
            zips.insert(item.zip_path);
    return zips;
}

RestoreResult RestoreFile(const std::string &volume_root, const std::string &record_path) {
    RestoreResult result;
    QuarantineItem item = InspectRecord(volume_root, record_path, false);
    if (item.state != ItemState::Valid) {
        result.reason = item.detail;
        return result;
    }
    if (item.original_exists) {
        result.reason = "A file already exists at the original location";
        return result;
    }

    // Extract next to the ZIP, on the same volume, so putting it back is a rename.
    unsigned char rnd[8];
    if (RAND_bytes(rnd, sizeof(rnd)) != 1) {
        result.reason = "CSPRNG failure";
        return result;
    }
    std::string tag;
    for (unsigned char c : rnd)
        tag += "0123456789abcdef"[c >> 4], tag += "0123456789abcdef"[c & 0xf];
    const std::string temp = Join(ParentDir(item.zip_path), kRestoreTempPrefix + tag + ".tmp");

    UniqueFd in(::open(item.zip_path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC));
    UniqueFd out(::open(temp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644));
    if (!in.valid() || !out.valid()) {
        result.reason = ErrnoReason(errno);
        if (out.valid())
            ::unlink(temp.c_str());
        return result;
    }
    auto fail = [&](std::string reason) {
        ::unlink(temp.c_str());
        result.reason = std::move(reason);
        return result;
    };
    AesZip::EntryInfo info;
    std::string err;
    const int outFd = out.get();
    if (!AesZip::ReadSingleEntry(
                in.get(), item.record.zip_password,
                [outFd](const unsigned char *p, std::size_t n, std::string &e) { return WriteAll(outFd, p, n, e); }, info, err))
        return fail("Cannot extract the quarantined file: " + err);
    if (info.sha256 != LowerHex(item.record.quarantined_sha256))
        return fail("Quarantined file does not match the recorded SHA256");
    if (!FsyncFd(outFd, err) || !out.close(err))
        return fail(err);
    if (info.mtime) {
        const struct timespec times[2] = { { 0, UTIME_OMIT }, { info.mtime, 0 } };
        ::utimensat(AT_FDCWD, temp.c_str(), times, AT_SYMLINK_NOFOLLOW);
    }

    std::error_code ec;
    fs::create_directories(ParentDir(item.original_file), ec);
    if (ec)
        return fail("Cannot recreate the original folder: " + ErrnoReason(ec.value()));
    if (int e = MoveNoReplace(temp, item.original_file))
        return fail(e == EEXIST ? "A file already exists at the original location" : ErrnoReason(e));
    result.ok = true;
    result.restored_path = item.original_file;

    /* The ZIP goes only after the restored file is durable: until then it is the
     * file's only copy. A ZIP that will not go away does not undo the restore. */
    if (!FsyncDir(ParentDir(item.original_file), err)) {
        result.warning = "The quarantined ZIP was kept: " + err;
        return result;
    }
    if (::unlink(item.zip_path.c_str()) != 0) {
        result.warning = "Cannot remove the quarantined ZIP: " + ErrnoReason(errno);
        return result;
    }
    FsyncDir(ParentDir(item.zip_path), err);
    return result;
}

} // namespace Quarantine
