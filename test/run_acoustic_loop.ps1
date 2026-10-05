param(
    [switch]$NoBuild,
    [int]$PlaybackDeviceIndex = -1,
    [int]$CaptureDeviceIndex = -1
)

$ErrorActionPreference = "Stop"
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$runId = "{0}-{1}" -f (Get-Date -Format "yyyyMMdd-HHmmss"), ([guid]::NewGuid().ToString("N").Substring(0, 8))
$runDir = Join-Path $repoRoot "test\artifacts\acoustic-loop\$runId"
$buildDir = Join-Path $repoRoot "build\audio-acoustic-loop-test"
$qtRoot = if ($env:WEMEET_QT_ROOT) { $env:WEMEET_QT_ROOT } else { "D:\SDKs\Qt\5.15.2\mingw81_32" }
$mingwRoot = if ($env:WEMEET_MINGW_ROOT) { $env:WEMEET_MINGW_ROOT } else { "D:\SDKs\Qt\Tools\mingw810_32" }
$qmake = Join-Path $qtRoot "bin\qmake.exe"
$make = Join-Path $mingwRoot "bin\mingw32-make.exe"
$python = (Get-Command python -ErrorAction Stop).Source

New-Item -ItemType Directory -Force -Path $runDir, $buildDir | Out-Null
foreach ($tool in @($qmake, $make)) {
    if (-not (Test-Path -LiteralPath $tool -PathType Leaf)) {
        throw "Required tool not found: $tool"
    }
}

$oldPath = $env:Path
$env:Path = "$(Join-Path $qtRoot 'bin');$(Join-Path $mingwRoot 'bin');$(Join-Path $repoRoot 'SDL2-2.0.10\lib\x86');$(Join-Path $repoRoot 'audio\speex\bin');$oldPath"
try {
    if (-not $NoBuild) {
        Push-Location $buildDir
        try {
            & $qmake (Join-Path $repoRoot "test\audio_acoustic_loop_test.pro") -spec win32-g++
            if ($LASTEXITCODE -ne 0) { throw "Acoustic qmake failed with exit code $LASTEXITCODE" }
            & $make -j4
            if ($LASTEXITCODE -ne 0) { throw "Acoustic build failed with exit code $LASTEXITCODE" }
        }
        finally {
            Pop-Location
        }
    }

    $exe = Get-ChildItem -Path $buildDir -Recurse -Filter audio_acoustic_loop_test.exe |
        Select-Object -First 1
    if (-not $exe) { throw "audio_acoustic_loop_test.exe not found" }

    # Windows PowerShell wraps native stderr as ErrorRecord objects. SpeexDSP writes
    # non-fatal diagnostics there, so judge the executable by its exit code instead
    # of allowing ErrorActionPreference=Stop to abort a successful capture.
    $savedErrorActionPreference = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    try {
        $deviceArguments = @()
        if ($PlaybackDeviceIndex -ge 0) {
            $deviceArguments += @("--playback-device-index", $PlaybackDeviceIndex)
        }
        if ($CaptureDeviceIndex -ge 0) {
            $deviceArguments += @("--capture-device-index", $CaptureDeviceIndex)
        }
        & $exe.FullName --output-dir $runDir @deviceArguments 2>&1 |
            Tee-Object -FilePath (Join-Path $runDir "capture.log")
        $captureCode = $LASTEXITCODE
    }
    finally {
        $ErrorActionPreference = $savedErrorActionPreference
    }
    if ($captureCode -ne 0) {
        @(
            "# WeMeet acoustic loop: FAIL",
            "",
            "Physical capture failed with exit code $captureCode. See `capture.log`."
        ) | Set-Content -LiteralPath (Join-Path $runDir "report.md") -Encoding UTF8
        Write-Output "ACOUSTIC_LOOP=FAIL"
        Write-Output (Join-Path $runDir "report.md")
        exit 1
    }

    & $python (Join-Path $PSScriptRoot "analyze_acoustic_loop.py") --run-dir $runDir
    exit $LASTEXITCODE
}
finally {
    $env:Path = $oldPath
}
