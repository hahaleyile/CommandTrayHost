param(
    [string]$ExePath = "",
    [string]$ExpectedUpdateUrl = "https://api.github.com/repos/rexdf/CommandTrayHost/releases"
)

$ErrorActionPreference = "Stop"

if ([string]::IsNullOrWhiteSpace($ExePath)) {
    $ExePath = (Resolve-Path (Join-Path $PSScriptRoot "..\x64\Release\CommandTrayHost.exe")).Path
}

Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
using System.Text;

public static class Win32Step3Sec {
    public delegate bool EnumWindowsProc(IntPtr hWnd, IntPtr lParam);

    [DllImport("user32.dll")]
    public static extern bool EnumWindows(EnumWindowsProc lpEnumFunc, IntPtr lParam);

    [DllImport("user32.dll")]
    public static extern uint GetWindowThreadProcessId(IntPtr hWnd, out uint lpdwProcessId);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    public static extern int GetClassNameW(IntPtr hWnd, StringBuilder lpClassName, int nMaxCount);

    [DllImport("user32.dll")]
    public static extern bool PostMessageW(IntPtr hWnd, uint Msg, IntPtr wParam, IntPtr lParam);

    public static IntPtr FindMainWindow(uint pid, string className) {
        IntPtr found = IntPtr.Zero;
        EnumWindows((hWnd, lParam) => {
            uint wpid;
            GetWindowThreadProcessId(hWnd, out wpid);
            if (wpid == pid) {
                var cls = new StringBuilder(256);
                GetClassNameW(hWnd, cls, cls.Capacity);
                if (cls.ToString() == className) {
                    found = hWnd;
                    return false;
                }
            }
            return true;
        }, IntPtr.Zero);
        return found;
    }
}
"@

$WM_CLOSE = 0x0010
$testDir = Join-Path $env:TEMP ("cth_step3_sec_" + [Guid]::NewGuid().ToString("N"))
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
    param([scriptblock]$Cond, [int]$TimeoutMs = 5000, [int]$StepMs = 150)
    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    while ($sw.ElapsedMilliseconds -lt $TimeoutMs) {
        if (& $Cond) { return $true }
        Start-Sleep -Milliseconds $StepMs
    }
    return (& $Cond)
}

$proc = $null
$hwnd = [IntPtr]::Zero

try {
    New-Item -ItemType Directory -Path $testDir -Force | Out-Null
    Copy-Item $ExePath $testExe -Force

    # T30: Binary hardening & UPDATE_URL verification
    $rawBytes = [System.IO.File]::ReadAllBytes($testExe)
    $asciiText = [System.Text.Encoding]::ASCII.GetString($rawBytes)
    $utf16Text = [System.Text.Encoding]::Unicode.GetString($rawBytes)

    $noShellRd = (-not $utf16Text.Contains("rd /s /q")) -and (-not $asciiText.Contains("rd /s /q"))
    $hasDllHardening = $asciiText.Contains("SetDefaultDllDirectories")
    $hasWinHttp = $asciiText.Contains("WinHttpOpen") -and $asciiText.Contains("WINHTTP.dll")
    $hasBCrypt = $asciiText.Contains("BCryptOpenAlgorithmProvider") -and $asciiText.Contains("bcrypt.dll")
    $hasExpectedUrl = $utf16Text.Contains($ExpectedUpdateUrl)

    Assert-Test "T30 Binary hardened (no rd /s /q, SetDefaultDllDirectories, WinHTTP, CNG BCrypt, expected UPDATE_URL)" (
        $noShellRd -and $hasDllHardening -and $hasWinHttp -and $hasBCrypt -and $hasExpectedUrl
    ) "noShellRd=$noShellRd dllHard=$hasDllHardening winHttp=$hasWinHttp bcrypt=$hasBCrypt expectedUrl=$hasExpectedUrl"

    # T31: force-restart native recursive temp cleanup (including read-only nested file) + junction safety
    $tempSub = Join-Path $testDir "temp\nested\sub"
    $roFile = Join-Path $tempSub "readonly.txt"
    $outsideTarget = Join-Path $testDir "outside_target"
    $outsideFile = Join-Path $outsideTarget "keep_me.txt"
    New-Item -ItemType Directory -Path $tempSub -Force | Out-Null
    New-Item -ItemType Directory -Path $outsideTarget -Force | Out-Null
    Set-Content -Path $roFile -Value "temp_data"
    Set-ItemProperty -Path $roFile -Name IsReadOnly -Value $true
    Set-Content -Path $outsideFile -Value "must_survive"
    $junctionPath = Join-Path $testDir "temp\link_to_outside"
    $junctionCreated = $false
    try {
        $null = New-Item -ItemType Junction -Path $junctionPath -Target $outsideTarget -ErrorAction Stop
        $junctionCreated = $true
    } catch {
        # Restricted sandboxes may disallow creating NTFS reparse points.
    }

    $configClean = @'
{
    "configs": [
        {
            "name": "Dummy_Disabled",
            "path": "C:\\Windows\\System32",
            "cmd": "cmd.exe /c exit 0",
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
    "left_click": [],
    "enable_cache": false,
    "conform_cache_expire": false,
    "enable_hotkey": false,
    "start_show_silent": true,
    "auto_update": false,
    "keep_update_history": false
}
'@
    [System.IO.File]::WriteAllText($testConfig, $configClean, (New-Object System.Text.UTF8Encoding($false)))

    $proc = Start-Process -FilePath $testExe -ArgumentList "force-restart" -WorkingDirectory $testDir -PassThru
    $okHwnd = Wait-Until { $script:hwnd = [Win32Step3Sec]::FindMainWindow([uint32]$proc.Id, "command-tray-host"); $script:hwnd -ne [IntPtr]::Zero } 5000
    $okTempRemoved = Wait-Until { -not (Test-Path (Join-Path $testDir "temp")) } 4000
    $outsideIntact = Test-Path $outsideFile

    [void][Win32Step3Sec]::PostMessageW($hwnd, $WM_CLOSE, [IntPtr]::Zero, [IntPtr]::Zero)
    $null = $proc.WaitForExit(4000)
    $proc = $null
    $hwnd = [IntPtr]::Zero

    Assert-Test "T31 force-restart removes temp\ natively (nested + readonly) without traversing NTFS junction" (
        $okHwnd -and $okTempRemoved -and $outsideIntact
    ) "tempRemoved=$okTempRemoved outsideIntact=$outsideIntact junctionTested=$junctionCreated"

    # T32: keep_update_history=true preserves temp\
    New-Item -ItemType Directory -Path $tempSub -Force | Out-Null
    Set-Content -Path $roFile -Value "keep_history"
    $configKeep = $configClean -replace '"keep_update_history": false', '"keep_update_history": true'
    [System.IO.File]::WriteAllText($testConfig, $configKeep, (New-Object System.Text.UTF8Encoding($false)))

    $proc = Start-Process -FilePath $testExe -ArgumentList "force-restart" -WorkingDirectory $testDir -PassThru
    $okHwnd2 = Wait-Until { $script:hwnd = [Win32Step3Sec]::FindMainWindow([uint32]$proc.Id, "command-tray-host"); $script:hwnd -ne [IntPtr]::Zero } 5000
    Start-Sleep -Milliseconds 400
    $tempPreserved = Test-Path $roFile

    [void][Win32Step3Sec]::PostMessageW($hwnd, $WM_CLOSE, [IntPtr]::Zero, [IntPtr]::Zero)
    $null = $proc.WaitForExit(4000)
    $proc = $null
    $hwnd = [IntPtr]::Zero

    Assert-Test "T32 force-restart with keep_update_history=true preserves temp\" ($okHwnd2 -and $tempPreserved) "tempPreserved=$tempPreserved"
}
finally {
    if ($proc -and -not $proc.HasExited) {
        if ($hwnd -ne [IntPtr]::Zero) {
            [void][Win32Step3Sec]::PostMessageW($hwnd, $WM_CLOSE, [IntPtr]::Zero, [IntPtr]::Zero)
            $null = $proc.WaitForExit(3000)
        }
        if (-not $proc.HasExited) {
            Stop-Process -Id $proc.Id -Force -ErrorAction SilentlyContinue
        }
    }
    if (Test-Path $testDir) {
        Get-ChildItem -Path $testDir -Recurse -Force -ErrorAction SilentlyContinue | ForEach-Object {
            if ($_.Attributes -band [System.IO.FileAttributes]::ReadOnly) {
                $_.Attributes = $_.Attributes -bxor [System.IO.FileAttributes]::ReadOnly
            }
        }
        Remove-Item $testDir -Recurse -Force -ErrorAction SilentlyContinue
    }
}

Write-Output ""
Write-Output "=== STEP 3 SECURITY SUMMARY: PASSED=$($script:passed) FAILED=$($script:failed) ==="
if ($script:failed -gt 0) { exit 1 } else { exit 0 }
