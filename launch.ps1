param(
    [ValidateSet("Debug", "Release")]
    [string]$Configuration = "Release",
    [ValidateSet("dev", "staging", "prod")]
    [string]$Profile = "dev",
    [switch]$Build,
    [switch]$StatsDump,
    [switch]$Wait
)

$ErrorActionPreference = "Stop"
$repoRoot = $PSScriptRoot
if ($Build) {
    & (Join-Path $repoRoot "scripts\build-client.ps1") -Configuration $Configuration -Profile $Profile
}

$outputDir = Join-Path $repoRoot $Configuration.ToLowerInvariant()
$exe = Join-Path $outputDir "WeMeetClient.exe"
if (-not (Test-Path -LiteralPath $exe -PathType Leaf)) {
    throw "Client executable not found. Run scripts/build-client.ps1 first: $exe"
}

$profilePath = Join-Path $repoRoot "config\$Profile\client.conf.example"
Copy-Item -LiteralPath $profilePath -Destination (Join-Path $outputDir "server.conf") -Force
$qtRoot = if ($env:WEMEET_QT_ROOT) { $env:WEMEET_QT_ROOT } else { "D:\SDKs\Qt\5.15.2\mingw81_32" }
$mingwRoot = if ($env:WEMEET_MINGW_ROOT) { $env:WEMEET_MINGW_ROOT } else { "D:\SDKs\Qt\Tools\mingw810_32" }
$env:Path = "$(Join-Path $qtRoot 'bin');$(Join-Path $mingwRoot 'bin');$outputDir;$env:Path"
$startParams = @{
    FilePath = $exe
    WorkingDirectory = $outputDir
    PassThru = $true
}
if ($StatsDump) {
    $startParams.ArgumentList = @("--stats-dump")
}
$process = Start-Process @startParams
if ($Wait) {
    $process.WaitForExit()
    exit $process.ExitCode
}
