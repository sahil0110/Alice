param(
    [string]$BuildDirectory,
    [string]$StageDirectory
)

$ErrorActionPreference = 'Stop'
$repositoryRoot = Split-Path -Parent $MyInvocation.MyCommand.Path

if (-not $BuildDirectory) {
    $buildRoot = Join-Path $repositoryRoot 'build'
    if ((Test-Path -LiteralPath (Join-Path $buildRoot 'CMakeCache.txt') -PathType Leaf) -and
        (Test-Path -LiteralPath (Join-Path $buildRoot 'Alice.exe') -PathType Leaf)) {
        # Plain command-line Release build as documented in README.md.
        $BuildDirectory = $buildRoot
    } else {
        $candidates = @(
            Get-ChildItem -LiteralPath $buildRoot -Directory -Filter 'Desktop_Qt_*Release' -ErrorAction SilentlyContinue |
                Where-Object {
                    (Test-Path -LiteralPath (Join-Path $_.FullName 'CMakeCache.txt') -PathType Leaf) -and
                    (Test-Path -LiteralPath (Join-Path $_.FullName 'Alice.exe') -PathType Leaf)
                }
        )
        if ($candidates.Count -ne 1) {
            throw "Could not select one Release build under '$buildRoot' (expected a configured 'build' directory or a single Desktop_Qt_*Release kit build). Pass -BuildDirectory explicitly."
        }
        $BuildDirectory = $candidates[0].FullName
    }
} elseif (-not [System.IO.Path]::IsPathRooted($BuildDirectory)) {
    $BuildDirectory = Join-Path $repositoryRoot $BuildDirectory
}
$BuildDirectory = [System.IO.Path]::GetFullPath($BuildDirectory)
$cachePath = Join-Path $BuildDirectory 'CMakeCache.txt'
if (-not (Test-Path -LiteralPath $cachePath -PathType Leaf)) {
    throw "CMake cache not found at '$cachePath'. Build Alice in Release configuration first (see README.md) or pass -BuildDirectory."
}
if (-not (Test-Path -LiteralPath (Join-Path $BuildDirectory 'Alice.exe') -PathType Leaf)) {
    throw "Alice.exe is missing from '$BuildDirectory'. Build the Release configuration first."
}

if (-not $StageDirectory) {
    $timestamp = Get-Date -Format 'yyyyMMdd-HHmmss'
    $StageDirectory = Join-Path $repositoryRoot "build\Alice-Release-Staging-$timestamp"
} elseif (-not [System.IO.Path]::IsPathRooted($StageDirectory)) {
    $StageDirectory = Join-Path $repositoryRoot $StageDirectory
}
$StageDirectory = [System.IO.Path]::GetFullPath($StageDirectory)
# PUBLIC layout (per README): the portable package root is the staged 'bin' directory.
$ReleaseRoot = Join-Path $StageDirectory 'bin'
if (Test-Path -LiteralPath $StageDirectory) {
    throw "Stage directory already exists; refusing to overwrite it: '$StageDirectory'"
}

$cacheText = Get-Content -LiteralPath $cachePath -Raw

# Release-specific SBOM guard (ordinary development builds are unaffected: CMake
# only warns when the kit has no sbom directory; release packaging must fail).
$qt6DirMatch = [regex]::Match($cacheText, '(?m)^Qt6_DIR:(?:PATH|STRING|INTERNAL)=(.+)$')
if (-not $qt6DirMatch.Success) {
    throw "Could not read Qt6_DIR from '$cachePath'. Cannot verify the Qt kit SBOM inventory for this release."
}
$Qt6Dir = $qt6DirMatch.Groups[1].Value.Trim()
if ($Qt6Dir -notmatch '(\d+)\.(\d+)\.(\d+)') {
    throw "Could not determine the Qt version from '$Qt6Dir'."
}
$QtVersion = "$($Matches[1]).$($Matches[2]).$($Matches[3])"
if ($QtVersion -ne '6.11.0') {
    throw "The expected SBOM inventory in this script is defined for Qt 6.11.0, but the build uses Qt $QtVersion ('$Qt6Dir'). Review deploy_release.ps1 before releasing."
}
$QtKitPrefix = Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $Qt6Dir))
$KitSbomDirectory = Join-Path $QtKitPrefix 'sbom'
if (-not (Test-Path -LiteralPath $KitSbomDirectory -PathType Container)) {
    throw "Qt kit SBOM directory '$KitSbomDirectory' does not exist. Refusing to produce a release without SBOMs."
}

$cmakeMatch = [regex]::Match($cacheText, '(?m)^CMAKE_COMMAND:INTERNAL=(.+)$')
$cmakePath = if ($cmakeMatch.Success) { $cmakeMatch.Groups[1].Value.Trim() } else { $null }
if (-not $cmakePath -or -not (Test-Path -LiteralPath $cmakePath -PathType Leaf)) {
    $cmakeCommand = Get-Command cmake -ErrorAction SilentlyContinue
    if (-not $cmakeCommand) {
        throw "Could not locate CMake. Install CMake or use the Qt Creator kit that configured '$BuildDirectory'."
    }
    $cmakePath = $cmakeCommand.Source
}

New-Item -ItemType Directory -Path $StageDirectory | Out-Null
try {
    & $cmakePath --install $BuildDirectory --prefix $StageDirectory --config Release
    if ($LASTEXITCODE -ne 0) {
        throw "CMake install failed with exit code $LASTEXITCODE. The incomplete stage is retained at '$StageDirectory'."
    }

    $requiredFiles = @(
        'Alice.exe', 'AliceLoader.exe', 'AliceService.exe', 'QtWebEngineProcess.exe',
        'LICENSE', 'THIRD_PARTY_NOTICES.md', 'QtWebEngineProcess-SOURCE-OFFER.txt',
        'Qt6Core.dll',
        'SHA256SUMS.txt'
    )
    foreach ($relativeFile in $requiredFiles) {
        if (-not (Test-Path -LiteralPath (Join-Path $ReleaseRoot $relativeFile) -PathType Leaf)) {
            throw "Staging verification failed: '$relativeFile' is missing from '$ReleaseRoot'."
        }
    }
    # Decision (2026-12-18): icuuc.dll must NOT be bundled. It is a Windows system
    # component (shipped since Windows 10 1703; Qt 6.11 supports Windows 10 1809+),
    # Microsoft guidance says system DLLs should not be redistributed, and Qt6Core.dll
    # resolves it from the OS. Nothing in the kit or windeployqt places it here, so a
    # copy can only appear via a manual/stale step - fail the release if one shows up.
    $strayIcuFiles = @(Get-ChildItem -LiteralPath $ReleaseRoot -Recurse -File -Filter 'icuuc.dll' -ErrorAction SilentlyContinue)
    if ($strayIcuFiles.Count -gt 0) {
        throw "Staging verification failed: icuuc.dll must not be bundled with Alice (Windows provides it). Remove and re-stage: $($strayIcuFiles.FullName -join ', ')."
    }
    # Full SBOM inventory check: 9 packages / 31 files for Qt 6.11.0, derived from
    # the kit's sbom directory (C:/Qt/6.11.0/msvc2022_64/sbom) and the staged
    # release inventory, using the same package patterns CMakeLists.txt installs.
    # The 6.11.0 kit ships no .source.spdx for qttranslations; the Chromium SBOMs
    # ship .spdx and .spdx.json only.
    $sbomDirectory = Join-Path $ReleaseRoot 'licenses\sbom'
    $expectedSbomFiles = New-Object System.Collections.Generic.List[string]
    foreach ($package in @('qtbase', 'qtdeclarative', 'qtpositioning', 'qtsvg', 'qttranslations', 'qtwebchannel', 'qtwebengine')) {
        foreach ($format in @('spdx', 'spdx.json', 'cdx.json', 'source.spdx')) {
            if ($package -eq 'qttranslations' -and $format -eq 'source.spdx') { continue }
            $expectedSbomFiles.Add("$package-$QtVersion.$format")
        }
    }
    foreach ($package in @('qtwebengine-chromium-pdf', 'qtwebengine-chromium-webengine')) {
        foreach ($format in @('spdx', 'spdx.json')) {
            $expectedSbomFiles.Add("$package-$QtVersion.$format")
        }
    }
    if (-not (Test-Path -LiteralPath $sbomDirectory -PathType Container)) {
        throw "Staging verification failed: SBOM directory '$sbomDirectory' is missing. Refusing to produce a release without SBOMs."
    }
    $actualSbomFiles = @(Get-ChildItem -LiteralPath $sbomDirectory -File | ForEach-Object { $_.Name })
    $missingSbomFiles = @($expectedSbomFiles | Where-Object { $actualSbomFiles -notcontains $_ })
    $unexpectedSbomFiles = @($actualSbomFiles | Where-Object { $expectedSbomFiles -notcontains $_ })
    if ($missingSbomFiles.Count -gt 0 -or $unexpectedSbomFiles.Count -gt 0) {
        $message = "Staging verification failed: SBOM inventory mismatch in '$sbomDirectory' (expected $($expectedSbomFiles.Count) files, found $($actualSbomFiles.Count))."
        if ($missingSbomFiles.Count -gt 0) { $message += " Missing: $($missingSbomFiles -join ', ')." }
        if ($unexpectedSbomFiles.Count -gt 0) { $message += " Unexpected: $($unexpectedSbomFiles -join ', ')." }
        throw $message
    }
} catch {
    throw
}

Write-Host "Release staged at: $StageDirectory"
Write-Host 'Review the staged contents and SHA256SUMS.txt, then create the ZIP manually when ready.'
