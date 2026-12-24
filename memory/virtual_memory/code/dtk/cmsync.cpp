#include "mddrive/cmsync.h"
#include "../sharedlog.h"
#include "cmsync_internal.h"
#include "../NewMetaDefender-Drive-Creator/EnrollPlanLogic.h"
#include "../../xplat/3rdparty/json11/json11.hpp"

#include <windows.h>
#include <curl/curl.h>
#include <zlib.h>

#include <array>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace MetadefenderDriveShared {
namespace {

namespace fs = std::filesystem;

// FD-7431: this path used to be completely silent -- a sync could report "succeeded" while CM
// showed nothing and leave nothing behind to say why. Short aliases keep the call sites readable.
void LogInfo(const std::string &message) { logging::Write(logging::Level::Info, message); }
void LogWarn(const std::string &message) { logging::Write(logging::Level::Warn, message); }
void LogError(const std::string &message) { logging::Write(logging::Level::Error, message); }

// ---------------------------------------------------------------------------
// Small path helpers
// ---------------------------------------------------------------------------

long long NowMs() {
	return std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::system_clock::now().time_since_epoch()).count();
}

// The drive root is taken from this DLL's own location, not the host process's.
// MDDS_* callers are third-party executables (MDE, Kiosk) that live on the
// system disk while the DLL ships on the drive, so GetModuleFileNameW(nullptr)
// -- what GetConfigurationJsonPath() in metadefenderdrive.cpp uses -- would
// resolve to C:\ rather than the drive. Passing the address of a function in
// this module makes the lookup independent of who loaded us.
fs::path DriveRoot() {
	HMODULE self = nullptr;
	if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
			reinterpret_cast<LPCWSTR>(&DriveRoot), &self) == 0 || self == nullptr) {
		return {};
	}
	wchar_t buffer[MAX_PATH]{};
	const DWORD length = GetModuleFileNameW(self, buffer, static_cast<DWORD>(std::size(buffer)));
	if (length == 0 || length >= std::size(buffer)) {
		return {};
	}
	return fs::path(buffer).root_path();
}

} // namespace

std::optional<json11::Json> ReadJsonFile(const fs::path &path, bool objectOnly) {
	std::ifstream file(path, std::ios::binary);
	if (!file) {
		return std::nullopt;
	}
	std::string content((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
	// Anything that rewrites these files from PowerShell leaves a UTF-8 BOM in
	// front (Set-Content -Encoding utf8 always does), and json11 treats those
	// three bytes as a parse error -- which would read as "drive not managed"
	// rather than as the malformed input it is.
	static const std::string kUtf8Bom = "\xEF\xBB\xBF";
	if (content.compare(0, kUtf8Bom.size(), kUtf8Bom) == 0) {
		content.erase(0, kUtf8Bom.size());
	}
	std::string parseErr;
	json11::Json parsed = json11::Json::parse(content, parseErr);
	if (!parseErr.empty() || (objectOnly && !parsed.is_object())) {
		return std::nullopt;
	}
	return parsed;
}

namespace {

// ---------------------------------------------------------------------------
// Enrollment credentials
// ---------------------------------------------------------------------------

// Trims trailing newline/whitespace: deployment_id.txt is written with a
// trailing newline, and that byte must not travel into the request URL.
std::string ReadTextFile(const fs::path &path) {
	std::ifstream file(path, std::ios::binary);
	if (!file) {
		return {};
	}
	std::string content((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
	const size_t end = content.find_last_not_of(" \t\r\n");
	return (end == std::string::npos) ? std::string{} : content.substr(0, end + 1);
}

} // namespace

// Same precedence as DTK's ProcessReport::LoadDeploymentInfo: the drive's own
// deployment_id.txt wins, and settings.json's license section is the fallback
// for drives provisioned before that file existed.
std::string LoadDeploymentId(const fs::path &root, const json11::Json &settings) {
	const std::string fromFile = ReadTextFile(root / "deployment_id.txt");
	if (!fromFile.empty()) {
		return fromFile;
	}
	return settings["license"]["deployment_id"].string_value();
}

// Enrollment lives under the "central_mgmt" object of settings.json --  the
// same section DTK's MDDrivePhysicalDisk::GetEnrollmentInfo reads, which also
// falls back to configuration.json.
bool LoadEnrollment(const fs::path &root, Enrollment &out) {
	if (root.empty()) {
		return false;
	}
	for (const fs::path &candidate : { root / "settings" / "settings.json",
			root / "configuration" / "configuration.json" }) {
		const auto parsed = ReadJsonFile(candidate);
		if (!parsed.has_value()) {
			continue;
		}
		const json11::Json &central = (*parsed)["central_mgmt"];
		if (!central.is_object()) {
			continue;
		}
		// central_mgmt.is_managed is deliberately not consulted. It is a local
		// cache that goes stale -- a drive enrolled against a newer CM can still
		// carry is_managed:false -- so CM's own answer is the authority. Having
		// a url and a registration code is enough to go and ask, which is the
		// same gate DTK's IsEnrolledCM applies.
		const std::string url = central["url"].string_value();
		const std::string code = central["registration_code"].string_value();
		if (url.empty() || code.empty()) {
			continue;
		}
		out.url = url;
		out.registrationCode = code;
		out.deploymentId = LoadDeploymentId(root, *parsed);
		out.removeReportAfterSync = (*parsed)["reports"]["remove_report_after_sync"].bool_value();
		LogInfo(std::string("[LoadEnrollment] reports.remove_report_after_sync=") +
			(out.removeReportAfterSync ? "true" : "false"));
		LogInfo("[LoadEnrollment] using " + candidate.string() + "; url=" + out.url +
			", deployment_id=" + (out.deploymentId.empty() ? std::string("<empty>") : out.deploymentId) +
			", registration_code=" + logging::Mask(out.registrationCode));
		if (out.deploymentId.empty()) {
			// CM files the upload under this id; an empty one is the quiet failure this log exists for.
			LogWarn("[LoadEnrollment] deployment_id is empty (looked in deployment_id.txt and license.deployment_id)");
		}
		return true;
	}
	LogWarn("[LoadEnrollment] no settings file under " + root.string() +
		" carried both central_mgmt.url and central_mgmt.registration_code; drive treated as unmanaged");
	return false;
}

namespace {

// ---------------------------------------------------------------------------
// gzip
//
// CM expects Content-Type: application/x-gzip. zlib is asked for the gzip
// wrapper directly, so it emits the header, CRC32 and ISIZE itself -- the same
// artifact DTK's WriteGzipFile produces.
// ---------------------------------------------------------------------------

bool GzipCompress(const std::string &data, std::string &out, std::string *errorMsg) {
	// avail_in is a 32-bit uInt. Device-info summaries are kilobytes, but a
	// silent truncation here would upload a corrupt report, so it is refused.
	if (data.size() > (std::numeric_limits<uInt>::max)()) {
		if (errorMsg != nullptr) {
			*errorMsg = "Device info summary too large to compress.";
		}
		return false;
	}

	// 15 window bits (the maximum) with +16 selects the gzip wrapper instead of
	// the raw zlib one; 8 is zlib's default memLevel.
	constexpr int kGzipWindowBits = 15 + 16;
	z_stream stream{};
	int rc = deflateInit2(&stream, Z_DEFAULT_COMPRESSION, Z_DEFLATED, kGzipWindowBits, 8, Z_DEFAULT_STRATEGY);
	if (rc != Z_OK) {
		if (errorMsg != nullptr) {
			*errorMsg = "deflateInit2 failed (" + std::to_string(rc) + ")";
		}
		return false;
	}

	out.clear();
	out.reserve(compressBound(static_cast<uLong>(data.size())) + 32);
	stream.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(data.data()));
	stream.avail_in = static_cast<uInt>(data.size());

	std::array<char, 32768> buffer{};
	do {
		stream.next_out = reinterpret_cast<Bytef *>(buffer.data());
		stream.avail_out = static_cast<uInt>(buffer.size());
		rc = deflate(&stream, Z_FINISH);
		// Z_BUF_ERROR here only means "output buffer full", which is the normal
		// way a payload larger than one buffer reports back; a real failure is
		// anything else.
		if (rc != Z_OK && rc != Z_STREAM_END && rc != Z_BUF_ERROR) {
			deflateEnd(&stream);
			if (errorMsg != nullptr) {
				*errorMsg = "deflate failed (" + std::to_string(rc) + ")";
			}
			return false;
		}
		out.append(buffer.data(), buffer.size() - stream.avail_out);
	} while (rc != Z_STREAM_END);

	deflateEnd(&stream);
	return true;
}

// ---------------------------------------------------------------------------
// HTTP
//
// libcurl, deliberately: DTK's ProcessReport talks to CM through the very same
// library, and the drive already ships libcurl.dll beside this DLL. Using the
// OS stack instead would give CM two different clients to behave well with --
// proxy discovery, redirects and TLS quirks all differ -- and any divergence
// would only surface in a customer environment, never in test.
// ---------------------------------------------------------------------------

struct HttpResult {
	bool transportOk = false; // the exchange completed; status holds CM's answer
	unsigned status = 0;
	std::string body;
	std::string error;
};

struct CurlHandle {
	CURL *handle = nullptr;
	CurlHandle() : handle(curl_easy_init()) {}
	~CurlHandle() { if (handle != nullptr) { curl_easy_cleanup(handle); } }
	CurlHandle(const CurlHandle &) = delete;
	CurlHandle &operator=(const CurlHandle &) = delete;
	explicit operator bool() const { return handle != nullptr; }
};

struct CurlHeaders {
	curl_slist *list = nullptr;
	CurlHeaders() = default;
	~CurlHeaders() { if (list != nullptr) { curl_slist_free_all(list); } }
	CurlHeaders(const CurlHeaders &) = delete;
	CurlHeaders &operator=(const CurlHeaders &) = delete;
	bool Add(const std::string &line) {
		curl_slist *next = curl_slist_append(list, line.c_str());
		if (next == nullptr) {
			return false;
		}
		list = next;
		return true;
	}
};

size_t AppendResponseBody(char *data, size_t size, size_t count, void *userData) {
	const size_t total = size * count;
	static_cast<std::string *>(userData)->append(data, total);
	return total;
}

// curl_global_init is not thread-safe and curl_easy_init would otherwise run it
// implicitly on whichever thread got there first. There is no matching
// curl_global_cleanup: unloading curl's globals from a DLL detach handler is
// what the library documents as unsafe, and the process is exiting anyway.
void EnsureCurlInitialised() {
	static const bool initialised = [] {
		return curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK;
	}();
	(void)initialised;
}

// Sends one request and reads the whole response. An empty body sends none.
HttpResult HttpRequest(const std::string &method, const std::string &url,
		const std::vector<std::string> &headers, const std::string &body, long timeoutSec) {
	HttpResult result;
	EnsureCurlInitialised();

	const CurlHandle curl;
	if (!curl) {
		result.error = "curl_easy_init failed";
		return result;
	}

	CurlHeaders headerList;
	for (const std::string &header : headers) {
		if (!headerList.Add(header)) {
			result.error = "curl_slist_append failed";
			return result;
		}
	}

	std::array<char, CURL_ERROR_SIZE> errorBuffer{};
	curl_easy_setopt(curl.handle, CURLOPT_URL, url.c_str());
	curl_easy_setopt(curl.handle, CURLOPT_CUSTOMREQUEST, method.c_str());
	curl_easy_setopt(curl.handle, CURLOPT_HTTPHEADER, headerList.list);
	curl_easy_setopt(curl.handle, CURLOPT_WRITEFUNCTION, AppendResponseBody);
	curl_easy_setopt(curl.handle, CURLOPT_WRITEDATA, &result.body);
	curl_easy_setopt(curl.handle, CURLOPT_ERRORBUFFER, errorBuffer.data());
	curl_easy_setopt(curl.handle, CURLOPT_NOPROGRESS, 1L);
	curl_easy_setopt(curl.handle, CURLOPT_TIMEOUT, timeoutSec);
	curl_easy_setopt(curl.handle, CURLOPT_CONNECTTIMEOUT, 30L);
	// FD-8417: no TLS 1.0 or 1.1 to CM.
	curl_easy_setopt(curl.handle, CURLOPT_SSLVERSION, CURL_SSLVERSION_TLSv1_2);
	// Same as DTK's UploadScanReport. CM is routinely fronted by a private or
	// self-signed certificate, so verifying here would refuse uploads that the
	// Creator app accepts today. curl-ca-bundle.crt ships alongside if this is
	// ever tightened -- but it must be tightened in both clients together.
	curl_easy_setopt(curl.handle, CURLOPT_SSL_VERIFYPEER, 0L);
	curl_easy_setopt(curl.handle, CURLOPT_SSL_VERIFYHOST, 0L);

	if (!body.empty()) {
		curl_easy_setopt(curl.handle, CURLOPT_POSTFIELDS, body.data());
		curl_easy_setopt(curl.handle, CURLOPT_POSTFIELDSIZE, static_cast<long>(body.size()));
	}

	const CURLcode code = curl_easy_perform(curl.handle);
	if (code != CURLE_OK) {
		const char *detail = (errorBuffer[0] != '\0') ? errorBuffer.data() : curl_easy_strerror(code);
		result.error = std::string(detail) + " (curl code " + std::to_string(static_cast<int>(code)) + ")";
		return result;
	}

	long status = 0;
	curl_easy_getinfo(curl.handle, CURLINFO_RESPONSE_CODE, &status);
	result.transportOk = true;
	result.status = static_cast<unsigned>(status);
	return result;
}

// ---------------------------------------------------------------------------
// Device-info reports on the drive
// ---------------------------------------------------------------------------

fs::path DeviceInfoDir() {
	const fs::path root = DriveRoot();
	return root.empty() ? fs::path{} : root / "reports" / "device_info";
}

// FD-7431: the processed-report marker, shared with DTK. DTK (FusionUtils, FD-7092) records a
// rolled-up report by creating an empty file at device_info/tmp/<stem> and skips any report that
// already has one. This DLL previously did neither, so every trigger re-sent the drive's entire
// device-info history -- six reports on the test drive, and unbounded on a drive that has scanned
// many hosts. The path and stem match DTK's exactly, so markers written here are honoured by DTK
// and vice versa.
fs::path ProcessedMarkerPath(const fs::path &dir, const fs::path &reportPath) {
	return dir / "tmp" / reportPath.stem();
}

// Mirrors DTK's SetPathHidden: keeps the marker folder out of the way in Explorer, preserving any
// existing attributes. Best effort -- a visible tmp folder is cosmetic.
void SetPathHidden(const fs::path &path) {
	const std::wstring wide = path.wstring();
	const DWORD attributes = GetFileAttributesW(wide.c_str());
	if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_HIDDEN) == 0) {
		SetFileAttributesW(wide.c_str(), attributes | FILE_ATTRIBUTE_HIDDEN);
	}
}

// Records that reportPath has been synced. The report itself is deliberately kept on the drive --
// only the marker is added. Non-fatal on failure, exactly as in DTK: the worst case is the report is
// sent again next run (a duplicate CM entry), which beats deleting data.
void MarkReportProcessed(const fs::path &dir, const fs::path &reportPath) {
	const fs::path tmpDir = dir / "tmp";
	std::error_code ec;
	fs::create_directories(tmpDir, ec);
	if (ec) {
		LogError("[MarkReportProcessed] cannot create " + tmpDir.string() + ": " + ec.message());
		return;
	}
	SetPathHidden(tmpDir);

	const fs::path marker = ProcessedMarkerPath(dir, reportPath);
	{
		std::ofstream out(marker, std::ios::binary | std::ios::trunc);
		if (!out) {
			LogError("[MarkReportProcessed] cannot create marker " + marker.string());
			return;
		}
	} // close before setting attributes
	SetPathHidden(marker);
}

// FD-7431: removes a report that has been synced, honouring settings.json
// reports.remove_report_after_sync. Only ever called with a path that went into the payload CM just
// accepted, so a report that was never sent -- or one belonging to another batch -- is never touched.
// Non-fatal on failure: a report left behind is re-sent next run (a duplicate CM entry), which beats
// reporting a sync as failed after CM already took the data.
void RemoveSyncedReport(const fs::path &reportPath) {
	std::error_code ec;
	if (!fs::remove(reportPath, ec) || ec) {
		LogError("[RemoveSyncedReport] could not delete " + reportPath.string() +
			(ec ? (": " + ec.message()) : std::string(": file was already gone")));
		return;
	}
	LogInfo("[RemoveSyncedReport] deleted " + reportPath.filename().string());
}

// Same naming rule DTK applies (FusionUtils::IsDeviceInfoReportFileName):
// "device_info_report_<digits>.json", never a rolled-up summary.
bool IsDeviceInfoReportFileName(const std::string &filename) {
	if (filename.rfind("device_info_report_", 0) != 0 ||
			filename.find("summary") != std::string::npos) {
		return false;
	}
	const std::string stem = fs::path(filename).stem().string();
	const size_t lastUnderscore = stem.find_last_of('_');
	if (lastUnderscore == std::string::npos) {
		return false;
	}
	const std::string suffix = stem.substr(lastUnderscore + 1);
	return !suffix.empty() && suffix.find_first_not_of("0123456789") == std::string::npos;
}

std::vector<fs::path> CollectDeviceInfoReports() {
	LogInfo("[CollectDeviceInfoReports] scanning " +
		(DeviceInfoDir().empty() ? std::string("<no drive root>") : DeviceInfoDir().string()));
	std::vector<fs::path> files;
	const fs::path dir = DeviceInfoDir();
	if (dir.empty()) {
		return files;
	}
	std::error_code ec;
	if (!fs::exists(dir, ec)) {
		return files;
	}
	for (const auto &entry : fs::directory_iterator(dir, ec)) {
		if (ec) {
			break;
		}
		if (!entry.is_regular_file() || entry.path().extension() != ".json") {
			continue;
		}
		if (!IsDeviceInfoReportFileName(entry.path().filename().string())) {
			continue;
		}
		// A marker under tmp/ means this report was already synced (by this DLL or by DTK).
		std::error_code markerEc;
		if (fs::exists(ProcessedMarkerPath(dir, entry.path()), markerEc)) {
			LogInfo("[CollectDeviceInfoReports] skipping already-synced " + entry.path().filename().string());
			continue;
		}
		// A zero-byte report is a scan that never finished writing; DTK skips
		// these on upload too rather than posting an empty body.
		if (fs::file_size(entry.path(), ec) == 0 || ec) {
			continue;
		}
		files.push_back(entry.path());
	}
	return files;
}

// One machine can appear more than once when it was scanned again before the
// previous reports were synced; keep the newest per (machine_uuid, serial).
json11::Json::array DeduplicateReports(const json11::Json::array &reports) {
	std::map<std::pair<std::string, std::string>, json11::Json> latest;
	for (const auto &report : reports) {
		const std::pair<std::string, std::string> key{
			report["machine_uuid"].string_value(), report["serial_number"].string_value() };
		const auto it = latest.find(key);
		if (it == latest.end() || report["timestamp"].number_value() > it->second["timestamp"].number_value()) {
			latest[key] = report;
		}
	}
	json11::Json::array deduped;
	deduped.reserve(latest.size());
	for (auto &entry : latest) {
		deduped.push_back(std::move(entry.second));
	}
	return deduped;
}

// ---------------------------------------------------------------------------
// Sync state, shared between the worker and any status caller
// ---------------------------------------------------------------------------

struct SyncState {
	std::string state = "idle";
	bool managed = false;
	bool enrolled = false;
	double percentage = 0.0;
	int reportsTotal = 0;
	int reportsSent = 0;
	int reportsFailed = 0;
	std::string message;
	long long startedAt = 0;
	long long finishedAt = 0;
};

std::mutex g_stateMutex;
SyncState g_state;
bool g_running = false;

void SetState(const SyncState &next) {
	std::lock_guard<std::mutex> lock(g_stateMutex);
	g_state = next;
}

// ---------------------------------------------------------------------------
// CM calls
// ---------------------------------------------------------------------------

std::string AuthHeaderName(const Enrollment &enrollment) {
	// OCM7 expects "api_key", OCM8 "api-key". DTK picks between them from the
	// CM version; probing /console/version here would cost an extra round trip
	// on every trigger, so the OCM7 spelling is sent and the OCM8 one added as
	// a second header -- CM ignores whichever it does not recognise.
	(void)enrollment;
	return "api_key";
}

std::vector<std::string> CommonHeaders(const Enrollment &enrollment) {
	return {
		AuthHeaderName(enrollment) + ": " + enrollment.registrationCode,
		"api-key: " + enrollment.registrationCode,
		"Accept: application/json",
		"User-Agent: MD_Drive/3.0",
	};
}

// The CM release that introduced the /device-info endpoint. Older deployments
// answer the settings endpoint instead, so the version decides which one is
// asked -- without it a 404 from device-info is ambiguous: on a new CM it means
// "this drive is not enrolled", on an old one merely "no such endpoint".
constexpr const char *kDeviceInfoMinCmVersion = cm_enroll::kMinCmVersionForDeviceInfo;

} // namespace

// Dotted numeric compare, padded to four parts, equal counting as "at least" --
// the same shape as DTK's Utils::IsNewer(..., check_equal = true). A version
// that will not parse is treated as older, which routes to the settings
// endpoint every CM has.
bool IsVersionAtLeast(const std::string &version, const std::string &minimum) {
	auto parts = [](const std::string &value) {
		std::array<long, 4> out{ 0, 0, 0, 0 };
		size_t start = 0;
		for (size_t i = 0; i < out.size() && start <= value.size(); ++i) {
			const size_t dot = value.find('.', start);
			const std::string part = value.substr(start, dot == std::string::npos ? std::string::npos : dot - start);
			out[i] = part.empty() ? 0 : std::strtol(part.c_str(), nullptr, 10);
			if (dot == std::string::npos) {
				break;
			}
			start = dot + 1;
		}
		return out;
	};

	const auto lhs = parts(version);
	const auto rhs = parts(minimum);
	for (size_t i = 0; i < lhs.size(); ++i) {
		if (lhs[i] != rhs[i]) {
			return lhs[i] > rhs[i];
		}
	}
	return true; // equal counts as new enough
}

namespace {

// GET /console/version -- also the reachability probe: a CM that cannot be
// reached or does not answer with a version is one there is no point uploading
// to, and DTK stops here too rather than guessing.
bool GetCmVersion(const Enrollment &enrollment, std::string &version, std::string *errorMsg) {
	std::vector<std::string> headers = CommonHeaders(enrollment);
	headers.push_back("Content-Type: application/json; charset=utf-8");
	headers.push_back("Accept-Charset: utf-8, iso-8859-1");

	const HttpResult response = HttpRequest("GET", enrollment.url + "/console/version", headers, {}, 30);
	if (!response.transportOk) {
		if (errorMsg != nullptr) {
			*errorMsg = "CM is not reachable: " + response.error;
		}
		return false;
	}
	std::string parseErr;
	const json11::Json parsed = json11::Json::parse(response.body, parseErr);
	version = parseErr.empty() ? parsed["version"].string_value() : std::string();
	if (version.empty()) {
		LogError("[GetCmVersion] no version in reply (HTTP " + std::to_string(response.status) + "); body: " +
			(response.body.empty() ? std::string("<empty>") : response.body));
		if (errorMsg != nullptr) {
			*errorMsg = "CM did not report a version (HTTP " + std::to_string(response.status) + ").";
		}
		return false;
	}
	LogInfo("[GetCmVersion] CM version " + version);
	return true;
}

// Asks CM whether it knows this drive. Which endpoint answers that depends on
// the CM version, mirroring DTK's CheckDriveInstanceExist: newer deployments
// serve /device-info, older ones the /1/config settings endpoint. The local
// is_managed flag is never consulted -- CM's reply is what counts.
CmSyncTrigger CheckEnrolled(const Enrollment &enrollment, std::string *errorMsg) {
	if (enrollment.deploymentId.empty()) {
		LogError("[CheckEnrolled] no deployment id on the drive; cannot address CM");
		if (errorMsg != nullptr) {
			*errorMsg = "MetaDefender Drive is not enrolled (no deployment id on the drive).";
		}
		return CmSyncTrigger::NotEnrolled;
	}

	std::string cmVersion;
	if (!GetCmVersion(enrollment, cmVersion, errorMsg)) {
		return CmSyncTrigger::Unreachable;
	}

	const std::string endpoint = IsVersionAtLeast(cmVersion, kDeviceInfoMinCmVersion)
		? ("/console/" + enrollment.deploymentId + "/device-info")
		: ("/console/" + enrollment.deploymentId + "/1/config");

	std::vector<std::string> headers = CommonHeaders(enrollment);
	headers.push_back("Content-Type: application/json; charset=utf-8");
	headers.push_back("Accept-Charset: utf-8, iso-8859-1");

	LogInfo("[CheckEnrolled] GET " + enrollment.url + endpoint + " (chosen from CM version " + cmVersion + ")");
	const HttpResult response = HttpRequest("GET", enrollment.url + endpoint, headers, {}, 30);
	if (!response.transportOk) {
		LogError("[CheckEnrolled] transport failed: " + response.error);
		if (errorMsg != nullptr) {
			*errorMsg = "CM is not reachable: " + response.error;
		}
		return CmSyncTrigger::Unreachable;
	}
	if (response.status >= 200 && response.status < 300) {
		LogInfo("[CheckEnrolled] enrolled (HTTP " + std::to_string(response.status) + ")");
		return CmSyncTrigger::Triggered;
	}
	LogError("[CheckEnrolled] HTTP " + std::to_string(response.status) + "; body: " +
		(response.body.empty() ? std::string("<empty>") : response.body));
	if (errorMsg != nullptr) {
		// The endpoint was chosen from the version, so a 404 here really does
		// mean CM has no record of this drive rather than a missing route.
		*errorMsg = (response.status == 404)
			? ("MetaDefender Drive is not enrolled with this CM (" + cmVersion + ").")
			: ("CM rejected the enrollment check (HTTP " + std::to_string(response.status) + ").");
	}
	return (response.status == 404) ? CmSyncTrigger::NotEnrolled : CmSyncTrigger::Failed;
}

// PUT /console/{deployment_id}/report/scan/{reportId}, gzipped, tagged as a
// scanned-host-only report so CM files it under the host inventory.
bool UploadSummary(const Enrollment &enrollment, const std::string &reportId,
		const std::string &payload, std::string *errorMsg) {
	const std::string url = enrollment.url + "/console/" + enrollment.deploymentId + "/report/scan/" + reportId;

	std::vector<std::string> headers = CommonHeaders(enrollment);
	headers.push_back("Content-Type: application/x-gzip");
	headers.push_back("Accept-Charset: utf-8, iso-8859-1");
	headers.push_back("XF-Report-Type: pdf,txt");
	headers.push_back("XF-Report-Kind: scanned_host_only");
	// DTK also sends "version" and "serial_number" headers, sourced from
	// MDDrivePhysicalDisk (the installed package version and the USB hardware
	// serial). Neither is reachable from this DLL, which only sees the drive's
	// filesystem, so both are omitted -- the report identifies its hosts by the
	// machine_uuid inside the payload rather than by these headers.

	// 900s matches DTK's CURLOPT_TIMEOUT for report uploads.
	LogInfo("[UploadSummary] PUT " + url + " (" + std::to_string(payload.size()) + " gzip bytes)");
	const HttpResult response = HttpRequest("PUT", url, headers, payload, 900);
	if (!response.transportOk) {
		LogError("[UploadSummary] transport failed: " + response.error);
		if (errorMsg != nullptr) {
			*errorMsg = response.error;
		}
		return false;
	}
	if (response.status < 200 || response.status >= 300) {
		LogError("[UploadSummary] CM returned HTTP " + std::to_string(response.status) + "; body: " +
			(response.body.empty() ? std::string("<empty>") : response.body));
		if (errorMsg != nullptr) {
			*errorMsg = "CM returned HTTP " + std::to_string(response.status) +
				(response.body.empty() ? std::string() : (": " + response.body));
		}
		return false;
	}
	// A 2xx is the only thing this code treats as success, so record what CM actually said: an
	// accepted-but-ignored upload (the FD-7431 symptom) looks identical from the status alone.
	LogInfo("[UploadSummary] CM accepted with HTTP " + std::to_string(response.status) + "; body: " +
		(response.body.empty() ? std::string("<empty>") : response.body));
	return true;
}

// ---------------------------------------------------------------------------
// Worker
// ---------------------------------------------------------------------------

void RunSync(Enrollment enrollment, std::vector<fs::path> reports) {
	SyncState state;
	state.state = "running";
	state.managed = true;
	state.enrolled = true;
	state.reportsTotal = static_cast<int>(reports.size());
	state.startedAt = NowMs();
	SetState(state);

	json11::Json::array parsed;
	// Paths behind the accepted reports, kept so they can be marked once the upload succeeds.
	std::vector<fs::path> acceptedPaths;
	for (const fs::path &path : reports) {
		const auto report = ReadJsonFile(path);
		// machine_uuid is what CM keys a scanned host on; without it the entry
		// cannot be filed, so the report is counted as failed rather than sent.
		if (!report.has_value() || (*report)["machine_uuid"].string_value().empty()) {
			LogWarn(std::string("[RunSync] skipping ") + path.filename().string() + ": " +
				(report.has_value() ? "no machine_uuid" : "unreadable or invalid JSON"));
			++state.reportsFailed;
			SetState(state);
			continue;
		}
		parsed.push_back(*report);
		acceptedPaths.push_back(path);
	}

	if (parsed.empty()) {
		LogError("[RunSync] none of the " + std::to_string(reports.size()) +
			" gathered report(s) could be used; nothing sent");
		state.state = "failed";
		state.percentage = 100.0;
		state.message = "No valid device-info report could be read.";
		state.finishedAt = NowMs();
		SetState(state);
		std::lock_guard<std::mutex> lock(g_stateMutex);
		g_running = false;
		return;
	}

	const json11::Json::array hosts = DeduplicateReports(parsed);
	const std::string body = json11::Json(json11::Json::object{ { "scanned_hosts", hosts } }).dump();
	const std::string reportId = "device_info_report_summary_" + std::to_string(NowMs()) + ".json.gz";
	LogInfo("[RunSync] " + std::to_string(parsed.size()) + " report(s) parsed, " +
		std::to_string(hosts.size()) + " host(s) after dedup, body " + std::to_string(body.size()) +
		" bytes, report id " + reportId);
	if (hosts.empty()) {
		// Deduplication returning nothing would send CM an empty scanned_hosts array, which it
		// accepts with a 2xx while filing nothing -- exactly the "all good but CM is empty" case.
		LogError("[RunSync] dedup produced 0 hosts; CM would accept an empty payload and show nothing");
	}

	std::string uploadError;
	std::string payload;
	bool ok = GzipCompress(body, payload, &uploadError);
	if (ok) {
		ok = UploadSummary(enrollment, reportId, payload, &uploadError);
	}

	state.percentage = 100.0;
	state.finishedAt = NowMs();
	if (ok) {
		state.state = "succeeded";
		state.reportsSent = static_cast<int>(parsed.size());
		state.message = "Device info synchronization completed.";
		LogInfo("[RunSync] succeeded: " + std::to_string(state.reportsSent) + " report(s) sent as " + reportId);
		// FD-7431: retire every report that went into this payload -- dedup winners and the
		// duplicates they superseded alike -- so the next trigger does not send them again. Only on
		// success: if the upload failed, all of them are left as they were and the whole batch is
		// retried, rather than letting a stale duplicate resurface later without the newer report
		// that had superseded it. Same reasoning as DTK's all_chunks_ok gate.
		//
		// How they are retired depends on settings.json reports.remove_report_after_sync:
		//   true  -> delete the report, as DTK does after a successful upload. Nothing is left to
		//            skip, so no marker is written.
		//   false -> keep the report and record a tmp/<stem> marker, which both this DLL and DTK
		//            treat as "already synced".
		// Either way only acceptedPaths is touched: reports that failed to parse, that arrived after
		// this batch was gathered, or that belong to any other folder are left alone.
		const fs::path deviceInfoDir = DeviceInfoDir();
		if (deviceInfoDir.empty()) {
			LogError("[RunSync] cannot retire synced reports: no drive root");
		} else if (enrollment.removeReportAfterSync) {
			for (const fs::path &path : acceptedPaths) {
				RemoveSyncedReport(path);
			}
			LogInfo("[RunSync] remove_report_after_sync=true: deleted " +
				std::to_string(acceptedPaths.size()) + " synced report(s)");
		} else {
			for (const fs::path &path : acceptedPaths) {
				MarkReportProcessed(deviceInfoDir, path);
			}
			LogInfo("[RunSync] marked " + std::to_string(acceptedPaths.size()) + " report(s) as synced under " +
				(deviceInfoDir / "tmp").string());
		}
	} else {
		state.state = "failed";
		state.reportsFailed += static_cast<int>(parsed.size());
		state.message = uploadError;
		LogError("[RunSync] failed: " + uploadError);
	}
	SetState(state);

	std::lock_guard<std::mutex> lock(g_stateMutex);
	g_running = false;
}

} // namespace

CmSyncTrigger TriggerDeviceInfoSync(std::string *errorMsg) {
	LogInfo("[TriggerDeviceInfoSync] requested");
	{
		std::lock_guard<std::mutex> lock(g_stateMutex);
		if (g_running) {
			LogWarn("[TriggerDeviceInfoSync] refused: a synchronization is already running");
			if (errorMsg != nullptr) {
				*errorMsg = "A device info synchronization is already running.";
			}
			return CmSyncTrigger::AlreadyRunning;
		}
	}

	Enrollment enrollment;
	if (!LoadEnrollment(DriveRoot(), enrollment)) {
		SyncState state;
		state.message = "MetaDefender Drive Is Not Managed.";
		SetState(state);
		if (errorMsg != nullptr) {
			*errorMsg = state.message;
		}
		return CmSyncTrigger::NotManaged;
	}

	// Reports are gathered before the enrollment round trip so an empty drive
	// answers immediately instead of waiting on the network.
	std::vector<fs::path> reports = CollectDeviceInfoReports();
	LogInfo("[TriggerDeviceInfoSync] " + std::to_string(reports.size()) + " device-info report(s) gathered");
	if (reports.empty()) {
		SyncState state;
		state.managed = true;
		state.message = "No device info report to synchronize.";
		SetState(state);
		if (errorMsg != nullptr) {
			*errorMsg = state.message;
		}
		return CmSyncTrigger::NoReports;
	}

	std::string checkError;
	const CmSyncTrigger enrolled = CheckEnrolled(enrollment, &checkError);
	if (enrolled != CmSyncTrigger::Triggered) {
		LogError("[TriggerDeviceInfoSync] enrollment check failed: " +
			(checkError.empty() ? std::string("<no detail>") : checkError));
		SyncState state;
		state.managed = true;
		state.message = checkError;
		SetState(state);
		if (errorMsg != nullptr) {
			*errorMsg = checkError;
		}
		return enrolled;
	}

	{
		std::lock_guard<std::mutex> lock(g_stateMutex);
		if (g_running) {
			if (errorMsg != nullptr) {
				*errorMsg = "A device info synchronization is already running.";
			}
			return CmSyncTrigger::AlreadyRunning;
		}
		g_running = true;
	}

	// Detached: the upload can take minutes and the caller polls for progress
	// rather than blocking. g_running gates a second trigger until it finishes.
	LogInfo("[TriggerDeviceInfoSync] enrollment confirmed; starting upload worker");
	std::thread(RunSync, std::move(enrollment), std::move(reports)).detach();
	return CmSyncTrigger::Triggered;
}

std::string GetDeviceInfoSyncStatusJson() {
	SyncState snapshot;
	{
		std::lock_guard<std::mutex> lock(g_stateMutex);
		snapshot = g_state;
	}
	return json11::Json(json11::Json::object{
		{ "state", snapshot.state },
		{ "managed", snapshot.managed },
		{ "enrolled", snapshot.enrolled },
		{ "percentage", snapshot.percentage },
		{ "reports_total", snapshot.reportsTotal },
		{ "reports_sent", snapshot.reportsSent },
		{ "reports_failed", snapshot.reportsFailed },
		{ "message", snapshot.message },
		{ "started_at", static_cast<double>(snapshot.startedAt) },
		{ "finished_at", static_cast<double>(snapshot.finishedAt) },
	}).dump();
}

} // namespace MetadefenderDriveShared
