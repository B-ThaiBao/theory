#pragma once

#include "named_mutex_lock.h"

#include <windows.h>

#include <optional>
#include <string>

class SplashWindow;

// FD-8135: applies the drive's mdd_ignition.ini and syncs its In-Session settings with Central
// Management (through MetadefenderDriveShared.dll in tools\CTR) before the In-Session UI starts.
class IgnitionRunner {
public:
	// Takes the drive's apply lock first thing, so a second launch waits here (10 minutes at most)
	// until the cold start has applied the file, rather than start the In-Session UI ahead of it.
	explicit IgnitionRunner(const std::wstring &driveRoot);
	~IgnitionRunner();
	IgnitionRunner(const IgnitionRunner &) = delete;
	IgnitionRunner &operator=(const IgnitionRunner &) = delete;

	// Cold start only. Does nothing for a step the drive's DLL predates.
	void Run(SplashWindow &splash);

	// Lets the next launch go on; the destructor calls it too.
	void FinishApply();

private:
	bool ApplyFile(SplashWindow &splash, std::wstring &summary);
	void SyncSettings(SplashWindow &splash);

	std::wstring driveRoot_;
	std::optional<NamedMutexLock> applyLock_;
	HMODULE shared_ = nullptr;
};
