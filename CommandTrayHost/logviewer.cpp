#include "stdafx.h"
#include "logviewer.h"
#include "resource.h"
#include "utils.hpp"

#include <commctrl.h>

namespace
{
	const wchar_t* const kLogViewerClassName = L"command-tray-host-logviewer";
	const int kToolbarHeight = 34;

	std::wstring CurrentTimestampPrefix()
	{
		SYSTEMTIME st = {};
		GetLocalTime(&st);
		wchar_t buf[64] = {};
		StringCchPrintfW(
			buf,
			ARRAYSIZE(buf),
			L"[%04u-%02u-%02u %02u:%02u:%02u] ",
			st.wYear, st.wMonth, st.wDay,
			st.wHour, st.wMinute, st.wSecond
		);
		return buf;
	}

	// Returns trailing incomplete UTF-8 byte count (0..3) at end of buffer.
	size_t TrailingIncompleteUtf8Bytes(const std::string& s)
	{
		if (s.empty()) return 0;
		size_t n = s.size();
		size_t check = n < 4 ? n : 4;
		for (size_t back = 1; back <= check; ++back)
		{
			unsigned char b = static_cast<unsigned char>(s[n - back]);
			if ((b & 0x80) == 0)
			{
				return 0; // ASCII byte
			}
			if ((b & 0xC0) == 0xC0)
			{
				size_t expected = 0;
				if ((b & 0xE0) == 0xC0) expected = 2;
				else if ((b & 0xF0) == 0xE0) expected = 3;
				else if ((b & 0xF8) == 0xF0) expected = 4;
				else return 0;
				return (back < expected) ? back : 0;
			}
		}
		return 0;
	}
}

LogSession::LogSession(
	const std::wstring& taskName,
	const std::wstring& logFilePath,
	uint64_t maxFileBytes,
	int maxFiles,
	bool isZhCn)
	: m_taskName(taskName)
	, m_logFilePath(logFilePath)
	, m_maxFileBytes(maxFileBytes > 0 ? maxFileBytes : 5ULL * 1024 * 1024)
	, m_maxFiles(maxFiles > 0 ? maxFiles : 3)
	, m_isZhCn(isZhCn)
{
	if (!m_logFilePath.empty())
	{
		int64_t sz = FileSize(m_logFilePath.c_str());
		m_currentFileBytes = sz > 0 ? static_cast<uint64_t>(sz) : 0;
	}
}

LogSession::~LogSession()
{
	StopPipeReader();
	DestroyViewer();
}

void LogSession::UpdateConfig(
	const std::wstring& taskName,
	const std::wstring& logFilePath,
	uint64_t maxFileBytes,
	int maxFiles,
	bool isZhCn)
{
	{
		std::lock_guard<std::mutex> lk(m_mutex);
		m_taskName = taskName;
		if (m_logFilePath != logFilePath)
		{
			m_logFilePath = logFilePath;
			if (!m_logFilePath.empty())
			{
				int64_t sz = FileSize(m_logFilePath.c_str());
				m_currentFileBytes = sz > 0 ? static_cast<uint64_t>(sz) : 0;
			}
			else
			{
				m_currentFileBytes = 0;
			}
		}
		m_maxFileBytes = maxFileBytes > 0 ? maxFileBytes : 5ULL * 1024 * 1024;
		m_maxFiles = maxFiles > 0 ? maxFiles : 3;
		m_isZhCn = isZhCn;
	}
	if (m_hWnd && IsWindow(m_hWnd))
	{
		std::wstring title = L"CommandTrayHost - " + taskName;
		SetWindowTextW(m_hWnd, title.c_str());
		if (m_hBtnOpenDir)
		{
			EnableWindow(m_hBtnOpenDir, !logFilePath.empty());
		}
	}
}

void LogSession::AttachPipe(HANDLE hReadPipe)
{
	StopPipeReader();
	if (hReadPipe == NULL || hReadPipe == INVALID_HANDLE_VALUE)
	{
		return;
	}
	m_stopping.store(false);
	m_hReadPipe = hReadPipe;
	m_readerThread = std::thread(&LogSession::PipeReaderLoop, this, hReadPipe);
}

void LogSession::StopPipeReader()
{
	m_stopping.store(true);
	if (m_readerThread.joinable())
	{
		if (m_hReadPipe != NULL && m_hReadPipe != INVALID_HANDLE_VALUE)
		{
			CancelIoEx(m_hReadPipe, NULL);
		}
		CancelSynchronousIo(reinterpret_cast<HANDLE>(m_readerThread.native_handle()));
		m_readerThread.join();
	}
	if (m_hReadPipe != NULL && m_hReadPipe != INVALID_HANDLE_VALUE)
	{
		CloseHandle(m_hReadPipe);
		m_hReadPipe = NULL;
	}
}

void LogSession::AppendSystemLine(const std::wstring& line)
{
	std::wstring full = CurrentTimestampPrefix() + line + L"\r\n";
	AppendDecodedText(full);
}

void LogSession::PipeReaderLoop(HANDLE hReadPipe)
{
	char buf[4096];
	DWORD bytesRead = 0;
	std::string utf8Carry;
	int ansiState = 0;

	while (!m_stopping.load() && ReadFile(hReadPipe, buf, sizeof(buf), &bytesRead, NULL) && bytesRead > 0)
	{
		ProcessRawBytes(buf, bytesRead, utf8Carry, ansiState);
	}

	if (!utf8Carry.empty())
	{
		std::string emptyCarry;
		std::wstring tail = DecodeChunkToWide(utf8Carry, emptyCarry);
		if (!tail.empty())
		{
			AppendDecodedText(NormalizeNewlinesForEdit(tail));
		}
	}
}

// ansiState: 0=normal, 1=saw ESC, 2=in CSI, 3=in OSC, 4=OSC saw ESC
std::string LogSession::StripAnsiSequences(const char* data, size_t len, int& ansiState)
{
	std::string out;
	out.reserve(len);
	for (size_t i = 0; i < len; ++i)
	{
		unsigned char c = static_cast<unsigned char>(data[i]);
		switch (ansiState)
		{
		case 0:
			if (c == 0x1B)
			{
				ansiState = 1;
			}
			else if (c != 0)
			{
				out.push_back(static_cast<char>(c));
			}
			break;
		case 1:
			if (c == '[')
			{
				ansiState = 2;
			}
			else if (c == ']')
			{
				ansiState = 3;
			}
			else
			{
				ansiState = 0;
			}
			break;
		case 2: // CSI ends with 0x40..0x7E
			if (c >= 0x40 && c <= 0x7E)
			{
				ansiState = 0;
			}
			break;
		case 3: // OSC ends with BEL (0x07) or ST (ESC + backslash)
			if (c == 0x07)
			{
				ansiState = 0;
			}
			else if (c == 0x1B)
			{
				ansiState = 4;
			}
			break;
		case 4:
			ansiState = (c == '\\') ? 0 : 3;
			break;
		}
	}
	return out;
}

std::wstring LogSession::DecodeChunkToWide(const std::string& bytes, std::string& utf8Carry)
{
	if (bytes.empty()) return L"";

	std::string combined;
	if (!utf8Carry.empty())
	{
		combined = utf8Carry + bytes;
		utf8Carry.clear();
	}
	else
	{
		combined = bytes;
	}

	size_t trailing = TrailingIncompleteUtf8Bytes(combined);
	if (trailing > 0 && trailing < combined.size())
	{
		utf8Carry = combined.substr(combined.size() - trailing);
		combined.resize(combined.size() - trailing);
	}
	if (combined.empty()) return L"";

	int wlen = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, combined.data(), static_cast<int>(combined.size()), NULL, 0);
	if (wlen > 0)
	{
		std::wstring res(static_cast<size_t>(wlen), L'\0');
		MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, combined.data(), static_cast<int>(combined.size()), &res[0], wlen);
		return res;
	}

	// Not valid UTF-8: prepend any saved carry back and decode with system ANSI code page (e.g. CP936).
	if (!utf8Carry.empty())
	{
		combined += utf8Carry;
		utf8Carry.clear();
	}
	wlen = MultiByteToWideChar(CP_ACP, 0, combined.data(), static_cast<int>(combined.size()), NULL, 0);
	if (wlen <= 0) return L"";
	std::wstring res(static_cast<size_t>(wlen), L'\0');
	MultiByteToWideChar(CP_ACP, 0, combined.data(), static_cast<int>(combined.size()), &res[0], wlen);
	return res;
}

std::wstring LogSession::NormalizeNewlinesForEdit(const std::wstring& in)
{
	std::wstring out;
	out.reserve(in.size() + 16);
	for (size_t i = 0; i < in.size(); ++i)
	{
		wchar_t c = in[i];
		if (c == L'\r')
		{
			if (i + 1 < in.size() && in[i + 1] == L'\n')
			{
				out.push_back(L'\r');
				out.push_back(L'\n');
				++i;
			}
			else
			{
				out.push_back(L'\r');
				out.push_back(L'\n');
			}
		}
		else if (c == L'\n')
		{
			out.push_back(L'\r');
			out.push_back(L'\n');
		}
		else
		{
			out.push_back(c);
		}
	}
	return out;
}

void LogSession::ProcessRawBytes(const char* data, size_t len, std::string& utf8Carry, int& ansiState)
{
	std::string clean = StripAnsiSequences(data, len, ansiState);
	if (clean.empty()) return;

	std::wstring decoded = DecodeChunkToWide(clean, utf8Carry);
	if (decoded.empty()) return;

	AppendDecodedText(NormalizeNewlinesForEdit(decoded));
}

void LogSession::EnsureParentDirectoryExists(const std::wstring& filePath)
{
	size_t pos = filePath.find_last_of(L"\\/");
	if (pos == std::wstring::npos) return;
	std::wstring dir = filePath.substr(0, pos);
	if (dir.empty()) return;
	SHCreateDirectoryExW(NULL, dir.c_str(), NULL);
}

void LogSession::RotateLogFilesLocked()
{
	if (m_logFilePath.empty() || m_maxFiles <= 0) return;

	std::wstring oldest = m_logFilePath + L"." + std::to_wstring(m_maxFiles);
	DeleteFileW(oldest.c_str());

	for (int i = m_maxFiles - 1; i >= 1; --i)
	{
		std::wstring src = m_logFilePath + L"." + std::to_wstring(i);
		std::wstring dst = m_logFilePath + L"." + std::to_wstring(i + 1);
		MoveFileExW(src.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING);
	}
	std::wstring firstArchive = m_logFilePath + L".1";
	MoveFileExW(m_logFilePath.c_str(), firstArchive.c_str(), MOVEFILE_REPLACE_EXISTING);
	m_currentFileBytes = 0;
}

void LogSession::WriteToRollingFileLocked(const std::string& utf8Bytes)
{
	if (m_logFilePath.empty() || utf8Bytes.empty()) return;

	if (m_currentFileBytes > 0 && m_currentFileBytes + utf8Bytes.size() > m_maxFileBytes)
	{
		RotateLogFilesLocked();
	}

	EnsureParentDirectoryExists(m_logFilePath);
	HANDLE hFile = CreateFileW(
		m_logFilePath.c_str(),
		FILE_APPEND_DATA,
		FILE_SHARE_READ | FILE_SHARE_WRITE,
		NULL,
		OPEN_ALWAYS,
		FILE_ATTRIBUTE_NORMAL,
		NULL
	);
	if (hFile != INVALID_HANDLE_VALUE)
	{
		DWORD written = 0;
		if (WriteFile(hFile, utf8Bytes.data(), static_cast<DWORD>(utf8Bytes.size()), &written, NULL))
		{
			m_currentFileBytes += written;
		}
		CloseHandle(hFile);
	}
}

void LogSession::AppendDecodedText(const std::wstring& text)
{
	if (text.empty()) return;

	HWND targetWnd = NULL;
	{
		std::lock_guard<std::mutex> lk(m_mutex);

		if (!m_logFilePath.empty())
		{
			int u8len = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), NULL, 0, NULL, NULL);
			if (u8len > 0)
			{
				std::string utf8Bytes(static_cast<size_t>(u8len), '\0');
				WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), &utf8Bytes[0], u8len, NULL, NULL);
				WriteToRollingFileLocked(utf8Bytes);
			}
		}

		m_ringBuffer.append(text);
		if (m_ringBuffer.size() > kMaxRingChars)
		{
			size_t excess = m_ringBuffer.size() - kMaxRingChars;
			size_t nl = m_ringBuffer.find(L'\n', excess);
			if (nl != std::wstring::npos && nl + 1 < m_ringBuffer.size())
			{
				m_ringBuffer.erase(0, nl + 1);
			}
			else
			{
				m_ringBuffer.erase(0, excess);
			}
		}

		if (m_hWnd && IsWindow(m_hWnd))
		{
			m_pendingAppend.append(text);
			if (m_pendingAppend.size() > kMaxRingChars)
			{
				m_pendingAppend.erase(0, m_pendingAppend.size() - kMaxRingChars);
			}
			targetWnd = m_hWnd;
		}
	}

	if (targetWnd != NULL && !m_flushPosted.exchange(true))
	{
		PostMessageW(targetWnd, WM_LOGVIEWER_FLUSH, 0, 0);
	}
}

bool LogSession::HasContent() const
{
	std::lock_guard<std::mutex> lk(m_mutex);
	return !m_ringBuffer.empty();
}

std::wstring LogSession::GetSnapshotText() const
{
	std::lock_guard<std::mutex> lk(m_mutex);
	return m_ringBuffer;
}

ATOM LogSession::RegisterViewerClass(HINSTANCE hInst)
{
	static ATOM s_atom = 0;
	if (s_atom != 0) return s_atom;

	WNDCLASSEXW wcex = {};
	wcex.cbSize = sizeof(wcex);
	wcex.style = CS_HREDRAW | CS_VREDRAW;
	wcex.lpfnWndProc = LogSession::ViewerWndProc;
	wcex.hInstance = hInst;
	wcex.hIcon = LoadIcon(hInst, MAKEINTRESOURCE(IDI_TASKBAR));
	wcex.hIconSm = LoadIcon(hInst, MAKEINTRESOURCE(IDI_SMALL));
	wcex.hCursor = LoadCursor(NULL, IDC_ARROW);
	wcex.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
	wcex.lpszClassName = kLogViewerClassName;
	s_atom = RegisterClassExW(&wcex);
	return s_atom;
}

HWND LogSession::EnsureViewerWindow(HINSTANCE hInst, HWND hOwner)
{
	if (m_hWnd && IsWindow(m_hWnd))
	{
		return m_hWnd;
	}

	RegisterViewerClass(hInst);

	std::wstring title;
	bool zh = false;
	bool hasLogFile = false;
	std::wstring initialText;
	{
		std::lock_guard<std::mutex> lk(m_mutex);
		title = L"CommandTrayHost - " + m_taskName;
		zh = m_isZhCn;
		hasLogFile = !m_logFilePath.empty();
		initialText = m_ringBuffer;
		m_pendingAppend.clear();
		m_flushPosted.store(false);
	}

	m_hWnd = CreateWindowExW(
		0,
		kLogViewerClassName,
		title.c_str(),
		WS_OVERLAPPEDWINDOW,
		CW_USEDEFAULT, CW_USEDEFAULT,
		820, 520,
		NULL,
		NULL,
		hInst,
		this
	);
	if (!m_hWnd) return NULL;

	m_hUiFont = CreateFontW(-14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
		DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
		DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
	m_hMonoFont = CreateFontW(-14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
		DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
		FIXED_PITCH | FF_MODERN, L"Consolas");

	m_hChkAutoScroll = CreateWindowExW(
		0, L"BUTTON", zh ? L"自动滚动" : L"Auto-scroll",
		WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
		8, 6, 100, 22, m_hWnd, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(IDC_CHK_AUTOSCROLL)), hInst, NULL);
	SendMessageW(m_hChkAutoScroll, BM_SETCHECK, m_autoScroll ? BST_CHECKED : BST_UNCHECKED, 0);

	m_hBtnClear = CreateWindowExW(
		0, L"BUTTON", zh ? L"清空" : L"Clear",
		WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
		116, 4, 72, 26, m_hWnd, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(IDC_BTN_CLEAR)), hInst, NULL);

	m_hBtnCopy = CreateWindowExW(
		0, L"BUTTON", zh ? L"复制全部" : L"Copy All",
		WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
		196, 4, 88, 26, m_hWnd, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(IDC_BTN_COPY)), hInst, NULL);

	m_hBtnOpenDir = CreateWindowExW(
		0, L"BUTTON", zh ? L"打开日志目录" : L"Open Log Folder",
		WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
		292, 4, 124, 26, m_hWnd, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(IDC_BTN_OPEN_DIR)), hInst, NULL);
	EnableWindow(m_hBtnOpenDir, hasLogFile);

	m_hEdit = CreateWindowExW(
		WS_EX_CLIENTEDGE,
		L"EDIT",
		L"",
		WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_HSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | ES_AUTOHSCROLL,
		0, kToolbarHeight, 800, 460,
		m_hWnd,
		reinterpret_cast<HMENU>(static_cast<UINT_PTR>(IDC_EDIT_LOG)),
		hInst,
		NULL
	);

	if (m_hUiFont)
	{
		SendMessageW(m_hChkAutoScroll, WM_SETFONT, reinterpret_cast<WPARAM>(m_hUiFont), TRUE);
		SendMessageW(m_hBtnClear, WM_SETFONT, reinterpret_cast<WPARAM>(m_hUiFont), TRUE);
		SendMessageW(m_hBtnCopy, WM_SETFONT, reinterpret_cast<WPARAM>(m_hUiFont), TRUE);
		SendMessageW(m_hBtnOpenDir, WM_SETFONT, reinterpret_cast<WPARAM>(m_hUiFont), TRUE);
	}
	if (m_hMonoFont)
	{
		SendMessageW(m_hEdit, WM_SETFONT, reinterpret_cast<WPARAM>(m_hMonoFont), TRUE);
	}
	SendMessageW(m_hEdit, EM_SETLIMITTEXT, 0, 0);

	RECT rc = {};
	GetClientRect(m_hWnd, &rc);
	OnViewerResized(rc.right - rc.left, rc.bottom - rc.top);

	if (!initialText.empty())
	{
		SetWindowTextW(m_hEdit, initialText.c_str());
		if (m_autoScroll)
		{
			int textLen = GetWindowTextLengthW(m_hEdit);
			SendMessageW(m_hEdit, EM_SETSEL, textLen, textLen);
			SendMessageW(m_hEdit, EM_SCROLLCARET, 0, 0);
		}
	}

	return m_hWnd;
}

void LogSession::ShowViewer(
	HINSTANCE hInst, HWND hOwner, bool show,
	bool topmost, bool usePos, int x, int y,
	bool useSize, int cx, int cy, int alpha)
{
	HWND wnd = EnsureViewerWindow(hInst, hOwner);
	if (!wnd) return;

	if (!m_viewerPositioned)
	{
		if (usePos || useSize || topmost)
		{
			set_wnd_pos(wnd, x, y, cx, cy, topmost, usePos, useSize);
		}
		if (alpha >= 0 && alpha <= 255)
		{
			set_wnd_alpha(wnd, static_cast<BYTE>(alpha));
		}
		m_viewerPositioned = true;
	}

	if (show)
	{
		ShowWindow(wnd, SW_SHOW);
		SetForegroundWindow(wnd);
		if (topmost)
		{
			set_wnd_pos(wnd, 0, 0, 0, 0, true, false, false);
		}
		OnFlushPending();
	}
	else
	{
		ShowWindow(wnd, SW_HIDE);
	}
}

void LogSession::DestroyViewer()
{
	if (m_hWnd && IsWindow(m_hWnd))
	{
		SetWindowLongPtrW(m_hWnd, GWLP_USERDATA, 0);
		DestroyWindow(m_hWnd);
	}
	m_hWnd = NULL;
	m_hChkAutoScroll = NULL;
	m_hBtnClear = NULL;
	m_hBtnCopy = NULL;
	m_hBtnOpenDir = NULL;
	m_hEdit = NULL;
	if (m_hUiFont)
	{
		DeleteObject(m_hUiFont);
		m_hUiFont = NULL;
	}
	if (m_hMonoFont)
	{
		DeleteObject(m_hMonoFont);
		m_hMonoFont = NULL;
	}
	m_viewerPositioned = false;
}

void LogSession::OnFlushPending()
{
	m_flushPosted.store(false);
	if (!m_hEdit || !IsWindow(m_hEdit)) return;

	std::wstring chunk;
	std::wstring fullSnapshot;
	bool needFullReset = false;
	{
		std::lock_guard<std::mutex> lk(m_mutex);
		if (m_pendingAppend.empty()) return;
		chunk.swap(m_pendingAppend);
		int curEditLen = GetWindowTextLengthW(m_hEdit);
		if (static_cast<size_t>(curEditLen) + chunk.size() > kMaxRingChars)
		{
			needFullReset = true;
			fullSnapshot = m_ringBuffer;
		}
	}

	if (needFullReset)
	{
		SetWindowTextW(m_hEdit, fullSnapshot.c_str());
	}
	else
	{
		DWORD selStart = 0, selEnd = 0;
		if (!m_autoScroll)
		{
			SendMessageW(m_hEdit, EM_GETSEL, reinterpret_cast<WPARAM>(&selStart), reinterpret_cast<LPARAM>(&selEnd));
		}
		int len = GetWindowTextLengthW(m_hEdit);
		SendMessageW(m_hEdit, EM_SETSEL, len, len);
		SendMessageW(m_hEdit, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(chunk.c_str()));
		if (!m_autoScroll)
		{
			SendMessageW(m_hEdit, EM_SETSEL, selStart, selEnd);
		}
	}

	if (m_autoScroll)
	{
		int len = GetWindowTextLengthW(m_hEdit);
		SendMessageW(m_hEdit, EM_SETSEL, len, len);
		SendMessageW(m_hEdit, EM_SCROLLCARET, 0, 0);
	}
}

void LogSession::OnClearClicked()
{
	{
		std::lock_guard<std::mutex> lk(m_mutex);
		m_ringBuffer.clear();
		m_pendingAppend.clear();
		m_flushPosted.store(false);
	}
	if (m_hEdit && IsWindow(m_hEdit))
	{
		SetWindowTextW(m_hEdit, L"");
	}
}

void LogSession::OnCopyAllClicked()
{
	std::wstring text = GetSnapshotText();
	if (text.empty()) return;

	if (OpenClipboard(m_hWnd))
	{
		EmptyClipboard();
		size_t bytes = (text.size() + 1) * sizeof(wchar_t);
		HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, bytes);
		if (hMem)
		{
			void* ptr = GlobalLock(hMem);
			if (ptr)
			{
				memcpy(ptr, text.c_str(), bytes);
				GlobalUnlock(hMem);
				if (!SetClipboardData(CF_UNICODETEXT, hMem))
				{
					GlobalFree(hMem);
				}
			}
			else
			{
				GlobalFree(hMem);
			}
		}
		CloseClipboard();
	}
}

void LogSession::OnOpenLogFolderClicked()
{
	std::wstring path;
	{
		std::lock_guard<std::mutex> lk(m_mutex);
		path = m_logFilePath;
	}
	if (path.empty()) return;

	if (PathFileExistsW(path.c_str()))
	{
		std::wstring param = L"/select,\"" + path + L"\"";
		ShellExecuteW(NULL, L"open", L"explorer.exe", param.c_str(), NULL, SW_SHOWNORMAL);
	}
	else
	{
		size_t pos = path.find_last_of(L"\\/");
		std::wstring dir = (pos != std::wstring::npos) ? path.substr(0, pos) : path;
		ShellExecuteW(NULL, L"open", dir.c_str(), NULL, NULL, SW_SHOWNORMAL);
	}
}

void LogSession::OnAutoScrollToggled()
{
	if (m_hChkAutoScroll)
	{
		m_autoScroll = (SendMessageW(m_hChkAutoScroll, BM_GETCHECK, 0, 0) == BST_CHECKED);
		if (m_autoScroll && m_hEdit)
		{
			int len = GetWindowTextLengthW(m_hEdit);
			SendMessageW(m_hEdit, EM_SETSEL, len, len);
			SendMessageW(m_hEdit, EM_SCROLLCARET, 0, 0);
		}
	}
}

void LogSession::OnViewerResized(int width, int height)
{
	if (m_hEdit && IsWindow(m_hEdit))
	{
		int editHeight = height > kToolbarHeight ? (height - kToolbarHeight) : 0;
		MoveWindow(m_hEdit, 0, kToolbarHeight, width, editHeight, TRUE);
	}
}

void LogSession::OnViewerClosed()
{
	if (m_hWnd && IsWindow(m_hWnd))
	{
		ShowWindow(m_hWnd, SW_HIDE);
	}
}

LRESULT CALLBACK LogSession::ViewerWndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
	if (msg == WM_NCCREATE)
	{
		CREATESTRUCTW* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
		SetWindowLongPtrW(hWnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
		return DefWindowProcW(hWnd, msg, wParam, lParam);
	}

	LogSession* self = reinterpret_cast<LogSession*>(GetWindowLongPtrW(hWnd, GWLP_USERDATA));
	if (!self)
	{
		return DefWindowProcW(hWnd, msg, wParam, lParam);
	}

	switch (msg)
	{
	case WM_SIZE:
		self->OnViewerResized(LOWORD(lParam), HIWORD(lParam));
		return 0;
	case WM_COMMAND:
		switch (LOWORD(wParam))
		{
		case IDC_CHK_AUTOSCROLL:
			self->OnAutoScrollToggled();
			return 0;
		case IDC_BTN_CLEAR:
			self->OnClearClicked();
			return 0;
		case IDC_BTN_COPY:
			self->OnCopyAllClicked();
			return 0;
		case IDC_BTN_OPEN_DIR:
			self->OnOpenLogFolderClicked();
			return 0;
		}
		break;
	case WM_LOGVIEWER_FLUSH:
		self->OnFlushPending();
		return 0;
	case WM_CLOSE:
		self->OnViewerClosed();
		return 0;
	}
	return DefWindowProcW(hWnd, msg, wParam, lParam);
}
