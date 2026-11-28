#include "stdafx.h"
#include "logviewer.h"
#include "resource.h"
#include "utils.hpp"

#include <commctrl.h>
#pragma comment(lib, "comctl32.lib")

namespace
{
	const wchar_t* const kLogViewerClassName = L"command-tray-host-logviewer";
	const int kToolbarHeight = 34;
	const int kTabBarHeight = 28;

	void EnsureCommonControlsInitialized()
	{
		static bool s_inited = false;
		if (!s_inited)
		{
			INITCOMMONCONTROLSEX icc = {};
			icc.dwSize = sizeof(icc);
			icc.dwICC = ICC_TAB_CLASSES | ICC_STANDARD_CLASSES;
			InitCommonControlsEx(&icc);
			s_inited = true;
		}
	}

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

// ============================================================================
// LogSession (data capture, ANSI stripping, rolling file, ring buffer)
// ============================================================================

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
	SetAttachedWindow(nullptr);
}

void LogSession::UpdateConfig(
	const std::wstring& taskName,
	const std::wstring& logFilePath,
	uint64_t maxFileBytes,
	int maxFiles,
	bool isZhCn)
{
	LogViewerWindow* wnd = nullptr;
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
		wnd = m_attachedWindow;
	}
	if (wnd)
	{
		wnd->RefreshTabLabels();
	}
}

void LogSession::SetAttachedWindow(LogViewerWindow* wnd)
{
	std::lock_guard<std::mutex> lk(m_mutex);
	m_attachedWindow = wnd;
}

LogViewerWindow* LogSession::GetAttachedWindow() const
{
	std::lock_guard<std::mutex> lk(m_mutex);
	return m_attachedWindow;
}

std::wstring LogSession::GetTaskName() const
{
	std::lock_guard<std::mutex> lk(m_mutex);
	return m_taskName;
}

std::wstring LogSession::GetTabLabel() const
{
	std::wstring name = GetTaskName();
	if (m_isRunning.load())
	{
		return L"\u25CF " + name;
	}
	return name;
}

void LogSession::SetRunning(bool running)
{
	m_isRunning.store(running);
}

bool LogSession::IsRunning() const
{
	return m_isRunning.load();
}

std::wstring LogSession::GetLogFilePath() const
{
	std::lock_guard<std::mutex> lk(m_mutex);
	return m_logFilePath;
}

bool LogSession::IsZhCn() const
{
	std::lock_guard<std::mutex> lk(m_mutex);
	return m_isZhCn;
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

	LogViewerWindow* targetViewer = nullptr;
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

		if (m_attachedWindow != nullptr)
		{
			m_pendingAppend.append(text);
			if (m_pendingAppend.size() > kMaxRingChars)
			{
				m_pendingAppend.erase(0, m_pendingAppend.size() - kMaxRingChars);
			}
			targetViewer = m_attachedWindow;
		}
	}

	if (targetViewer != nullptr)
	{
		targetViewer->NotifySessionUpdated(this);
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

bool LogSession::ConsumePendingAppend(std::wstring& outChunk, bool& outNeedFullReset, std::wstring& outFullSnapshot, size_t curEditLen)
{
	std::lock_guard<std::mutex> lk(m_mutex);
	if (m_pendingAppend.empty()) return false;
	outChunk.swap(m_pendingAppend);
	if (curEditLen + outChunk.size() > kMaxRingChars)
	{
		outNeedFullReset = true;
		outFullSnapshot = m_ringBuffer;
	}
	else
	{
		outNeedFullReset = false;
	}
	return true;
}

void LogSession::ResetPendingAppend()
{
	std::lock_guard<std::mutex> lk(m_mutex);
	m_pendingAppend.clear();
}

void LogSession::ClearBuffer()
{
	std::lock_guard<std::mutex> lk(m_mutex);
	m_ringBuffer.clear();
	m_pendingAppend.clear();
}

void LogSession::OpenLogFolder() const
{
	std::wstring path = GetLogFilePath();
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

// ============================================================================
// LogViewerWindow (standalone or tabbed grouped lightweight viewer)
// ============================================================================

LogViewerWindow::LogViewerWindow(const std::wstring& groupName, bool isZhCn)
	: m_groupName(groupName)
	, m_isZhCn(isZhCn)
{
}

LogViewerWindow::~LogViewerWindow()
{
	for (LogSession* s : m_sessions)
	{
		if (s && s->GetAttachedWindow() == this)
		{
			s->SetAttachedWindow(nullptr);
		}
	}
	m_sessions.clear();
	Destroy();
}

void LogViewerWindow::SetLanguage(bool isZhCn)
{
	m_isZhCn = isZhCn;
}

void LogViewerWindow::SetSessions(const std::vector<LogSession*>& sessions)
{
	LogSession* prevActive = GetActiveSession();
	for (LogSession* s : m_sessions)
	{
		if (s && s->GetAttachedWindow() == this)
		{
			s->SetAttachedWindow(nullptr);
		}
	}

	m_sessions = sessions;
	size_t newActive = 0;
	for (size_t i = 0; i < m_sessions.size(); ++i)
	{
		if (m_sessions[i])
		{
			m_sessions[i]->SetAttachedWindow(this);
			if (m_sessions[i] == prevActive)
			{
				newActive = i;
			}
		}
	}
	m_activeIndex = newActive;

	if (m_hWnd && IsWindow(m_hWnd))
	{
		RebuildTabs();
		SwitchToTab(m_activeIndex, true);
	}
}

bool LogViewerWindow::IsVisible() const
{
	return m_hWnd != NULL && IsWindow(m_hWnd) && (IsWindowVisible(m_hWnd) != FALSE);
}

LogSession* LogViewerWindow::GetActiveSession() const
{
	if (m_sessions.empty() || m_activeIndex >= m_sessions.size()) return nullptr;
	return m_sessions[m_activeIndex];
}

bool LogViewerWindow::IsSessionActiveAndVisible(const LogSession* session) const
{
	if (!IsVisible() || session == nullptr) return false;
	return GetActiveSession() == session;
}

void LogViewerWindow::ActivateSession(LogSession* session)
{
	if (!session) return;
	for (size_t i = 0; i < m_sessions.size(); ++i)
	{
		if (m_sessions[i] == session)
		{
			SwitchToTab(i, true);
			return;
		}
	}
}

ATOM LogViewerWindow::RegisterViewerClass(HINSTANCE hInst)
{
	static ATOM s_atom = 0;
	if (s_atom != 0) return s_atom;

	WNDCLASSEXW wcex = {};
	wcex.cbSize = sizeof(wcex);
	wcex.style = CS_HREDRAW | CS_VREDRAW;
	wcex.lpfnWndProc = LogViewerWindow::ViewerWndProc;
	wcex.hInstance = hInst;
	wcex.hIcon = LoadIcon(hInst, MAKEINTRESOURCE(IDI_TASKBAR));
	wcex.hIconSm = LoadIcon(hInst, MAKEINTRESOURCE(IDI_SMALL));
	wcex.hCursor = LoadCursor(NULL, IDC_ARROW);
	wcex.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
	wcex.lpszClassName = kLogViewerClassName;
	s_atom = RegisterClassExW(&wcex);
	return s_atom;
}

int LogViewerWindow::GetContentTopOffset() const
{
	return (IsGrouped() && m_hTab != NULL) ? (kToolbarHeight + kTabBarHeight) : kToolbarHeight;
}

HWND LogViewerWindow::EnsureWindow(HINSTANCE hInst, HWND /*hOwner*/)
{
	if (m_hWnd && IsWindow(m_hWnd))
	{
		return m_hWnd;
	}

	EnsureCommonControlsInitialized();
	RegisterViewerClass(hInst);

	m_hWnd = CreateWindowExW(
		0,
		kLogViewerClassName,
		L"CommandTrayHost",
		WS_OVERLAPPEDWINDOW,
		CW_USEDEFAULT, CW_USEDEFAULT,
		860, 540,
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
		0, L"BUTTON", m_isZhCn ? L"自动滚动" : L"Auto-scroll",
		WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
		8, 6, 100, 22, m_hWnd, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(IDC_CHK_AUTOSCROLL)), hInst, NULL);
	SendMessageW(m_hChkAutoScroll, BM_SETCHECK, m_autoScroll ? BST_CHECKED : BST_UNCHECKED, 0);

	m_hBtnClear = CreateWindowExW(
		0, L"BUTTON", m_isZhCn ? L"清空" : L"Clear",
		WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
		116, 4, 72, 26, m_hWnd, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(IDC_BTN_CLEAR)), hInst, NULL);

	m_hBtnCopy = CreateWindowExW(
		0, L"BUTTON", m_isZhCn ? L"复制全部" : L"Copy All",
		WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
		196, 4, 88, 26, m_hWnd, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(IDC_BTN_COPY)), hInst, NULL);

	m_hBtnOpenDir = CreateWindowExW(
		0, L"BUTTON", m_isZhCn ? L"打开日志目录" : L"Open Log Folder",
		WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
		292, 4, 124, 26, m_hWnd, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(IDC_BTN_OPEN_DIR)), hInst, NULL);

	if (IsGrouped())
	{
		m_hTab = CreateWindowExW(
			0,
			WC_TABCONTROLW,
			L"",
			WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | TCS_TABS,
			0, kToolbarHeight, 840, kTabBarHeight,
			m_hWnd,
			reinterpret_cast<HMENU>(static_cast<UINT_PTR>(IDC_TAB_BAR)),
			hInst,
			NULL
		);
	}

	m_hEdit = CreateWindowExW(
		WS_EX_CLIENTEDGE,
		L"EDIT",
		L"",
		WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_HSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | ES_AUTOHSCROLL,
		0, GetContentTopOffset(), 840, 460,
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
		if (m_hTab)
		{
			SendMessageW(m_hTab, WM_SETFONT, reinterpret_cast<WPARAM>(m_hUiFont), TRUE);
		}
	}
	if (m_hMonoFont)
	{
		SendMessageW(m_hEdit, WM_SETFONT, reinterpret_cast<WPARAM>(m_hMonoFont), TRUE);
	}
	SendMessageW(m_hEdit, EM_SETLIMITTEXT, 0, 0);

	RebuildTabs();

	RECT rc = {};
	GetClientRect(m_hWnd, &rc);
	OnResized(rc.right - rc.left, rc.bottom - rc.top);

	SwitchToTab(m_activeIndex, true);
	return m_hWnd;
}

void LogViewerWindow::RebuildTabs()
{
	if (!m_hTab || !IsWindow(m_hTab)) return;
	TabCtrl_DeleteAllItems(m_hTab);
	for (size_t i = 0; i < m_sessions.size(); ++i)
	{
		std::wstring label = m_sessions[i] ? m_sessions[i]->GetTabLabel() : L"";
		TCITEMW tie = {};
		tie.mask = TCIF_TEXT;
		tie.pszText = const_cast<LPWSTR>(label.c_str());
		TabCtrl_InsertItem(m_hTab, static_cast<int>(i), &tie);
	}
	if (!m_sessions.empty())
	{
		if (m_activeIndex >= m_sessions.size()) m_activeIndex = 0;
		TabCtrl_SetCurSel(m_hTab, static_cast<int>(m_activeIndex));
	}
}

void LogViewerWindow::RefreshTabLabels()
{
	if (!m_hWnd || !IsWindow(m_hWnd)) return;
	if (m_hTab && IsWindow(m_hTab))
	{
		int count = TabCtrl_GetItemCount(m_hTab);
		if (static_cast<size_t>(count) != m_sessions.size())
		{
			RebuildTabs();
		}
		else
		{
			for (size_t i = 0; i < m_sessions.size(); ++i)
			{
				std::wstring label = m_sessions[i] ? m_sessions[i]->GetTabLabel() : L"";
				TCITEMW tie = {};
				tie.mask = TCIF_TEXT;
				tie.pszText = const_cast<LPWSTR>(label.c_str());
				TabCtrl_SetItem(m_hTab, static_cast<int>(i), &tie);
			}
			InvalidateRect(m_hTab, NULL, TRUE);
		}
	}
	UpdateTitleAndToolbar();
}

void LogViewerWindow::UpdateTitleAndToolbar()
{
	if (!m_hWnd || !IsWindow(m_hWnd)) return;
	LogSession* active = GetActiveSession();
	std::wstring title;
	if (IsGrouped())
	{
		title = L"CommandTrayHost - " + m_groupName;
		if (active)
		{
			title += L" [" + active->GetTaskName() + L"]";
		}
	}
	else
	{
		title = active ? (L"CommandTrayHost - " + active->GetTaskName()) : L"CommandTrayHost";
	}
	SetWindowTextW(m_hWnd, title.c_str());

	if (m_hBtnOpenDir)
	{
		bool hasFile = active && !active->GetLogFilePath().empty();
		EnableWindow(m_hBtnOpenDir, hasFile);
	}
}

void LogViewerWindow::SwitchToTab(size_t index, bool syncTabControl)
{
	if (m_sessions.empty())
	{
		m_activeIndex = 0;
		if (m_hEdit && IsWindow(m_hEdit)) SetWindowTextW(m_hEdit, L"");
		UpdateTitleAndToolbar();
		return;
	}
	if (index >= m_sessions.size()) index = 0;
	m_activeIndex = index;

	if (syncTabControl && m_hTab && IsWindow(m_hTab))
	{
		if (TabCtrl_GetCurSel(m_hTab) != static_cast<int>(m_activeIndex))
		{
			TabCtrl_SetCurSel(m_hTab, static_cast<int>(m_activeIndex));
		}
	}

	UpdateTitleAndToolbar();

	LogSession* active = GetActiveSession();
	if (active && m_hEdit && IsWindow(m_hEdit))
	{
		active->ResetPendingAppend();
		std::wstring snapshot = active->GetSnapshotText();
		SetWindowTextW(m_hEdit, snapshot.c_str());
		if (m_autoScroll)
		{
			int len = GetWindowTextLengthW(m_hEdit);
			SendMessageW(m_hEdit, EM_SETSEL, len, len);
			SendMessageW(m_hEdit, EM_SCROLLCARET, 0, 0);
		}
	}
}

void LogViewerWindow::ApplyPlacement(const LogViewerPlacement& placement, bool forceAll)
{
	if (!m_hWnd || !IsWindow(m_hWnd)) return;

	const bool applyPos = placement.usePos && (
		forceAll ||
		!m_hasAppliedPlacement ||
		!m_lastAppliedPlacement.usePos ||
		placement.x != m_lastAppliedPlacement.x ||
		placement.y != m_lastAppliedPlacement.y
	);
	const bool applySize = placement.useSize && (
		forceAll ||
		!m_hasAppliedPlacement ||
		!m_lastAppliedPlacement.useSize ||
		placement.cx != m_lastAppliedPlacement.cx ||
		placement.cy != m_lastAppliedPlacement.cy
	);
	const bool applyTopmost = forceAll
		? placement.topmost
		: (!m_hasAppliedPlacement ? placement.topmost : (placement.topmost != m_lastAppliedPlacement.topmost));

	if (applyPos || applySize || applyTopmost)
	{
		UINT uFlags = SWP_NOACTIVATE;
		if (!applyPos) uFlags |= SWP_NOMOVE;
		if (!applySize) uFlags |= SWP_NOSIZE;
		if (!applyTopmost) uFlags |= SWP_NOZORDER;
		SetWindowPos(
			m_hWnd,
			placement.topmost ? HWND_TOPMOST : HWND_NOTOPMOST,
			placement.x,
			placement.y,
			placement.cx,
			placement.cy,
			uFlags
		);
	}

	const bool alphaChanged = forceAll || !m_hasAppliedPlacement || (placement.alpha != m_lastAppliedPlacement.alpha);
	if (alphaChanged)
	{
		if (placement.alpha >= 0 && placement.alpha <= 255)
		{
			set_wnd_alpha(m_hWnd, static_cast<BYTE>(placement.alpha));
		}
		else if (m_hasAppliedPlacement && m_lastAppliedPlacement.alpha >= 0)
		{
			LONG_PTR exStyle = GetWindowLongPtrW(m_hWnd, GWL_EXSTYLE);
			if (exStyle & WS_EX_LAYERED)
			{
				SetWindowLongPtrW(m_hWnd, GWL_EXSTYLE, exStyle & ~WS_EX_LAYERED);
				SetWindowPos(m_hWnd, NULL, 0, 0, 0, 0,
					SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
			}
		}
	}

	m_lastAppliedPlacement = placement;
	m_hasAppliedPlacement = true;
}

void LogViewerWindow::UpdatePlacementIfChanged(const LogViewerPlacement& placement)
{
	if (!m_hWnd || !IsWindow(m_hWnd)) return;
	if (IsVisible() && (!m_hasAppliedPlacement || placement != m_lastAppliedPlacement))
	{
		ApplyPlacement(placement, false);
	}
}

void LogViewerWindow::ShowForSession(
	HINSTANCE hInst, HWND hOwner, LogSession* targetSession, bool show,
	const LogViewerPlacement& placement)
{
	if (!show)
	{
		if (m_hWnd && IsWindow(m_hWnd))
		{
			ShowWindow(m_hWnd, SW_HIDE);
		}
		return;
	}

	HWND wnd = EnsureWindow(hInst, hOwner);
	if (!wnd) return;

	if (targetSession != nullptr)
	{
		ActivateSession(targetSession);
	}

	if (!m_hasAppliedPlacement)
	{
		ApplyPlacement(placement, true);
	}
	else if (placement != m_lastAppliedPlacement)
	{
		ApplyPlacement(placement, false);
	}

	ShowWindow(wnd, SW_SHOW);
	SetForegroundWindow(wnd);
	OnFlushPending();
}

void LogViewerWindow::Destroy()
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
	m_hTab = NULL;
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
	m_hasAppliedPlacement = false;
	m_lastAppliedPlacement = LogViewerPlacement{};
	m_flushPosted.store(false);
}

void LogViewerWindow::NotifySessionUpdated(LogSession* /*session*/)
{
	HWND targetWnd = m_hWnd;
	if (targetWnd != NULL && IsWindow(targetWnd) && !m_flushPosted.exchange(true))
	{
		PostMessageW(targetWnd, WM_LOGVIEWER_FLUSH, 0, 0);
	}
}

void LogViewerWindow::OnFlushPending()
{
	m_flushPosted.store(false);
	if (!m_hEdit || !IsWindow(m_hEdit)) return;

	LogSession* active = GetActiveSession();
	if (!active) return;

	std::wstring chunk;
	std::wstring fullSnapshot;
	bool needFullReset = false;
	int curEditLen = GetWindowTextLengthW(m_hEdit);
	if (!active->ConsumePendingAppend(chunk, needFullReset, fullSnapshot, static_cast<size_t>(curEditLen > 0 ? curEditLen : 0)))
	{
		return;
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

void LogViewerWindow::OnClearClicked()
{
	LogSession* active = GetActiveSession();
	if (active)
	{
		active->ClearBuffer();
	}
	if (m_hEdit && IsWindow(m_hEdit))
	{
		SetWindowTextW(m_hEdit, L"");
	}
}

void LogViewerWindow::OnCopyAllClicked()
{
	LogSession* active = GetActiveSession();
	if (!active) return;

	std::wstring text = active->GetSnapshotText();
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

void LogViewerWindow::OnOpenLogFolderClicked()
{
	LogSession* active = GetActiveSession();
	if (active)
	{
		active->OpenLogFolder();
	}
}

void LogViewerWindow::OnAutoScrollToggled()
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

void LogViewerWindow::OnTabSelectionChanged()
{
	if (!m_hTab || !IsWindow(m_hTab)) return;
	int sel = TabCtrl_GetCurSel(m_hTab);
	if (sel >= 0 && static_cast<size_t>(sel) < m_sessions.size())
	{
		SwitchToTab(static_cast<size_t>(sel), false);
	}
}

void LogViewerWindow::OnResized(int width, int height)
{
	if (m_hTab && IsWindow(m_hTab))
	{
		MoveWindow(m_hTab, 0, kToolbarHeight, width, kTabBarHeight, TRUE);
	}
	if (m_hEdit && IsWindow(m_hEdit))
	{
		int top = GetContentTopOffset();
		int editHeight = height > top ? (height - top) : 0;
		MoveWindow(m_hEdit, 0, top, width, editHeight, TRUE);
	}
}

void LogViewerWindow::OnClosed()
{
	if (m_hWnd && IsWindow(m_hWnd))
	{
		ShowWindow(m_hWnd, SW_HIDE);
	}
}

LRESULT CALLBACK LogViewerWindow::ViewerWndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
	if (msg == WM_NCCREATE)
	{
		CREATESTRUCTW* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
		SetWindowLongPtrW(hWnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
		return DefWindowProcW(hWnd, msg, wParam, lParam);
	}

	LogViewerWindow* self = reinterpret_cast<LogViewerWindow*>(GetWindowLongPtrW(hWnd, GWLP_USERDATA));
	if (!self)
	{
		return DefWindowProcW(hWnd, msg, wParam, lParam);
	}

	switch (msg)
	{
	case WM_SIZE:
		self->OnResized(LOWORD(lParam), HIWORD(lParam));
		return 0;
	case WM_NOTIFY:
	{
		LPNMHDR pnm = reinterpret_cast<LPNMHDR>(lParam);
		if (pnm && pnm->idFrom == IDC_TAB_BAR && pnm->code == TCN_SELCHANGE)
		{
			self->OnTabSelectionChanged();
			return 0;
		}
		break;
	}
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
		self->OnClosed();
		return 0;
	}
	return DefWindowProcW(hWnd, msg, wParam, lParam);
}
