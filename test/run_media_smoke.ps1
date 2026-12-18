param(
    [ValidateSet("Debug", "Release")]
    [string]$Configuration = "Release",
    [ValidateSet("dev", "staging", "prod")]
    [string]$Profile = "dev",
    [ValidateSet("Hardware", "Synthetic")]
    [string]$Mode = "Hardware",
    [ValidateSet("", "media_baseline", "synthetic_baseline", "synthetic_reconnect", "rtc_baseline_10m", "rtc_soak_30m", "rtc_soak_60m")]
    [string]$ScenarioName = "",
    [string]$VmHost = "192.168.0.103",
    [string]$VmUser = "hbk",
    [string]$SshKeyPath = "",
    [ValidateSet("", "baseline", "mild", "medium", "severe", "recovery")]
    [string]$NetworkProfile = "",
    [ValidateSet("ingress", "egress", "both")]
    [string]$NetworkDirection = "egress",
    [string]$NetworkPeerIp = "",
    [switch]$NetemDryRun,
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
$profileConfigPath = Join-Path $repoRoot "config\$Profile\client.conf.example"
if (-not (Test-Path -LiteralPath $profileConfigPath -PathType Leaf)) {
    throw "Profile client config not found: $profileConfigPath"
}
$profileConfigLines = @(Get-Content -LiteralPath $profileConfigPath |
    ForEach-Object { $_.Trim() } | Where-Object { -not [string]::IsNullOrWhiteSpace($_) })
if ($profileConfigLines.Count -ne 3) {
    throw "Profile client config must contain exactly three non-empty lines: $profileConfigPath"
}
$targetServerIp = $profileConfigLines[0]
try {
    $targetTcpPort = [int]$profileConfigLines[1]
    $targetUdpPort = [int]$profileConfigLines[2]
}
catch {
    throw "Profile client config ports must be integers: $profileConfigPath"
}
if ($targetTcpPort -lt 1 -or $targetTcpPort -gt 65535 -or
    $targetUdpPort -lt 1 -or $targetUdpPort -gt 65535) {
    throw "Profile client config ports must be in [1, 65535]: $profileConfigPath"
}
if ($TimeoutSeconds -le 0) { $TimeoutSeconds = [int]$scenario.timeout_seconds + 20 }
$hostProcess = $null
$guestProcess = $null
$runError = $null
$serverJournalSinceUtc = $null
$resourceSamples = @{}
$netemApplied = $false
$netemAttempted = $false
$netemReadySinceUtc = $null
$netemRemoteDir = "/tmp/wemeet-netem-$runId"
$netemEvents = [System.Collections.Generic.List[object]]::new()
$utf8NoBom = [System.Text.UTF8Encoding]::new($false)

if (-not [string]::IsNullOrWhiteSpace($SshKeyPath)) {
    if (-not (Test-Path -LiteralPath $SshKeyPath -PathType Leaf)) {
        throw "SSH key not found: $SshKeyPath"
    }
    $SshKeyPath = (Resolve-Path -LiteralPath $SshKeyPath).Path
}

function Get-SshOptions {
    $options = @("-o", "BatchMode=yes", "-o", "ConnectTimeout=5")
    if (-not [string]::IsNullOrWhiteSpace($SshKeyPath)) {
        $options += @("-i", $SshKeyPath)
    }
    return $options
}

function Add-NetemEvent {
    param([string]$Event, [string]$Result, [string[]]$OutputLines)
    $netemEvents.Add([ordered]@{
        event = $Event
        result = $Result
        timestamp_utc = [DateTime]::UtcNow.ToString("o")
        profile = if ([string]::IsNullOrWhiteSpace($NetworkProfile)) { "baseline" } else { $NetworkProfile }
        direction = $NetworkDirection
        output = @($OutputLines)
    })
    $netemEvents | ConvertTo-Json -Depth 6 |
        Set-Content -LiteralPath (Join-Path $runDir "netem-lifecycle.json") -Encoding UTF8
}

function Install-NetemScripts {
    $target = "$VmUser@$VmHost"
    $sshOptions = @(Get-SshOptions)
    $sourceDir = Join-Path $repoRoot "test\netem"
    & ssh @sshOptions $target "mkdir -p '$netemRemoteDir'"
    if ($LASTEXITCODE -ne 0) { throw "Unable to prepare remote netem directory" }
    foreach ($name in @("apply.sh", "cleanup.sh", "profiles.json")) {
        & scp @sshOptions (Join-Path $sourceDir $name) "${target}:${netemRemoteDir}/$name"
        if ($LASTEXITCODE -ne 0) { throw "Unable to upload netem script: $name" }
    }
}

function Test-MemberReady {
    param([string]$ArtifactDir)
    $path = Join-Path $ArtifactDir "events.jsonl"
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) { return $false }
    return [bool](Get-Content -LiteralPath $path | Select-String -SimpleMatch '"event":"member_ready"' -Quiet)
}

function Enable-Netem {
    if ([string]::IsNullOrWhiteSpace($NetworkProfile) -or $script:netemAttempted) { return }
    $script:netemAttempted = $true
    Install-NetemScripts
    $target = "$VmUser@$VmHost"
    $sshOptions = @(Get-SshOptions)
    if (-not [string]::IsNullOrWhiteSpace($NetworkPeerIp) -and
        $NetworkPeerIp -notmatch '^[0-9a-fA-F:.]+$') {
        throw "NetworkPeerIp contains unsupported characters"
    }
    $arguments = @("--profile", $NetworkProfile, "--direction", $NetworkDirection,
                   "--udp-port", [string]$targetUdpPort)
    if (-not [string]::IsNullOrWhiteSpace($NetworkPeerIp)) {
        $arguments += @("--peer-ip", $NetworkPeerIp)
    }
    if ($NetemDryRun) { $arguments += "--dry-run" }
    $sudo = if ($NetemDryRun) { "" } else { "sudo -n " }
    $remoteCommand = "${sudo}bash '$netemRemoteDir/apply.sh' " + ($arguments -join " ")
    $output = @(& ssh @sshOptions $target $remoteCommand)
    if ($LASTEXITCODE -ne 0) {
        Add-NetemEvent "apply" "failed" $output
        throw "Unable to apply netem profile '$NetworkProfile'"
    }
    Add-NetemEvent "apply" $(if ($NetemDryRun) { "dry_run" } else { "success" }) $output
    if (-not $NetemDryRun) { $script:netemApplied = $true }
}

function Disable-Netem {
    if ([string]::IsNullOrWhiteSpace($NetworkProfile)) { return }
    $target = "$VmUser@$VmHost"
    $sshOptions = @(Get-SshOptions)
    $output = @()
    $cleanupErrors = @()
    # Cleanup is idempotent and must also run after an ambiguous SSH/apply
    # failure: the remote script may have installed rules before the local
    # command observed a non-zero exit or lost its connection.
    if (-not $NetemDryRun -and $script:netemAttempted) {
        $output = @(& ssh @sshOptions $target "sudo -n bash '$netemRemoteDir/cleanup.sh'")
        $cleanupCode = $LASTEXITCODE
        Add-NetemEvent "cleanup" $(if ($cleanupCode -eq 0) { "success" } else { "failed" }) $output
        if ($cleanupCode -eq 0) {
            $script:netemApplied = $false
        }
        else {
            $cleanupErrors += "remote netem cleanup exited with code $cleanupCode"
        }
    }
    & ssh @sshOptions $target "rm -rf -- '$netemRemoteDir'" | Out-Null
    $removeCode = $LASTEXITCODE
    if ($removeCode -ne 0) {
        $cleanupErrors += "remote netem script removal exited with code $removeCode"
    }
    if ($cleanupErrors.Count -gt 0) {
        throw ($cleanupErrors -join "; ")
    }
}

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
    $sshOptions = @(Get-SshOptions)
    $stateLines = & ssh @sshOptions $target "systemctl show wemeet-server --property=MainPID --property=NRestarts --property=ActiveState --property=SubState --no-pager"
    if ($LASTEXITCODE -ne 0) { throw "Unable to read wemeet-server service state from $target" }
    $values = @{}
    foreach ($line in $stateLines) {
        if ($line -match "^([^=]+)=(.*)$") { $values[$Matches[1]] = $Matches[2] }
    }
    $serverPid = [int64]$values["MainPID"]
    if ($serverPid -le 0) { throw "wemeet-server has no running MainPID on $target" }
    $tcpLines = & ssh @sshOptions $target "ss -ltn"
    if ($LASTEXITCODE -ne 0) { throw "Unable to read TCP listeners from $target" }
    $udpLines = & ssh @sshOptions $target "ss -lun"
    if ($LASTEXITCODE -ne 0) { throw "Unable to read UDP listeners from $target" }
    $binaryPathLines = & ssh @sshOptions $target "readlink -f /proc/$serverPid/exe"
    if ($LASTEXITCODE -ne 0) { throw "Unable to resolve wemeet-server binary from PID $serverPid on $target" }
    $serverBinary = ([string]($binaryPathLines | Select-Object -First 1)).Trim()
    if ([string]::IsNullOrWhiteSpace($serverBinary)) {
        throw "Resolved an empty wemeet-server binary path from PID $serverPid on $target"
    }
    $versionLines = & ssh @sshOptions $target "/proc/$serverPid/exe --version"
    if ($LASTEXITCODE -ne 0) { throw "Unable to read wemeet-server version from $target" }
    $hashLines = & ssh @sshOptions $target "sha256sum /proc/$serverPid/exe"
    if ($LASTEXITCODE -ne 0) { throw "Unable to hash wemeet-server binary on $target" }

    $snapshot = [ordered]@{
        captured_at_utc = [DateTime]::UtcNow.ToString("o")
        host = $VmHost
        pid = $serverPid
        nrestarts = [int64]$values["NRestarts"]
        active = $values["ActiveState"]
        sub = $values["SubState"]
        tcp_listening = [bool]($tcpLines -match ":${targetTcpPort}\s")
        udp_listening = [bool]($udpLines -match ":${targetUdpPort}\s")
        binary_path = $serverBinary
        version = (($versionLines | Select-Object -First 1).ToString()).Trim()
        binary_sha256 = (($hashLines | Select-Object -First 1).ToString() -split "\s+")[0].ToLowerInvariant()
    }
    $snapshot | ConvertTo-Json | Set-Content -LiteralPath $Path -Encoding UTF8
}

function Get-ServerRtcEvents {
    param(
        [string]$SinceUtc,
        [string]$Path
    )

    $target = "$VmUser@$VmHost"
    $sshOptions = @(Get-SshOptions)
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
        "--overall-timeout-ms", ([string]([int]$scenario.timeout_seconds * 1000)),
        "--stats-dump"
    )
    return Start-Process -FilePath $clientExe -ArgumentList $arguments `
        -WorkingDirectory $clientDir -RedirectStandardOutput $stdout `
        -RedirectStandardError $stderr -PassThru
}

function Write-ProcessResourceSnapshot {
    param(
        [string]$Role,
        $Process,
        [string]$Path
    )
    if (-not $Process -or $Process.HasExited) { return }
    try {
        $Process.Refresh()
        $now = [DateTime]::UtcNow
        $cpuSeconds = [double]$Process.TotalProcessorTime.TotalSeconds
        $cpuPercent = $null
        $last = $resourceSamples[$Role]
        if ($last) {
            $wallSeconds = ($now - $last.timestamp).TotalSeconds
            if ($wallSeconds -gt 0) {
                $cpuPercent = [Math]::Max(0.0,
                    (($cpuSeconds - $last.cpu_seconds) / $wallSeconds /
                     [Environment]::ProcessorCount) * 100.0)
            }
        }
        $resourceSamples[$Role] = @{
            timestamp = $now
            cpu_seconds = $cpuSeconds
        }
        $payload = [ordered]@{
            schema_version = "rtc-resource/v1"
            test_run_id = $runId
            role = $Role
            process_id = [int64]$Process.Id
            timestamp_utc = $now.ToString("o")
            cpu_percent = $cpuPercent
            rss_bytes = [int64]$Process.WorkingSet64
            thread_count = [int]$Process.Threads.Count
            handle_count = [int]$Process.HandleCount
        }
        [System.IO.File]::AppendAllText(
            $Path, (($payload | ConvertTo-Json -Compress) + "`n"), $utf8NoBom)
    }
    catch {
        Write-Warning "Unable to sample $Role process resources: $($_.Exception.Message)"
    }
}

function Wait-TestClients {
    $deadline = [DateTime]::UtcNow.AddSeconds($TimeoutSeconds)
    $nextSample = [DateTime]::MinValue
    while ([DateTime]::UtcNow -lt $deadline) {
        if ($hostProcess.HasExited -and $guestProcess.HasExited) { return }
        if (-not [string]::IsNullOrWhiteSpace($NetworkProfile) -and
            -not $script:netemAttempted -and
            (Test-MemberReady $hostDir) -and (Test-MemberReady $guestDir)) {
            if ($null -eq $script:netemReadySinceUtc) {
                $script:netemReadySinceUtc = [DateTime]::UtcNow
                Add-NetemEvent "stabilization" "begin" @("baseline sampling for 5 seconds")
            }
            elseif (([DateTime]::UtcNow - $script:netemReadySinceUtc).TotalSeconds -ge 5) {
                Enable-Netem
            }
        }
        if ([DateTime]::UtcNow -ge $nextSample) {
            Write-ProcessResourceSnapshot "host" $hostProcess (Join-Path $hostDir "resources.jsonl")
            Write-ProcessResourceSnapshot "guest" $guestProcess (Join-Path $guestDir "resources.jsonl")
            $nextSample = [DateTime]::UtcNow.AddSeconds(1)
        }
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
    $clientConfigPath = Join-Path $clientDir "server.conf"
    if (-not (Test-Path -LiteralPath $clientConfigPath -PathType Leaf)) {
        throw "Test client server.conf not found: $clientConfigPath"
    }
    $clientConfigLines = @(Get-Content -LiteralPath $clientConfigPath |
        ForEach-Object { $_.Trim() } | Where-Object { -not [string]::IsNullOrWhiteSpace($_) })
    if ($clientConfigLines.Count -ne 3) {
        throw "Test client server.conf must contain exactly three non-empty lines: $clientConfigPath"
    }
    if (($clientConfigLines -join "`n") -ne ($profileConfigLines -join "`n")) {
        throw "Test client server.conf does not match profile '$Profile'; rebuild without -NoBuild"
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
    try { Disable-Netem }
    catch {
        $cleanupMessage = "netem cleanup failed: $($_.Exception.Message)"
        $errorLines = @($runError, $cleanupMessage) |
            Where-Object { -not [string]::IsNullOrWhiteSpace($_) }
        $runError = $errorLines -join "`n"
        $runError | Set-Content -LiteralPath (Join-Path $runDir "orchestration-error.txt") -Encoding UTF8
        Write-Warning $cleanupMessage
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
$assertExit = $LASTEXITCODE
& $python (Join-Path $PSScriptRoot "report\build_report.py") --run-dir $runDir
$reportExit = $LASTEXITCODE
& (Join-Path $PSScriptRoot "report\write_manifest.ps1") `
    -RunDir $runDir -Scenario $scenarioName -Mode $Mode -Profile $Profile `
    -Configuration $Configuration -TargetHost $targetServerIp `
    -NetworkProfile $(if ([string]::IsNullOrWhiteSpace($NetworkProfile)) { "baseline" } else { $NetworkProfile }) `
    -TcpPort $targetTcpPort -UdpPort $targetUdpPort `
    -TimeoutSeconds $TimeoutSeconds -HostExit $hostExit -GuestExit $guestExit `
    -AssertExit $assertExit -ReportExit $reportExit
if ($assertExit -ne 0) { exit $assertExit }
exit $reportExit
