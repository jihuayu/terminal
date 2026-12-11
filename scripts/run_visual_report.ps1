<#
.SYNOPSIS
    Runs the 100% offscreen Kova Terminal Visual Evidence & APNG Report generator.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $false)]
    [string]$BuildDir = "",

    [Parameter(Mandatory = $false)]
    [string]$OutDir = ""
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

$RootDir = (Resolve-Path (Join-Path (Split-Path -Parent $MyInvocation.MyCommand.Path) "..")).Path
if ([string]::IsNullOrWhiteSpace($BuildDir)) {
    $BuildDir = Join-Path $RootDir "build"
}
if ([string]::IsNullOrWhiteSpace($OutDir)) {
    $OutDir = Join-Path $BuildDir "visual-report"
}

$Exe = Join-Path $BuildDir "kova-terminal-visual-report.exe"
if (-not (Test-Path -LiteralPath $Exe)) {
    throw "Visual report binary not found: $Exe (build target kova_terminal_visual_report first)"
}

& $Exe --out-dir $OutDir
if ($LASTEXITCODE -ne 0) {
    exit $LASTEXITCODE
}
Write-Host "Visual evidence report ready: $(Join-Path $OutDir 'report.md')"
