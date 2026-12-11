# Windows counterpart of scripts/test.sh (KOV-1455 Pure-Kova engine + C11 ConPTY PAL):
# builds kova_terminal + kova-terminal.exe CLI + Warp benchmark, runs CTest,
# checks x/terminal/** and cmd/kova_terminal/**, and runs Stage 1-3 conformance.
#
# Run from a VS 2022 x64 developer shell (vcvars64) or let the script import it.
# Environment overrides: KOVA_UI_DIR, KOVA_BIN, KOVA_SDK_DIR, CMAKE_GENERATOR,
# CMAKE_TOOLCHAIN_FILE, CMAKE_C_COMPILER, CMAKE_CXX_COMPILER, PKG_CONFIG_EXECUTABLE.
$ErrorActionPreference = 'Stop'
$RootDir = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
Set-Location $RootDir

function Invoke-Checked {
    param([string]$Exe, [string[]]$Arguments)
    & $Exe @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$Exe $($Arguments -join ' ') failed with exit code $LASTEXITCODE" }
}

# Import the MSVC x64 environment when not already in a developer shell.
if (-not $env:VCINSTALLDIR) {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (Test-Path $vswhere) {
        $vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
        $vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'
        if (Test-Path $vcvars) {
            cmd /c "`"$vcvars`" >nul && set" | ForEach-Object {
                if ($_ -match '^([^=]+)=(.*)$') { Set-Item -Path "env:$($Matches[1])" -Value $Matches[2] }
            }
        }
    }
}

$KovaUiDir = if ($env:KOVA_UI_DIR) { $env:KOVA_UI_DIR } else { Join-Path $RootDir 'deps\kova-ui' }
if (-not (Test-Path (Join-Path $KovaUiDir 'x\ui'))) {
    $sibling = Join-Path $RootDir '..\kova-ui'
    if (Test-Path (Join-Path $sibling 'x\ui')) {
        $KovaUiDir = (Resolve-Path $sibling).Path
    } else {
        throw 'kova-pl/ui checkout not found. Set KOVA_UI_DIR or clone https://github.com/kova-pl/ui into deps\kova-ui.'
    }
}

# Expose read-only public x.ui and x.infra packages from kova-pl/ui (directory junctions,
# no admin rights required).
function Set-Junction([string]$Link, [string]$Target) {
    if (Test-Path $Link) {
        $item = Get-Item $Link -Force
        if ($item.LinkType -eq 'Junction' -and ($item.Target -eq $Target -or $item.Target -contains $Target)) { return }
        if ($item.LinkType) { $item.Delete() } else { return }
    }
    New-Item -ItemType Junction -Path $Link -Target $Target | Out-Null
}
New-Item -ItemType Directory -Force (Join-Path $RootDir 'deps') | Out-Null
$KovaUiDir = (Resolve-Path $KovaUiDir).Path
if ($KovaUiDir -ne (Join-Path $RootDir 'deps\kova-ui')) { Set-Junction (Join-Path $RootDir 'deps\kova-ui') $KovaUiDir }
Set-Junction (Join-Path $RootDir 'x\ui') (Join-Path $KovaUiDir 'x\ui')
Set-Junction (Join-Path $RootDir 'x\infra') (Join-Path $KovaUiDir 'x\infra')

$KovaBin = $env:KOVA_BIN
if (-not $KovaBin -and $env:KOVA_SDK_DIR) {
    $cand = Join-Path $env:KOVA_SDK_DIR 'bin\kova.exe'
    if (Test-Path $cand) { $KovaBin = $cand }
}
if (-not $KovaBin) {
    $cmd = Get-Command kova -ErrorAction SilentlyContinue
    if ($cmd) { $KovaBin = $cmd.Source }
}
if (-not $KovaBin) { throw 'kova compiler not found in PATH, KOVA_BIN, or KOVA_SDK_DIR.' }

Write-Host '=== 1. Pure-Kova Engine + Thin C11 ConPTY PAL, Warp Benchmarks & CTest ==='
$configure = @(
    '-S', $RootDir,
    '-B', (Join-Path $RootDir 'build'),
    "-DKOVA_UI_DIR=$KovaUiDir",
    "-DKOVA_TERMINAL_KOVA_BIN=$KovaBin"
)
$generator = if ($env:CMAKE_GENERATOR) { $env:CMAKE_GENERATOR } else { 'Ninja' }
$configure += @('-G', $generator)
if ($generator -eq 'Ninja') { $configure += '-DCMAKE_BUILD_TYPE=Release' }
foreach ($name in 'CMAKE_TOOLCHAIN_FILE', 'CMAKE_C_COMPILER', 'CMAKE_CXX_COMPILER', 'KOVA_SDK_DIR', 'PKG_CONFIG_EXECUTABLE') {
    $value = [Environment]::GetEnvironmentVariable($name)
    if ($value) { $configure += "-D$name=$value" }
}
Invoke-Checked cmake $configure
Invoke-Checked cmake @('--build', (Join-Path $RootDir 'build'), '--parallel', '--config', 'Release')
Invoke-Checked ctest @('--test-dir', (Join-Path $RootDir 'build'), '--output-on-failure', '-C', 'Release')

Write-Host '=== 2. Pure-Kova x/terminal/** (incl. workbench) & cmd/kova_terminal/** Type & Semantic Check ==='
$kovaFiles = @(Get-ChildItem -Path (Join-Path $RootDir 'x\terminal'), (Join-Path $RootDir 'cmd\kova_terminal') -Recurse -Filter '*.kova') |
    ForEach-Object { [IO.Path]::GetRelativePath($RootDir, $_.FullName).Replace('\', '/') } |
    Sort-Object -CaseSensitive
$workbenchFiles = @($kovaFiles | Where-Object { $_ -like 'x/terminal/workbench/*' })
if ($workbenchFiles.Count -eq 0) {
    throw 'Expected x/terminal/workbench/*.kova modules to be discovered for kova check.'
}
Invoke-Checked $KovaBin (@('check') + $kovaFiles)

Write-Host '=== 3. Pure-Kova Conformance Test Suites (Stage 1 / Stage 2 / Stage 3 via kova test) ==='
foreach ($suite in 'tests/conformance/ui_terminal_stage1.kova',
                   'tests/conformance/ui_terminal_stage2.kova',
                   'tests/conformance/ui_terminal_stage3.kova') {
    Write-Host "testing $suite"
    Invoke-Checked $KovaBin @('test', $suite)
}

Write-Host '=== All Kova Terminal checks passed ==='
