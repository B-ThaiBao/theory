#include "media.h"

#include "MediaManager.h"

#include "../xplat/utils/Logging.h"
#include <sys/ioctl.h>
#include <filesystem>
#include <fstream>
#include <regex>
#include <string>

#include "DeviceLayout.h"
#include "TaskController.h"
#include "Utils.h"

using namespace std;
using namespace Utils;
using namespace json11;

BitLocker::BitLocker() {
    ImportRecoveryKey();
}

void BitLocker::ImportRecoveryKey() {
    string filePath = mdd::DeviceLayout::Data("tools/bitlocker/bitlocker.key"); // File path
    regex keyRgx(R"((\d{6}-?){8})"); // Rgx recovery key
    smatch matches; // Regex groups

    logWrite(LogLevel::info, 0, simple_format("Importing bitlocker keys from {%}", filePath), 0);

    // Read bitlocker.key file with UTF-16 encoding and convert to UTF-8
    auto bitlockerKey = string_cast<string>(MediaManager::MakeUtf16FromBuffer(
            MediaManager::ReadFile(filePath, ios::binary)));

    // Import the recovery key only
    for (sregex_iterator it = sregex_iterator(bitlockerKey.begin(), bitlockerKey.end(), keyRgx);
            it != sregex_iterator(); ++it) {
        _recoveryPwdList.push_back((*it).str());
    }
    traceInfo(simple_format("Imported {%} key(s)!", _recoveryPwdList.size()), 0);
}

bool BitLocker::Detect(Volume vol) {
    logWrite(LogLevel::info, 0, simple_format("[%]: Detecting Bitlocker...", vol.GetDevNode()), 0);

    // FileSystem of BitLocker volume is marked as BitLocker
    auto isBitLocker = (vol.GetFsTypeInfo() == "BitLocker");

    logMessage(simple_format("isBitLocker={%}", isBitLocker ? "true" : "false"));

    if (!isBitLocker)
        return isBitLocker;

    GetKeyId(vol);
    vol._hackForBitlockerMounted = true;
    auto searchMaps = MediaManager::I().GetCombineBitlockerKeys();
    if (auto keyId = vol._info["bitlockerKeyId"].string_value(); !keyId.empty() && searchMaps.count(keyId)) {
        vol._hackForBitlockerKey = searchMaps.at(keyId);
    }
    MediaManager::I().UpdateAddVolume(vol);
    return isBitLocker;
}

void BitLocker::GetKeyId(Volume &vol) {
    std::string keyId = "";

    {
        std::string output;
        auto cmd = simple_format(R"(sudo cryptsetup bitlkDump % | awk '/Protection:.*recovery passphrase/{print prev} {prev=$0}' | awk '{print $2}')", vol.GetDevNode());
        auto error = Utils::SimpleSpawn(cmd, output);
        output = trim(output);

        if (0 != error) {
            keyId = "";
            logError(simple_format("Failed: output={%}", output), error);
        } else {
            keyId = trim(output);
            traceInfo(simple_format("Succeeded: bitlockerKeyId={%}", keyId), 0);
        }
    }

    std::transform(keyId.begin(), keyId.end(), keyId.begin(), ::toupper);
    vol._info["bitlockerKeyId"] = keyId;
}

bool BitLocker::IsClearKeyProtected(Volume &vol) {
    // "Waiting for activation"/suspended volumes expose the VMK via a clear-key
    // protector, shown by cryptsetup as: "Protection: VMK protected with clear key".
    std::string output;
    auto cmd = simple_format(R"(sudo cryptsetup bitlkDump % | grep -qi 'Protection:.*clear key')", vol.GetDevNode());
    auto error = Utils::SimpleSpawn(cmd, output);
    bool isClearKey = (0 == error);
    alwaysLogAsInfo("[BitLocker::IsClearKeyProtected]", 0, json11::Json::object({ { "devNode", vol.GetDevNode() }, { "clearKey", isClearKey } }));
    return isClearKey;
}

namespace {

// FD-7588: size in bytes of the block device behind devNode, 0 when it can't be read.
uint64_t GetBlockDeviceSize(const std::string &devNode) {
    std::string output;
    auto cmd = simple_format("blockdev --getsize64 % 2>&1", devNode);
    auto error = Utils::SimpleSpawn(cmd, output);
    if (0 != error) {
        logWrite(LogLevel::warn, error, simple_format("[BitLocker] cannot read size of {%}: {%}", devNode, trim(output)), 0);
        return 0;
    }
    try {
        return std::stoull(trim(output));
    } catch (const std::exception &e) {
        logWrite(LogLevel::warn, 0, simple_format("[BitLocker] unexpected blockdev output for {%}: {%}", devNode, trim(output)), 0);
        return 0;
    }
}

// FD-7588: how much of dislocker's virtual volume may safely be mounted - the smaller of
// what dislocker exposes and what the partition physically provides. Returns 0 when there
// is nothing to clamp, which tells losetup to use the whole image.
uint64_t ClampedImageSize(const fs::path &image, const std::string &devNode) {
    std::error_code ec;
    uint64_t imageSize = fs::file_size(image, ec);
    if (ec)
        imageSize = 0;

    uint64_t deviceSize = GetBlockDeviceSize(devNode);
    bool clamped = (imageSize != 0 && deviceSize != 0 && imageSize > deviceSize);

    alwaysLogAsInfo("[BitLocker] dislocker image size vs partition size", 0,
            json11::Json::object({ { "devNode", devNode }, { "imageSize", std::to_string(imageSize) },
                    { "deviceSize", std::to_string(deviceSize) }, { "clamped", clamped } }));

    return clamped ? deviceSize : 0;
}

} // namespace

void BitLocker::Decrypt(Volume vol) {
    if (vol.IsEmpty() || vol.GetDriveId().empty()) {
        vol._driveState = Volume::driveState::failed;
        logError("devNode or driveID is empty, set driveState={failed}", 1);
        MediaManager::I().UpdateAddVolume(vol);
        return;
    }

    string mapperPath = simple_format("/dev/mapper/%", vol.GetDriveId());
    string mountPoint = simple_format("%/%/", mdd::DeviceLayout::Media(), vol.GetDriveId());
    Filesystem::MakePath(mountPoint);

    string output;
    uint16_t error = 1;
    // FD-7588: set when dislocker handed us the clear-text volume but the mount of it
    // failed, so the failure can be reported as what it is rather than as a bad credential.
    bool unlockedButNotMounted = false;

    // Decrypt a "waiting for activation" / suspended BitLocker volume directly with
    // dislocker and loop-mount the resulting clear-text image. keyArg selects the
    // dislocker decryption mean: "-c" for the clear-key protector (FD-6255, no
    // credentials), or "-p'<recovery>'" for a recovery passphrase (FD-5340).
    auto dislockerDecrypt = [&](std::string keyArg, std::string censoredKeyArg) {
        std::string dislocker_output;
        std::error_code ec;
        std::string tmp_mpoint = simple_format("%/tmp_mpoint_%/", mdd::DeviceLayout::Media(), vol.GetDriveId());
        Utils::RemoveFile(tmp_mpoint, ec);
        fs::create_directories(tmp_mpoint, ec);

        // Mount
        std::string dislocker_cmd, dislocker_censoredCmd;
        if (MediaManager::I().GetMountRwFlag()) { //mount rw
            alwaysLogAsInfo("[BitLocker::Decrypt] dislocker decrypt read-write", 0, {});
            dislocker_cmd = simple_format(R"END(dislocker -V % % -- -o nonempty % 2>&1)END", vol.GetDevNode(), keyArg, tmp_mpoint);
            dislocker_censoredCmd = simple_format(R"END(dislocker -V % % -- -o nonempty % 2>&1)END", vol.GetDevNode(), censoredKeyArg, tmp_mpoint);
        } else { //mount ro
            alwaysLogAsInfo("[BitLocker::Decrypt] dislocker decrypt read-only", 0, {});
            dislocker_cmd = simple_format(R"END(dislocker -r -V % % -- -o nonempty % 2>&1)END", vol.GetDevNode(), keyArg, tmp_mpoint);
            dislocker_censoredCmd = simple_format(R"END(dislocker -r -V % % -- -o nonempty % 2>&1)END", vol.GetDevNode(), censoredKeyArg, tmp_mpoint);
        }

        auto ret_value = Utils::SimpleSpawn(dislocker_cmd, dislocker_output);
        error = ret_value; /* forward result */
        unlockedButNotMounted = false; /* FD-7588: this attempt has not unlocked anything yet */
        output = dislocker_output; /* forward result */
        alwaysLogAsInfo("[BitLocker::Decrypt] dislocker decrypt result", 0, json11::Json::object({ { "cmd", dislocker_censoredCmd }, { "ret", ret_value }, { "output", dislocker_output } }));

        if (ret_value == 0) {
            auto dislocker_file = fs::path(tmp_mpoint) / "dislocker-file";
            std::error_code ec;
            if (fs::exists(dislocker_file, ec)) {
                // FD-7588: dislocker sizes its virtual volume from the boot record in the
                // volume's first sector. On a volume that was shrunk while BitLocker was
                // on - Windows takes the space off the end of C: to grow the WinRE
                // partition - that sector still carries the pre-shrink geometry, so the
                // virtual volume outruns the partition backing it. Every read past the
                // partition end comes back as EIO and kills the mount even though the
                // unlock succeeded, so cap the loop device at what the partition provides.
                auto sizeLimit = ClampedImageSize(dislocker_file, vol.GetDevNode());
                auto loopOpts = simple_format("%,loop,sizelimit=%",
                        MediaManager::I().GetMountRwFlag() ? "rw" : "ro", sizeLimit);

                // FD-7588: dislocker itself runs read-only unless the rw flag is set, so
                // say so on the mount too instead of letting it default to rw. Let the
                // kernel detect the type first, which keeps BitLocker-To-Go (FAT/exFAT)
                // volumes working, then fall back to the two NTFS drivers - a volume
                // suspended mid-conversion carries a dirty NTFS that only ntfs-3g takes,
                // and only when told to force it.
                std::vector<std::string> attempts = {
                    simple_format("mount -o % % % 2>&1", loopOpts, dislocker_file, mountPoint),
                    simple_format("mount -t ntfs3 -o % % % 2>&1", loopOpts, dislocker_file, mountPoint),
                    simple_format("mount -t ntfs-3g -o %,force % % 2>&1", loopOpts, dislocker_file, mountPoint),
                };

                for (const auto &cmd : attempts) {
                    std::string local_output;
                    auto ret = Utils::SimpleSpawn(cmd, local_output);
                    error = ret; /* forward result */
                    output = local_output; /* forward result */
                    alwaysLogAsInfo("[BitLocker::Decrypt]", 0, json11::Json::object({ { "cmd", cmd }, { "ret", ret }, { "output", local_output } }));
                    if (0 == ret)
                        break;
                }
                unlockedButNotMounted = (0 != error);
                if (0 == error) // FD-8543: later remounts and ntfscat read this image, not /dev/mapper
                    vol.SetClearTextSource(dislocker_file.string(), simple_format("loop,sizelimit=%", sizeLimit));
            } else {
                // FD-7588: dislocker claimed success without leaving an image behind.
                // error still carries dislocker's 0 here, which the caller would read as
                // a decrypted volume even though nothing was ever mounted.
                error = 1;
                unlockedButNotMounted = true;
                logError(simple_format("dislocker left no image at {%}", dislocker_file.string()), error);
            }

            if (0 != error) {
                // FD-7588: the dislocker FUSE mount survives a failed mount, and the
                // failure path clears the volume's mount point so BitLocker::Unmount
                // returns early and never tears it down. The daemons then pile up - seven
                // were live in one reported session - and the next attempt removes the
                // mount point from under them, which is what corrupts the FUSE state that
                // MediaManager::MountVolume already warns about. Unmounting here also
                // stops the daemon.
                std::string cleanup_output;
                auto cleanup_cmd = simple_format(R"(umount -l "%" 2>&1)", tmp_mpoint);
                auto cleanup_ret = Utils::SimpleSpawn(cleanup_cmd, cleanup_output);
                alwaysLogAsInfo("[BitLocker::Decrypt] cleanup after failed mount", 0,
                        json11::Json::object({ { "cmd", cleanup_cmd }, { "ret", cleanup_ret }, { "output", cleanup_output } }));
            }
        }
    };

    auto decryptFn = [&](std::string passphrase, DecryptType type) {
        std::string cmd;
        std::string censoredCmd;
        traceInfo("Decrypting using "s + (type == DecryptType::PASSWORD ? "password" : "recovery key"), 0);

        // FD-7754: the passphrase is caller-supplied; feed it to cryptsetup as one quoted
        // literal (printf, not echo, so backslashes and a leading '-' survive as well).
        cmd = "printf '%s\\n' " + Utils::ShellQuote(passphrase) + simple_format(" | cryptsetup -v open --type=bitlk % % 2>&1", vol.GetDevNode(), vol.GetDriveId());
        censoredCmd = "printf '%s\\n' '[censored]'" + simple_format(" | cryptsetup -v open --type=bitlk % % 2>&1", vol.GetDevNode(), vol.GetDriveId());

        error = DecryptAndMount(cmd, censoredCmd, mountPoint, mapperPath, output);
        alwaysLogAsInfo("[BitLocker::Decrypt]", 0, json11::Json::object({ { "cmd", censoredCmd }, { "ret", error }, { "output", output } }));
        if (0 == error)
            vol.SetClearTextSource(mapperPath); // FD-8543
        if ((error == 256) && (output.find("Activation of partially decrypted BITLK device is not supported.") == 0)) { /* FD-5340 */
            alwaysLogAsInfo("[BitLocker::Decrypt] 'waiting for activation' bitlocker case checking", 0, {});
            dislockerDecrypt("-p" + Utils::ShellQuote(passphrase), "-p'[censored]'"); // FD-7754
        }
    };
    if (vol._password.empty())
        logWrite(LogLevel::warn, 0, "Password is empty!", 0);
    if (vol._hackForBitlockerKey.empty())
        logWrite(LogLevel::warn, 0, "Recovery key is empty!", 0);

    // FD-6255: A "BitLocker waiting for activation" / suspended volume stores the VMK
    // as a clear-key protector (plaintext in the metadata) and has no active password,
    // TPM, or recovery-key protector. cryptsetup cannot activate it ("Activation of
    // partially decrypted BITLK device is not supported."), so decrypt it directly with
    // dislocker's clear-key mode (-c) up front, before prompting for any credential.
    if (IsClearKeyProtected(vol)) {
        alwaysLogAsInfo("[BitLocker::Decrypt] clear-key protector detected, decrypting with dislocker -c", 0, {});
        dislockerDecrypt("-c", "-c");
    }

    // Automatically decrypt with recovery keys imported from /data/tools/bitlocker/bitlocker.key
    if (0 != error && vol._password.empty() && vol._hackForBitlockerKey.empty()) {
        for (auto it = _recoveryPwdList.begin(); it != _recoveryPwdList.end(); it++) {
            decryptFn(*it, DecryptType::RECOVERY_KEY);
            if (!error) {
                //FD-2247 Not remove recovery key in order to remount
                //_recoveryPwdList.erase(it);
                break;
            }
        }
    }

    // Decrypt with user input password
    if (0 != error && !vol._password.empty()) {
        decryptFn(vol._password, DecryptType::PASSWORD);
        if (0 != error)
            output = CredentialFailureMessage(DecryptType::PASSWORD, output);
    }

    // Decrypt with user input recovery key
    if (0 != error && !vol._hackForBitlockerKey.empty()) {
        decryptFn(vol._hackForBitlockerKey, DecryptType::RECOVERY_KEY);
        if (0 != error)
            output = CredentialFailureMessage(DecryptType::RECOVERY_KEY, output);
    }

    // FD-7588: the two branches above blame the credential for whatever went wrong, but
    // dislocker returning 0 means the credential was accepted and the volume was opened.
    // Reporting "Failed to decrypt volume" there sent an operator back to re-typing
    // recovery keys that had been right all along.
    if (0 != error && unlockedButNotMounted)
        output = "Volume unlocked, but its filesystem could not be mounted";

    {
        std::string check_bitlocker_cmd = simple_format("sudo cryptsetup bitlkDump %", vol.GetDevNode());
        std::string check_bitlocker_output;
        Utils::SimpleSpawn(check_bitlocker_cmd, check_bitlocker_output);
        // FD-7588: the dump names the conversion state, the cipher and every protector -
        // exactly what tells a suspended volume from a locked one - and it was being read
        // only for emptiness and then discarded. It carries no key material, so log it.
        // stderr stays out of the capture on purpose: the emptiness test below is what
        // decides whether this is a BitLocker volume at all.
        alwaysLogAsInfo("[BitLocker::Decrypt] bitlkDump", 0,
                json11::Json::object({ { "devNode", vol.GetDevNode() }, { "output", check_bitlocker_output } }));
        if (check_bitlocker_output.empty()) {
            output = "This doesn't seem to be a bitlocker volume";
        }
    }

    // Result
    // FD-8543: only a failed attempt leaves a message. Stamping the generic text on a
    // success made RemountNtfsDevnodeShowSysFiles read a freshly re-decrypted volume as
    // "decrypt failed" and drop it from the forensic collection.
    vol.SetDecryptFailureMessage(DecryptOutcomeMessage(error, output));
    if (0 != error) {
        vol._driveState = Volume::driveState::failed;
        vol.SetMountPoint({});
        vol.ResetClearTextSource();
        logWrite(LogLevel::error, 0, simple_format("Failed: Unable to decrypt {%}", vol.GetDevNode()), json11::Json::object({ { "ret", error }, { "output", output } }));
    } else { // Success
        vol._driveState = Volume::driveState::in_clear;
        vol.SetMountPoint(mountPoint);
        // FD-8543: replaces whatever an earlier failed remount left. FD-8909: what this mount
        // printed, as MountDrive keeps it for a plain volume: ntfs-3g mounts a hibernated Windows
        // volume read-only and says so here, which is how a remount for threat removal or
        // quarantine learns that the volume cannot be written and why.
        vol.SetMountFailureMessage(output);
        logWrite(LogLevel::info, 0, simple_format("Decrypted {%} and mounted to {%} successfully!", vol.GetDevNode(), vol.GetMountPoint()), 0);
    }
    MediaManager::I().UpdateAddVolume(vol);
}

std::string BitLocker::DecryptOutcomeMessage(int error, const std::string &output) {
    if (0 == error)
        return {};
    return output.empty() ? "Failed to decrypt volume" : output;
}

std::string BitLocker::CredentialFailureMessage(DecryptType type, const std::string &toolOutput) {
    auto says = [&toolOutput](const char *text) { return toolOutput.find(text) != std::string::npos; };

    // cryptsetup refuses these volumes in its activation pre-check, before it derives
    // anything from the credential: the password or recovery key was never tried. Say only
    // that; why a volume is in this mode or state is not something the dump tells us. The
    // FD-8629 volume was one Windows had not finished encrypting.
    const std::string notChecked = type == DecryptType::PASSWORD ? "the password was not checked" : "the recovery key was not checked";
    if (says("BITLK devices with type 'encrypt-on-write' cannot be activated")) {
        return "MetaDefender Drive cannot unlock this BitLocker volume in its current encryption mode (encrypt-on-write); " + notChecked + ". If Windows is still encrypting this drive, let the encryption finish, then try again.";
    }
    if (says("This BITLK device is in an unsupported state and cannot be activated")) {
        return "MetaDefender Drive cannot unlock this BitLocker volume in its current state; " + notChecked + ". If Windows is encrypting or decrypting this drive, let it finish, then try again.";
    }

    if (toolOutput.empty())
        return "Failed to decrypt volume";

    // Any other failure is reported as a rejected credential. cryptsetup words that
    // inconsistently, so it cannot be matched: a well-formed but wrong recovery key ends
    // with only "Command failed with code -1 (wrong or missing parameters).", a malformed
    // one with "No key available with this passphrase.".
    return type == DecryptType::PASSWORD ? "The password is incorrect!" : "The recovery key is incorrect!";
}

int BitLocker::DecryptAndMount(std::string decryptCmd, std::string censoredDecryptCmd, std::string mountPoint, std::string mapperPath, std::string &output) {
    int error;

    // Decrypt
    error = Utils::SimpleSpawn(decryptCmd, output);
    if (0 != error) {
        logError(simple_format("Decrypt Failed: {%}, output={%}", censoredDecryptCmd, output), error);
    } else {
        logMessage(simple_format("Decrypt Succeeded: {%}", censoredDecryptCmd));

        // Mount
        std::string mountCmd;
        // FD-8909: with stderr, where ntfs-3g says it mounted a hibernated volume read-only instead
        if (MediaManager::I().GetMountRwFlag()) { //mount rw
            mountCmd = simple_format("sudo mount -o rw % % 2>&1", mapperPath, mountPoint);
        } else { //mount ro
            mountCmd = simple_format("sudo mount -o ro % % 2>&1", mapperPath, mountPoint);
        }
        error = Utils::SimpleSpawn(mountCmd, output);
        if (0 != error) {
            logError(simple_format("Mount Failed: {%}, output={%}", mountCmd, output), error);
        } else {
            logMessage(simple_format("Mount Succeeded: {%}", mountCmd));
        }
    }

    return error;
}

void BitLocker::Unmount(Volume vol) {
    if (vol.GetMountPoint().empty())
        return;
    std::string cmd = simple_format("% % % 2>&1", mdd::DeviceLayout::Scripts("UnmountBitlocker.sh"), vol.GetMountPoint(), vol.GetDriveId());
    std::string out;
    int err = Utils::SimpleSpawn(cmd, out);
    logError(simple_format("umount inthe clean media cmd=% out=% err=%", cmd, out, err), 0);
}

BitLocker::~BitLocker() { logMessage("Bitlocker destructor!"); }

void DmCrypt::Decrypt(Volume vol) {
    vol._driveState = Volume::driveState::raw_or_enc;
    if (vol.IsEmpty() || vol.GetDriveId().empty() || vol._password.empty()) {
        vol.SetDecryptFailureMessage("Please input passphrase to unlock volume");
        vol._driveState = Volume::driveState::failed;
        MediaManager::I().UpdateAddVolume(vol);
    }

    logTraceOrError("DmCrypt::Decrypt volume password present: " << boolalpha << !vol._password.empty(),
            vol._driveState == Volume::driveState::failed, vol.GetVolumeInfo());

    if (vol._driveState == Volume::driveState::failed) {
        return;
    }

    // Device mapper name under /dev/mapper/
    string dmName = simple_format("%_%", _dmPrefix, vol.GetDriveId());
    string mountPoint = simple_format("%/%/", mdd::DeviceLayout::Media(), vol.GetDriveId());

    // Unlock partition and map it to device mapper named dmName
    auto cmd = simple_format("cryptsetup %Open % % -", _dmPrefix, vol.GetDevNode(), dmName);
    // FD-7754: quote the caller-supplied passphrase instead of splicing it into the shell line.
    auto passwdCmd = "printf '%s\\n' " + Utils::ShellQuote(vol._password) + simple_format(" | % 2>&1", cmd);
    std::string decryFailureMessage;
    auto error = Utils::SimpleSpawn(passwdCmd, decryFailureMessage);
    vol.SetDecryptFailureMessage(decryFailureMessage);
    logTraceOrError(cmd, error, vol.GetDecryptFailureMessage());

    if (error != 0) { // Unlock failed or possibility terminated by user request StopDecrypt
        vol._driveState = Volume::driveState::failed;
        MediaManager::I().UpdateAddVolume(vol);
        return;
    }

    vol._driveState = Volume::driveState::in_clear;
    vol.SetDecryptFailureMessage({}); // should fix UI msg so this is not needed

    // $ ls -al /dev/mapper/
    // total 0
    // drwxr-xr-x  2 root root     120 Oct 31 15:15 .
    // drwxr-xr-x 19 root root    4620 Oct 31 15:15 ..
    // crw-------  1 root root 10, 236 Oct 31 11:40 control
    // lrwxrwxrwx  1 root root       7 Oct 31 15:15 luks_Disk1 -> ../dm-0

    // In case of Luks, the decryption creates a new device node for dm-0
    // we will mount this new node dm-0 instead of the original devnode /dev/sdXY
    // the original /dev/sdXY is no longer used, so recorrect the vol.GetDevNode()
    // vol._info["devNode"] = simple_format("/dev/mapper/%", dmName);
    MediaManager::I().UpdateAddVolume(vol);
}

void DmCrypt::Unmount(Volume vol) {
    // Withdraw completed decryption
    string output = "";
    int error;

    // Unmount
    auto cmd = simple_format("umount %/%", mdd::DeviceLayout::Media(), vol.GetDriveId());
    error = Utils::SimpleSpawn(cmd, output);
    if (0 != error) {
        logMessage(simple_format("Failed: {%}, output={%}", cmd, output));
    } else {
        logMessage(simple_format("Succeeded: {%}", cmd));
    }

    // Deactivate volume group
    cmd = simple_format("vgchange -an");
    error = Utils::SimpleSpawn(cmd, output);
    if (0 != error) {
        logMessage(simple_format("Failed: {%}, output={%}", cmd, output));
    } else {
        logMessage(simple_format("Succeeded: {%}", cmd));
    }

    // Removing the existing mapping
    cmd = simple_format("cryptsetup %Close /dev/mapper/%_%", _dmPrefix, _dmPrefix, vol.GetDriveId());
    error = Utils::SimpleSpawn(cmd, output);
    if (0 != error) {
        logMessage(simple_format("Failed: {%}, output={%}", cmd, output));
    } else {
        logMessage(simple_format("Succeeded: {%}", cmd));
    }
}

Luks::Luks() {
    // Prefix for LUKS under /dev/mapper
    _dmPrefix = "luks";
}

void Luks::Decrypt(Volume vol) {
    using namespace std::chrono_literals;
    //decrypt with DM
    DmCrypt::Decrypt(vol);
    vol = MediaManager::I().GetVolume(vol.GetHwid());
    auto devNode = vol.GetDevNode();

    //if decrypt failed, nothing to do
    if (vol._driveState != Volume::driveState::in_clear || !vol.GetDecryptFailureMessage().empty()) {
        return;
    }

    {
        // synchronize with udev
        std::this_thread::sleep_for(2s); //strange issue, udevadm settle not wait until lvm dev node is created, so wait here
        std::string out;
        auto ret = Utils::SimpleSpawn("udevadm settle", out);
    }
    //wait until lvm sync up
    // auto cmd = simple_format("lsblk % -o TYPE", devNode);
    // while(true) {
    //     std::string output;
    //     auto err = Utils::SimpleSpawn(cmd, output);
    //     if(0 != err) {
    //         return;
    //     }

    //     if(err == 0 && !output.empty() && output.find("lvm") == std::string::npos) {
    //         // break;
    //         // support for Luks without LVM, it will show as single crypt partition without any lvm children
    //         auto readOnly = MediaManager::I().GetMountRwFlag() ? false : true;
    //         MediaManager::I().MountDrive(vol,readOnly);
    //     }

    //     std::this_thread::sleep_for(100ms);
    // }

    MediaManager::I().UpdateObjectModel();
}

bool Luks::Detect(Volume vol) {
    logWrite(LogLevel::info, 0, simple_format("[%]: Detecting Luks...", vol.GetDevNode()), 0);

    bool isLuks = false;
    string output;
    auto cmd = simple_format("cryptsetup isLuks %", vol.GetDevNode());

    auto error = Utils::SimpleSpawn(cmd, output);
    if (0 != error) {
        isLuks = false;
        logMessage(simple_format("Failed: {%}, output={%}, isLuks={%}", cmd, output, isLuks ? "true" : "false"));
    } else {
        isLuks = true;
        logMessage(simple_format("Succeeded: {%}, isLuks={%}", cmd, isLuks ? "true" : "false"));
    }

    return isLuks;
}

TrueCrypt::TrueCrypt() {
    // Prefix for TrueCrypt under /dev/mapper
    _dmPrefix = "tcrypt";
}

bool TrueCrypt::Detect(Volume vol) {
    logWrite(LogLevel::info, 0, simple_format("[%]: Detecting TrueCrypt...", vol.GetDevNode()), 0);

    bool isTrueCrypt = false;
    string bytes = MediaManager::ReadFile(vol.GetDevNode(), 2048, ios::binary);
    double ent = GetEntropy(bytes);
    if (ent >= 7.9) {
        isTrueCrypt = true;
    } else {
        isTrueCrypt = false;
    }
    logMessage(simple_format("isTrueCrypt={%}", isTrueCrypt ? "true" : "false"));

    return isTrueCrypt;
}

double TrueCrypt::GetEntropy(string content) {
    double entropy = 0.0;
    map<char, int> frequencies;
    int numlen = content.length();

    for (char c : content)
        frequencies[c]++;

    for (pair<char, int> p : frequencies) {
        double freq = static_cast<double>(p.second) / numlen;
        entropy += freq * log(freq) / log(2);
    }
    entropy *= -1;
    traceInfo(simple_format("Entropy={%}", entropy), 0);

    return entropy;
}

// void FileVault::Decrypt(Volume vol)
// {
//     std::string mountPoint;
//     std::string mountedPoint = "";
//     std::string mountCmd = "mount -t ufsd -o subvolumes";
//     std::string mountCmdDebug = "mount -t ufsd -o subvolumes";
//     auto passIndex = 0;
//     std::vector<Volume>& volumes = MediaManager::I()._volumes.lock();
//     int volIndex = 0;

//     logWrite(LogLevel::trace, 0, simple_format("[]: Begin Decrypting FileVault..."), 0);

//     while (volIndex < volumes.size()) {
//         if (vol.GetDevNode() == volumes.at(volIndex).GetDevNode()) {
//             if (passIndex == 0) {
//                 passIndex = 1;
//                 mountedPoint = simple_format("%", vol.GetDevNode());
//                 mountPoint = simple_format("/media/%/", volumes.at(volIndex).GetDriveId());
//             };
//             if (!volumes.at(volIndex)._password.empty()) {
//                 mountCmd = simple_format(mountCmd + ",pass%=%", passIndex /*1-based*/, volumes.at(volIndex)._password);
//                 mountCmdDebug = simple_format(mountCmd + ",pass%=%", passIndex /*1-based*/, "password");
//             }
//             passIndex++;
//         }
//         volIndex++;
//     }

//     logWrite(LogLevel::trace, 0, "FileVault: Decrypt", simple_format("mountedPoint = %. mountPoint = %, mountCmd = %, mountCmdDebug = %", mountedPoint, mountPoint, mountCmd, mountCmdDebug));

//     std::string output;
//     Filesystem::MakePath(mountPoint);
//     mountCmd = simple_format("umount %; " + mountCmd + " % % 2>&1", mountedPoint, vol.GetDevNode(), mountPoint);
//     mountCmdDebug = simple_format("umount %; " + mountCmdDebug + " % % 2>&1", mountedPoint, vol.GetDevNode(), mountPoint);
//     logWrite(LogLevel::trace, 0, "FileVault: Decrypt: cmd to mount FileVault volumes", mountCmdDebug);

//     Utils::SimpleSpawn(mountCmd, output);
//     logWrite(LogLevel::trace, 0, "FileVault: Decrypt: ", simple_format("SimpleSpawn Output = %", output));
//     vol.SetMountPoint(mountPoint);

//     // confirm the mouting result by "ls -al" cmd
//     volIndex = 0;
//     bool firstVol = true;
//     while (volIndex < volumes.size()) {
//         logWrite(LogLevel::trace, 0, "FileVault:Decrypt:", simple_format("volIndex = %", volIndex));

//         std::string lsCmd;
//         std::string disk;
//         std::string blockPath;
//         if (vol.GetDevNode() == volumes.at(volIndex).GetDevNode()) {
//             if (firstVol) {
//                 blockPath = mountPoint;
//             } else {
//                 blockPath = simple_format("%/Ufsd_Volumes/%/", mountPoint, volumes.at(volIndex)._hackForFileValueVolId);
//             }

//             lsCmd = simple_format("ls -al % | wc -l", blockPath);
//             logWrite(LogLevel::trace, 0, "cmd to confirm mount result", lsCmd);
//             Utils::SimpleSpawn(lsCmd, output);

//             // confirm the mouting result by "ls -al" cmd
//             // ls -al /media/Disk6/Ufsd_Volumes/v2/
//             // total 8
//             // drwxr-xr-x 1 root root    0 Sep 27 15:46 .
//             // dr-xr-xr-x 3 root root    0 Sep 27 19:21 ..
//             // -rw-r--r-- 1   99   99 6148 Sep 27 15:45 .DS_Store
//             // drwx------ 7   99   99    0 Sep 27 15:46 .fseventsd
//             // drwx------ 2   99   99    0 Sep 27 15:44 .Spotlight-V100
//             // drwxr-xr-x 1   99   99    0 Sep 27 15:45 v2

//             if (atoi(output.c_str()) >= 5) {
//                 volumes.at(volIndex)._driveState = Volume::driveState::in_clear;
//                 if (firstVol) {
//                     // display the first volume only, all subvolumes will be  displayed inside first volumes
//                     volumes.at(volIndex).SetMountPoint(blockPath);
//                     alwaysLogAsError("FileVault is mounted: " << blockPath, 0, "");
//                     alwaysLogAsError("volume updated: " << volumes.at(volIndex).GetMountPoint(), 0, "");
//                     logWrite(LogLevel::trace, 0, "mount point", simple_format("volID = % Mount point = %", volumes.at(volIndex)._hackForFileValueVolId, blockPath));
//                 }
//                 // do not display subvolumes because they are displayed already inside first volumes
//                 // so do not set volumes.at(volIndex).GetMountPoint() for sub blocks as below or crashed at UI because of duplicated nodes
//                 //volumes.at(volIndex).GetMountPoint() = blockPath;
//             } else {
//                 logWrite(LogLevel::trace, 0, "Cannot mount", simple_format("volID = % MountPoint = %", volumes.at(volIndex)._hackForFileValueVolId, blockPath));
//                 volumes.at(volIndex)._driveState = Volume::driveState::failed;
//             }
//             firstVol = false;
//         }
//         volIndex++;
//     }
//     MediaManager::I()._volumes.unlock();
// }

void FileVault::Decrypt(Volume vol) {
    std::string volInfo;
    logWrite(LogLevel::info, 0, simple_format("[]: Begin Decrypting FileVault..."), 0);
    auto cmd = _apfsutil + " % | grep -E 'Volume|Name|FileVault' | awk {'print $2'}";
    auto getInfoCmd = simple_format(cmd.c_str(), vol.GetDevNode());
    auto ret = Utils::SimpleSpawn(getInfoCmd, volInfo);

    if (ret || volInfo.empty()) {
        vol.SetDecryptFailureMessage("This doesn't seem to be an apfs volume");
        MediaManager::I().UpdateAddVolume(vol);
        return;
    }

    std::stringstream info_ss(volInfo);
    std::string volume_id;
    auto &volumes = MediaManager::I()._volumes.lock();
    auto iter = std::find_if(volumes.begin(), volumes.end(), [devNode = vol.GetDevNode()](const Volume &volume) {
        return (devNode == volume.GetDevNode());
    });
    if (iter == volumes.end()) {
        logWrite(LogLevel::error, 0, simple_format("FileVault: Decrypt: Failed to find volume devnode in media list, devnode: %", vol.GetDevNode()), 0);
        MediaManager::I()._volumes.unlock();
        return;
    }
    auto &volume = (*iter);
    auto devnode = volume.GetDevNode();
    std::string mount_point{};
    while (std::getline(info_ss, volume_id)) {
        std::string volume_name;
        std::string volume_encryption;
        std::string volume_password_option;
        std::getline(info_ss, volume_name);
        std::getline(info_ss, volume_encryption);

        mount_point = simple_format("%/%/", mdd::DeviceLayout::Media(), volume.GetDriveId());
        auto sub_volume_mount_point = simple_format("%/%/volume-%/", mdd::DeviceLayout::Media(), volume.GetDriveId(), volume_id);
        Filesystem::MakePath(mount_point);
        Filesystem::MakePath(sub_volume_mount_point);

        // set mount command
        if (Utils::IsDirectoryMounted(sub_volume_mount_point))
            continue;
        // FD-7754: the password is caller-supplied; quote it for the shell and keep it out of the log.
        std::string censored_password_option;
        if (volume_encryption == "Yes") {
            volume_password_option = "-r " + Utils::ShellQuote(volume._password);
            censored_password_option = "-r '[censored]'";
        }
        auto mountCmd = "printf '%s\\n' " + Utils::ShellQuote(volume._password) + simple_format(" | % % -v % % %", _apfs_fuse, volume_password_option, volume_id, devnode, sub_volume_mount_point);
        auto censoredMountCmd = "printf '%s\\n' '[censored]'" + simple_format(" | % % -v % % %", _apfs_fuse, censored_password_option, volume_id, devnode, sub_volume_mount_point);
        std::string output;
        auto ret = Utils::SimpleSpawn(mountCmd, output);
        logWrite(LogLevel::info, 0, simple_format("FileVault: Decrypt: Filevault mount, cmd: % , output: %", censoredMountCmd, output), 0);
        if (ret || !FileExists(sub_volume_mount_point + "root")) { //check if encrypt and mount success
            logWrite(LogLevel::info, 0, "FileVault: Decrypt: No root found in sub volume", 0);
            volume._driveState = Volume::driveState::failed;
            if (output.find("Wrong password") != std::string::npos) {
                volume.SetDecryptFailureMessage("Wrong password");
            } else {
                volume.SetDecryptFailureMessage("Failed to mount volume");
            }
            break; //mark the whole partition as failed so user can enter password if its encrypted
        }
        // decrypt sub-volumn ok, save uuid - mpoint
        {
            auto cmd = _apfsutil + " % | grep -E 'Volume %' | awk {'print $3'}";
            auto get_uuid_cmd = simple_format(cmd.c_str(), vol.GetDevNode(), volume_id);
            std::string output{};
            Utils::SimpleSpawn(get_uuid_cmd, output);
            if (!output.empty()) {
                std::stringstream output_stream(output);
                std::string sub_vol_uuid{};
                std::getline(output_stream, sub_vol_uuid, '\n');
                // MediaManager::I().UpdateUuidMntPnts(sub_vol_uuid, Utils::RemoveTrailingSlash(sub_volume_mount_point));
            }
        }
        volume._driveState = Volume::driveState::in_clear;
        volume.SetMountPoint(mount_point);
        MediaManager::I().UpdateUuidMntPnts(vol.GetHwid(), Filesystem::EnsurePathEnding(mount_point));
        logWrite(LogLevel::info, 0, "FileVault: Decrypt: root found in sub volume", 0);
    }
    // MediaManager::I().UpdateUuidMntPnts(volume.GetHwid(), Utils::RemoveTrailingSlash(mount_point));
    MediaManager::I()._volumes.unlock();
}

// bool FileVault::Detect(Volume vol)
// {
//     logWrite(LogLevel::info, 0, simple_format("[%]: Detecting FileVault...", vol.GetDevNode()), 0);

//     std::string volInfo;
//     Utils::SimpleSpawn(simple_format("/usr/bin/fsutil fsinfo apfsinfo % | grep \
//                     -e \"Name               :\" -e \"Encrypted          :\" |\
//                     awk {'print $3'}",
//                            vol.GetDevNode()),
//         volInfo);

//     logWrite(LogLevel::trace, 0, simple_format("[%]: Detecting FileVault:fsutil fsinfo output...", volInfo), 0);

//     bool apfsPartition = !volInfo.empty();
//     if (apfsPartition) {
//         std::string cmdOutput;
//         std::stringstream ss(volInfo);
//         for (std::string blockName; std::getline(ss, blockName);) {
//             logWrite(LogLevel::trace, 0, simple_format("[%]: Detecting FileVault:new blockName...", blockName), 0);

//             std::string encrypted;
//             std::getline(ss, encrypted);
//             logWrite(LogLevel::trace, 0, simple_format("[%]: Detecting FileVault:blockName:encrypted value...", encrypted), 0);

//             // each detected FileVault in the partition vol.GetDevNode() is considered as a volume in _volumes
//             // just clone the current volume, modify some fields, then add to _volumes. Remember not to add
//             // the original vol again in Populate()
//             Volume v = vol;
//             v._driveState = encrypted.compare("Yes") == 0 ? Volume::driveState::failed : Volume::driveState::in_clear;
//             // must set _driveID here, not in DeduceType(), because here the FileVault volumes are
//             // soonly inserted to _volumes by MediaManager::I().UpdateAddVolume(v)
//             v._driveId = MediaManager::I().IncreaseDriveCount();

//             // uncomment below to use volume name instead of Disk1 Disk2...
//             //v._driveID = blockName;
//             v._info["driveID"] = simple_format("Disk%", v._driveId); // v._info["driveID"] provided to UI
//             v._hackForFileValueVolId = blockName; // _volID neccessary in comnfirming the mounting by utilizing "ls -a;"
//             v._mediaType = mediaEnum::FileVault;
//             MediaManager::I().UpdateAddVolume(v);
//             logWrite(LogLevel::trace, 0, "New FileVault volume found", simple_format("driveID = %. volID = %", v.GetDriveId(), v._hackForFileValueVolId));
//         }
//     }
//     return apfsPartition;
// }

bool FileVault::Detect(Volume vol) {
    logWrite(LogLevel::info, 0, simple_format("[%]: Detecting FileVault...", vol.GetDevNode()), 0);

    std::string volInfo;
    std::string cmd = _apfsutil + " % | grep -E 'Name|FileVault' | awk {'print $2'}";
    cmd = simple_format(cmd.c_str(), vol.GetDevNode());
    Utils::SimpleSpawn(cmd, volInfo);

    logWrite(LogLevel::info, 0, simple_format("[%]: Detecting FileVault: %", volInfo, cmd), 0);

    if (volInfo.empty())
        return false;

    std::string cmdOutput;
    std::stringstream ss(volInfo);
    for (std::string blockName; std::getline(ss, blockName);) {
        logWrite(LogLevel::info, 0, simple_format("[%]: Detecting FileVault:new blockName...", blockName), 0);

        std::string encrypted;
        std::getline(ss, encrypted);
        logWrite(LogLevel::info, 0, simple_format("[%]: Detecting FileVault:blockName:encrypted value...", encrypted), 0);

        // each detected FileVault in the partition vol.GetDevNode() is considered as a volume in _volumes
        // just clone the current volume, modify some fields, then add to _volumes. Remember not to add
        // the original vol again in Populate()
        Volume v = vol;
        v._driveState = encrypted.compare("Yes") == 0 ? Volume::driveState::failed : Volume::driveState::in_clear;
        // must set _driveID here, not in DeduceType(), because here the FileVault volumes are
        // soonly inserted to _volumes by MediaManager::I().UpdateAddVolume(v)
        v._driveId = MediaManager::I().IncreaseDriveCount();

        // uncomment below to use volume name instead of Disk1 Disk2...
        //v._driveID = blockName;
        v._info["driveID"] = simple_format("Disk%", v._driveId); // v._info["driveID"] provided to UI
        v._hackForFileValueVolId = blockName; // _volID neccessary in comnfirming the mounting by utilizing "ls -a;"
        v._mediaType = mediaEnum::FileVault;
        MediaManager::I().UpdateAddVolume(v);
        logWrite(LogLevel::info, 0, "New FileVault volume found", simple_format("driveID = %. volID = %", v.GetDriveId(), v._hackForFileValueVolId));
    }
    return true;
}

void FileVault::Unmount(Volume vol) {
    if (vol.GetMountPoint().empty()) {
        auto command = "pkill apfs-fuse";
        std::string output;
        auto err = Utils::SimpleSpawn(command, output);
        return;
    }
    auto cmd = simple_format("% %", mdd::DeviceLayout::Scripts("UnmountInClearMedia.sh"), vol.GetMountPoint());
    std::string output;
    auto err = Utils::SimpleSpawn(cmd, output);
}

std::pair<bool, std::string> ZFS::IsPoolImported(std::string poolName) const {
    auto command = simple_format("zfs list | grep %[[:space:]] | awk '{print $5}'", poolName);
    std::string output;
    auto ret = Utils::SimpleSpawn(command, output);
    json11::Json::object tmp{ { "cmd", command }, { "ret", ret }, { "output", output } };
    alwaysLogAsInfo("[ZFS::IsPoolImported]", 0, tmp);
    if (output.empty() || output.find("no datasets available") != std::string::npos)
        return { false, "" };
    return { ret == 0, ::trim(output) };
}

void ZFS::Decrypt(Volume vol) { // mount method, encrypted ZFS will be handled separately
    auto poolName = vol.get_zfs_pool_name();
    namespace fs = std::filesystem;
    auto [isImported, maybeMountPoint] = IsPoolImported(poolName);
    if (isImported) {
        vol._driveState = Volume::driveState::in_clear;
        vol.SetMountPoint(Filesystem::EnsurePathEnding(maybeMountPoint));
        return;
    }
    // zpool import rpool -d /dev -o readonly=on -R /mnt/zfs/rpool
    auto mountPoint = simple_format("%/%", mdd::DeviceLayout::Media(), vol.GetDriveId());
    if (fs::exists(mountPoint)) {
        // zfs require mountpoint is empty, or mount will failed. remove directory or use option overlay=on can bypass this behavior
        std::error_code ec;
        fs::remove_all(mountPoint, ec);
    }
    fs::create_directories(mountPoint);
    auto mountOpts = "-o readonly=on -o delegation=on"s;
    if (MediaManager::I().GetMountRwFlag()) {
        mountOpts = "-o readonly=off -o delegation=on"s;
    }
    auto forceMntOpts = mountOpts + " -f";
    auto mountCmd = simple_format("zpool import % -d /dev -R % %", poolName, mountPoint, mountOpts);
    auto forceMountCmd = simple_format("zpool import % -d /dev -R % %", poolName, mountPoint, forceMntOpts);
    // force import, target ZFS filesystem may not be exported in the host machine
    // refer: https://zfsonlinux.org/msg/ZFS-8000-EY/

    auto mountFn = [](std::string mountCmd) -> std::pair<int, std::string> {
        std::string output;
        auto ret = Utils::SimpleSpawn(mountCmd, output);
        json11::Json::object tmp{ { "cmd", mountCmd }, { "ret", ret }, { "output", output } };
        alwaysLogAsInfo("ZFS::Decrypt", 0, tmp);
        return { ret, output };
    };
    auto ret = -1;
    std::string output;
    std::tie(ret, output) = mountFn(mountCmd);
    if (ret != 0 || !output.empty()) {
        std::tie(ret, output) = mountFn(forceMountCmd);
    }

    if (ret != 0 || !output.empty()) {
        vol._driveState = Volume::driveState::failed;
        vol.SetDecryptFailureMessage(output);
    } else {
        // check df -h to make sure mount is successfully
        vol._driveState = Volume::driveState::in_clear;
        vol.SetMountPoint(Filesystem::EnsurePathEnding(mountPoint));
        // ZFS mountpoint do not show in lsblk, so we manually add it here
        MediaManager::I().UpdateUuidMntPnts(vol.GetPartUUID(), Filesystem::EnsurePathEnding(mountPoint));
    }
    logInfoOrError(simple_format("Zpool import, output: %, mount successfully: %", output, vol._driveState == Volume::driveState::in_clear ? "true" : "false"), ret, {});
    MediaManager::I().UpdateAddVolume(vol);
}

bool ZFS::Detect(Volume vol) {
    auto poolFound = false;
    auto allPoolsInfo = MediaManager::I().GetZpoolInfo();
    auto partuuid = vol.GetPartUUID();
    auto devName = vol.GetDevName();
    auto pkname = vol.GetParentKernelName();
    auto isZfsMember = vol.GetFsTypeInfo() == "zfs_member";
    alwaysLogAsInfo("[ZFS::Detect] allPoolsInfo", 0, allPoolsInfo);
    alwaysLogAsInfo("[ZFS::Detect] isZfsMember", 0, isZfsMember);
    alwaysLogAsInfo("[ZFS::Detect] partuuid", 0, partuuid);
    alwaysLogAsInfo("[ZFS::Detect] devName", 0, devName);
    alwaysLogAsInfo("[ZFS::Detect] pkname", 0, pkname);
    if (!isZfsMember)
        return false;
    for (const auto &[poolName, info] : allPoolsInfo) {
        if ((info["config"].string_value().find(partuuid) != std::string::npos) || (info["config"].string_value().find(devName) != std::string::npos)) {
            //|| (info["config"].string_value().find(pkname) != std::string::npos)){
            poolFound = true;
            //_poolName = poolName;
            vol._info["zfs_pool_name"] = poolName;
            MediaManager::I().UpdateAddVolume(vol);
            logInfoOrError(simple_format("Detect ZFS, device: %, pool: %", devName, poolName), 0, {});
            break;
        }
    }
    auto value = isZfsMember && poolFound;
    return value;
}

void ZFS::Unmount(Volume vol) {
    if (vol.GetMountPoint().empty())
        return;
    auto func = [&vol]() -> bool {
        auto cmd = simple_format("zpool export %", vol.get_zfs_pool_name());
        std::string output;
        {
            auto disk = vol.GetMountPoint();
            auto cmd = simple_format(R"END(cat /proc/mounts | grep '%\|%')END", disk, vol.GetDevNode());
            std::string output;
            auto ret = Utils::SimpleSpawn(cmd, output);
            if (ret == 0) {
                alwaysLogAsInfo(simple_format("before umount, cmd: %", cmd), 0, output);
            } else {
                alwaysLogAsError(simple_format("before umount, cmd: % failed: %", cmd, ret), 0, output);
            }
        }

        auto err = Utils::SimpleSpawn(cmd, output);
        logInfoOrError(simple_format("umount zfs pool, cmd=%, out=%, err=%", cmd, output, err), err, {});
        return (err == 0);
    };

    auto start = high_resolution_clock::now();
    if (false == WaitFor(50, 1, func).Wait()) {
        alwaysLogAsError(simple_format("[NOT OK] umount zfs: % s", 50), 0, {});
    } else {
        auto stop = high_resolution_clock::now();
        auto duration = duration_cast<seconds>(stop - start);
        alwaysLogAsInfo(simple_format("[OK] umount zfs, waiting duration: % s", std::to_string(duration.count())), 0, {});
    }
}

#ifdef _MK5_
////////////////////////////////////////////////////////////////////////////////////////////////
bool KingstonDtvp::Detect(Volume vol) {
    // check dev is rom
    std::string devNode = vol.GetDevNode();
    if (devNode.empty() || devNode.compare(0, 7, "/dev/sr")) {
        logMessage(simple_format("KingstonDtvp::Detect {%} not a rom device", devNode));
        return false;
    }

    // mount it if not mount
    if (vol.GetMountPoint().empty() && !MediaManager::I().MountDrive(vol)) {
        logMessage(simple_format("KingstonDtvp::Detect {%} failed to mount", devNode));
        return false;
    }

    // check model
    std::string module = vol.GetModel();
    if (module != "DTVault_Privacy" && module != "DTVaultPrivacy30") {
        logMessage(simple_format("KingstonDtvp::Detect {%} model invalid", devNode));
        return false;
    }

    // check file
    vol = MediaManager::I().GetVolumeByDev(vol.GetDevNode());
    bool isDtvp = ((access((vol.GetMountPoint() + "linux/linux64/dtvp_login").c_str(), 0) == 0) && (access((vol.GetMountPoint() + "linux/linux64/dtvp_logout").c_str(), 0) == 0));
    if (isDtvp)
        vol._driveState = Volume::driveState::raw_or_enc;

    MediaManager::I().UpdateAddVolume(vol);
    logMessage(simple_format("KingstonDtvp::Detect {%} {%}", devNode, isDtvp ? "true" : "false"));
    return isDtvp;
}

void KingstonDtvp::Unmount(Volume vol) {
    std::string out;
    string cmd = simple_format("% %", mdd::DeviceLayout::Scripts("KingstonDtvpLogout.sh"), vol.GetMountPoint());
    Utils::SimpleSpawn(cmd, out);
    bool bSuccess = !out.empty() && out.find("You have successfully logged out") != string::npos;
    logWrite(LogLevel::trace, 0, "command output to confirm stop decrypt result", out.c_str());
}

void KingstonDtvp::Decrypt(Volume vol) {
    if (vol.IsEmpty() || vol._password.empty())
        vol._driveState = Volume::driveState::failed;

    logTraceOrError("KingstonDTVP::Decrypt volume password present: " << boolalpha << !vol._password.empty(),
            vol._driveState == Volume::driveState::failed, vol.GetVolumeInfo());

    if (vol._driveState == Volume::driveState::failed) {
        MediaManager::I().UpdateAddVolume(vol);
        return;
    }

    // decrypt
    std::string out;
    string cmd = simple_format("% % %", mdd::DeviceLayout::Scripts("KingstonDtvpLogin.sh"), Utils::ShellQuote(vol.GetMountPoint()), Utils::ShellQuote(vol._password)); // FD-7754: caller-supplied password
    int err = Utils::SimpleSpawn(cmd, out);
    bool bSuccess = (err == 0 && out == "Success\n");

    if (!bSuccess) {
        vol.SetDecryptFailureMessage(out);
        vol._driveState = Volume::driveState::raw_or_enc;
    } else {
        vol._driveState = Volume::driveState::in_clear;
        vol.SetDecryptFailureMessage({});
    }
    MediaManager::I().UpdateAddVolume(vol);
    logMessage(simple_format("KingstonDTVP::Decrypt={%}", bSuccess ? "true" : "false"));
    logWrite(LogLevel::trace, 0, "command output to confirm decrypt result", out.c_str());
}

////////////////////////////////////////////////////////////////////////////////////////////////
bool KingstonIkd300::Detect(Volume vol) {
    // check dev is rom
    std::string devNode = vol.GetDevNode();
    if (devNode.empty() || devNode.compare(0, 7, "/dev/sr")) {
        logMessage(simple_format("KingstonIkd300::Detect {%} not a rom device", devNode));
        return false;
    }

    // mount it if not mount
    if (vol.GetMountPoint().empty() && !MediaManager::I().MountDrive(vol)) {
        logMessage(simple_format("KingstonIkd300::Detect {%} failed to mount", devNode));
        return false;
    }

    // check model
    if (vol.GetModel() != "IronKey_D300") {
        logMessage(simple_format("KingstonIkd300::Detect {%} model invalid", devNode));
        return false;
    }

    // check file
    vol = MediaManager::I().GetVolumeByDev(vol.GetDevNode());
    bool isIkd300 = ((access((vol.GetMountPoint() + "linux/linux64/ikd300_login").c_str(), 0) == 0) && (access((vol.GetMountPoint() + "linux/linux64/ikd300_logout").c_str(), 0) == 0));
    if (isIkd300)
        vol._driveState = Volume::driveState::raw_or_enc;

    MediaManager::I().UpdateAddVolume(vol);
    logMessage(simple_format("KingstonIkd300::Detect {%} {%}", devNode, isIkd300 ? "true" : "false"));
    return isIkd300;
}

void KingstonIkd300::Unmount(Volume vol) {
    std::string out;
    string cmd = simple_format("% %", mdd::DeviceLayout::Scripts("KingstonIkd300Logout.sh"), vol.GetMountPoint());
    Utils::SimpleSpawn(cmd, out);
    bool bSuccess = !out.empty() && out.find("You have successfully logged out") != string::npos;
    logWrite(LogLevel::trace, 0, "command output to confirm stop decrypt result", out.c_str());
}

void KingstonIkd300::Decrypt(Volume vol) {
    if (vol.IsEmpty() || vol._password.empty())
        vol._driveState = Volume::driveState::failed;

    logTraceOrError("KingstonIkd300::Decrypt volume password present: " << boolalpha << !vol._password.empty(),
            vol._driveState == Volume::driveState::failed, vol.GetVolumeInfo());

    if (vol._driveState == Volume::driveState::failed) {
        MediaManager::I().UpdateAddVolume(vol);
        return;
    }

    // decrypt
    std::string out;
    string cmd = simple_format("% % %", mdd::DeviceLayout::Scripts("KingstonIkd300Login.sh"), Utils::ShellQuote(vol.GetMountPoint()), Utils::ShellQuote(vol._password)); // FD-7754: caller-supplied password
    int err = Utils::SimpleSpawn(cmd, out);
    bool bSuccess = (err == 0 && out == "Success\n");

    if (!bSuccess) {
        vol.SetDecryptFailureMessage(out);
        vol._driveState = Volume::driveState::raw_or_enc;
    } else {
        vol._driveState = Volume::driveState::in_clear;
        vol.SetDecryptFailureMessage({});
    }
    MediaManager::I().UpdateAddVolume(vol);
    logMessage(simple_format("KingstonIkd300::Decrypt={%}", bSuccess ? "true" : "false"));
    logWrite(LogLevel::trace, 0, "command output to confirm decrypt result", out.c_str());
}
////////////////////////////////////////////////////////////////////////////////////////////////
bool KanguruKdm2000::Detect(Volume vol) {
    // check dev is rom
    std::string devNode = vol.GetDevNode();
    if (devNode.empty() || devNode.compare(0, 7, "/dev/sr")) {
        logMessage(simple_format("KanguruKdm2000::Detect {%} not a rom device", devNode));
        return false;
    }

    // mount it if not mount
    if (vol.GetMountPoint().empty() && !MediaManager::I().MountDrive(vol)) {
        logMessage(simple_format("KanguruKdm2000::Detect {%} failed to mount", devNode));
        return false;
    }

    // check model
    if (vol.GetModel() != "Defender_2000") {
        logMessage(simple_format("KanguruKdm2000::Detect {%} model invalid", devNode));
        return false;
    }

    // check file
    bool isKdm2000 = (access((vol.GetMountPoint() + "KDM2000.app/Contents/MacOS/KDM2000").c_str(), 0) == 0);
    if (isKdm2000)
        vol._driveState = Volume::driveState::raw_or_enc;

    MediaManager::I().UpdateAddVolume(vol);
    logMessage(simple_format("KingstonIkd300::Detect {%} {%}", devNode, isKdm2000 ? "true" : "false"));
    return isKdm2000;
}

void KanguruKdm2000::Unmount(Volume vol) {
    std::string out;
    string cmd = simple_format("% %", mdd::DeviceLayout::Scripts("KanguruKdm2000Logout.sh"), vol.GetMountPoint());
    Utils::SimpleSpawn(cmd, out);
}

void KanguruKdm2000::Decrypt(Volume vol) {
    if (vol.IsEmpty() || vol._password.empty())
        vol._driveState = Volume::driveState::failed;

    logTraceOrError("KanguruKdm2000::Decrypt volume password present: " << boolalpha << !vol._password.empty(),
            vol._driveState == Volume::driveState::failed, vol.GetVolumeInfo());

    if (vol._driveState == Volume::driveState::failed) {
        MediaManager::I().UpdateAddVolume(vol);
        return;
    }

    std::string out;
    string cmd = simple_format("% % %", mdd::DeviceLayout::Scripts("KanguruKdm2000Login.sh"), Utils::ShellQuote(vol.GetMountPoint()), Utils::ShellQuote(vol._password)); // FD-7754: caller-supplied password
    Utils::SimpleSpawn(cmd, out);
    bool bSuccess = !out.empty() && out.find("You have successfully logged in") != string::npos;
    if (!bSuccess) {
        vol.SetDecryptFailureMessage(out);
        vol._driveState = Volume::driveState::raw_or_enc;
    } else {
        vol._driveState = Volume::driveState::in_clear;
        vol.SetDecryptFailureMessage({});
    }
    MediaManager::I().UpdateAddVolume(vol);
    logMessage(simple_format("KanguruKdm2000::Decrypt={%}", bSuccess ? "true" : "false"));
    logWrite(LogLevel::trace, 0, "command output to confirm decrypt result", out.c_str());
}

#endif
