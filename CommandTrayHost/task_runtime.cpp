#include "stdafx.h"
#include "task_runtime.h"
#include "logviewer.h"
#include "CommandTrayHost.h"
#include "utils.hpp"
#include "language.h"

#include <algorithm>
#include <map>

extern nlohmann::json* global_configs_pointer;
extern HINSTANCE hInst;
extern HWND hWnd;
extern BOOL isZHCN;
extern TCHAR szPathToExeDir[MAX_PATH * 10];

namespace
{
	std::vector<std::unique_ptr<TaskRuntime>> g_task_runtimes;

	VOID CALLBACK OnChildProcessExitedCallback(PVOID lpParameter, BOOLEAN /*TimerOrWaitFired*/)
	{
		TaskWaitContext* ctx = reinterpret_cast<TaskWaitContext*>(lpParameter);
		if (ctx && ctx->mainHwnd)
		{
			PostMessageW(
				ctx->mainHwnd,
				WM_CHILD_PROCESS_EXITED,
				static_cast<WPARAM>(ctx->configIndex),
				static_cast<LPARAM>(ctx->generation)
			);
		}
	}

	std::wstring ResolveLogFilePath(const nlohmann::json& jsp)
	{
		std::string logFileUtf8 = jsp.value("log_file", std::string());
		if (logFileUtf8.empty()) return L"";
		std::wstring raw = utf8_to_wstring(logFileUtf8);
		if (raw.length() > 2 && raw[1] == L':')
		{
			return raw;
		}
		TCHAR combined[MAX_PATH * 10] = {};
		if (PathCombineW(combined, szPathToExeDir, raw.c_str()) != NULL)
		{
			return combined;
		}
		return raw;
	}

	std::wstring ToUpperAsciiOrWide(const std::wstring& s)
	{
		std::wstring r = s;
		std::transform(r.begin(), r.end(), r.begin(), [](wchar_t ch) {
			return static_cast<wchar_t>(towupper(ch));
		});
		return r;
	}
}

TaskRuntime::~TaskRuntime()
{
	if (hWait != NULL)
	{
		UnregisterWaitEx(hWait, INVALID_HANDLE_VALUE);
		hWait = NULL;
	}
	if (logSession)
	{
		logSession->StopPipeReader();
		logSession->DestroyViewer();
		logSession.reset();
	}
	if (hJob != NULL)
	{
		CloseHandle(hJob);
		hJob = NULL;
	}
}

void sync_task_runtimes(const nlohmann::json& configs, bool preserve_existing)
{
	if (!configs.is_array()) return;
	const size_t n = configs.size();
	if (!preserve_existing)
	{
		g_task_runtimes.clear();
		g_task_runtimes.resize(n);
		for (size_t i = 0; i < n; ++i)
		{
			g_task_runtimes[i] = std::make_unique<TaskRuntime>();
		}
		return;
	}

	if (g_task_runtimes.size() > n)
	{
		g_task_runtimes.resize(n);
	}
	else if (g_task_runtimes.size() < n)
	{
		size_t oldSize = g_task_runtimes.size();
		g_task_runtimes.resize(n);
		for (size_t i = oldSize; i < n; ++i)
		{
			g_task_runtimes[i] = std::make_unique<TaskRuntime>();
		}
	}

	for (size_t i = 0; i < n; ++i)
	{
		if (!g_task_runtimes[i])
		{
			g_task_runtimes[i] = std::make_unique<TaskRuntime>();
		}
		const auto& cfg = configs[i];
		if (!cfg.value("running", false))
		{
			unregister_task_exit_watch(i, true);
			close_task_job_handle(i);
			if (g_task_runtimes[i]->logSession)
			{
				g_task_runtimes[i]->logSession->StopPipeReader();
			}
		}
		if (g_task_runtimes[i]->logSession)
		{
			std::wstring nameW = utf8_to_wstring(cfg.value("name", std::string()));
			std::wstring logPath = ResolveLogFilePath(cfg);
			uint64_t maxBytes = static_cast<uint64_t>(cfg.value("log_max_size_mb", 5.0) * 1024.0 * 1024.0);
			int maxFiles = cfg.value("log_max_files", 3);
			g_task_runtimes[i]->logSession->UpdateConfig(nameW, logPath, maxBytes, maxFiles, isZHCN != FALSE);
		}
	}
}

void cleanup_all_task_runtimes()
{
	g_task_runtimes.clear();
}

TaskRuntime* get_task_runtime(size_t idx)
{
	if (idx >= g_task_runtimes.size()) return nullptr;
	return g_task_runtimes[idx].get();
}

size_t find_config_index(const nlohmann::json& jsp)
{
	if (!global_configs_pointer) return static_cast<size_t>(-1);
	auto& configs = *global_configs_pointer;
	for (size_t i = 0; i < configs.size(); ++i)
	{
		if (&configs[i] == &jsp)
		{
			return i;
		}
	}
	return static_cast<size_t>(-1);
}

HANDLE create_task_job_object(size_t idx)
{
	TaskRuntime* rt = get_task_runtime(idx);
	if (!rt) return NULL;

	if (rt->hJob != NULL)
	{
		CloseHandle(rt->hJob);
		rt->hJob = NULL;
	}

	HANDLE hJob = CreateJobObjectW(NULL, NULL);
	if (hJob != NULL)
	{
		JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli = {};
		jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
		if (!SetInformationJobObject(hJob, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli)))
		{
			CloseHandle(hJob);
			return NULL;
		}
		rt->hJob = hJob;
	}
	return rt->hJob;
}

bool terminate_and_close_task_job(size_t idx)
{
	TaskRuntime* rt = get_task_runtime(idx);
	if (!rt || rt->hJob == NULL) return false;

	BOOL ok = TerminateJobObject(rt->hJob, 0);
	CloseHandle(rt->hJob);
	rt->hJob = NULL;
	return ok != FALSE;
}

void close_task_job_handle(size_t idx)
{
	TaskRuntime* rt = get_task_runtime(idx);
	if (!rt || rt->hJob == NULL) return;
	CloseHandle(rt->hJob);
	rt->hJob = NULL;
}

void register_task_exit_watch(size_t idx, HANDLE hProcess, HWND hMainWnd)
{
	TaskRuntime* rt = get_task_runtime(idx);
	if (!rt || hProcess == NULL || hMainWnd == NULL) return;

	unregister_task_exit_watch(idx, true);

	rt->generation++;
	rt->waitCtx.mainHwnd = hMainWnd;
	rt->waitCtx.configIndex = idx;
	rt->waitCtx.generation = rt->generation;

	HANDLE hWait = NULL;
	if (RegisterWaitForSingleObject(
		&hWait,
		hProcess,
		OnChildProcessExitedCallback,
		&rt->waitCtx,
		INFINITE,
		WT_EXECUTEONLYONCE))
	{
		rt->hWait = hWait;
	}
}

void unregister_task_exit_watch(size_t idx, bool wait_for_callbacks)
{
	TaskRuntime* rt = get_task_runtime(idx);
	if (!rt) return;

	// Bump generation first so any already-posted WM_CHILD_PROCESS_EXITED becomes stale.
	rt->generation++;
	if (rt->hWait != NULL)
	{
		UnregisterWaitEx(rt->hWait, wait_for_callbacks ? INVALID_HANDLE_VALUE : NULL);
		rt->hWait = NULL;
	}
}

void handle_child_process_exited(size_t idx, uint32_t generation)
{
	if (!global_configs_pointer || idx >= global_configs_pointer->size()) return;
	TaskRuntime* rt = get_task_runtime(idx);
	if (!rt || rt->generation != generation) return;

	auto& itm = (*global_configs_pointer)[idx];
	if (!itm.value("running", false)) return;

	// Release wait handle before closing process handle.
	if (rt->hWait != NULL)
	{
		UnregisterWaitEx(rt->hWait, NULL);
		rt->hWait = NULL;
	}

	HANDLE hProcess = reinterpret_cast<HANDLE>(itm["handle"].get<int64_t>());
	DWORD exitCode = 0;
	if (hProcess != NULL)
	{
		GetExitCodeProcess(hProcess, &exitCode);
		CloseHandle(hProcess);
	}
	close_task_job_handle(idx);

	itm["running"] = false;
	itm["en_job"] = false;
	itm["handle"] = 0;
	itm["pid"] = -1;
	if (!itm.value("use_builtin_console", false))
	{
		itm["hwnd"] = 0;
		itm["win_num"] = 0;
		itm["show"] = false;
	}
	itm["enabled"] = false;

	std::wstring nameW = utf8_to_wstring(itm.value("name", std::string()));
	std::wstring msg;
	if (isZHCN)
	{
		msg = nameW + L" 已意外退出 (退出码: " + std::to_wstring(exitCode) + L")";
	}
	else
	{
		msg = nameW + L" " + utf8_to_wstring(translate("exited unexpectedly"))
			+ L" (exit code: " + std::to_wstring(exitCode) + L")";
	}

	if (rt->logSession)
	{
		rt->logSession->AppendSystemLine(L"[CommandTrayHost] " + msg);
	}

	ShowTrayIcon(msg.c_str(), NIM_MODIFY);
}

LogSession* ensure_task_log_session(size_t idx, const nlohmann::json& jsp)
{
	TaskRuntime* rt = get_task_runtime(idx);
	if (!rt) return nullptr;

	std::wstring nameW = utf8_to_wstring(jsp.value("name", std::string()));
	std::wstring logPath = ResolveLogFilePath(jsp);
	uint64_t maxBytes = static_cast<uint64_t>(jsp.value("log_max_size_mb", 5.0) * 1024.0 * 1024.0);
	int maxFiles = jsp.value("log_max_files", 3);

	if (!rt->logSession)
	{
		rt->logSession = std::make_unique<LogSession>(nameW, logPath, maxBytes, maxFiles, isZHCN != FALSE);
	}
	else
	{
		rt->logSession->UpdateConfig(nameW, logPath, maxBytes, maxFiles, isZHCN != FALSE);
	}
	return rt->logSession.get();
}

void show_hide_task_log_viewer(size_t idx, nlohmann::json& jsp, bool show)
{
	LogSession* session = ensure_task_log_session(idx, jsp);
	if (!session) return;

	bool topmost = jsp.value("topmost", false);
	bool usePos = false;
	bool useSize = false;
	int x = 0, y = 0, cx = 0, cy = 0;
	if (json_object_has_member(jsp, "position") && jsp["position"].is_array() && jsp["position"].size() == 2)
	{
		x = jsp["position"][0];
		y = jsp["position"][1];
		usePos = true;
	}
	if (json_object_has_member(jsp, "size") && jsp["size"].is_array() && jsp["size"].size() == 2)
	{
		cx = jsp["size"][0];
		cy = jsp["size"][1];
		if (cx > 0 && cy > 0) useSize = true;
	}
	int alpha = json_object_has_member(jsp, "alpha") ? jsp["alpha"].get<int>() : -1;

	session->ShowViewer(hInst, hWnd, show, topmost, usePos, x, y, useSize, cx, cy, alpha);
	HWND vHwnd = session->GetViewerHwnd();
	jsp["hwnd"] = reinterpret_cast<int64_t>(vHwnd);
	jsp["win_num"] = vHwnd ? 1 : 0;
	jsp["show"] = show && (vHwnd != NULL);
}

bool build_task_environment_block(const nlohmann::json& jsp, std::vector<wchar_t>& outBlock)
{
	bool hasEnv = json_object_has_member(jsp, "env") && jsp["env"].is_object() && !jsp["env"].empty();
	std::string addPathUtf8 = jsp.value("addition_env_path", std::string());
	bool hasAddPath = !addPathUtf8.empty();

	if (!hasEnv && !hasAddPath)
	{
		return false;
	}

	// Preserve existing environment variables with case-insensitive key lookup.
	struct EnvEntry
	{
		std::wstring key;
		std::wstring value;
	};
	std::vector<std::wstring> specialEntries; // e.g. "=C:=C:\..."
	std::map<std::wstring, EnvEntry> envMap;  // upperKey -> {origKey, value}

	LPWCH rawEnv = GetEnvironmentStringsW();
	if (rawEnv)
	{
		for (LPCWSTR p = rawEnv; *p != L'\0'; p += wcslen(p) + 1)
		{
			std::wstring entry(p);
			if (!entry.empty() && entry[0] == L'=')
			{
				specialEntries.push_back(entry);
				continue;
			}
			size_t eq = entry.find(L'=');
			if (eq != std::wstring::npos && eq > 0)
			{
				std::wstring k = entry.substr(0, eq);
				std::wstring v = entry.substr(eq + 1);
				envMap[ToUpperAsciiOrWide(k)] = { k, v };
			}
		}
		FreeEnvironmentStringsW(rawEnv);
	}

	if (hasAddPath)
	{
		std::wstring addPathW = utf8_to_wstring(addPathUtf8);
		auto it = envMap.find(L"PATH");
		if (it != envMap.end())
		{
			it->second.value = addPathW + L";" + it->second.value;
		}
		else
		{
			envMap[L"PATH"] = { L"PATH", addPathW };
		}
	}

	if (hasEnv)
	{
		for (auto it = jsp["env"].begin(); it != jsp["env"].end(); ++it)
		{
			if (it.value().is_string())
			{
				std::wstring k = utf8_to_wstring(it.key());
				std::wstring v = utf8_to_wstring(it.value().get<std::string>());
				if (!k.empty())
				{
					std::wstring uk = ToUpperAsciiOrWide(k);
					auto existing = envMap.find(uk);
					if (existing != envMap.end())
					{
						existing->second.value = v;
					}
					else
					{
						envMap[uk] = { k, v };
					}
				}
			}
		}
	}

	outBlock.clear();
	for (const auto& sp : specialEntries)
	{
		outBlock.insert(outBlock.end(), sp.begin(), sp.end());
		outBlock.push_back(L'\0');
	}
	for (const auto& kv : envMap)
	{
		const std::wstring line = kv.second.key + L"=" + kv.second.value;
		outBlock.insert(outBlock.end(), line.begin(), line.end());
		outBlock.push_back(L'\0');
	}
	outBlock.push_back(L'\0');
	return true;
}
