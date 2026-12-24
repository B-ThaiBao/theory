#include "precomp.h"
#include "DDFlash.h"
#include "DriveAccessWarning.h"
#include "DiskSignatureLogic.h"
#include "FlashTargetLogic.h"
#include "HostServices.h"
#include "ImageChunkWrite.h"
#include "USBUtils.h"
#include "utils.h"
#include "WindowsDisk.h"
#include "Upgrade.h"
#include "sqlitedb.h"
#include <random>

#define MAX_OF_RETRY 1

extern std::atomic_bool g_should_keep_running;

namespace fs = std::filesystem;
using namespace std::chrono;

/* FD-8716: how long a flash waits for Windows to letter the new data volume after the write. One drive's came about 30 s
   after "write image done" (QA's log, two drives on one PC); most come at once. Past it the flash fails, saying nothing
   was restored. */
constexpr auto kDataVolumeWait = minutes(2);

DDFlash::DDFlash(std::string img_path)
    : IFlashImage(),
    _totalWritten(0),
    _img_path(img_path),
    _buffer(nullptr),
    _state(State::Idle)
{}

bool DDFlash::FormatImage(MDDrivePhysicalDisk* drive)
{
    namespace fs = std::filesystem;
    auto checkImageExist = [](std::string img_path)-> bool {
        auto path = fs::path{ img_path };
        auto ddFolderExists = fs::exists(path);
        if (!ddFolderExists)
            return false;
        for (const auto& entry : fs::directory_iterator(path)) {
            if (fs::is_regular_file(entry.status()))
                return true;
        }
        return false;
    };
    if (!checkImageExist(_img_path)) {
        SetState(State::NoImageFound);
        auto meta_data = drive->GetMetadata().object_items();
        json11::Json::object tmp{ {"img_path", _img_path}, {"serial", meta_data["serial"].string_value()}, {"interface", meta_data["interface_type"].string_value()} };
        logWrite(LogLevel::info, 0, "no image found", tmp);
        return false;
    }
    SetDrivePhysicalDisk(drive);
    _image_written = false;
    _lock_state.clear();
    try {
        auto usb_info = GetUSBInfo().object_items();
        auto serial = usb_info["serial"].string_value();
        usb_info.erase("status");
		/* FD-8765: a service the flash needs is disabled (vds: the partitions could not be deleted). Say which one and stop
		   before anything is backed up or written, rather than fail half way with "Cannot delete partition". In the "Failed
		   to Flash" popup (exception_detail), where that failure was said, and in the status's tooltip. */
		if (const auto problems = host_services::Problems(); !problems.empty()) {
			const auto reason = host_services::Describe(problems);
			logWrite(LogLevel::error, 0, simple_format("[flash][%] flashing stopped, nothing written: %", serial, reason), {});
			SetState(State::Failed);
			SetExceptionDetail(reason);
			SetFailedReason(reason);
			UpdateDriveStatus();
			return false;
		}
		logWrite(LogLevel::info, 0, simple_format("[flash][%] backup data before write image", serial), usb_info);
		if (!CheckDriveLockState(drive)) {
			UpdateDriveStatus();
			return false;
		}
		// FD-8716: a new drive has nothing to back up, so a failure after the write keeps nothing on this PC.
		bool backed_up = false;
		if (drive->GetDriveStatus() != StatusNotInstalled) {
			if (!Backup()) {
				logWrite(LogLevel::info, 0, simple_format("[flash][%] backup data return false (maybe logical disk is empty)", serial), usb_info);
				SetState(State::BackupDataFailed);
				SetExceptionDetail(State2String());
				throw std::runtime_error(State2String());
			}
			backed_up = true;
			/* FD-7506: some files could not be backed up (dirty NTFS after an unclean unplug).
			   FD-4560 behavior is kept — the drive is not flashed — unless the user, informed of
			   what cannot be preserved, explicitly chooses to continue. */
			const auto &backup_failed = drive->GetBackupFailedFiles();
			if (!backup_failed.empty()) {
				logWrite(LogLevel::info, 0, simple_format("[flash][%] backup incomplete (% file(s) not preserved), waiting for user confirmation", serial, backup_failed.size()), {});
				SetState(State::WaitingBackupConfirm);
				if (!WaitForBackupDecision()) {
					logWrite(LogLevel::info, 0, simple_format("[flash][%] flashing canceled, drive left untouched", serial), {});
					SetState(State::BackupDataFailed);
					SetFailedReason(simple_format("% file(s) could not be backed up and flashing was canceled", backup_failed.size()));
					UpdateDriveStatus();
					return false;
				}
				logWrite(LogLevel::info, 0, simple_format("[flash][%] user confirmed flashing without % file(s)", serial, backup_failed.size()), {});
			}
		}
		logWrite(LogLevel::info, 0, simple_format("[flash][%]status", serial), State2String());
        SetState(State::Flashing);
        InitBuffer();
		logWrite(LogLevel::info, 0, simple_format("[flash][%] begin write image", serial), {});
        {
            // FD-8769: Kiosk's Paragon service holds the disk open; paused for the write only, then put back.
            const Utils::ParagonPause paragon_pause;
            WriteImageToPhysical();
        }
        _image_written = true;
		logWrite(LogLevel::info, 0, simple_format("[flash][%] write image done, begin update letter", serial), {});
		/* FD-8716: the backup goes back onto the new volume's letter, which Windows can give tens of seconds after the
		   write. Without one by the bound nothing is restored, and the flash says so: the backup stays on this PC. */
		const std::string dos_drive = _drive->AwaitMountPoint(kDataVolumeWait);
		if (dos_drive.empty()) {
			logError(simple_format("[flash][%] the data volume got no drive letter within % s, nothing restored; %", serial,
				duration_cast<seconds>(kDataVolumeWait).count(),
				backed_up ? "the backup stays in " + drive->GetBackupPath().string() : std::string("no backup was taken")), 0);
			SetState(State::Failed);
			SetFailedReason(backed_up
				? "Failed to restore the drive's data: Windows gave its data partition no drive letter. The data is kept on this PC."
				: "Failed to finish the drive: Windows gave its data partition no drive letter.");
			UpdateDriveStatus();
			return false;
		}
		logWrite(LogLevel::info, 0, simple_format("[flash][%] update letter done, begin restore", serial), {});
		std::filesystem::path otp_database_path = DriveUtils::get_database_path(serial);
		std::filesystem::path otp_database_backup_path = drive->GetBackupPath() / DriveUtils::DRIVE_OTP_DATABASE_PATH;
		std::error_code ec;
		std::filesystem::create_directories(otp_database_backup_path.parent_path(), ec);

		Upgrade upgrade;
		auto imageVer = upgrade.GetDDpkgVersion("current/mdd-dd.yml");
		bool isOldImage = !Utils::IsNewer(imageVer, OTPDatabase::OLD_DATABASE_MDD_IMAGE, false);
		logWrite(LogLevel::info, 0, simple_format("[flash][%] image classified as % (version=%)", serial, isOldImage ? "old" : "new", imageVer), {});

		if (isOldImage) {
			if (!SetDriveCreationInfoDB()) {
				logError(simple_format("[flash][%] Failed to create otp db", serial), 0);
				RestoreAfterFailure(serial);
				SetState(State::Failed);
				SetFailedReason("Failed to create otp db");
				UpdateDriveStatus();
				return false;
			}
		}

		Utils::CopyOTPDatabase(otp_database_path, otp_database_backup_path);

		if (!Restore(dos_drive)) {
			logError(simple_format("[flash][%] the restore did not complete; %", serial,
				backed_up ? "the backup stays in " + drive->GetBackupPath().string() : std::string("no backup was taken")), 0);
			// FD-7717: what did go back is committed all the same; the flash has failed either way.
			_drive->FlushVolume();
			SetState(State::Failed);
			SetFailedReason(backed_up ? "Failed to restore all of the drive's data. The data is kept on this PC."
									  : "Failed to finish the drive: not everything could be written to its data partition.");
			UpdateDriveStatus();
			return false;
		}
		logWrite(LogLevel::info, 0, simple_format("[flash][%] restore done", serial), {});
		/* FD-7717: the restore went through the Windows cache; commit it to the stick before the UI
		   says the drive is ready, otherwise an early unplug ships a drive whose /data NTFS is
		   missing its last metadata writes and MDD crash-loops at boot. A drive we could not flush
		   is a failed drive, not a finished one. require_clean: the volume was formatted and
		   restored moments ago, so a set NTFS dirty bit here is a real defect (FD-7906.1 made the
		   dirty bit advisory everywhere else). */
		if (!_drive->FlushVolume(/*require_clean=*/true)) {
			logError(simple_format("[flash][%] failed to flush restored data to the drive", serial), 0);
			SetState(State::Failed);
			SetFailedReason("Failed to flush data to the drive. Please create the drive again.");
			UpdateDriveStatus();
			return false;
		}
		/* FD-7665: the restored data is durable only now that FD-7717's FlushVolume above has
		   confirmed it, so this is where the host-side backup stops being the only copy. Keeping
		   the decision here rather than in RestoreBackupData is what lets a transient flush
		   failure retain the backup while a later success still cleans it up. */
		_drive->DiscardBackup();
		/* FD-8001: the mount point first, and both before Finish(). Every failure path above
		   already pairs these two, but the success path refreshed the status alone -- and a drive
		   that has just been repartitioned comes back with no NTFS letter, which is exactly the
		   case GetDriveCurrentVersion answers "" to. So the finished drive reported no version at
		   all, and nothing revisited it until the next USB event; Create MD Drive showed an empty
		   Current Version until the user switched tabs.
		   Ahead of Finish() because "Flashed successfully" is what stops the UI polling: by the
		   time that state can be read, the row it is read from has to be the finished one.
		   No waiting for the letter here: GetDriveCurrentVersion resolves the volume from the
		   drive's serial, so it no longer depends on this field being right. */
		UpdateLogicalDiskMountpoint();
		UpdateDriveStatus();
		Finish();
		logWrite(LogLevel::info, 0, simple_format("[flash] write image successull", serial), {});
        return true;
    }
    catch (const std::filesystem::filesystem_error& e) {
        logError(e.what(), 0);
        const auto msg = !e.code().message().empty() ? e.code().message() : e.what();
        SetExceptionDetail(msg);
        SetState(State::Failed);
        SetFailedReason(msg);
        UpdateLogicalDiskMountpoint();
        if (_image_written) {
            auto usb_info = GetUSBInfo().object_items();
            RestoreAfterFailure(usb_info["serial"].string_value());
            SetState(State::Failed);
        }
        UpdateDriveStatus();
        return false;
    }
    catch (const std::exception& e) {
        logError(e.what(), 0);
        SetExceptionDetail(e.what());
        SetState(State::Failed);
        SetFailedReason(e.what());
        UpdateLogicalDiskMountpoint();
        /* FD-7254 | user data (reports, license, settings) was staged before the wipe;
           put it back on the drive even though a later flash step failed */
        if (_image_written) {
            auto usb_info = GetUSBInfo().object_items();
            RestoreAfterFailure(usb_info["serial"].string_value());
            SetState(State::Failed);
        }
        UpdateDriveStatus();
        return false;
    }
}

void DDFlash::RestoreAfterFailure(const std::string& serial)
{
    try {
        logWrite(LogLevel::info, 0, simple_format("[flash][%] flash failed after image write, restoring backed up data", serial), {});
        /* FD-8716: only onto the letter Windows lists for this drive now. A drive missing from the listing keeps its old
           letter in _dos_drive, and after a write that letter can be another drive's. */
        const std::string dos_drive = _drive->UpdateMountPoint().value_or(std::string{});
        if (dos_drive.empty()) {
            logError(simple_format("[flash][%] no drive letter for the data volume, nothing restored; the backup stays in %", serial, _drive->GetBackupPath().string()), 0);
            return;
        }
        const bool restored = Restore(dos_drive);
        // FD-7717: best effort, the drive is already reported failed; keep what was restored intact.
        _drive->FlushVolume();
        if (restored)
            logWrite(LogLevel::info, 0, simple_format("[flash][%] restore after failure done", serial), {});
        else
            logError(simple_format("[flash][%] restore after failure incomplete; the backup stays in %", serial, _drive->GetBackupPath().string()), 0);
    }
    catch (const std::exception& e) {
        logError(simple_format("[flash][%] restore after failure failed: %", serial, e.what()), 0);
    }
}

json11::Json DDFlash::GetStatus() const
{
    json11::Json::object info;
    info["state"] = State2String();
	info["failed_detail_reason"] = GetFailedReason();
    info["exception_detail"] = GetExceptionDetail();
    if (_state == State::Backup || _state == State::Restore) {
        auto totalBackupBytes = static_cast<double>(_drive->GetBackupTotalBytes());
        auto transferBytes = static_cast<double>(_drive->GetBackupTransferBytes());
        info["bytes_written"] = transferBytes;
        info["total_bytes"] = totalBackupBytes;
        info["percent"] = Utils::ProgressPercent(transferBytes, totalBackupBytes);
    }
    else {
        auto totalWrittenDouble = static_cast<double>(_totalWritten);
        auto totalBytesDouble = static_cast<double>(_totalBytes);
        info["bytes_written"] = totalWrittenDouble;
        info["total_bytes"] = totalBytesDouble;
        info["percent"] = Utils::ProgressPercent(totalWrittenDouble, totalBytesDouble);
    }
    /* FD-7506: tell the UI what could not be backed up. Only read the list outside the Backup
       state — while waiting for confirmation the flash thread is blocked, so the read is safe.
       The full list is serialized so the operator can scroll through every entry; the modal
       is only shown briefly while the user decides continue/cancel, so the extra bytes per
       poll are bounded in wall-clock time. */
    if (_drive != nullptr && _state != State::Backup) {
        const auto& failed = _drive->GetBackupFailedFiles();
        if (!failed.empty()) {
            json11::Json::array files(failed.begin(), failed.end());
            info["backup_failed_files"] = files;
            info["backup_failed_count"] = static_cast<int>(failed.size());
        }
    }
    if (!_lock_state.empty())
        info["lock_state"] = _lock_state;
    return info;
}

bool DDFlash::IsRunning() const
{
    return (_state == State::Flashing || _state == State::Retrying || _state == State::Backup || _state == State::Restore || _state == State::WaitingBackupConfirm);
}

void DDFlash::SetBackupDecision(bool proceed)
{
    {
        std::lock_guard<std::mutex> lock(_backup_decision_mutex);
        _backup_decision = proceed ? BackupDecision::Proceed : BackupDecision::Cancel;
    }
    _backup_decision_cv.notify_all();
}

bool DDFlash::WaitForBackupDecision()
{
    /* No answer within the timeout = cancel: keeps FD-4560's fail-safe default
       (drive not flashed, data kept) when nobody is at the console. */
    constexpr auto kDecisionTimeout = minutes(10);
    const auto deadline = steady_clock::now() + kDecisionTimeout;
    std::unique_lock<std::mutex> lock(_backup_decision_mutex);
    while (_backup_decision == BackupDecision::None) {
        if (!g_should_keep_running.load(std::memory_order_relaxed))
            return false;
        if (steady_clock::now() >= deadline) {
            logWrite(LogLevel::error, 0, "[flash] no answer to backup-incomplete confirmation, canceling", {});
            return false;
        }
        _backup_decision_cv.wait_for(lock, milliseconds(500));
    }
    return _backup_decision == BackupDecision::Proceed;
}

void DDFlash::SetTotalImageBytes(uint64_t bytes)
{
    _totalBytes = bytes;
}

DDFlash::~DDFlash()
{
    if (_physical_drive_handle == INVALID_HANDLE_VALUE) {
        return;
    }
    CloseHandle(_physical_drive_handle);
}

void DDFlash::WriteImageToPhysical()
{
	{
		auto sfdisk_path = fs::path(_img_path) / "../partition-layout-info/sfdisk.json";
		std::error_code ec;
		if (!fs::exists(sfdisk_path, ec)) {
			ThrowError(0, "MetaDefender Drive flash failed. Please re-download the image and retry.");
			logError("[DDFlash::WriteImageToPhysical] MetaDefender Drive flash failed. Please re-download the image and retry.", 0);
			return;
		}
	}
    std::string errorMsg;
    int8_t numberOfRetry = 0;
    std::string physicalName = _drive->GetPhysicalName();
	auto serial = _drive->GetSerialNumber();

	// Re-scan the system to find the current physical drive path for this serial number.
	// Windows may re-enumerate USB devices (assigning a new PhysicalDriveN index) after
	// partition operations or a Paragon ext4 mount/unmount during backup, making the
	// cached physical name stale.
	auto refreshPhysicalName = [&]() {
		/* FD-8238: a drive not in the list is looked for again for a few seconds, and if it is still missing the flash
		   stops. It used to carry on with the cached \\.\PhysicalDriveN, which by then may be another disk: the
		   partitions deleted and the image written below would have been that disk's. */
		const auto newName = flash_target::FindBySerial(serial, [] { return DriveUtils::GetDriveInfo(); },
			flash_target::kFindAttempts, flash_target::kFindPause, [](std::chrono::milliseconds pause) { std::this_thread::sleep_for(pause); });
		if (newName.empty()) {
			logError(simple_format("[WriteImageToPhysical][%] drive not found by its serial, not writing to the cached % in case it is another disk",
				serial, physicalName), 0);
			ThrowError(0, flash_target::kNotFoundMessage);
		}
		if (newName != physicalName) {
			logWrite(LogLevel::info, 0,
				simple_format("[WriteImageToPhysical][%] physical drive re-enumerated", serial),
				json11::Json::object({ {"from", physicalName}, {"to", newName} }));
			physicalName = newName;
		}
		/* FD-8810: ResizeFirstPartition (DDFlashLCD) works on a disk number too; it reads this one. */
		_current_physical_name = physicalName;
	};

    while(true) {
        try
        {
			// Re-detect physical name at loop start: the drive may have been re-enumerated
			// (e.g. by the Paragon ext4 driver during backup), changing its PhysicalDriveN number.
			refreshPhysicalName();
			/* FD-8935: Windows numbers disks in decimal. Read as hex (DTK-271), PhysicalDrive10 was disk 16 and the
			   letters of that other disk were removed below. */
			const int disk = USBUtils::get_physical_drive_number_fast(physicalName);
			if (disk <= 0) {
				logError(simple_format("[WriteImageToPhysical][%] no usable disk number in % (read %), flash stopped", serial,
					physicalName, disk), 0);
				throw flash_target::StopFlash(flash_target::TargetStepFailure(disk, 0));
			}

			/* FD-8810: the partitions of an offline disk cannot be deleted; diskpart answers "The operation is not
			   allowed on a disk that is offline". This is about the whole disk. BringDataPartitionOnline (FD-7695)
			   and the FD-8117 step in USBUtils clear only partition 1's offline flag, which does not help here. A
			   disk stays offline until something brings it online, so this runs on every pass, the retry included. */
			BringDiskOnline(physicalName);

            // Unassign all drives letters
            const char letter = USBUtils::RemoveDriveLetters(static_cast<DWORD>(disk), TRUE, FALSE);
            /* FD-8935: a return here let FormatImage carry on as if the image had been written. */
            if (const auto failure = flash_target::TargetStepFailure(disk, letter); !failure.empty()) {
                logError(simple_format("[WriteImageToPhysical][%] disk % (%) has no drive letter and no free one was found, flash stopped",
                    serial, disk, physicalName), 0);
                throw flash_target::StopFlash(failure);
            }
			logWrite(LogLevel::info, 0, simple_format("[WriteImageToPhysical][%] start format/delete partitions", serial), {});

            /* FD-7695: mark the drive as mutated BEFORE the first destructive step. _image_written
               gates RestoreAfterFailure() in both FormatImage catch blocks, and it used to be set
               only after WriteImageToPhysical() returned -- so anything that threw from inside this
               function skipped the restore entirely, on a drive whose partitions had already been
               deleted. The user's licence, settings and reports exist only in the host-side staging
               folder at that point, so they were lost and the staging directory leaked. That became
               reachable when the resize failure started throwing from AdjustPartitionLayout(), but
               the same hole already covered the "Cannot delete partition" and "Cannot open physical
               drive" throws below. The flag means "the drive has been changed, recovery is
               required", which is true from the next line onwards. */
            _image_written = true;

            USBUtils::DeletePartitions(physicalName);
            if (numberOfRetry > 0) {
                if (!USBUtils::DeletePartitionsByDiskpart(physicalName)) //retry by diskpart
                {
                    /* FD-7695: no Win32 error to report here. DeletePartitionsByDiskpart returns
                       false when diskpart ran but did not print its success line, so GetLastError()
                       holds whatever the preceding calls happened to leave -- it described the
                       plumbing, not the failure. diskpart's own output is in the log under
                       [DeletePartitionsByDiskpart] output. */
                    errorMsg = "Cannot delete partition";
                    ThrowError(0, errorMsg);
                }
            }
			logWrite(LogLevel::info, 0, simple_format("[WriteImageToPhysical][%] format/delete partitions done", serial), {});

			// After partition deletion Windows may re-enumerate the USB device, assigning it a
			// new PhysicalDriveN number. Wait briefly for re-enumeration to complete, then
			// re-detect so OpenDrive uses the correct path.
			std::this_thread::sleep_for(seconds(2));
			refreshPhysicalName();

            _physical_drive_handle = OpenDrive(physicalName);

            if (_physical_drive_handle == INVALID_HANDLE_VALUE)
            {
                errorMsg = "Cannot open physical drive";
                ThrowError(GetLastError(), errorMsg);
            }
			//perform a harmless read to forces the disk class driver to fully initialize the device.
            BYTE sector[512];
			DWORD read;
			SetFilePointer(_physical_drive_handle, 0, FILE_BEGIN);
			ReadFile(_physical_drive_handle, sector, sizeof(sector), &read, nullptr);

            char wipePartition[512 * 1024] = {0};
            SendBytes(wipePartition, 512 * 1024);
            RunWriter();
            AdjustPartitionLayout();
            if (!IsWrittingSuccessful()) {
                errorMsg = "Failed to write to drive";
                ThrowError(GetLastError(), errorMsg);
            }
            CloseDriveHandle();
            break;
        }
        catch (const flash_target::StopFlash&)
        {
            // FD-8935: a second pass would stop the same way; FormatImage shows the reason.
            CloseDriveHandle();
            throw;
        }
        catch (const std::exception& e)
        {
            auto serial = _drive->GetSerialNumber();
            errorMsg = e.what();
            //DTK-53: Retry once if the first creation is failed, state will be "Retrying" and the percentage of flashing will be 0%
            CloseDriveHandle();
            if (numberOfRetry == MAX_OF_RETRY) {
                logError(simple_format("Serial: %. Maximum retry reached. Exception: %", serial, errorMsg), 0);
                /* FD-7695: rethrow rather than rebuild. errorMsg is already e.what(), so for a
                   std::system_error it carries the formatted code text; wrapping it again with a
                   fresh GetLastError() -- read after logging and CloseDriveHandle() have run, and
                   so unrelated to the original failure -- appended a second copy and produced
                   "Cannot delete partition: The pipe has been ended.: The pipe has been ended.".
                   Rethrowing preserves the original exception exactly. */
                throw;
            }
            logError(simple_format("Serial: %. The first creation was failed. Exception: %. Attempting to remake the drive", serial, errorMsg), 0);
            numberOfRetry++;
            SetState(State::Retrying);
            _totalWritten = 0;
        }
    }
}

bool DDFlash::IsWrittingSuccessful()
{
    BYTE layout[4096] = { 0 };
    DWORD dl_size;
	PDRIVE_LAYOUT_INFORMATION_EX DriveLayout = (PDRIVE_LAYOUT_INFORMATION_EX)(void*)layout;
    bool r = DeviceIoControl(_physical_drive_handle, IOCTL_DISK_GET_DRIVE_LAYOUT_EX, NULL, 0, layout, sizeof(layout), &dl_size, NULL);
    if (!r || dl_size <= 0) {
        ThrowError(::GetLastError(), "Failed to get drive layout after creation");
    }
    if (static_cast<int>(DriveLayout->PartitionCount) < 3)
    {
        return false;
    }
	bool hasRealPartition = std::find_if(DriveLayout->PartitionEntry, DriveLayout->PartitionEntry + DriveLayout->PartitionCount,
									[](const PARTITION_INFORMATION_EX &p) { return p.Mbr.PartitionType != 0; }) != DriveLayout->PartitionEntry + DriveLayout->PartitionCount;
	if (!hasRealPartition) {
		logWrite(LogLevel::error, 0, "No real partition", {});
        return false;
    }
    return true;
}

HANDLE DDFlash::OpenDrive(std::string physicalName)
{
    for (int i = 0; i < 10; i++)
    {
        auto dest = USBUtils::OpenDrive(physicalName.c_str(), true);
        if (dest != nullptr && dest != INVALID_HANDLE_VALUE)
            return dest;

        std::this_thread::sleep_for(20ms * i);
    }
    return INVALID_HANDLE_VALUE;
}

void DDFlash::RunWriter()
{
    for (const auto& file : fs::directory_iterator(_img_path)) {
		auto filename = fs::path(file).filename().string();
		if (filename == "sfdisk.json") {
			continue;
		}
        ProcessDiskImage(file.path().string());
    }
    FlushFileBuffers(_physical_drive_handle);

    /* Chunk 0 goes last: it holds the partition table, and once the table is on the disk Windows mounts its volumes
       and refuses our writes inside them. FD-8730: chunk 0 also holds the first sectors of partition 1, so
       image_write::WriteChunk writes its table after them, as the very last write of the image. An image without
       chunk 0 has no table and fails here. */
    WriteDiskChunk(std::string(_img_path) + "0", 0);

    FlushFileBuffers(_physical_drive_handle);

    /* FD-7695: the MBR above went down through a raw disk handle, which bypasses the storage stack,
       so partmgr still holds whatever partition table it believed in before. That matters because
       SetDiskSignature below is a read-modify-write of the WHOLE layout (Windows has no set-just-
       the-signature call), so it would read the stale cache and write it straight back over the
       table we just restored. On the retry path the stale cache is empty -- clean-usb.ps1 ran
       "diskpart clean" -- so the drive ends up with no partitions at all and the resize is then
       blamed for it. Make Windows re-read sector 0 first. */
    DWORD updateBytes = 0;
    if (!DeviceIoControl(_physical_drive_handle, IOCTL_DISK_UPDATE_PROPERTIES,
            nullptr, 0, nullptr, 0, &updateBytes, nullptr)) {
        logWrite(LogLevel::error, 0, simple_format("[RunWriter] could not re-read the partition table after writing the MBR, error: %",
                std::to_string(::GetLastError())), {});
    }

    /* Gives the disk another random signature through Windows' own layout call, and logs the layout Windows read back
       (FD-7695). The MBR written above already carries a random signature (FD-8810, StampRandomDiskSignature), so
       the image's fixed one is not on the disk at this point, unless chunk 0 had no MBR marker (logged there). */
    SetDiskSignature();
}

void DDFlash::ProcessDiskImage(const std::string& file_path)
{
    auto start = file_path.find_last_of("\\");
    auto seekString = file_path.substr(start + 1);
    auto seek = string_cast<int64_t>(seekString);

    if (seek == 0) {
        return;
    }

    seek *= 512; //blocks to bytes

    WriteDiskChunk(file_path, seek);
}

void DDFlash::WriteDiskChunk(const std::string& file_name, uint64_t seek)
{
    if (!g_should_keep_running.load(std::memory_order_relaxed)) {
        ThrowError(0, "Writing drive image is interrupted");
        return;
    }
    image_write::WriteChunkFile(file_name, seek, _buffer.get(), BUFFER_SIZE,
        [this](uint64_t diskOffset, const char* data, size_t size) {
            SetFilePointer(_physical_drive_handle, static_cast<int64_t>(diskOffset), FILE_BEGIN);
            /* FD-8810: the piece at disk offset 0 holds the MBR (written last, FD-8730); it goes out with a random disk
               signature, so the image's fixed one never reaches a drive. */
            if (diskOffset == 0) {
                std::vector<char> mbr(data, data + size);
                StampRandomDiskSignature(mbr.data(), mbr.size());
                SendBytes(mbr.data(), static_cast<std::streamsize>(mbr.size()));
                return;
            }
            SendBytes(data, static_cast<std::streamsize>(size));
        });
}

void DDFlash::SendBytes(const char* writeBuffer, std::streamsize count)
{
    DWORD written = 0;
    // Not safe cast but we manage count is not big so that DWORD can store
    if (!WriteFile(_physical_drive_handle, writeBuffer, static_cast<DWORD>(count), &written, nullptr) || written != count)
    {
        ThrowError(GetLastError(), "Cannot write buffer into physical drive");
    }
    _totalWritten += written;
};

/* FD-8810: gives the MBR a random disk signature (bytes 440-443) before it reaches the disk, so the image's fixed
   signature is never written to a drive. Why: DiskSignatureLogic.h. */
void DDFlash::StampRandomDiskSignature(char* data, size_t size)
{
    const auto serial = _drive->GetSerialNumber();
    if (!disk_signature::HasMbr(data, size)) {
        logWrite(LogLevel::error, 0, simple_format("[RunWriter][%] the first chunk of the image does not start with an MBR, "
                "written as it is", serial), {});
        return;
    }
    const auto imageSignature = disk_signature::SignatureOf(data);
    std::random_device rd;
    const auto signature = disk_signature::NewSignature([&rd] { return static_cast<std::uint32_t>(rd()); }, imageSignature);
    disk_signature::StampSignature(data, size, signature);

    char text[64] = { 0 };
    snprintf(text, sizeof(text), "%08X instead of the image's %08X", signature, imageSignature);
    logWrite(LogLevel::info, 0, simple_format("[RunWriter][%] writing the MBR with disk signature %", serial, std::string(text)), {});
}

/* FD-8810: brings the whole target disk online, and clears its read-only flag, when Windows reports them set. A disk
   that is online and writable is read once and nothing is changed or logged. A change is reported as done only when
   the disk, read again, shows it; otherwise the result says FAILED (with the Windows error) and is logged at error
   level. Best effort: the flash goes on either way. If the disk is still offline, the first pass does not notice at
   the partition delete (USBUtils::DeletePartitions' result is not checked); it fails later, at the data partition and
   the resize. On the retry pass diskpart reports it. Disk 0 is never touched (clean-usb.ps1 refuses it too).
   FD-8765: through the disk's own IOCTLs (windows_disk), not Get-Disk/Set-Disk, which need the smphost service. */
void DDFlash::BringDiskOnline(const std::string& physicalName)
{
    const auto serial = _drive->GetSerialNumber();
    const int disk = USBUtils::get_physical_drive_number_fast(physicalName);
    if (disk <= 0) {
        logWrite(LogLevel::error, 0, simple_format("[BringDiskOnline][%] no usable disk number in %, skipped", serial, physicalName), {});
        return;
    }
    const std::string d = std::to_string(disk);

    DWORD error = 0;
    const auto before = windows_disk::ReadDiskFlags(disk, &error);
    if (!before) {
        logWrite(LogLevel::error, 0, simple_format("[BringDiskOnline][%] disk %: cannot read its attributes: Windows error % (%)",
                serial, d, std::to_string(error), Utils::GetErrorMessage(error)), {});
        return;
    }
    if (!before->offline && !before->readOnly) {
        return;
    }

    std::string result;
    if (before->offline)
        result += "offline; ";
    if (before->readOnly)
        result += "read-only; ";
    const DWORD cleared = windows_disk::ClearDiskFlags(disk, *before);
    const auto after = windows_disk::ReadDiskFlags(disk, &error);
    if (!after) {
        result += "FAILED: cannot read the disk again; ";
    } else {
        if (before->offline)
            result += after->offline ? "FAILED: still offline; " : "brought online; ";
        if (before->readOnly)
            result += after->readOnly ? "FAILED: still read-only; " : "read-only cleared; ";
    }
    const bool problem = result.find("FAILED") != std::string::npos;
    if (problem && cleared != 0)
        result += simple_format("error: Windows error % (%)", std::to_string(cleared), Utils::GetErrorMessage(cleared));
    logWrite(problem ? LogLevel::error : LogLevel::info, 0, simple_format("[BringDiskOnline][%] disk %: %", serial, d, result), {});
}

std::string DDFlash::CurrentPhysicalName() const
{
    return _current_physical_name.empty() ? _drive->GetPhysicalName() : _current_physical_name;
}

void DDFlash::SetDiskSignature()
{
    // Thanks to refus repo
    BYTE layout[4096] = { 0 };
    DWORD bytesReturn;
    BOOL result;
    PDRIVE_LAYOUT_INFORMATION_EX DriveLayout = (PDRIVE_LAYOUT_INFORMATION_EX)(void*)layout;
    result = DeviceIoControl(_physical_drive_handle, IOCTL_DISK_GET_DRIVE_LAYOUT_EX, nullptr, 0, &layout, sizeof(layout), &bytesReturn, nullptr);
    if (result == FALSE || bytesReturn <= 0) {
        ThrowError(::GetLastError(), "Failed to get disk signature");
    }

    /* FD-7695: this runs immediately after chunk 0 (the MBR) was written, so what it reads here is
       the first look at the partition table the image just laid down. Log it -- if the table is
       already empty at this point, the MBR write or the re-read is at fault, not AdjustPartitionLayout
       further downstream, and that is otherwise impossible to tell apart from the logs. */
    int realPartitions = 0;
    for (DWORD i = 0; i < DriveLayout->PartitionCount && i < 4; ++i) {
        if (DriveLayout->PartitionEntry[i].Mbr.PartitionType != 0) {
            ++realPartitions;
        }
    }
    logWrite(LogLevel::info, 0, simple_format("[SetDiskSignature] layout after writing the MBR: % slot(s), % real partition(s)",
            std::to_string(DriveLayout->PartitionCount), std::to_string(realPartitions)), {});

    /* Same trap as AdjustPartitionLayout: this is a read-modify-write of the whole layout, so
       writing back what was read would stamp an EMPTY table onto a disk whose MBR was just
       restored. Only the signature needs changing; if there is no table to re-sign, leave the disk
       alone and let the caller's validation report it. */
    if (realPartitions == 0) {
        logWrite(LogLevel::error, 0, "[SetDiskSignature] no partitions to sign, skipping to avoid writing an empty table", {});
        return;
    }

    DriveLayout->Mbr.Signature = static_cast<DWORD>(std::random_device{}());
    result = DeviceIoControl(_physical_drive_handle, IOCTL_DISK_SET_DRIVE_LAYOUT_EX, (BYTE*)DriveLayout, bytesReturn, nullptr, 0, &bytesReturn, nullptr);
    if (result == FALSE) {
        ThrowError(::GetLastError(), "Failed to set disk signature");
    }
}

void DDFlash::InitBuffer()
{
    _buffer = std::make_unique<char[]>(BUFFER_SIZE);
}

void DDFlash::SetFilePointer(HANDLE hFile, int64_t offest, DWORD method)
{
    LARGE_INTEGER liOfs;
    liOfs.QuadPart = offest;
    LARGE_INTEGER liNew = { 0 };
    if (!SetFilePointerEx(hFile, liOfs, &liNew, method)) {
        ThrowError(GetLastError(), "Cannot set offset");
    }
}

bool DDFlash::Backup() {
	_state = State::Backup;
	return _drive->BackupData();
}

bool DDFlash::CheckDriveLockState(MDDrivePhysicalDisk* drive) {
	const auto resolve_db_path = [](MDDrivePhysicalDisk* d) -> fs::path {
		auto root = d->GetDosDrive();
		if (root.empty())
			return {};
		if (root.back() != '\\' && root.back() != '/')
			root += '\\';
		return fs::path(root) / DriveUtils::DRIVE_OTP_DATABASE_PATH;
	};

	std::error_code ec;
	auto db_path = resolve_db_path(drive);
	if (db_path.empty() || !fs::exists(db_path.parent_path(), ec) || ec)
		return true;

	unsigned long open_error = 0;
	auto db_state = Utils::CheckOtpDatabase(db_path, &open_error);
	if (db_state != Utils::OtpDbState::Ok) {
		drive->RepairNtfsVolumeIfDirty();
		db_path = resolve_db_path(drive);
		if (db_path.empty())
			return true;
		db_state = Utils::CheckOtpDatabase(db_path, &open_error);
	}
	/* FD-8760: Windows would not let the Toolkit read the lock (a removable storage policy, security software). It is not
	   a lock to unenroll, and the flash would erase a lock it could not back up: say why and stop before anything is
	   written. */
	if (db_state == Utils::OtpDbState::Unreadable) {
		logWrite(LogLevel::error, 0,
			simple_format("[flash][%] lock configuration cannot be read: Windows error % (%), flashing stopped, nothing written",
				drive->GetSerialNumber(), open_error, Utils::GetErrorMessage(open_error)), db_path.string());
		SetState(State::Failed);
		SetFailedReason(drive_access::Warning(open_error));
		return false;
	}
	const auto drive_version = drive->GetDriveCurrentVersion();
	const bool is_old_drive = !drive_version.empty() &&
		!Utils::IsNewer(drive_version, OTPDatabase::OLD_DATABASE_MDD_IMAGE, false);
	logWrite(LogLevel::info, 0,
		simple_format("[flash][%] lock configuration check: state=%, drive version=%, path=%",
			drive->GetSerialNumber(),
			db_state == Utils::OtpDbState::Ok ? "ok" : (db_state == Utils::OtpDbState::Missing ? "missing" : "unreadable"),
			drive_version, db_path.string()), {});
	if (db_state == Utils::OtpDbState::Ok || (db_state == Utils::OtpDbState::Missing && !is_old_drive))
		return true;

	_lock_state = (db_state == Utils::OtpDbState::Missing) ? "missing" : "unreadable";
	logWrite(LogLevel::error, 0,
		simple_format("[flash][%] lock configuration %, flashing blocked until the drive is unenrolled",
			drive->GetSerialNumber(), _lock_state), {});
	SetState(State::UnenrollRequired);
	SetFailedReason("This MetaDefender Drive must be unenrolled before it can be flashed");
	return false;
}

void DDFlash::UpdateLogicalDiskMountpoint()
{
    _drive->UpdateMountPoint();
}

bool DDFlash::Restore(const std::string& dos_drive)
{
    _state = State::Restore;
    // FD-9030: the manifest of the image this toolkit writes names the build with its hotfix letter and quality.
    return _drive->RestoreBackupData(dos_drive, Upgrade().GetDDpkgVersion("current/mdd-dd.yml"));
}

bool DDFlash::SetDriveCreationInfoDB()
{
    return _drive->SetDriveCreationInfoDB();
}

void DDFlash::UpdateDriveStatus()
{
    _drive->UpdateDriveStatus();
}

void DDFlash::Finish()
{
    _state = State::Finish;
}

void DDFlash::CloseDriveHandle()
{
    if (_physical_drive_handle != INVALID_HANDLE_VALUE)
    {
        CloseHandle(_physical_drive_handle);
        _physical_drive_handle = INVALID_HANDLE_VALUE;
    }
}

json11::Json DDFlash::GetUSBInfo() const {
    return _drive->to_json();
}

std::string DDFlash::State2String() const
{
    switch(_state) {
    case State::Idle:
        return "Idle";
    case State::Backup:
        return "Backup";
    case State::Flashing:
        return "Flashing";
    case State::Retrying:
        return "Retrying";
    case State::Restore:
        return "Restoring backup";
    case State::Finish:
        return "Flashed successfully";
    case State::Failed:
        return "Flashed failed";
    case State::NoImageFound:
        return "No image found";
    case State::BackupDataFailed:
        return "Backup data failed";
    case State::WaitingBackupConfirm:
        return "Backup incomplete";
    case State::UnenrollRequired:
        return "Unenroll required";
    default:
        return "Unknown";
    }
    return "Unknown";
}

void DDFlash::SetState(State state)
{
    _state = state;
}

void DDFlash::SetFailedReason(const std::string& failed_detail_reason)
{
	if(failed_detail_reason.find("Failed to write to drive: The operation completed successfully") != std::string::npos){
		_failed_detail_reason = "Unknown error. Please collect log and send to OPSWAT";
		return;
	}
	_failed_detail_reason = failed_detail_reason;
}

std::string DDFlash::GetFailedReason() const {
	return _failed_detail_reason;
}

void DDFlash::SetExceptionDetail(const std::string &p_exception_detail) {
	_exception_detail = p_exception_detail;
}

std::string DDFlash::GetExceptionDetail() const {
	return _exception_detail;
}

void DDFlash::ThrowError(int error, const std::string& explanatory) const
{
    if (error == 0 || error == ERROR_SUCCESS) {
        throw std::runtime_error(explanatory);
    }
    throw std::system_error(error, std::system_category(), explanatory);
}

void DDFlash::AdjustPartitionLayout() {}

void DDFlashLCD::AdjustPartitionLayout() {
	BYTE layout[4096] = { 0 };
	DWORD bytesReturn;
	PDRIVE_LAYOUT_INFORMATION_EX DriveLayout = (PDRIVE_LAYOUT_INFORMATION_EX)(void *)layout;

	BOOL result = DeviceIoControl(_physical_drive_handle, IOCTL_DISK_GET_DRIVE_LAYOUT_EX,
			nullptr, 0, layout, sizeof(layout), &bytesReturn, nullptr);
	if (result == FALSE || bytesReturn <= 0) {
		ThrowError(::GetLastError(), "[DDFlashLCD] Failed to get drive layout for partition adjustment");
	}

	/* PartitionCount is NOT the number of partitions on an MBR disk -- it is the number of primary
	   SLOTS, so it reads 4 whether the table is full or completely empty. The real count is the
	   entries whose MBR type is not PARTITION_ENTRY_UNUSED, which is what IsWrittingSuccessful
	   further up checks too. Log every slot: without this the only visible symptom of an empty
	   table is the resize failing to find partition 1, which says nothing about the table being
	   blank. */
	int realPartitions = 0;
	std::string slots;
	for (DWORD i = 0; i < DriveLayout->PartitionCount && i < 4; ++i) {
		const PARTITION_INFORMATION_EX &p = DriveLayout->PartitionEntry[i];
		if (p.Mbr.PartitionType != 0) {
			++realPartitions;
		}
		slots += simple_format(" [%: type=0x% start=% size=%]", std::to_string(i),
				std::to_string(p.Mbr.PartitionType), std::to_string(p.StartingOffset.QuadPart),
				std::to_string(p.PartitionLength.QuadPart));
	}
	logWrite(LogLevel::info, 0, simple_format("[DDFlashLCD][%] drive layout read back: % slot(s), style %, % real partition(s):%",
			_drive->GetSerialNumber(), std::to_string(DriveLayout->PartitionCount),
			std::to_string(DriveLayout->PartitionStyle), std::to_string(realPartitions), slots), {});

	/* Refuse to touch a layout that is not the one we just wrote. Everything below rewrites entries
	   1 and 2 and sends the whole structure back, so an empty table would be written back as an
	   empty table -- destroying whatever the image write had just created and leaving the resize to
	   be blamed for it. Fail here, accurately, while the drive is still as the image left it. */
	if (realPartitions < 3) {
		// Plain sentence: this one reaches the user. The per-slot detail is in the log line above.
		ThrowError(0, simple_format("The partition table was not applied (% of 3 partitions found). "
				"Please create the drive again.", std::to_string(realPartitions)));
	}

	// Read partition start sectors from sfdisk.json
    auto sfdisk_path = fs::path(_img_path) / "../partition-layout-info/sfdisk.json";
	std::ifstream infile(sfdisk_path.string());
	if (!infile.is_open()) {
		ThrowError(0, "[DDFlashLCD] Failed to open sfdisk.json for partition layout");
	}
	std::stringstream buf;
	buf << infile.rdbuf();
	std::string err;
	auto json = json11::Json::parse(buf.str(), err);
	if (!err.empty() || !json.is_object()) {
		ThrowError(0, "[DDFlashLCD] Failed to parse sfdisk.json");
	}
	auto partitions = json["partitiontable"]["partitions"];
	if (!partitions.is_array() || partitions.array_items().size() < 3) {
		ThrowError(0, "[DDFlashLCD] sfdisk.json does not contain enough partitions");
	}

	auto partition2_start = static_cast<int64_t>(partitions.array_items()[1]["start"].number_value());
	auto partition3_start = static_cast<int64_t>(partitions.array_items()[2]["start"].number_value());

	int64_t PARTITION_2_START_SECTOR = partition2_start + _extend_size;
	int64_t PARTITION_3_START_SECTOR = partition3_start + _extend_size;

	// Update partition 2 (index 1) - only change starting offset
	if (DriveLayout->PartitionCount > 1) {
		DriveLayout->PartitionEntry[1].StartingOffset.QuadPart = PARTITION_2_START_SECTOR * 512LL;
		DriveLayout->PartitionEntry[1].Mbr.HiddenSectors = static_cast<DWORD>(PARTITION_2_START_SECTOR);
		DriveLayout->PartitionEntry[1].RewritePartition = TRUE;
	}

	// Update partition 3 (index 2) - only change starting offset
	if (DriveLayout->PartitionCount > 2) {
		DriveLayout->PartitionEntry[2].StartingOffset.QuadPart = PARTITION_3_START_SECTOR * 512LL;
		DriveLayout->PartitionEntry[2].Mbr.HiddenSectors = static_cast<DWORD>(PARTITION_3_START_SECTOR);
		DriveLayout->PartitionEntry[2].RewritePartition = TRUE;
	}

	// Mark partition 1 to not be rewritten
	DriveLayout->PartitionEntry[0].RewritePartition = FALSE;

	DWORD layoutSize = offsetof(DRIVE_LAYOUT_INFORMATION_EX, PartitionEntry) +
			(DriveLayout->PartitionCount * sizeof(PARTITION_INFORMATION_EX));

	result = DeviceIoControl(_physical_drive_handle, IOCTL_DISK_SET_DRIVE_LAYOUT_EX,
			(BYTE *)DriveLayout, layoutSize, nullptr, 0, &bytesReturn, nullptr);
	if (result == FALSE) {
		ThrowError(::GetLastError(), "[DDFlashLCD] Failed to set drive layout for partition adjustment");
	}

	// Force Windows to re-read partition table
	DeviceIoControl(_physical_drive_handle, IOCTL_DISK_UPDATE_PROPERTIES,
			nullptr, 0, nullptr, 0, &bytesReturn, nullptr);

	/* FD-7695: p2 and p3 are committed by the SET_DRIVE_LAYOUT_EX above; growing p1 is a
	   separate step. A failure here therefore does not leave the drive merely unexpanded, it
	   leaves it half-partitioned -- p1 at its original ~11.4 GB with the space p2/p3 vacated
	   (52.56 GB on a 64 GB target) stranded as unallocated. This used to be ignored and the
	   drive was still reported as created, so the customer only found out from Disk Management. */
	if (!ResizeFirstPartition()) {
		// Kept to one plain sentence to match the other flash failures the user sees, e.g.
		// "The file or directory is corrupted and unreadable." The half-partitioned detail and the
		// Windows reason are in the log; the dialog only needs to say what to do next.
		ThrowError(0, "Failed to expand the data partition. Please create the drive again.");
	}
}

DDFlashLCD::DDFlashLCD(std::string img_path) :
		DDFlash(std::move(img_path)) {
	auto ntfs_size = GetNtfsSize();
	if (ntfs_size != -1) {
		_ntfs_size = ntfs_size;
	} else {
		logWrite(LogLevel::error, 0, "[DDFlashLCD::DDFlashLCD] can not get ntfs size", {});
	}

	auto extend_to_size = GetNtfsExtendToSize();
	if (extend_to_size != -1) {
		_ntfs_extend_to_size = extend_to_size;
	} else {
		logWrite(LogLevel::error, 0, "[DDFlashLCD::DDFlashLCD] can not get ntfs_extend_to_size, using default 64GB", {});
		_ntfs_extend_to_size = 64LL * 1024LL * 1024LL * 1024LL / 512; // Default: 64GB in sectors
	}
}

int64_t DDFlashLCD::GetNtfsExtendToSize() {
	auto file_path = fs::path(_img_path) / "../partition-layout-info/sfdisk.json";
	std::string filename = file_path.string();

	std::ifstream infile(filename);
	if (!infile.is_open()) {
		return -1;
	}
	std::stringstream buffer;
	buffer << infile.rdbuf();
	std::string json_str = buffer.str();

	std::string err;
	auto json = json11::Json::parse(json_str, err);
	if (!err.empty() || !json.is_object()) {
		return -1;
	}

	auto ntfs_extend_to_size = json["ntfs_extend_to_size"];
	if (ntfs_extend_to_size.is_string()) {
		return std::stoll(ntfs_extend_to_size.string_value());
	}
	if (ntfs_extend_to_size.is_number()) {
		return static_cast<int64_t>(ntfs_extend_to_size.number_value());
	}

	return -1;
}

int64_t DDFlashLCD::GetNtfsSize() {
    auto file_path = fs::path(_img_path) / "../partition-layout-info/sfdisk.json";
	std::string filename = file_path.string();

	// read file contents into string
	std::ifstream infile(filename);
	if (!infile.is_open()) {
		return -1;
	}
	std::stringstream buffer;
	buffer << infile.rdbuf();
	std::string json_str = buffer.str();

	std::string err;
	auto json = json11::Json::parse(json_str, err);
	if (!err.empty() || !json.is_object()) {
		return -1;
	}

	// Traverse the JSON as per requirements
	auto partition_table = json["partitiontable"];
	if (!partition_table.is_object())
		return -1;
	auto partitions = partition_table["partitions"];
	if (!partitions.is_array() || partitions.array_items().size() == 0)
		return -1;
	auto first = partitions.array_items()[0];
	if (!first.is_object())
		return -1;
	auto size = first["size"];
	if (!size.is_number())
		return -1;

	return static_cast<int64_t>(size.number_value());
}

void DDFlashLCD::ProcessDiskImage(const std::string &file_path) {
	auto start = file_path.find_last_of("\\");
	auto seekString = file_path.substr(start + 1);
	auto seek = string_cast<int64_t>(seekString);
	if (seek == 0) {
		return;
	}

	_extend_size = static_cast<int64_t>(_ntfs_extend_to_size - _ntfs_size);

	if (seek >= 24000512) {
		seek = seek + _extend_size;
	}
	seek *= 512; //blocks to bytes

	WriteDiskChunk(file_path, seek);
}

/* FD-7695: growing the data partition's file system needs that file system mounted. On a host that is not mounting new
   volumes automatically, it is not.

   This does not mount anything itself. It brings partition 1's volume online, and Windows mounts the file system as a
   consequence -- which is why the check below is on the file system rather than on the flag: the flag is what we
   set, a mounted file system is what we actually need.

   Measured on a unit in that state: partition 1 came up offline, its volume had no file system, and mountvol listed
   it as "NOT MOUNTABLE UNTIL A VOLUME MOUNT POINT IS CREATED". The volume GUID path existed throughout: the mounted
   file system was the missing piece. Bringing it online is sufficient on its own; a drive letter was tried and
   confirmed unnecessary, it would only have taken one of the host's letters for no gain.

   Conditional on the state that needs it, so a volume that is already online -- the normal case -- is read and left
   alone. Best effort: the result is logged and the resize is attempted regardless, so this cannot remove a chance of
   success. FD-8765: through the volume's own IOCTLs (windows_disk), not Get-Partition/Set-Partition/Get-Volume,
   which need the smphost service. */
bool DDFlashLCD::BringDataPartitionOnline(int disk)
{
	constexpr int MAX_ATTEMPTS = 5;
	constexpr auto RETRY_WAIT = std::chrono::milliseconds(500);
	const auto serial = _drive->GetSerialNumber();

	std::string result;
	for (int attempt = 1; attempt <= MAX_ATTEMPTS; ++attempt) {
		const auto volume = windows_disk::PartitionVolume(disk, 1);
		if (!volume) {
			result = "nopartition";
		} else {
			result.clear();
			if (volume->offline) {
				const DWORD error = windows_disk::BringOnline(volume->name);
				result += error == 0 ? "online;" : simple_format("online failed (Windows error %: %);", std::to_string(error),
						Utils::GetErrorMessage(error));
			}
			const auto now = windows_disk::Refresh(*volume);
			const std::wstring fileSystem = now ? now->fileSystem : std::wstring();
			result += "fs=" + (fileSystem.empty() ? std::string("none") : Utils::ToString(fileSystem));
		}

		/* Must be NTFS specifically. An unmounted volume still enumerates, with no file system -- exactly the state this
		   function exists to get out of. p1 is always NTFS here: it is MBR type 0x7, as the layout log above records. */
		if (result.find("fs=NTFS") != std::string::npos) {
			logWrite(LogLevel::info, 0, simple_format(
					"[DDFlashLCD][%] data partition ready for the resize: % (attempt % of %)",
					serial, result, std::to_string(attempt), std::to_string(MAX_ATTEMPTS)), {});
			return true;
		}
		if (attempt < MAX_ATTEMPTS) {
			std::this_thread::sleep_for(RETRY_WAIT);
		}
	}

	logWrite(LogLevel::error, 0, simple_format(
			"[DDFlashLCD][%] data partition has no mounted filesystem after % attempts: % "
			"-- attempting the resize anyway",
			serial, std::to_string(MAX_ATTEMPTS), result), {});
	return false;
}

/* FD-8765: grows partition 1 and its NTFS file system to _ntfs_extend_to_size, through the disk and volume IOCTLs
   (windows_disk::GrowPartitionAndFileSystem): what Resize-Partition did, without the smphost service it needs. On a PC
   with smphost disabled Resize-Partition answered "No matching MSFT_Partition objects found" and every drive creation
   failed here. */
bool DDFlashLCD::ResizeFirstPartition()
{
	auto serial = _drive->GetSerialNumber();
	/* FD-8810: the name WriteImageToPhysical last found by serial; Windows can renumber the disk during the flash. */
	const std::string physicalName = CurrentPhysicalName();
	const int disk = USBUtils::get_physical_drive_number_fast(physicalName);

	/* Everything below is diagnostics for the caller's failure path, and must not disturb GetLastError(): the retry
	   path ends in ThrowError(GetLastError(), errorMsg), so a last-error set here would be formatted into the message
	   the user sees. Save it now, restore it before returning. */
	const DWORD preservedError = ::GetLastError();

	if (disk < 0) {
		logWrite(LogLevel::error, 0, simple_format("[DDFlashLCD][%] no disk number in %, the data partition cannot be resized",
				serial, physicalName), {});
		::SetLastError(preservedError);
		return false;
	}

	/* FD-7695: the resize extends the filesystem, so bring the volume online first: offline, Windows does not mount it. */
	BringDataPartitionOnline(disk);

	const int64_t targetSizeBytes = _ntfs_extend_to_size * 512LL;
	logWrite(LogLevel::info, 0, simple_format("[DDFlashLCD][%] resizing partition 1 of disk % to % bytes",
			serial, std::to_string(disk), std::to_string(targetSizeBytes)), {});

	const auto grown = windows_disk::GrowPartitionAndFileSystem(_physical_drive_handle, disk, 1, targetSizeBytes);
	const bool ran = grown.error == 0;
	if (ran) {
		logWrite(LogLevel::info, 0, simple_format("[DDFlashLCD][%] data partition resized: partition % bytes, NTFS % bytes",
				serial, std::to_string(grown.partitionBytes), std::to_string(grown.fileSystemBytes)), {});
	} else {
		logWrite(LogLevel::error, 0, simple_format(
				"[DDFlashLCD][%] data partition resize failed: could not % (Windows error %: %); partition % bytes, NTFS % bytes",
				serial, grown.step, std::to_string(grown.error), Utils::GetErrorMessage(grown.error),
				std::to_string(grown.partitionBytes), std::to_string(grown.fileSystemBytes)), {});
	}

	::SetLastError(preservedError);
	return ran;
}
