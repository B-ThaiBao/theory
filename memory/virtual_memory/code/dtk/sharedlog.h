#pragma once
// FD-7431: diagnostic log for this DLL.
//
// The CM sync path reported its outcome only through SyncState, which the caller polls and
// which collapses everything into one message string. A run could therefore report
// "succeeded" while CM showed nothing, leaving no record of the URL that was used, the HTTP
// status, what CM replied, or how many reports were actually gathered. This writes those
// facts to a file on the drive:
//
//   <drive root>\tools\state\logs\MetaDefenderDriveShared.log
//
// That folder is deliberate: the support package already collects tools\state\logs, so a
// failure reproduced on a customer machine arrives with this evidence attached.
//
// Three rules, because a diagnostic aid must never break the thing it observes:
//   - it never throws (every failure to log is swallowed),
//   - it never logs the registration code (see Mask),
//   - it caps its own size, since the drive may already be short of space.

#include <windows.h>

#include <chrono>
#include <cstdint>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string>

namespace MetadefenderDriveShared {
namespace logging {

namespace fs = std::filesystem;

enum class Level { Info, Warn, Error };

inline const char *LevelName(Level level) {
	switch (level) {
	case Level::Warn:
		return "warn";
	case Level::Error:
		return "error";
	case Level::Info:
	default:
		return "info";
	}
}

// Root of the volume this DLL was loaded from -- the drive, not the host's system disk.
// Same module-address trick as cmsync.cpp's DriveRoot(), for the same reason: MDDS_*
// callers (MDE, Kiosk) run from C:\ while this DLL ships on the drive, so asking for the
// host process's path would point at the wrong volume.
inline fs::path ModuleRoot() {
	HMODULE self = nullptr;
	if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
			reinterpret_cast<LPCWSTR>(&ModuleRoot), &self) == 0 || self == nullptr) {
		return {};
	}
	wchar_t buffer[MAX_PATH]{};
	const DWORD length = GetModuleFileNameW(self, buffer, static_cast<DWORD>(std::size(buffer)));
	if (length == 0 || length >= std::size(buffer)) {
		return {};
	}
	return fs::path(buffer).root_path();
}

inline fs::path LogFilePath() {
	const fs::path root = ModuleRoot();
	if (root.empty()) {
		return {};
	}
	return root / "tools" / "state" / "logs" / "MetaDefenderDriveShared.log";
}

inline std::mutex &Mutex() {
	static std::mutex mutex;
	return mutex;
}

// UTC, second resolution, matching the shape DTK's own log lines use so the two can be read
// side by side when a sync is traced across both.
inline std::string Timestamp() {
	const auto now = std::chrono::system_clock::now();
	const std::time_t seconds = std::chrono::system_clock::to_time_t(now);
	std::tm utc{};
	if (gmtime_s(&utc, &seconds) != 0) {
		return "0000-00-00T00:00:00Z";
	}
	char buffer[32]{};
	if (std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%SZ", &utc) == 0) {
		return "0000-00-00T00:00:00Z";
	}
	return std::string(buffer);
}

// Past the cap the current file becomes .1, replacing any previous .1, so at most two files
// of kMaxBytes ever survive. The drive is the same volume the support package and reports
// compete for (see FD-7555), so an unbounded log here would be a liability.
inline void RotateIfNeeded(const fs::path &path) {
	constexpr std::uintmax_t kMaxBytes = 2ULL * 1024 * 1024;
	std::error_code ec;
	const std::uintmax_t size = fs::file_size(path, ec);
	if (ec || size < kMaxBytes) {
		return;
	}
	fs::path previous = path;
	previous += ".1";
	fs::remove(previous, ec);
	fs::rename(path, previous, ec);
}

inline void Write(Level level, const std::string &message) {
	try {
		const fs::path path = LogFilePath();
		if (path.empty()) {
			return;
		}
		std::lock_guard<std::mutex> lock(Mutex());
		std::error_code ec;
		fs::create_directories(path.parent_path(), ec);
		RotateIfNeeded(path);
		std::ofstream out(path, std::ios::app | std::ios::binary);
		if (!out) {
			return;
		}
		out << Timestamp() << " [" << LevelName(level) << "] " << message << "\n";
	} catch (...) {
		// Deliberately silent: losing a log line must never fail a sync.
	}
}

// The registration code is a credential. Log only enough to tell two codes apart and to spot
// the common configuration mistakes -- an empty value, or one with stray whitespace.
inline std::string Mask(const std::string &secret) {
	if (secret.empty()) {
		return "<empty>";
	}
	const std::string length = " (len " + std::to_string(secret.size()) + ")";
	if (secret.size() <= 4) {
		return "***" + length;
	}
	return "***" + secret.substr(secret.size() - 4) + length;
}

} // namespace logging
} // namespace MetadefenderDriveShared
