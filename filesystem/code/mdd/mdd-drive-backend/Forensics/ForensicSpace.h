#pragma once

/* FD-8738: what a forensic collection needs on its destination, and what the destination can hold.
 *
 * A run writes the collected files into the run folder, then BuildPackage writes the zip beside
 * them, reads it back for the hash and the signature, and only then removes the loose files. So
 * the destination has to hold the collection twice over, and a FAT32 stick cannot hold a zip
 * of 4 GiB or more at all (its largest file is 4 GiB - 1), whatever its free space. The
 * "Requires" figure the UI shows before Start was the collection alone, and a destination that
 * passed it could still run out at packaging, with the loose files left behind.
 *
 * Two checks, one answer each: before the collection with the estimate (nothing is copied
 * when the run cannot end in a package) and before the packaging with the exact size (the
 * loose files are kept, and the Operator is told why instead of meeting ENOSPC). The pure
 * decision is Obstacle(); Inspect() is the one syscall pair. Header-only, like ForensicEngines.h. */

#include <sys/statfs.h>
#include <sys/statvfs.h>

#include <cstdint>
#include <cstdio>
#include <string>

namespace Forensics {
namespace Space {

/* FAT32's largest file: 4 GiB - 1. */
constexpr int64_t kFat32MaxFileBytes = 0xFFFFFFFFLL;
/* What the packer adds beside the archive: manifest, VERIFY.txt, signature, public key and
 * certificate, and the zip's own headers. */
constexpr int64_t kPackagingOverheadBytes = 1LL * 1024 * 1024;

#ifndef MSDOS_SUPER_MAGIC
#define MSDOS_SUPER_MAGIC 0x4d44
#endif

struct Destination {
    int64_t freeBytes = -1; // bytes an unprivileged writer may use; -1 = could not be read
    int64_t maxFileBytes = 0; // the largest file the filesystem holds; 0 = no limit that matters
    std::string fsType; // "vfat", "exfat", "ntfs", ... ("" when not known)
};

/* The destination `path` sits on, from statvfs and statfs. */
inline Destination Inspect(const std::string &path) {
    Destination out;
    struct statvfs sv {};
    if (::statvfs(path.c_str(), &sv) == 0)
        out.freeBytes = static_cast<int64_t>(sv.f_bavail) * static_cast<int64_t>(sv.f_frsize);
    struct statfs sf {};
    if (::statfs(path.c_str(), &sf) == 0) {
        switch (static_cast<unsigned long>(sf.f_type)) {
        case MSDOS_SUPER_MAGIC:
            out.fsType = "vfat";
            out.maxFileBytes = kFat32MaxFileBytes;
            break;
        case 0x2011BAB0UL: // EXFAT_SUPER_MAGIC
            out.fsType = "exfat";
            break;
        case 0x5346544EUL: // NTFS_SB_MAGIC
        case 0x65735546UL: // FUSE (ntfs-3g)
            out.fsType = "ntfs";
            break;
        case 0xEF53UL:
            out.fsType = "ext4";
            break;
        default:
            break;
        }
    }
    return out;
}

/* What a run of `collectedBytes` needs free on the destination: the loose files and, beside
 * them, the package. */
inline int64_t RequiredFor(int64_t collectedBytes) {
    return collectedBytes * 2 + kPackagingOverheadBytes;
}

/* "95.99 MB", "1.07 GB": decimal units, as the UI shows sizes. */
inline std::string Human(int64_t bytes) {
    const char *units[] = { "B", "KB", "MB", "GB", "TB" };
    double value = static_cast<double>(bytes);
    int unit = 0;
    while (value >= 1000.0 && unit < 4) {
        value /= 1000.0;
        unit += 1;
    }
    char buf[32];
    if (unit == 0)
        std::snprintf(buf, sizeof buf, "%lld B", static_cast<long long>(bytes));
    else
        std::snprintf(buf, sizeof buf, "%.2f %s", value, units[unit]);
    return buf;
}

enum class When {
    BeforeCollection, // `bytes` is the estimate: nothing has been copied yet
    BeforePackaging // `bytes` is what was collected: the loose files are on the destination
};

/* Why the run cannot end in a package on `destination`, or "" when it can. A destination whose
 * free space could not be read is not refused for it (the write will say). */
inline std::string Obstacle(const Destination &destination, int64_t bytes, When when) {
    const bool before = when == When::BeforeCollection;
    if (destination.maxFileBytes > 0 && bytes >= destination.maxFileBytes) {
        const std::string fsName = destination.fsType == "vfat" ? "FAT32" : destination.fsType;
        return "The destination is " + fsName + ", which cannot hold a file of " + Human(destination.maxFileBytes + 1) +
                " or more, and the package would be " + (before ? "about " : "") + Human(bytes) + ". " +
                (before ? "" : "The collected files are kept. ") + "Use an exFAT or NTFS destination.";
    }
    if (destination.freeBytes < 0)
        return "";
    if (before) {
        const auto required = RequiredFor(bytes);
        if (destination.freeBytes < required)
            return "Not enough free space on the destination: the collection and its package need about " +
                    Human(required) + ", " + Human(destination.freeBytes) + " is free.";
        return "";
    }
    const auto needed = bytes + kPackagingOverheadBytes;
    if (destination.freeBytes < needed)
        return "Not enough free space on the destination to package: " + Human(needed) +
                " is needed beside the collected files, " + Human(destination.freeBytes) +
                " is free. The collected files are kept.";
    return "";
}

} // namespace Space
} // namespace Forensics
