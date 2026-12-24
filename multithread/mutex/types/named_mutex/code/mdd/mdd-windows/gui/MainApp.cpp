// TabBrowser.cpp : main source file for TabBrowser.exe
//

#include "precomp.h"

#ifdef _DEBUG
#ifndef DBG_NEW
#undef DBG_NEW
#endif
#define DBG_NEW new ( _NORMAL_BLOCK , __FILE__ , __LINE__ )
#define new DBG_NEW
#endif  // _DEBUG

#include "resource.h"

extern CAppModule& __Module;

#define USING_SHA_SUM
#include "../../xplat/utils/os_spec/WinUtils.h"
#include "GuiUtils.h"
#include "CGdiPlusBitmap.h"


static int64_t SetFilePointer(HANDLE hFile, int64_t offest, DWORD method)
{
	LARGE_INTEGER liOfs;
	liOfs.QuadPart = offest;
	LARGE_INTEGER liNew = { 0 };
	if (!SetFilePointerEx(hFile, liOfs, &liNew, method))
		return -1;
	return liNew.QuadPart;
}

static int64_t GetFilePointer(HANDLE hFile)
{
	return SetFilePointer(hFile, 0, FILE_CURRENT);
}

extern "C" {
#define Z_SOLO
#include "../../xplat/3rdparty/zlib/zlib.h"
}

#if 0

#define BUFLEN 1024

struct gzFile_s;
typedef gzFile_s* gzFile;

int gzread(
gzFile gz,
void *buf,
unsigned len)
{
	int ret;
	unsigned got;
	unsigned char in[1];
	z_stream *strm;

	if (gz == NULL || gz->write)
		return 0;
	if (gz->err)
		return 0;
	strm = &(gz->strm);
	strm->next_out = (Bytef *)buf;
	strm->avail_out = len;
	do {
		got = fread(in, 1, 1, gz->file);
		if (got == 0)
			break;
		strm->next_in = in;
		strm->avail_in = 1;
		ret = inflate(strm, Z_NO_FLUSH);
		if (ret == Z_DATA_ERROR) {
			gz->err = Z_DATA_ERROR;
			gz->msg = strm->msg;
			return 0;
		}
		if (ret == Z_STREAM_END)
			inflateReset(strm);
	} while (strm->avail_out);
	return len - strm->avail_out;
}

int gzclose(gzFile gz)
{
	z_stream *strm;
	unsigned char out[BUFLEN];

	if (gz == NULL)
		return Z_STREAM_ERROR;
	strm = &(gz->strm);
	if (gz->write) {
		strm->next_in = Z_NULL;
		strm->avail_in = 0;
		do {
			strm->next_out = out;
			strm->avail_out = BUFLEN;
			(void)deflate(strm, Z_FINISH);
			fwrite(out, 1, BUFLEN - strm->avail_out, gz->file);
		} while (strm->avail_out == 0);
		deflateEnd(strm);
	}
	else
		inflateEnd(strm);
	fclose(gz->file);
	free(gz);
	return Z_OK;
}


void *myalloc(void *q, 
unsigned n, unsigned m)
{
	(void)q;
	return calloc(n, m);
}

void myfree(void *q, void *p)
{
	(void)q;
	free(p);
}

gzFile gz_open(
const char *path,
int fd,
const char *mode)
{
	gzFile gz;
	int ret;

	gz = (gzFile) malloc(sizeof(struct gzFile_s));
	if (gz == NULL)
		return NULL;
	gz->write = strchr(mode, 'w') != NULL;
	gz->strm.zalloc = myalloc;
	gz->strm.zfree = myfree;
	gz->strm.opaque = Z_NULL;
	if (gz->write)
		ret = deflateInit2(&(gz->strm), -1, 8, 15 + 16, 8, 0);
	else {
		gz->strm.next_in = 0;
		gz->strm.avail_in = Z_NULL;
		ret = inflateInit2(&(gz->strm), 15 + 16);
	}
	if (ret != Z_OK) {
		free(gz);
		return NULL;
	}
	gz->file = path == NULL ? fdopen(fd, gz->write ? "wb" : "rb") :
		fopen(path, gz->write ? "wb" : "rb");
	if (gz->file == NULL) {
		gz->write ? deflateEnd(&(gz->strm)) : inflateEnd(&(gz->strm));
		free(gz);
		return NULL;
	}
	gz->err = 0;
	gz->msg = "";
	return gz;
}


int gzread(gzFile gz, void *buf, unsigned len);
gzFile gz_open(const char *path, int fd, const char *mode);
int gzclose(gzFile gz);

int WriteFile3(char* src, HANDLE destHandle)
{
	gzFile in = gz_open(src, -1, "rb");
		char buf[BUFLEN];
	int len;

	for (;;) {
		len = gzread(in, buf, sizeof(buf));
		if (len < 0) return -1;
		if (len == 0) break;

		DWORD w;
		if (!WriteFile(destHandle, buf, len, &w, nullptr))
			return -1;
	}

	CloseHandle(destHandle);
	
	if (gzclose(in) != 0) 
		return -1;

	return 0;
}

#endif



#if 0

int WriteFile(HANDLE sourceHandle, HANDLE destHandle)
{
	vector<uint8_t> src;
	src.resize(64);
	vector<uint8_t> dest;
	dest.resize(src.size() * 2);

	bool eof = false;
	while (true)
	{
		DWORD cntRead;
		if (!ReadFile(sourceHandle, &src.front(), src.size(), &cntRead, NULL))
			return GetLastError();

		if (cntRead == 0)
			return 0;		// EOF

		static bool once = true;
		if (once)
		{
			once = false;

			DWORD dwSize = dest.size();
			//char* pBuffer = reinterpret_cast<char*>(&dest.front());
			auto lpResLock = reinterpret_cast<LPVOID>(&src.front());
			//HandleCompressRes(dwSize, pBuffer, lpResLock);


		// Check for compression
		// If uncompressed, buffer != NULL and points to uncompressed buffer
		//		dwSize is changed to the size of the new buffer.
		// else dwSize is the size of lpResLock
		// lpResLock is unchanged regardless.

			DWORD dwOriginalSize = dwSize;
			DWORD dwSizeSrc = dwSize;
			DWORD dwSizeUncompressed;
			int dwCompressDataOffset = -1;

			// Maybe there is a filename or comment block
			// Hack it the '\0' see if that is the beginning
			dwSizeSrc = dwSize;
			DWORD dwLenCheck = dwSize < MAX_PATH ? dwSize : MAX_PATH;
			int offset = strnchr(((char*)lpResLock + 9), '\0', dwLenCheck) - (char*)lpResLock;

			dwSizeSrc = dwSize - (offset + 1);
			if (offset > 0 && 0 == puff(NULL, &dwSizeUncompressed, (BYTE*)lpResLock + offset + 1, &dwSizeSrc))
			{
				dwSizeSrc = dwSize - (offset + 1);
				dwCompressDataOffset = offset + 1;
			}
			else if (offset > 0)  // check for overrun
			{
				// Ah, try one more time. Maybe there is a comment block
				offset = strnchr(((char*)lpResLock + offset + 1), '\0', dwLenCheck - offset) - (char*)lpResLock;
				dwSizeSrc = dwSize - (offset + 1);

				if (offset > 0 && offset < MAX_PATH && 0 == puff(NULL, &dwSizeUncompressed, (BYTE*)lpResLock + offset + 1, &dwSizeSrc))
				{
					dwSizeSrc = dwSize - (offset + 1);
					dwCompressDataOffset = offset + 1;
				}
			}

			auto newPos = SetFilePointer(sourceHandle, dwCompressDataOffset, FILE_BEGIN);
			if (newPos == -1)
				return GetLastError();

			continue;
		}

		unsigned long srclen = cntRead;
		unsigned long destlen = dest.size();
		auto ret = puff(&dest.front(), &destlen, &src.front(), &srclen);

		if (ret < 0)		// All neg error are unrecoverable 
			return ret;

		if (ret > 0)
		{
			auto currentPos = GetFilePointer(sourceHandle);
			auto offset = -static_cast<int64_t>(srclen);	// move fp back to re-read
			auto newPos = SetFilePointer(sourceHandle, offset, FILE_CURRENT);
			if (newPos == -1)
				return GetLastError();

			if (ret == 1)	// *   1:  output space exhausted before completing inflate
			{
				src.resize(src.size() + 1);
				continue;
			}

			if (ret == 2)	// * 2:  available inflate data did not terminate
			{
				dest.resize(dest.size() * 2);
				continue;
			}

			return ret;		// Positive error not know how to handle
		}

		DWORD written;
		if (!WriteFile(destHandle, &dest.front(), dest.size(), &written, nullptr) || written != dest.size())
			return GetLastError();

		if (srclen < src.size())
		{
			auto currentPos = GetFilePointer(sourceHandle);
			auto offset = static_cast<int64_t>(srclen) - src.size();	// move fp back to re-read
			auto newPos = SetFilePointer(sourceHandle, offset, FILE_CURRENT);
			if (newPos == -1)
				return GetLastError();

		}

		if (cntRead != src.size())
			return 0;		// EOF
	}

	return 0;
}

#endif 

#include "MainApp.h"
#include "MainDlg.h"

using namespace Gdiplus;

CAppModule& __Module{ __theApp };

#pragma once

class Background : public CWindowImpl<Background, CWindow, CWinTraits<WS_POPUP | WS_VISIBLE, WS_EX_TOPMOST | WS_EX_CLIENTEDGE>>
{
	CGdiPlusBitmapResource _png;
	CBitmap _bitmap;

public:
	Background()
	{
		if (!_png.Load(IDR_SPLASH, RT_RCDATA))
			ATLTRACE(_T("Failed to load spash bitmap\n"));

		COLORREF bg = RGB(247, 249, 250);
		_png.m_pBitmap->GetHBITMAP(bg, &_bitmap.m_hBitmap);

		CRect desktopRect;
		CWindow(GetDesktopWindow()).GetWindowRect(desktopRect);

		if (!Create(nullptr, desktopRect))
			ATLTRACE(_T("Failed to create splash window\n"));

		UpdateWindow();
	}

	BEGIN_MSG_MAP(CSplashWnd)
		MESSAGE_HANDLER(WM_CREATE, OnCreate)
		MESSAGE_HANDLER(WM_PAINT, OnPaint)
		MSG_WM_TIMER(OnTimer)
	END_MSG_MAP()

	void OnTimer(UINT uTimerID)
	{
		switch (uTimerID)
		{
		case 5:
			PutOnTop();
		}
	}

	void PutOnTop()
	{
		SetWindowPos(HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
	}

	LRESULT OnCreate(UINT /*uMsg*/, WPARAM /*wParam*/, LPARAM /*lParam*/, BOOL& /*bHandled*/)
	{
//		CenterWindow(m_hParent);
		PutOnTop();
		SetTimer(5, 100);

		return 0;
	}

	LRESULT OnPaint(UINT /*uMsg*/, WPARAM /*wParam*/, LPARAM /*lParam*/, BOOL& /*bHandled*/)
	{
		PaintBitmap(CWindow(m_hWnd), _bitmap);
		return 0;
	}
};

static BOOL ShouldUseUxThemeDll(void)
{
	HMODULE hDll;
	DWORD dwMajorVersion = 0;

	hDll = LoadLibrary(_T("COMCTL32.DLL"));
	if (hDll != NULL)
	{
		DLLGETVERSIONPROC fn_DllGetVersion;
		DLLVERSIONINFO vi;

		fn_DllGetVersion = (DLLGETVERSIONPROC)GetProcAddress(hDll, "DllGetVersion");
		if (fn_DllGetVersion != NULL)
		{
			vi.cbSize = sizeof(DLLVERSIONINFO);
			fn_DllGetVersion(&vi);
			dwMajorVersion = vi.dwMajorVersion;
		}
		FreeLibrary(hDll);
	}

	return (dwMajorVersion >= 6);
}

DWORD ThisApp::InitInstance(HINSTANCE hInstance)
{
	SetDefaultDll32Directory();

	ShouldUseUxThemeDll();

	// initialize COM
	HRESULT hr = ::CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
	ATLASSERT(SUCCEEDED(hr));
	if (FAILED(hr))
		return hr;

	hr = CoInitializeSecurity(NULL, -1, NULL, NULL, RPC_C_AUTHN_LEVEL_PKT_PRIVACY, RPC_C_IMP_LEVEL_IMPERSONATE, NULL, 0, NULL);
	ATLASSERT(SUCCEEDED(hr));
	if (FAILED(hr))
		return hr;

	// this resolves ATL window thunking problem when Microsoft Layer for Unicode (MSLU) is used
	::DefWindowProc(NULL, 0, 0, 0L);

	AtlInitCommonControls(ICC_COOL_CLASSES | ICC_BAR_CLASSES | ICC_USEREX_CLASSES);
	::LoadLibrary(CRichEditCtrl::GetLibraryName());

	hr = Init(NULL, hInstance);
	ATLASSERT(SUCCEEDED(hr));

	AtlAxWinInit();

	GdiplusStartupInput gdiplusStartupInput;
	GdiplusStartup(&_gdiplusToken, &gdiplusStartupInput, NULL);

	return 0;
}

bool ThisApp::PreInit(int & nRet)
{
	nRet = -1;

	SetLogging();

	logMessage("cmdline: " << string_cast<string>(__theApp._cmdline));

	auto curDir = GetCurrentDirectory();

	if (HandleAlreadyRunning())
	{
		auto existing = FindWindow(NULL, GetAppName());
		::ShowWindow(existing, SW_RESTORE);
		::SetForegroundWindow(existing);

		return false;
	}

	return true;
}


void ThisApp::TermInstance()
{
	Term();
	GdiplusShutdown(_gdiplusToken);
	::CoUninitialize();
}



int ThisApp::Run(LPTSTR /*lpstrCmdLine*/, int nCmdShow )
{
	AddMessageLoop(&_theLoop);

	_pMainWnd = new Background();
	auto mainDlg = make_unique<MainDlg>();
	_theLoop.AddIdleHandler(mainDlg.get());
	mainDlg.get()->Create(*_pMainWnd);
	_pMainWnd = mainDlg.get();

	int nRet = _theLoop.Run();

	RemoveMessageLoop();

	return nRet;
}

int WINAPI _tWinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance, LPTSTR lpstrCmdLine, int nCmdShow)
{
	return __theApp.WinMain(hInstance, hPrevInstance, lpstrCmdLine, nCmdShow);
}

/*static*/ const map<string, uint32_t> ThisApp::_userWmMap = __theApp.UserWmMapInit();

 std::atomic<bool> MainDlg:: _stop;
