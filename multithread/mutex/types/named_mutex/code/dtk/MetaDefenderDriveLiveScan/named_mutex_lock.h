#pragma once

#include <windows.h>

// A named mutex held for this object's lifetime; acquired() is false when the wait timed out.
class NamedMutexLock {
public:
	NamedMutexLock(const wchar_t *name, DWORD timeout_ms) {
		_h = CreateMutexW(nullptr, FALSE, name);
		if (!_h)
			return;
		const DWORD r = WaitForSingleObject(_h, timeout_ms);
		_locked = (r == WAIT_OBJECT_0 || r == WAIT_ABANDONED);
	}
	~NamedMutexLock() {
		if (_locked)
			ReleaseMutex(_h);
		if (_h)
			CloseHandle(_h);
	}
	bool acquired() const { return _locked; }
	NamedMutexLock(const NamedMutexLock &) = delete;
	NamedMutexLock &operator=(const NamedMutexLock &) = delete;

private:
	HANDLE _h = nullptr;
	bool _locked = false;
};
