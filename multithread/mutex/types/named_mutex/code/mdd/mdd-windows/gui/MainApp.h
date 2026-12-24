#pragma once

#include "resource.h"

#include <codecvt>
#include <cctype>
#include <iostream>
#include <cstdio>

#include "../../xplat/utils/Logging.h"
#include "../../xplat/utils/FilesystemUtils.h"
#include "../../xplat/utils/OsUtils.h"
#include "../../xplat/utils/os_spec/WinUtils.h"
#include "GuiUtils.h"

using namespace std;

// #define FREEZE_TEST_LIMIT_MS 100			// If defined will break when time duration (in ms) is exceeded for processing GUI message loop

const COLORREF __alertRed{ RGB(0xFF, 0xD0, 0xD0) };
const COLORREF __infectedRed{ RGB(0xD2, 0x00, 0x00) };
const COLORREF __alertOrange{ RGB(255, 120, 0) };
const COLORREF __okGreen{ RGB(110, 191, 114) };

class ThisApp : public CAppModule
{
public:
	enum class Colors { backgroundColor, headerTextColor, subHeaderTextColor, textColor };
	
	unordered_map<Colors, COLORREF> _colors{
		{ Colors::backgroundColor, RGB(255, 255, 255) },
		{ Colors::headerTextColor, RGB(38, 114, 251) },
		{ Colors::subHeaderTextColor, RGB(94, 110, 111) },
		{ Colors::textColor, RGB(0, 0, 0) },
	};

	static const uint32_t WM_USER_GLOBAL = WM_USER;
	static const uint32_t WM_USER_LOCAL = WM_USER + 0x100;
	static const map<string, uint32_t> _userWmMap;

	static map<string, uint32_t> UserWmMapInit()
	{
		return { { "show_scan_result", WM_USER_GLOBAL + 1 },
				 { "show_scan_queue", WM_USER_GLOBAL + 2 },
				 { "show_settings", WM_USER_GLOBAL + 3 },
				 { "show_vulnerability", WM_USER_GLOBAL + 4 },
				 { "update_vulnerability_count", WM_USER_GLOBAL + 5 },
				 { "show_compliance", WM_USER_GLOBAL + 6 },
				 { "update_compliance_count", WM_USER_GLOBAL + 7 },
				 { "show_cleanup", WM_USER_GLOBAL + 8 },
				 { "do_custom_scan", WM_USER_GLOBAL + 9 },
				 { "do_quick_scan", WM_USER_GLOBAL + 10 },
				 { "pause_scan", WM_USER_GLOBAL + 11 },
				 { "cancel_scan", WM_USER_GLOBAL + 12 },
				 { "volume_init", WM_USER_GLOBAL + 13 },
				 { "volume_inserted", WM_USER_GLOBAL + 14 },
				 { "volume_removed", WM_USER_GLOBAL + 15 },
				 { "update_settings", WM_USER_GLOBAL + 16},
				 { "show_volume_options", WM_USER_GLOBAL + 17 }
		};
	}

	static void PostMessage(string msgId, wstring msg)
	{
		__theApp._pMainWnd->PostMessage(_userWmMap.at(msgId), reinterpret_cast<WPARAM>(new wstring(msg)), 0);
	}

	static void PostMessage(string msgId, string msg) { PostMessage(msgId, string_cast<wstring>(msg)); }

	bool _isOnDemand;
	bool _isElevated;
	bool _isPremium;
	bool _isBlocking;
	HANDLE _hIsRunningMutex;
	bool _bIsAlreadyRunning;
	ofstream _logging;
	string _globalConfigFile;
	string _tempConfigFile;
	
	_CrtMemState memState;

	ULONG_PTR _gdiplusToken;
	CWindow* _pMainWnd;
	wstring _appName = L"MetaDefender Drive Creator 3.15.0";

	void SetAppName(wstring appName) { _appName = appName; }

	std::string GetLocalizationString(std::string key)
	{
		static map<string, string> strings = {
			{"", ""}
		};

		if (strings.count(key) <= 0)
			return key;

		return strings.at(key);
	}

	std::wstring GetLocalizationString(std::wstring wkey)
	{
		return string_cast<std::wstring>(GetLocalizationString(string_cast<std::string>(wkey)));
	}

	int MessageBox(const wchar_t* lpszText, UINT nType = MB_OK | MB_APPLMODAL)
	{
		if (_pMainWnd != NULL && _pMainWnd->operator HWND() != NULL)
			return _pMainWnd->MessageBox(lpszText, _appName.c_str(), nType);
		else
			return ::MessageBox(NULL, lpszText, _appName.c_str(), nType);
	}

	int Message(const char* key, UINT nType = MB_OK | MB_APPLMODAL)
	{
		int ret;
		auto text = GetLocalizationString(string_cast<wstring>(key));
		traceJson("Showing message", key);

		if (_pMainWnd != NULL && _pMainWnd->operator HWND() != NULL)
			ret = _pMainWnd->MessageBox(text.c_str(), _appName.c_str(), nType);
		else
			ret = ::MessageBox(NULL, text.c_str(), _appName.c_str(), nType);

		traceJson("Closing message", ret);
		return ret;
	}

	const wchar_t* GetAppName()
	{
		return _appName.c_str();
	}

	static void SetFont(vector<CWindow> windows, CFont& font) {	SetFont(windows, static_cast<HFONT>(font)); }
	static void SetDlgItemsFont(CWindow dlg, vector<uint16_t> items, CFont& font) { SetDlgItemsFont(dlg, items, static_cast<HFONT>(font)); }

	static void SetFont(vector<CWindow> windows, CFontHandle font)
	{
		for (auto i : windows)
			i.SetFont(font);
	}

	static void SetDlgItemsFont(CWindow dlg, vector<uint16_t> items, CFontHandle font)
	{
		for (auto i : items)
			dlg.GetDlgItem(i).SetFont(font);
	}

	static void EnableDlgItems(CWindow dlg, vector<uint16_t> items, bool b)
	{
		for (auto i : items)
			dlg.GetDlgItem(i).EnableWindow(b);
	}

	static void EnableWindows(vector<CWindow> items, bool b)
	{
		for (auto i : items)
			i.EnableWindow(b);
	}

	class MyLoop : public CMessageLoop
	{
		virtual BOOL OnIdle(int nIdleCount) override
		{
			bool run = false;	// don't continue
			for (int i = 0; i < m_aIdleHandler.GetSize(); i++)
			{
				CIdleHandler* pIdleHandler = m_aIdleHandler[i];
				if (pIdleHandler != NULL)
					run |= static_cast<bool>(pIdleHandler->OnIdle());
			}

			return (BOOL) run;
		}

	} _theLoop;

	void NotifiedSettingsChanged(bool)
	{
		if (_pMainWnd != nullptr && _pMainWnd->IsWindow())
			_pMainWnd->PostMessage(_userWmMap.at("update_settings"), 0, 0);
	}

	bool PreInit(int& nRet);

	int Run(LPTSTR /*lpstrCmdLine*/ = NULL, int nCmdShow = SW_SHOWDEFAULT);

	void SetLogging()
	{
		auto loggingFile = "MetaDefender-Drive-Creator.log";
		_logging.open(string_cast<wstring>(loggingFile), ofstream::app);
		SetLogStream(_logging);
		SetLogLevel(LogLevel::trace);
		SetLogLevel(GetStartingLoggingLevel()); // if valid override with startup
	}

	DWORD InitInstance(HINSTANCE hInstance);
	
	void TermInstance();

	int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE /*hPrevInstance*/, LPTSTR lpstrCmdLine, int nCmdShow)
	{
		__theApp._cmdline = lpstrCmdLine;
		int nRet = 0;
		if (!PreInit(nRet))
			return nRet;

		if ((nRet = InitInstance(hInstance)) != 0)
			return nRet;

		nRet = Run(lpstrCmdLine, nCmdShow);

		TermInstance();

		return nRet;
	}

	void SetClipboard(wstring s)
	{
		if (!::IsWindow(*_pMainWnd))
			return;

		if (OpenClipboard(*_pMainWnd) != FALSE)
		{
			if (EmptyClipboard() != FALSE)
				SetClipboardData(CF_UNICODETEXT, static_cast<HANDLE>(CreateAtomicString(s)));
			CloseClipboard();
		}
	}

	HGLOBAL CreateAtomicString(wstring s)
	{
		auto h = GlobalAlloc(GMEM_MOVEABLE | GMEM_DDESHARE, (s.length() + 1) * sizeof(wchar_t));
		wcscpy(static_cast<wchar_t*>(GlobalLock(h)), s.c_str());
		GlobalUnlock(h);
		return h;
	}

	bool HandleAlreadyRunning(void)
	{
		SECURITY_DESCRIPTOR sd = { 0 };
		InitializeSecurityDescriptor(&sd, SECURITY_DESCRIPTOR_REVISION);
		SetSecurityDescriptorDacl(&sd, TRUE, 0, FALSE);

		SECURITY_ATTRIBUTES sa = { 0 };
		sa.nLength = sizeof(SECURITY_ATTRIBUTES);
		sa.lpSecurityDescriptor = &sd;

		wstring sAppIpc = L"Global\\MetaDefenderClient";
		wstring sAppRunning = sAppIpc + L"Running";

		_hIsRunningMutex = ::CreateMutex(&sa, FALSE, sAppRunning.c_str());

		// There can be only one
		_bIsAlreadyRunning = ( GetLastError() == ERROR_ALREADY_EXISTS );

		if (_bIsAlreadyRunning) {
			CloseHandle(_hIsRunningMutex);
			return true;
		}

		return false;
	}

	void DefaultOpen(wstring toOpen, bool useExplorer = false)
	{
		if (useExplorer) {
			wstring args = L"/select,\"" + toOpen + L"\"";
			ShellExecute(NULL, L"open", L"explorer.exe", args.c_str(), NULL, SW_NORMAL);
		}
		else {
			ShellExecute(NULL, L"open", toOpen.c_str(), NULL, NULL, SW_NORMAL);
		}
	}

	void SetMemCheckPoint() { _CrtMemCheckpoint(&memState); }
	
	void Exit(int code)
	{
		if (code == 0)
			::TerminateProcess(::GetCurrentProcess(), 0);		// for now successful close just exits; ExitProcess results in warning

		if (__theApp._pMainWnd != nullptr)
			__theApp._pMainWnd->DestroyWindow();
		PostQuitMessage(code);
	}

	wstring _cmdline;

	static void GzipDeflate(uint32_t blockSize, std::function<bool(std::vector<uint8_t>, std::string)> sendBytes, std::function<std::pair<bool, uint8_t>()> getByte)
	{
		using namespace std;

		vector<uint8_t> buffer;
		buffer.resize(blockSize);
		auto len = buffer.size();

		z_stream strm;
		strm.next_in = 0;
		strm.avail_in = Z_NULL;
		strm.next_out = static_cast<Bytef*>(&buffer.front());
		strm.avail_out = buffer.size();
		strm.zalloc = [](void*, unsigned n, unsigned m) -> void * { return calloc(n, m); };
		strm.zfree = [](void*, void *p) -> void { free(p); };

		auto ret = inflateInit2(&strm, 15 + 16);
		if (ret != Z_OK) {
			buffer.resize(0);
			sendBytes(buffer, strm.msg);
			return;
		}

		bool eof = false;
		while (!eof)
		{
			buffer.resize(blockSize);

			strm.next_out = static_cast<Bytef*>(&buffer.front());
			strm.avail_out = buffer.size();

			do {
				auto byte = getByte();

				uint8_t in[1];
				eof = !byte.first;
				in[0] = byte.second;

				if (eof)
					break;

				strm.next_in = static_cast<Bytef*>(in);
				strm.avail_in = 1;

				ret = inflate(&strm, Z_NO_FLUSH);

				if (ret == Z_STREAM_END) {
					inflateReset(&strm);
				}
				else if (ret != Z_OK) {
					buffer.resize(0);
					sendBytes(buffer, strm.msg);
					return;
				}
			} while (strm.avail_out);

			buffer.resize(len - strm.avail_out);

			if (buffer.size() <= 0 || !sendBytes(buffer, ""))		// empty string means no error
				return;		// end early by callback lamda
		}
	}

	const char* _approvedDrives = R"END(
[
	{
		"BytesPerSector": 512,
		"Capabilities": [
			3,
			4,
			7
		],
		"CapabilityDescriptions": [
			"Random Access",
			"Supports Writing",
			"Supports Removable Media"
		],
		"FriendlyName": "SanDisk Extreme USB Device",
		"InterfaceType": "USB",
		"MediaLoaded": true,
		"MediaType": "Removable Media",
		"Model": "SanDisk Extreme USB Device",
		"SectorsPerTrack": 63,
		"Size": 62742435840,
		"TotalCylinders": 7628,
		"TotalHeads": 255,
		"TotalSectors": 122543820,
		"TotalTracks": 1945140,
		"TracksPerCylinder": 255
	},
	{
		"BytesPerSector": 512,
		"Capabilities": [
			3,
			4,
			7
		],
		"CapabilityDescriptions": [
			"Random Access",
			"Supports Writing",
			"Supports Removable Media"
		],
		"FriendlyName": "Kanguru FlashTrust USB Device",
		"InterfaceType": "USB",
		"MediaLoaded": true,
		"MediaType": "Removable Media",
		"Model": "Kanguru FlashTrust USB Device",
		"SectorsPerTrack": 63,
		"Size": 61903457280,
		"TotalCylinders": 7526,
		"TotalHeads": 255,
		"TotalSectors": 120905190,
		"TotalTracks": 1919130,
		"TracksPerCylinder": 255
	},
	{
		"BytesPerSector": 512,
		"Capabilities": [
			3,
			4,
			7
		],
		"CapabilityDescriptions": [
			"Random Access",
			"Supports Writing",
			"Supports Removable Media"
		],
		"FriendlyName": "Kanguru SS3 USB Device",
		"InterfaceType": "USB",
		"MediaLoaded": true,
		"MediaType": "Removable Media",
		"Model": "Kanguru SS3 USB Device",
		"SectorsPerTrack": 63,
		"Size": 61952808960,
		"TotalCylinders": 7532,
		"TotalHeads": 255,
		"TotalSectors": 121001580,
		"TotalTracks": 1920660,
		"TracksPerCylinder": 255
	},
	{
		"BytesPerSector": 512,
		"Capabilities": [
			3,
			4,
			7
		],
		"CapabilityDescriptions": [
			"Random Access",
			"Supports Writing",
			"Supports Removable Media"
		],
		"FriendlyName": "Kanguru FlashTrust USB Device",
		"InterfaceType": "USB",
		"MediaLoaded": true,
		"MediaType": "Removable Media",
		"Model": "Kanguru FlashTrust USB Device",
		"SectorsPerTrack": 63,
		"Size": 32210196480,
		"TotalCylinders": 3916,
		"TotalHeads": 255,
		"TotalSectors": 62910540,
		"TotalTracks": 998580,
		"TracksPerCylinder": 255
	},
	{
		"BytesPerSector": 512,
		"Capabilities": [
			3,
			4,
			7
		],
		"CapabilityDescriptions": [
			"Random Access",
			"Supports Writing",
			"Supports Removable Media"
		],
		"FriendlyName": "Kanguru FlashTrust USB Device",
		"InterfaceType": "USB",
		"MediaLoaded": true,
		"MediaType": "Removable Media",
		"Model": "Kanguru FlashTrust USB Device",
		"SectorsPerTrack": 63,
		"Size": 32243097600,
		"TotalCylinders": 3920,
		"TotalHeads": 255,
		"TotalSectors": 62974800,
		"TotalTracks": 999600,
		"TracksPerCylinder": 255
	},
	{
		"BytesPerSector": 512,
		"Capabilities": [
			3,
			4,
			7
		],
		"CapabilityDescriptions": [
			"Random Access",
			"Supports Writing",
			"Supports Removable Media"
		],
		"InterfaceType": "USB",
		"MediaLoaded": true,
		"MediaType": "Removable Media",
		"Model": "Kanguru FlashTrust USB Device",
		"SectorsPerTrack": 63,
		"Size": 64486195200,
		"TotalCylinders": 7840,
		"TotalHeads": 255,
		"TotalSectors": 125949600,
		"TotalTracks": 1999200,
		"TracksPerCylinder": 255
	},
	{
		"BytesPerSector": 512,
		"Capabilities": [3, 4, 7],
		"CapabilityDescriptions": ["Random Access", "Supports Writing", "Supports Removable Media"],
		"FriendlyName": "Kanguru Flash Trust USB Device",
		"InterfaceType": "USB",
		"MediaLoaded": true,
		"MediaType": "Removable Media",
		"Model": "Kanguru Flash Trust USB Device",
		"SectorsPerTrack": 63,
		"Size": 61903457280,
		"TotalCylinders": 7526,
		"TotalHeads": 255,
		"TotalSectors": 120905190,
		"TotalTracks": 1919130,
		"TracksPerCylinder": 255
	},
	{
		"BytesPerSector": 512,
		"Capabilities": [3, 4, 7],
		"CapabilityDescriptions": ["Random Access", "Supports Writing", "Supports Removable Media"],
		"FriendlyName": "USB3.0 FLASH DRIVE USB Device",
		"InterfaceType": "USB",
		"MediaLoaded": true,
		"MediaType": "Removable Media",
		"Model": "USB3.0 FLASH DRIVE USB Device",
		"SectorsPerTrack": 63,
		"Size": 31001080320,
		"TotalCylinders": 3769,
		"TotalHeads": 255,
		"TotalSectors": 60548985,
		"TotalTracks": 961095,
		"TracksPerCylinder": 255
	}
]
)END";

} __theApp;

// This needs to be accessable by every page in the app
class Images
{
public:
	enum class App { smallIcon = ICON_SMALL, bigIcon = ICON_BIG };
	//enum class Pixel16 { ok, cancel, skipped, fire, usbFolder, processes, rescan, usbSecure, summary, infected, exported, play, pause, repeated_threats, ip_scan, vulnerableProduct, appCleanup, agentstate, rtp, firewallstate, scan, update };
	enum class Pixel32 { clean, infected, abort, upToDate, notUpToDate, info, warning, scanAll, renameDelete, copyToUSB, browseFile };

	Images()
	{
		_dpi = GetDpi(GetActiveWindow());

		uint32_t largeSize = 32;		// 96 dpi or less 
		uint32_t smallSize = 16;

		if (_dpi >= 192) {
			largeSize = 64;
			smallSize = 32;
		}
		else if (_dpi < 192 && _dpi >= 144) {
			largeSize = 48;
			smallSize = 32;
		}
		else if (_dpi < 144 && _dpi >= 120) {
			largeSize = 40;
			smallSize = 32;
		}

		_bigIcon.LoadIcon(MAKEINTRESOURCE(IDR_MAINFRAME), largeSize, largeSize, 0);
		_smallIcon.LoadIcon(MAKEINTRESOURCE(IDR_MAINFRAME), smallSize, smallSize, 0);

		//MakeImageList(_strip16, IDB_STRIP16, 16);
		//MakeImageList(_strip32, IDB_STRIP32, 32);
	}

	HICON GetIcon(App idx)
	{
		if (idx == App::smallIcon)
			return _smallIcon;
		else
			return _bigIcon;
	}

	//CIconHandle GetIcon(Pixel16 idx) { return _strip16.GetIcon(static_cast<int>(idx)); }
	CIconHandle GetIcon(Pixel32 idx) { return _strip32.GetIcon(static_cast<int>(idx)); }

	uint32_t _dpi;
	CIconHandle _smallIcon;
	CIconHandle _bigIcon;
	//CImageList _strip16;
	CImageList _strip32;

} __images;


template <class T>
class PopupDialog : public CIndirectDialogImpl<T>
{
public:
	using CIndirectDialogImpl::CIndirectDialogImpl;

	vector<unsigned char> _dialogTemplate;

	BEGIN_MSG_MAP(T)
		MSG_WM_INITDIALOG(OnInitDialog)
	END_MSG_MAP()

	CWindow _wndFocus;
	LPARAM _lInitParam;

	void SetTitleIcons()
	{
		SendMessage(WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(__images.GetIcon(Images::App::bigIcon)));
		SendMessage(WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(__images.GetIcon(Images::App::smallIcon)));
	}

	BOOL OnInitDialog(CWindow wndFocus, LPARAM lInitParam)
	{
		_wndFocus = wndFocus;
		_lInitParam = lInitParam;

		SetTitleIcons();

		return OnInitDialog();
	}

	virtual bool OnInitDialog() = 0;

	void DoInitTemplate()
	{
		CResource res;
		res.Load(RT_DIALOG, T::IDD);
		_dialogTemplate.resize(res.GetSize());
		memcpy(&_dialogTemplate.front(), res.Lock(), res.GetSize());
		m_Template.m_pData = reinterpret_cast<unsigned char*>(&_dialogTemplate.front());

		//if (__theApp.IsRtl())
		//{
		//	if (m_Template.IsTemplateEx())
		//		m_Template.GetTemplateExPtr()->exStyle |= WS_EX_LAYOUTRTL;
		//	else
		//		m_Template.GetTemplatePtr()->dwExtendedStyle |= WS_EX_LAYOUTRTL;
		//}
	}

	void DoInitControls() {}
};
