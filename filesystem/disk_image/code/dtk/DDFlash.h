#pragma once
#include "IFlashImage.h"

#include <Windows.h>
#include <memory>
#include <atomic>
#include <mutex>
#include <condition_variable>

// For those who want to learn more about this code please read:
// 1. http://technet.microsoft.com/en-us/library/cc739412.aspx
// 2. http://msdn.microsoft.com/en-us/library/windows/desktop/aa364562.aspx
// 3. Rufus repo: https://github.com/pbatard/rufus

class DDFlash : public IFlashImage
{
public:
    enum class State
    {
        Idle = 0,
        Backup,
        Flashing,
        Retrying,
        Restore,
        Finish,
        Failed,
        NoImageFound,
        BackupDataFailed,
        /* FD-7506: some files could not be backed up; flashing is paused until the user
           chooses to continue (losing those files) or cancel (drive left untouched). */
        WaitingBackupConfirm,
        UnenrollRequired
    };

public:
    DDFlash(std::string img_path);
    virtual ~DDFlash();
    bool FormatImage(MDDrivePhysicalDisk* drive) override;
    json11::Json GetStatus() const override;
    bool IsRunning() const override;
    void SetTotalImageBytes(uint64_t bytes);
    void SetBackupDecision(bool proceed) override; /* FD-7506 */

protected:
    virtual void ProcessDiskImage(const std::string& file_path);
    virtual void AdjustPartitionLayout();
    void WriteDiskChunk(const std::string& file_name, uint64_t seek);
    void ThrowError(int error, const std::string& explanatory) const;
    HANDLE _physical_drive_handle;
	std::string _img_path;

private:
    void WriteImageToPhysical();
    HANDLE OpenDrive(std::string path);
    void RunWriter();
    void SendBytes(char* writeBuffer, std::streamsize count);
    void WriteChunk(std::ifstream& file);
    void SetDiskSignature();
    void InitBuffer();
    void SetFilePointer(HANDLE hFile, int64_t offest, DWORD method);
    bool Backup();
    bool CheckDriveLockState(MDDrivePhysicalDisk* drive);
    void UpdateLogicalDiskMountpoint();
    void Restore();
    void RestoreAfterFailure(const std::string& serial);
    bool SetDriveCreationInfoDB();
    void UpdateDriveStatus();
    void Finish();
    std::string State2String() const;
    void SetState(State state);
	void SetFailedReason(const std::string& failed_detail_reason);
	std::string GetFailedReason() const;
    void SetExceptionDetail(const std::string &failed_detail_reason);
    std::string GetExceptionDetail() const;
    bool IsWrittingSuccessful();
    void CloseDriveHandle();
    json11::Json GetUSBInfo() const;
    /** FD-7506: block until SetBackupDecision or timeout/shutdown; true = user chose to
     *  continue flashing without the files that could not be backed up. */
    bool WaitForBackupDecision();

private:
    static constexpr auto BUFFER_SIZE = 10 * size_t(1024) * size_t(1024);
	std::string _failed_detail_reason;
    std::string _exception_detail;
    std::string _lock_state;

public:
#ifndef _DEBUG
    static constexpr auto IMAGE_PATH = R"(.\current\mdd-pkg.dd\)";
    static constexpr auto IMAGE_PATH_NVME = R"(.\current\nvme\mdd-pkg.dd\)";
#else
    static constexpr auto IMAGE_PATH = R"(..\..\..\..\fs\dist\mdd-pkg.dd\)";
#endif // !_DEBUG
    uint64_t _totalBytes = 0;

private:
    std::unique_ptr<char[]> _buffer;
    std::atomic<State> _state;
    std::atomic<uint64_t> _totalWritten;
    bool _image_written = false;
    /* FD-7506: backup-incomplete confirmation */
    enum class BackupDecision { None, Proceed, Cancel };
    std::mutex _backup_decision_mutex;
    std::condition_variable _backup_decision_cv;
    BackupDecision _backup_decision = BackupDecision::None;
};


class DDFlashLCD : public DDFlash
{
public:
	DDFlashLCD(std::string img_path);
    void ProcessDiskImage(const std::string &file_path) override;
    void AdjustPartitionLayout() override;

private:
	int64_t _ntfs_size = 23984128; /* unit sector : (23984128 x 512)/2^30 = 11.4 GB */
    int64_t _extend_size = 0; /* 110233600 = (64 x 2^30) / 512 - 23984128 */
	int64_t GetNtfsSize();
	/* False if Resize-Partition did not run to a successful exit. The caller must treat that as a
	   failed drive creation: p2/p3 are already committed by then, so the drive is left
	   half-partitioned rather than merely unexpanded. */
	bool ResizeFirstPartition();
	/* FD-7695: clear partition 1's offline flag, which is what lets Windows mount the filesystem
	   Resize-Partition then extends. Best effort -- never fails the creation. */
	bool BringDataPartitionOnline(const std::string& diskNumberStr);
protected:
    int64_t _ntfs_extend_to_size = 0; /* (64 x 2^30) / 512 = 134217728 */
    int64_t GetNtfsExtendToSize();
};