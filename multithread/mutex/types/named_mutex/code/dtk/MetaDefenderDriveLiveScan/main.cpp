#include <windows.h>
#include <winioctl.h>
#include <bcrypt.h>
#include <iostream>
#include <filesystem>
#include <string>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <array>
#include <cstddef>
#include <optional>
#include <vector>
#include "mddrive/metadefenderdrive.h"
#include "authenticode.h"
#include "comm_record.h"
#include "drive_root.h"
#include "ignition_runner.h"
#include "launcher_log.h"
#include "named_mutex_lock.h"
#include "splash.h"
#include "ui_watch.h"

// LiveScan is deployed under the drive's tools\CTR\ where libcrypto DLLs are
// not shipped, so we can't reuse the OpenSSL-based CalculateMd5 that DTK
// uses. bcrypt.dll is part of Windows itself (since Vista) and needs no
// redistributable.
#pragma comment(lib, "bcrypt.lib")

// version.dll is part of Windows too, and is what lets the log report the
// build that is actually running -- see LauncherVersion below.
#pragma comment(lib, "version.lib")

#ifndef BCRYPT_SUCCESS
#define BCRYPT_SUCCESS(status) (((NTSTATUS)(status)) >= 0)
#endif

namespace fs = std::filesystem;

namespace {

// FD-7263 (v2 under FD-7252): publish the InSession state into the same
// `boot/md-drive.ctl` cluster DTK writes on the drive's 2nd (FAT)
// partition -- see comm_record.h for the format. BootMode is a single
// sequential value now; LiveScan simply publishes InSession and the
// previous producer's state is replaced. The shared named mutex
// `OpswatDtkStatusFile` still serializes the 4096-byte write against
// DTK, but there is no field-level ownership to preserve via RMW.
//
// LiveScan only ever publishes InSession -- there is no clear-on-exit
// path. If the process exits (cleanly, on error, or force-killed) the
// cluster retains InSession until the next producer publishes.
constexpr wchar_t kStatusRelativePath[] = L"boot\\md-drive.ctl";
constexpr wchar_t kStatusMutexName[]    = L"OpswatDtkStatusFile";
constexpr DWORD   kMutexTimeoutMs       = 3000;

bool CalculateMd5(const std::uint8_t* input, std::size_t input_size,
                  std::array<std::uint8_t, comm::kMd5Size>& digest) {
	BCRYPT_ALG_HANDLE alg = nullptr;
	if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(
	        &alg, BCRYPT_MD5_ALGORITHM, nullptr, 0))) {
		return false;
	}
	BCRYPT_HASH_HANDLE hash = nullptr;
	if (!BCRYPT_SUCCESS(BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0))) {
		BCryptCloseAlgorithmProvider(alg, 0);
		return false;
	}
	const bool ok =
	    BCRYPT_SUCCESS(BCryptHashData(hash,
	                                  const_cast<PUCHAR>(input),
	                                  static_cast<ULONG>(input_size), 0))
	    && BCRYPT_SUCCESS(BCryptFinishHash(hash,
	                                       digest.data(),
	                                       static_cast<ULONG>(digest.size()), 0));
	BCryptDestroyHash(hash);
	BCryptCloseAlgorithmProvider(alg, 0);
	return ok;
}

bool ReadStatusCluster(const fs::path &file_path, comm::CommunicationCluster &out) {
	std::error_code ec;
	if (!fs::exists(file_path, ec)) return false;
	HANDLE h = CreateFileW(file_path.wstring().c_str(), GENERIC_READ,
	                       FILE_SHARE_READ, nullptr, OPEN_EXISTING,
	                       FILE_ATTRIBUTE_NORMAL, nullptr);
	if (h == INVALID_HANDLE_VALUE) return false;
	auto *buf = reinterpret_cast<std::uint8_t*>(&out);
	DWORD remaining = comm::kClusterSize;
	while (remaining > 0) {
		DWORD n = 0;
		if (!ReadFile(h, buf, remaining, &n, nullptr) || n == 0) {
			CloseHandle(h);
			return false;
		}
		buf += n;
		remaining -= n;
	}
	CloseHandle(h);
	return comm::ValidateCluster(out, CalculateMd5)
	       == comm::ValidationResult::Valid;
}

bool WriteStatusCluster(const fs::path &file_path, const comm::CommunicationCluster &cluster) {
	// Publish via "write-fresh-temp, then MoveFileEx with WRITE_THROUGH".
	// See Utils::WriteCommCluster in NewMetaDefender-Drive-Creator/utils.cpp
	// for the full rationale -- the two writers must stay in lock-step so
	// SMC's on-disk view is consistent no matter which of DTK or LiveScan
	// published last. The whole path is non-privileged, so LiveScan (runs
	// as invoker) uses the same technique DTK does.
	const fs::path tmp_path = fs::path(file_path).concat(L".tmp");
	std::error_code ec;
	if (fs::exists(tmp_path, ec)) {
		SetFileAttributesW(tmp_path.wstring().c_str(), FILE_ATTRIBUTE_NORMAL);
	}

	HANDLE h = CreateFileW(tmp_path.wstring().c_str(), GENERIC_WRITE, 0, nullptr,
	                       CREATE_ALWAYS,
	                       FILE_ATTRIBUTE_NORMAL
	                           | FILE_FLAG_WRITE_THROUGH
	                           | FILE_FLAG_NO_BUFFERING,
	                       nullptr);
	if (h == INVALID_HANDLE_VALUE) return false;

	void *aligned_buf = VirtualAlloc(nullptr, comm::kClusterSize,
	                                 MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
	if (aligned_buf == nullptr) {
		CloseHandle(h);
		DeleteFileW(tmp_path.wstring().c_str());
		return false;
	}
	std::memcpy(aligned_buf, &cluster, comm::kClusterSize);

	DWORD written = 0;
	bool ok = (WriteFile(h, aligned_buf, comm::kClusterSize, &written, nullptr) != 0)
	       && (written == comm::kClusterSize);
	if (ok) ok = (FlushFileBuffers(h) != 0);
	CloseHandle(h);
	VirtualFree(aligned_buf, 0, MEM_RELEASE);
	if (!ok) {
		DeleteFileW(tmp_path.wstring().c_str());
		return false;
	}

	if (fs::exists(file_path, ec)) {
		SetFileAttributesW(file_path.wstring().c_str(), FILE_ATTRIBUTE_NORMAL);
	}
	if (!MoveFileExW(tmp_path.wstring().c_str(),
	                 file_path.wstring().c_str(),
	                 MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
		DeleteFileW(tmp_path.wstring().c_str());
		return false;
	}
	const DWORD attrs = GetFileAttributesW(file_path.wstring().c_str());
	if (attrs != INVALID_FILE_ATTRIBUTES) {
		SetFileAttributesW(file_path.wstring().c_str(), attrs | FILE_ATTRIBUTE_HIDDEN);
	}
	return true;
}

// Query the storage device backing `drive_root` and return true iff its
// vendor+product identifier starts with "MD Drive". Uses
// IOCTL_STORAGE_QUERY_PROPERTY so no libraries beyond kernel32 are needed;
// deliberately no file-existence probe (LiveScan can be invoked on a drive
// that has not been touched yet by DTK, so md-drive.ctl may be absent).
bool IsSmartTouch(const std::wstring &drive_root) {
	if (drive_root.empty() || drive_root.size() < 2) return false;
	// "F:\\" -> "\\\\.\\F:"
	const std::wstring volume_path = L"\\\\.\\" + drive_root.substr(0, 2);
	HANDLE h = CreateFileW(volume_path.c_str(), 0,
	                       FILE_SHARE_READ | FILE_SHARE_WRITE,
	                       nullptr, OPEN_EXISTING, 0, nullptr);
	if (h == INVALID_HANDLE_VALUE) return false;

	STORAGE_PROPERTY_QUERY query{};
	query.PropertyId = StorageDeviceProperty;
	query.QueryType  = PropertyStandardQuery;

	STORAGE_DESCRIPTOR_HEADER hdr{};
	DWORD bytes = 0;
	if (!DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY,
	                     &query, sizeof(query),
	                     &hdr, sizeof(hdr), &bytes, nullptr) ||
	    hdr.Size < sizeof(STORAGE_DEVICE_DESCRIPTOR)) {
		CloseHandle(h);
		return false;
	}
	std::vector<char> buf(hdr.Size);
	if (!DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY,
	                     &query, sizeof(query),
	                     buf.data(), hdr.Size, &bytes, nullptr)) {
		CloseHandle(h);
		return false;
	}
	CloseHandle(h);

	const auto *desc = reinterpret_cast<STORAGE_DEVICE_DESCRIPTOR*>(buf.data());

	// Safely read a null-terminated ASCII field at a byte offset within
	// the descriptor buffer (empty if offset is 0 or out of range).
	auto read_field = [&](ULONG offset) -> std::string {
		if (offset == 0 || offset >= hdr.Size) return {};
		const char *p = buf.data() + offset;
		while (*p == ' ') ++p;
		std::string s;
		for (int i = 0; p[i] && (p + i) < buf.data() + hdr.Size && i < 128; ++i) {
			s += p[i];
		}
		return s;
	};

	// The vendor+product concatenation is what Windows exposes as
	// Win32_DiskDrive.Model. Match "MD Drive" as a substring anywhere in
	// that composite so we tolerate whichever field the USB device
	// populates (some report it under VendorId, others under ProductId).
	const std::string composite = read_field(desc->VendorIdOffset) + " " +
	                              read_field(desc->ProductIdOffset);
	return composite.find("MD Drive") != std::string::npos;
}

// Return the physical disk number backing `path`, or -1 if it can't be
// resolved. `path` is either a drive-letter root ("F:\\") in CreateFile
// form ("\\.\F:") or a volume GUID path without trailing backslash
// ("\\?\Volume{...}").
int GetDiskNumberOfPath(const std::wstring &path) {
	if (path.empty()) return -1;
	HANDLE h = CreateFileW(path.c_str(), 0,
	                       FILE_SHARE_READ | FILE_SHARE_WRITE,
	                       nullptr, OPEN_EXISTING, 0, nullptr);
	if (h == INVALID_HANDLE_VALUE) return -1;
	VOLUME_DISK_EXTENTS vde{};
	DWORD bytes = 0;
	const bool ok = DeviceIoControl(h, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS,
	                                nullptr, 0, &vde, sizeof(vde), &bytes, nullptr) != 0
	                && vde.NumberOfDiskExtents > 0;
	CloseHandle(h);
	return ok ? static_cast<int>(vde.Extents[0].DiskNumber) : -1;
}

// LiveScan's exe path resolves to whichever partition it's deployed on.
// The status marker lives on the FAT sibling partition of the same
// physical disk, which the toolkit intentionally leaves unmounted --
// enumerate volumes (not just lettered drives) and return the FAT
// volume's `\\?\Volume{GUID}\` path. Empty string if none found.
std::wstring FindBootPartitionRoot(const std::wstring &drive_root) {
	// Convert the drive-letter root ("F:\\") to the CreateFile form
	// ("\\.\F:") required by IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS.
	std::wstring self_open;
	if (drive_root.size() >= 2 && drive_root[1] == L':') {
		self_open = L"\\\\.\\" + drive_root.substr(0, 2);
	} else {
		self_open = drive_root;
	}
	const int disk_number = GetDiskNumberOfPath(self_open);
	if (disk_number < 0) return {};

	wchar_t volume[MAX_PATH];
	HANDLE it = FindFirstVolumeW(volume, ARRAYSIZE(volume));
	if (it == INVALID_HANDLE_VALUE) return {};
	std::wstring result;
	do {
		const size_t len = std::wcslen(volume);
		if (len == 0 || volume[len - 1] != L'\\') continue;
		const std::wstring guid_open(volume, len - 1); // drop trailing '\'

		wchar_t fs_name[16] = {};
		if (!GetVolumeInformationW(volume, nullptr, 0, nullptr, nullptr,
		                           nullptr, fs_name, ARRAYSIZE(fs_name))) {
			continue;
		}
		if (std::wcscmp(fs_name, L"FAT32") != 0 &&
		    std::wcscmp(fs_name, L"FAT")   != 0) continue;
		if (GetDiskNumberOfPath(guid_open) != disk_number) continue;

		result.assign(volume, volume + len);
		break;
	} while (FindNextVolumeW(it, volume, ARRAYSIZE(volume)));
	FindVolumeClose(it);
	return result;
}

// Publish InSession (set=true) or None (set=false) into the cluster.
// BootMode is a single sequential value now, so this simply overwrites
// whatever the previous producer wrote -- there is no bit-level ownership
// to preserve. `drive_root` is any mounted partition on the target USB
// (typically LiveScan's own exe location); the FAT sibling is resolved
// from it here.
// Every exit here is silent by design (the marker is best-effort and must
// never hold up a scan), which also meant a drive that stayed "idle" in SMC
// gave no clue which of the half-dozen conditions below turned it away. Each
// one now says so in launcher.log; the work itself is unchanged.
void UpdateInSessionBit(const std::wstring &drive_root, bool set) {
	if (drive_root.empty()) {
		launcher_log::Warn(L"InSession marker: skipped, no drive root");
		return;
	}
	if (!IsSmartTouch(drive_root)) {
		launcher_log::Info(launcher_log::Format(
		    L"InSession marker: skipped, '%s' is not an MD Drive", drive_root.c_str()));
		return;
	}
	const std::wstring boot_root = FindBootPartitionRoot(drive_root);
	if (boot_root.empty()) {
		launcher_log::Warn(L"InSession marker: skipped, no FAT boot partition on this disk");
		return;
	}

	const fs::path file_path = fs::path(boot_root) / kStatusRelativePath;
	// Refresh-only: never create the marker from LiveScan. If DTK/initrd
	// haven't published a cluster yet there is no prior state to preserve,
	// and creating one ourselves would misrepresent the drive state.
	std::error_code ec;
	if (!fs::exists(file_path, ec)) {
		launcher_log::Info(launcher_log::Format(
		    L"InSession marker: skipped, '%s' does not exist yet", file_path.wstring().c_str()));
		return;
	}

	NamedMutexLock lock(kStatusMutexName, kMutexTimeoutMs);
	if (!lock.acquired()) {
		launcher_log::Warn(launcher_log::Format(
		    L"InSession marker: skipped, '%s' not acquired within %lu ms",
		    kStatusMutexName, kMutexTimeoutMs));
		return;
	}
	try {
		comm::CommunicationCluster current{};
		const bool current_valid = ReadStatusCluster(file_path, current);
		const comm::BootMode new_mode =
		    set ? comm::BootMode::InSession : comm::BootMode::None;

		if (current_valid && current.active_entity == new_mode) {
			launcher_log::Info(L"InSession marker: already published, nothing to do");
			return;
		}

		const std::uint64_t new_sequence = current_valid ? current.sequence + 1 : 1;
		comm::CommunicationCluster next{};
		if (!comm::InitializeCluster(next, comm::HostType::Windows, new_mode,
		                             new_sequence, CalculateMd5)) {
			launcher_log::Error(L"InSession marker: failed to build the cluster");
			return;
		}
		if (WriteStatusCluster(file_path, next)) {
			launcher_log::Info(launcher_log::Format(
			    L"InSession marker: published (sequence %llu)",
			    static_cast<unsigned long long>(new_sequence)));
		} else {
			launcher_log::Error(launcher_log::Format(
			    L"InSession marker: write to '%s' failed", file_path.wstring().c_str()));
		}
	} catch (...) {
		// best-effort -- swallow every error
		launcher_log::Error(L"InSession marker: unexpected exception, ignored");
	}
}

// The version stamped into this exe's VERSIONINFO resource, read back at
// runtime instead of baked in from Version.h. The VERSION_LIVESCAN_* macros
// reach the resource compiler only (see the project's ResourceCompile
// settings), so a compile-time constant here would always say 1.0.0.0 and
// quietly mislead whoever is matching a log line against a build.
std::wstring LauncherVersion(const std::wstring &module_path) {
	if (module_path.empty()) return L"unknown";
	DWORD ignored = 0;
	const DWORD size = GetFileVersionInfoSizeW(module_path.c_str(), &ignored);
	if (size == 0) return L"unknown";
	std::vector<std::uint8_t> buffer(size);
	if (!GetFileVersionInfoW(module_path.c_str(), 0, size, buffer.data())) return L"unknown";

	VS_FIXEDFILEINFO *info = nullptr;
	UINT info_size = 0;
	if (!VerQueryValueW(buffer.data(), L"\\", reinterpret_cast<LPVOID *>(&info), &info_size)
	    || info == nullptr || info_size == 0) {
		return L"unknown";
	}
	wchar_t text[64]{};
	_snwprintf_s(text, ARRAYSIZE(text), _TRUNCATE, L"%u.%u.%u.%u",
	             HIWORD(info->dwFileVersionMS), LOWORD(info->dwFileVersionMS),
	             HIWORD(info->dwFileVersionLS), LOWORD(info->dwFileVersionLS));
	return text;
}

// FD-8431 (CWE-427): this exe runs from the drive root, which any Windows host the drive is plugged
// into can write to, and nothing it loads lives there -- yet the drive root is the first place
// Windows looks for a DLL by name (a planted VERSION.dll or dwmapi.dll would run in here). Load DLLs
// from System32 only, never from the drive or the current directory. /DEPENDENTLOADFLAG does the
// same for the DLLs this exe imports. Looked up rather than imported: Windows 7 without KB2533623
// has no SetDefaultDllDirectories, and an import would keep the launcher from starting there.
void RestrictDllSearchToSystem32() {
	using SetDefaultDllDirectoriesFn = BOOL(WINAPI *)(DWORD);
	const auto setDefaultDllDirectories = reinterpret_cast<SetDefaultDllDirectoriesFn>(
	    GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "SetDefaultDllDirectories"));
	if (setDefaultDllDirectories != nullptr) setDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
	SetDllDirectoryW(L"");
}

// FD-8431 (R1): a UNC or long path as well as a drive letter; see drive_root::Of.
std::wstring DetectDriveRoot() {
	std::wstring path(32768, L'\0');
	const DWORD n = GetModuleFileNameW(nullptr, &path[0], static_cast<DWORD>(path.size()));
	if (n == 0 || n >= path.size()) return {};
	path.resize(n);
	return drive_root::Of(path);
}

// FD-7306: how long the launcher splash may stay up without the In-Session
// UI (or anything else from tools\CTR) appearing. Generous on purpose --
// MDE's bootstrap validates the license and starts a Qt app from a USB
// stick -- but finite, so a hung child can never leave a full-screen
// topmost window behind.
constexpr DWORD kSplashMaxMs = 30000;
constexpr DWORD kSplashPollMs = 100;
// The UI must be seen on this many consecutive polls before we drop the
// splash, so a Qt window that is mapped but has not presented its first
// frame yet does not flash through.
constexpr int kSplashConfirmPolls = 2;

// Why the splash stopped waiting. Recorded in launcher.log: a UI that showed
// up promptly, a launch that died on us and a 30-second timeout all end with
// the splash gone, and from a screen recording alone they look identical.
enum class SplashHandover {
	UiVisible,   // MDE's window is on screen -- the normal path
	LaunchGone,  // bootstrap exited and nothing from tools\CTR is left
	Timeout,     // kSplashMaxMs elapsed with no UI
};

const wchar_t *HandoverName(SplashHandover reason) {
	switch (reason) {
	case SplashHandover::LaunchGone:
		return L"the launched tree exited without showing a window";
	case SplashHandover::Timeout:
		return L"timed out waiting for the UI";
	case SplashHandover::UiVisible:
	default:
		return L"the UI is on screen";
	}
}

// Block until the launched UI is visible, the whole launched tree is gone,
// or kSplashMaxMs elapses. `child` is the MetaDefenderDrive.exe we spawned;
// `ctrDir` its directory, used to recognise OPSWATClientUI.exe even if it
// is not (or no longer) a descendant of `child`.
SplashHandover WaitForLaunchedUi(const PROCESS_INFORMATION &child, const std::wstring &ctrDir) {
	const ULONGLONG deadline = GetTickCount64() + kSplashMaxMs;
	bool childAlive = true;
	int seen = 0;

	for (;;) {
		if (childAlive) {
			if (WaitForSingleObject(child.hProcess, kSplashPollMs) == WAIT_OBJECT_0) {
				childAlive = false;
			}
		} else {
			Sleep(kSplashPollMs);
		}

		if (ui_watch::LaunchedUiVisible(child.dwProcessId, ctrDir)) {
			if (++seen >= kSplashConfirmPolls) return SplashHandover::UiVisible;
		} else {
			seen = 0;
		}

		// Bootstrap gone and nothing from tools\CTR running: whatever it had
		// to say (license error box etc.) has already been dismissed by the
		// user, or it failed silently. Nothing left to cover for.
		if (!childAlive && !ui_watch::AnyProcessFrom(ctrDir)) return SplashHandover::LaunchGone;

		if (GetTickCount64() >= deadline) return SplashHandover::Timeout;
	}
}

}  // namespace

int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance, LPSTR lpCmdLine, int nCmdShow) {
	// FD-8431: before anything can load a DLL by name.
	RestrictDllSearchToSystem32();

	// FD-7306: must run before this process creates any window or reads any
	// DPI, so the splash is laid out in the same coordinate space as MDE's UI.
	SplashWindow::PrepareProcess();

	const ULONGLONG startedAt = GetTickCount64();

	// Resolved once and reused: the module path is the only location this
	// process can trust, since SetCurrentDirectory below moves the current
	// directory to tools\CTR.
	std::wstring launcherPath;
	{
		wchar_t buffer[MAX_PATH * 2];
		const DWORD n = GetModuleFileNameW(nullptr, buffer, ARRAYSIZE(buffer));
		if (n > 0 && n < ARRAYSIZE(buffer)) launcherPath.assign(buffer, n);
	}

	// Capture the drive root before SetCurrentDirectory changes cwd out from
	// under us -- GetModuleFileName is unaffected but a later fallback would be.
	const std::wstring driveRoot = DetectDriveRoot();

	launcher_log::Info(launcher_log::Format(
	    L"=== In-Session launcher %s starting ===", LauncherVersion(launcherPath).c_str()));
	launcher_log::Info(launcher_log::Format(
	    L"exe '%s', drive root '%s'",
	    launcherPath.empty() ? L"<unknown>" : launcherPath.c_str(),
	    driveRoot.empty() ? L"<unknown>" : driveRoot.c_str()));

	// FD-8431: tools\CTR of THIS drive -- a relative path followed whatever current directory the
	// launcher was started with, and the In-Session exe below is started from it. Every drive the
	// launcher runs from, by letter or by UNC path, has a root; none means its own path is unreadable.
	if (driveRoot.empty()) {
		launcher_log::Error(L"drive root unknown -- nothing to launch, giving up");
		return 1;
	}

	// FD-8135: before the launcher mutex, so whichever launch holds this lock is the one that finds
	// itself the cold start; any other launch waits here until it has applied the ignition file.
	IgnitionRunner ignition(driveRoot);

	// FD-7306: the splash only makes sense for a cold start. If another
	// launcher instance is already bringing a session up, or an In-Session
	// for this drive is already running (MDE's bootstrap or UI alive under
	// tools\CTR), skip the splash but otherwise behave exactly as before --
	// MDE's bootstrap decides what a repeat launch does (e.g. raise the
	// existing window). The mutex handle is held for the life of the
	// process; the OS releases it.
	// Scoped per drive (its letter, or its UNC root) so a second stick gets its own splash.
	const std::wstring mutexName = L"Local\\MetaDefenderDriveInSessionLauncher." + drive_root::Key(driveRoot);
	SetLastError(ERROR_SUCCESS);
	HANDLE launcherMutex = CreateMutexW(nullptr, FALSE, mutexName.c_str());
	bool showSplash = !(launcherMutex && GetLastError() == ERROR_ALREADY_EXISTS);
	if (!showSplash) {
		launcher_log::Info(launcher_log::Format(
		    L"splash suppressed: another launcher already holds '%s'", mutexName.c_str()));
	}

	if (!SetCurrentDirectoryW((driveRoot + L"tools\\CTR").c_str())) {
		launcher_log::Error(launcher_log::Format(
		    L"cannot enter 'tools\\CTR' (error %lu) -- nothing to launch, giving up",
		    GetLastError()));
		return 1;
	}

	std::wstring ctrDir;
	{
		wchar_t cwd[MAX_PATH * 2];
		const DWORD n = GetCurrentDirectoryW(static_cast<DWORD>(sizeof(cwd) / sizeof(cwd[0])), cwd);
		if (n > 0 && n < sizeof(cwd) / sizeof(cwd[0])) ctrDir.assign(cwd, n);
	}
	if (ctrDir.empty()) {
		launcher_log::Warn(L"could not read back the CTR directory; "
		                   L"the splash hand-over will only match descendants");
	}

	// FD-7935: the gate that decides a repeat launch. It is the one most
	// likely to be wrong in a "no splash" report, so it says what it found.
	if (showSplash && !ctrDir.empty()) {
		std::wstring matched;
		if (ui_watch::InSessionRunning(ctrDir, &matched)) {
			showSplash = false;
			launcher_log::Info(launcher_log::Format(
			    L"splash suppressed: an In-Session is already running (%s)", matched.c_str()));
		}
	}

	// FD-7306: splash first, before anything that can take time (the
	// InSession marker publish below waits on a cross-process mutex and does
	// write-through I/O to the stick; then MDE's bootstrap and Qt start-up).
	// Failure to show it is not fatal -- we simply behave as before.
	SplashWindow splash;
	if (showSplash) {
		if (splash.Show()) {
			launcher_log::Info(L"splash shown");
		} else {
			launcher_log::Error(L"splash failed to appear; launching without it");
		}
	}

	try {
		MetadefenderDriveShared::MDDSpaceWarningLevel level = MetadefenderDriveShared::ShouldWarnDriveCleaning(driveRoot);
		if (level != MetadefenderDriveShared::MDDSpaceWarningLevel::Normal) {
			// Owned by the splash so the prompt sits above it, not behind it.
			// Logged either side of the wait: it blocks the launch until the
			// user answers, so a long gap here is the prompt, not a hang.
			launcher_log::Warn(launcher_log::Format(
			    L"low disk space on '%s' (level %u) -- prompting, launch is blocked "
			    L"until the user answers",
			    driveRoot.c_str(), static_cast<unsigned>(level)));
			MessageBox(splash.Handle(),
					(L"You are running out of disk space on Metadefender Drive (" + driveRoot + L").").c_str(),
					L"Low Disk Space",
					MB_OK | MB_ICONWARNING);
			launcher_log::Info(L"low disk space prompt dismissed");
		}
	} catch (const std::exception &e) {
		launcher_log::Error(launcher_log::Format(
		    L"disk space check failed: %hs -- continuing", e.what()));
	}

	// FD-8135: only the cold start applies the drive's ignition file and syncs its In-Session settings.
	if (showSplash) ignition.Run(splash);
	ignition.FinishApply();

	// FD-8431: by full path on this drive, not a name resolved against the current directory. The
	// child keeps the command line it always had: just the exe name.
	const std::wstring exePath = driveRoot + L"tools\\CTR\\MetaDefenderDrive.exe";
	std::wstring commandLine = L"MetaDefenderDrive.exe";

	// FD-8431 (F5): its signature is checked and logged, but it is started either way: a host that
	// cannot verify the signature (Windows 7 without SHA-2 support, no DigiCert root offline) would
	// otherwise get no In-Session at all. The file checked stays open, write and delete denied, until
	// it has been started -- so the log speaks of the file that ran -- then released, so MDE can update it.
	std::optional<authenticode::PinnedFile> pinnedExe(std::in_place, exePath);
	{
		std::wstring reason;
		if (authenticode::IsSignedByOpswat(exePath, *pinnedExe, reason)) {
			launcher_log::Info(L"MetaDefenderDrive.exe: signed by OPSWAT");
		} else {
			launcher_log::Error(launcher_log::Format(
			    L"MetaDefenderDrive.exe not trusted (%s) -- started anyway", reason.c_str()));
		}
	}

	// FD-7263: SMC sees "in-session scan running" the moment the marker flips.
	// Written before launching the client UI so any brief startup delay in the
	// UI doesn't leave the drive looking idle. BootMode is a single-value
	// enum now, so this publish overwrites whatever DTK / initrd last wrote;
	// the next producer's publish will overwrite InSession in turn.
	UpdateInSessionBit(driveRoot, /*set=*/true);

	STARTUPINFOW si = { sizeof(si) };
	PROCESS_INFORMATION pi;
	ZeroMemory(&si, sizeof(si));
	ZeroMemory(&pi, sizeof(pi));
	si.cb = sizeof(si);

	si.dwFlags = STARTF_USESHOWWINDOW;
	si.wShowWindow = SW_HIDE;
	const DWORD creationFlags = CREATE_NO_WINDOW;

	BOOL result = CreateProcessW(
			exePath.c_str(), // Application name (full path)
			&commandLine[0], // Command line, as the child always saw it (CreateProcessW may write to it)
			NULL, // Process handle not inheritable
			NULL, // Thread handle not inheritable
			FALSE, // Set handle inheritance to FALSE
			creationFlags, // No creation flags
			NULL, // Use parent's environment block
			NULL, // Use parent's starting directory
			&si, // Pointer to STARTUPINFO structure
			&pi // Pointer to PROCESS_INFORMATION structure
	);
	pinnedExe.reset();

	if (!result) {
		launcher_log::Error(launcher_log::Format(
		    L"failed to start '%s' in '%s' (error %lu)",
		    exePath.c_str(), ctrDir.c_str(), GetLastError()));
		splash.Dismiss();
		return 1;
	}

	launcher_log::Info(launcher_log::Format(
	    L"launched '%s' (pid %lu)", exePath.c_str(), pi.dwProcessId));

	// FD-7306: keep the splash up until MDE's UI is actually on screen, then
	// hand over. See WaitForLaunchedUi for the exit conditions.
	AllowSetForegroundWindow(pi.dwProcessId);
	if (splash.Handle()) {
		const ULONGLONG waitStarted = GetTickCount64();
		const SplashHandover reason = WaitForLaunchedUi(pi, ctrDir);
		launcher_log::Info(launcher_log::Format(
		    L"splash dismissed after %llu ms: %s",
		    GetTickCount64() - waitStarted, HandoverName(reason)));
		splash.Dismiss();
	}

	// Block until MetaDefenderDrive.exe exits, then let LiveScan exit too.
	// The InSession bit stays set on the cluster; SMC learns the scan is
	// over from the next producer's cluster write, not from an explicit
	// clear here.
	//
	// Logged on both sides on purpose: this launcher holds the
	// single-instance mutex for as long as it waits here, so a bootstrap that
	// never exits keeps suppressing the splash for every later run on this
	// machine. A "waiting" line with no "exited" line after it is the
	// signature of that, and it is otherwise invisible.
	launcher_log::Info(L"waiting for the bootstrap to exit");
	WaitForSingleObject(pi.hProcess, INFINITE);

	DWORD exitCode = 0;
	GetExitCodeProcess(pi.hProcess, &exitCode);
	launcher_log::Info(launcher_log::Format(
	    L"=== bootstrap exited with code %lu; launcher done after %llu ms ===",
	    exitCode, GetTickCount64() - startedAt));

	CloseHandle(pi.hProcess);
	CloseHandle(pi.hThread);

	return 0;
}
