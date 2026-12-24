#include "ignition_runner.h"

#include "../../xplat/3rdparty/json11/json11.hpp"
#include "authenticode.h"
#include "drive_root.h"
#include "ignition_summary.h"
#include "launcher_log.h"
#include "mddrive/metadefenderdrive_c_api.h"
#include "splash.h"

#include <cstdint>
#include <filesystem>
#include <list>
#include <system_error>
#include <vector>

using namespace ignition_summary;

namespace {

constexpr wchar_t kIgnitionRelativePath[] = L"configuration\\mdd_ignition.ini";
constexpr wchar_t kCtrRelativePath[] = L"tools\\CTR\\";
constexpr wchar_t kSharedDll[] = L"MetadefenderDriveShared.dll";

/* FD-8431 (F5): the DLLs MetadefenderDriveShared.dll imports, directly or through libcurl and OpenSSL, that are not
 * KnownDLLs, so Windows takes them from tools\CTR when they are there (LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR); and who
 * has to have signed each. One that is not there is loaded from System32 there and then, or the shared DLL is not. */
struct Dependency {
	const wchar_t *name;
	const wchar_t *signer;
};
constexpr Dependency kSharedDllDependencies[] = {
	{ L"libcurl.dll", authenticode::kOpswat },
	{ L"libcrypto-3.dll", authenticode::kOpswat },
	{ L"libssl-3.dll", authenticode::kOpswat },
	{ L"yaml-cpp.dll", authenticode::kOpswat },
	{ L"z.dll", authenticode::kOpswat },
	{ L"msvcp140.dll", authenticode::kMicrosoft },
	{ L"vcruntime140.dll", authenticode::kMicrosoft },
};

/* Windows DLLs those modules import that are not KnownDLLs either: loaded from System32 first, so the load below finds
 * them already in the process rather than looking in tools\CTR. A drive carries none of them. */
constexpr const wchar_t *kWindowsDlls[] = { L"crypt32.dll", L"iphlpapi.dll", L"wlanapi.dll", L"netapi32.dll", L"bcrypt.dll" };
// Loaded from System32 first too where Windows has it; tools\CTR carries its own for Windows 7 without the UCRT update.
constexpr const wchar_t *kUniversalCrt = L"ucrtbase.dll";

bool Exists(const std::wstring &path) {
	return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

/* A dependency tools\CTR does not have, loaded from System32 now and kept loaded: the shared DLL's load finds it in the
 * process, so a copy written into tools\CTR after the check, when nothing there was pinned, is never the one loaded. */
bool LoadFromSystem32(const wchar_t *dll) {
	if (LoadLibraryExW(dll, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32) != nullptr)
		return true;
	if (GetLastError() != ERROR_INVALID_PARAMETER)
		return false;
	// Windows 7 without KB2533623: by full path; its own dependencies are looked for beside it first.
	wchar_t system32[MAX_PATH];
	const UINT length = GetSystemDirectoryW(system32, MAX_PATH);
	if (length == 0 || length >= MAX_PATH)
		return false;
	return LoadLibraryExW((std::wstring(system32) + L"\\" + dll).c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH) != nullptr;
}

/* The shared DLL and what it brings in from tools\CTR: each one there checked, and pinned in `pinned` until the
 * caller has loaded the shared DLL. `reason` names the file that is not trusted, but for the shared DLL itself. */
bool TrustSharedDll(const std::wstring &ctr, std::list<authenticode::PinnedFile> &pinned, std::wstring &reason) {
	const std::wstring sharedPath = ctr + kSharedDll;
	if (!authenticode::IsSignedByOpswat(sharedPath, pinned.emplace_back(sharedPath), reason))
		return false;
	// Kept loaded, as the shared DLL is.
	for (const wchar_t *dll : kWindowsDlls) {
		if (LoadLibraryExW(dll, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32) == nullptr && Exists(ctr + dll)) {
			reason = launcher_log::Format(L"%s: not in System32, and tools\\CTR has one", dll);
			return false;
		}
	}
	LoadLibraryExW(kUniversalCrt, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
	for (const Dependency &dependency : kSharedDllDependencies) {
		const std::wstring path = ctr + dependency.name;
		const authenticode::PinnedFile &file = pinned.emplace_back(path);
		if (!file.IsOpen() && (file.OpenError() == ERROR_FILE_NOT_FOUND || file.OpenError() == ERROR_PATH_NOT_FOUND)) {
			pinned.pop_back();
			if (!LoadFromSystem32(dependency.name)) {
				reason = launcher_log::Format(L"%s: not in tools\\CTR, nor in System32", dependency.name);
				return false;
			}
			continue;
		}
		std::wstring why;
		if (!authenticode::IsSignedBy(path, file, dependency.signer, why)) {
			reason = std::wstring(dependency.name) + L": " + why;
			return false;
		}
	}
	return true;
}

constexpr char kApplyExport[] = "MDDS_ApplyIgnitionFile";
constexpr char kSyncExport[] = "MDDS_SyncInSessionSettings";
constexpr wchar_t kApplyMutexPrefix[] = L"Local\\MetaDefenderDriveIgnition.";
constexpr uint32_t kResultBufferSize = 64 * 1024; // the outcome is a few hundred bytes
constexpr DWORD kWaitForApplyMs = 10 * 60 * 1000; // bounded, so a hung apply never blocks a launch for good
constexpr wchar_t kSummaryTitle[] = L"MetaDefender Drive setup";

std::wstring ApplyMutexName(const std::wstring &driveRoot) {
	return kApplyMutexPrefix + drive_root::Key(driveRoot);
}

void ShowProgress(const char *step, void *context) {
	static_cast<SplashWindow *>(context)->SetStatusText(Utf8ToWide(step) + L"\x2026");
}

} // namespace

IgnitionRunner::IgnitionRunner(const std::wstring &driveRoot) :
		driveRoot_(driveRoot) {
	if (driveRoot_.empty())
		return;
	applyLock_.emplace(ApplyMutexName(driveRoot_).c_str(), kWaitForApplyMs);
	if (!applyLock_->acquired())
		launcher_log::Warn(L"ignition: gave up waiting for the launch applying the configuration file");
}

IgnitionRunner::~IgnitionRunner() {
	FinishApply();
}

void IgnitionRunner::FinishApply() {
	applyLock_.reset();
}

void IgnitionRunner::Run(SplashWindow &splash) {
	if (driveRoot_.empty())
		return;
	const std::wstring ctr = driveRoot_ + kCtrRelativePath;
	const std::wstring sharedPath = ctr + kSharedDll;
	/* FD-8431: the drive is writable from any host it is plugged into, so its DLL is loaded only when OPSWAT signed it,
	 * and so are the DLLs Windows takes from tools\CTR with it (F5); each is held open from the check to the load so a
	 * file swapped in between cannot slip through. Their dependencies resolve from tools\CTR and System32 only --
	 * LOAD_WITH_ALTERED_SEARCH_PATH also fell back to the current directory and PATH. Without the DLL the launch goes on,
	 * without the configuration file. */
	std::list<authenticode::PinnedFile> pinned;
	std::wstring reason;
	if (!TrustSharedDll(ctr, pinned, reason)) {
#ifdef _DEBUG
		launcher_log::Warn(launcher_log::Format(L"ignition: shared DLL not trusted (%s) -- loaded anyway in a Debug build", reason.c_str()));
#else
		launcher_log::Error(launcher_log::Format(L"ignition: not loading the shared DLL, %s", reason.c_str()));
		return;
#endif
	}
	// Never unloaded: the DLL brings curl and OpenSSL with it.
	shared_ = LoadLibraryExW(sharedPath.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
	if (!shared_ && GetLastError() == ERROR_INVALID_PARAMETER) {
		// Windows 7 without KB2533623 knows no LOAD_LIBRARY_SEARCH flags; the DLL's directory still comes first there.
		shared_ = LoadLibraryExW(sharedPath.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
	}
	if (!shared_) {
		launcher_log::Warn(launcher_log::Format(L"ignition: could not load the shared DLL (error %lu)", GetLastError()));
		return;
	}
	// An enrollment this run has just sent CM the drive's In-Session settings.
	std::wstring summary;
	if (!ApplyFile(splash, summary))
		SyncSettings(splash);
	// Applied: a second launch need not wait for the user to read the box.
	FinishApply();
	if (!summary.empty())
		MessageBoxW(splash.Handle(), summary.c_str(), kSummaryTitle, MB_OK | MB_ICONWARNING);
}

// true when the file enrolled the drive with Central Management; `summary` is what needs the user.
bool IgnitionRunner::ApplyFile(SplashWindow &splash, std::wstring &summary) {
	std::error_code ec;
	if (!std::filesystem::is_regular_file(driveRoot_ + kIgnitionRelativePath, ec))
		return false;
	const auto apply = reinterpret_cast<MDDS_ApplyIgnitionFileFn>(GetProcAddress(shared_, kApplyExport));
	if (!apply) {
		launcher_log::Info(L"ignition: the drive's DLL cannot apply the configuration file");
		return false;
	}

	launcher_log::Info(L"ignition: applying the configuration file");
	std::vector<char> buffer(kResultBufferSize);
	uint32_t size = 0;
	const int ok = apply(driveRoot_.c_str(), &ShowProgress, &splash, buffer.data(), kResultBufferSize, &size);
	splash.SetStatusText(std::wstring());
	std::string error;
	const json11::Json result = ok ? json11::Json::parse(buffer.data(), error) : json11::Json();
	if (!ok || !error.empty()) {
		launcher_log::Error(L"ignition: the configuration file's outcome could not be read");
		return false;
	}
	const bool showBox = IsWorthShowing(result);
	launcher_log::Info(launcher_log::Format(L"ignition: %zu section(s) handled%s; details in MetaDefenderDriveShared.log",
			result["steps"].array_items().size(), showBox ? L", some need attention" : L""));
	if (showBox)
		summary = Summary(result);
	return HasStep(result, "MO", "applied");
}

// No box: the DLL's log says why a sync failed, and In-Session runs on the settings the drive has.
void IgnitionRunner::SyncSettings(SplashWindow &splash) {
	const auto sync = reinterpret_cast<MDDS_SyncInSessionSettingsFn>(GetProcAddress(shared_, kSyncExport));
	if (!sync) {
		launcher_log::Info(L"ignition: the drive's DLL cannot sync the In-Session settings");
		return;
	}
	const int synced = sync(driveRoot_.c_str(), &ShowProgress, &splash);
	splash.SetStatusText(std::wstring());
	launcher_log::Info(synced != 0 ? L"ignition: In-Session settings in step with Central Management"
								   : L"ignition: In-Session settings not synced; details in MetaDefenderDriveShared.log");
}
