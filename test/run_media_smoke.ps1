param(
    [ValidateSet("Debug", "Release")]
    [string]$Configuration = "Release",
    [ValidateSet("dev", "staging", "prod")]
    [string]$Profile = "dev",
    [ValidateSet("Hardware", "Synthetic")]
    [string]$Mode = "Hardware",
    [ValidateSet("", "media_baseline", "synthetic_baseline", "synthetic_reconnect")]
    [string]$ScenarioName = "",
    [string]$VmHost = "192.168.0.103",
    [string]$VmUser = "hbk",
    [switch]$NoBuild,
    [int]$TimeoutSeconds = 0
)

$ErrorActionPreference = "Stop"
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$runId = "{0}-{1}" -f (Get-Date -Format "yyyyMMdd-HHmmss"), ([guid]::NewGuid().ToString("N").Substring(0, 8))
$runDir = Join-Path $repoRoot "test\artifacts\media-smoke\$runId"
$hostDir = Join-Path $runDir "host"
$guestDir = Join-Path $runDir "guest"
$serverDir = Join-Path $runDir "server"
$serverEvents = Join-Path $serverDir "events.jsonl"
$coordFile = Join-Path $runDir "coordination.json"
$serverBefore = Join-Path $runDir "server-before.json"
$serverAfter = Join-Path $runDir "server-after.json"
$configName = $Configuration.ToLowerInvariant()
$clientDir = Join-Path $repoRoot "dist\client-test-$configName"
$clientExe = Join-Path $clientDir "WeMeetClient.exe"
$ffprobe = Join-Path $repoRoot "ffmpeg-4.2.2\bin\ffprobe.exe"
$python = (Get-Command python -ErrorAction Stop).Source
$scenarioName = if ([string]::IsNullOrWhiteSpace($ScenarioName)) {
    if ($Mode -eq "Synthetic") { "synthetic_baseline" } else { "media_baseline" }
} else {
    $ScenarioName
}
$scenarioPath = Join-Path $repoRoot "test\scenarios\$scenarioName.json"
if (-not (Test-Path -LiteralPath $scenarioPath -PathType Leaf)) {
    throw "Scenario file not found: $scenarioPath"
}
$scenario = Get-Content -LiteralPath $scenarioPath -Raw | ConvertFrom-Json
if ($scenario.name -ne $scenarioName) {
    throw "Scenario name mismatch in $scenarioPath"
}
$expectedScenarioMode = $Mode.ToLowerInvariant()
if ($scenario.mode -ne $expectedScenarioMode) {
    throw "Scenario mode '$($scenario.mode)' does not match requested mode '$expectedScenarioMode'"
}
if ($TimeoutSeconds -le 0) { $TimeoutSeconds = [int]$scenario.timeout_seconds + 20 }
$hostProcess = $null
$guestProcess = $null
$runError = $null
$serverJournalSinceUtc = $null

$missingVariables = @()
foreach ($name in @(
    "WEMEET_TEST_ACCOUNT_HOST",
    "WEMEET_TEST_PASSWORD_HOST",
    "WEMEET_TEST_ACCOUNT_GUEST",
    "WEMEET_TEST_PASSWORD_GUEST"
)) {
    if ([string]::IsNullOrWhiteSpace([Environment]::GetEnvironmentVariable($name))) {
        $missingVariables += $name
    }
}
if ($missingVariables.Count -gt 0) {
    New-Item -ItemType Directory -Force -Path $runDir | Out-Null
    $details = "Missing environment variables: " + ($missingVariables -join ", ")
    [ordered]@{ result = "SKIP"; reason = $details } | ConvertTo-Json |
        Set-Content -LiteralPath (Join-Path $runDir "report.json") -Encoding UTF8
    @("# WeMeet media smoke: SKIP", "", $details) |
        Set-Content -LiteralPath (Join-Path $runDir "report.md") -Encoding UTF8
    Write-Output "MEDIA_SMOKE=SKIP"
    Write-Output (Join-Path $runDir "report.md")
    exit 2
}

$invalidPasswordVariables = @()
foreach ($name in @("WEMEET_TEST_PASSWORD_HOST", "WEMEET_TEST_PASSWORD_GUEST")) {
    $length = [Environment]::GetEnvironmentVariable($name).Length
    if ($length -lt 8 -or $length -gt 16) { $invalidPasswordVariables += $name }
}
if ($invalidPasswordVariables.Count -gt 0) {
    New-Item -ItemType Directory -Force -Path $runDir | Out-Null
    $details = "Test passwords must be 8-16 characters: " + ($invalidPasswordVariables -join ", ")
    [ordered]@{ result = "SKIP"; reason = $details } | ConvertTo-Json |
        Set-Content -LiteralPath (Join-Path $runDir "report.json") -Encoding UTF8
    @("# WeMeet media smoke: SKIP", "", $details) |
        Set-Content -LiteralPath (Join-Path $runDir "report.md") -Encoding UTF8
    Write-Output "MEDIA_SMOKE=SKIP"
    Write-Output (Join-Path $runDir "report.md")
    exit 2
}

function Get-ServerSnapshot {
    param([string]$Path)

    $target = "$VmUser@$VmHost"
    $sshOptions = @("-o", "BatchMode=yes", "-o", "ConnectTimeout=5")
    $stateLines = & ssh @sshOptions $target "systemctl show wemeet-server --property=MainPID --property=NRestarts --property=ActiveState --property=SubState --no-pager"
    if ($LASTEXITCODE -ne 0) { throw "Unable to read wemeet-server service state from $target" }
    $tcpLines = & ssh @sshOptions $target "ss -ltn"
    if ($LASTEXITCODE -ne 0) { throw "Unable to read TCP listeners from $target" }
    $udpLines = & ssh @sshOptions $target "ss -lun"
    if ($LASTEXITCODE -ne 0) { throw "Unable to read UDP listeners from $target" }

    $values = @{}
    foreach ($line in $stateLines) {
        if ($line -match "^([^=]+)=(.*)$") { $values[$Matches[1]] = $Matches[2] }
    }
    $snapshot = [ordered]@{
        captured_at_utc = [DateTime]::UtcNow.ToString("o")
        host = $VmHost
        pid = [int64]$values["MainPID"]
        nrestarts = [int64]$values["NRestarts"]
        active = $values["ActiveState"]
        sub = $values["SubState"]
        tcp_listening = [bool]($tcpLines -match ":8080\s")
        udp_listening = [bool]($udpLines -match ":8081\s")
    }
    $snapshot | ConvertTo-Json | Set-Content -LiteralPath $Path -Encoding UTF8
}

function Get-ServerRtcEvents {
    param(
        [string]$SinceUtc,
        [string]$Path
    )

    $target = "$VmUser@$VmHost"
    $sshOptions = @("-o", "BatchMode=yes", "-o", "ConnectTimeout=5")
    $remoteCommand = "journalctl -u wemeet-server --since '$SinceUtc' --output cat --no-pager"
    $journalLines = & ssh @sshOptions $target $remoteCommand
    if ($LASTEXITCODE -ne 0) { throw "Unable to read wemeet-server journal from $target" }

    $jsonLines = [System.Collections.Generic.List[string]]::new()
    foreach ($line in $journalLines) {
        if ($line -notmatch '^\[rtc-event\]\s+(\{.*\})$') { continue }
        try {
            $event = $Matches[1] | ConvertFrom-Json
            $event.test_run_id = $runId
            $event | Add-Member -NotePropertyName run_id -NotePropertyValue $runId -Force
            $event | Add-Member -NotePropertyName event -NotePropertyValue $event.event_name -Force
            $event | Add-Member -NotePropertyName scenario -NotePropertyValue $scenarioName -Force
            $event | Add-Member -NotePropertyName orchestration_enriched -NotePropertyValue $true -Force
            if ($event.wall_timestamp_ms -ne $null) {
                $timestamp = [DateTimeOffset]::FromUnixTimeMilliseconds([int64]$event.wall_timestamp_ms)
                $event | Add-Member -NotePropertyName timestamp_utc `
                    -NotePropertyValue $timestamp.UtcDateTime.ToString("o") -Force
            }
            $jsonLines.Add(($event | ConvertTo-Json -Compress -Depth 8))
        }
        catch {
            Write-Warning "Ignoring malformed server RTC event: $($_.Exception.Message)"
        }
    }
    $utf8NoBom = [System.Text.UTF8Encoding]::new($false)
    [System.IO.File]::WriteAllLines($Path, $jsonLines, $utf8NoBom)
}

function Start-TestClient {
    param(
        [string]$Role,
        [string]$ArtifactDir
    )

    $stdout = Join-Path $ArtifactDir "stdout.log"
    $stderr = Join-Path $ArtifactDir "stderr.log"
    $arguments = @(
        "--test-automation",
        "--role", $Role,
        "--run-id", $runId,
        "--scenario", $scenarioName,
        "--artifact-dir", $ArtifactDir,
        "--coord-file", $coordFile,
        "--stats-dump"
    )
    return Start-Process -FilePath $clientExe -ArgumentList $arguments `
        -WorkingDirectory $clientDir -RedirectStandardOutput $stdout `
        -RedirectStandardError $stderr -PassThru
}

function Wait-TestClients {
    $deadline = [DateTime]::UtcNow.AddSeconds($TimeoutSeconds)
    while ([DateTime]::UtcNow -lt $deadline) {
        if ($hostProcess.HasExited -and $guestProcess.HasExited) { return }
        Start-Sleep -Milliseconds 250
    }
    throw "Media smoke timed out after $TimeoutSeconds seconds"
}

try {
    New-Item -ItemType Directory -Force -Path $hostDir, $guestDir, $serverDir | Out-Null
    if (-not $NoBuild) {
        # Run the build in an isolated PowerShell process. Native compiler
        # warnings are written to stderr; in Windows PowerShell a caller using
        # 2>&1 plus ErrorActionPreference=Stop can otherwise turn a successful
        # build warning into a terminating NativeCommandError.
        $buildStdout = Join-Path $runDir "build.stdout.log"
        $buildStderr = Join-Path $runDir "build.stderr.log"
        $buildArguments = @(
            "-NoProfile", "-ExecutionPolicy", "Bypass",
            "-File", (Join-Path $repoRoot "scripts\build-client.ps1"),
            "-Configuration", $Configuration,
            "-Profile", $Profile,
            "-TestAutomation", "-Clean"
        )
        $buildProcess = Start-Process -FilePath "powershell.exe" `
            -ArgumentList $buildArguments -WindowStyle Hidden -Wait -PassThru `
            -RedirectStandardOutput $buildStdout -RedirectStandardError $buildStderr
        if ($buildProcess.ExitCode -ne 0) {
            throw "Test automation client build failed with exit code $($buildProcess.ExitCode); see $buildStdout and $buildStderr"
        }
    }
    if (-not (Test-Path -LiteralPath $clientExe -PathType Leaf)) {
        throw "Test client executable not found: $clientExe"
    }
    if (-not (Test-Path -LiteralPath $ffprobe -PathType Leaf)) {
        throw "ffprobe not found: $ffprobe"
    }

    Get-ServerSnapshot -Path $serverBefore
    $serverJournalSinceUtc = [DateTime]::UtcNow.AddSeconds(-1).ToString("yyyy-MM-dd HH:mm:ss.fff 'UTC'")
    $hostProcess = Start-TestClient -Role "host" -ArtifactDir $hostDir
    $guestProcess = Start-TestClient -Role "guest" -ArtifactDir $guestDir
    Wait-TestClients
}
catch {
    $runError = $_.Exception.Message
    $runError | Set-Content -LiteralPath (Join-Path $runDir "orchestration-error.txt") -Encoding UTF8
    Write-Warning $runError
}
finally {
    foreach ($process in @($hostProcess, $guestProcess)) {
        if ($process -and -not $process.HasExited) {
            Stop-Process -Id $process.Id -Force -ErrorAction SilentlyContinue
            $process.WaitForExit(5000) | Out-Null
        }
    }
    foreach ($entry in @(@($hostProcess, $hostDir), @($guestProcess, $guestDir))) {
        $process = $entry[0]
        $artifactDir = $entry[1]
        if ($process) {
            $trace = "C:\temp\wemeet_trace_$($process.Id).log"
            if (Test-Path -LiteralPath $trace -PathType Leaf) {
                Copy-Item -LiteralPath $trace -Destination (Join-Path $artifactDir "trace.log") -Force
            }
        }
    }
    try { Get-ServerSnapshot -Path $serverAfter } catch { Write-Warning $_ }
    if ($serverJournalSinceUtc) {
        try { Get-ServerRtcEvents -SinceUtc $serverJournalSinceUtc -Path $serverEvents }
        catch { Write-Warning $_ }
    }
}

function Get-TestProcessExitCode {
    param(
        $Process,
        [string]$ArtifactDir
    )

    if ($Process) {
        try {
            $Process.Refresh()
            if ($Process.HasExited) {
                # Start-Process may report HasExited before redirected streams
                # and ExitCode have been refreshed. WaitForExit closes that race.
                $Process.WaitForExit()
                $code = $Process.ExitCode
                if ($null -ne $code) { return [int]$code }
            }
        }
        catch {
            Write-Warning "OS exit code unavailable for PID $($Process.Id): $($_.Exception.Message)"
        }
    }

    # Windows can release a Start-Process handle before ExitCode becomes
    # readable. Only after the process is no longer running, fall back to the
    # controller's final durable event. A missing/non-numeric event remains -1.
    $eventsPath = Join-Path $ArtifactDir "events.jsonl"
    if ($Process -and (Get-Process -Id $Process.Id -ErrorAction SilentlyContinue)) { return -1 }
    if (Test-Path -LiteralPath $eventsPath -PathType Leaf) {
        $complete = Get-Content -LiteralPath $eventsPath | ForEach-Object {
            try { $_ | ConvertFrom-Json } catch { $null }
        } | Where-Object { $_.event -eq "scenario_complete" } | Select-Object -Last 1
        if ($complete -and $complete.exit_code -is [ValueType]) {
            Write-Warning "Using durable scenario_complete exit code for PID $($Process.Id)"
            return [int]$complete.exit_code
        }
    }
    return -1
}

$hostExit = Get-TestProcessExitCode $hostProcess $hostDir
$guestExit = Get-TestProcessExitCode $guestProcess $guestDir
& $python (Join-Path $PSScriptRoot "assert_media_smoke.py") `
    --run-dir $runDir --ffprobe $ffprobe `
    --server-before $serverBefore --server-after $serverAfter `
    --expected-scenario $scenarioName `
    --host-exit $hostExit --guest-exit $guestExit
exit $LASTEXITCODE
