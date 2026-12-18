param(
    [Parameter(Mandatory = $true)]
    [string]$ScenarioPath,
    [ValidateSet("dev", "staging")]
    [string]$Profile = "dev",
    [string]$VmHost = "",
    [string]$VmUser = "",
    [string]$SshKeyPath = "",
    [string]$RemoteServerDir = "",
    [string]$RunId = ""
)

$ErrorActionPreference = "Stop"
$repoRoot = Split-Path -Parent $PSScriptRoot
$scenarioFullPath = (Resolve-Path -LiteralPath $ScenarioPath).Path
$scenario = Get-Content -LiteralPath $scenarioFullPath -Raw | ConvertFrom-Json
$userCount = [int]$scenario.users
if ($userCount -lt 2 -or $userCount -gt 11) {
    throw "scenario users must be in [2, 11]"
}

$profileConfig = Join-Path $repoRoot "config\$Profile\client.conf.example"
$configLines = @(Get-Content -LiteralPath $profileConfig | ForEach-Object { $_.Trim() })
if ($configLines.Count -ne 3 -or $configLines | Where-Object { [string]::IsNullOrWhiteSpace($_) }) {
    throw "client profile must contain exactly IP, TCP port and UDP port"
}
$serverIp = $configLines[0]
$tcpPort = [int]$configLines[1]
$udpPort = [int]$configLines[2]

if ([string]::IsNullOrWhiteSpace($VmHost)) {
    $VmHost = if ($Profile -eq "staging") { "122.152.221.93" } else { "192.168.0.103" }
}
if ([string]::IsNullOrWhiteSpace($VmUser)) {
    $VmUser = if ($Profile -eq "staging") { "ubuntu" } else { "hbk" }
}
if ([string]::IsNullOrWhiteSpace($RemoteServerDir)) {
    $RemoteServerDir = if ($Profile -eq "staging") {
        "/home/ubuntu/wemeet-src/dist/server-release"
    } else {
        "/home/hbk/Desktop/QtSave/WeMeetServer"
    }
}
if ($VmHost -notmatch '^[A-Za-z0-9.:-]+$' -or
    $VmUser -notmatch '^[A-Za-z0-9._-]+$' -or
    $RemoteServerDir -notmatch '^/[A-Za-z0-9._/-]+$') {
    throw "VM host, user or remote server directory contains unsupported characters"
}
if (-not [string]::IsNullOrWhiteSpace($SshKeyPath)) {
    $SshKeyPath = (Resolve-Path -LiteralPath $SshKeyPath).Path
}

if ([string]::IsNullOrWhiteSpace($RunId)) {
    $RunId = Get-Date -Format "yyyyMMdd-HHmmss"
    $RunId += "-" + ([Guid]::NewGuid().ToString("N").Substring(0, 8))
}
if ($RunId -notmatch '^[A-Za-z0-9._-]{1,80}$') {
    throw "RunId must contain only letters, digits, dot, underscore or dash"
}

$artifactRoot = Join-Path $PSScriptRoot "artifacts\headless"
$runDir = Join-Path $artifactRoot $RunId
$sshOptions = @("-o", "BatchMode=yes", "-o", "ConnectTimeout=10",
                "-o", "StrictHostKeyChecking=accept-new")
if (-not [string]::IsNullOrWhiteSpace($SshKeyPath)) {
    $sshOptions += @("-i", $SshKeyPath)
}
$target = "$VmUser@$VmHost"

function Invoke-Remote {
    param([Parameter(Mandatory = $true)][string]$Command)
    $output = @(& ssh @sshOptions $target $Command)
    if ($LASTEXITCODE -ne 0) {
        throw "remote command failed with exit code $LASTEXITCODE"
    }
    return $output
}

function Get-ServerSnapshot {
    return Invoke-Remote -Command (
        "pid=`$(systemctl show wemeet-server -p MainPID --value); " +
        "systemctl show wemeet-server -p ActiveState -p SubState -p MainPID -p NRestarts; " +
        "if [ -n `"`$pid`" ] && [ `"`$pid`" != 0 ]; then " +
        "readlink -f /proc/`$pid/exe; sha256sum /proc/`$pid/exe; fi; " +
        "ss -Htnlp '( sport = :8080 )'; ss -Huanp '( sport = :8081 )'"
    )
}

function Get-ServerRtcEvents {
    param(
        [Parameter(Mandatory = $true)][string]$SinceUtc,
        [Parameter(Mandatory = $true)][string]$Path
    )
    $journalLines = @(Invoke-Remote -Command (
        "journalctl -u wemeet-server --since '$SinceUtc' --output cat --no-pager"))
    $jsonLines = [System.Collections.Generic.List[string]]::new()
    foreach ($line in $journalLines) {
        if ($line -notmatch '^\[rtc-event\]\s+(\{.*\})$') { continue }
        try {
            $event = $Matches[1] | ConvertFrom-Json
            $event.test_run_id = $RunId
            $event | Add-Member -NotePropertyName run_id -NotePropertyValue $RunId -Force
            $event | Add-Member -NotePropertyName event -NotePropertyValue $event.event_name -Force
            $event | Add-Member -NotePropertyName scenario -NotePropertyValue $scenario.name -Force
            $event | Add-Member -NotePropertyName orchestration_enriched -NotePropertyValue $true -Force
            $jsonLines.Add(($event | ConvertTo-Json -Compress -Depth 8))
        }
        catch {
            Write-Warning "Ignoring malformed server RTC event: $($_.Exception.Message)"
        }
    }
    $utf8NoBom = [System.Text.UTF8Encoding]::new($false)
    [System.IO.File]::WriteAllLines($Path, $jsonLines, $utf8NoBom)
}

function Invoke-RemoteMysql {
    param([Parameter(Mandatory = $true)][string]$Sql)
    $remoteCommand = (
        "cd '$RemoteServerDir' && set -a && . ./server.env && set +a && " +
        "MYSQL_PWD=`"`$WEMEET_DB_PWD`" mysql --protocol=socket " +
        "-u`"`$WEMEET_DB_USER`" `"`$WEMEET_DB_NAME`" -N -e `"$Sql`""
    )
    return Invoke-Remote -Command $remoteCommand
}

$accounts = @()
$accountNumbers = [System.Collections.Generic.HashSet[string]]::new()
while ($accounts.Count -lt $userCount) {
    $suffix = [System.Security.Cryptography.RandomNumberGenerator]::GetInt32(0, 1000000000)
    $account = "19{0:D9}" -f $suffix
    if (-not $accountNumbers.Add($account)) { continue }
    $accounts += [ordered]@{
        account = $account
        password = "R!" + [Guid]::NewGuid().ToString("N").Substring(0, 10)
    }
}
$accountSql = "(" + (($accounts | ForEach-Object { "'" + $_.account + "'" }) -join ",") + ")"
$accountsJson = $accounts | ConvertTo-Json -Compress

# Never let an astronomically unlikely random telephone collision turn the
# cleanup path into deletion of a pre-existing user. This read-only ownership
# preflight runs before registration and before entering the cleanup finally.
$preexistingLines = @(Invoke-RemoteMysql -Sql (
    "SELECT COUNT(*) FROM t_user WHERE tel IN $accountSql;"))
if ($preexistingLines.Count -ne 1 -or $preexistingLines[0] -notmatch '^\d+$') {
    throw "unable to verify isolated account ownership precondition"
}
if ([int]$preexistingLines[0] -ne 0) {
    throw "generated isolated account already exists; refusing to register or clean it"
}

$environmentNames = @("WEMEET_HEADLESS_ACCOUNTS_JSON", "WEMEET_SRV",
                      "WEMEET_TCP_PORT", "WEMEET_UDP_PORT")
$previousEnvironment = @{}
foreach ($name in $environmentNames) {
    $previousEnvironment[$name] = [Environment]::GetEnvironmentVariable($name, "Process")
}

$serverBefore = @()
$runnerExit = 1
$cleanupFailed = $false
$serverEventSinceUtc = [DateTime]::UtcNow.AddSeconds(-2).ToString("yyyy-MM-dd HH:mm:ss 'UTC'")
try {
    $serverBefore = @(Get-ServerSnapshot)
    $env:WEMEET_HEADLESS_ACCOUNTS_JSON = $accountsJson
    $env:WEMEET_SRV = $serverIp
    $env:WEMEET_TCP_PORT = [string]$tcpPort
    $env:WEMEET_UDP_PORT = [string]$udpPort

    & python (Join-Path $PSScriptRoot "prepare_test_accounts.py")
    if ($LASTEXITCODE -ne 0) { throw "isolated account registration failed" }

    & python (Join-Path $PSScriptRoot "headless-client\runner.py") `
        --scenario $scenarioFullPath --artifact-root $artifactRoot `
        --server-ip $serverIp --tcp-port $tcpPort --udp-port $udpPort `
        --run-id $RunId --server-evidence-orchestrated
    $runnerExit = $LASTEXITCODE
}
finally {
    if (-not (Test-Path -LiteralPath $runDir -PathType Container)) {
        New-Item -ItemType Directory -Path $runDir -Force | Out-Null
    }
    if ($serverBefore.Count -gt 0) {
        $serverBefore | Set-Content -LiteralPath (Join-Path $runDir "server-before.txt") -Encoding UTF8
    }
    $serverArtifactDir = Join-Path $runDir "server"
    New-Item -ItemType Directory -Path $serverArtifactDir -Force | Out-Null
    try {
        Get-ServerRtcEvents -SinceUtc $serverEventSinceUtc `
            -Path (Join-Path $serverArtifactDir "events.jsonl")
    }
    catch {
        $_ | Out-String | Set-Content -LiteralPath `
            (Join-Path $serverArtifactDir "events-error.txt") -Encoding UTF8
    }
    try {
        # Resolve immutable numeric IDs before deleting users. The deployment
        # account intentionally lacks CREATE TEMPORARY TABLES, and verifying by
        # telephone after deleting t_user would make orphan meetings invisible.
        $userIdLines = @(Invoke-RemoteMysql -Sql (
            "SELECT id FROM t_user WHERE tel IN $accountSql ORDER BY id;"))
        if ($userIdLines | Where-Object { $_ -notmatch '^\d+$' }) {
            throw "database returned a non-numeric isolated user ID"
        }
        $userIds = @($userIdLines | ForEach-Object { [int]$_ } | Sort-Object -Unique)
        if ($userIds.Count -gt $userCount) {
            throw "isolated account lookup returned more users than the scenario created"
        }
        if ($userIds.Count -eq 0) {
            $cleanupOutput = @("users=0", "meetings=0", "members=0")
        }
        else {
            $userIdSql = "(" + ($userIds -join ",") + ")"
            $meetingIdLines = @(Invoke-RemoteMysql -Sql (
                "SELECT id FROM t_meeting WHERE creator_id IN $userIdSql ORDER BY id;"))
            if ($meetingIdLines | Where-Object { $_ -notmatch '^\d+$' }) {
                throw "database returned a non-numeric isolated meeting ID"
            }
            $meetingIds = @($meetingIdLines | ForEach-Object { [int]$_ } | Sort-Object -Unique)
            $meetingIdSql = if ($meetingIds.Count -gt 0) {
                "(" + ($meetingIds -join ",") + ")"
            } else { "(NULL)" }
            $cleanupSql = (
                "START TRANSACTION; " +
                "DELETE FROM t_meeting_member WHERE user_id IN $userIdSql " +
                "OR meeting_id IN $meetingIdSql; " +
                "DELETE FROM t_meeting WHERE id IN $meetingIdSql; " +
                "DELETE FROM t_user WHERE id IN $userIdSql; COMMIT; " +
                "SELECT CONCAT('users=',COUNT(*)) FROM t_user WHERE id IN $userIdSql; " +
                "SELECT CONCAT('meetings=',COUNT(*)) FROM t_meeting WHERE id IN $meetingIdSql; " +
                "SELECT CONCAT('members=',COUNT(*)) FROM t_meeting_member " +
                "WHERE user_id IN $userIdSql OR meeting_id IN $meetingIdSql;"
            )
            $cleanupOutput = @(Invoke-RemoteMysql -Sql $cleanupSql)
        }
        $cleanupOutput | Set-Content -LiteralPath (Join-Path $runDir "cleanup.txt") -Encoding UTF8
        if (($cleanupOutput -join "`n") -notmatch 'users=0' -or
            ($cleanupOutput -join "`n") -notmatch 'meetings=0' -or
            ($cleanupOutput -join "`n") -notmatch 'members=0') {
            throw "isolated account cleanup did not reach zero"
        }
    }
    catch {
        $cleanupFailed = $true
        $_ | Out-String | Set-Content -LiteralPath (Join-Path $runDir "cleanup-error.txt") -Encoding UTF8
    }
    try {
        Get-ServerSnapshot |
            Set-Content -LiteralPath (Join-Path $runDir "server-after.txt") -Encoding UTF8
    }
    catch {
        $_ | Out-String | Set-Content -LiteralPath (Join-Path $runDir "server-after-error.txt") -Encoding UTF8
        $cleanupFailed = $true
    }
    foreach ($name in $environmentNames) {
        [Environment]::SetEnvironmentVariable($name, $previousEnvironment[$name], "Process")
    }
}

if ([bool]$scenario.require_server_forward_evidence) {
    & python (Join-Path $PSScriptRoot "analyzer\server_forward.py") $runDir --merge-summary
    if ($LASTEXITCODE -ne 0) { $runnerExit = 1 }
}

Write-Host "HEADLESS_RUN_ID=$RunId"
Write-Host "HEADLESS_ARTIFACT=$runDir"
if ($cleanupFailed) { exit 1 }
exit $runnerExit
