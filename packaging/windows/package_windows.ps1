<#
.SYNOPSIS
    Packages Kova Terminal for Windows x86_64 (portable .zip, optional installer,
    Explorer context-menu .reg files, terminfo, optional bundled ConPTY binaries,
    cold-start smoke check, and SHA256SUMS.txt).
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $false)]
    [string]$BinaryPath = "",

    [Parameter(Mandatory = $false)]
    [string]$Version = "0.1.0",

    [Parameter(Mandatory = $false)]
    [string]$OutputDir = "",

    [Parameter(Mandatory = $false)]
    [string]$ConPtyDir = "",

    [switch]$SkipInstaller
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

$ScriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$RootDir = (Resolve-Path (Join-Path $ScriptDir "..\..")).Path

if ([string]::IsNullOrWhiteSpace($BinaryPath)) {
    $BinaryPath = Join-Path $RootDir "build\kova-terminal.exe"
}
if ([string]::IsNullOrWhiteSpace($OutputDir)) {
    $OutputDir = Join-Path $RootDir "dist\windows-x86_64"
}

if (-not (Test-Path -LiteralPath $BinaryPath)) {
    throw "kova-terminal.exe not found at: $BinaryPath"
}

$CleanVersion = $Version.TrimStart("v")
$BundleName = "kova-terminal-$Version-windows-x86_64"
$StageDir = Join-Path $OutputDir "stage-$BundleName"

New-Item -ItemType Directory -Force -Path $OutputDir | Out-Null
if (Test-Path -LiteralPath $StageDir) {
    Remove-Item -LiteralPath $StageDir -Recurse -Force
}
New-Item -ItemType Directory -Force -Path $StageDir | Out-Null
New-Item -ItemType Directory -Force -Path (Join-Path $StageDir "terminfo") | Out-Null
New-Item -ItemType Directory -Force -Path (Join-Path $StageDir "icons") | Out-Null
New-Item -ItemType Directory -Force -Path (Join-Path $StageDir "explorer") | Out-Null

# 1. Stage binary, optional sibling runtime DLLs (expected: 0 for standalone single-EXE), and assets
$StagedExe = Join-Path $StageDir "kova-terminal.exe"
Copy-Item -LiteralPath $BinaryPath -Destination $StagedExe -Force
$BinDir = Split-Path -Parent (Resolve-Path -LiteralPath $BinaryPath).Path
$SiblingDlls = @(Get-ChildItem -LiteralPath $BinDir -Filter "*.dll" -File -ErrorAction SilentlyContinue)
foreach ($dll in $SiblingDlls) {
    Copy-Item -LiteralPath $dll.FullName -Destination (Join-Path $StageDir $dll.Name) -Force
}
if ($SiblingDlls.Count -eq 0) {
    Write-Host "Bundled third-party DLLs: 0 (standalone single-EXE)"
} else {
    Write-Host ("Bundled third-party DLLs: {0} ({1})" -f $SiblingDlls.Count, (($SiblingDlls | ForEach-Object { $_.Name }) -join ", "))
}
Copy-Item -LiteralPath (Join-Path $RootDir "packaging\terminfo\kova-terminal.terminfo") `
    -Destination (Join-Path $StageDir "terminfo\kova-terminal.terminfo") -Force
Copy-Item -LiteralPath (Join-Path $RootDir "packaging\icons\kova-terminal.svg") `
    -Destination (Join-Path $StageDir "icons\kova-terminal.svg") -Force
Copy-Item -LiteralPath (Join-Path $RootDir "packaging\icons\kova-terminal-256.png") `
    -Destination (Join-Path $StageDir "icons\kova-terminal-256.png") -Force
Copy-Item -LiteralPath (Join-Path $RootDir "packaging\windows\open_kova_terminal_here.reg") `
    -Destination (Join-Path $StageDir "explorer\open_kova_terminal_here.reg") -Force
Copy-Item -LiteralPath (Join-Path $RootDir "packaging\windows\uninstall_open_kova_terminal_here.reg") `
    -Destination (Join-Path $StageDir "explorer\uninstall_open_kova_terminal_here.reg") -Force

# 2. Optional bundled modern ConPTY runtime (conpty.dll + OpenConsole.exe)
$BundledConPty = $false
if (-not [string]::IsNullOrWhiteSpace($ConPtyDir) -and (Test-Path -LiteralPath $ConPtyDir)) {
    foreach ($conptyFile in @("conpty.dll", "OpenConsole.exe")) {
        $src = Join-Path $ConPtyDir $conptyFile
        if (Test-Path -LiteralPath $src) {
            Copy-Item -LiteralPath $src -Destination (Join-Path $StageDir $conptyFile) -Force
            $BundledConPty = $true
        }
    }
}

# 3. Write portable README
$ReadmeContent = @"
Kova Terminal $Version (Windows x86_64 Portable)
================================================

Quick Start:
  1. Run kova-terminal.exe
  2. Optional Explorer context menu ("Open Kova Terminal Here"):
     Edit paths in explorer\open_kova_terminal_here.reg if needed, then import it.
  3. Optional terminfo for WSL/MSYS2/Git Bash:
     tic -x -o ~/.terminfo terminfo/kova-terminal.terminfo

Bundled third-party DLLs: $($SiblingDlls.Count)
Bundled ConPTY runtime staged: $BundledConPty
"@
[System.IO.File]::WriteAllText((Join-Path $StageDir "README-PORTABLE.txt"), ($ReadmeContent -replace "`r`n", "`n"))

# 4. Run staged binary cold-start smoke test (--version and --smoke)
$swVersion = [System.Diagnostics.Stopwatch]::StartNew()
$verOut = & $StagedExe --version 2>&1
$verExit = $LASTEXITCODE
$swVersion.Stop()
if ($verExit -ne 0) {
    throw "Staged kova-terminal.exe --version failed (exit=$verExit): $verOut"
}

$swSmoke = [System.Diagnostics.Stopwatch]::StartNew()
$smokeOut = & $StagedExe --smoke 2>&1
$smokeExit = $LASTEXITCODE
$swSmoke.Stop()
if ($smokeExit -ne 0) {
    throw "Staged kova-terminal.exe --smoke failed (exit=$smokeExit): $smokeOut"
}

Write-Host ("Staged --version OK in {0:F1} ms: {1}" -f $swVersion.Elapsed.TotalMilliseconds, ($verOut -join " "))
Write-Host ("Staged --smoke OK in {0:F1} ms" -f $swSmoke.Elapsed.TotalMilliseconds)

# 5. Create portable .zip archive
$ZipPath = Join-Path $OutputDir "$BundleName-portable.zip"
if (Test-Path -LiteralPath $ZipPath) {
    Remove-Item -LiteralPath $ZipPath -Force
}
Compress-Archive -Path (Join-Path $StageDir "*") -DestinationPath $ZipPath -CompressionLevel Optimal

# 6. Generate Inno Setup installer script (and compile installer .exe if ISCC.exe is present)
$IssPath = Join-Path $OutputDir "kova-terminal-$Version-windows-x86_64.iss"
$IssContent = @"
[Setup]
AppId={{8F65E97E-3B61-4E53-A1E1-4F26E6334A09}
AppName=Kova Terminal
AppVersion=$CleanVersion
AppPublisher=Kova Terminal
DefaultDirName={autopf}\Kova Terminal
DefaultGroupName=Kova Terminal
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog
OutputDir=$OutputDir
OutputBaseFilename=$BundleName-setup
Compression=lzma2/ultra64
SolidCompression=yes
ArchitecturesInstallIn64BitMode=x64compatible

[Tasks]
Name: "contextmenu"; Description: "Add 'Open Kova Terminal Here' to Windows Explorer"; GroupDescription: "System Integration:"

[Files]
Source: "$StageDir\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{group}\Kova Terminal"; Filename: "{app}\kova-terminal.exe"

[Registry]
Root: HKCU; Subkey: "Software\Classes\Directory\Background\shell\KovaTerminal"; ValueType: string; ValueData: "Open Kova Terminal Here"; Tasks: contextmenu; Flags: uninsdeletekey
Root: HKCU; Subkey: "Software\Classes\Directory\Background\shell\KovaTerminal"; ValueType: string; ValueName: "Icon"; ValueData: "{app}\kova-terminal.exe,0"; Tasks: contextmenu
Root: HKCU; Subkey: "Software\Classes\Directory\Background\shell\KovaTerminal\command"; ValueType: string; ValueData: """{app}\kova-terminal.exe"" --cwd ""%V"""; Tasks: contextmenu
Root: HKCU; Subkey: "Software\Classes\Directory\shell\KovaTerminal"; ValueType: string; ValueData: "Open Kova Terminal Here"; Tasks: contextmenu; Flags: uninsdeletekey
Root: HKCU; Subkey: "Software\Classes\Directory\shell\KovaTerminal"; ValueType: string; ValueName: "Icon"; ValueData: "{app}\kova-terminal.exe,0"; Tasks: contextmenu
Root: HKCU; Subkey: "Software\Classes\Directory\shell\KovaTerminal\command"; ValueType: string; ValueData: """{app}\kova-terminal.exe"" --cwd ""%1"""; Tasks: contextmenu
"@
[System.IO.File]::WriteAllText($IssPath, ($IssContent -replace "`r`n", "`n"))

if (-not $SkipInstaller) {
    $iscc = Get-Command "ISCC.exe" -ErrorAction SilentlyContinue
    if ($null -ne $iscc) {
        & $iscc.Source $IssPath
        if ($LASTEXITCODE -ne 0) {
            throw "Inno Setup compiler failed with exit code $LASTEXITCODE"
        }
    }
}

# 7. Emit canonical SHA256SUMS.txt
$ChecksumsPath = Join-Path $OutputDir "SHA256SUMS.txt"
$Artifacts = Get-ChildItem -LiteralPath $OutputDir -File | Where-Object {
    $_.Name -like "$BundleName*.zip" -or $_.Name -like "$BundleName*.exe"
} | Sort-Object Name

$SumLines = @()
foreach ($art in $Artifacts) {
    $hash = (Get-FileHash -LiteralPath $art.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
    $SumLines += "$hash  $($art.Name)"
}
[System.IO.File]::WriteAllText($ChecksumsPath, (($SumLines -join "`n") + "`n"))

# Clean up intermediate staging folder
Remove-Item -LiteralPath $StageDir -Recurse -Force

Write-Host "Windows artifacts created in ${OutputDir}:"
Get-Content -LiteralPath $ChecksumsPath | ForEach-Object { Write-Host "  $_" }
