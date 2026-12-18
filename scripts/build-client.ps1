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
    # The non-automation build directory is also the runtime package directory.
    # `mingw32-make clean` removes objects but deliberately leaves DLLs and Qt
    # plugin directories behind, which can retain binaries copied by an older
    # (or wrong-architecture) packaging rule.  Recreate only the package-managed
    # portion here; recordings, logs and other runtime data are left untouched.
    if ($Clean) {
        Get-ChildItem -LiteralPath $outputDir -File -Filter "*.dll" |
            Remove-Item -Force
        foreach ($pluginDir in @("audio", "bearer", "iconengines", "imageformats", "mediaservice", "platforms", "styles")) {
            $packagedPluginDir = Join-Path $outputDir $pluginDir
            if (Test-Path -LiteralPath $packagedPluginDir -PathType Container) {
                Remove-Item -LiteralPath $packagedPluginDir -Recurse -Force
            }
        }
    }
    Copy-Item -LiteralPath $profilePath -Destination (Join-Path $outputDir "server.conf") -Force
    $qtDlls = @(
        "Qt5Core.dll", "Qt5Gui.dll", "Qt5Widgets.dll", "Qt5Network.dll",
        "Qt5Multimedia.dll", "Qt5MultimediaWidgets.dll", "Qt5OpenGL.dll",
        # Transitive runtime dependencies: SVG plugins import Qt5Svg, while the
        # bundled OpenCV highgui build imports Qt5Test.
        "Qt5Svg.dll", "Qt5Test.dll"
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
    # The Speex directory also contains unused x64 libogg/libspeex binaries.
    # This client links only the 32-bit SpeexDSP import library, so package the
    # matching runtime explicitly and remove stale wildcard copies from older
    # output directories.
    Copy-Item -LiteralPath (Join-Path $repoRoot "audio\speex\bin\libspeexdsp.dll") `
        -Destination $outputDir -Force
    foreach ($staleName in @("libogg.dll", "libspeex.dll")) {
        $stalePath = Join-Path $outputDir $staleName
        if (Test-Path -LiteralPath $stalePath -PathType Leaf) {
            Remove-Item -LiteralPath $stalePath -Force
        }
    }

    $exe = Join-Path $outputDir "WeMeetClient.exe"
    if (-not (Test-Path -LiteralPath $exe -PathType Leaf)) {
        throw "Client executable was not produced: $exe"
    }

    # Check the entire package, not only the executable. Qt plugins and third-
    # party DLLs can add dependencies that are invisible in the EXE import table.
    $objdump = Join-Path $mingwRoot "bin\objdump.exe"
    $binaries = @(Get-ChildItem -LiteralPath $outputDir -Recurse -File | Where-Object {
        $_.Extension -in ".exe", ".dll"
    })
    $packagedNames = [System.Collections.Generic.HashSet[string]]::new(
        [System.StringComparer]::OrdinalIgnoreCase)
    foreach ($binary in $binaries) { [void]$packagedNames.Add($binary.Name) }
    $missingImports = [System.Collections.Generic.HashSet[string]]::new(
        [System.StringComparer]::OrdinalIgnoreCase)
    $invalidBinaries = [System.Collections.Generic.List[string]]::new()
    # A 32-bit process resolves operating-system DLLs from SysWOW64 on a
    # 64-bit host. Merely finding an x64 namesake in System32 is not evidence
    # that this package can start.
    $systemDllDir = Join-Path $env:WINDIR $(
        if ([Environment]::Is64BitOperatingSystem) { "SysWOW64" } else { "System32" })
    foreach ($binary in $binaries) {
        $fileHeader = @(& $objdump -f $binary.FullName 2>$null)
        $fileHeaderExit = $LASTEXITCODE
        if ($fileHeaderExit -ne 0 -or
            -not ($fileHeader | Select-String -SimpleMatch "file format pei-i386" -Quiet)) {
            $invalidBinaries.Add($binary.FullName)
            continue
        }
        $imports = & $objdump -p $binary.FullName 2>$null |
            Select-String "DLL Name:" |
            ForEach-Object { ($_.Line -replace '^.*DLL Name:\s*', '').Trim() }
        foreach ($import in $imports) {
            if (-not $import -or $packagedNames.Contains($import)) { continue }
            $systemDll = Join-Path $systemDllDir $import
            if (-not (Test-Path -LiteralPath $systemDll)) {
                [void]$missingImports.Add($import)
            }
        }
    }
    if ($invalidBinaries.Count -gt 0) {
        throw "Packaged client contains non-32-bit or unreadable PE binaries: $($invalidBinaries -join ', ')"
    }
    if ($missingImports.Count -gt 0) {
        throw "Packaged client has unresolved DLL imports: $(@($missingImports | Sort-Object) -join ', ')"
    }
    Write-Host "Dependency audit OK: $($binaries.Count) packaged EXE/DLL files, 0 unresolved imports"

    $env:QT_QPA_PLATFORM = "offscreen"
    & $exe --version
    if ($LASTEXITCODE -ne 0) { throw "Built client failed --version check" }
}
finally {
    $env:Path = $previousPath
    Remove-Item Env:QT_QPA_PLATFORM -ErrorAction SilentlyContinue
}
