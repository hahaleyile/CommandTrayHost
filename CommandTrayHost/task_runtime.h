#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

class LogSession;
class LogViewerWindow;

struct TaskWaitContext
{
	HWND mainHwnd = NULL;
	size_t configIndex = 0;
	uint32_t generation = 0;
};

struct TaskRuntime
{
	HANDLE hJob = NULL;
	HANDLE hWait = NULL;
	uint32_t generation = 0;
	TaskWaitContext waitCtx;
	std::wstring logGroup;
	std::unique_ptr<LogSession> logSession;
	std::unique_ptr<LogViewerWindow> standaloneViewer;

	TaskRuntime() = default;
	~TaskRuntime();
	TaskRuntime(const TaskRuntime&) = delete;
	TaskRuntime& operator=(const TaskRuntime&) = delete;
};

// Synchronize task runtime table and grouped viewer windows with global_configs_pointer.
void sync_task_runtimes(const nlohmann::json& configs, bool preserve_existing);
void cleanup_all_task_runtimes();

TaskRuntime* get_task_runtime(size_t idx);
size_t find_config_index(const nlohmann::json& jsp);

// Per-task nested Job Object helpers.
HANDLE create_task_job_object(size_t idx);
bool terminate_and_close_task_job(size_t idx);
void close_task_job_handle(size_t idx);

// Zero-polling process exit watch (RegisterWaitForSingleObject -> posts WM_CHILD_PROCESS_EXITED).
void register_task_exit_watch(size_t idx, HANDLE hProcess, HWND hMainWnd);
void unregister_task_exit_watch(size_t idx, bool wait_for_callbacks = true);
void handle_child_process_exited(size_t idx, uint32_t generation);

// Builtin console / standalone & grouped tabbed log viewer helpers.
LogSession* ensure_task_log_session(size_t idx, const nlohmann::json& jsp);
void set_task_log_running(size_t idx, bool running);
LogViewerWindow* get_task_viewer_window(size_t idx);
LogViewerWindow* ensure_task_viewer_window(size_t idx, const nlohmann::json& jsp);
bool is_task_viewer_active_and_visible(size_t idx);
bool has_task_viewer_or_log(size_t idx);
void show_hide_task_log_viewer(size_t idx, nlohmann::json& jsp, bool show);
void toggle_task_log_viewer(size_t idx, nlohmann::json& jsp, bool prefer_switch_tab);

// Environment block builder for per-task "env" object and "addition_env_path".
bool build_task_environment_block(const nlohmann::json& jsp, std::vector<wchar_t>& outBlock);
