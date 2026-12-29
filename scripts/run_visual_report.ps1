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
    $BuildDir = Join-Path $RootDir "kova-out/bin"
}
if ([string]::IsNullOrWhiteSpace($OutDir)) {
    $OutDir = Join-Path $RootDir "kova-out/visual-report"
}

$Exe = Join-Path $BuildDir "kova-terminal-visual-report.exe"
if (-not (Test-Path -LiteralPath $Exe)) {
    throw "Visual report binary not found: $Exe (run 'kova build --release' first)"
}

# Normalize backslashes to forward slashes because OsFs.mkdir_all rejects '\\' on Windows.
$OutDirArg = $OutDir.Replace('\', '/')
& $Exe --out-dir $OutDirArg
if ($LASTEXITCODE -ne 0) {
    exit $LASTEXITCODE
}
Write-Host "Visual evidence report ready: $(Join-Path $OutDir 'report.md')"
