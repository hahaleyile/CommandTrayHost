#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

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
	// Stop reading the current pipe (blocks briefly until reader thread exits after child terminates).
	void StopPipeReader();

	// Append a system notice line (e.g. process started/restarted/exited).
	void AppendSystemLine(const std::wstring& line);

	// Viewer window operations (must be called on the UI thread).
	HWND EnsureViewerWindow(HINSTANCE hInst, HWND hOwner);
	HWND GetViewerHwnd() const { return m_hWnd; }
	void ShowViewer(HINSTANCE hInst, HWND hOwner, bool show, bool topmost, bool usePos, int x, int y, bool useSize, int cx, int cy, int alpha);
	void DestroyViewer();

	bool HasContent() const;
	std::wstring GetSnapshotText() const;

	// Internal callbacks used by window proc
	void OnFlushPending();
	void OnClearClicked();
	void OnCopyAllClicked();
	void OnOpenLogFolderClicked();
	void OnAutoScrollToggled();
	void OnViewerResized(int width, int height);
	void OnViewerClosed();

private:
	static ATOM RegisterViewerClass(HINSTANCE hInst);
	static LRESULT CALLBACK ViewerWndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

	void PipeReaderLoop(HANDLE hReadPipe);
	void ProcessRawBytes(const char* data, size_t len, std::string& utf8Carry, int& ansiState);
	void AppendDecodedText(const std::wstring& text);
	void WriteToRollingFileLocked(const std::string& utf8Bytes);
	void RotateLogFilesLocked();
	static std::wstring NormalizeNewlinesForEdit(const std::wstring& in);
	static std::string StripAnsiSequences(const char* data, size_t len, int& ansiState);
	static std::wstring DecodeChunkToWide(const std::string& bytes, std::string& utf8Carry);
	static void EnsureParentDirectoryExists(const std::wstring& filePath);

	static constexpr size_t kMaxRingChars = 512 * 1024;
	static constexpr UINT WM_LOGVIEWER_FLUSH = WM_APP + 0x10;
	static constexpr int IDC_CHK_AUTOSCROLL = 1001;
	static constexpr int IDC_BTN_CLEAR = 1002;
	static constexpr int IDC_BTN_COPY = 1003;
	static constexpr int IDC_BTN_OPEN_DIR = 1004;
	static constexpr int IDC_EDIT_LOG = 1005;

	mutable std::mutex m_mutex;
	std::wstring m_taskName;
	std::wstring m_logFilePath;
	uint64_t m_maxFileBytes;
	int m_maxFiles;
	bool m_isZhCn;
	uint64_t m_currentFileBytes = 0;

	std::wstring m_ringBuffer;
	std::wstring m_pendingAppend;
	std::atomic<bool> m_flushPosted{ false };

	HANDLE m_hReadPipe = NULL;
	std::atomic<bool> m_stopping{ false };
	std::thread m_readerThread;

	HWND m_hWnd = NULL;
	HWND m_hChkAutoScroll = NULL;
	HWND m_hBtnClear = NULL;
	HWND m_hBtnCopy = NULL;
	HWND m_hBtnOpenDir = NULL;
	HWND m_hEdit = NULL;
	HFONT m_hUiFont = NULL;
	HFONT m_hMonoFont = NULL;
	bool m_autoScroll = true;
	bool m_viewerPositioned = false;
};
