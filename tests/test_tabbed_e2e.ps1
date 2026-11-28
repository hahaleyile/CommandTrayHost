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

public static class Win32TabbedE2E {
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

    [DllImport("user32.dll")]
    public static extern int GetDlgCtrlID(IntPtr hWndCtl);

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

    [DllImport("user32.dll")]
    public static extern bool IsWindowEnabled(IntPtr hWnd);

    [StructLayout(LayoutKind.Sequential)]
    public struct RECT {
        public int Left;
        public int Top;
        public int Right;
        public int Bottom;
    }

    [DllImport("user32.dll")]
    public static extern bool GetWindowRect(IntPtr hWnd, out RECT lpRect);

    [DllImport("user32.dll")]
    public static extern IntPtr GetWindowLongPtrW(IntPtr hWnd, int nIndex);

    [DllImport("user32.dll")]
    public static extern bool GetLayeredWindowAttributes(IntPtr hwnd, out uint pcrKey, out byte pbAlpha, out uint pdwFlags);

    [DllImport("user32.dll")]
    public static extern int GetSystemMetrics(int nIndex);

    public static int[] GetRectXYWH(IntPtr hWnd) {
        RECT r;
        if (!GetWindowRect(hWnd, out r)) return new int[] { -1, -1, -1, -1 };
        return new int[] { r.Left, r.Top, r.Right - r.Left, r.Bottom - r.Top };
    }

    public static bool IsTopmost(IntPtr hWnd) {
        long ex = GetWindowLongPtrW(hWnd, -20).ToInt64();
        return (ex & 0x00000008L) != 0;
    }

    public static bool IsLayered(IntPtr hWnd) {
        long ex = GetWindowLongPtrW(hWnd, -20).ToInt64();
        return (ex & 0x00080000L) != 0;
    }

    public static int GetAlpha(IntPtr hWnd) {
        if (!IsLayered(hWnd)) return -1;
        uint key, flags;
        byte alpha;
        if (!GetLayeredWindowAttributes(hWnd, out key, out alpha, out flags)) return -1;
        return alpha;
    }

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

    [DllImport("kernel32.dll", SetLastError = true)]
    public static extern IntPtr VirtualAllocEx(IntPtr hProcess, IntPtr lpAddress, UIntPtr dwSize, uint flAllocationType, uint flProtect);

    [DllImport("kernel32.dll", SetLastError = true)]
    public static extern bool VirtualFreeEx(IntPtr hProcess, IntPtr lpAddress, UIntPtr dwSize, uint dwFreeType);

    [DllImport("kernel32.dll", SetLastError = true)]
    public static extern bool WriteProcessMemory(IntPtr hProcess, IntPtr lpBaseAddress, byte[] lpBuffer, UIntPtr nSize, out UIntPtr lpNumberOfBytesWritten);

    [DllImport("kernel32.dll", SetLastError = true)]
    public static extern bool ReadProcessMemory(IntPtr hProcess, IntPtr lpBaseAddress, byte[] lpBuffer, UIntPtr nSize, out UIntPtr lpNumberOfBytesRead);

    [StructLayout(LayoutKind.Sequential)]
    public struct TCITEMW {
        public uint mask;
        public uint dwState;
        public uint dwStateMask;
        public IntPtr pszText;
        public int cchTextMax;
        public int iImage;
        public IntPtr lParam;
    }

    public static string GetTabText(uint targetPid, IntPtr tabHwnd, int index) {
        IntPtr hProc = OpenProcess(0x0038, false, targetPid);
        if (hProc == IntPtr.Zero) return "";
        IntPtr remoteBuf = IntPtr.Zero;
        try {
            int itemSize = Marshal.SizeOf(typeof(TCITEMW));
            int textBytes = 512;
            remoteBuf = VirtualAllocEx(hProc, IntPtr.Zero, new UIntPtr((uint)(itemSize + textBytes)), 0x3000, 0x04);
            if (remoteBuf == IntPtr.Zero) return "";
            IntPtr remoteText = IntPtr.Add(remoteBuf, itemSize);

            TCITEMW item = new TCITEMW();
            item.mask = 0x0001;
            item.pszText = remoteText;
            item.cchTextMax = 256;

            byte[] itemBytes = new byte[itemSize];
            IntPtr localPtr = Marshal.AllocHGlobal(itemSize);
            try {
                Marshal.StructureToPtr(item, localPtr, false);
                Marshal.Copy(localPtr, itemBytes, 0, itemSize);
            } finally {
                Marshal.FreeHGlobal(localPtr);
            }

            UIntPtr written;
            if (!WriteProcessMemory(hProc, remoteBuf, itemBytes, new UIntPtr((uint)itemSize), out written)) return "";
            IntPtr ok = SendMessageW(tabHwnd, 0x133C, new IntPtr(index), remoteBuf);
            if (ok == IntPtr.Zero) return "";

            byte[] outText = new byte[textBytes];
            UIntPtr read;
            if (!ReadProcessMemory(hProc, remoteText, outText, new UIntPtr((uint)textBytes), out read)) return "";
            string s = Encoding.Unicode.GetString(outText);
            int nul = s.IndexOf('\0');
            return nul >= 0 ? s.Substring(0, nul) : s;
        } finally {
            if (remoteBuf != IntPtr.Zero) VirtualFreeEx(hProc, remoteBuf, UIntPtr.Zero, 0x8000);
            CloseHandle(hProc);
        }
    }

    [DllImport("ntdll.dll")]
    public static extern int NtQueryInformationProcess(IntPtr ProcessHandle, int ProcessInformationClass, IntPtr ProcessInformation, int ProcessInformationLength, out int ReturnLength);

    public static bool SendMsgSafe(IntPtr hWnd, uint msg, IntPtr wParam, IntPtr lParam, uint timeoutMs) {
        IntPtr res;
        return SendMessageTimeoutW(hWnd, msg, wParam, lParam, 0x0002, timeoutMs, out res) != IntPtr.Zero;
    }

    public static string GetTitle(IntPtr hWnd) {
        var sb = new StringBuilder(512);
        GetWindowTextW(hWnd, sb, sb.Capacity);
        return sb.ToString();
    }

    public static List<IntPtr> FindAllWindowsByPidAndClass(uint pid, string className) {
        var list = new List<IntPtr>();
        EnumWindows((hWnd, lParam) => {
            uint wpid;
            GetWindowThreadProcessId(hWnd, out wpid);
            if (wpid == pid) {
                var cls = new StringBuilder(256);
                GetClassNameW(hWnd, cls, cls.Capacity);
                if (cls.ToString() == className) {
                    list.Add(hWnd);
                }
            }
            return true;
        }, IntPtr.Zero);
        return list;
    }

    public static IntPtr FindWindowByPidAndClass(uint pid, string className, string titleContains) {
        foreach (var hWnd in FindAllWindowsByPidAndClass(pid, className)) {
            if (string.IsNullOrEmpty(titleContains)) return hWnd;
            if (GetTitle(hWnd).IndexOf(titleContains, StringComparison.OrdinalIgnoreCase) >= 0) {
                return hWnd;
            }
        }
        return IntPtr.Zero;
    }

    public static IntPtr FindChildByClass(IntPtr parentHwnd, string className) {
        IntPtr found = IntPtr.Zero;
        EnumChildWindows(parentHwnd, (hChild, lParam) => {
            var cls = new StringBuilder(128);
            GetClassNameW(hChild, cls, cls.Capacity);
            if (string.Equals(cls.ToString(), className, StringComparison.OrdinalIgnoreCase)) {
                found = hChild;
                return false;
            }
            return true;
        }, IntPtr.Zero);
        return found;
    }

    public static IntPtr FindChildById(IntPtr parentHwnd, int ctrlId) {
        IntPtr found = IntPtr.Zero;
        EnumChildWindows(parentHwnd, (hChild, lParam) => {
            if (GetDlgCtrlID(hChild) == ctrlId) {
                found = hChild;
                return false;
            }
            return true;
        }, IntPtr.Zero);
        return found;
    }

    public static string GetEditControlText(IntPtr viewerHwnd) {
        IntPtr editHwnd = FindChildByClass(viewerHwnd, "Edit");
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
}
"@

$WM_CLOSE = 0x0010
$WM_COMMAND = 0x0111
$WM_LBUTTONUP = 0x0202
$WM_USER = 0x0400
$WM_APP = 0x8000

$WM_TASKBARNOTIFY = $WM_USER + 0x20
$WM_TASKBARNOTIFY_MENUITEM_HIDEALL = $WM_USER + 0x13
$WM_TASKBARNOTIFY_MENUITEM_SHOWALL = $WM_USER + 0x16
$WM_TASKBARNOTIFY_MENUITEM_RELOAD_CONFIG = $WM_USER + 0x1D
$WM_TASKBARNOTIFY_MENUITEM_COMMAND_BASE = $WM_APP + 0x50

$TCM_GETITEMCOUNT = 0x1304
$TCM_GETCURSEL = 0x130B
$TCM_SETCURFOCUS = 0x1330

$IDC_BTN_CLEAR = 1002
$IDC_BTN_OPEN_DIR = 1004

$testDir = Join-Path $env:TEMP ("cth_tabbed_e2e_" + [Guid]::NewGuid().ToString("N"))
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
    [void][Win32TabbedE2E]::SendMsgSafe($Hwnd, $WM_COMMAND, [IntPtr]$CmdId, [IntPtr]::Zero, 5000)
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

function Get-VisibleViewerWindows {
    param([uint32]$TargetPid)
    $all = [Win32TabbedE2E]::FindAllWindowsByPidAndClass($TargetPid, "command-tray-host-logviewer")
    $vis = @()
    foreach ($w in $all) {
        if ([Win32TabbedE2E]::IsWindowVisible($w)) { $vis += $w }
    }
    return ,$vis
}

$proc = $null
$hwnd = [IntPtr]::Zero

try {
    New-Item -ItemType Directory -Path $testDir -Force | Out-Null
    Copy-Item $ExePath $testExe -Force

    $emitScript = Join-Path $testDir "emit_tag.ps1"
    @'
param([string]$Tag)
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
[Console]::WriteLine("START_" + $Tag + " 中文日志内容")
[Console]::Out.Flush()
Start-Sleep -Seconds 90
'@ | Set-Content -Path $emitScript -Encoding UTF8

    $configTabbed = @'
{
    "configs": [
        {
            "name": "Mihomo_Rule",
            "path": "C:\\Windows\\System32\\WindowsPowerShell\\v1.0",
            "cmd": "powershell.exe -NoProfile -ExecutionPolicy Bypass -File emit_tag.ps1 -Tag RULE_TAG_BETA",
            "working_directory": ">",
            "addition_env_path": "",
            "use_builtin_console": true,
            "log_group": "Mihomo",
            "position": [50, 60],
            "size": [620, 410],
            "topmost": true,
            "exclusion_id": 1,
            "is_gui": false,
            "enabled": false
        },
        {
            "name": "Mihomo_Global",
            "path": "C:\\Windows\\System32\\WindowsPowerShell\\v1.0",
            "cmd": "powershell.exe -NoProfile -ExecutionPolicy Bypass -File emit_tag.ps1 -Tag GLOBAL_TAG_ALPHA",
            "working_directory": ">",
            "addition_env_path": "",
            "use_builtin_console": true,
            "log_group": "Mihomo",
            "log_file": "logs\\mihomo_global.log",
            "position": [500, 300],
            "size": [900, 600],
            "topmost": false,
            "exclusion_id": 1,
            "is_gui": false,
            "enabled": true
        },
        {
            "name": "Standalone_SideBySide",
            "path": "C:\\Windows\\System32\\WindowsPowerShell\\v1.0",
            "cmd": "powershell.exe -NoProfile -ExecutionPolicy Bypass -File emit_tag.ps1 -Tag STANDALONE_TAG_GAMMA",
            "working_directory": ">",
            "addition_env_path": "",
            "use_builtin_console": true,
            "log_file": "logs\\standalone.log",
            "is_gui": false,
            "enabled": true
        }
    ],
    "global": true,
    "require_admin": false,
    "lang": "zh-CN",
    "enable_groups": false,
    "left_click": [0, 1, 2],
    "enable_cache": false,
    "conform_cache_expire": false,
    "enable_hotkey": false,
    "start_show_silent": true,
    "auto_hot_reloading_config": true,
    "auto_update": false
}
'@
    [System.IO.File]::WriteAllText($testConfig, $configTabbed, (New-Object System.Text.UTF8Encoding($false)))

    $proc = Start-Process -FilePath $testExe -WorkingDirectory $testDir -PassThru
    $okHwnd = Wait-Until { $script:hwnd = [Win32TabbedE2E]::FindWindowByPidAndClass([uint32]$proc.Id, "command-tray-host", ""); $script:hwnd -ne [IntPtr]::Zero } 5000
    Assert-Test "T23-prep Launch CommandTrayHost for tabbed group tests" ($okHwnd -and -not $proc.HasExited) "pid=$($proc.Id)"

    $globalLog = Join-Path $testDir "logs\mihomo_global.log"
    $standaloneLog = Join-Path $testDir "logs\standalone.log"
    $okStartupLogs = Wait-Until {
        (Test-Path $globalLog) -and (Test-Path $standaloneLog) -and
        ((Read-Utf8Shared $globalLog).Contains("START_GLOBAL_TAG_ALPHA")) -and
        ((Read-Utf8Shared $standaloneLog).Contains("START_STANDALONE_TAG_GAMMA"))
    } 10000

    Send-MenuCmd $hwnd ($WM_TASKBARNOTIFY_MENUITEM_COMMAND_BASE + 1 * 0x10 + 2)
    Send-MenuCmd $hwnd ($WM_TASKBARNOTIFY_MENUITEM_COMMAND_BASE + 2 * 0x10 + 2)

    $grpHwnd = [IntPtr]::Zero
    $stdHwnd = [IntPtr]::Zero
    $okBothVis = Wait-Until {
        $script:grpHwnd = [Win32TabbedE2E]::FindWindowByPidAndClass([uint32]$proc.Id, "command-tray-host-logviewer", "Mihomo [Mihomo_Global]")
        $script:stdHwnd = [Win32TabbedE2E]::FindWindowByPidAndClass([uint32]$proc.Id, "command-tray-host-logviewer", "Standalone_SideBySide")
        $script:grpHwnd -ne [IntPtr]::Zero -and $script:stdHwnd -ne [IntPtr]::Zero -and
        $script:grpHwnd -ne $script:stdHwnd -and
        [Win32TabbedE2E]::IsWindowVisible($script:grpHwnd) -and [Win32TabbedE2E]::IsWindowVisible($script:stdHwnd)
    } 5000

    $tabHwnd = if ($grpHwnd -ne [IntPtr]::Zero) { [Win32TabbedE2E]::FindChildByClass($grpHwnd, "SysTabControl32") } else { [IntPtr]::Zero }
    $stdTabHwnd = if ($stdHwnd -ne [IntPtr]::Zero) { [Win32TabbedE2E]::FindChildByClass($stdHwnd, "SysTabControl32") } else { [IntPtr]::Zero }
    $tabCount = if ($tabHwnd -ne [IntPtr]::Zero) { [int][Win32TabbedE2E]::SendMessageW($tabHwnd, $TCM_GETITEMCOUNT, [IntPtr]::Zero, [IntPtr]::Zero) } else { -1 }
    $tabSel = if ($tabHwnd -ne [IntPtr]::Zero) { [int][Win32TabbedE2E]::SendMessageW($tabHwnd, $TCM_GETCURSEL, [IntPtr]::Zero, [IntPtr]::Zero) } else { -1 }
    $grpText = if ($grpHwnd -ne [IntPtr]::Zero) { [Win32TabbedE2E]::GetEditControlText($grpHwnd) } else { "" }
    $stdText = if ($stdHwnd -ne [IntPtr]::Zero) { [Win32TabbedE2E]::GetEditControlText($stdHwnd) } else { "" }
    $openDirBtn = if ($grpHwnd -ne [IntPtr]::Zero) { [Win32TabbedE2E]::FindChildById($grpHwnd, $IDC_BTN_OPEN_DIR) } else { [IntPtr]::Zero }
    $openDirEnabledGlobal = if ($openDirBtn -ne [IntPtr]::Zero) { [Win32TabbedE2E]::IsWindowEnabled($openDirBtn) } else { $false }
    $grpRect0 = if ($grpHwnd -ne [IntPtr]::Zero) { [Win32TabbedE2E]::GetRectXYWH($grpHwnd) } else { @(-1,-1,-1,-1) }
    $grpTopmost0 = if ($grpHwnd -ne [IntPtr]::Zero) { [Win32TabbedE2E]::IsTopmost($grpHwnd) } else { $false }
    $okDeterministicFallback = ($grpRect0[0] -eq 50 -and $grpRect0[1] -eq 60 -and $grpRect0[2] -eq 620 -and $grpRect0[3] -eq 410 -and $grpTopmost0)
    $tab0TextInit = if ($tabHwnd -ne [IntPtr]::Zero) { [Win32TabbedE2E]::GetTabText([uint32]$proc.Id, $tabHwnd, 0) } else { "" }
    $tab1TextInit = if ($tabHwnd -ne [IntPtr]::Zero) { [Win32TabbedE2E]::GetTabText([uint32]$proc.Id, $tabHwnd, 1) } else { "" }
    $bullet = [string][char]0x25CF
    $okInitTabLabels = ($tab0TextInit -eq "Mihomo_Rule") -and ($tab1TextInit -eq ($bullet + " Mihomo_Global"))

    Assert-Test "T23 Grouped tabbed window & standalone window coexist + deterministic fallback placement + running tab indicator" (
        $okStartupLogs -and $okBothVis -and
        $tabHwnd -ne [IntPtr]::Zero -and $stdTabHwnd -eq [IntPtr]::Zero -and
        $tabCount -eq 2 -and $tabSel -eq 1 -and
        $grpText.Contains("START_GLOBAL_TAG_ALPHA") -and
        $stdText.Contains("START_STANDALONE_TAG_GAMMA") -and
        $openDirEnabledGlobal -and $okDeterministicFallback -and $okInitTabLabels
    ) "tabs=$tabCount sel=$tabSel rect=($($grpRect0 -join ',')) topmost=$grpTopmost0 tab0='$tab0TextInit' tab1='$tab1TextInit'"

    Send-MenuCmd $hwnd ($WM_TASKBARNOTIFY_MENUITEM_COMMAND_BASE + 0 * 0x10 + 2)
    $okSwitched = Wait-Until {
        [Win32TabbedE2E]::IsWindowVisible($grpHwnd) -and
        ([int][Win32TabbedE2E]::SendMessageW($tabHwnd, $TCM_GETCURSEL, [IntPtr]::Zero, [IntPtr]::Zero) -eq 0) -and
        ([Win32TabbedE2E]::GetTitle($grpHwnd).Contains("Mihomo [Mihomo_Rule]"))
    } 3000
    $ruleTextEmpty = -not ([Win32TabbedE2E]::GetEditControlText($grpHwnd).Contains("START_GLOBAL_TAG_ALPHA"))
    $openDirDisabledRule = -not [Win32TabbedE2E]::IsWindowEnabled($openDirBtn)

    Send-MenuCmd $hwnd ($WM_TASKBARNOTIFY_MENUITEM_COMMAND_BASE + 0 * 0x10 + 2)
    $okGrpHidden = Wait-Until { (-not [Win32TabbedE2E]::IsWindowVisible($grpHwnd)) -and [Win32TabbedE2E]::IsWindowVisible($stdHwnd) } 3000
    Assert-Test "T24 Submenu switches to inactive sibling tab and hides only when active tab clicked again" (
        $okSwitched -and $ruleTextEmpty -and $openDirDisabledRule -and $okGrpHidden
    ) "titleAfterSwitch=$([Win32TabbedE2E]::GetTitle($grpHwnd))"

    Send-MenuCmd $hwnd ($WM_TASKBARNOTIFY_MENUITEM_COMMAND_BASE + 0 * 0x10 + 3)
    Send-MenuCmd $hwnd ($WM_TASKBARNOTIFY_MENUITEM_COMMAND_BASE + 0 * 0x10 + 2)
    $okRuleOutput = Wait-Until {
        [Win32TabbedE2E]::IsWindowVisible($grpHwnd) -and
        ([Win32TabbedE2E]::GetEditControlText($grpHwnd).Contains("START_RULE_TAG_BETA"))
    } 10000

    [void][Win32TabbedE2E]::SendMsgSafe($tabHwnd, $TCM_SETCURFOCUS, [IntPtr]1, [IntPtr]::Zero, 3000)
    $okTabCtrlSwitched = Wait-Until {
        ([int][Win32TabbedE2E]::SendMessageW($tabHwnd, $TCM_GETCURSEL, [IntPtr]::Zero, [IntPtr]::Zero) -eq 1) -and
        ([Win32TabbedE2E]::GetTitle($grpHwnd).Contains("Mihomo [Mihomo_Global]")) -and
        ([Win32TabbedE2E]::GetEditControlText($grpHwnd).Contains("START_GLOBAL_TAG_ALPHA"))
    } 3000

    [void][Win32TabbedE2E]::SendMsgSafe($grpHwnd, $WM_COMMAND, [IntPtr]$IDC_BTN_CLEAR, [IntPtr]::Zero, 3000)
    $okClearedTab1 = Wait-Until { ([Win32TabbedE2E]::GetEditControlText($grpHwnd)).Length -eq 0 } 3000
    [void][Win32TabbedE2E]::SendMsgSafe($tabHwnd, $TCM_SETCURFOCUS, [IntPtr]0, [IntPtr]::Zero, 3000)
    $okTab0Intact = Wait-Until {
        ([Win32TabbedE2E]::GetTitle($grpHwnd).Contains("Mihomo [Mihomo_Rule]")) -and
        ([Win32TabbedE2E]::GetEditControlText($grpHwnd).Contains("START_RULE_TAG_BETA"))
    } 3000
    $tab0TextAfter = [Win32TabbedE2E]::GetTabText([uint32]$proc.Id, $tabHwnd, 0)
    $tab1TextAfter = [Win32TabbedE2E]::GetTabText([uint32]$proc.Id, $tabHwnd, 1)
    $okFlippedTabLabels = ($tab0TextAfter -eq ($bullet + " Mihomo_Rule")) -and ($tab1TextAfter -eq "Mihomo_Global")
    Assert-Test "T25 Native tab control switch, active-tab-only Clear & live running indicator flip" (
        $okRuleOutput -and $okTabCtrlSwitched -and $okClearedTab1 -and $okTab0Intact -and $okFlippedTabLabels
    ) "tab0='$tab0TextAfter' tab1='$tab1TextAfter'"

    Send-MenuCmd $hwnd $WM_TASKBARNOTIFY_MENUITEM_HIDEALL
    $okAllHidden0 = Wait-Until { (Get-VisibleViewerWindows ([uint32]$proc.Id)).Count -eq 0 } 3000
    [void][Win32TabbedE2E]::SendMsgSafe($tabHwnd, $TCM_SETCURFOCUS, [IntPtr]1, [IntPtr]::Zero, 3000)

    [void][Win32TabbedE2E]::SendMsgSafe($hwnd, $WM_TASKBARNOTIFY, [IntPtr]0, [IntPtr]$WM_LBUTTONUP, 5000)
    $okLeftShowBoth = Wait-Until {
        [Win32TabbedE2E]::IsWindowVisible($grpHwnd) -and [Win32TabbedE2E]::IsWindowVisible($stdHwnd) -and
        ([int][Win32TabbedE2E]::SendMessageW($tabHwnd, $TCM_GETCURSEL, [IntPtr]::Zero, [IntPtr]::Zero) -eq 0)
    } 3000
    [void][Win32TabbedE2E]::SendMsgSafe($hwnd, $WM_TASKBARNOTIFY, [IntPtr]0, [IntPtr]$WM_LBUTTONUP, 5000)
    $okLeftHideBoth = Wait-Until { (Get-VisibleViewerWindows ([uint32]$proc.Id)).Count -eq 0 } 3000
    Assert-Test "T26 left_click deduplicates shared group window and prefers focusing running tab" (
        $okAllHidden0 -and $okLeftShowBoth -and $okLeftHideBoth
    ) ""

    Send-MenuCmd $hwnd $WM_TASKBARNOTIFY_MENUITEM_SHOWALL
    $okShowAll = Wait-Until { (Get-VisibleViewerWindows ([uint32]$proc.Id)).Count -eq 2 } 3000
    Send-MenuCmd $hwnd $WM_TASKBARNOTIFY_MENUITEM_HIDEALL
    $okHideAll = Wait-Until { (Get-VisibleViewerWindows ([uint32]$proc.Id)).Count -eq 0 } 3000
    Assert-Test "T27 Show All and Hide All handle grouped and standalone windows cleanly" ($okShowAll -and $okHideAll) ""

    $configReloaded = @'
{
    "configs": [
        {
            "name": "Mihomo_Rule",
            "path": "C:\\Windows\\System32\\WindowsPowerShell\\v1.0",
            "cmd": "powershell.exe -NoProfile -ExecutionPolicy Bypass -File emit_tag.ps1 -Tag RELOAD_RULE_1",
            "working_directory": ">",
            "addition_env_path": "",
            "use_builtin_console": true,
            "log_group": "Mihomo",
            "is_gui": false,
            "enabled": true
        },
        {
            "name": "Mihomo_Global",
            "path": "C:\\Windows\\System32\\WindowsPowerShell\\v1.0",
            "cmd": "powershell.exe -NoProfile -ExecutionPolicy Bypass -File emit_tag.ps1 -Tag RELOAD_GLOBAL_2",
            "working_directory": ">",
            "addition_env_path": "",
            "use_builtin_console": true,
            "log_group": "Mihomo",
            "is_gui": false,
            "enabled": false
        },
        {
            "name": "Mihomo_Direct",
            "path": "C:\\Windows\\System32\\WindowsPowerShell\\v1.0",
            "cmd": "powershell.exe -NoProfile -ExecutionPolicy Bypass -File emit_tag.ps1 -Tag RELOAD_DIRECT_3",
            "working_directory": ">",
            "addition_env_path": "",
            "use_builtin_console": true,
            "log_group": "Mihomo",
            "position": [10, 10],
            "size": [400, 300],
            "topmost": true,
            "is_gui": false,
            "enabled": true
        },
        {
            "name": "Other_Grouped",
            "path": "C:\\Windows\\System32\\WindowsPowerShell\\v1.0",
            "cmd": "powershell.exe -NoProfile -ExecutionPolicy Bypass -File emit_tag.ps1 -Tag RELOAD_GROUPB_4",
            "working_directory": ">",
            "addition_env_path": "",
            "use_builtin_console": true,
            "log_group": "GroupB",
            "is_gui": false,
            "enabled": true
        }
    ],
    "log_groups": {
        "Mihomo": {
            "position": [120, 90],
            "size": [700, 480],
            "topmost": false,
            "alpha": 220
        },
        "GroupB": {
            "position": [0.25, 0.2],
            "size": [0.4, 0.4],
            "topmost": true
        }
    },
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
    [System.IO.File]::WriteAllText($testConfig, $configReloaded, (New-Object System.Text.UTF8Encoding($false)))
    Send-MenuCmd $hwnd $WM_TASKBARNOTIFY_MENUITEM_RELOAD_CONFIG

    Start-Sleep -Milliseconds 400
    Send-MenuCmd $hwnd ($WM_TASKBARNOTIFY_MENUITEM_COMMAND_BASE + 2 * 0x10 + 2)
    Send-MenuCmd $hwnd ($WM_TASKBARNOTIFY_MENUITEM_COMMAND_BASE + 3 * 0x10 + 2)

    $grpMihomo2 = [IntPtr]::Zero
    $grpB = [IntPtr]::Zero
    $okReloadGroups = Wait-Until {
        $script:grpMihomo2 = [Win32TabbedE2E]::FindWindowByPidAndClass([uint32]$proc.Id, "command-tray-host-logviewer", "Mihomo [Mihomo_Direct]")
        $script:grpB = [Win32TabbedE2E]::FindWindowByPidAndClass([uint32]$proc.Id, "command-tray-host-logviewer", "GroupB [Other_Grouped]")
        $script:grpMihomo2 -ne [IntPtr]::Zero -and $script:grpB -ne [IntPtr]::Zero -and
        ([Win32TabbedE2E]::GetEditControlText($script:grpMihomo2).Contains("START_RELOAD_DIRECT_3")) -and
        ([Win32TabbedE2E]::GetEditControlText($script:grpB).Contains("START_RELOAD_GROUPB_4"))
    } 10000
    $mihomoTab2 = if ($grpMihomo2 -ne [IntPtr]::Zero) { [Win32TabbedE2E]::FindChildByClass($grpMihomo2, "SysTabControl32") } else { [IntPtr]::Zero }
    $mihomoTabCnt2 = if ($mihomoTab2 -ne [IntPtr]::Zero) { [int][Win32TabbedE2E]::SendMessageW($mihomoTab2, $TCM_GETITEMCOUNT, [IntPtr]::Zero, [IntPtr]::Zero) } else { -1 }
    $mRect1 = if ($grpMihomo2 -ne [IntPtr]::Zero) { [Win32TabbedE2E]::GetRectXYWH($grpMihomo2) } else { @(-1,-1,-1,-1) }
    $mTop1 = if ($grpMihomo2 -ne [IntPtr]::Zero) { [Win32TabbedE2E]::IsTopmost($grpMihomo2) } else { $true }
    $mAlpha1 = if ($grpMihomo2 -ne [IntPtr]::Zero) { [Win32TabbedE2E]::GetAlpha($grpMihomo2) } else { -1 }

    $fullX = [Win32TabbedE2E]::GetSystemMetrics(16)
    $fullY = [Win32TabbedE2E]::GetSystemMetrics(17)
    $expBx = [int][Math]::Truncate(0.25 * $fullX)
    $expBy = [int][Math]::Truncate(0.2 * $fullY)
    $expBw = [int][Math]::Truncate(0.4 * $fullX)
    $expBh = [int][Math]::Truncate(0.4 * $fullY)
    $bRect1 = if ($grpB -ne [IntPtr]::Zero) { [Win32TabbedE2E]::GetRectXYWH($grpB) } else { @(-1,-1,-1,-1) }
    $bTop1 = if ($grpB -ne [IntPtr]::Zero) { [Win32TabbedE2E]::IsTopmost($grpB) } else { $false }

    $okLogGroupsOverride = (
        $mRect1[0] -eq 120 -and $mRect1[1] -eq 90 -and $mRect1[2] -eq 700 -and $mRect1[3] -eq 480 -and
        (-not $mTop1) -and ($mAlpha1 -eq 220) -and
        $bRect1[0] -eq $expBx -and $bRect1[1] -eq $expBy -and $bRect1[2] -eq $expBw -and $bRect1[3] -eq $expBh -and
        $bTop1
    )
    Assert-Test "T28 Reload Config updates group tabs & top-level log_groups overrides placement/topmost/alpha" (
        $okReloadGroups -and $mihomoTabCnt2 -eq 3 -and $okLogGroupsOverride
    ) "mihomoTabs=$mihomoTabCnt2 mRect=($($mRect1 -join ',')) mTop=$mTop1 mAlpha=$mAlpha1 bRect=($($bRect1 -join ',')) bTop=$bTop1"

    $configReloaded2 = $configReloaded -replace '"position": \[120, 90\],\s*"size": \[700, 480\],\s*"topmost": false,\s*"alpha": 220', '"position": [180, 140], "size": [660, 440], "topmost": true'
    [System.IO.File]::WriteAllText($testConfig, $configReloaded2, (New-Object System.Text.UTF8Encoding($false)))
    Send-MenuCmd $hwnd $WM_TASKBARNOTIFY_MENUITEM_RELOAD_CONFIG

    $okLivePlacement = Wait-Until {
        $r = [Win32TabbedE2E]::GetRectXYWH($grpMihomo2)
        ($r[0] -eq 180 -and $r[1] -eq 140 -and $r[2] -eq 660 -and $r[3] -eq 440 -and
         [Win32TabbedE2E]::IsTopmost($grpMihomo2) -and (-not [Win32TabbedE2E]::IsLayered($grpMihomo2)))
    } 5000

    [void][Win32TabbedE2E]::PostMessageW($hwnd, $WM_CLOSE, [IntPtr]::Zero, [IntPtr]::Zero)
    $exitedOk = $proc.WaitForExit(5000)
    Start-Sleep -Milliseconds 300
    $remChildren = ([Win32TabbedE2E]::FindProcessesByCmdSubstring("emit_tag.ps1")).Count
    Assert-Test "T29 Live Reload updates visible group window position/size/topmost/alpha & WM_CLOSE cleans up" (
        $okLivePlacement -and $exitedOk -and $remChildren -eq 0
    ) "exitCode=$($proc.ExitCode) remChildren=$remChildren"
    $proc = $null
}
finally {
    if ($proc -and -not $proc.HasExited) {
        if ($hwnd -ne [IntPtr]::Zero) {
            [void][Win32TabbedE2E]::PostMessageW($hwnd, $WM_CLOSE, [IntPtr]::Zero, [IntPtr]::Zero)
            $null = $proc.WaitForExit(3000)
        }
        if (-not $proc.HasExited) {
            Stop-Process -Id $proc.Id -Force -ErrorAction SilentlyContinue
        }
    }
    $left = [Win32TabbedE2E]::FindProcessesByCmdSubstring("emit_tag.ps1")
    foreach ($p in $left.Keys) {
        Stop-Process -Id ([int]$p) -Force -ErrorAction SilentlyContinue
    }
    if (Test-Path $testDir) {
        Start-Sleep -Milliseconds 200
        Remove-Item $testDir -Recurse -Force -ErrorAction SilentlyContinue
    }
}

Write-Output ""
Write-Output "=== TABBED GROUP E2E SUMMARY: PASSED=$($script:passed) FAILED=$($script:failed) ==="
if ($script:failed -gt 0) { exit 1 } else { exit 0 }
