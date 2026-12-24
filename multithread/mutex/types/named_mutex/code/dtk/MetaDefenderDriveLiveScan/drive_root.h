#pragma once

#include <cstdint>
#include <cwctype>
#include <string>

/* FD-8431 (R1): the drive root the launcher works from, taken from its own path, never from the current directory.
 * A drive letter gives the volume's root, as before. A UNC path (\\server\share\..., started from a shared drive) or a
 * volume path with no letter has no volume root to take, but the launcher sits at the drive's root, so its own folder
 * is the root. The \\?\ and \\?\UNC\ prefixes of a long path are dropped. */
namespace drive_root {

// The drive root, with a trailing backslash, of the launcher at `modulePath`; empty when the path has no folder.
inline std::wstring Of(std::wstring modulePath) {
	static const std::wstring kLongUnc = L"\\\\?\\UNC\\";
	static const std::wstring kLong = L"\\\\?\\";
	if (modulePath.compare(0, kLongUnc.size(), kLongUnc) == 0)
		modulePath = L"\\\\" + modulePath.substr(kLongUnc.size());
	else if (modulePath.compare(0, kLong.size(), kLong) == 0 && modulePath.size() >= kLong.size() + 2 &&
			 modulePath[kLong.size() + 1] == L':')
		modulePath = modulePath.substr(kLong.size());

	if (modulePath.size() >= 2 && modulePath[1] == L':' && std::iswalpha(modulePath[0]))
		return modulePath.substr(0, 2) + L"\\";

	const size_t lastSlash = modulePath.find_last_of(L'\\');
	if (lastSlash == std::wstring::npos || lastSlash == 0)
		return {};
	return modulePath.substr(0, lastSlash + 1);
}

/* What tells this drive's named objects (the launcher and ignition mutexes) from another drive's: the drive letter, as
 * before, or for any other root a hash of it, case-insensitive. A kernel object name takes no backslash after Local\. */
inline std::wstring Key(const std::wstring &root) {
	if (root.size() >= 2 && root[1] == L':')
		return root.substr(0, 1);
	uint64_t hash = 14695981039346656037ull; // FNV-1a
	for (const wchar_t c : root) {
		hash ^= static_cast<uint64_t>(std::towlower(c));
		hash *= 1099511628211ull;
	}
	static const wchar_t kHex[] = L"0123456789abcdef";
	std::wstring key = L"P";
	for (int shift = 60; shift >= 0; shift -= 4)
		key += kHex[(hash >> shift) & 0xf];
	return key;
}

} // namespace drive_root
