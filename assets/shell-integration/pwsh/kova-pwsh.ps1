# kova-shell-integration v1 (pwsh / Windows PowerShell 5.1+)
# Zero-config PowerShell prompt wrapper preserving any existing user prompt function.
# Emits OSC 7 (CWD), OSC 133;A/B/C/D;<exit> (command boundaries) & OSC 633;E;<cmd>.

if ($env:KOVA_SHELL_INTEGRATION -eq '0') {
    return
}
if ($global:__KovaShellIntegrationLoaded) {
    return
}
$global:__KovaShellIntegrationLoaded = $true
$global:__KovaCmdRunning = $false

$global:__KovaEsc = [char]0x1b
$global:__KovaBel = [char]0x07

function global:Format-KovaOsc7Uri {
    param([string]$Path)
    if ([string]::IsNullOrEmpty($Path)) {
        return ''
    }
    if ($executionContext.SessionState.Path.CurrentLocation.Provider.Name -ne 'FileSystem') {
        return ''
    }
    $norm = $Path -replace '\\', '/'
    if (-not $norm.StartsWith('/')) {
        $norm = '/' + $norm
    }
    $encoded = [System.Uri]::EscapeUriString($norm)
    $hostName = $env:COMPUTERNAME
    if ([string]::IsNullOrEmpty($hostName)) {
        $hostName = 'localhost'
    }
    return "file://$hostName$encoded"
}

function global:Invoke-KovaPreexec {
    param([string]$CommandLine)
    $global:__KovaCmdRunning = $true
    $clean = ($CommandLine -replace "[\r\n]+", ' ' -replace "[\x00-\x1f]", '').Trim()
    $esc = $global:__KovaEsc
    $bel = $global:__KovaBel
    [Console]::Write("$esc]633;E;$clean$bel$esc]133;C$bel")
}

# Preserve existing prompt function cleanly
if (Test-Path Function:\prompt) {
    $global:__KovaOrigPrompt = $function:prompt
} else {
    $global:__KovaOrigPrompt = { "PS $($executionContext.SessionState.Path.CurrentLocation)$('>' * ($nestedPromptLevel + 1)) " }
}

function global:prompt {
    $lastOk = $?
    $lastExit = $global:LASTEXITCODE
    $ec = 0
    if (-not $lastOk) {
        $ec = if ($null -ne $lastExit -and $lastExit -ne 0) { [int]$lastExit } else { 1 }
    } elseif ($null -ne $lastExit -and $lastExit -ne 0) {
        $ec = [int]$lastExit
    }

    $esc = $global:__KovaEsc
    $bel = $global:__KovaBel
    $prefix = ''
    if ($global:__KovaCmdRunning) {
        $prefix += "$esc]133;D;$ec$bel"
        $global:__KovaCmdRunning = $false
    }

    $cwdPath = $executionContext.SessionState.Path.CurrentLocation.ProviderPath
    $osc7 = Format-KovaOsc7Uri -Path $cwdPath
    if (-not [string]::IsNullOrEmpty($osc7)) {
        $prefix += "$esc]7;$osc7$bel"
    }
    $prefix += "$esc]133;A$bel"

    $orig = ''
    try {
        $orig = & $global:__KovaOrigPrompt
    } catch {
        $orig = "PS $cwdPath> "
    }
    return "$prefix$orig$esc]133;B$bel"
}

# Hook PSReadLine AcceptLine when interactive so OSC 633;E + OSC 133;C fire automatically
if (Get-Module -Name PSReadLine -ErrorAction SilentlyContinue) {
    try {
        Set-PSReadLineKeyHandler -Key Enter -BriefDescription 'KovaShellIntegrationAcceptLine' -ScriptBlock {
            param($key, $arg)
            $line = $null
            $cursor = $null
            [Microsoft.PowerShell.PSConsoleReadLine]::GetBufferState([ref]$line, [ref]$cursor)
            if (-not [string]::IsNullOrWhiteSpace($line)) {
                Invoke-KovaPreexec -CommandLine $line
            }
            [Microsoft.PowerShell.PSConsoleReadLine]::AcceptLine($key, $arg)
        }
    } catch {
        # Graceful fallback in constrained/non-interactive hosts
    }
}
