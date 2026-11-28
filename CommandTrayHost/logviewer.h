#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

class LogViewerWindow;

struct LogViewerPlacement
{
	bool topmost = false;
	bool usePos = false;
	int x = 0;
	int y = 0;
	bool useSize = false;
	int cx = 0;
	int cy = 0;
	int alpha = -1;

	bool operator==(const LogViewerPlacement& other) const
	{
		return topmost == other.topmost &&
			usePos == other.usePos && x == other.x && y == other.y &&
			useSize == other.useSize && cx == other.cx && cy == other.cy &&
			alpha == other.alpha;
	}
	bool operator!=(const LogViewerPlacement& other) const
	{
		return !(*this == other);
	}
};

class LogSession
{
public:
	LogSession(
		const std::wstring& taskName,
		const std::wstring& logFilePath,
		uint64_t maxFileBytes,
		int maxFiles,
		bool isZhCn
	);
	~LogSession();

	LogSession(const LogSession&) = delete;
	LogSession& operator=(const LogSession&) = delete;

	void UpdateConfig(
		const std::wstring& taskName,
		const std::wstring& logFilePath,
		uint64_t maxFileBytes,
		int maxFiles,
		bool isZhCn
	);

	// Attach a new stdout/stderr pipe read handle for a newly launched process.
	void AttachPipe(HANDLE hReadPipe);
	// Stop reading the current pipe cleanly using CancelSynchronousIo.
	void StopPipeReader();

	// Append a system notice line (e.g. process started/restarted/exited).
	void AppendSystemLine(const std::wstring& line);

	// Bind or unbind the UI window observing this session.
	void SetAttachedWindow(LogViewerWindow* wnd);
	LogViewerWindow* GetAttachedWindow() const;

	std::wstring GetTaskName() const;
	std::wstring GetTabLabel() const;
	void SetRunning(bool running);
	bool IsRunning() const;
	std::wstring GetLogFilePath() const;
	bool IsZhCn() const;
	bool HasContent() const;
	std::wstring GetSnapshotText() const;

	// Pull pending incremental text for the currently active tab.
	bool ConsumePendingAppend(std::wstring& outChunk, bool& outNeedFullReset, std::wstring& outFullSnapshot, size_t curEditLen);
	void ResetPendingAppend();
	void ClearBuffer();
	void OpenLogFolder() const;

	static constexpr size_t kMaxRingChars = 512 * 1024;

private:
	void PipeReaderLoop(HANDLE hReadPipe);
	void ProcessRawBytes(const char* data, size_t len, std::string& utf8Carry, int& ansiState);
	void AppendDecodedText(const std::wstring& text);
	void WriteToRollingFileLocked(const std::string& utf8Bytes);
	void RotateLogFilesLocked();
	static std::wstring NormalizeNewlinesForEdit(const std::wstring& in);
	static std::string StripAnsiSequences(const char* data, size_t len, int& ansiState);
	static std::wstring DecodeChunkToWide(const std::string& bytes, std::string& utf8Carry);
	static void EnsureParentDirectoryExists(const std::wstring& filePath);

	mutable std::mutex m_mutex;
	std::wstring m_taskName;
	std::wstring m_logFilePath;
	uint64_t m_maxFileBytes;
	int m_maxFiles;
	bool m_isZhCn;
	uint64_t m_currentFileBytes = 0;

	std::wstring m_ringBuffer;
	std::wstring m_pendingAppend;
	LogViewerWindow* m_attachedWindow = nullptr;

	HANDLE m_hReadPipe = NULL;
	std::atomic<bool> m_isRunning{ false };
	std::atomic<bool> m_stopping{ false };
	std::thread m_readerThread;
};

class LogViewerWindow
{
public:
	// Empty groupName => standalone single-task window (no tab bar).
	// Non-empty groupName => tabbed stacked window shared by tasks in the same log_group.
	LogViewerWindow(const std::wstring& groupName, bool isZhCn);
	~LogViewerWindow();

	LogViewerWindow(const LogViewerWindow&) = delete;
	LogViewerWindow& operator=(const LogViewerWindow&) = delete;

	void SetLanguage(bool isZhCn);
	void SetSessions(const std::vector<LogSession*>& sessions);
	const std::vector<LogSession*>& GetSessions() const { return m_sessions; }
	bool IsGrouped() const { return !m_groupName.empty(); }
	const std::wstring& GetGroupName() const { return m_groupName; }

	HWND EnsureWindow(HINSTANCE hInst, HWND hOwner);
	HWND GetHwnd() const { return m_hWnd; }
	bool IsVisible() const;
	LogSession* GetActiveSession() const;
	bool IsSessionActiveAndVisible(const LogSession* session) const;
	void ActivateSession(LogSession* session);

	void ShowForSession(
		HINSTANCE hInst,
		HWND hOwner,
		LogSession* targetSession,
		bool show,
		const LogViewerPlacement& placement
	);
	void UpdatePlacementIfChanged(const LogViewerPlacement& placement);
	void Destroy();

	// Thread-safe notification called by LogSession when new text arrives.
	void NotifySessionUpdated(LogSession* session);
	// Called on UI thread when a session's name/log_file changes.
	void RefreshTabLabels();

	// Internal window proc handlers
	void OnFlushPending();
	void OnClearClicked();
	void OnCopyAllClicked();
	void OnOpenLogFolderClicked();
	void OnAutoScrollToggled();
	void OnTabSelectionChanged();
	void OnResized(int width, int height);
	void OnClosed();

private:
	static ATOM RegisterViewerClass(HINSTANCE hInst);
	static LRESULT CALLBACK ViewerWndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

	void RebuildTabs();
	void SwitchToTab(size_t index, bool syncTabControl);
	void UpdateTitleAndToolbar();
	int GetContentTopOffset() const;
	void ApplyPlacement(const LogViewerPlacement& placement, bool forceAll);

	static constexpr UINT WM_LOGVIEWER_FLUSH = WM_APP + 0x10;
	static constexpr int IDC_CHK_AUTOSCROLL = 1001;
	static constexpr int IDC_BTN_CLEAR = 1002;
	static constexpr int IDC_BTN_COPY = 1003;
	static constexpr int IDC_BTN_OPEN_DIR = 1004;
	static constexpr int IDC_TAB_BAR = 1005;
	static constexpr int IDC_EDIT_LOG = 1006;

	std::wstring m_groupName;
	bool m_isZhCn = false;
	std::vector<LogSession*> m_sessions;
	size_t m_activeIndex = 0;

	std::atomic<bool> m_flushPosted{ false };

	HWND m_hWnd = NULL;
	HWND m_hChkAutoScroll = NULL;
	HWND m_hBtnClear = NULL;
	HWND m_hBtnCopy = NULL;
	HWND m_hBtnOpenDir = NULL;
	HWND m_hTab = NULL;
	HWND m_hEdit = NULL;
	HFONT m_hUiFont = NULL;
	HFONT m_hMonoFont = NULL;
	bool m_autoScroll = true;
	bool m_hasAppliedPlacement = false;
	LogViewerPlacement m_lastAppliedPlacement;
};
