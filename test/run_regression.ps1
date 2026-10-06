param(
    [ValidateSet("Fast", "Media", "Full")]
    [string]$Tier = "Fast",
    [ValidateSet("Hardware", "Synthetic")]
    [string]$Mode = "Hardware",
    [ValidateSet("Debug", "Release")]
    [string]$Configuration = "Release",
    [ValidateSet("dev", "staging", "prod")]
    [string]$Profile = "dev",
    [string]$VmHost = "192.168.0.103",
    [string]$VmUser = "hbk",
    [string]$SshKeyPath = "",
    [switch]$NoBuild
)

$ErrorActionPreference = "Stop"
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$runId = "{0}-{1}" -f (Get-Date -Format "yyyyMMdd-HHmmss"), ([guid]::NewGuid().ToString("N").Substring(0, 8))
$summaryDir = Join-Path $repoRoot "test\artifacts\regression\$runId"
New-Item -ItemType Directory -Force -Path $summaryDir | Out-Null
$results = [System.Collections.Generic.List[object]]::new()

function Add-Result {
    param([string]$Name, [string]$Status, [string]$Details)
    $results.Add([pscustomobject]@{ name = $Name; status = $Status; details = $Details })
    Write-Host ("[{0}] {1}: {2}" -f $Status, $Name, $Details)
}

function Invoke-NativeCheck {
    param([string]$Name, [scriptblock]$Action)
    try {
        & $Action
        $code = $LASTEXITCODE
        if ($null -eq $code) { $code = 0 }
        Add-Result $Name $(if ($code -eq 0) { "PASS" } elseif ($code -eq 2) { "SKIP" } else { "FAIL" }) "exit=$code"
    }
    catch {
        Add-Result $Name "FAIL" $_.Exception.Message
    }
}

function Invoke-RtpPacketerTest {
    $qtRoot = if ($env:WEMEET_QT_ROOT) { $env:WEMEET_QT_ROOT } else { "D:\SDKs\Qt\5.15.2\mingw81_32" }
    $mingwRoot = if ($env:WEMEET_MINGW_ROOT) { $env:WEMEET_MINGW_ROOT } else { "D:\SDKs\Qt\Tools\mingw810_32" }
    $qmake = Join-Path $qtRoot "bin\qmake.exe"
    $make = Join-Path $mingwRoot "bin\mingw32-make.exe"
    foreach ($tool in @($qmake, $make)) {
        if (-not (Test-Path -LiteralPath $tool -PathType Leaf)) { throw "Required tool not found: $tool" }
    }
    $buildDir = Join-Path $repoRoot "build\rtp-packeter-test"
    New-Item -ItemType Directory -Force -Path $buildDir | Out-Null
    $oldPath = $env:Path
    $env:Path = "$(Join-Path $qtRoot 'bin');$(Join-Path $mingwRoot 'bin');$oldPath"
    Push-Location $buildDir
    try {
        & $qmake (Join-Path $repoRoot "test\rtp_packeter_test.pro") -spec win32-g++
        if ($LASTEXITCODE -ne 0) { throw "qmake failed with exit code $LASTEXITCODE" }
        & $make -j4
        if ($LASTEXITCODE -ne 0) { throw "RTP test build failed with exit code $LASTEXITCODE" }
        $exe = Get-ChildItem -Path $buildDir -Recurse -Filter rtp_packeter_test.exe | Select-Object -First 1
        if (-not $exe) { throw "rtp_packeter_test.exe not found" }
        & $exe.FullName
        if ($LASTEXITCODE -ne 0) { throw "RTP test failed with exit code $LASTEXITCODE" }
    }
    finally {
        Pop-Location
        $env:Path = $oldPath
    }
}

function Invoke-AudioDspTest {
    $qtRoot = if ($env:WEMEET_QT_ROOT) { $env:WEMEET_QT_ROOT } else { "D:\SDKs\Qt\5.15.2\mingw81_32" }
    $mingwRoot = if ($env:WEMEET_MINGW_ROOT) { $env:WEMEET_MINGW_ROOT } else { "D:\SDKs\Qt\Tools\mingw810_32" }
    $qmake = Join-Path $qtRoot "bin\qmake.exe"
    $make = Join-Path $mingwRoot "bin\mingw32-make.exe"
    foreach ($tool in @($qmake, $make)) {
        if (-not (Test-Path -LiteralPath $tool -PathType Leaf)) { throw "Required tool not found: $tool" }
    }
    $buildDir = Join-Path $repoRoot "build\audio-dsp-test"
    New-Item -ItemType Directory -Force -Path $buildDir | Out-Null
    $oldPath = $env:Path
    $env:Path = "$(Join-Path $qtRoot 'bin');$(Join-Path $mingwRoot 'bin');$(Join-Path $repoRoot 'audio\speex\bin');$oldPath"
    Push-Location $buildDir
    try {
        $qmakeOutput = & $qmake (Join-Path $repoRoot "test\audio_dsp_test.pro") -spec win32-g++ 2>&1
        $qmakeCode = $LASTEXITCODE
        $qmakeOutput | ForEach-Object { Write-Host $_ }
        if ($qmakeCode -ne 0) { throw "qmake failed with exit code $qmakeCode" }
        $makeOutput = & $make -j4 2>&1
        $makeCode = $LASTEXITCODE
        $makeOutput | ForEach-Object { Write-Host $_ }
        if ($makeCode -ne 0) { throw "AEC test build failed with exit code $makeCode" }
        $exe = Get-ChildItem -Path $buildDir -Recurse -Filter audio_dsp_test.exe | Select-Object -First 1
        if (-not $exe) { throw "audio_dsp_test.exe not found" }
        $startInfo = [System.Diagnostics.ProcessStartInfo]::new()
        $startInfo.FileName = $exe.FullName
        $startInfo.UseShellExecute = $false
        $startInfo.CreateNoWindow = $true
        $startInfo.RedirectStandardOutput = $true
        $startInfo.RedirectStandardError = $true
        $process = [System.Diagnostics.Process]::new()
        $process.StartInfo = $startInfo
        if (-not $process.Start()) { throw "Unable to start audio_dsp_test.exe" }
        $standardOutput = $process.StandardOutput.ReadToEnd()
        $standardError = $process.StandardError.ReadToEnd()
        $process.WaitForExit()
        $testCode = $process.ExitCode
        $testOutput = @($standardOutput -split "`r?`n" | Where-Object { $_ })
        $testErrors = @($standardError -split "`r?`n" | Where-Object { $_ })
        $testOutput | ForEach-Object { Write-Host $_ }
        $testErrors | ForEach-Object { Write-Warning $_ }
        if ($testCode -ne 0) { throw "AEC test failed with exit code $testCode" }
        return (@($testOutput | Where-Object {
            "$_" -match '^(AEC_ERLE_DB|DOUBLE_TALK_CORRELATION|DOUBLE_TALK_NEAR_GAIN|DOUBLE_TALK_DELAY_MS)='
        }) -join '; ')
    }
    finally {
        Pop-Location
        $env:Path = $oldPath
    }
}

function Invoke-FastTier {
    Invoke-NativeCheck "media analysis unit tests" { python -m unittest test.test_media_report test.test_media_quality test.test_assert_media_smoke test.test_acoustic_loop test.test_rtc_metrics test.test_build_report test.test_weemeet_proto }
    Invoke-NativeCheck "protocol layout tests" { python test/test_protocol_layout.py }
    try {
        Invoke-RtpPacketerTest
        Add-Result "RTP/RTCP C++ test" "PASS" "rtp_packeter_test.exe exit=0"
    }
    catch {
        Add-Result "RTP/RTCP C++ test" "FAIL" $_.Exception.Message
    }
    try {
        $aecMetrics = Invoke-AudioDspTest
        Add-Result "AEC C++ test" "PASS" "audio_dsp_test.exe exit=0; $aecMetrics"
    }
    catch {
        Add-Result "AEC C++ test" "FAIL" $_.Exception.Message
    }
    Invoke-NativeCheck "TCP business smoke" {
        $profileConfig = Join-Path $repoRoot "config\$Profile\client.conf.example"
        if (-not (Test-Path -LiteralPath $profileConfig -PathType Leaf)) {
            throw "Client profile not found: $profileConfig"
        }
        $previousConfig = $env:WEMEET_CONFIG
        try {
            # WEEMEET_SRV remains the explicit highest-priority override. Otherwise
            # pin Fast to -Profile instead of inheriting a stale release/server.conf.
            $env:WEMEET_CONFIG = $profileConfig
            python test/smoke_test.py
        }
        finally {
            if ($null -eq $previousConfig) {
                Remove-Item Env:WEMEET_CONFIG -ErrorAction SilentlyContinue
            }
            else {
                $env:WEMEET_CONFIG = $previousConfig
            }
        }
    }
    Invoke-NativeCheck "TCP connection reuse" {
        $profileConfig = Join-Path $repoRoot "config\$Profile\client.conf.example"
        $previousConfig = $env:WEMEET_CONFIG
        try {
            $env:WEMEET_CONFIG = $profileConfig
            python test/tcp_connection_reuse_test.py
        }
        finally {
            if ($null -eq $previousConfig) {
                Remove-Item Env:WEMEET_CONFIG -ErrorAction SilentlyContinue
            }
            else {
                $env:WEMEET_CONFIG = $previousConfig
            }
        }
    }
}

function Invoke-MediaTier {
    param([string]$MediaMode)
    $arguments = @{
        Configuration = $Configuration
        Profile = $Profile
        Mode = $MediaMode
        VmHost = $VmHost
        VmUser = $VmUser
    }
    if (-not [string]::IsNullOrWhiteSpace($SshKeyPath)) {
        $arguments.SshKeyPath = $SshKeyPath
    }
    if ($NoBuild) { $arguments.NoBuild = $true }
    try {
        $output = & (Join-Path $PSScriptRoot "run_media_smoke.ps1") @arguments 2>&1
        $code = $LASTEXITCODE
        $output | ForEach-Object { Write-Host $_ }
        $reportPath = $output | Where-Object { "$_" -match "report\.md$" } | Select-Object -Last 1
        $status = if ($code -eq 0) { "PASS" } elseif ($code -eq 2) { "SKIP" } else { "FAIL" }
        Add-Result "media $($MediaMode.ToLowerInvariant())" $status "exit=$code report=$reportPath"
    }
    catch {
        Add-Result "media $($MediaMode.ToLowerInvariant())" "FAIL" $_.Exception.Message
    }
}

if ($Tier -eq "Fast" -or $Tier -eq "Full") { Invoke-FastTier }
if ($Tier -eq "Media") { Invoke-MediaTier $Mode }
if ($Tier -eq "Full") {
    Invoke-MediaTier "Hardware"
    Invoke-MediaTier "Synthetic"
}

$statuses = @($results | ForEach-Object { $_.status })
$overall = if ($statuses -contains "FAIL") { "FAIL" } elseif ($statuses -contains "SKIP") { "SKIP" } else { "PASS" }
$payload = [ordered]@{
    result = $overall
    tier = $Tier
    requested_mode = $Mode
    run_id = $runId
    completed_at_utc = [DateTime]::UtcNow.ToString("o")
    checks = $results
}
$payload | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $summaryDir "summary.json") -Encoding UTF8
$markdown = @(
    "# WeMeet regression: $overall",
    "",
    "| Check | Status | Details |",
    "|---|---|---|"
)
foreach ($result in $results) {
    $safeDetails = $result.details.Replace("|", "&#124;").Replace("`r", " ").Replace("`n", " ")
    $markdown += "| $($result.name) | $($result.status) | $safeDetails |"
}
$markdown | Set-Content -LiteralPath (Join-Path $summaryDir "summary.md") -Encoding UTF8
Write-Host "REGRESSION=$overall"
Write-Host (Join-Path $summaryDir "summary.md")
exit $(if ($overall -eq "PASS") { 0 } elseif ($overall -eq "SKIP") { 2 } else { 1 })
