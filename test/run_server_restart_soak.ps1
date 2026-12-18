param(
    [ValidateRange(1, 1000)][int]$Cycles = 20,
    [string]$VmHost = "122.152.221.93",
    [string]$VmUser = "ubuntu",
    [string]$SshKeyPath = "",
    [ValidateRange(1, 65535)][int]$TcpPort = 8080,
    [ValidateRange(1, 65535)][int]$UdpPort = 8081,
    [ValidateRange(0, 60)][double]$IntervalSeconds = 3
)

$ErrorActionPreference = "Stop"
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$runId = "{0}-{1}" -f (Get-Date -Format "yyyyMMdd-HHmmss"), ([guid]::NewGuid().ToString("N").Substring(0, 8))
$runDir = Join-Path $PSScriptRoot "artifacts\server-restart\$runId"
New-Item -ItemType Directory -Path $runDir -Force | Out-Null
$remoteDir = "/tmp/wemeet-server-restart-$runId"
$target = "$VmUser@$VmHost"
$sshOptions = @("-o", "BatchMode=yes", "-o", "ConnectTimeout=8")
if (-not [string]::IsNullOrWhiteSpace($SshKeyPath)) {
    $sshOptions += @("-i", (Resolve-Path -LiteralPath $SshKeyPath).Path)
}

function Get-Percentile {
    param([double[]]$Values, [double]$Percent)
    if (-not $Values -or $Values.Count -eq 0) { return $null }
    $ordered = @($Values | Sort-Object)
    $rank = [Math]::Max(1, [Math]::Ceiling($Percent * $ordered.Count))
    return $ordered[$rank - 1]
}

function Test-TcpEndpoint {
    $client = [System.Net.Sockets.TcpClient]::new()
    try {
        $task = $client.ConnectAsync($VmHost, $TcpPort)
        return $task.Wait(3000) -and $client.Connected
    }
    catch { return $false }
    finally { $client.Dispose() }
}

function Send-UdpProbe {
    $client = [System.Net.Sockets.UdpClient]::new()
    try {
        $packet = [byte[]](0x80, 0xe0, 0, 1, 0, 0, 0, 1, 0x52, 0x54, 0x43, 0x39)
        return $client.Send($packet, $packet.Length, $VmHost, $UdpPort) -eq $packet.Length
    }
    catch { return $false }
    finally { $client.Dispose() }
}

$rows = [System.Collections.Generic.List[object]]::new()
$remoteScript = "$remoteDir/restart_cycle.sh"
$cleanupError = $null
try {
    & ssh @sshOptions $target "mkdir -p '$remoteDir'"
    if ($LASTEXITCODE -ne 0) { throw "Unable to create remote restart test directory" }
    & scp @sshOptions (Join-Path $PSScriptRoot "server-restart\restart_cycle.sh") "${target}:${remoteScript}"
    if ($LASTEXITCODE -ne 0) { throw "Unable to upload restart cycle script" }
    for ($cycle = 1; $cycle -le $Cycles; $cycle++) {
        $rawOutput = @(& ssh @sshOptions $target "bash '$remoteScript' '$TcpPort' '$UdpPort'" 2>&1)
        $output = @($rawOutput | ForEach-Object { $_.ToString() })
        $remoteExit = $LASTEXITCODE
        $line = $output | Where-Object { $_ -match '^RECOVERY ' } | Select-Object -Last 1
        $serviceMainPid = $null
        $nrestarts = $null
        $durationMs = $null
        if ($line -and $line -match 'main_pid=(\d+) nrestarts=(\d+) duration_ms=(\d+)') {
            $serviceMainPid = [int64]$Matches[1]
            $nrestarts = [int64]$Matches[2]
            $durationMs = [double]$Matches[3]
        }
        $tcpOk = $false
        $udpOk = $false
        if ($remoteExit -eq 0 -and $serviceMainPid -gt 0) {
            $tcpOk = Test-TcpEndpoint
            $udpOk = Send-UdpProbe
        }
        $pass = $remoteExit -eq 0 -and $serviceMainPid -gt 0 -and $tcpOk -and $udpOk
        $rows.Add([pscustomobject][ordered]@{
            cycle = $cycle
            result = if ($pass) { "PASS" } else { "FAIL" }
            recovery_ms = $durationMs
            main_pid = $serviceMainPid
            nrestarts = $nrestarts
            tcp_connect = $tcpOk
            udp_probe_sent = $udpOk
            output = @($output)
        })
        if (-not $pass) { break }
        if ($cycle -lt $Cycles -and $IntervalSeconds -gt 0) {
            Start-Sleep -Milliseconds ([int]($IntervalSeconds * 1000))
        }
    }
}
finally {
    $cleanupOutput = @(& ssh @sshOptions $target "rm -rf -- '$remoteDir'" 2>&1)
    if ($LASTEXITCODE -ne 0) {
        $cleanupError = "remote helper cleanup failed: " + ($cleanupOutput -join " ")
    }
}

$durations = @($rows | Where-Object { $null -ne $_.recovery_ms } | ForEach-Object { [double]$_.recovery_ms })
$allPass = (-not $cleanupError -and $rows.Count -eq $Cycles -and
            @($rows | Where-Object { $_.result -ne "PASS" }).Count -eq 0)
$summary = [ordered]@{
    schema_version = "wemeet-server-restart-soak/v1"
    test_run_id = $runId
    result = if ($allPass) { "PASS" } else { "FAIL" }
    target = $VmHost
    cycles_expected = $Cycles
    cycles_completed = $rows.Count
    interval_seconds = $IntervalSeconds
    cleanup_error = $cleanupError
    transport = [ordered]@{ signaling = "TCP"; media_probe = "RTP/UDP" }
    recovery_ms = [ordered]@{
        p50 = Get-Percentile $durations 0.50
        p95 = Get-Percentile $durations 0.95
        p99 = Get-Percentile $durations 0.99
        max = if ($durations.Count) { ($durations | Measure-Object -Maximum).Maximum } else { $null }
    }
    cycles = @($rows)
    scope = "systemd process/listener recovery; in-room client media recovery not evaluated"
}
$summary | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $runDir "summary.json") -Encoding UTF8
$rows | Select-Object cycle,result,recovery_ms,main_pid,nrestarts,tcp_connect,udp_probe_sent |
    Export-Csv -LiteralPath (Join-Path $runDir "metrics.csv") -NoTypeInformation -Encoding UTF8
$escaped = [System.Net.WebUtility]::HtmlEncode(($summary | ConvertTo-Json -Depth 8))
"<!doctype html><meta charset='utf-8'><title>WeMeet server restart soak</title><h1>$($summary.result)</h1><pre>$escaped</pre>" |
    Set-Content -LiteralPath (Join-Path $runDir "report.html") -Encoding UTF8
Write-Output "SERVER_RESTART_SOAK=$($summary.result)"
Write-Output (Join-Path $runDir "report.html")
exit $(if ($allPass) { 0 } else { 1 })
