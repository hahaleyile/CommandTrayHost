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

public static class Win32CoreE2E {
    public delegate bool EnumWindowsProc(IntPtr hWnd, IntPtr lParam);

    [DllImport("user32.dll")]
    public static extern bool EnumWindows(EnumWindowsProc lpEnumFunc, IntPtr lParam);

    [DllImport("user32.dll")]
    public static extern uint GetWindowThreadProcessId(IntPtr hWnd, out uint lpdwProcessId);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    public static extern int GetClassNameW(IntPtr hWnd, StringBuilder lpClassName, int nMaxCount);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    public static extern IntPtr SendMessageTimeoutW(IntPtr hWnd, uint Msg, IntPtr wParam, IntPtr lParam, uint fuFlags, uint uTimeout, out IntPtr lpdwResult);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    public static extern int GetWindowTextW(IntPtr hWnd, StringBuilder lpString, int nMaxCount);

    public static bool SendCommandSafe(IntPtr hWnd, uint msg, IntPtr wParam, IntPtr lParam, uint timeoutMs) {
        IntPtr res;
        return SendMessageTimeoutW(hWnd, msg, wParam, lParam, 0x0002, timeoutMs, out res) != IntPtr.Zero;
    }

    [DllImport("user32.dll")]
    public static extern bool PostMessageW(IntPtr hWnd, uint Msg, IntPtr wParam, IntPtr lParam);

    [DllImport("user32.dll")]
    public static extern bool ShowWindow(IntPtr hWnd, int nCmdShow);

    [DllImport("user32.dll")]
    public static extern bool IsWindowVisible(IntPtr hWnd);

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode)]
    public static extern IntPtr LoadLibraryExW(string lpFileName, IntPtr hFile, uint dwFlags);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    public static extern int LoadStringW(IntPtr hInstance, uint uID, StringBuilder lpBuffer, int nBufferMax);

    [DllImport("kernel32.dll")]
    public static extern bool FreeLibrary(IntPtr hModule);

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

    public static Dictionary<uint, string> GetChildProcesses(uint parentPid) {
        var result = new Dictionary<uint, string>();
        IntPtr snap = CreateToolhelp32Snapshot(0x00000002, 0);
        if (snap == IntPtr.Zero || snap == new IntPtr(-1)) return result;
        try {
            PROCESSENTRY32W pe = new PROCESSENTRY32W();
            pe.dwSize = (uint)Marshal.SizeOf(typeof(PROCESSENTRY32W));
            if (Process32FirstW(snap, ref pe)) {
                do {
                    if (pe.th32ParentProcessID == parentPid) {
                        string cmd = GetProcessCommandLine(pe.th32ProcessID);
                        result[pe.th32ProcessID] = pe.szExeFile + "|" + cmd;
                    }
                } while (Process32NextW(snap, ref pe));
            }
        } finally {
            CloseHandle(snap);
        }
        return result;
    }

    public static IntPtr FindMainWindow(uint pid, string className) {
        IntPtr found = IntPtr.Zero;
        EnumWindows((hWnd, lParam) => {
            uint wpid;
            GetWindowThreadProcessId(hWnd, out wpid);
            if (wpid == pid) {
                var sb = new StringBuilder(256);
                GetClassNameW(hWnd, sb, sb.Capacity);
                if (string.IsNullOrEmpty(className) || sb.ToString() == className) {
                    found = hWnd;
                    return false;
                }
            }
            return true;
        }, IntPtr.Zero);
        return found;
    }

    public static IntPtr FindAnyWindowByPid(uint pid) {
        return FindMainWindow(pid, null);
    }
}
"@

$WM_CLOSE = 0x0010
$WM_CANCELMODE = 0x001F
$WM_COMMAND = 0x0111
$WM_RBUTTONUP = 0x0205
$WM_USER = 0x0400
$WM_APP = 0x8000

$WM_TASKBARNOTIFY = $WM_USER + 0x20
$WM_TASKBARNOTIFY_MENUITEM_HIDEALL = $WM_USER + 0x13
$WM_TASKBARNOTIFY_MENUITEM_DISABLEALL = $WM_USER + 0x14
$WM_TASKBARNOTIFY_MENUITEM_ENABLEALL = $WM_USER + 0x15
$WM_TASKBARNOTIFY_MENUITEM_SHOWALL = $WM_USER + 0x16
$WM_TASKBARNOTIFY_MENUITEM_ENABLE_DEFAULT = $WM_USER + 0x1A
$WM_TASKBARNOTIFY_MENUITEM_RESTART_DEFAULT = $WM_USER + 0x1B
$WM_TASKBARNOTIFY_MENUITEM_COMMAND_BASE = $WM_APP + 0x50
$SW_HIDE = 0

$testDir = Join-Path $env:TEMP ("cth_core_e2e_" + [Guid]::NewGuid().ToString("N"))
$testExe = Join-Path $testDir "CommandTrayHost.exe"
$testConfig = Join-Path $testDir "config.json"
$testCache = Join-Path $testDir "command_tray_host.cache"
$testCronLog = Join-Path $testDir "中文定时日志.log"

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

function Get-ChildTagMap {
    param([int]$ParentPid)
    $map = @{}
    $procs = [Win32CoreE2E]::GetChildProcesses([uint32]$ParentPid)
    foreach ($kv in $procs.GetEnumerator()) {
        if ($kv.Value -match "(?i)TAG_(\d+)") {
            $map[$Matches[1]] = [int]$kv.Key
        }
    }
    return $map
}

function Wait-Until {
    param([scriptblock]$Cond, [int]$TimeoutMs = 5000, [int]$StepMs = 150)
    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    while ($sw.ElapsedMilliseconds -lt $TimeoutMs) {
        if (& $Cond) { return $true }
        Start-Sleep -Milliseconds $StepMs
    }
    return (& $Cond)
}

function Stop-TestInstance {
    param($Proc, [IntPtr]$Hwnd)
    if ($Proc -and -not $Proc.HasExited) {
        if ($Hwnd -ne [IntPtr]::Zero) {
            [void][Win32CoreE2E]::PostMessageW($Hwnd, $WM_CLOSE, [IntPtr]::Zero, [IntPtr]::Zero)
            $null = $Proc.WaitForExit(4000)
        }
        if (-not $Proc.HasExited) {
            Stop-Process -Id $Proc.Id -Force -ErrorAction SilentlyContinue
            $null = $Proc.WaitForExit(2000)
        }
    }
    if ($Proc) {
        $leftovers = [Win32CoreE2E]::GetChildProcesses([uint32]$Proc.Id)
        foreach ($pidKey in $leftovers.Keys) {
            Stop-Process -Id ([int]$pidKey) -Force -ErrorAction SilentlyContinue
        }
    }
}

function Send-MenuCmd {
    param([IntPtr]$Hwnd, [int]$CmdId)
    [void][Win32CoreE2E]::SendCommandSafe($Hwnd, $WM_COMMAND, [IntPtr]$CmdId, [IntPtr]::Zero, 5000)
}

$proc = $null
$hwnd = [IntPtr]::Zero

try {
    New-Item -ItemType Directory -Path $testDir -Force | Out-Null
    Copy-Item $ExePath $testExe -Force

    # T1: Resource string verification
    $hMod = [Win32CoreE2E]::LoadLibraryExW($testExe, [IntPtr]::Zero, 2)
    $sb = New-Object System.Text.StringBuilder 1024
    $len = [Win32CoreE2E]::LoadStringW($hMod, 2, $sb, $sb.Capacity)
    [void][Win32CoreE2E]::FreeLibrary($hMod)
    $resStr = $sb.ToString()
    Assert-Test "T1 Resource Chinese balloon string intact" ($resStr.Contains("CommandTrayHost 已经启动，可自定义单击托盘行为、右击显示菜单内容。") -and $resStr.EndsWith("`n")) "len=$len"

    $config1 = @'
{
    "configs": [
        {
            "name": "Excl_A",
            "path": "C:\\Windows\\System32",
            "cmd": "cmd.exe /k title TAG_121",
            "working_directory": "",
            "addition_env_path": "",
            "use_builtin_console": false,
            "is_gui": false,
            "enabled": false,
            "exclusion_id": 1
        },
        {
            "name": "Excl_B",
            "path": "C:\\Windows\\System32",
            "cmd": "cmd.exe /k title TAG_122",
            "working_directory": "",
            "addition_env_path": "",
            "use_builtin_console": false,
            "is_gui": false,
            "enabled": true,
            "exclusion_id": 1
        },
        {
            "name": "Normal_C",
            "path": "C:\\Windows\\System32",
            "cmd": "cmd.exe /k title TAG_123",
            "working_directory": "",
            "addition_env_path": "",
            "use_builtin_console": false,
            "is_gui": false,
            "enabled": true
        },
        {
            "name": "Normal_D",
            "path": "C:\\Windows\\System32",
            "cmd": "cmd.exe /k title TAG_124",
            "working_directory": "",
            "addition_env_path": "",
            "use_builtin_console": false,
            "is_gui": false,
            "enabled": false
        },
        {
            "name": "Cron_Stop",
            "path": "C:\\Windows\\System32",
            "cmd": "cmd.exe /k title TAG_125",
            "working_directory": "",
            "addition_env_path": "",
            "use_builtin_console": false,
            "is_gui": false,
            "enabled": false,
            "ignore_all": true,
            "crontab_config": {
                "crontab": "* * * * * *",
                "method": "stop",
                "count": 1,
                "enabled": true,
                "log": "中文定时日志.log",
                "log_level": 2
            }
        },
        {
            "name": "Short_Exit",
            "path": "C:\\Windows\\System32\\WindowsPowerShell\\v1.0",
            "cmd": "powershell.exe -NoProfile -Command Start-Sleep -Milliseconds 1200; Write-Output TAG_2",
            "working_directory": "",
            "addition_env_path": "",
            "use_builtin_console": false,
            "is_gui": false,
            "enabled": false,
            "ignore_all": true
        }
    ],
    "global": true,
    "require_admin": false,
    "lang": "zh-CN",
    "enable_groups": false,
    "left_click": [0, 1, 2, 3],
    "enable_cache": false,
    "conform_cache_expire": false,
    "enable_hotkey": false,
    "start_show_silent": true,
    "auto_hot_reloading_config": true,
    "auto_update": false
}
'@
    [System.IO.File]::WriteAllText($testConfig, $config1, (New-Object System.Text.UTF8Encoding($false)))

    $proc = Start-Process -FilePath $testExe -WorkingDirectory $testDir -PassThru
    $okHwnd = Wait-Until { $script:hwnd = [Win32CoreE2E]::FindMainWindow([uint32]$proc.Id, "command-tray-host"); $script:hwnd -ne [IntPtr]::Zero } 5000
    Assert-Test "T2 Launch CommandTrayHost and locate main HWND" ($okHwnd -and -not $proc.HasExited) "pid=$($proc.Id) hwnd=$hwnd"

    $okInit = Wait-Until { $m = Get-ChildTagMap $proc.Id; $m.ContainsKey("122") -and $m.ContainsKey("123") } 5000
    $m = Get-ChildTagMap $proc.Id
    Assert-Test "T3 Initial startup runs only default enabled (B, C)" ($okInit -and (-not $m.ContainsKey("121")) -and (-not $m.ContainsKey("124"))) "running=$($m.Keys -join ',')"

    $okCron = Wait-Until { Test-Path $testCronLog } 3500
    $cronContent = if ($okCron) { Get-Content $testCronLog -Raw -ErrorAction SilentlyContinue } else { "" }
    Assert-Test "T4 Crontab method='stop' count=1 no crash & writes Chinese log" ($okCron -and (-not $proc.HasExited) -and $cronContent.Contains("Cron_Stop")) "logBytes=$($cronContent.Length)"

    Send-MenuCmd $hwnd $WM_TASKBARNOTIFY_MENUITEM_DISABLEALL
    $okDis = Wait-Until { (Get-ChildTagMap $proc.Id).Count -eq 0 } 5000
    Send-MenuCmd $hwnd $WM_TASKBARNOTIFY_MENUITEM_DISABLEALL
    Start-Sleep -Milliseconds 300
    Send-MenuCmd $hwnd $WM_TASKBARNOTIFY_MENUITEM_ENABLEALL
    $okRecB = Wait-Until { $m2 = Get-ChildTagMap $proc.Id; $m2.ContainsKey("122") -and $m2.ContainsKey("123") -and $m2.ContainsKey("124") } 5000
    $m2 = Get-ChildTagMap $proc.Id
    Assert-Test "T5 Disable All (x2) -> Enable All restores Excl_B + C,D without Excl_A" ($okDis -and $okRecB -and (-not $m2.ContainsKey("121"))) "running=$($m2.Keys -join ',')"

    $cmdToggleA = $WM_TASKBARNOTIFY_MENUITEM_COMMAND_BASE + 0 * 0x10 + 3
    Send-MenuCmd $hwnd $cmdToggleA
    $okSwA = Wait-Until { $m3 = Get-ChildTagMap $proc.Id; $m3.ContainsKey("121") -and (-not $m3.ContainsKey("122")) } 5000
    Assert-Test "T6 Manual enable Excl_A kills Excl_B" $okSwA "running=$((Get-ChildTagMap $proc.Id).Keys -join ',')"

    Send-MenuCmd $hwnd $WM_TASKBARNOTIFY_MENUITEM_DISABLEALL
    $null = Wait-Until { (Get-ChildTagMap $proc.Id).Count -eq 0 } 5000
    Send-MenuCmd $hwnd $WM_TASKBARNOTIFY_MENUITEM_ENABLEALL
    $okRecA = Wait-Until { $m4 = Get-ChildTagMap $proc.Id; $m4.ContainsKey("121") -and $m4.ContainsKey("123") -and $m4.ContainsKey("124") } 5000
    $m4 = Get-ChildTagMap $proc.Id
    Assert-Test "T7 Disable All -> Enable All remembers switched Excl_A" ($okRecA -and (-not $m4.ContainsKey("122"))) "running=$($m4.Keys -join ',')"

    $pidC_before = $m4["123"]
    $pidD_before = $m4["124"]
    Send-MenuCmd $hwnd $WM_TASKBARNOTIFY_MENUITEM_ENABLE_DEFAULT
    $okEnDef = Wait-Until { $m5 = Get-ChildTagMap $proc.Id; $m5.ContainsKey("122") -and (-not $m5.ContainsKey("121")) } 5000
    $m5 = Get-ChildTagMap $proc.Id
    Assert-Test "T8 Enable Default switches Excl_A->Excl_B and preserves C,D" ($okEnDef -and $m5["123"] -eq $pidC_before -and $m5["124"] -eq $pidD_before) "running=$($m5.Keys -join ',')"

    $pidB_before = $m5["122"]
    $pidC_before2 = $m5["123"]
    $pidD_before2 = $m5["124"]
    Send-MenuCmd $hwnd $WM_TASKBARNOTIFY_MENUITEM_RESTART_DEFAULT
    $okReDef = Wait-Until { $m6 = Get-ChildTagMap $proc.Id; $m6.ContainsKey("122") -and $m6.ContainsKey("123") -and ($m6["122"] -ne $pidB_before) -and ($m6["123"] -ne $pidC_before2) } 5000
    $m6 = Get-ChildTagMap $proc.Id
    Assert-Test "T9 Restart Default restarts B,C and leaves D untouched" ($okReDef -and ($m6["124"] -eq $pidD_before2) -and (-not $m6.ContainsKey("121"))) "B:$pidB_before->$($m6['122']) C:$pidC_before2->$($m6['123']) D:$pidD_before2->$($m6['124'])"

    Send-MenuCmd $hwnd $WM_TASKBARNOTIFY_MENUITEM_DISABLEALL
    $null = Wait-Until { (Get-ChildTagMap $proc.Id).Count -eq 0 } 5000
    Send-MenuCmd $hwnd $WM_TASKBARNOTIFY_MENUITEM_ENABLE_DEFAULT
    $okDisEnDef = Wait-Until { $m7 = Get-ChildTagMap $proc.Id; $m7.ContainsKey("122") -and $m7.ContainsKey("123") } 5000
    $m7 = Get-ChildTagMap $proc.Id
    Assert-Test "T10 Disable All -> Enable Default starts only B,C" ($okDisEnDef -and (-not $m7.ContainsKey("121")) -and (-not $m7.ContainsKey("124"))) "running=$($m7.Keys -join ',')"

    Send-MenuCmd $hwnd $WM_TASKBARNOTIFY_MENUITEM_DISABLEALL
    $null = Wait-Until { (Get-ChildTagMap $proc.Id).Count -eq 0 } 5000
    Send-MenuCmd $hwnd $WM_TASKBARNOTIFY_MENUITEM_RESTART_DEFAULT
    $okDisReDef = Wait-Until { $m8 = Get-ChildTagMap $proc.Id; $m8.ContainsKey("122") -and $m8.ContainsKey("123") } 5000
    $m8 = Get-ChildTagMap $proc.Id
    Assert-Test "T11 Disable All -> Restart Default starts only B,C" ($okDisReDef -and (-not $m8.ContainsKey("121")) -and (-not $m8.ContainsKey("124"))) "running=$($m8.Keys -join ',')"

    $cmdShowB = $WM_TASKBARNOTIFY_MENUITEM_COMMAND_BASE + 1 * 0x10 + 2
    Send-MenuCmd $hwnd $cmdShowB
    Start-Sleep -Milliseconds 300
    $childHwndB = [Win32CoreE2E]::FindAnyWindowByPid([uint32]$m8["122"])
    if ($childHwndB -ne [IntPtr]::Zero) {
        [void][Win32CoreE2E]::ShowWindow($childHwndB, $SW_HIDE)
        Start-Sleep -Milliseconds 150
        [void][Win32CoreE2E]::PostMessageW($hwnd, $WM_TASKBARNOTIFY, [IntPtr]::Zero, [IntPtr]$WM_RBUTTONUP)
        Start-Sleep -Milliseconds 350
        [void][Win32CoreE2E]::PostMessageW($hwnd, $WM_CANCELMODE, [IntPtr]::Zero, [IntPtr]::Zero)
        Start-Sleep -Milliseconds 200
        Send-MenuCmd $hwnd $cmdShowB
        Start-Sleep -Milliseconds 200
        $visAfter = [Win32CoreE2E]::IsWindowVisible($childHwndB)
        Send-MenuCmd $hwnd $WM_TASKBARNOTIFY_MENUITEM_HIDEALL
        Start-Sleep -Milliseconds 200
        Assert-Test "T12 Visibility mismatch sync does not overwrite hwnd/crash" ((-not $proc.HasExited) -and $visAfter) "childHwndB=$childHwndB visAfterToggle=$visAfter"
    } else {
        Assert-Test "T12 Visibility mismatch sync (headless/no console hwnd)" (-not $proc.HasExited) "childHwndB=0"
    }

    $cmdToggleShort = $WM_TASKBARNOTIFY_MENUITEM_COMMAND_BASE + 5 * 0x10 + 3
    Send-MenuCmd $hwnd $cmdToggleShort
    $null = Wait-Until { (Get-ChildTagMap $proc.Id).ContainsKey("2") } 3000
    $okExited = Wait-Until { -not (Get-ChildTagMap $proc.Id).ContainsKey("2") } 5000
    [void][Win32CoreE2E]::PostMessageW($hwnd, $WM_TASKBARNOTIFY, [IntPtr]::Zero, [IntPtr]$WM_RBUTTONUP)
    Start-Sleep -Milliseconds 300
    [void][Win32CoreE2E]::PostMessageW($hwnd, $WM_CANCELMODE, [IntPtr]::Zero, [IntPtr]::Zero)
    Start-Sleep -Milliseconds 200
    Assert-Test "T13 Exited child detected & cleaned up safely" ($okExited -and (-not $proc.HasExited)) ""

    $cthPid1 = $proc.Id
    [void][Win32CoreE2E]::PostMessageW($hwnd, $WM_CLOSE, [IntPtr]::Zero, [IntPtr]::Zero)
    $exitedGracefully = $proc.WaitForExit(5000)
    Start-Sleep -Milliseconds 300
    $remainingChildren = [Win32CoreE2E]::GetChildProcesses([uint32]$cthPid1)
    Assert-Test "T14 Graceful WM_CLOSE terminates app & all children" ($exitedGracefully -and ($remainingChildren.Count -eq 0)) "exitCode=$($proc.ExitCode)"
    $proc = $null
    $hwnd = [IntPtr]::Zero

    # T15: Cache enabled + hot reload with reordered items
    $config2 = @'
{
    "configs": [
        {
            "name": "Item_One",
            "path": "C:\\Windows\\System32",
            "cmd": "cmd.exe /k title TAG_131",
            "working_directory": "",
            "addition_env_path": "",
            "use_builtin_console": false,
            "is_gui": false,
            "enabled": true
        },
        {
            "name": "Item_Two",
            "path": "C:\\Windows\\System32",
            "cmd": "cmd.exe /k title TAG_132",
            "working_directory": "",
            "addition_env_path": "",
            "use_builtin_console": false,
            "is_gui": false,
            "enabled": false
        }
    ],
    "global": true,
    "require_admin": false,
    "lang": "zh-CN",
    "enable_groups": false,
    "left_click": [0, 1],
    "enable_cache": true,
    "conform_cache_expire": true,
    "disable_cache_position": false,
    "disable_cache_size": false,
    "disable_cache_enabled": false,
    "disable_cache_show": false,
    "disable_cache_alpha": true,
    "enable_hotkey": false,
    "start_show_silent": true,
    "auto_hot_reloading_config": true,
    "auto_update": false
}
'@
    [System.IO.File]::WriteAllText($testConfig, $config2, (New-Object System.Text.UTF8Encoding($false)))
    $proc = Start-Process -FilePath $testExe -WorkingDirectory $testDir -PassThru
    $okHwnd2 = Wait-Until { $script:hwnd = [Win32CoreE2E]::FindMainWindow([uint32]$proc.Id, "command-tray-host"); $script:hwnd -ne [IntPtr]::Zero } 5000
    $okCache = Wait-Until { (Test-Path $testCache) -and (Get-ChildTagMap $proc.Id).ContainsKey("131") } 5000

    Start-Sleep -Milliseconds 400
    $config2Swapped = @'
{
    "configs": [
        {
            "name": "Item_Two",
            "path": "C:\\Windows\\System32",
            "cmd": "cmd.exe /k title TAG_132",
            "working_directory": "",
            "addition_env_path": "",
            "use_builtin_console": false,
            "is_gui": false,
            "enabled": false
        },
        {
            "name": "Item_One",
            "path": "C:\\Windows\\System32",
            "cmd": "cmd.exe /k title TAG_131",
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
    "left_click": [0, 1],
    "enable_cache": true,
    "conform_cache_expire": true,
    "disable_cache_position": false,
    "disable_cache_size": false,
    "disable_cache_enabled": false,
    "disable_cache_show": false,
    "disable_cache_alpha": true,
    "enable_hotkey": false,
    "start_show_silent": true,
    "auto_hot_reloading_config": true,
    "auto_update": false
}
'@
    [System.IO.File]::WriteAllText($testConfig, $config2Swapped, (New-Object System.Text.UTF8Encoding($false)))
    Start-Sleep -Milliseconds 1200
    $mSwap = Get-ChildTagMap $proc.Id
    Assert-Test "T15 Cache + hot-reload with swapped order succeeds without deadlock" ($okHwnd2 -and $okCache -and (-not $proc.HasExited) -and $mSwap.ContainsKey("131") -and (-not $mSwap.ContainsKey("132"))) "running=$($mSwap.Keys -join ',')"

    Stop-TestInstance $proc $hwnd
    $proc = $null
    $hwnd = [IntPtr]::Zero
}
finally {
    Stop-TestInstance $proc $hwnd
    if (Test-Path $testDir) {
        Start-Sleep -Milliseconds 200
        Remove-Item $testDir -Recurse -Force -ErrorAction SilentlyContinue
    }
}

Write-Output ""
Write-Output "=== CORE E2E SUMMARY: PASSED=$($script:passed) FAILED=$($script:failed) ==="
if ($script:failed -gt 0) { exit 1 } else { exit 0 }
