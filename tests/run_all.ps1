param(
    [string]$ExePath = "",
    [string]$ExpectedUpdateUrl = "https://api.github.com/repos/rexdf/CommandTrayHost/releases"
)

$ErrorActionPreference = "Stop"

if ([string]::IsNullOrWhiteSpace($ExePath)) {
    $ExePath = (Resolve-Path (Join-Path $PSScriptRoot "..\x64\Release\CommandTrayHost.exe")).Path
}

Write-Output "Testing binary: $ExePath"
Write-Output ""

$suites = @(
    @{ Name = "Core E2E (T1-T15)"; Script = (Join-Path $PSScriptRoot "test_core_e2e.ps1"); Args = @("-ExePath", $ExePath) },
    @{ Name = "Step 2 E2E (T16-T22)"; Script = (Join-Path $PSScriptRoot "test_step2_e2e.ps1"); Args = @("-ExePath", $ExePath) },
    @{ Name = "Tabbed Log Group E2E (T23-T29)"; Script = (Join-Path $PSScriptRoot "test_tabbed_e2e.ps1"); Args = @("-ExePath", $ExePath) },
    @{ Name = "Step 3 Security E2E (T30-T32)"; Script = (Join-Path $PSScriptRoot "test_step3_security.ps1"); Args = @("-ExePath", $ExePath, "-ExpectedUpdateUrl", $ExpectedUpdateUrl) }
)

$failedSuites = @()
foreach ($s in $suites) {
    Write-Output "------------------------------------------------------------"
    Write-Output "Running: $($s.Name)"
    Write-Output "------------------------------------------------------------"
    & powershell.exe -NoProfile -ExecutionPolicy Bypass -File $s.Script @($s.Args)
    if ($LASTEXITCODE -ne 0) {
        $failedSuites += $s.Name
    }
    Write-Output ""
}

if ($failedSuites.Count -gt 0) {
    Write-Output ("FAILED SUITES: " + ($failedSuites -join ", "))
    exit 1
}

Write-Output "ALL E2E TEST SUITES PASSED."
exit 0
