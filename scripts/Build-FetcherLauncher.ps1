[CmdletBinding()]
param(
    [string] $Configuration = "Release",
    [string] $Architecture = "x64",
    [string] $BuildDir = "",
    [string] $OutputDir = "",
    [switch] $Clean,
    [switch] $CachedNinja
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

$repoRoot = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot "..")).Path
$sourceDir = Join-Path $repoRoot "launcher"
if ([string]::IsNullOrWhiteSpace($BuildDir)) {
    $BuildDir = Join-Path $sourceDir "build"
}
if ([string]::IsNullOrWhiteSpace($OutputDir)) {
    $OutputDir = Join-Path $repoRoot "release-assets\fetcher-launcher"
}

foreach ($targetDirectory in @($BuildDir, $OutputDir)) {
    $resolvedTarget = [IO.Path]::GetFullPath($targetDirectory).TrimEnd('\')
    if (-not $resolvedTarget.StartsWith($repoRoot.TrimEnd('\') + '\', [StringComparison]::OrdinalIgnoreCase) -or
        $resolvedTarget -in @((Join-Path $repoRoot 'launcher'), (Join-Path $repoRoot 'release-assets'))) {
        throw "Build/clean output must be a dedicated directory inside this repository: $resolvedTarget"
    }
}

if ($Clean -and (Test-Path -LiteralPath $BuildDir)) {
    Remove-Item -LiteralPath $BuildDir -Recurse -Force
}

$cmake = Get-Command cmake -ErrorAction Stop
$previousToolchain = $env:CMAKE_TOOLCHAIN_FILE
try {
    Remove-Item Env:CMAKE_TOOLCHAIN_FILE -ErrorAction SilentlyContinue

    Write-Host "Configuring Fetcher Launcher..."
    $generatorArgs = @('-G', 'Visual Studio 17 2022', '-A', $Architecture)
    if ($CachedNinja) {
        if ($Architecture -ne 'x64' -or $env:VSCMD_ARG_TGT_ARCH -ne 'x64') {
            throw 'Cached Ninja requires an initialized x64 MSVC developer environment.'
        }
        $null = Get-Command ninja, sccache, cl -ErrorAction Stop
        $generatorArgs = @('-G', 'Ninja', "-DCMAKE_BUILD_TYPE=$Configuration",
            '-DCMAKE_C_COMPILER=cl', '-DCMAKE_CXX_COMPILER=cl',
            '-DCMAKE_C_COMPILER_LAUNCHER=sccache', '-DCMAKE_CXX_COMPILER_LAUNCHER=sccache',
            '-DCMAKE_POLICY_DEFAULT_CMP0141=NEW', '-DCMAKE_MSVC_DEBUG_INFORMATION_FORMAT=Embedded')
    }
    & $cmake.Source -Wno-dev -S $sourceDir -B $BuildDir @generatorArgs
    if ($LASTEXITCODE -ne 0) {
        throw "CMake configuration failed with exit code $LASTEXITCODE."
    }
}
finally {
    if ([string]::IsNullOrWhiteSpace($previousToolchain)) {
        Remove-Item Env:CMAKE_TOOLCHAIN_FILE -ErrorAction SilentlyContinue
    }
    else {
        $env:CMAKE_TOOLCHAIN_FILE = $previousToolchain
    }
}

Write-Host "Building Fetcher Launcher ($Configuration, $Architecture)..."
& $cmake.Source --build $BuildDir --config $Configuration --parallel
if ($LASTEXITCODE -ne 0) {
    throw "Fetcher Launcher build failed with exit code $LASTEXITCODE."
}

$launcherExe = Join-Path $BuildDir "bin\FetcherLauncher.exe"
if (-not (Test-Path -LiteralPath $launcherExe -PathType Leaf)) {
    throw "Built launcher was not found at: $launcherExe"
}

if (Test-Path -LiteralPath $OutputDir) {
    Remove-Item -LiteralPath $OutputDir -Recurse -Force
}
New-Item -ItemType Directory -Path $OutputDir -Force | Out-Null
Copy-Item -LiteralPath $launcherExe -Destination (Join-Path $OutputDir "FetcherLauncher.exe") -Force



Write-Host "Running native C++ backend tests..."
& ctest --test-dir $BuildDir -C $Configuration --output-on-failure
if ($LASTEXITCODE -ne 0) { throw "Native backend tests failed." }
& python (Join-Path $repoRoot 'tests\test_native_backend.py') --exe $launcherExe
if ($LASTEXITCODE -ne 0) { throw 'Native HTTP/package integration tests failed.' }

& python (Join-Path $repoRoot 'tests/test_server_manifests.py') --exe (Join-Path $OutputDir 'FetcherLauncher.exe')
if ($LASTEXITCODE -ne 0) { throw "Server manifest integration tests failed." }

& python (Join-Path $repoRoot 'tests/test_archive_layouts.py') --exe (Join-Path $OutputDir 'FetcherLauncher.exe')
if ($LASTEXITCODE -ne 0) { throw "Archive/layout integration tests failed." }
& python (Join-Path $repoRoot 'tests/test_fomod.py') --exe (Join-Path $OutputDir 'FetcherLauncher.exe')
if ($LASTEXITCODE -ne 0) { throw "FOMOD integration tests failed." }
& python (Join-Path $repoRoot 'tests/test_native_compatibility_authoring.py')
if ($LASTEXITCODE -ne 0) { throw "Native compatibility authoring tests failed." }
& python (Join-Path $repoRoot 'tests/test_owned_asset_authoring.py')
if ($LASTEXITCODE -ne 0) { throw "Owned-game asset authoring tests failed." }
& python (Join-Path $repoRoot 'tests/test_native_bootstrap.py') --setup (Join-Path $OutputDir 'FetcherLauncher.exe') --launcher (Join-Path $OutputDir 'FetcherLauncher.exe') --client-fixture (Join-Path $BuildDir 'bin/fetcher-launch-fixture.exe')
if ($LASTEXITCODE -ne 0) { throw "Native bootstrap integration tests failed." }
& python (Join-Path $repoRoot 'tests/test_umo_helper.py') --exe $launcherExe
if ($LASTEXITCODE -ne 0) { throw "UMO handoff integration tests failed." }

Write-Host "Running launcher self-test..."
$selfTest = Start-Process `
    -FilePath (Join-Path $OutputDir "FetcherLauncher.exe") `
    -ArgumentList @("--self-test", "--install-root", (Join-Path $repoRoot "release-root")) `
    -Wait `
    -WindowStyle Hidden `
    -PassThru
if ($selfTest.ExitCode -ne 0) {
    throw "Fetcher Launcher self-test failed with exit code $($selfTest.ExitCode)."
}

$binary = Get-Item -LiteralPath (Join-Path $OutputDir "FetcherLauncher.exe")
$digest = (Get-FileHash -LiteralPath $binary.FullName -Algorithm SHA256).Hash.ToLowerInvariant()

Write-Host ""
Write-Host "Fetcher Launcher build completed successfully."
Write-Host "  Output: $OutputDir"
Write-Host "  Binary: $($binary.FullName)"
Write-Host "  Size:   $($binary.Length) bytes"
Write-Host "  SHA256: $digest"
