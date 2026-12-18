param(
    [Parameter(Mandatory = $true)][string]$RunDir,
    [Parameter(Mandatory = $true)][string]$Scenario,
    [Parameter(Mandatory = $true)][string]$Mode,
    [Parameter(Mandatory = $true)][string]$Profile,
    [Parameter(Mandatory = $true)][string]$Configuration,
    [Parameter(Mandatory = $true)][string]$TargetHost,
    [string]$NetworkProfile = "baseline",
    [Parameter(Mandatory = $true)][int]$TcpPort,
    [Parameter(Mandatory = $true)][int]$UdpPort,
    [Parameter(Mandatory = $true)][int]$TimeoutSeconds,
    [Parameter(Mandatory = $true)][int]$HostExit,
    [Parameter(Mandatory = $true)][int]$GuestExit,
    [Parameter(Mandatory = $true)][int]$AssertExit,
    [Parameter(Mandatory = $true)][int]$ReportExit
)

$ErrorActionPreference = "Stop"
$RunDir = (Resolve-Path -LiteralPath $RunDir).Path
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$utf8NoBom = [System.Text.UTF8Encoding]::new($false)

$eventTimes = foreach ($role in @("host", "guest")) {
    $path = Join-Path $RunDir "$role\events.jsonl"
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) { continue }
    Get-Content -LiteralPath $path | ForEach-Object {
        try {
            $event = $_ | ConvertFrom-Json
            # Windows PowerShell's ConvertFrom-Json eagerly converts ISO-8601
            # strings to a local DateTime and can then apply the UTC offset a
            # second time.  The numeric wall clock is unambiguous.
            if ($null -ne $event.wall_timestamp_ms) {
                [DateTimeOffset]::FromUnixTimeMilliseconds([int64]$event.wall_timestamp_ms)
            }
            elseif ($event.timestamp_utc) {
                [DateTimeOffset]::Parse($event.timestamp_utc.ToString())
            }
        }
        catch { }
    }
}
$startedAt = if ($eventTimes) {
    ($eventTimes | Sort-Object | Select-Object -First 1).UtcDateTime.ToString("o")
} else {
    $null
}
$endedAt = if ($eventTimes) {
    ($eventTimes | Sort-Object | Select-Object -Last 1).UtcDateTime.ToString("o")
} else {
    [DateTime]::UtcNow.ToString("o")
}

$config = [ordered]@{
    schema_version = "rtc-run-config/v1"
    test_run_id = Split-Path -Leaf $RunDir
    scenario = $Scenario
    mode = $Mode.ToLowerInvariant()
    profile = $Profile
    configuration = $Configuration
    target_host = $TargetHost
    tcp_port = $TcpPort
    udp_port = $UdpPort
    transport = [ordered]@{ signaling = "TCP"; media = "RTP/RTCP over UDP" }
    topology = "two Windows client processes to one SFU"
    network_profile = $NetworkProfile
    timeout_seconds = $TimeoutSeconds
}
[System.IO.File]::WriteAllText(
    (Join-Path $RunDir "config.json"),
    (($config | ConvertTo-Json -Depth 6) + "`n"),
    $utf8NoBom)

$commit = (& git -C $repoRoot rev-parse --short=12 HEAD).Trim()
$dirty = [bool](& git -C $repoRoot status --porcelain)
$clientExe = Join-Path $repoRoot ("dist\client-test-{0}\WeMeetClient.exe" -f $Configuration.ToLowerInvariant())
$clientVersion = $null
$clientSha256 = $null
$clientSizeBytes = $null
if (Test-Path -LiteralPath $clientExe -PathType Leaf) {
    try { $clientVersion = (& $clientExe --version 2>&1 | Select-Object -First 1).ToString() }
    catch { $clientVersion = $null }
    $clientSha256 = (Get-FileHash -LiteralPath $clientExe -Algorithm SHA256).Hash.ToLowerInvariant()
    $clientSizeBytes = (Get-Item -LiteralPath $clientExe).Length
}
$serverBefore = $null
$serverBeforePath = Join-Path $RunDir "server-before.json"
if (Test-Path -LiteralPath $serverBeforePath -PathType Leaf) {
    $serverBefore = Get-Content -LiteralPath $serverBeforePath -Raw | ConvertFrom-Json
}

$files = Get-ChildItem -LiteralPath $RunDir -Recurse -File |
    Where-Object { $_.Name -ne "manifest.json" } |
    Sort-Object FullName |
    ForEach-Object {
        [ordered]@{
            path = $_.FullName.Substring($RunDir.Length + 1).Replace("\", "/")
            size_bytes = [int64]$_.Length
            sha256 = (Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
        }
    }

$manifest = [ordered]@{
    schema_version = "rtc-run-manifest/v1"
    test_run_id = Split-Path -Leaf $RunDir
    git_commit = $commit
    git_dirty = $dirty
    client_version = $clientVersion
    client_executable = [ordered]@{
        path = $clientExe
        size_bytes = $clientSizeBytes
        sha256 = $clientSha256
    }
    server_executable = if ($serverBefore) {
        [ordered]@{
            version = $serverBefore.version
            sha256 = $serverBefore.binary_sha256
            pid_at_start = $serverBefore.pid
        }
    } else { $null }
    protocol_version = 1
    configuration = $Configuration
    profile = $Profile
    scenario = $Scenario
    mode = $Mode.ToLowerInvariant()
    topology = $config.topology
    network_profile = $config.network_profile
    started_at_utc = $startedAt
    ended_at_utc = $endedAt
    exit_codes = [ordered]@{
        host = $HostExit
        guest = $GuestExit
        media_assertion = $AssertExit
        rtc_report = $ReportExit
    }
    files = @($files)
}
[System.IO.File]::WriteAllText(
    (Join-Path $RunDir "manifest.json"),
    (($manifest | ConvertTo-Json -Depth 8) + "`n"),
    $utf8NoBom)

Write-Output (Join-Path $RunDir "manifest.json")
