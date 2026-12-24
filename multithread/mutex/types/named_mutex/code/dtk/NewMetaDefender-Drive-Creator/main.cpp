#include "precomp.h"
#include "api.h"
#include "USBUtils.h"
#include "MsgServer.h"
#include "utils.h"
#include <debugapi.h>
#include <filesystem>
#include <future>
#include <mutex>
#include <string_view>
#include <random>
#include "ToolkitUpgrade.h"
#include "RegistryData.h"
#include "FlashManager.h"
#include "DllSearch.h"
#include "LaunchModeLogic.h"
#include "HostDiagnostics.h"
#include <curl/curl.h>

namespace fs = std::filesystem;

using namespace global;

std::mutex g_mPhysicalDrives;
json11::Json::array g_physicalDrives;
std::atomic_bool g_should_keep_running(true);

namespace global {
	inline MsgServer &RESTServerI() {
		static MsgServer g_msg_server;
		return g_msg_server;
	}
}

/** Exit code for "another instance owns this machine". Distinct from 0 so a launcher/kiosk wrapper
    can tell "already running" from a clean run. */
constexpr int kExitAlreadyRunning = 3;
/** Exit code for "a DLL the Toolkit delay-loads could not be loaded from where it belongs" (FD-8431). */
constexpr int kExitDllNotLoaded = 4;
/** Exit code for "the Toolkit's own folder could not be made the current directory" (FD-8431). */
constexpr int kExitNoToolkitFolder = 5;
/** Exit code for "the test launch arguments cannot be used" (FD-8540, QA builds only; see LaunchModeLogic.h). */
constexpr int kExitBadLaunchArguments = 6;
/** Exit code for "the port --api-port names is already in use" (FD-8540): automation must not find the backend on
    another port than the one it asked for. */
constexpr int kExitApiPortInUse = 7;

bool NamedMutexExists(const std::string &name) {
	// Holds the mutex this process claimed for its whole lifetime, so a later instance detects it
	// via this same check. Static rather than a bare leaked handle so the ownership is explicit.
	static std::vector<HANDLE> claimed;

	const std::wstring wname = Utils::ToWString(name);
	::SetLastError(ERROR_SUCCESS);
	HANDLE hMutex = ::CreateMutexW(nullptr, FALSE, wname.c_str());
	const DWORD gle = ::GetLastError(); // must be read before any other Win32 call
	if (hMutex == nullptr) {
		// Cannot create or open it: report "not running" rather than blocking startup outright.
		logWrite(LogLevel::error, 0, simple_format("CreateMutex(%) failed, error: %", name, gle), {});
		return false;
	}
	if (gle == ERROR_ALREADY_EXISTS) {
		CloseHandle(hMutex);
		return true;
	}
	claimed.push_back(hMutex);
	return false;
}

/** True while another process still holds the single-instance mutex. */
bool HandleAlreadyRunning()
{
    // Holds the mutex for this process's lifetime once acquired. Also makes the function
    // idempotent: CreateMutex on a name *we* already hold reports ERROR_ALREADY_EXISTS, so a
    // second call would otherwise mistake our own handle for another instance.
    static HANDLE hIsRunningMutex = nullptr;
    if (hIsRunningMutex != nullptr)
        return false;

    SECURITY_DESCRIPTOR sd = { 0 };
    InitializeSecurityDescriptor(&sd, SECURITY_DESCRIPTOR_REVISION);
    SetSecurityDescriptorDacl(&sd, TRUE, 0, FALSE);

    SECURITY_ATTRIBUTES sa = { 0 };
    sa.nLength = sizeof(SECURITY_ATTRIBUTES);
    sa.lpSecurityDescriptor = &sd;

    std::wstring sAppIpc = L"Global\\MetaDefenderClient";
    std::wstring sAppRunning = sAppIpc + L"Running";

    ::SetLastError(ERROR_SUCCESS);
    HANDLE hMutex = ::CreateMutex(&sa, FALSE, sAppRunning.c_str());
    const DWORD gle = ::GetLastError(); // must be read before any other Win32 call

    if (hMutex == nullptr) {
        logWrite(LogLevel::error, 0, simple_format("CreateMutex(MetaDefenderClientRunning) failed, error: %", gle), {});
        return false; // do not block startup on a mutex we cannot even create
    }

    // There can be only one
    if (gle != ERROR_ALREADY_EXISTS) {
        hIsRunningMutex = hMutex; // acquired: keep it open for this process's lifetime
        return false;
    }

    CloseHandle(hMutex);
    return true;
}

/** Report "already running" and stop. */
void ReportAlreadyRunning(const char *reason, bool showMessage)
{
    logError(reason, 0);
    if (showMessage)
        MessageBox(nullptr, TEXT("There is another instance which is running"), TEXT("Message"), MB_OK);
}

json11::Json::object GetEngineUpdaterStatus()
{
    return FlashManagerI().GetEngineUpdaterStatus();
}

json11::Json::object GetFilesystemEngineInfo()
{
    return FlashManagerI().GetFilesystemEngineInfo();
}

void KillPreviousProcesses() {
	std::string running_processes;
	RegistryData::Singleton().Load(RegistryData::RUNNING_PROCESS, running_processes);

	std::vector<std::string> tokens;
	std::stringstream ss(running_processes);
	std::string token;
	char delimiter(' ');

	while (std::getline(ss, token, delimiter)) {
		if (!token.empty()) {
			tokens.push_back(std::string(token.begin(), token.end()));
		}
	}

	for (const std::string pid : tokens) {
		Utils::PowerShell(simple_format("Stop-Process -Id % -Force", pid));
	}

	RegistryData::Singleton().Save(RegistryData::RUNNING_PROCESS, "");
}

// FD-8540: a real (throwaway) bind on a plain acceptor, shared by FindAvailablePort and the --api-port check.
bool PortIsFree(boost::asio::io_context &io, unsigned short port) {
    boost::system::error_code ec;
    boost::asio::ip::tcp::acceptor probe(io);
    const boost::asio::ip::tcp::endpoint endpoint(boost::asio::ip::make_address("127.0.0.1"), port);
    probe.open(endpoint.protocol(), ec);
    if (!ec) {
        probe.bind(endpoint, ec);
    }
    probe.close();
    return !ec;
}

// FD-7330: DTK used to always bind its REST server to a fixed port (8081), with
// startup code that force-killed whatever else held it. If that cleanup didn't
// fully work (a protected process, a race, etc.), Simple-Web-Server's bind()
// threw inside MsgServer::Start()'s server thread -- previously uncaught there,
// which calls std::terminate() and crashes the whole process with no clear
// reason (see MsgServer.cpp). Picking a random port from the IANA dynamic/private
// range (49152-65535) instead removes the fixed-port collision entirely: nothing
// is likely to be squatting on an arbitrary high port the way something might be
// squatting on a well-known one.
//
// Verified free with a real (throwaway) bind on a plain acceptor -- the only
// reliable test on Windows -- immediately before the real server bind, so the
// window for another process to grab the same port in between is microseconds.
// MsgServer::Start() still wraps its real bind in try/catch as a last-resort
// safety net regardless.
std::optional<unsigned short> FindAvailablePort(boost::asio::io_context &io, int maxAttempts = 20) {
    constexpr unsigned short kRangeStart = 49152;
    constexpr unsigned short kRangeEnd = 65535; // inclusive, IANA dynamic/private range

    std::random_device rd;
    std::mt19937 rng(rd());
    std::uniform_int_distribution<unsigned short> dist(kRangeStart, kRangeEnd);

    for (int attempt = 0; attempt < maxAttempts; ++attempt) {
        const unsigned short candidate = dist(rng);
        if (PortIsFree(io, candidate)) {
            return candidate;
        }
    }
    logWrite(LogLevel::error, 0, simple_format("Could not find a free port in %-% after % attempts", kRangeStart, kRangeEnd, maxAttempts), {});
    return std::nullopt;
}

namespace {
// FD-8540: what closing the UI has always stopped, now shared with the console handler, a failed --api-port bind and
// POST /test/shutdown. The server stop runs on every call: it is cheap and repeatable, and MsgServer keeps a server
// that has not started yet from starting -- so a console event during startup cannot use up the stop a later UI exit
// needs. StopAllTasks runs once, and a second caller waits until the first has finished (std::call_once), so main()
// never runs FlashManager::Shutdown while another thread is still stopping the tasks.
void StopBackend() {
	g_should_keep_running.store(false, std::memory_order_relaxed);
	RESTServerI().Stop();
	static std::once_flag once;
	std::call_once(once, []() { FlashManagerI().StopAllTasks(); });
}

// FD-8540: set when main() is done -- after its last log line, before its log file closes.
HANDLE MainFinishedEvent() {
	static const HANDLE event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	return event;
}
} // namespace

// Console control handler function
// FD-8540 (Copilot review): main() is the only one that joins the REST server thread and shuts down. With
// --no-launch-ui main() already sits in RESTServerI().Wait(), so this handler joining too was two joins of one thread,
// and main() returning while this still logged was a use of its closed log file. It stops the backend, then waits for
// main() to finish: for CTRL_CLOSE_EVENT, Windows ends the process as soon as the handler returns.
BOOL WINAPI ConsoleHandler(DWORD signal) {
	if (signal == CTRL_CLOSE_EVENT ||
			signal == CTRL_C_EVENT ||
			signal == CTRL_BREAK_EVENT) {
		logWrite(LogLevel::info, 0, "Console window is closing, stopping server...", {});
		StopBackend();
		// main() finishes once the server thread is gone -- unless a UI it started is still open; then give up waiting.
		WaitForSingleObject(MainFinishedEvent(), 10000);
		return TRUE;
	}
	return FALSE;
}

/* FD-8431 (CWE-427): see DllSearch.h. Called from .CRT$XCB, ahead of every C++ initialiser (.CRT$XCU), so nothing
 * reaches a delay-loaded DLL -- curl, OpenSSL, libzip, Windows' version, mpr, crypt32 -- before it is loaded from where
 * it belongs. Here rather than in DllSearch.cpp: CreatorTest compiles every other Creator file into a process that must
 * keep its own DLL search. */
namespace {
dll_search::Outcome &DllSearchOutcome() {
	static dll_search::Outcome outcome;
	return outcome;
}

void __cdecl HardenDllSearch() {
	DllSearchOutcome() = dll_search::Harden(dll_search::ExeDirectory());
}
} // namespace

#pragma section(".CRT$XCB", read)
extern "C" __declspec(allocate(".CRT$XCB")) void(__cdecl *const g_toolkitHardenDllSearch)() = HardenDllSearch;
#ifdef _WIN64
#pragma comment(linker, "/include:g_toolkitHardenDllSearch")
#else
#pragma comment(linker, "/include:_g_toolkitHardenDllSearch")
#endif

namespace {
using UiProcess = std::optional<boost::process::v2::basic_process<>>;

#ifdef DTK_TEST_HOOKS
// FD-8540: StopBackend, and the UI too when the Toolkit started one. Main thread only, before io.run(): nothing else
// touches ui then. From the server thread use StopUiFromServerThread.
void StopUiAndBackend(UiProcess &ui) {
	if (ui.has_value()) {
		boost::process::v2::error_code ec;
		ui->terminate(ec);
	}
	StopBackend();
}

// FD-8540 (Copilot review): ui->terminate() and the UI's async_wait both write the process's exit status, and the
// wait completes on io.run()'s thread. So the server thread does not touch ui at all -- not even has_value(): it posts
// the terminate to io, which runs it on that same thread, one handler at a time. io.run() cannot return before it runs
// while the UI lives (the pending async_wait keeps it busy). StopBackend is safe from any thread, and is called here
// directly: with no UI, io.run() has already returned and a posted handler would never run.
void StopUiFromServerThread(boost::asio::io_context &io, UiProcess &ui) {
	StopBackend();
	boost::asio::post(io, [&ui]() {
		if (ui.has_value()) {
			boost::process::v2::error_code ec;
			ui->terminate(ec);
		}
	});
}
#endif

// FD-7330: pick the REST server's port before spawning the UI, so it can be handed to the UI process. Falls back to
// the historical fixed port only in the astronomically unlikely case every attempt in FindAvailablePort failed, so
// startup never hard-fails over this.
// FD-7330.1: use the fixed 8081 port outright when a debugger is attached -- creator-ui's dev-time config (npm run
// dev, see creator-ui/.env's VITE_APP_URL) points at a hardcoded http://localhost:8081, so a random port during local
// debugging would leave it unable to reach the backend at all.
// FD-8540: an --api-port honoured by the test launch mode comes before both.
unsigned short ChooseApiPort(boost::asio::io_context &io, const std::optional<unsigned short> &requestedPort) {
	if (requestedPort.has_value())
		return *requestedPort;
	if (IsDebuggerPresent())
		return 8081;
	return FindAvailablePort(io).value_or(8081);
}

/* What has to hold before anything else runs. Returns the exit code when the Toolkit cannot start. */
std::optional<int> CheckStartupEnvironment() {
	/* FD-8431: the Toolkit names its own files (tools\7-Zip\7z.exe, tools\GetDeploymentID.exe, scripts\*.ps1) relative to
	   the current directory (Utils::ToolkitProgram). Make that its own folder, not whichever folder it was started from,
	   which anyone may own -- and do not run from any other folder if that fails. */
	if (const std::wstring exeDir = dll_search::ExeDirectory(); exeDir.empty() || !SetCurrentDirectoryW(exeDir.c_str())) {
		const DWORD error = exeDir.empty() ? ERROR_PATH_NOT_FOUND : GetLastError();
		const std::wstring text = L"MetaDefender Drive Toolkit cannot start: it cannot work from its own folder (error " +
				std::to_wstring(error) + L").\n\n" + exeDir;
		MessageBoxW(nullptr, text.c_str(), L"MetaDefender Drive Toolkit", MB_OK | MB_ICONERROR);
		return kExitNoToolkitFolder;
	}
	/* FD-8431: a DLL Harden could not load is delay-loaded, so the first call into it would raise an exception wherever
	   that happens to be -- OpenSSL just below, or the middle of an engine check or an upgrade. Before the delay-loading,
	   Windows refused to start the exe. Do the same, and say which DLL. Nothing else has run yet, so no log. */
	if (const auto &failures = DllSearchOutcome().failures; !failures.empty()) {
		std::wstring text = L"MetaDefender Drive Toolkit cannot start: these DLLs could not be loaded.\n";
		for (const auto &failure : failures)
			text += L"\n" + failure;
		MessageBoxW(nullptr, text.c_str(), L"MetaDefender Drive Toolkit", MB_OK | MB_ICONERROR);
		return kExitDllNotLoaded;
	}
	/* FD-8431: OpenSSL would otherwise read openssl.cnf from the OPENSSLDIR compiled into libcrypto, or from
	 * OPENSSL_CONF, the first time anything uses it -- and that file can name an engine or provider DLL to load.
	 * Nothing here needs it. Asking first wins: the configuration is initialised once. OpenSSL 1.0 (the Win32 build's
	 * headers) has no such call and reads no configuration unless asked to. */
#if OPENSSL_VERSION_NUMBER >= 0x10100000L
	OPENSSL_init_crypto(OPENSSL_INIT_NO_LOAD_CONFIG, nullptr);
#endif
	return std::nullopt;
}

/* The first lines of a run's log, once main() has opened it. */
void LogStartup(const fs::path &logPath) {
	logMessage("START service ...");
	logWrite(LogLevel::info, 0, simple_format("Log file: %", Utils::ToString(logPath.wstring())), {});
	if (!DllSearchOutcome().systemOnlySearch)
		logWrite(LogLevel::warn, 0, "DLLs loaded by name are still searched for beside the Toolkit (no SetDefaultDllDirectories)", {});

	curl_version_info_data *data = curl_version_info(CURLVERSION_NOW);
	logWrite(LogLevel::info, 0, simple_format("Using cURL version: %", data->version), {});

	if (data->ssl_version)
		logWrite(LogLevel::info, 0, simple_format("Using SSL version: %", data->ssl_version), {});
	else
		logWrite(LogLevel::info, 0, "No SSL support in cURL", {});
}

/* True, once reported, when a Toolkit or its UI already runs. */
bool AnotherInstanceRuns(bool showMessage) {
	/* The UI-mutex probe stays FIRST: refusing a genuine second launch must stay fast. */
	if (NamedMutexExists("MetaDefenderDriveToolkitUI")) {
		ReportAlreadyRunning("There is another instance of MetaDefenderDriveToolkitUI running", showMessage);
		return true;
	}

	if (HandleAlreadyRunning()) {
		ReportAlreadyRunning("There is another instance which is running", showMessage);
		return true;
	}
	return false;
}

/* Starts the UI on apiPort; closing it stops the backend. False when the UI is missing, already reported. */
bool LaunchUi(boost::asio::io_context &io, unsigned short apiPort, UiProcess &ui) {
	// FD-8431: by full path in the Toolkit's folder.
	const std::wstring ui_path =
			(fs::path(dll_search::ExeDirectory()) / L"creator-ui" / L"win-unpacked" / L"MetaDefenderDriveToolkitUI.exe").wstring();
	std::error_code ec;
	if (!std::filesystem::exists(ui_path, ec)) {
		MessageBox(nullptr, TEXT("Missing MetaDefender Drive Toolkit GUI"), nullptr, MB_OK | MB_ICONERROR);
		return false;
	}
	// FD-7330: tell the UI (creator-ui's Electron main process) which port the
	// backend picked -- see electron.js/preload.js for how it's consumed.
	const std::string apiPortArg = simple_format("--api-port=%", apiPort);
	ui.emplace(io, ui_path, std::initializer_list<boost::process::v2::string_view>{ apiPortArg });
	ui->async_wait([](const std::error_code &ec, int exit_code) {
		if (ec) {
			logWrite(LogLevel::error, 0, simple_format("UI process wait failed: %", ec.message()), {});
		} else {
			logWrite(LogLevel::info, 0, simple_format("UI process exited with code: %", exit_code), {});
		}
		StopBackend();
	});
	return true;
}

void LogVersions() {
	auto current_version = ToolkitUpgrade::ToolkitFileVersion();
	logWrite(LogLevel::info, 0, simple_format("MetaDefenderDriveToolkit current version: %", current_version), {});
	Upgrade tmp_upgrade;
	auto current_img_version = tmp_upgrade.GetDDpkgVersion("current/mdd-dd.yml");
	logWrite(LogLevel::info, 0, simple_format("MetaDefenderDriveToolkit current image version: %", current_img_version), {});
}

void RegisterRoutes(MsgServer &server) {
    server.Get("^/dashboard$", { API(FlashManager::GetDashboardInfo) });
    server.Get("^/drives", { API(FlashManager::GetAllUSBInfo) });
	server.Post("^/flash$", { middleware::RequestBodyJsonParser, middleware::CheckDDImageExist, API(FlashManager::FlashAllUSB) });
	server.Post("^/flash/backup-decision$", { middleware::RequestBodyJsonParser, API(FlashManager::FlashBackupDecision) }); /* FD-7506 */
	server.Post("^/flash/eject-usb$", { API(FlashManager::EjectUSB) });
    server.Post("^/pre-config$", { API(FlashManager::PreConfig) });
    server.Get("^/flash/status$", { API(FlashManager::GetFlashStatusAllUSB) });
    server.Post("/license", { middleware::RequestBodyJsonParser, API(FlashManager::ActivateLicense) });

	/* FD-5805 / FD-7838: DTK-side of the customer hash allowlist (writes settings/whitelist.csv). See FlashManager::UploadWhitelist
	   for the contract. */
	server.Post("^/whitelist$", { middleware::RequestBodyJsonParser, API(FlashManager::UploadWhitelist) });
	server.Get("^/whitelist/status$", { API(FlashManager::GetWhitelistStatus) });

    server.Get("^/engines$", { API(FlashManager::GetFilesystemEngineStatus) });
    server.Post("/engines/update$", { API(FlashManager::UpdateEngines) });
    server.Get("/engines/update/status$", { API(FlashManager::GetEnginesUpdatingStatus) });
    server.Post("/engines/install", { middleware::RequestBodyJsonParser, API(FlashManager::CopyEnginesToUSB) });
    server.Get("/engines/install/status", { API(FlashManager::CopyEnginesToUSBStatus) });
    server.Get("/bitlocker", { PARAMS({"serial"}), API(FlashManager::GetBitlockerRecoverKey) });
	/* image upgrade */
    server.Get("^/check/update$", { API(FlashManager::CheckDriveImageUpdate) });
    server.Post("^/download/update$", { API(FlashManager::DownloadDriveImageUpdate) });
    server.Get("^/download/update/progress$", { API(FlashManager::DriveImageUpdateProgress) });
    server.Post("^/download/update/stop$", { API(FlashManager::StopDriveImageUpdate) });
    /* report */
    server.Get("^/report/summary/all$", { API(FlashManager::ReportSummary) });
    server.Post("^/select/report$", { API(FlashManager::SelectReport) });
	server.Post("^/select/export-report$", { API(FlashManager::ExportReport) });
	server.Get("^/select/export-report/progress$", { API(FlashManager::ExportReportProgress) });
	server.Post("^/select/export-report/cancel$", { API(FlashManager::CancelExportReport) });
	server.Post("^/select/generate-support-package$", { API(FlashManager::GenerateSupportPackage) });
	server.Get("^/select/generate-support-package/progress$", { API(FlashManager::GenerateSupportPackageProgress) });
	server.Post("^/select/generate-support-package/cancel$", { API(FlashManager::CancelGenerateSupportPackage) });
	server.Post("^/select/drive$", { API(FlashManager::SelectDrive) });
	/* toolkit upgrade */
    server.Get("^/update/toolkit", { API(FlashManager::CheckToolkitUpdate) });
    server.Post("^/update/toolkit", { API(FlashManager::DownloadToolkitUpdate) });
    server.Get("^/update/toolkit/status", { API(FlashManager::ToolkitUpdateStatus) });
    server.Post("^/update/toolkit/apply", { API(FlashManager::ApplyToolkitUpdate) });

	/* FD-7785: one update action covering both the toolkit and the MD Drive image. The four
	   endpoints above stay -- older UI builds still call them. */
	server.Get("^/update/all$", { API(FlashManager::CheckUnifiedUpdate) });
	server.Post("^/update/all/check$", { API(FlashManager::RefreshUnifiedUpdate) });
	server.Post("^/update/all$", { API(FlashManager::StartUnifiedUpdate) });
	server.Get("^/update/all/status$", { API(FlashManager::UnifiedUpdateStatus) });
	server.Post("^/update/all/stop$", { API(FlashManager::StopUnifiedUpdate) });
	server.Post("^/update/all/relaunch$", { API(FlashManager::RelaunchUnifiedUpdate) });

	server.Post("^/system/restart$", { API(FlashManager::RestartDevice) });
	server.Get("^/dependency/paragon/status$", { API(FlashManager::GetParagonStatus) });
	server.Post("^/dependency/paragon/install$", { API(FlashManager::InstallParagon) });
	server.Get("^/admin/new-secret-key$", { API(FlashManager::NewSecretKey) });
    server.Put("^/admin/NewEnrollment$", { API(FlashManager::NewEnrollment) });
	server.Del("^/admin/unenroll", { API(FlashManager::UnEnroll) });
	server.Post("^/cm/unenroll$", { API(FlashManager::UnenrollCm) }); // FD-8596
	server.Post("^/otp/verify$", { API(FlashManager::VerifyOtp) }); // FD-8596

	server.Get("^/admin/get-otp-wait-time", { API(FlashManager::GetOTPWaitTime) });
	server.Put("^/admin/set-otp-wait-time", { API(FlashManager::SetOTPWaitTime) });

	server.Post("^/files/explorer$", { API(FlashManager::OpenInExplorer) });
	server.Post("^/toolkit/support-package$", { API(FlashManager::GenerateToolkitSupportPackage) }); /* FD-7544 */
	server.Get("^/toolkit/support-package$", { API(FlashManager::ToolkitSupportPackageStatus) });
	server.Post("^/toolkit/support-package/open$", { API(FlashManager::OpenToolkitSupportPackageFolder) });
	server.Get("^/last-configured-ocm-info$", { API(FlashManager::GetLastConfiguredOCMInfo) });

	server.Post("^/notifications$", { API(FlashManager::IsMDDrive) });
	server.Get("^/engines/status$", { API(FlashManager::GetEngineStatus) }); //For debugging purpose

	server.Get("^/initialization/status$", { API(FlashManager::GetInitializationStatushHandler) });

	server.Put("^/send-report$", { API(FlashManager::SendReportHandler) });
	server.Get("^/send-report/status$", { API(FlashManager::SendReportStatusHandler) });
}

/* Everything that takes long or reaches out, on a thread of its own once the server is up. */
void StartInitialization() {
	ToolkitUpgrade::Init();
	std::thread([]() {
		try {
			KillPreviousProcesses();
			// FD-7785: if the toolkit half of a unified update finished just before this process
			// was replaced, this is the toolkit that must install the image -- that ordering is
			// the whole point of the pairing.
			//
			// Ahead of Initialize, not after it: Initialize takes the better part of a minute
			// enumerating drives and reaching CM, and the image half has no need of any of it.
			// Resume itself only re-checks the plan and hands the work to the pool, so Initialize
			// follows within seconds and the two proceed together. After KillPreviousProcesses,
			// though -- a predecessor still holding upgrade/ must be gone first.
			FlashManagerI().ResumeUnifiedUpdateAfterRestart();
			FlashManagerI().Initialize();
		}
		catch (const std::exception &ec) {
			logError(simple_format("Startup failed: %", ec.what()), 0);
			// A unified update claimed before the server started is waiting on this thread. Left
			// unsettled it reads as "still running" and locks the UI indefinitely.
			FlashManagerI().FailPendingUnifiedUpdate(
				"The toolkit could not finish starting up, so the MetaDefender Drive image was not installed.");
		}
		catch (...) {
			logError("Startup failed with an unknown exception", 0);
			FlashManagerI().FailPendingUnifiedUpdate(
				"The toolkit could not finish starting up, so the MetaDefender Drive image was not installed.");
		}
	}).detach();
}

#ifdef DTK_TEST_HOOKS
/* FD-8540: --no-launch-ui --api-port=N, for DTK automation, in a DTK_TEST_HOOKS build only (the QA TeamCity
   configuration); see LaunchModeLogic.h. A release build has none of this: it ignores the arguments like any other,
   silently, and neither its log nor its binary names the test mode. */
namespace test_launch {

launch_mode::Options Read(int argc, char *argv[]) {
	return launch_mode::Parse(argc > 1 ? std::vector<std::string>(argv + 1, argv + argc) : std::vector<std::string>{});
}

// Checks the arguments and applies them to launchUi and requestedPort. Returns the exit code when the Toolkit must
// not start: kExitBadLaunchArguments, or kExitApiPortInUse -- it never picks another port than the one asked for.
std::optional<int> Apply(const launch_mode::Options &options, boost::asio::io_context &io, bool &launchUi,
		std::optional<unsigned short> &requestedPort) {
	if (!options.error.empty()) {
		logWrite(LogLevel::error, 0, simple_format("Launch arguments refused: %", options.error), {});
		return kExitBadLaunchArguments;
	}
	if (options.apiPort.has_value() && !PortIsFree(io, *options.apiPort)) {
		logWrite(LogLevel::error, 0, simple_format("--api-port=% refused: the port is already in use", *options.apiPort), {});
		return kExitApiPortInUse;
	}
	if (options.Requested()) {
		logWrite(LogLevel::info, 0, launch_mode::StartupLine(options), {});
		requestedPort = options.apiPort;
		launchUi = launchUi && !options.noLaunchUi;
		FlashManagerI().SetRelaunchArguments(launch_mode::RelaunchArguments(options));
	}
	return std::nullopt;
}

/* Starts the REST server. With --api-port, also:
   - POST /test/shutdown stops the backend the way closing the UI does, so automation needs no taskkill. It runs on
     the server thread once the reply is sent; main() joins that thread (RESTServerI().Wait()), so the stop is over
     before main() goes on, and the Toolkit exits with 0.
   - It returns only once the port is listened on (Copilot review). Returns false when it is not: the UI and the backend
     are stopped already, and main() exits with kExitApiPortInUse before Initialize, Central Management or a resumed
     update run -- instead of leaving a UI it started facing no backend. A stop asked for before or while the server
     starts returns true at once: main() then shuts down without starting anything more. */
bool StartServer(MsgServer &server, const std::optional<unsigned short> &requestedPort, boost::asio::io_context &io,
		UiProcess &ui) {
	if (!requestedPort.has_value()) {
		server.Start();
		return true;
	}
	// Both run on the server thread. io and ui outlive it: main() joins it before they go.
	auto stop = [&io, &ui]() { StopUiFromServerThread(io, ui); };
	server.Post("^/test/shutdown$", { [stop](std::shared_ptr<Response> res, std::shared_ptr<Request>) {
		logWrite(LogLevel::info, 0, "Shutdown requested over REST (test launch mode)", {});
		res->close_connection_after_response = true;
		res->write(StatusCode::success_ok, JSSUCESSFULL("stopping"), JsonHeader());
		res->send([stop](const auto &) { stop(); });
		return true;
	} });
	auto listening = std::make_shared<std::promise<bool>>();
	auto answered = std::make_shared<std::atomic_bool>(false);
	auto onListening = [listening, answered](unsigned short) {
		if (!answered->exchange(true))
			listening->set_value(true);
	};
	auto onStartFailed = [listening, answered, stop]() {
		if (!answered->exchange(true))
			listening->set_value(false);
		else
			stop(); // the server stopped after it was listening: nothing serves the UI any more
	};
	auto bound = listening->get_future();
	// A stop asked for before or while the server starts (a console event during startup) is no failed bind: no 30 s
	// wait and no exit 7 -- main() goes on to shut down, and exits with 0.
	if (!server.Start(onStartFailed, onListening))
		return true;
	const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(30);
	while (bound.wait_for(std::chrono::milliseconds(100)) != std::future_status::ready) {
		if (!g_should_keep_running.load(std::memory_order_relaxed))
			return true;
		if (std::chrono::steady_clock::now() >= until)
			break;
	}
	if (bound.wait_for(std::chrono::seconds(0)) == std::future_status::ready && bound.get())
		return true;
	logWrite(LogLevel::error, 0, simple_format("--api-port=% refused: the REST server could not listen on it", *requestedPort), {});
	StopUiAndBackend(ui); // main thread, io.run() not started: terminate the UI here, a post would never run
	server.Wait();
	FlashManagerI().Shutdown();
	return false;
}

} // namespace test_launch
#endif
} // namespace

int main(int argc, char *argv[]) {
	if (const auto exitCode = CheckStartupEnvironment(); exitCode.has_value())
		return *exitCode;

	ShowWindow(GetConsoleWindow(), SW_HIDE);

	const fs::path logPath = Utils::GetToolkitLogFilePath();
	std::ofstream logFile(logPath, std::ofstream::app); // lives as long as main(): every log line goes to it
	SetLogStream(logFile);
	SetLogLevel(LogLevel::trace);
	LogStartup(logPath);

	if (!SetConsoleCtrlHandler(ConsoleHandler, TRUE)) {
		logWrite(LogLevel::error, 0, "Could not set control handler", {});
	}
	// FD-8540: tells ConsoleHandler that main() is done, on every return from here. Declared after logFile and before io
	// and ui, so it fires once they are gone and before the log file closes.
	struct MainFinished {
		~MainFinished() { SetEvent(MainFinishedEvent()); }
	} mainFinished;

	/* FD-8540: the test launch mode (see test_launch above) is acted on after the single-instance lock, so a second
	   backend still exits with kExitAlreadyRunning -- without the message box, which automation cannot dismiss. */
#ifdef DTK_TEST_HOOKS
	const launch_mode::Options launchOptions = test_launch::Read(argc, argv);
	const bool showAlreadyRunning = !launchOptions.Requested() && launchOptions.error.empty();
#else
	const bool showAlreadyRunning = true;
#endif

	if (AnotherInstanceRuns(showAlreadyRunning))
		return kExitAlreadyRunning;

	// FD-8489: a crash left no trace on a customer PC. Turn on Windows Error Reporting mini dumps for the
	// Toolkit where the PC has no such setting yet, so the next crash leaves one for the Support Package.
	host_diagnostics::ApplyCrashDumpSetting();

	boost::asio::io_context io;

	bool launchUi = !IsDebuggerPresent();
	std::optional<unsigned short> requestedPort;
#ifdef DTK_TEST_HOOKS
	if (const auto exitCode = test_launch::Apply(launchOptions, io, launchUi, requestedPort); exitCode.has_value())
		return *exitCode;
#endif

	const unsigned short apiPort = ChooseApiPort(io, requestedPort);

	// FD-8540: in the no-launch-ui mode nothing watches a UI process, so the backend keeps running until it is killed
	// or asked to stop (POST /test/shutdown); a UI started separately can come and go.
	UiProcess ui;
	if (launchUi && !LaunchUi(io, apiPort, ui))
		return 0;

	LogVersions();
	FlashManagerI().InitProcess();

    g_physicalDrives = DriveUtils::GetDriveInfo();

	auto &g_server = RESTServerI();
    g_server.InitServer("127.0.0.1", apiPort);
	RegisterRoutes(g_server);

	// Before the server accepts anything: a pending image stage must be visible on the very first
	// status poll, or the UI decides nothing is running and stops asking.
	FlashManagerI().ClaimPendingUnifiedUpdate();

#ifdef DTK_TEST_HOOKS
	if (!test_launch::StartServer(g_server, requestedPort, io, ui))
		return kExitApiPortInUse;
#else
    g_server.Start();
#endif

	// FD-8540: a console event during startup has already stopped the backend: start nothing more, and close a UI
	// started above rather than leave it open on no backend. Main thread, io.run() not started: nothing else touches ui.
	if (g_should_keep_running.load(std::memory_order_relaxed)) {
		StartInitialization();
	} else if (ui.has_value()) {
		boost::process::v2::error_code ec;
		ui->terminate(ec);
	}

	io.run(); // Run the io_context to process the async_wait callback when the UI process exits

    RESTServerI().Wait();
    // FD-8540: waits for a ConsoleHandler still stopping the tasks, so Shutdown never runs beside it; stops them itself
    // when nothing else did (the server stopped on its own).
    StopBackend();
    // FD-7973: ends the drives' heartbeats and the USB window thread here. Left to static destruction, UsbEvent's
    // std::thread was destroyed while still joinable and every exit ended in std::terminate (a crash dump each time).
    FlashManagerI().Shutdown();
    logMessage("STOP service ...");
    // FD-8540: a REST server that stopped by itself after it was listening ends here too -- automation must see that as
    // a failure, not as a clean exit.
    if (requestedPort.has_value() && RESTServerI().StartFailed())
        return kExitApiPortInUse;
    return 0;
}
