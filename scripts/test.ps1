# Build and test Terminal v2 with the native ConPTY PAL.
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

Write-Host '=== Terminal v2 build and CTest ==='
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

Write-Host '=== Type check terminal modules and command entrypoints ==='
$kovaFiles = @(Get-ChildItem -Path (Join-Path $RootDir 'x\terminal'), (Join-Path $RootDir 'cmd') -Recurse -Filter '*.kova') |
    ForEach-Object { [IO.Path]::GetRelativePath($RootDir, $_.FullName).Replace('\', '/') } |
    Sort-Object -CaseSensitive
Invoke-Checked $KovaBin (@('check') + $kovaFiles)
