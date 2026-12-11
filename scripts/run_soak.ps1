<#
.SYNOPSIS
  Standalone Windows launcher for Kova Terminal Complex Soak & Memory-Stability Gate.
.EXAMPLE
  .\scripts\run_soak.ps1 -DurationSec 600 -SampleIntervalSec 10 -ReportCsv soak.csv -ReportJson soak.json
#>
param(
    [int]$DurationSec = 60,
    [int]$SampleIntervalSec = 5,
    [string]$Seed = "0x50A4C0DE",
    [string]$ReportCsv = "",
    [string]$ReportJson = "",
    [switch]$SkipMux,
    [string]$BuildDir = ""
)

$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent $PSScriptRoot
if ([string]::IsNullOrWhiteSpace($BuildDir)) {
    $BuildDir = Join-Path $RepoRoot "build"
}

$Exe = Join-Path $BuildDir "kova_terminal_soak_tests.exe"
if (-not (Test-Path $Exe)) {
    $Exe = Join-Path $BuildDir "Release\kova_terminal_soak_tests.exe"
}
if (-not (Test-Path $Exe)) {
    throw "kova_terminal_soak_tests.exe not found under '$BuildDir'. Build the project first (cmake --build <build-dir> --target kova_terminal_soak_tests)."
}

$ArgsList = @(
    "--duration-sec=$DurationSec",
    "--sample-interval-sec=$SampleIntervalSec",
    "--seed=$Seed"
)
if (-not [string]::IsNullOrWhiteSpace($ReportCsv)) { $ArgsList += "--report-csv=$ReportCsv" }
if (-not [string]::IsNullOrWhiteSpace($ReportJson)) { $ArgsList += "--report-json=$ReportJson" }
if ($SkipMux) { $ArgsList += "--skip-mux" }

Write-Host "[run_soak] Executing: $Exe $($ArgsList -join ' ')"
& $Exe @ArgsList
exit $LASTEXITCODE
