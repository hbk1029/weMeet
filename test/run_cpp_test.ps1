param(
    [ValidateSet('rtp_packeter_test', 'pipeline_test')]
    [string]$Name = 'pipeline_test'
)
$ErrorActionPreference = 'Stop'
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$qtRoot = if ($env:WEMEET_QT_ROOT) { $env:WEMEET_QT_ROOT } else { 'D:\SDKs\Qt\5.15.2\mingw81_32' }
$mingwRoot = if ($env:WEMEET_MINGW_ROOT) { $env:WEMEET_MINGW_ROOT } else { 'D:\SDKs\Qt\Tools\mingw810_32' }
$buildDir = Join-Path $repoRoot "build\$($Name.Replace('_','-'))"
$artifactDir = Join-Path $PSScriptRoot 'artifacts\cpp-tests'
New-Item -ItemType Directory -Force -Path $buildDir, $artifactDir | Out-Null
$buildLog = Join-Path $artifactDir "$Name-build.log"
$oldPath = $env:Path
$env:Path = "$qtRoot\bin;$mingwRoot\bin;$repoRoot\audio\speex\bin;$repoRoot\SDL2-2.0.10\lib\x86;$repoRoot\release;$oldPath"
Push-Location $buildDir
try {
    # Regenerate MOC after every header change, including incremental test runs.
    & "$qtRoot\bin\qmake.exe" "$PSScriptRoot\$Name.pro" -spec win32-g++ 'CONFIG+=release' 'CONFIG-=debug' *> $buildLog
    if ($LASTEXITCODE -ne 0) { throw "qmake failed: $buildLog" }
    & "$mingwRoot\bin\mingw32-make.exe" -f Makefile.Release -j4 *>> $buildLog
    if ($LASTEXITCODE -ne 0) {
        Get-Content $buildLog -Tail 30
        throw "C++ build failed: $buildLog"
    }
    & (Join-Path $buildDir "release\$Name.exe")
    if ($LASTEXITCODE -ne 0) { throw "$Name failed with exit code $LASTEXITCODE" }
    Write-Host "PASS $Name (build log: $buildLog)"
}
finally {
    Pop-Location
    $env:Path = $oldPath
}
