param(
    [ValidateSet("Debug", "Release")]
    [string]$Configuration = "Release",
    [ValidateSet("dev", "staging")]
    [string]$Profile = "dev",
    [ValidateSet("Hardware", "Synthetic")]
    [string]$Mode = "Synthetic",
    [Parameter(Mandatory = $true)]
    [string]$ScenarioName,
    [string]$VmHost = "",
    [string]$VmUser = "",
    [string]$SshKeyPath = "",
    [string]$RemoteServerDir = "",
    [ValidateSet("", "baseline", "mild", "medium", "severe", "recovery")]
    [string]$NetworkProfile = "",
    [ValidateSet("ingress", "egress", "both")]
    [string]$NetworkDirection = "egress",
    [switch]$NoBuild,
    [int]$TimeoutSeconds = 0
)

$ErrorActionPreference = "Stop"
$repoRoot = Split-Path -Parent $PSScriptRoot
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
foreach ($role in @("HOST", "GUEST")) {
    do {
        $suffix = [System.Security.Cryptography.RandomNumberGenerator]::GetInt32(0, 1000000000)
        $account = "19{0:D9}" -f $suffix
    } while (-not $accountNumbers.Add($account))
    $accounts += [ordered]@{
        role = $role
        account = $account
        password = "R!" + [Guid]::NewGuid().ToString("N").Substring(0, 10)
    }
}
$accountSql = "(" + (($accounts | ForEach-Object { "'" + $_.account + "'" }) -join ",") + ")"
$preexistingLines = @(Invoke-RemoteMysql -Sql (
    "SELECT COUNT(*) FROM t_user WHERE tel IN $accountSql;"))
if ($preexistingLines.Count -ne 1 -or $preexistingLines[0] -notmatch '^\d+$' -or
    [int]$preexistingLines[0] -ne 0) {
    throw "unable to establish isolated account ownership precondition"
}

$environmentNames = @(
    "WEMEET_TEST_ACCOUNT_HOST", "WEMEET_TEST_PASSWORD_HOST",
    "WEMEET_TEST_ACCOUNT_GUEST", "WEMEET_TEST_PASSWORD_GUEST",
    "WEMEET_SRV", "WEMEET_TCP_PORT", "WEMEET_UDP_PORT"
)
$previousEnvironment = @{}
foreach ($name in $environmentNames) {
    $previousEnvironment[$name] = [Environment]::GetEnvironmentVariable($name, "Process")
}

$mediaExit = 1
$cleanupFailed = $false
$runStartedUtc = [DateTime]::UtcNow
try {
    $env:WEMEET_TEST_ACCOUNT_HOST = $accounts[0].account
    $env:WEMEET_TEST_PASSWORD_HOST = $accounts[0].password
    $env:WEMEET_TEST_ACCOUNT_GUEST = $accounts[1].account
    $env:WEMEET_TEST_PASSWORD_GUEST = $accounts[1].password
    $env:WEMEET_SRV = $serverIp
    $env:WEMEET_TCP_PORT = [string]$tcpPort
    $env:WEMEET_UDP_PORT = [string]$udpPort

    & python (Join-Path $PSScriptRoot "prepare_test_accounts.py")
    if ($LASTEXITCODE -ne 0) { throw "isolated account registration failed" }

    $mediaParameters = @{
        Configuration = $Configuration
        Profile = $Profile
        Mode = $Mode
        ScenarioName = $ScenarioName
        VmHost = $VmHost
        VmUser = $VmUser
        NetworkDirection = $NetworkDirection
    }
    if (-not [string]::IsNullOrWhiteSpace($SshKeyPath)) {
        $mediaParameters.SshKeyPath = $SshKeyPath
    }
    if (-not [string]::IsNullOrWhiteSpace($NetworkProfile)) {
        $mediaParameters.NetworkProfile = $NetworkProfile
    }
    if ($NoBuild) { $mediaParameters.NoBuild = $true }
    if ($TimeoutSeconds -gt 0) { $mediaParameters.TimeoutSeconds = $TimeoutSeconds }

    & (Join-Path $PSScriptRoot "run_media_smoke.ps1") @mediaParameters
    $mediaExit = $LASTEXITCODE
}
finally {
    $artifactRoot = Join-Path $PSScriptRoot "artifacts\media-smoke"
    $runDir = Get-ChildItem -LiteralPath $artifactRoot -Directory -ErrorAction SilentlyContinue |
        Where-Object { $_.CreationTimeUtc -ge $runStartedUtc.AddSeconds(-2) } |
        Sort-Object CreationTimeUtc -Descending | Select-Object -First 1
    try {
        $userIdLines = @(Invoke-RemoteMysql -Sql (
            "SELECT id FROM t_user WHERE tel IN $accountSql ORDER BY id;"))
        if ($userIdLines | Where-Object { $_ -notmatch '^\d+$' }) {
            throw "database returned a non-numeric isolated user ID"
        }
        $userIds = @($userIdLines | ForEach-Object { [int]$_ } | Sort-Object -Unique)
        if ($userIds.Count -gt 2) { throw "isolated account lookup returned too many users" }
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
                "DELETE FROM t_meeting_member WHERE user_id IN $userIdSql OR meeting_id IN $meetingIdSql; " +
                "DELETE FROM t_meeting WHERE id IN $meetingIdSql; " +
                "DELETE FROM t_user WHERE id IN $userIdSql; COMMIT; " +
                "SELECT CONCAT('users=',COUNT(*)) FROM t_user WHERE id IN $userIdSql; " +
                "SELECT CONCAT('meetings=',COUNT(*)) FROM t_meeting WHERE id IN $meetingIdSql; " +
                "SELECT CONCAT('members=',COUNT(*)) FROM t_meeting_member " +
                "WHERE user_id IN $userIdSql OR meeting_id IN $meetingIdSql;"
            )
            $cleanupOutput = @(Invoke-RemoteMysql -Sql $cleanupSql)
        }
        if ($runDir) {
            $cleanupOutput | Set-Content -LiteralPath (Join-Path $runDir.FullName "cleanup.txt") -Encoding UTF8
        }
        if (($cleanupOutput -join "`n") -notmatch 'users=0' -or
            ($cleanupOutput -join "`n") -notmatch 'meetings=0' -or
            ($cleanupOutput -join "`n") -notmatch 'members=0') {
            throw "isolated account cleanup did not reach zero"
        }
    }
    catch {
        $cleanupFailed = $true
        if ($runDir) {
            $_ | Out-String | Set-Content -LiteralPath (Join-Path $runDir.FullName "cleanup-error.txt") -Encoding UTF8
        }
    }
    foreach ($name in $environmentNames) {
        [Environment]::SetEnvironmentVariable($name, $previousEnvironment[$name], "Process")
    }
}

if ($cleanupFailed) { exit 1 }
exit $mediaExit
