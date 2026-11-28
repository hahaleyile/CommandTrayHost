param(
    [string]$ExePath = ""
)

$ErrorActionPreference = "Stop"

if ([string]::IsNullOrWhiteSpace($ExePath)) {
    $ExePath = (Resolve-Path (Join-Path $PSScriptRoot "..\x64\Release\CommandTrayHost.exe")).Path
}

Add-Type -TypeDefinition @"
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Text;

public static class Win32Step2E2E {
    public delegate bool EnumWindowsProc(IntPtr hWnd, IntPtr lParam);

    [DllImport("user32.dll")]
    public static extern bool EnumWindows(EnumWindowsProc lpEnumFunc, IntPtr lParam);

    [DllImport("user32.dll")]
    public static extern bool EnumChildWindows(IntPtr hWndParent, EnumWindowsProc lpEnumFunc, IntPtr lParam);

    [DllImport("user32.dll")]
    public static extern uint GetWindowThreadProcessId(IntPtr hWnd, out uint lpdwProcessId);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    public static extern int GetClassNameW(IntPtr hWnd, StringBuilder lpClassName, int nMaxCount);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    public static extern int GetWindowTextW(IntPtr hWnd, StringBuilder lpString, int nMaxCount);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    public static extern IntPtr SendMessageW(IntPtr hWnd, uint Msg, IntPtr wParam, IntPtr lParam);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    public static extern IntPtr SendMessageTimeoutW(IntPtr hWnd, uint Msg, IntPtr wParam, IntPtr lParam, uint fuFlags, uint uTimeout, out IntPtr lpdwResult);

    [DllImport("user32.dll")]
    public static extern bool PostMessageW(IntPtr hWnd, uint Msg, IntPtr wParam, IntPtr lParam);

    [DllImport("user32.dll")]
    public static extern bool IsWindow(IntPtr hWnd);

    [DllImport("user32.dll")]
    public static extern bool IsWindowVisible(IntPtr hWnd);

    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    public struct PROCESSENTRY32W {
        public uint dwSize;
        public uint cntUsage;
        public uint th32ProcessID;
        public IntPtr th32DefaultHeapID;
        public uint th32ModuleID;
        public uint cntThreads;
        public uint th32ParentProcessID;
        public int pcPriClassBase;
        public uint dwFlags;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 260)]
        public string szExeFile;
    }

    [StructLayout(LayoutKind.Sequential)]
    public struct UNICODE_STRING {
        public ushort Length;
        public ushort MaximumLength;
        public IntPtr Buffer;
    }

    [DllImport("kernel32.dll", SetLastError = true)]
    public static extern IntPtr CreateToolhelp32Snapshot(uint dwFlags, uint th32ProcessID);

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    public static extern bool Process32FirstW(IntPtr hSnapshot, ref PROCESSENTRY32W lppe);

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    public static extern bool Process32NextW(IntPtr hSnapshot, ref PROCESSENTRY32W lppe);

    [DllImport("kernel32.dll", SetLastError = true)]
    public static extern IntPtr OpenProcess(uint dwDesiredAccess, bool bInheritHandle, uint dwProcessId);

    [DllImport("kernel32.dll", SetLastError = true)]
    public static extern bool CloseHandle(IntPtr hObject);

    [DllImport("ntdll.dll")]
    public static extern int NtQueryInformationProcess(IntPtr ProcessHandle, int ProcessInformationClass, IntPtr ProcessInformation, int ProcessInformationLength, out int ReturnLength);

    public static bool SendCommandSafe(IntPtr hWnd, uint msg, IntPtr wParam, IntPtr lParam, uint timeoutMs) {
        IntPtr res;
        return SendMessageTimeoutW(hWnd, msg, wParam, lParam, 0x0002, timeoutMs, out res) != IntPtr.Zero;
    }

    public static string GetProcessCommandLine(uint pid) {
        IntPtr hProc = OpenProcess(0x1000, false, pid);
        if (hProc == IntPtr.Zero) return "";
        try {
            int bufSize = 4096;
            IntPtr buf = Marshal.AllocHGlobal(bufSize);
            try {
                int retLen;
                int status = NtQueryInformationProcess(hProc, 60, buf, bufSize, out retLen);
                if (status != 0) return "";
                UNICODE_STRING us = Marshal.PtrToStructure<UNICODE_STRING>(buf);
                if (us.Buffer == IntPtr.Zero || us.Length == 0) return "";
                return Marshal.PtrToStringUni(us.Buffer, us.Length / 2);
            } finally {
                Marshal.FreeHGlobal(buf);
            }
        } finally {
            CloseHandle(hProc);
        }
    }

    public static Dictionary<uint, string> FindProcessesByCmdSubstring(string needle) {
        var result = new Dictionary<uint, string>();
        IntPtr snap = CreateToolhelp32Snapshot(0x00000002, 0);
        if (snap == IntPtr.Zero || snap == new IntPtr(-1)) return result;
        try {
            PROCESSENTRY32W pe = new PROCESSENTRY32W();
            pe.dwSize = (uint)Marshal.SizeOf(typeof(PROCESSENTRY32W));
            if (Process32FirstW(snap, ref pe)) {
                do {
                    string cmd = GetProcessCommandLine(pe.th32ProcessID);
                    if (!string.IsNullOrEmpty(cmd) && cmd.IndexOf(needle, StringComparison.OrdinalIgnoreCase) >= 0) {
                        result[pe.th32ProcessID] = pe.szExeFile + "|" + cmd;
                    }
                } while (Process32NextW(snap, ref pe));
            }
        } finally {
            CloseHandle(snap);
        }
        return result;
    }

    public static IntPtr FindWindowByPidAndClass(uint pid, string className, string titleContains) {
        IntPtr found = IntPtr.Zero;
        EnumWindows((hWnd, lParam) => {
            uint wpid;
            GetWindowThreadProcessId(hWnd, out wpid);
            if (wpid == pid) {
                var cls = new StringBuilder(256);
                GetClassNameW(hWnd, cls, cls.Capacity);
                if (cls.ToString() == className) {
                    if (string.IsNullOrEmpty(titleContains)) {
                        found = hWnd;
                        return false;
                    }
                    var txt = new StringBuilder(256);
                    GetWindowTextW(hWnd, txt, txt.Capacity);
                    if (txt.ToString().IndexOf(titleContains, StringComparison.OrdinalIgnoreCase) >= 0) {
                        found = hWnd;
                        return false;
                    }
                }
            }
            return true;
        }, IntPtr.Zero);
        return found;
    }

    public static string GetEditControlText(IntPtr viewerHwnd) {
        IntPtr editHwnd = IntPtr.Zero;
        EnumChildWindows(viewerHwnd, (hChild, lParam) => {
            var cls = new StringBuilder(64);
            GetClassNameW(hChild, cls, cls.Capacity);
            if (string.Equals(cls.ToString(), "Edit", StringComparison.OrdinalIgnoreCase)) {
                editHwnd = hChild;
                return false;
            }
            return true;
        }, IntPtr.Zero);
        if (editHwnd == IntPtr.Zero) return "";
        int len = (int)SendMessageW(editHwnd, 0x000E, IntPtr.Zero, IntPtr.Zero);
        if (len <= 0) return "";
        IntPtr buf = Marshal.AllocHGlobal((len + 2) * 2);
        try {
            SendMessageW(editHwnd, 0x000D, new IntPtr(len + 1), buf);
            return Marshal.PtrToStringUni(buf);
        } finally {
            Marshal.FreeHGlobal(buf);
        }
    }
}
"@

$WM_CLOSE = 0x0010
$WM_COMMAND = 0x0111
$WM_USER = 0x0400
$WM_APP = 0x8000
$WM_TASKBARNOTIFY_MENUITEM_RELOAD_CONFIG = $WM_USER + 0x1D
$WM_TASKBARNOTIFY_MENUITEM_COMMAND_BASE = $WM_APP + 0x50

$testDir = Join-Path $env:TEMP ("cth_step2_e2e_" + [Guid]::NewGuid().ToString("N"))
$testExe = Join-Path $testDir "CommandTrayHost.exe"
$testConfig = Join-Path $testDir "config.json"

$script:passed = 0
$script:failed = 0

function Assert-Test {
    param([string]$Name, [bool]$Condition, [string]$Detail = "")
    if ($Condition) {
        $script:passed++
        Write-Output ("[PASS] $Name" + $(if ($Detail) { " ($Detail)" } else { "" }))
    } else {
        $script:failed++
        Write-Output ("[FAIL] $Name" + $(if ($Detail) { " ($Detail)" } else { "" }))
    }
}

function Wait-Until {
    param([scriptblock]$Cond, [int]$TimeoutMs = 6000, [int]$StepMs = 150)
    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    while ($sw.ElapsedMilliseconds -lt $TimeoutMs) {
        if (& $Cond) { return $true }
        Start-Sleep -Milliseconds $StepMs
    }
    return (& $Cond)
}

function Send-MenuCmd {
    param([IntPtr]$Hwnd, [int]$CmdId)
    [void][Win32Step2E2E]::SendCommandSafe($Hwnd, $WM_COMMAND, [IntPtr]$CmdId, [IntPtr]::Zero, 5000)
}

function Read-Utf8Shared {
    param([string]$Path)
    if (-not (Test-Path $Path)) { return "" }
    $fs = [System.IO.File]::Open($Path, [System.IO.FileMode]::Open, [System.IO.FileAccess]::Read, [System.IO.FileShare]::ReadWrite)
    try {
        $sr = New-Object System.IO.StreamReader($fs, [System.Text.Encoding]::UTF8, $true)
        try { return $sr.ReadToEnd() } finally { $sr.Dispose() }
    } finally {
        $fs.Dispose()
    }
}

$proc = $null
$hwnd = [IntPtr]::Zero

try {
    New-Item -ItemType Directory -Path $testDir -Force | Out-Null
    Copy-Item $ExePath $testExe -Force

    $viewerScript = Join-Path $testDir "emit_logs.ps1"
    @'
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
$esc = [char]27
for ($i = 1; $i -le 40; $i++) {
    [Console]::WriteLine("$esc[32mLINE_$i 中文测试输出_0123456789_ABCDEFGHIJKLMNOPQRSTUVWXYZ_PAD_0123456789$esc[0m")
    if ($i % 10 -eq 0) {
        [Console]::Out.Flush()
        Start-Sleep -Milliseconds 50
    }
}
[Console]::Out.Flush()
Start-Sleep -Seconds 60
'@ | Set-Content -Path $viewerScript -Encoding UTF8

    $envScript = Join-Path $testDir "emit_env.ps1"
    @'
Write-Output ("ENV_CHECK_1=" + $env:CTH_TEST_VAR)
Write-Output ("ENV_CHECK_2=" + $env:CTH_PROXY)
[Console]::Out.Flush()
Start-Sleep -Seconds 60
'@ | Set-Content -Path $envScript -Encoding UTF8

    $crashScript = Join-Path $testDir "crash_exit.ps1"
    @'
Write-Output "CRASH_TASK_STARTED_MARKER"
[Console]::Out.Flush()
Start-Sleep -Milliseconds 800
exit 42
'@ | Set-Content -Path $crashScript -Encoding UTF8

    $configStep2 = @'
{
    "configs": [
        {
            "name": "Tree_Task",
            "path": "C:\\Windows\\System32",
            "cmd": "cmd.exe /c cmd.exe /k title STEP2_GRANDCHILD_141",
            "working_directory": "",
            "addition_env_path": "",
            "use_builtin_console": false,
            "is_gui": false,
            "enabled": true
        },
        {
            "name": "Viewer_Roll_Task",
            "path": "C:\\Windows\\System32\\WindowsPowerShell\\v1.0",
            "cmd": "powershell.exe -NoProfile -ExecutionPolicy Bypass -File emit_logs.ps1",
            "working_directory": ">",
            "addition_env_path": "",
            "use_builtin_console": true,
            "is_gui": false,
            "enabled": true,
            "log_file": "logs\\viewer_test.log",
            "log_max_size_mb": 0.001,
            "log_max_files": 2
        },
        {
            "name": "Env_Task",
            "path": "C:\\Windows\\System32\\WindowsPowerShell\\v1.0",
            "cmd": "powershell.exe -NoProfile -ExecutionPolicy Bypass -File emit_env.ps1",
            "working_directory": ">",
            "addition_env_path": "",
            "use_builtin_console": true,
            "is_gui": false,
            "enabled": true,
            "log_file": "logs\\env_test.log",
            "env": {
                "CTH_TEST_VAR": "hello_from_cth_env",
                "CTH_PROXY": "socks5://127.0.0.1:43080"
            }
        },
        {
            "name": "Crash_Watch_Task",
            "path": "C:\\Windows\\System32\\WindowsPowerShell\\v1.0",
            "cmd": "powershell.exe -NoProfile -ExecutionPolicy Bypass -File crash_exit.ps1",
            "working_directory": ">",
            "addition_env_path": "",
            "use_builtin_console": true,
            "is_gui": false,
            "enabled": true,
            "log_file": "logs\\crash_test.log"
        }
    ],
    "global": true,
    "require_admin": false,
    "lang": "zh-CN",
    "enable_groups": false,
    "left_click": [0, 1],
    "enable_cache": false,
    "conform_cache_expire": false,
    "enable_hotkey": false,
    "start_show_silent": true,
    "auto_hot_reloading_config": true,
    "auto_update": false
}
'@
    [System.IO.File]::WriteAllText($testConfig, $configStep2, (New-Object System.Text.UTF8Encoding($false)))

    $proc = Start-Process -FilePath $testExe -WorkingDirectory $testDir -PassThru
    $okHwnd = Wait-Until { $script:hwnd = [Win32Step2E2E]::FindWindowByPidAndClass([uint32]$proc.Id, "command-tray-host", ""); $script:hwnd -ne [IntPtr]::Zero } 5000
    Assert-Test "T16-prep Launch CommandTrayHost for Step 2 tests" ($okHwnd -and -not $proc.HasExited) "pid=$($proc.Id)"

    $okGrand = Wait-Until { ([Win32Step2E2E]::FindProcessesByCmdSubstring("STEP2_GRANDCHILD_141")).Count -ge 2 } 5000
    $beforeTreeCnt = ([Win32Step2E2E]::FindProcessesByCmdSubstring("STEP2_GRANDCHILD_141")).Count
    Send-MenuCmd $hwnd ($WM_TASKBARNOTIFY_MENUITEM_COMMAND_BASE + 0 * 0x10 + 3)
    $okTreeKilled = Wait-Until { ([Win32Step2E2E]::FindProcessesByCmdSubstring("STEP2_GRANDCHILD_141")).Count -eq 0 } 5000
    Assert-Test "T16 Per-task nested Job Object kills parent + grandchild cleanly" ($okGrand -and $okTreeKilled) "before=$beforeTreeCnt after=$((([Win32Step2E2E]::FindProcessesByCmdSubstring('STEP2_GRANDCHILD_141')).Count))"

    $log0 = Join-Path $testDir "logs\viewer_test.log"
    $log1 = Join-Path $testDir "logs\viewer_test.log.1"
    $log2 = Join-Path $testDir "logs\viewer_test.log.2"
    $log3 = Join-Path $testDir "logs\viewer_test.log.3"
    $okRoll = Wait-Until { (Test-Path $log0) -and (Test-Path $log1) -and (Test-Path $log2) } 8000
    $allRollText = ""
    foreach ($lf in @($log2, $log1, $log0)) {
        if (Test-Path $lf) { $allRollText += (Read-Utf8Shared $lf) }
    }
    $hasChinese = $allRollText.Contains("中文测试输出") -and $allRollText.Contains("LINE_40")
    $noAnsi = -not $allRollText.Contains("[32m") -and -not $allRollText.Contains([string][char]27)
    $cappedFiles = -not (Test-Path $log3)
    Assert-Test "T17 Rolling log files created, max_files capped, UTF-8 Chinese intact & ANSI stripped" ($okRoll -and $hasChinese -and $noAnsi -and $cappedFiles) "log0=$(Test-Path $log0) log1=$(Test-Path $log1) log2=$(Test-Path $log2) log3=$(Test-Path $log3)"

    $cmdShowViewer = $WM_TASKBARNOTIFY_MENUITEM_COMMAND_BASE + 1 * 0x10 + 2
    Send-MenuCmd $hwnd $cmdShowViewer
    $viewerHwnd = [IntPtr]::Zero
    $okViewer = Wait-Until { $script:viewerHwnd = [Win32Step2E2E]::FindWindowByPidAndClass([uint32]$proc.Id, "command-tray-host-logviewer", "Viewer_Roll_Task"); $script:viewerHwnd -ne [IntPtr]::Zero -and [Win32Step2E2E]::IsWindowVisible($script:viewerHwnd) } 5000
    $viewerText1 = if ($okViewer) { [Win32Step2E2E]::GetEditControlText($viewerHwnd) } else { "" }
    $hasBeforeRestart = $viewerText1.Contains("LINE_1 ") -and $viewerText1.Contains("中文测试输出") -and (-not $viewerText1.Contains("[32m"))

    Send-MenuCmd $hwnd ($WM_TASKBARNOTIFY_MENUITEM_COMMAND_BASE + 1 * 0x10 + 4)
    $okRestartedLog = Wait-Until { $t = [Win32Step2E2E]::GetEditControlText($viewerHwnd); $t.Contains("--- Restarted (PID:") -and $t.Contains("LINE_1 ") } 8000

    [void][Win32Step2E2E]::PostMessageW($viewerHwnd, $WM_CLOSE, [IntPtr]::Zero, [IntPtr]::Zero)
    $okHidden = Wait-Until { [Win32Step2E2E]::IsWindow($viewerHwnd) -and (-not [Win32Step2E2E]::IsWindowVisible($viewerHwnd)) } 3000
    Send-MenuCmd $hwnd $cmdShowViewer
    $okReopened = Wait-Until { [Win32Step2E2E]::IsWindowVisible($viewerHwnd) } 3000
    $viewerText3 = [Win32Step2E2E]::GetEditControlText($viewerHwnd)
    [void][Win32Step2E2E]::PostMessageW($viewerHwnd, $WM_CLOSE, [IntPtr]::Zero, [IntPtr]::Zero)
    Assert-Test "T18 Lightweight log viewer shows logs, preserves history across restart & hides on close" ($okViewer -and $hasBeforeRestart -and $okRestartedLog -and $okHidden -and $okReopened -and $viewerText3.Contains("--- Restarted (PID:")) "viewerHwnd=$viewerHwnd len=$($viewerText3.Length)"

    $envLog = Join-Path $testDir "logs\env_test.log"
    $okEnv = Wait-Until {
        if (Test-Path $envLog) {
            $et = Read-Utf8Shared $envLog
            return $et.Contains("ENV_CHECK_1=hello_from_cth_env") -and $et.Contains("ENV_CHECK_2=socks5://127.0.0.1:43080")
        }
        return $false
    } 8000
    Assert-Test "T19 Per-task custom env variables propagated to child process" $okEnv "envLogExists=$(Test-Path $envLog)"

    $crashLog = Join-Path $testDir "logs\crash_test.log"
    $okCrashNotified = Wait-Until {
        if (Test-Path $crashLog) {
            $ct = Read-Utf8Shared $crashLog
            return $ct.Contains("CRASH_TASK_STARTED_MARKER") -and $ct.Contains("已意外退出 (退出码: 42)")
        }
        return $false
    } 8000
    Start-Sleep -Milliseconds 1000
    $crashLogFinal = Read-Utf8Shared $crashLog
    $startCount = ([regex]::Matches($crashLogFinal, "CRASH_TASK_STARTED_MARKER")).Count
    Assert-Test "T20 Background exit monitor logs unexpected exit (code 42) & does not auto-restart" ($okCrashNotified -and $startCount -eq 1 -and (-not $proc.HasExited)) "startCount=$startCount logTail=$($crashLogFinal.Replace("`r",'').Replace("`n",' | '))"

    $configReloaded = @'
{
    "configs": [
        {
            "name": "Manual_Reload_Added",
            "path": "C:\\Windows\\System32",
            "cmd": "cmd.exe /k title STEP2_RELOAD_999",
            "working_directory": "",
            "addition_env_path": "",
            "use_builtin_console": false,
            "is_gui": false,
            "enabled": true
        }
    ],
    "global": true,
    "require_admin": false,
    "lang": "zh-CN",
    "enable_groups": false,
    "left_click": [0],
    "enable_cache": false,
    "conform_cache_expire": false,
    "enable_hotkey": false,
    "start_show_silent": true,
    "auto_hot_reloading_config": true,
    "auto_update": false
}
'@
    [System.IO.File]::WriteAllText($testConfig, $configReloaded, (New-Object System.Text.UTF8Encoding($false)))
    Send-MenuCmd $hwnd $WM_TASKBARNOTIFY_MENUITEM_RELOAD_CONFIG
    $okReload = Wait-Until { ([Win32Step2E2E]::FindProcessesByCmdSubstring("STEP2_RELOAD_999")).Count -ge 1 } 6000
    Assert-Test "T21 Manual Reload Config command reloads config and starts new task" ($okReload -and (-not $proc.HasExited)) "found=$((([Win32Step2E2E]::FindProcessesByCmdSubstring('STEP2_RELOAD_999')).Count))"

    [void][Win32Step2E2E]::PostMessageW($hwnd, $WM_CLOSE, [IntPtr]::Zero, [IntPtr]::Zero)
    $exitedOk = $proc.WaitForExit(5000)
    Start-Sleep -Milliseconds 300
    $remReload = ([Win32Step2E2E]::FindProcessesByCmdSubstring("STEP2_RELOAD_999")).Count
    $remGrand = ([Win32Step2E2E]::FindProcessesByCmdSubstring("STEP2_GRANDCHILD_141")).Count
    Assert-Test "T22 Graceful WM_CLOSE destroys viewers and cleans up all child trees" ($exitedOk -and $remReload -eq 0 -and $remGrand -eq 0) "exitCode=$($proc.ExitCode)"
    $proc = $null
}
finally {
    if ($proc -and -not $proc.HasExited) {
        if ($hwnd -ne [IntPtr]::Zero) {
            [void][Win32Step2E2E]::PostMessageW($hwnd, $WM_CLOSE, [IntPtr]::Zero, [IntPtr]::Zero)
            $null = $proc.WaitForExit(3000)
        }
        if (-not $proc.HasExited) {
            Stop-Process -Id $proc.Id -Force -ErrorAction SilentlyContinue
        }
    }
    foreach ($needle in @("STEP2_GRANDCHILD_141", "STEP2_RELOAD_999", "emit_logs.ps1", "emit_env.ps1", "crash_exit.ps1")) {
        $left = [Win32Step2E2E]::FindProcessesByCmdSubstring($needle)
        foreach ($p in $left.Keys) {
            Stop-Process -Id ([int]$p) -Force -ErrorAction SilentlyContinue
        }
    }
    if (Test-Path $testDir) {
        Start-Sleep -Milliseconds 200
        Remove-Item $testDir -Recurse -Force -ErrorAction SilentlyContinue
    }
}

Write-Output ""
Write-Output "=== STEP 2 E2E SUMMARY: PASSED=$($script:passed) FAILED=$($script:failed) ==="
if ($script:failed -gt 0) { exit 1 } else { exit 0 }
