param(
    [ValidateSet("Debug", "Release")]
    [string]$Configuration = "Release",
    [ValidateSet("dev", "staging", "prod")]
    [string]$Profile = "dev",
    [switch]$Clean,
    [switch]$TestAutomation,
    [int]$Jobs = 4
)

$ErrorActionPreference = "Stop"
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$qtRoot = if ($env:WEMEET_QT_ROOT) { $env:WEMEET_QT_ROOT } else { "D:\SDKs\Qt\5.15.2\mingw81_32" }
$mingwRoot = if ($env:WEMEET_MINGW_ROOT) { $env:WEMEET_MINGW_ROOT } else { "D:\SDKs\Qt\Tools\mingw810_32" }
$qmake = Join-Path $qtRoot "bin\qmake.exe"
$make = Join-Path $mingwRoot "bin\mingw32-make.exe"

foreach ($tool in @($qmake, $make)) {
    if (-not (Test-Path -LiteralPath $tool -PathType Leaf)) {
        throw "Required tool not found: $tool"
    }
}

$configName = $Configuration.ToLowerInvariant()
$otherConfig = if ($Configuration -eq "Release") { "debug" } else { "release" }
$makefile = "Makefile.$Configuration"
$outputDir = if ($TestAutomation) {
    Join-Path $repoRoot "dist\client-test-$configName"
} else {
    Join-Path $repoRoot $configName
}
$buildDir = if ($TestAutomation) {
    Join-Path $repoRoot "build\client-test-$configName"
} else {
    $repoRoot
}
$profilePath = Join-Path $repoRoot "config\$Profile\client.conf.example"
if (-not (Test-Path -LiteralPath $profilePath -PathType Leaf)) {
    throw "Client profile not found: $profilePath"
}

$profileLines = @(Get-Content -LiteralPath $profilePath)
if ($profileLines.Count -ne 3 -or $profileLines | Where-Object { [string]::IsNullOrWhiteSpace($_) }) {
    throw "Client profile must contain exactly three non-empty lines: $profilePath"
}

$gitCommit = $env:WEMEET_GIT_COMMIT
if ([string]::IsNullOrWhiteSpace($gitCommit)) {
    $gitCommand = Get-Command git -ErrorAction SilentlyContinue
    if ($gitCommand) {
        $gitOutput = & $gitCommand.Source -C $repoRoot rev-parse --short=12 HEAD 2>$null
        if ($LASTEXITCODE -eq 0) {
            $gitCommit = ($gitOutput | Select-Object -First 1).Trim()
            $dirtyOutput = & $gitCommand.Source -C $repoRoot status --porcelain --untracked-files=no 2>$null
            if ($LASTEXITCODE -eq 0 -and $dirtyOutput) { $gitCommit += "_dirty" }
        }
    }
}
if ([string]::IsNullOrWhiteSpace($gitCommit)) { $gitCommit = "unknown" }
if ($Configuration -eq "Release" -and $gitCommit -eq "unknown") {
    throw "Release builds require a Git commit. Build from a Git checkout or set WEMEET_GIT_COMMIT."
}

$previousPath = $env:Path
$env:Path = "$(Join-Path $qtRoot 'bin');$(Join-Path $mingwRoot 'bin');$previousPath"
try {
    if ($TestAutomation -and $Clean -and (Test-Path -LiteralPath $buildDir)) {
        $resolvedBuild = (Resolve-Path -LiteralPath $buildDir).Path
        $expectedPrefix = (Join-Path $repoRoot "build") + [IO.Path]::DirectorySeparatorChar
        if (-not $resolvedBuild.StartsWith($expectedPrefix, [StringComparison]::OrdinalIgnoreCase)) {
            throw "Refusing to clean unexpected build directory: $resolvedBuild"
        }
        Remove-Item -LiteralPath $resolvedBuild -Recurse -Force
    }
    New-Item -ItemType Directory -Force -Path $buildDir | Out-Null
    New-Item -ItemType Directory -Force -Path $outputDir | Out-Null

    Push-Location $buildDir
    try {
        $projectFile = if ($TestAutomation) { Join-Path $repoRoot "WeMeetClient.pro" } else { "WeMeetClient.pro" }
        $qmakeArgs = @(
            $projectFile,
            "-spec", "win32-g++",
            "CONFIG-=$otherConfig",
            "CONFIG+=$configName",
            "WEMEET_GIT_COMMIT=$gitCommit"
        )
        if ($TestAutomation) {
            $qmakeArgs += "CONFIG+=test_automation"
            $qmakeArgs += "DESTDIR=$($outputDir.Replace('\', '/'))"
        }
        & $qmake @qmakeArgs
        if ($LASTEXITCODE -ne 0) { throw "qmake failed with exit code $LASTEXITCODE" }
        if ($Clean -and -not $TestAutomation) {
            & $make -f $makefile clean
            if ($LASTEXITCODE -ne 0) { throw "clean failed with exit code $LASTEXITCODE" }
        }
        & $make -f $makefile "-j$Jobs"
        if ($LASTEXITCODE -ne 0) { throw "client build failed with exit code $LASTEXITCODE" }
    }
    finally {
        Pop-Location
    }

    New-Item -ItemType Directory -Force -Path $outputDir | Out-Null
    Copy-Item -LiteralPath $profilePath -Destination (Join-Path $outputDir "server.conf") -Force
    $qtDlls = @(
        "Qt5Core.dll", "Qt5Gui.dll", "Qt5Widgets.dll", "Qt5Network.dll",
        "Qt5Multimedia.dll", "Qt5MultimediaWidgets.dll", "Qt5OpenGL.dll"
    )
    foreach ($name in $qtDlls) {
        Copy-Item -LiteralPath (Join-Path $qtRoot "bin\$name") -Destination $outputDir -Force
    }
    foreach ($pluginDir in @("audio", "bearer", "iconengines", "imageformats", "mediaservice", "platforms", "styles")) {
        $pluginSource = Join-Path $qtRoot "plugins\$pluginDir"
        if (Test-Path -LiteralPath $pluginSource -PathType Container) {
            Copy-Item -LiteralPath $pluginSource -Destination $outputDir -Recurse -Force
        }
    }

    $runtimeFiles = @(
        "libgcc_s_dw2-1.dll", "libstdc++-6.dll", "libwinpthread-1.dll",
        "libssp-0.dll", "libatomic-1.dll", "libgomp-1.dll", "libquadmath-0.dll"
    )
    foreach ($name in $runtimeFiles) {
        $source = Join-Path $mingwRoot "bin\$name"
        if (Test-Path -LiteralPath $source) {
            Copy-Item -LiteralPath $source -Destination $outputDir -Force
        }
    }
    Copy-Item -LiteralPath (Join-Path $repoRoot "SDL2-2.0.10\lib\x86\SDL2.dll") -Destination $outputDir -Force
    Copy-Item -Path (Join-Path $repoRoot "ffmpeg-4.2.2\bin\*.dll") -Destination $outputDir -Force
    Copy-Item -Path (Join-Path $repoRoot "opencv\bin\*.dll") -Destination $outputDir -Force
    Copy-Item -Path (Join-Path $repoRoot "audio\speex\bin\*.dll") -Destination $outputDir -Force

    $exe = Join-Path $outputDir "WeMeetClient.exe"
    if (-not (Test-Path -LiteralPath $exe -PathType Leaf)) {
        throw "Client executable was not produced: $exe"
    }
    $env:QT_QPA_PLATFORM = "offscreen"
    & $exe --version
    if ($LASTEXITCODE -ne 0) { throw "Built client failed --version check" }
}
finally {
    $env:Path = $previousPath
    Remove-Item Env:QT_QPA_PLATFORM -ErrorAction SilentlyContinue
}
