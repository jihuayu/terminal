<#
.SYNOPSIS
    Manual-only Docker Linux TUI Visual Showcase Suite for Kova Terminal.
    Disabled by default everywhere (never runs during normal test runs or CI).
.DESCRIPTION
    Builds a self-contained Debian Linux TUI lab image (neovim, btop, tmux, glow,
    bat, chafa, htop + Kova terminfo), captures headless screenshots of each TUI
    through kova-terminal, and generates a Markdown report with embedded PNGs.
.EXAMPLE
    .\scripts\run_docker_tui_visual.ps1 -ValidateOnly
.EXAMPLE
    .\scripts\run_docker_tui_visual.ps1 -DryRun -Cases markdown_glow,dashboard_btop
.EXAMPLE
    .\scripts\run_docker_tui_visual.ps1 -NoBuild -OutDir reports/docker-tui
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $false)]
    [string]$BuildDir = "",

    [Parameter(Mandatory = $false)]
    [string]$OutDir = "reports/docker-tui",

    [Parameter(Mandatory = $false)]
    [string[]]$Cases = @(),

    [Parameter(Mandatory = $false)]
    [ValidateRange(320, 7680)]
    [int]$Width = 1280,

    [Parameter(Mandatory = $false)]
    [ValidateRange(240, 4320)]
    [int]$Height = 800,

    [Parameter(Mandatory = $false)]
    [ValidateRange(8, 48)]
    [int]$FontSize = 15,

    [Parameter(Mandatory = $false)]
    [ValidateRange(1000, 60000)]
    [int]$AutoExitMs = 6000,

    [Parameter(Mandatory = $false)]
    [string]$ImageTag = "kova-tui-lab:latest",

    [Parameter(Mandatory = $false)]
    [string]$Term = "xterm-256color",

    [Parameter(Mandatory = $false)]
    [switch]$NoBuild,

    [Parameter(Mandatory = $false)]
    [switch]$DryRun,

    [Parameter(Mandatory = $false)]
    [switch]$ValidateOnly
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

$AllCases = @(
    "markdown_glow",
    "code_bat",
    "image_chafa_kitty",
    "dashboard_btop",
    "multipane_tmux",
    "editor_neovim",
    "process_htop"
)

$RootDir = (Resolve-Path (Join-Path (Split-Path -Parent $MyInvocation.MyCommand.Path) "..")).Path
if ([string]::IsNullOrWhiteSpace($BuildDir)) {
    $BuildDir = Join-Path $RootDir "kova-out/bin"
} elseif (-not [System.IO.Path]::IsPathRooted($BuildDir)) {
    $BuildDir = Join-Path $RootDir $BuildDir
}

if (-not [System.IO.Path]::IsPathRooted($OutDir)) {
    $OutDir = Join-Path $RootDir $OutDir
}

# Normalize -Cases (supports both array syntax and comma-separated values).
$SelectedCases = @()
if ($Cases.Count -eq 0) {
    $SelectedCases = @($AllCases)
} else {
    foreach ($entry in $Cases) {
        foreach ($part in ($entry -split ",")) {
            $trimmed = $part.Trim()
            if (-not [string]::IsNullOrWhiteSpace($trimmed)) {
                $SelectedCases += $trimmed
            }
        }
    }
}

foreach ($c in $SelectedCases) {
    if ($AllCases -notcontains $c) {
        throw "Unknown Docker TUI case '$c'. Valid cases: $($AllCases -join ', ')"
    }
}

function Test-DockerTuiAssets {
    param([string]$RepoRoot)

    $requiredFiles = @(
        "tests/docker_tui/Dockerfile",
        "tests/docker_tui/run_case.sh",
        "tests/docker_tui/sample.md",
        "tests/docker_tui/sample.kova",
        "tests/docker_tui/README.md",
        "packaging/terminfo/kova-terminal.terminfo",
        "packaging/icons/kova-terminal-256.png"
    )

    foreach ($rel in $requiredFiles) {
        $full = Join-Path $RepoRoot $rel
        if (-not (Test-Path -LiteralPath $full)) {
            throw "Required Docker TUI asset missing: $rel"
        }
    }

    # Ensure Linux container scripts/Dockerfile stay LF-only (CRLF breaks #!/usr/bin/env bash in Docker).
    foreach ($lfRel in @("tests/docker_tui/Dockerfile", "tests/docker_tui/run_case.sh")) {
        $bytes = [System.IO.File]::ReadAllBytes((Join-Path $RepoRoot $lfRel))
        for ($i = 0; $i -lt ($bytes.Length - 1); $i++) {
            if ($bytes[$i] -eq 13 -and $bytes[$i + 1] -eq 10) {
                throw "CRLF line ending detected in Linux container asset: $lfRel"
            }
        }
    }

    $dockerfileText = [System.IO.File]::ReadAllText((Join-Path $RepoRoot "tests/docker_tui/Dockerfile"))
    foreach ($needle in @("FROM ", "ENTRYPOINT ", "kova-terminal.terminfo", "run_case.sh")) {
        if (-not $dockerfileText.Contains($needle)) {
            throw "tests/docker_tui/Dockerfile is missing required directive/reference: $needle"
        }
    }

    $runCaseText = [System.IO.File]::ReadAllText((Join-Path $RepoRoot "tests/docker_tui/run_case.sh"))
    foreach ($caseName in $AllCases) {
        if (-not $runCaseText.Contains("${caseName})")) {
            throw "tests/docker_tui/run_case.sh is missing handler for case: $caseName"
        }
    }
}

function Read-PngDimensions {
    param([string]$Path)
    if (-not (Test-Path -LiteralPath $Path)) {
        return $null
    }
    $bytes = [System.IO.File]::ReadAllBytes($Path)
    if ($bytes.Length -lt 24) {
        return $null
    }
    # Verify 8-byte PNG signature: 89 50 4E 47 0D 0A 1A 0A
    $sig = @(0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A)
    for ($i = 0; $i -lt 8; $i++) {
        if ($bytes[$i] -ne $sig[$i]) {
            return $null
        }
    }
    $w = ([uint32]$bytes[16] -shl 24) -bor ([uint32]$bytes[17] -shl 16) -bor ([uint32]$bytes[18] -shl 8) -bor [uint32]$bytes[19]
    $h = ([uint32]$bytes[20] -shl 24) -bor ([uint32]$bytes[21] -shl 16) -bor ([uint32]$bytes[22] -shl 8) -bor [uint32]$bytes[23]
    return [PSCustomObject]@{
        Width = $w
        Height = $h
        Bytes = $bytes.Length
    }
}

Test-DockerTuiAssets -RepoRoot $RootDir

if ($ValidateOnly) {
    Write-Host "[OK] Docker Linux TUI visual suite validation passed."
    Write-Host "     Dockerfile : $(Join-Path $RootDir 'tests/docker_tui/Dockerfile')"
    Write-Host "     Cases ($($SelectedCases.Count))  : $($SelectedCases -join ', ')"
    Write-Host "     Viewport   : ${Width}x${Height} @ ${FontSize}px (auto-exit ${AutoExitMs}ms)"
    exit 0
}

$KovaExe = Join-Path $BuildDir "kova-terminal.exe"
if (-not (Test-Path -LiteralPath $KovaExe) -and -not $IsWindows) {
    $KovaExe = Join-Path $BuildDir "kova-terminal"
}

$DockerfilePath = Join-Path $RootDir "tests/docker_tui/Dockerfile"
$BuildCmdDisplay = "docker build -t $ImageTag -f tests/docker_tui/Dockerfile ."

if ($DryRun) {
    Write-Host "[DRY-RUN] Manual Docker Linux TUI Visual Showcase Suite"
    if (-not $NoBuild) {
        Write-Host "  build : $BuildCmdDisplay"
    } else {
        Write-Host "  build : (skipped via -NoBuild, reusing $ImageTag)"
    }
    foreach ($caseName in $SelectedCases) {
        $shotRel = "shots/$caseName.png"
        $shotFull = Join-Path (Join-Path $OutDir "shots") "$caseName.png"
        $dockerCmd = "docker run --rm -it -e TERM=$Term -e COLORTERM=truecolor $ImageTag $caseName"
        Write-Host "  case  : $caseName -> $shotRel"
        Write-Host "    cmd : `"$KovaExe`" --headless --no-shell-integration --width $Width --height $Height --font-size $FontSize --shell cmd.exe --cmd `"$dockerCmd`" --screenshot `"$shotFull`" --auto-exit-ms $AutoExitMs"
    }
    Write-Host "  report: $(Join-Path $OutDir 'report.md')"
    exit 0
}

# Check Docker CLI & daemon availability cleanly before running any container work.
$DockerBin = Get-Command docker -ErrorAction SilentlyContinue
if ($null -eq $DockerBin) {
    Write-Host "[SKIP] Docker CLI not found in PATH; install/start Docker Desktop and re-run scripts/run_docker_tui_visual.ps1."
    exit 0
}

$prevErrPref = $ErrorActionPreference
$ErrorActionPreference = "Continue"
& $DockerBin.Source info *> $null
$dockerInfoExit = $LASTEXITCODE
$ErrorActionPreference = $prevErrPref

if ($dockerInfoExit -ne 0) {
    Write-Host "[SKIP] Docker daemon is not running; start Docker Desktop and re-run scripts/run_docker_tui_visual.ps1."
    exit 0
}

if (-not (Test-Path -LiteralPath $KovaExe)) {
    throw "kova-terminal binary not found: $KovaExe (run 'kova build --release' first, or pass -BuildDir)"
}

if (-not $NoBuild) {
    Write-Host "Building Docker Linux TUI lab image '$ImageTag'..."
    & $DockerBin.Source build -t $ImageTag -f $DockerfilePath $RootDir
    if ($LASTEXITCODE -ne 0) {
        throw "docker build failed with exit code $LASTEXITCODE"
    }
}

$ShotsDir = Join-Path $OutDir "shots"
New-Item -ItemType Directory -Force -Path $ShotsDir | Out-Null

$Results = @()
$PassedCount = 0

foreach ($caseName in $SelectedCases) {
    $shotPath = Join-Path $ShotsDir "$caseName.png"
    if (Test-Path -LiteralPath $shotPath) {
        Remove-Item -LiteralPath $shotPath -Force
    }

    $dockerRunCmd = "docker run --rm -it -e TERM=$Term -e COLORTERM=truecolor $ImageTag $caseName"
    $displayCmd = "kova-terminal --headless --no-shell-integration --width $Width --height $Height --font-size $FontSize --shell cmd.exe --cmd `"$dockerRunCmd`" --screenshot shots/$caseName.png --auto-exit-ms $AutoExitMs"

    Write-Host "Capturing [$caseName] (${Width}x${Height} @ ${FontSize}px)..."
    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    $procArgs = @(
        "--headless",
        "--no-shell-integration",
        "--width", "$Width",
        "--height", "$Height",
        "--font-size", "$FontSize",
        "--shell", "cmd.exe",
        "--cmd", "`"$dockerRunCmd`"",
        "--screenshot", "`"$shotPath`"",
        "--auto-exit-ms", "$AutoExitMs"
    )
    $proc = Start-Process -FilePath $KovaExe -ArgumentList $procArgs -NoNewWindow -Wait -PassThru
    $exitCode = if ($null -ne $proc) { $proc.ExitCode } else { 1 }
    $sw.Stop()

    $pngInfo = Read-PngDimensions -Path $shotPath
    $status = "FAIL"
    $dimText = "-"
    $bytesText = "0 B"
    if ($null -ne $pngInfo -and $pngInfo.Width -gt 0 -and $pngInfo.Height -gt 0) {
        $status = "PASS"
        $dimText = "$($pngInfo.Width)x$($pngInfo.Height)"
        $bytesText = "$($pngInfo.Bytes) B"
        $PassedCount++
    }

    $Results += [PSCustomObject]@{
        Case = $caseName
        Status = $status
        ExitCode = $exitCode
        Dimensions = $dimText
        Bytes = $bytesText
        ElapsedMs = [int]$sw.ElapsedMilliseconds
        Command = $displayCmd
        RelShot = "shots/$caseName.png"
    }
}

# Generate Markdown report with LF line endings.
$TimestampUtc = (Get-Date).ToUniversalTime().ToString("yyyy-MM-dd HH:mm:ss 'UTC'")
$Lines = [System.Collections.Generic.List[string]]::new()
$Lines.Add("# Kova Terminal — Docker Linux TUI Visual Showcase Report")
$Lines.Add("")
$Lines.Add("- **Generated**: $TimestampUtc")
$Lines.Add("- **Image**: ``$ImageTag``")
$Lines.Add("- **Viewport**: ``${Width}x${Height}`` @ ``${FontSize}px`` (``TERM=$Term``, ``COLORTERM=truecolor``)")
$Lines.Add("- **Summary**: **$PassedCount / $($Results.Count)** screenshots captured")
$Lines.Add("")
$Lines.Add("## Checkpoint Summary")
$Lines.Add("")
$Lines.Add("| Case | Status | Dimensions | PNG Size | Elapsed | Exit Code |")
$Lines.Add("| :--- | :---: | :---: | ---: | ---: | ---: |")
foreach ($r in $Results) {
    $Lines.Add("| ``$($r.Case)`` | **$($r.Status)** | $($r.Dimensions) | $($r.Bytes) | $($r.ElapsedMs) ms | $($r.ExitCode) |")
}
$Lines.Add("")
$Lines.Add("## Captured Screenshots")
$Lines.Add("")
foreach ($r in $Results) {
    $Lines.Add("### ``$($r.Case)`` ($($r.Status))")
    $Lines.Add("")
    $Lines.Add("- **Command**: ``$($r.Command)``")
    $Lines.Add("- **Dimensions**: ``$($r.Dimensions)`` ($($r.Bytes), $($r.ElapsedMs) ms)")
    $Lines.Add("")
    if ($r.Status -eq "PASS") {
        $Lines.Add("![$($r.Case)]($($r.RelShot))")
    } else {
        $Lines.Add("> Screenshot missing or invalid PNG (``$($r.RelShot)``).")
    }
    $Lines.Add("")
}

$ReportPath = Join-Path $OutDir "report.md"
$Utf8NoBom = New-Object System.Text.UTF8Encoding($false)
[System.IO.File]::WriteAllText($ReportPath, ($Lines -join "`n") + "`n", $Utf8NoBom)

Write-Host "Docker Linux TUI visual report ready ($PassedCount/$($Results.Count) captured): $ReportPath"
if ($PassedCount -lt $Results.Count) {
    exit 1
}
exit 0
