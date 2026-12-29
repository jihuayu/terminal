# Build and test Terminal v2 using pure `kova build` (zero CMake/Ninja/CTest).
# Automatically imports the VS 2022 x64 MSVC environment when not already loaded.
# Environment overrides: KOVA_UI_DIR, KOVA_BIN, KOVA_SDK_DIR, PYTHON.
$ErrorActionPreference = 'Stop'
$RootDir = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
Set-Location $RootDir

function Invoke-Checked {
    param([string]$Exe, [string[]]$Arguments)
    & $Exe @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$Exe $($Arguments -join ' ') failed with exit code $LASTEXITCODE" }
}

# Import the MSVC x64 environment when not already in a developer shell
# (needed by native PAL compilation and `kova test --sanitize=mem` / lld-link CRT libs).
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
$env:KOVA_UI_DIR = (Resolve-Path $KovaUiDir).Path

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
$KovaBin = (Resolve-Path $KovaBin).Path
$env:KOVA_BIN = $KovaBin
$KovaBinDir = Split-Path -Parent $KovaBin
$env:PATH = "$KovaBinDir;$env:PATH"

$PythonBin = if ($env:PYTHON) { $env:PYTHON } else { $null }
if (-not $PythonBin) {
    foreach ($cand in @('python', 'python3')) {
        $cmd = Get-Command $cand -ErrorAction SilentlyContinue
        if ($cmd) { $PythonBin = $cmd.Source; break }
    }
}
if (-not $PythonBin) { throw 'python interpreter not found in PATH or PYTHON.' }

Write-Host '=== Terminal v2 build (kova build --release) ==='
Invoke-Checked $KovaBin @('build', '--release')

$BinDir = Join-Path $RootDir 'kova-out\bin'
$LibDir = Join-Path $RootDir 'kova-out\lib'
$PalLib = Join-Path $LibDir 'kova_terminal_pal.lib'
$UiSysPalLib = Join-Path $LibDir 'kova_terminal_ui_sys_pal.lib'
$SshShimLib = Join-Path $LibDir 'kova_terminal_ssh_e01_shim.lib'
$SshStubsLib = Join-Path $LibDir 'kova_terminal_ssh_e01_stubs.lib'
$MuxStubsLib = Join-Path $LibDir 'kova_terminal_mux_test_stubs.lib'

$Passed = 0
function Run-Suite {
    param([string]$Name, [string]$Exe, [string[]]$Arguments)
    Write-Host "--- [$Name] ---"
    Invoke-Checked $Exe $Arguments
    $script:Passed++
}

Write-Host '=== Running Terminal v2 test suites (20 suites) ==='
foreach ($suite in @('dev_isolation', 'core_vt', 'core_obs', 'mux_ssh_lens', 'surface_ui', 'app_workbench', 'dev_hotreload', 'e2e_pipeline')) {
    $linkArgs = @()
    if ($suite -eq 'mux_ssh_lens') {
        $linkArgs = @("--link-lib=$MuxStubsLib")
    } elseif ($suite -in @('dev_isolation', 'surface_ui', 'app_workbench', 'dev_hotreload', 'e2e_pipeline')) {
        $linkArgs = @("--link-lib=$UiSysPalLib")
    }
    Run-Suite "kova_terminal_v2_$suite" $KovaBin (@('test', '--sanitize=mem') + $linkArgs + @("tests/test_terminal_v2_$suite.kova"))
}

Run-Suite 'kova_terminal_ssh_e01_cabi' $KovaBin @(
    'test', '--sanitize=mem',
    "--link-lib=$SshShimLib",
    "--link-lib=$SshStubsLib",
    "--link-lib=$PalLib",
    'tests/ssh/test_ssh_e01_cabi.kova'
)

Run-Suite 'kova_terminal_layers' $PythonBin @('scripts/check_terminal_layers.py')

Run-Suite 'kova_terminal_v2_command_editor' $KovaBin @(
    'test', '--sanitize=mem',
    "--link-lib=$PalLib",
    'tests/test_terminal_v2_command_editor.kova'
)

$renderLinkArgs = @(& $PythonBin 'src/pal/build_native_pal.py' '--print-render-link-args' | Where-Object { $_ -ne '' })
if ($LASTEXITCODE -ne 0) { throw "build_native_pal.py --print-render-link-args failed with exit code $LASTEXITCODE" }
# kova test launches a temporary executable with the project root as its cwd.
# Expose the staged DLL there for this suite without changing PATH or overwriting a file.
$testDll = Join-Path $RootDir 'kova_window_shell.dll'
[IO.File]::Copy((Join-Path $BinDir 'kova_window_shell.dll'), $testDll, $false)
try {
    Run-Suite 'kova_terminal_v2_warp_surface' $KovaBin (@('test', '--sanitize=mem') + $renderLinkArgs + @('tests/test_terminal_v2_warp_surface.kova'))
    Run-Suite 'kova_warp_sidebar_and_reactive' $KovaBin (@('test', '--sanitize=mem') + $renderLinkArgs + @('tests/test_warp_sidebar_and_reactive.kova'))
} finally {
    Remove-Item -LiteralPath $testDll
}

Run-Suite 'kova_terminal_desktop_version' (Join-Path $BinDir 'kova-terminal-desktop.exe') @('--version')
Run-Suite 'kova_terminal_desktop_smoke' (Join-Path $BinDir 'kova-terminal-desktop.exe') @('--smoke')
Run-Suite 'kova_terminal_perf_bench_smoke' (Join-Path $BinDir 'kova-terminal-perf-bench.exe') @('--quick')
Run-Suite 'kova_terminal_mux_cli_smoke' (Join-Path $BinDir 'kova-terminal-mux.exe') @('--version')
Run-Suite 'kova_terminal_cli_smoke' (Join-Path $BinDir 'kova-terminal.exe') @('--version')
Run-Suite 'kova_terminal_cli_headless_smoke' (Join-Path $BinDir 'kova-terminal.exe') @('--smoke')
# Use forward slashes for --out-dir because OsFs.mkdir_all rejects backslashes on Windows.
Run-Suite 'kova_terminal_visual_report_tests' (Join-Path $BinDir 'kova-terminal-visual-report.exe') @('--out-dir', 'kova-out/visual-report-test-out')

Write-Host "All $Passed test suites passed."

Write-Host '=== Type check terminal modules and command entrypoints ==='
$kovaFiles = @(Get-ChildItem -Path (Join-Path $RootDir 'x\terminal'), (Join-Path $RootDir 'cmd') -Recurse -Filter '*.kova') |
    ForEach-Object { [IO.Path]::GetRelativePath($RootDir, $_.FullName).Replace('\', '/') } |
    Sort-Object -CaseSensitive
Invoke-Checked $KovaBin (@('check') + $kovaFiles)
