[CmdletBinding()]
param(
    [Parameter(Mandatory)]
    [string] $ArchivePath
)

$ErrorActionPreference = "Stop"
Set-StrictMode -Version Latest

function Assert-True {
    param([Parameter(Mandatory)][bool] $Condition, [Parameter(Mandatory)][string] $Message)
    if (-not $Condition) {
        throw $Message
    }
}

function Assert-Throws {
    param([Parameter(Mandatory)][scriptblock] $Action, [Parameter(Mandatory)][string] $Message)
    try {
        & $Action
    }
    catch {
        return
    }
    throw $Message
}

function Get-Sha256 {
    param([Parameter(Mandatory)][string] $Path)
    return (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant()
}

function New-ToolsPackage {
    param(
        [Parameter(Mandatory)][string] $Path,
        [Parameter(Mandatory)][string] $Probe,
        [string] $ClientReleaseTag = "",
        [string] $ClientChannel = "vehicles"
    )

    $stage = "$Path.stage"
    New-Item -ItemType Directory -Force -Path $stage | Out-Null
    try {
        $records = New-Object System.Collections.Generic.List[object]
        $probePath = Join-Path $stage "migration-probe.txt"
        Set-Content -LiteralPath $probePath -Encoding UTF8 -Value $Probe
        $records.Add([ordered]@{
            path = "migration-probe.txt"
            size = (Get-Item -LiteralPath $probePath).Length
            sha256 = Get-Sha256 -Path $probePath
        })

        if (-not [string]::IsNullOrWhiteSpace($ClientReleaseTag)) {
            $channelPath = Join-Path $stage "fetcher-update-channel.json"
            [ordered]@{
                schemaVersion = 1
                channel = $ClientChannel
                clientRepository = "Fetcher-Simulator/Fetcher-Simulator"
                clientReleaseTag = $ClientReleaseTag
                clientAssetName = "fetcher-simulator.zip"
            } | ConvertTo-Json | Set-Content -LiteralPath $channelPath -Encoding UTF8
            $records.Add([ordered]@{
                path = "fetcher-update-channel.json"
                size = (Get-Item -LiteralPath $channelPath).Length
                sha256 = Get-Sha256 -Path $channelPath
            })
        }

        $manifest = [ordered]@{
            schemaVersion = 1
            channel = "fetcher-simulator-test"
            sourceCommit = ("0" * 40)
            generatedAtUtc = [DateTime]::UtcNow.ToString("o")
            files = @($records | ForEach-Object { $_ })
        }
        $manifest | ConvertTo-Json -Depth 5 |
            Set-Content -LiteralPath (Join-Path $stage "fetcher-tester-tools.json") -Encoding UTF8
        Compress-Archive -Path (Join-Path $stage "*") -DestinationPath $Path -CompressionLevel Optimal
    }
    finally {
        Remove-Item -LiteralPath $stage -Recurse -Force
    }
}

function New-ClientModBundle {
    param([Parameter(Mandatory)][string] $Path)

    $stage = "$Path.stage"
    $dataRoot = Join-Path $stage "Data Files"
    New-Item -ItemType Directory -Force -Path $dataRoot | Out-Null
    try {
        $plugins = @(
            "surf_mesa_mw.omwaddon",
            "surf_utopia_mw.omwaddon",
            "surf_kitsune.omwaddon",
            "surf_kitsune.omwscripts",
            "surf_kitsune2.omwaddon",
            "mp_phase7_test.omwscripts",
            "FetcherVehicles.omwaddon"
        )
        foreach ($plugin in $plugins) {
            Set-Content -LiteralPath (Join-Path $dataRoot $plugin) -Value "fixture:$plugin" -Encoding UTF8
        }
        [ordered]@{
            fallbackArchives = @("Morrowind.bsa", "Tribunal.bsa", "Bloodmoon.bsa")
            dataDirs = @("./Data Files")
            content = @("Morrowind.esm", "Tribunal.esm", "Bloodmoon.esm") + $plugins
            userData = "./userdata"
        } | ConvertTo-Json -Depth 4 |
            Set-Content -LiteralPath (Join-Path $stage "openmw-client-package.json") -Encoding UTF8
        Compress-Archive -Path (Join-Path $stage "*") -DestinationPath $Path -CompressionLevel Optimal
    }
    finally {
        Remove-Item -LiteralPath $stage -Recurse -Force
    }
}

function Write-ClientInventory {
    param(
        [Parameter(Mandatory)][string] $Root,
        [Parameter(Mandatory)][string] $Commit
    )

    $resolvedRoot = (Resolve-Path -LiteralPath $Root).Path.TrimEnd("\", "/")
    $records = @(Get-ChildItem -LiteralPath $resolvedRoot -File -Recurse | Where-Object {
        $_.Name -ne "fetcher-client-files.json"
    } | ForEach-Object {
        [ordered]@{
            path = $_.FullName.Substring($resolvedRoot.Length).TrimStart("\", "/").Replace("\", "/")
            size = [int64]$_.Length
            sha256 = Get-Sha256 -Path $_.FullName
        }
    })
    [ordered]@{
        schemaVersion = 1
        protectionPolicyVersion = 1
        clientCommit = $Commit
        generatedAtUtc = [DateTime]::UtcNow.ToString("o")
        files = $records
    } | ConvertTo-Json -Depth 5 |
        Set-Content -LiteralPath (Join-Path $resolvedRoot "fetcher-client-files.json") -Encoding UTF8
}

function New-ClientPackage {
    param(
        [Parameter(Mandatory)][string] $Path,
        [Parameter(Mandatory)][string] $Commit
    )

    $stage = "$Path.stage"
    New-Item -ItemType Directory -Force -Path $stage | Out-Null
    try {
        Set-Content -LiteralPath (Join-Path $stage "openmw.exe") -Value "packaged-client" -Encoding ASCII
        Set-Content -LiteralPath (Join-Path $stage "CI-ID.txt") -Value "Commit $Commit" -Encoding ASCII
        Set-Content -LiteralPath (Join-Path $stage "client-probe.txt") -Value "refreshed" -Encoding ASCII
        Write-ClientInventory -Root $stage -Commit $Commit
        Compress-Archive -Path (Join-Path $stage "*") -DestinationPath $Path -CompressionLevel Optimal
    }
    finally {
        Remove-Item -LiteralPath $stage -Recurse -Force
    }
}

function New-PatchArchive {
    param(
        [Parameter(Mandatory)][ValidateSet("Bardcraft", "Starwind")][string] $Kind,
        [Parameter(Mandatory)][string] $Path,
        [Parameter(Mandatory)][string] $Variant
    )

    $stage = "$Path.stage"
    New-Item -ItemType Directory -Force -Path $stage | Out-Null
    try {
        if ($Kind -eq "Bardcraft") {
            $manifestName = "fetcher-bardcraft-mp-patch.json"
            $version = "2.0.20"
        }
        else {
            $manifestName = "fetcher-starwind-compat-patch.json"
            $version = "2.2.1"
        }
        $manifestPath = Join-Path $stage $manifestName
        [ordered]@{ schemaVersion = 1; patchVersion = $version; testVariant = $Variant } |
            ConvertTo-Json -Depth 3 | Set-Content -LiteralPath $manifestPath -Encoding UTF8
        $manifestHash = Get-Sha256 -Path $manifestPath

        if ($Kind -eq "Bardcraft") {
            $applier = @"
param([Parameter(Mandatory=`$true)][string] `$BardcraftDataRoot)
`$receipt = [ordered]@{
    schemaVersion = 1
    patchVersion = "2.0.20"
    manifestSha256 = "$manifestHash"
    testVariant = "$Variant"
}
`$receipt | ConvertTo-Json -Depth 3 | Set-Content -LiteralPath (Join-Path `$BardcraftDataRoot "fetcher-bardcraft-mp-patch.json") -Encoding UTF8
"@
            Set-Content -LiteralPath (Join-Path $stage "Apply-Fetcher-Bardcraft-MPPatch.ps1") -Value $applier -Encoding UTF8
        }
        else {
            $applier = @"
param(
    [Parameter(Mandatory=`$true)][string] `$StarwindDataRoot,
    [Parameter(Mandatory=`$true)][string] `$InstallRoot
)
`$markerRoot = Join-Path `$InstallRoot "Data Files\fetcher-starwind-compat"
New-Item -ItemType Directory -Force -Path `$markerRoot | Out-Null
Copy-Item -LiteralPath (Join-Path `$PSScriptRoot "fetcher-starwind-compat-patch.json") -Destination (Join-Path `$markerRoot "fetcher-starwind-compat-patch.json") -Force
"@
            Set-Content -LiteralPath (Join-Path $stage "Apply-Fetcher-Starwind-CompatibilityPatch.ps1") -Value $applier -Encoding UTF8
        }
        Compress-Archive -Path (Join-Path $stage "*") -DestinationPath $Path -CompressionLevel Optimal
        return [pscustomobject]@{
            ArchivePath = $Path
            ArchiveSha256 = Get-Sha256 -Path $Path
            ArchiveSize = (Get-Item -LiteralPath $Path).Length
            ManifestSha256 = $manifestHash
            Version = $version
        }
    }
    finally {
        Remove-Item -LiteralPath $stage -Recurse -Force
    }
}

function Set-TestRoutes {
    param(
        [Parameter(Mandatory)][string] $Path,
        [Parameter(Mandatory)][hashtable] $Routes
    )
    $temporaryPath = "$Path.$([Guid]::NewGuid().ToString('N')).tmp"
    $Routes | ConvertTo-Json -Depth 12 | Set-Content -LiteralPath $temporaryPath -Encoding UTF8
    Move-Item -LiteralPath $temporaryPath -Destination $Path -Force
}

function Add-ReleaseRoute {
    param(
        [Parameter(Mandatory)][hashtable] $Routes,
        [Parameter(Mandatory)][string] $Repository,
        [Parameter(Mandatory)][string] $Tag,
        [Parameter(Mandatory)][string] $AssetName,
        [Parameter(Mandatory)][string] $AssetPath,
        [string] $TargetCommit = ("a" * 40)
    )

    $assetHash = Get-Sha256 -Path $AssetPath
    $release = [ordered]@{
        target_commitish = $TargetCommit
        assets = @([ordered]@{
            name = $AssetName
            digest = "sha256:$assetHash"
            size = (Get-Item -LiteralPath $AssetPath).Length
        })
    }
    $Routes["/repos/$Repository/releases/tags/$Tag"] = @{
        contentType = "application/json"
        body = ($release | ConvertTo-Json -Depth 5 -Compress)
    }
    $Routes["/$Repository/releases/download/$Tag/$AssetName"] = @{
        contentType = "application/octet-stream"
        file = $AssetPath
    }
}

function Start-TestServer {
    param(
        [Parameter(Mandatory)][string] $RoutesPath,
        [Parameter(Mandatory)][string] $LogPath
    )

    $listenerProbe = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0)
    $listenerProbe.Start()
    $port = ([Net.IPEndPoint]$listenerProbe.LocalEndpoint).Port
    $listenerProbe.Stop()
    $prefix = "http://127.0.0.1:$port/"
    $job = Start-Job -ArgumentList $prefix, $RoutesPath, $LogPath -ScriptBlock {
        param($Prefix, $RoutesPath, $LogPath)
        $ErrorActionPreference = "Stop"
        $listener = [Net.HttpListener]::new()
        $listener.Prefixes.Add($Prefix)
        $listener.Start()
        try {
            while ($listener.IsListening) {
                $context = $listener.GetContext()
                $requestPath = $context.Request.Url.AbsolutePath
                $stopAfterResponse = $false
                [IO.File]::AppendAllText($LogPath, "$requestPath`n")
                if ($requestPath -eq "/__ready") {
                    $bytes = [Text.Encoding]::UTF8.GetBytes("ready")
                }
                elseif ($requestPath -eq "/__stop") {
                    $bytes = [Text.Encoding]::UTF8.GetBytes("stopping")
                    $stopAfterResponse = $true
                }
                else {
                    $routes = Get-Content -LiteralPath $RoutesPath -Raw | ConvertFrom-Json
                    $property = $routes.PSObject.Properties[$requestPath]
                    if ($null -eq $property) {
                        $context.Response.StatusCode = 404
                        $bytes = [Text.Encoding]::UTF8.GetBytes("Not found: $requestPath")
                    }
                    else {
                        $route = $property.Value
                        $context.Response.ContentType = [string]$route.contentType
                        if ($null -ne $route.PSObject.Properties["statusCode"]) {
                            $context.Response.StatusCode = [int]$route.statusCode
                        }
                        if ($null -ne $route.PSObject.Properties["file"]) {
                            $bytes = [IO.File]::ReadAllBytes([string]$route.file)
                        }
                        else {
                            $bytes = [Text.Encoding]::UTF8.GetBytes([string]$route.body)
                        }
                    }
                }
                $context.Response.ContentLength64 = $bytes.Length
                $context.Response.OutputStream.Write($bytes, 0, $bytes.Length)
                $context.Response.Close()
                if ($stopAfterResponse) {
                    $listener.Stop()
                }
            }
        }
        finally {
            if ($listener.IsListening) {
                $listener.Stop()
            }
            $listener.Close()
        }
    }

    for ($attempt = 0; $attempt -lt 50; ++$attempt) {
        try {
            Invoke-WebRequest -UseBasicParsing -Uri "${prefix}__ready" | Out-Null
            return [pscustomobject]@{ Prefix = $prefix.TrimEnd("/"); Job = $job }
        }
        catch {
            Start-Sleep -Milliseconds 100
        }
    }
    Receive-Job -Job $job
    throw "The local integration-test server did not start."
}

function Stop-TestServer {
    param([Parameter(Mandatory)] $Server)
    try {
        Invoke-WebRequest -UseBasicParsing -Uri "$($Server.Prefix)/__stop" | Out-Null
    }
    catch {
        # The server may close the listener before the client observes a response.
    }
    Wait-Job -Job $Server.Job -Timeout 10 | Out-Null
    Receive-Job -Job $Server.Job
    Remove-Job -Job $Server.Job -Force
}

function New-ClientRoot {
    param([Parameter(Mandatory)][string] $Path)
    New-Item -ItemType Directory -Force -Path $Path | Out-Null
    Set-Content -LiteralPath (Join-Path $Path "openmw.exe") -Value "integration-test-placeholder" -Encoding ASCII
}

$repositoryRoot = Split-Path -Parent $PSScriptRoot
$releaseRoot = Join-Path $repositoryRoot "release-root"
$resolvedArchive = (Resolve-Path -LiteralPath $ArchivePath).Path
$workRoot = Join-Path ([IO.Path]::GetTempPath()) ("fetcher-integration-" + [Guid]::NewGuid().ToString("N"))
$server = $null
try {
    New-Item -ItemType Directory -Force -Path $workRoot | Out-Null

    # Fresh install from the real package, including per-file manifest validation.
    $freshRoot = Join-Path $workRoot "fresh-client"
    $clientModBundle = Join-Path $workRoot "openmw-client-mods.zip"
    New-ClientModBundle -Path $clientModBundle
    New-ClientRoot -Path $freshRoot
    & (Join-Path $releaseRoot "Install-Fetcher-Tester-Tools.ps1") `
        -InstallRoot $freshRoot -ToolsArchivePath $resolvedArchive `
        -ClientModBundleArchivePath $clientModBundle -SkipUpdater
    $freshManifest = Get-Content -LiteralPath (Join-Path $freshRoot "fetcher-tester-tools.json") -Raw | ConvertFrom-Json
    foreach ($record in @($freshManifest.files)) {
        $installedPath = Join-Path $freshRoot ([string]$record.path).Replace("/", "\")
        Assert-True -Condition (Test-Path -LiteralPath $installedPath -PathType Leaf) `
            -Message "Fresh install is missing $($record.path)."
        Assert-True -Condition ((Get-Item -LiteralPath $installedPath).Length -eq [int64]$record.size) `
            -Message "Fresh install size mismatch for $($record.path)."
        Assert-True -Condition ((Get-Sha256 -Path $installedPath) -eq ([string]$record.sha256).ToLowerInvariant()) `
            -Message "Fresh install hash mismatch for $($record.path)."
    }
    Assert-True -Condition (Test-Path -LiteralPath (Join-Path $freshRoot "Data Files\surf_mesa_mw.omwaddon") -PathType Leaf) `
        -Message "Fresh tester-tools install did not install the Fetcher client mod bundle."
    Assert-True -Condition (Test-Path -LiteralPath (Join-Path $freshRoot "Data Files\FetcherVehicles.omwaddon") -PathType Leaf) `
        -Message "Fresh tester-tools install did not install FetcherVehicles.omwaddon."
    Assert-True -Condition (Test-Path -LiteralPath (Join-Path $freshRoot "FetcherLauncher.exe") -PathType Leaf) `
        -Message "Fresh tester-tools install did not install FetcherLauncher.exe."
    $installedTools = Get-Content -LiteralPath (Join-Path $freshRoot 'fetcher-tester-tools.json') -Raw | ConvertFrom-Json
    Assert-True -Condition ((Test-Path -LiteralPath (Join-Path $freshRoot "ui\index.html")) -eq (-not $installedTools.launcherEmbeddedUi)) `
        -Message "Installed UI layout does not match tools inventory."
    $clientModReceipt = Get-Content -LiteralPath (Join-Path $freshRoot "_fetcher_update\client-mod-bundle.json") -Raw | ConvertFrom-Json
    Assert-True -Condition ([string]$clientModReceipt.assetDigest -eq "sha256:$(Get-Sha256 -Path $clientModBundle)") `
        -Message "Client mod bundle receipt did not record the verified archive digest."

    # A launcher quick check should validate an unchanged client-mod bundle from
    # its receipt without extracting and replacing the installed files again.
    $clientModInstaller = Join-Path $freshRoot "Install-Fetcher-Client-Mod-Bundle.ps1"
    $clientModProbe = Join-Path $freshRoot "Data Files\FetcherVehicles.omwaddon"
    $clientModProbeWriteTime = (Get-Item -LiteralPath $clientModProbe).LastWriteTimeUtc
    $currentBundleOutput = & $clientModInstaller -InstallRoot $freshRoot `
        -BundleArchivePath $clientModBundle -SkipIfCurrent 6>&1 | Out-String
    Assert-True -Condition ($currentBundleOutput -match "Fetcher client mod bundle is current") `
        -Message "Quick client-mod check did not recognize the current installed bundle."
    Assert-True -Condition ((Get-Item -LiteralPath $clientModProbe).LastWriteTimeUtc -eq $clientModProbeWriteTime) `
        -Message "Quick client-mod check unnecessarily replaced an installed bundle file."

    # Quick launcher checks cache the expensive UMO scan only after a successful
    # run. The cache is invalidated by a changed modlist or missing declared
    # mod content, while full repair always invokes UMO regardless of cache age.
    # This probe deliberately starts with an old-layout mod root (00 Core) while
    # the current manifest expects 00 Data Files. The updater must move the stale
    # root aside before invoking UMO so UMO cannot falsely report it as installed.
    $umoCountPath = Join-Path $freshRoot "_fetcher_update\umo-probe-count.txt"
    $umoStatePath = Join-Path $freshRoot "_fetcher_update\umo-check-state.json"
    $umoModListPath = Join-Path $freshRoot "fetcher-simulator-umo.json"
    $originalUmoModListBytes = [IO.File]::ReadAllBytes($umoModListPath)
    @(
        [ordered]@{
            name = "Integration UMO Probe"
            url = "https://example.invalid/umo-probe"
            category = "Test"
            dir = "ProbeMod"
            download_info = @(
                [ordered]@{
                    file_name = "probe.archive"
                    extract_to = "ProbeMod"
                }
            )
            data_paths = @("ProbeMod/00 Data Files")
            plugins = @("Probe.esp")
        }
    ) | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath $umoModListPath -Encoding UTF8
    $testUmoModListBytes = [IO.File]::ReadAllBytes($umoModListPath)

    $staleProbeRoot = Join-Path $freshRoot "Data Files\fetcher-simulator\Test\ProbeMod"
    New-Item -ItemType Directory -Force -Path (Join-Path $staleProbeRoot "00 Core") | Out-Null
    Set-Content -LiteralPath (Join-Path $staleProbeRoot "00 Core\Probe.esp") -Value "old layout" -Encoding ASCII

    $umoProbeInstaller = Join-Path $workRoot "fake-umo-installer.ps1"
    @'
param(
    [string] $UmoBasePath,
    [string] $TesterToolsRepository,
    [string] $TesterToolsReleaseTag,
    [string] $GitHubDownloadBaseUrl,
    [bool] $ApplyBardcraftMultiplayerPatch,
    [bool] $ApplyPublicTestConfig
)
$installRoot = Split-Path -Parent $UmoBasePath
$countPath = Join-Path $installRoot "_fetcher_update\umo-probe-count.txt"
$count = if (Test-Path -LiteralPath $countPath) { [int](Get-Content -LiteralPath $countPath -Raw) } else { 0 }
$modRoot = Join-Path $UmoBasePath "fetcher-simulator\Test\ProbeMod"
if ($count -eq 0 -and (Test-Path -LiteralPath $modRoot -PathType Container)) {
    throw "Updater did not move the stale UMO mod root before repair."
}
$expectedDataRoot = Join-Path $modRoot "00 Data Files"
New-Item -ItemType Directory -Force -Path $expectedDataRoot | Out-Null
Set-Content -LiteralPath (Join-Path $expectedDataRoot "Probe.esp") -Value "current layout" -Encoding ASCII
$count++
Set-Content -LiteralPath $countPath -Value $count -Encoding ASCII
Write-Host "Fake UMO invocation $count"
'@ | Set-Content -LiteralPath $umoProbeInstaller -Encoding UTF8
    $quickUpdateParameters = @{
        InstallRoot = $freshRoot
        UmoInstallerPath = $umoProbeInstaller
        SkipClientUpdate = $true
        SkipTesterToolsUpdate = $true
        SkipModPatches = $true
        QuickCheck = $true
    }

    $firstQuickOutput = & (Join-Path $freshRoot "Update-Fetcher-Simulator.ps1") `
        @quickUpdateParameters 6>&1 | Out-String
    Assert-True -Condition ([int](Get-Content -LiteralPath $umoCountPath -Raw) -eq 1) `
        -Message "First quick update did not invoke UMO."
    Assert-True -Condition ($firstQuickOutput -match "Running the full UMO scan because") `
        -Message "First quick update did not explain why UMO was required."
    Assert-True -Condition ($firstQuickOutput -match "installed UMO mod content is incomplete") `
        -Message "Missing declared UMO content did not invalidate the quick-check cache."
    Assert-True -Condition (Test-Path -LiteralPath (Join-Path $staleProbeRoot "00 Data Files\Probe.esp") -PathType Leaf) `
        -Message "Forced UMO repair did not install the manifest-declared replacement layout."
    Assert-True -Condition (-not (Test-Path -LiteralPath (Join-Path $staleProbeRoot "00 Core") -PathType Container)) `
        -Message "Forced UMO repair left the stale old-layout data path in place."

    $secondQuickOutput = & (Join-Path $freshRoot "Update-Fetcher-Simulator.ps1") `
        @quickUpdateParameters 6>&1 | Out-String
    Assert-True -Condition ([int](Get-Content -LiteralPath $umoCountPath -Raw) -eq 1) `
        -Message "Second quick update unnecessarily invoked UMO."
    Assert-True -Condition ($secondQuickOutput -match "Skipping the full UMO scan during this quick check") `
        -Message "Second quick update did not report the cached UMO check."

    Add-Content -LiteralPath $umoModListPath -Value ""
    $changedModListOutput = & (Join-Path $freshRoot "Update-Fetcher-Simulator.ps1") `
        @quickUpdateParameters 6>&1 | Out-String
    Assert-True -Condition ([int](Get-Content -LiteralPath $umoCountPath -Raw) -eq 2) `
        -Message "Changed UMO modlist did not invalidate the quick-check cache."
    Assert-True -Condition ($changedModListOutput -match "modlist changed") `
        -Message "Changed UMO modlist did not report its cache invalidation reason."

    [IO.File]::WriteAllBytes($umoModListPath, $testUmoModListBytes)
    $fullUpdateOutput = & (Join-Path $freshRoot "Update-Fetcher-Simulator.ps1") `
        -InstallRoot $freshRoot -UmoInstallerPath $umoProbeInstaller `
        -SkipClientUpdate -SkipTesterToolsUpdate -SkipModPatches 6>&1 | Out-String
    Assert-True -Condition ([int](Get-Content -LiteralPath $umoCountPath -Raw) -eq 3) `
        -Message "Full mod repair did not force a UMO invocation."
    Assert-True -Condition ($fullUpdateOutput -match "Fake UMO invocation 3") `
        -Message "Full mod repair output did not include the forced UMO invocation."

    Remove-Item -LiteralPath $umoStatePath -Force
    $migrationQuickOutput = & (Join-Path $freshRoot "Update-Fetcher-Simulator.ps1") `
        @quickUpdateParameters 6>&1 | Out-String
    Assert-True -Condition ([int](Get-Content -LiteralPath $umoCountPath -Raw) -eq 3) `
        -Message "Recent legacy updater state did not prevent an unnecessary UMO migration scan."
    Assert-True -Condition ($migrationQuickOutput -match "Skipping the full UMO scan during this quick check") `
        -Message "Legacy updater state migration did not report the cached UMO check."
    Assert-True -Condition (Test-Path -LiteralPath $umoStatePath -PathType Leaf) `
        -Message "Legacy updater state migration did not create the dedicated UMO cache state."

    [IO.File]::WriteAllBytes($umoModListPath, $originalUmoModListBytes)
    Remove-Item -LiteralPath $umoCountPath, $umoStatePath -Force -ErrorAction SilentlyContinue

    # The .bat launcher stages only the updater script in TEMP. The staged script must
    # resolve companion policy files from the actual installation root.
    $stagedUpdaterPath = Join-Path ([IO.Path]::GetTempPath()) `
        ("Fetcher-Simulator-Updater-test-{0}.ps1" -f [Guid]::NewGuid().ToString("N"))
    try {
        Copy-Item -LiteralPath (Join-Path $freshRoot "Update-Fetcher-Simulator.ps1") `
            -Destination $stagedUpdaterPath -Force
        $stagedUpdaterOutput = & $stagedUpdaterPath -InstallRoot $freshRoot `
            -SkipClientUpdate -SkipTesterToolsUpdate -SkipClientModBundle `
            -SkipUmoMods -SkipModPatches 6>&1 | Out-String
        if (-not $?) {
            throw "TEMP-staged updater invocation failed:`n$stagedUpdaterOutput"
        }
        Assert-True -Condition ($stagedUpdaterOutput -match "Update check completed successfully") `
            -Message "TEMP-staged updater did not complete successfully."
    }
    finally {
        if (Test-Path -LiteralPath $stagedUpdaterPath -PathType Leaf) {
            Remove-Item -LiteralPath $stagedUpdaterPath -Force
        }
    }

    $unsupportedArchive = Join-Path $workRoot "unsupported-tools.zip"
    New-ToolsPackage -Path $unsupportedArchive -Probe "unsupported"
    $unsupportedStage = Join-Path $workRoot "unsupported-stage"
    Expand-Archive -LiteralPath $unsupportedArchive -DestinationPath $unsupportedStage
    $unsupportedManifestPath = Join-Path $unsupportedStage "fetcher-tester-tools.json"
    $unsupportedManifest = Get-Content -LiteralPath $unsupportedManifestPath -Raw | ConvertFrom-Json
    $unsupportedManifest.schemaVersion = 99
    $unsupportedManifest | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath $unsupportedManifestPath -Encoding UTF8
    Remove-Item -LiteralPath $unsupportedArchive -Force
    Compress-Archive -Path (Join-Path $unsupportedStage "*") -DestinationPath $unsupportedArchive
    Assert-Throws -Message "Installer accepted an unsupported tester-tools manifest." -Action {
        & (Join-Path $releaseRoot "Install-Fetcher-Tester-Tools.ps1") `
            -InstallRoot $freshRoot -ToolsArchivePath $unsupportedArchive -SkipUpdater
    }

    $unsafeArchive = Join-Path $workRoot "unsafe-tools.zip"
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $unsafeZip = [IO.Compression.ZipFile]::Open($unsafeArchive, [IO.Compression.ZipArchiveMode]::Create)
    try {
        $unsafeEntry = $unsafeZip.CreateEntry("../escape.txt")
        $writer = New-Object IO.StreamWriter($unsafeEntry.Open())
        try { $writer.Write("escape") } finally { $writer.Dispose() }
    }
    finally {
        $unsafeZip.Dispose()
    }
    Assert-Throws -Message "Installer accepted an archive path that escapes its root." -Action {
        & (Join-Path $releaseRoot "Install-Fetcher-Tester-Tools.ps1") `
            -InstallRoot $freshRoot -ToolsArchivePath $unsafeArchive -SkipUpdater
    }
    Assert-True -Condition (-not (Test-Path -LiteralPath (Join-Path $workRoot "escape.txt"))) `
        -Message "Unsafe archive wrote outside its extraction root."

    $routesPath = Join-Path $workRoot "routes.json"
    $logPath = Join-Path $workRoot "requests.log"
    Set-Content -LiteralPath $logPath -Value "" -Encoding UTF8
    Set-TestRoutes -Path $routesPath -Routes @{}
    $server = Start-TestServer -RoutesPath $routesPath -LogPath $logPath

    # GitHub's unauthenticated API can return 403 when a shared IP exhausts its
    # rate limit. Existing verified tester tools and client-mod payloads must
    # remain usable instead of making Full Mod Check / Repair fail outright.
    $rateLimitBody = (@{
        message = "API rate limit exceeded for integration-test IP."
        documentation_url = "https://docs.github.com/rest/overview/resources-in-the-rest-api#rate-limiting"
    } | ConvertTo-Json -Compress)
    $rateLimitRoutes = @{
        "/repos/Fetcher-Simulator/Fetcher-Launcher/releases/tags/fetcher-tester-tools" = @{
            contentType = "application/json"
            statusCode = 403
            body = $rateLimitBody
        }
        "/repos/Fetcher-Simulator/Fetcher-Launcher/releases/tags/openmw-client-mods-mp-clients" = @{
            contentType = "application/json"
            statusCode = 403
            body = $rateLimitBody
        }
    }
    Set-TestRoutes -Path $routesPath -Routes $rateLimitRoutes
    $rateLimitedToolsOutput = & (Join-Path $releaseRoot "Install-Fetcher-Tester-Tools.ps1") `
        -InstallRoot $freshRoot -GitHubApiBaseUrl $server.Prefix `
        -GitHubDownloadBaseUrl $server.Prefix -SkipClientModBundle -SkipUpdater 3>&1 6>&1 | Out-String
    Assert-True -Condition ($rateLimitedToolsOutput -match "Reusing the locally verified tester tools") `
        -Message "Rate-limited tester-tools refresh did not reuse the verified local package."
    $rateLimitedBundleOutput = & $clientModInstaller -InstallRoot $freshRoot `
        -GitHubApiBaseUrl $server.Prefix -GitHubDownloadBaseUrl $server.Prefix `
        -SkipIfCurrent 3>&1 6>&1 | Out-String
    Assert-True -Condition ($rateLimitedBundleOutput -match "Keeping the locally verified client mod bundle") `
        -Message "Rate-limited client-mod refresh did not reuse the verified local receipt."
    Set-TestRoutes -Path $routesPath -Routes @{}

    # Existing installations can keep passing legacy -Repository for the client;
    # the bridge updater still resolves tester tools against Fetcher-Updater.
    $toolsV1 = Join-Path $workRoot "tools-v1.zip"
    $toolsV2 = Join-Path $workRoot "tools-v2.zip"
    New-ToolsPackage -Path $toolsV1 -Probe "bridge-v1"
    New-ToolsPackage -Path $toolsV2 -Probe "bridge-v2"
    $routes = @{}
    Add-ReleaseRoute -Routes $routes -Repository "Fetcher-Simulator/Fetcher-Launcher" `
        -Tag "fetcher-tester-tools" -AssetName "fetcher-tester-tools.zip" -AssetPath $toolsV1
    Set-TestRoutes -Path $routesPath -Routes $routes

    $migrationRoot = Join-Path $workRoot "migration-client"
    New-ClientRoot -Path $migrationRoot
    Copy-Item -LiteralPath (Join-Path $releaseRoot "Install-Fetcher-Tester-Tools.ps1") -Destination $migrationRoot
    $migrationUpdater = Join-Path $releaseRoot "Update-Fetcher-Simulator.ps1"
    $migrationOutput = & $migrationUpdater -InstallRoot $migrationRoot `
        -Repository "Fetcher-Simulator/Fetcher-Simulator" `
        -GitHubApiBaseUrl $server.Prefix -GitHubDownloadBaseUrl $server.Prefix `
        -SkipClientUpdate -SkipClientModBundle -SkipUmoMods -SkipModPatches 6>&1 | Out-String
    Assert-True -Condition ((Get-Content -LiteralPath (Join-Path $migrationRoot "migration-probe.txt") -Raw).Trim() -eq "bridge-v1") `
        -Message "Migration bridge did not install the new-repository tester tools."
    $requests = Get-Content -LiteralPath $logPath -Raw
    Assert-True -Condition ($requests.Contains("/repos/Fetcher-Simulator/Fetcher-Launcher/releases/tags/fetcher-tester-tools")) `
        -Message "Migration bridge did not query Fetcher-Simulator/Fetcher-Launcher."
    Assert-True -Condition (-not $requests.Contains("/repos/Fetcher-Simulator/Fetcher-Simulator/releases/tags/fetcher-tester-tools")) `
        -Message "Migration bridge queried tester tools in the old repository."

    Add-ReleaseRoute -Routes $routes -Repository "Fetcher-Simulator/Fetcher-Launcher" `
        -Tag "fetcher-tester-tools" -AssetName "fetcher-tester-tools.zip" -AssetPath $toolsV2
    Set-TestRoutes -Path $routesPath -Routes $routes
    $changedToolsOutput = & $migrationUpdater -InstallRoot $migrationRoot `
        -Repository "Fetcher-Simulator/Fetcher-Simulator" `
        -GitHubApiBaseUrl $server.Prefix -GitHubDownloadBaseUrl $server.Prefix `
        -SkipClientUpdate -SkipClientModBundle -SkipUmoMods -SkipModPatches 6>&1 | Out-String
    Assert-True -Condition ((Get-Content -LiteralPath (Join-Path $migrationRoot "migration-probe.txt") -Raw).Trim() -eq "bridge-v2") `
        -Message "Changed tester-tools digest was not downloaded and installed."

    # A refreshed tester-tools package can switch an existing installation to
    # the vehicle client in the same updater invocation.
    $vehicleTools = Join-Path $workRoot "tools-vehicles.zip"
    $vehicleClientArchive = Join-Path $workRoot "fetcher-simulator-vehicles.zip"
    $vehicleClientCommit = "e" * 40
    New-ToolsPackage -Path $vehicleTools -Probe "vehicles" `
        -ClientReleaseTag "Fetcher-Simulator-Vehicles"
    New-ClientPackage -Path $vehicleClientArchive -Commit $vehicleClientCommit
    Add-ReleaseRoute -Routes $routes -Repository "Fetcher-Simulator/Fetcher-Launcher" `
        -Tag "fetcher-tester-tools" -AssetName "fetcher-tester-tools.zip" -AssetPath $vehicleTools
    Add-ReleaseRoute -Routes $routes -Repository "Fetcher-Simulator/Fetcher-Simulator" `
        -Tag "Fetcher-Simulator-Vehicles" -AssetName "fetcher-simulator.zip" `
        -AssetPath $vehicleClientArchive -TargetCommit $vehicleClientCommit
    Set-TestRoutes -Path $routesPath -Routes $routes
    Set-Content -LiteralPath $logPath -Value "" -Encoding UTF8

    $channelRoot = Join-Path $workRoot "channel-client"
    New-ClientRoot -Path $channelRoot
    Copy-Item -LiteralPath (Join-Path $releaseRoot "Install-Fetcher-Tester-Tools.ps1") -Destination $channelRoot
    $channelOutput = & $migrationUpdater -InstallRoot $channelRoot `
        -GitHubApiBaseUrl $server.Prefix -GitHubDownloadBaseUrl $server.Prefix `
        -SkipClientModBundle -SkipUmoMods -SkipModPatches 6>&1 | Out-String
    $channelRequests = Get-Content -LiteralPath $logPath -Raw
    Assert-True -Condition ($channelOutput.Contains("Fetcher client channel: vehicles")) `
        -Message "Updater did not apply the refreshed vehicle channel."
    Assert-True -Condition ($channelRequests.Contains("/repos/Fetcher-Simulator/Fetcher-Simulator/releases/tags/Fetcher-Simulator-Vehicles")) `
        -Message "Updater did not query the vehicle client release after refreshing tester tools."
    Assert-True -Condition ((Get-Content -LiteralPath (Join-Path $channelRoot "client-probe.txt") -Raw).Trim() -eq "refreshed") `
        -Message "Vehicle channel did not install the vehicle client archive."
    $installedChannel = Get-Content -LiteralPath (Join-Path $channelRoot "fetcher-update-channel.json") -Raw | ConvertFrom-Json
    Assert-True -Condition ([string]$installedChannel.clientReleaseTag -eq "Fetcher-Simulator-Vehicles") `
        -Message "Vehicle channel configuration was not preserved through the client refresh."

    # Studio installs must discover the new channel from tools before requesting
    # a client. No Studio release route is available in this fixture.
    $experimentalTools = Join-Path $workRoot "tools-experimental.zip"
    New-ToolsPackage -Path $experimentalTools -Probe "experimental" `
        -ClientChannel "experimental" -ClientReleaseTag "Fetcher-Simulator-Experimental"
    Add-ReleaseRoute -Routes $routes -Repository "Fetcher-Simulator/Fetcher-Launcher" `
        -Tag "fetcher-tester-tools" -AssetName "fetcher-tester-tools.zip" -AssetPath $experimentalTools
    Add-ReleaseRoute -Routes $routes -Repository "Fetcher-Simulator/Fetcher-Simulator" `
        -Tag "Fetcher-Simulator-Experimental" -AssetName "fetcher-simulator.zip" `
        -AssetPath $vehicleClientArchive -TargetCommit $vehicleClientCommit
    Set-TestRoutes -Path $routesPath -Routes $routes
    Set-Content -LiteralPath $logPath -Value "" -Encoding UTF8
    $experimentalRoot = Join-Path $workRoot "experimental-channel-client"
    New-ClientRoot -Path $experimentalRoot
    Copy-Item -LiteralPath (Join-Path $releaseRoot "Install-Fetcher-Tester-Tools.ps1") -Destination $experimentalRoot
    [ordered]@{
        schemaVersion = 1; channel = "studio"; clientRepository = "Fetcher-Simulator/Fetcher-Simulator"
        clientReleaseTag = "Fetcher-Simulator-Studio"; clientAssetName = "fetcher-simulator.zip"
    } | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $experimentalRoot "fetcher-update-channel.json") -Encoding UTF8
    $experimentalOutput = & $migrationUpdater -InstallRoot $experimentalRoot `
        -GitHubApiBaseUrl $server.Prefix -GitHubDownloadBaseUrl $server.Prefix `
        -SkipClientModBundle -SkipUmoMods -SkipModPatches 6>&1 | Out-String
    $experimentalRequests = Get-Content -LiteralPath $logPath -Raw
    Assert-True -Condition ($experimentalOutput.Contains("Fetcher client channel: experimental")) `
        -Message "Updater did not migrate Studio to Experimental."
    Assert-True -Condition ($experimentalRequests.Contains("/repos/Fetcher-Simulator/Fetcher-Simulator/releases/tags/Fetcher-Simulator-Experimental")) `
        -Message "Updater did not fetch the renamed Experimental release."
    Assert-True -Condition (-not $experimentalRequests.Contains("/releases/tags/Fetcher-Simulator-Studio")) `
        -Message "Updater still queried Studio after the channel migration."
    Assert-True -Condition ((Get-Content -LiteralPath (Join-Path $experimentalRoot "client-probe.txt") -Raw).Trim() -eq "refreshed") `
        -Message "Experimental channel migration did not install its client."

    # Create realistic Bardcraft and Starwind fixtures and digest-backed releases.
    $bardV1 = New-PatchArchive -Kind Bardcraft -Path (Join-Path $workRoot "bard-v1.zip") -Variant "initial"
    $bardV2 = New-PatchArchive -Kind Bardcraft -Path (Join-Path $workRoot "bard-v2.zip") -Variant "changed"
    $starV1 = New-PatchArchive -Kind Starwind -Path (Join-Path $workRoot "star-v1.zip") -Variant "initial"
    Add-ReleaseRoute -Routes $routes -Repository "Skooma-Breath/Fetcher-Bardcraft" `
        -Tag "fetcher-bardcraft-mp-patch-v2" -AssetName "fetcher-bardcraft-mp-patch-v2.zip" -AssetPath $bardV1.ArchivePath
    Add-ReleaseRoute -Routes $routes -Repository "Skooma-Breath/Fetcher-Starwind" `
        -Tag "fetcher-starwind-compat-patch-v2" -AssetName "fetcher-starwind-compat-patch-v2.zip" -AssetPath $starV1.ArchivePath
    Set-TestRoutes -Path $routesPath -Routes $routes

    $patchRoot = Join-Path $workRoot "patch-client"
    New-ClientRoot -Path $patchRoot
    $bardRoot = Join-Path $patchRoot "Data Files\Bardcraft"
    $starRoot = Join-Path $patchRoot "Data Files\Starwind"
    New-Item -ItemType Directory -Force -Path (Join-Path $bardRoot "scripts\Bardcraft"), (Join-Path $starRoot "Meshes") | Out-Null
    Set-Content -LiteralPath (Join-Path $bardRoot "Bardcraft.ESP") -Value "plugin" -Encoding ASCII
    Set-Content -LiteralPath (Join-Path $starRoot "StarwindRemasteredV1.15.esm") -Value "plugin" -Encoding ASCII
    $bardReceipt = [ordered]@{ patchVersion = "2.0.20"; manifestSha256 = $bardV1.ManifestSha256 }
    $bardReceipt | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $bardRoot "fetcher-bardcraft-mp-patch.json") -Encoding UTF8
    $starMarkerRoot = Join-Path $patchRoot "Data Files\fetcher-starwind-compat"
    New-Item -ItemType Directory -Force -Path $starMarkerRoot | Out-Null
    Expand-Archive -LiteralPath $starV1.ArchivePath -DestinationPath (Join-Path $workRoot "star-initial")
    Copy-Item -LiteralPath (Join-Path $workRoot "star-initial\fetcher-starwind-compat-patch.json") `
        -Destination (Join-Path $starMarkerRoot "fetcher-starwind-compat-patch.json")
    Copy-Item -LiteralPath (Join-Path $releaseRoot "fetcher-client-patches.json") -Destination $patchRoot
    Set-Content -LiteralPath (Join-Path $patchRoot "Apply-Fetcher-Public-Test-Config.ps1") `
        -Value 'param(); Write-Host "Test configuration unchanged."' -Encoding UTF8
    $patchState = [ordered]@{
        schemaVersion = 1
        client = [ordered]@{}
        patches = [ordered]@{
            "bardcraft-mp-v2" = [ordered]@{
                assetDigest = "sha256:$($bardV1.ArchiveSha256)"
                patchVersion = "2.0.20"
                manifestSha256 = $bardV1.ManifestSha256
                target = $bardRoot
            }
            "starwind-vanilla-mp-v2" = [ordered]@{
                assetDigest = "sha256:$($starV1.ArchiveSha256)"
                patchVersion = "2.2.1"
                manifestSha256 = Get-Sha256 -Path (Join-Path $starMarkerRoot "fetcher-starwind-compat-patch.json")
                target = $starRoot
            }
        }
    }
    $patchState | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $patchRoot "fetcher-update-state.json") -Encoding UTF8

    $patchOutput = & $migrationUpdater -InstallRoot $patchRoot `
        -GitHubApiBaseUrl $server.Prefix -GitHubDownloadBaseUrl $server.Prefix `
        -SkipClientUpdate -SkipTesterToolsUpdate -SkipUmoMods 6>&1 | Out-String
    Assert-True -Condition ($patchOutput.Contains("Fetcher Bardcraft multiplayer compatibility is current at patch 2.0.20.")) `
        -Message "Bardcraft current-patch message was not emitted."
    Assert-True -Condition ($patchOutput.Contains("Fetcher Starwind vanilla/multiplayer compatibility is current at patch 2.2.1.")) `
        -Message "Starwind current-patch message was not emitted."
    foreach ($unexpected in @("Downloading Fetcher Bardcraft", "Applying Fetcher Bardcraft", "Downloading Fetcher Starwind", "Applying Fetcher Starwind")) {
        Assert-True -Condition (-not $patchOutput.Contains($unexpected)) -Message "Unchanged patch performed work: $unexpected"
    }

    Add-ReleaseRoute -Routes $routes -Repository "Skooma-Breath/Fetcher-Bardcraft" `
        -Tag "fetcher-bardcraft-mp-patch-v2" -AssetName "fetcher-bardcraft-mp-patch-v2.zip" -AssetPath $bardV2.ArchivePath
    Set-TestRoutes -Path $routesPath -Routes $routes
    $changedPatchOutput = & $migrationUpdater -InstallRoot $patchRoot `
        -GitHubApiBaseUrl $server.Prefix -GitHubDownloadBaseUrl $server.Prefix `
        -SkipClientUpdate -SkipTesterToolsUpdate -SkipUmoMods 6>&1 | Out-String
    Assert-True -Condition ($changedPatchOutput.Contains("Downloading Fetcher Bardcraft")) `
        -Message "Changed Bardcraft digest was not downloaded."
    Assert-True -Condition ($changedPatchOutput.Contains("Applying Fetcher Bardcraft")) `
        -Message "Changed Bardcraft digest was not applied."
    $secondPatchOutput = & $migrationUpdater -InstallRoot $patchRoot `
        -GitHubApiBaseUrl $server.Prefix -GitHubDownloadBaseUrl $server.Prefix `
        -SkipClientUpdate -SkipTesterToolsUpdate -SkipUmoMods 6>&1 | Out-String
    Assert-True -Condition (-not $secondPatchOutput.Contains("Downloading Fetcher Bardcraft")) `
        -Message "Second updater run redownloaded unchanged Bardcraft patch."
    Assert-True -Condition (-not $secondPatchOutput.Contains("Applying Fetcher Bardcraft")) `
        -Message "Second updater run reapplied unchanged Bardcraft patch."

    Set-Content -LiteralPath (Join-Path $bardRoot "fetcher-bardcraft-mp-patch.json") -Value "corrupt" -Encoding ASCII
    Remove-Item -LiteralPath (Join-Path $starMarkerRoot "fetcher-starwind-compat-patch.json") -Force
    $receiptOutput = & $migrationUpdater -InstallRoot $patchRoot `
        -GitHubApiBaseUrl $server.Prefix -GitHubDownloadBaseUrl $server.Prefix `
        -SkipClientUpdate -SkipTesterToolsUpdate -SkipUmoMods 6>&1 | Out-String
    Assert-True -Condition ($receiptOutput.Contains("Applying Fetcher Bardcraft")) `
        -Message "Corrupt Bardcraft receipt did not trigger reapplication."
    Assert-True -Condition ($receiptOutput.Contains("Applying Fetcher Starwind")) `
        -Message "Missing Starwind marker did not trigger reapplication."

    # Client release lookup remains isolated to Fetcher-Simulator. The managed
    # inventory, rather than the retired channel marker, identifies a valid install.
    $clientRoot = Join-Path $workRoot "client-routing"
    New-ClientRoot -Path $clientRoot
    $oldClientCommit = "b" * 40
    $clientCommit = "d" * 40
    Set-Content -LiteralPath (Join-Path $clientRoot "CI-ID.txt") -Value "Commit $oldClientCommit" -Encoding ASCII
    [ordered]@{ schemaVersion = 1; channel = "test" } | ConvertTo-Json |
        Set-Content -LiteralPath (Join-Path $clientRoot "fetcher-client-channel.json") -Encoding UTF8
    Write-ClientInventory -Root $clientRoot -Commit $oldClientCommit
    $clientArchive = Join-Path $workRoot "fetcher-simulator.zip"
    New-ClientPackage -Path $clientArchive -Commit $clientCommit
    $clientDigest = Get-Sha256 -Path $clientArchive
    [ordered]@{
        schemaVersion = 1
        client = [ordered]@{
            commit = $oldClientCommit
            releaseTag = "Fetcher-Simulator"
            assetName = "fetcher-simulator.zip"
            assetDigest = "sha256:$clientDigest"
        }
        patches = [ordered]@{}
    } | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $clientRoot "fetcher-update-state.json") -Encoding UTF8
    Add-ReleaseRoute -Routes $routes -Repository "Fetcher-Simulator/Fetcher-Simulator" `
        -Tag "Fetcher-Simulator" -AssetName "fetcher-simulator.zip" -AssetPath $clientArchive `
        -TargetCommit $clientCommit
    Set-TestRoutes -Path $routesPath -Routes $routes
    Set-Content -LiteralPath $logPath -Value "" -Encoding UTF8
    $clientOutput = & $migrationUpdater -InstallRoot $clientRoot `
        -GitHubApiBaseUrl $server.Prefix -GitHubDownloadBaseUrl $server.Prefix `
        -SkipTesterToolsUpdate -SkipUmoMods -SkipModPatches 6>&1 | Out-String
    $clientRequests = Get-Content -LiteralPath $logPath -Raw
    Assert-True -Condition ($clientRequests.Contains("/repos/Fetcher-Simulator/Fetcher-Simulator/releases/tags/Fetcher-Simulator")) `
        -Message "Client release did not resolve against Fetcher-Simulator/Fetcher-Simulator."
    Assert-True -Condition (-not (Test-Path -LiteralPath (Join-Path $clientRoot "fetcher-client-channel.json"))) `
        -Message "Client update did not remove the retired channel marker."
    Assert-True -Condition ((Get-Content -LiteralPath (Join-Path $clientRoot "client-probe.txt") -Raw).Trim() -eq "refreshed") `
        -Message "Changed client inventory did not trigger a complete client refresh."

    Set-Content -LiteralPath $logPath -Value "" -Encoding UTF8
    $currentClientOutput = & $migrationUpdater -InstallRoot $clientRoot `
        -GitHubApiBaseUrl $server.Prefix -GitHubDownloadBaseUrl $server.Prefix `
        -SkipTesterToolsUpdate -SkipUmoMods -SkipModPatches 6>&1 | Out-String
    $currentClientRequests = Get-Content -LiteralPath $logPath -Raw
    Assert-True -Condition ($currentClientOutput.Contains("Client is current at commit $clientCommit.")) `
        -Message "Valid installed inventory unexpectedly triggered a client refresh."
    Assert-True -Condition (-not $currentClientRequests.Contains("/releases/download/Fetcher-Simulator/fetcher-simulator.zip")) `
        -Message "Current client inventory redownloaded the client archive."

    Remove-Item -LiteralPath (Join-Path $clientRoot "fetcher-client-files.json") -Force
    Set-Content -LiteralPath (Join-Path $clientRoot "client-probe.txt") -Value "corrupt" -Encoding ASCII
    Set-Content -LiteralPath $logPath -Value "" -Encoding UTF8
    & $migrationUpdater -InstallRoot $clientRoot `
        -GitHubApiBaseUrl $server.Prefix -GitHubDownloadBaseUrl $server.Prefix `
        -SkipTesterToolsUpdate -SkipUmoMods -SkipModPatches | Out-Null
    $missingInventoryRequests = Get-Content -LiteralPath $logPath -Raw
    Assert-True -Condition ($missingInventoryRequests.Contains("/releases/download/Fetcher-Simulator/fetcher-simulator.zip")) `
        -Message "Missing installed inventory did not force a complete client refresh."
    Assert-True -Condition ((Get-Content -LiteralPath (Join-Path $clientRoot "client-probe.txt") -Raw).Trim() -eq "refreshed") `
        -Message "Forced client refresh did not restore managed files."
}
finally {
    if ($null -ne $server) {
        Stop-TestServer -Server $server
    }
    if (Test-Path -LiteralPath $workRoot -PathType Container) {
        Remove-Item -LiteralPath $workRoot -Recurse -Force
    }
}

Write-Host "Fetcher updater integration tests passed."
