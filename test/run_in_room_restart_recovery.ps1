param(
    [string]$VmHost = "122.152.221.93",
    [string]$VmUser = "ubuntu",
    [string]$SshKeyPath = "",
    [string]$ServerIp = "122.152.221.93",
    [ValidateRange(1, 65535)][int]$TcpPort = 8080,
    [ValidateRange(1, 65535)][int]$UdpPort = 8081,
    [string]$ScenarioPath = "",
    [ValidateRange(10, 300)][int]$MarkerTimeoutSeconds = 60
)

$ErrorActionPreference = "Stop"
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
if ([string]::IsNullOrWhiteSpace($ScenarioPath)) {
    $ScenarioPath = Join-Path $PSScriptRoot "scenarios\headless_server_restart_recovery.json"
}
$ScenarioPath = (Resolve-Path -LiteralPath $ScenarioPath).Path
$scenario = Get-Content -LiteralPath $ScenarioPath -Raw | ConvertFrom-Json
$runId = "{0}-{1}" -f (Get-Date -Format "yyyyMMdd-HHmmss"), ([guid]::NewGuid().ToString("N").Substring(0, 8))
$artifactRoot = Join-Path $PSScriptRoot "artifacts\headless-restart"
$runDir = Join-Path $artifactRoot $runId
New-Item -ItemType Directory -Path $artifactRoot -Force | Out-Null
$stdoutPath = Join-Path $artifactRoot "runner-$runId.stdout.log"
$stderrPath = Join-Path $artifactRoot "runner-$runId.stderr.log"
$remoteDir = "/tmp/wemeet-in-room-restart-$runId"
$remoteScript = "$remoteDir/restart_cycle.sh"
$target = "$VmUser@$VmHost"
$sshOptions = @("-o", "BatchMode=yes", "-o", "ConnectTimeout=8")
if (-not [string]::IsNullOrWhiteSpace($SshKeyPath)) {
    $sshOptions += @("-i", (Resolve-Path -LiteralPath $SshKeyPath).Path)
}

if ([string]::IsNullOrWhiteSpace($env:WEMEET_HEADLESS_ACCOUNTS_JSON)) {
    throw "WEMEET_HEADLESS_ACCOUNTS_JSON is required and must contain isolated accounts"
}

function Get-ServiceSnapshot {
    $lines = @(& ssh @sshOptions $target `
        "systemctl show wemeet-server --property=MainPID --property=NRestarts --property=ActiveState --property=SubState --no-pager")
    if ($LASTEXITCODE -ne 0) { throw "Unable to read remote service state" }
    $snapshot = [ordered]@{}
    foreach ($line in $lines) {
        if ($line -match '^([^=]+)=(.*)$') { $snapshot[$Matches[1]] = $Matches[2] }
    }
    return $snapshot
}

$runnerProcess = $null
$runnerExit = $null
$restartExit = $null
$restartOutput = @()
$before = $null
$after = $null
$runError = $null
$markerObservedUtc = $null
$restartStartedUtc = $null
$restartCompletedUtc = $null
$cleanupError = $null

try {
    $before = Get-ServiceSnapshot
    & ssh @sshOptions $target "mkdir -p '$remoteDir'"
    if ($LASTEXITCODE -ne 0) { throw "Unable to create remote restart directory" }
    & scp @sshOptions (Join-Path $PSScriptRoot "server-restart\restart_cycle.sh") `
        "${target}:${remoteScript}"
    if ($LASTEXITCODE -ne 0) { throw "Unable to upload restart helper" }

    $python = (Get-Command python -ErrorAction Stop).Source
    $arguments = @(
        (Join-Path $PSScriptRoot "headless-client\runner.py"),
        "--scenario", $ScenarioPath,
        "--artifact-root", $artifactRoot,
        "--server-ip", $ServerIp,
        "--tcp-port", [string]$TcpPort,
        "--udp-port", [string]$UdpPort,
        "--run-id", $runId
    )
    $runnerProcess = Start-Process -FilePath $python -ArgumentList $arguments `
        -WorkingDirectory $repoRoot -NoNewWindow -PassThru `
        -RedirectStandardOutput $stdoutPath -RedirectStandardError $stderrPath

    $markerPath = Join-Path $runDir "client-0\events.jsonl"
    $markerDeadline = [DateTime]::UtcNow.AddSeconds($MarkerTimeoutSeconds)
    while ([DateTime]::UtcNow -lt $markerDeadline) {
        if ($runnerProcess.HasExited) {
            throw "Headless runner exited before the coordinated reconnect marker"
        }
        if (Test-Path -LiteralPath $markerPath -PathType Leaf) {
            if (Select-String -LiteralPath $markerPath -SimpleMatch `
                    '"event":"reconnect_group_ready"' -Quiet) {
                $markerObservedUtc = [DateTime]::UtcNow.ToString("o")
                break
            }
        }
        Start-Sleep -Milliseconds 250
    }
    if (-not $markerObservedUtc) { throw "Timed out waiting for reconnect_group_ready" }

    $restartStartedUtc = [DateTime]::UtcNow.ToString("o")
    $restartOutput = @(& ssh @sshOptions $target "bash '$remoteScript' '$TcpPort' '$UdpPort'" 2>&1 |
        ForEach-Object { $_.ToString() })
    $restartExit = $LASTEXITCODE
    $restartCompletedUtc = [DateTime]::UtcNow.ToString("o")

    $runnerDeadline = [DateTime]::UtcNow.AddSeconds([int]$scenario.duration_seconds + 180)
    while (-not $runnerProcess.HasExited -and [DateTime]::UtcNow -lt $runnerDeadline) {
        Start-Sleep -Milliseconds 500
    }
    if (-not $runnerProcess.HasExited) {
        Stop-Process -Id $runnerProcess.Id -Force
        throw "Headless runner exceeded its recovery deadline"
    }
    $runnerExit = $runnerProcess.ExitCode
    $after = Get-ServiceSnapshot
}
catch {
    $runError = $_.Exception.Message
}
finally {
    if ($runnerProcess -and -not $runnerProcess.HasExited) {
        Stop-Process -Id $runnerProcess.Id -Force -ErrorAction SilentlyContinue
    }
    $cleanupOutput = @(& ssh @sshOptions $target "rm -rf -- '$remoteDir'" 2>&1)
    if ($LASTEXITCODE -ne 0) {
        $cleanupError = "remote helper cleanup failed: " + ($cleanupOutput -join " ")
    }
    if (-not (Test-Path -LiteralPath $runDir)) {
        New-Item -ItemType Directory -Path $runDir -Force | Out-Null
    }
    foreach ($item in @(@($stdoutPath, "runner.stdout.log"), @($stderrPath, "runner.stderr.log"))) {
        if (Test-Path -LiteralPath $item[0]) {
            Move-Item -LiteralPath $item[0] -Destination (Join-Path $runDir $item[1]) -Force
        }
    }
}

$runnerSummaryPath = Join-Path $runDir "summary.json"
$runnerSummary = if (Test-Path -LiteralPath $runnerSummaryPath) {
    Get-Content -LiteralPath $runnerSummaryPath -Raw | ConvertFrom-Json
} else { $null }
$restartLine = $restartOutput | Where-Object { $_ -match '^RECOVERY ' } | Select-Object -Last 1
$reportedPid = $null
$reportedRecoveryMs = $null
if ($restartLine -and $restartLine -match 'main_pid=(\d+) nrestarts=(\d+) duration_ms=(\d+)') {
    $reportedPid = [int64]$Matches[1]
    $reportedRecoveryMs = [double]$Matches[3]
}
$clientsRecovered = $false
if ($runnerSummary -and $runnerSummary.clients) {
    $clientsRecovered = @($runnerSummary.clients | Where-Object {
        $_.reconnect_count -ne 1 -or
        $_.packets_sent_after_reconnect -le 0 -or
        $_.packets_received_after_reconnect -le 0
    }).Count -eq 0
}
$pidChanged = ($before -and $after -and [int64]$before.MainPID -gt 0 -and
               [int64]$after.MainPID -gt 0 -and [int64]$before.MainPID -ne [int64]$after.MainPID)
$allPass = (-not $runError -and -not $cleanupError -and
            $restartExit -eq 0 -and $runnerExit -eq 0 -and
            $runnerSummary -and $runnerSummary.result -eq "PASS" -and
            $clientsRecovered -and $pidChanged -and $reportedPid -eq [int64]$after.MainPID)
$summary = [ordered]@{
    schema_version = "wemeet-in-room-restart-recovery/v1"
    test_run_id = $runId
    result = if ($allPass) { "PASS" } else { "FAIL" }
    error = $runError
    cleanup_error = $cleanupError
    scenario = $scenario.name
    target = $VmHost
    marker_observed_utc = $markerObservedUtc
    restart_started_utc = $restartStartedUtc
    restart_completed_utc = $restartCompletedUtc
    restart_exit = $restartExit
    restart_recovery_ms = $reportedRecoveryMs
    service_before = $before
    service_after = $after
    service_pid_changed = $pidChanged
    runner_exit = $runnerExit
    runner_result = if ($runnerSummary) { $runnerSummary.result } else { $null }
    all_clients_recovered = $clientsRecovered
    restart_output = @($restartOutput)
    scope = "in-room TCP re-login/rejoin and RTP/UDP SFU transport recovery; native codec, render quality and P1 cross-network media are not evaluated"
    missing_metrics = @("decode_fps", "render_fps", "objective_media_quality", "cross_network_e2e")
}
$summary | ConvertTo-Json -Depth 10 |
    Set-Content -LiteralPath (Join-Path $runDir "recovery-summary.json") -Encoding UTF8
$escaped = [System.Net.WebUtility]::HtmlEncode(($summary | ConvertTo-Json -Depth 10))
"<!doctype html><meta charset='utf-8'><title>WeMeet in-room restart recovery</title><h1>$($summary.result)</h1><pre>$escaped</pre>" |
    Set-Content -LiteralPath (Join-Path $runDir "recovery-report.html") -Encoding UTF8
Write-Output "IN_ROOM_RESTART_RECOVERY=$($summary.result)"
Write-Output (Join-Path $runDir "recovery-report.html")
exit $(if ($allPass) { 0 } else { 1 })
