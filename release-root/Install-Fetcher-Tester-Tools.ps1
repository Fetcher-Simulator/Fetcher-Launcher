[CmdletBinding()]
param(
    [string] $InstallRoot = "",
    [Alias("Repository")]
    [string] $TesterToolsRepository = "Fetcher-Simulator/Fetcher-Launcher",
    [string] $ReleaseTag = "fetcher-tester-tools",
    [string] $AssetName = "fetcher-tester-tools.zip",
    [string] $GitHubApiBaseUrl = "https://api.github.com",
    [string] $GitHubDownloadBaseUrl = "https://github.com",
    [string] $ToolsArchivePath = "",
    [string] $ClientModBundleRepository = "Fetcher-Simulator/Fetcher-Launcher",
    [string] $ClientModBundleReleaseTag = "openmw-client-mods-mp-clients",
    [string] $ClientModBundleAssetName = "openmw-client-mods.zip",
    [string] $ClientModBundleArchivePath = "",
    [switch] $SkipClientModBundle,
    [switch] $QuickCheck,
    [switch] $SkipUpdater
)

$ErrorActionPreference = "Stop"
Set-StrictMode -Version Latest
$headers = @{ "User-Agent" = "Fetcher-Tester-Tools-Bootstrap" }
$scriptDirectory = $PSScriptRoot

function Select-InstallRoot {
    if (-not [string]::IsNullOrWhiteSpace($InstallRoot)) {
        return (Resolve-Path -LiteralPath $InstallRoot).Path
    }

    if (Test-Path -LiteralPath (Join-Path $scriptDirectory "openmw.exe") -PathType Leaf) {
        return (Resolve-Path -LiteralPath $scriptDirectory).Path
    }

    Add-Type -AssemblyName System.Windows.Forms
    $dialog = New-Object System.Windows.Forms.FolderBrowserDialog
    $dialog.Description = "Select your Fetcher Simulator folder (the folder containing openmw.exe)."
    $dialog.ShowNewFolderButton = $false
    if ($dialog.ShowDialog() -ne [System.Windows.Forms.DialogResult]::OK) {
        throw "No Fetcher Simulator folder was selected."
    }
    return (Resolve-Path -LiteralPath $dialog.SelectedPath).Path
}

function ConvertTo-SafeRelativePath {
    param([Parameter(Mandatory = $true)][string] $Path)

    if ([IO.Path]::IsPathRooted($Path)) {
        throw "Tester tools archive contains an absolute path: $Path"
    }
    $normalized = $Path.Replace("\", "/").TrimStart("/")
    $segments = @($normalized.Split("/", [StringSplitOptions]::RemoveEmptyEntries))
    if ($segments.Count -eq 0 -or $normalized.Contains(":")) {
        throw "Tester tools archive contains an invalid path: $Path"
    }
    foreach ($segment in $segments) {
        if ($segment -eq "." -or $segment -eq "..") {
            throw "Tester tools archive path escapes the install root: $Path"
        }
    }
    return ($segments -join "/")
}

function Test-TesterToolOptional {
    param([Parameter(Mandatory = $true)] $Record)

    $property = $Record.PSObject.Properties["optional"]
    return $null -ne $property -and [bool]$property.Value
}

function Write-OptionalTesterToolWarning {
    param(
        [Parameter(Mandatory = $true)][string] $RelativePath,
        [string] $Details = ""
    )

    if ($RelativePath.Equals("FetcherLauncher.exe", [StringComparison]::OrdinalIgnoreCase)) {
        Write-Warning "FetcherLauncher.exe was blocked, removed, or could not be read. Windows Security or another antivirus product may have quarantined the optional GUI launcher. Tester tools will continue installing; use Update-Fetcher-Simulator.bat (or Update-Fetcher-Simulator.ps1) until the launcher is restored. Do not disable antivirus; check its protection history for the detection."
    }
    else {
        Write-Warning "Optional tester tool is unavailable and will be skipped: $RelativePath"
    }
    if (-not [string]::IsNullOrWhiteSpace($Details)) {
        Write-Warning "  $Details"
    }
}
function Test-GitHubApiRateLimitFailure {
    param([Parameter(Mandatory = $true)] $ErrorRecord)

    $text = ($ErrorRecord | Out-String)
    if ($text -match "(?i)API rate limit exceeded" -or $text -match "(?i)rate limit exceeded") {
        return $true
    }
    try {
        $statusCode = [int]$ErrorRecord.Exception.Response.StatusCode
        if ($statusCode -eq 403 -or $statusCode -eq 429) {
            return $true
        }
    }
    catch {
    }
    return $false
}

function Test-InstalledTesterToolsManifest {
    param([Parameter(Mandatory = $true)][string] $Root)

    $manifestPath = Join-Path $Root "fetcher-tester-tools.json"
    if (-not (Test-Path -LiteralPath $manifestPath -PathType Leaf)) {
        return $false
    }

    try {
        $manifest = Get-Content -Raw -LiteralPath $manifestPath | ConvertFrom-Json
        if ([int]$manifest.schemaVersion -ne 1 -or
            [string]$manifest.channel -ne "fetcher-simulator-test" -or
            [string]$manifest.sourceCommit -notmatch "^[0-9a-fA-F]{40}$" -or
            $null -eq $manifest.PSObject.Properties["files"] -or
            @($manifest.files).Count -eq 0) {
            return $false
        }

        foreach ($record in @($manifest.files | ForEach-Object { $_ })) {
            $relativePath = ConvertTo-SafeRelativePath -Path ([string]$record.path)
            if ($relativePath.Equals("fetcher-tester-tools.json", [StringComparison]::OrdinalIgnoreCase) -or
                [int64]$record.size -lt 0 -or
                [string]$record.sha256 -notmatch "^[0-9a-fA-F]{64}$") {
                return $false
            }

            $installedPath = Join-Path $Root $relativePath.Replace("/", "\")
            $optional = Test-TesterToolOptional -Record $record
            if (-not (Test-Path -LiteralPath $installedPath -PathType Leaf)) {
                if ($optional) { continue }
                return $false
            }
            try {
                $installedItem = Get-Item -LiteralPath $installedPath
                if ($installedItem.Length -ne [int64]$record.size) { return $false }
                $installedHash = (Get-FileHash -LiteralPath $installedPath -Algorithm SHA256).Hash.ToLowerInvariant()
                if ($installedHash -ne ([string]$record.sha256).ToLowerInvariant()) { return $false }
            }
            catch {
                if ($optional) { continue }
                return $false
            }
        }
        return $true
    }
    catch {
        return $false
    }
}

function New-VerifiedInstalledTesterToolsArchive {
    param(
        [Parameter(Mandatory = $true)][string] $Root,
        [Parameter(Mandatory = $true)][string] $DestinationPath,
        [Parameter(Mandatory = $true)][string] $StageRoot
    )

    $manifestPath = Join-Path $Root "fetcher-tester-tools.json"
    $manifest = Get-Content -Raw -LiteralPath $manifestPath | ConvertFrom-Json
    New-Item -ItemType Directory -Force -Path $StageRoot | Out-Null
    Copy-Item -LiteralPath $manifestPath -Destination (Join-Path $StageRoot "fetcher-tester-tools.json") -Force

    foreach ($record in @($manifest.files | ForEach-Object { $_ })) {
        $relativePath = ConvertTo-SafeRelativePath -Path ([string]$record.path)
        $source = Join-Path $Root $relativePath.Replace("/", "\")
        $destination = Join-Path $StageRoot $relativePath.Replace("/", "\")
        $optional = Test-TesterToolOptional -Record $record
        if (-not (Test-Path -LiteralPath $source -PathType Leaf)) {
            if ($optional) {
                Write-OptionalTesterToolWarning -RelativePath $relativePath -Details "The locally installed optional file is not available for the fallback archive."
                continue
            }
            throw "Required installed tester tool is missing: $relativePath"
        }
        New-Item -ItemType Directory -Force -Path (Split-Path -Parent $destination) | Out-Null
        try {
            Copy-Item -LiteralPath $source -Destination $destination -Force
        }
        catch {
            if ($optional) {
                Write-OptionalTesterToolWarning -RelativePath $relativePath -Details $_.Exception.Message
                continue
            }
            throw
        }
    }

    Compress-Archive -Path (Join-Path $StageRoot "*") -DestinationPath $DestinationPath -CompressionLevel Optimal
}

$root = Select-InstallRoot
if (-not (Test-Path -LiteralPath (Join-Path $root "openmw.exe") -PathType Leaf)) {
    throw "The selected folder does not contain openmw.exe: $root"
}

$workRoot = Join-Path ([IO.Path]::GetTempPath()) ("fetcher-tester-bootstrap-" + [Guid]::NewGuid().ToString("N"))
$archivePath = Join-Path $workRoot $AssetName
$extractRoot = Join-Path $workRoot "extract"
try {
    New-Item -ItemType Directory -Force -Path $extractRoot | Out-Null
    if ($ToolsArchivePath) {
        Copy-Item -LiteralPath $ToolsArchivePath -Destination $archivePath -Force
    }
    else {
        $encodedTag = [Uri]::EscapeDataString($ReleaseTag)
        $releaseUrl = "$($GitHubApiBaseUrl.TrimEnd('/'))/repos/$TesterToolsRepository/releases/tags/$encodedTag"
        $release = $null
        try {
            $release = Invoke-RestMethod -UseBasicParsing -Uri $releaseUrl -Headers $headers
        }
        catch {
            if ((Test-GitHubApiRateLimitFailure -ErrorRecord $_) -and (Test-InstalledTesterToolsManifest -Root $root)) {
                Write-Warning "GitHub API rate limit reached while checking tester tools. Reusing the locally verified tester tools and deferring the remote freshness check."
                New-VerifiedInstalledTesterToolsArchive -Root $root -DestinationPath $archivePath -StageRoot (Join-Path $workRoot "installed-tools")
            }
            else { throw }
        }
        if ($null -ne $release) {
        $asset = @($release.assets | Where-Object { [string]$_.name -eq $AssetName })
        if ($asset.Count -ne 1 -or [string]$asset[0].digest -notmatch "^sha256:([0-9a-fA-F]{64})$") {
            throw "The $ReleaseTag release does not contain one digest-backed $AssetName asset."
        }
        $expectedHash = $Matches[1].ToLowerInvariant()
        $downloadUrl = "$($GitHubDownloadBaseUrl.TrimEnd('/'))/$TesterToolsRepository/releases/download/$encodedTag/$([Uri]::EscapeDataString($AssetName))"
        Invoke-WebRequest -UseBasicParsing -Uri $downloadUrl -Headers $headers -OutFile $archivePath
        $actualHash = (Get-FileHash -LiteralPath $archivePath -Algorithm SHA256).Hash.ToLowerInvariant()
        if ($actualHash -ne $expectedHash) {
            throw "Tester tools checksum mismatch. Expected $expectedHash, got $actualHash."
        }
        }
    }

    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $zip = [IO.Compression.ZipFile]::OpenRead($archivePath)
    try {
        $archivePaths = New-Object 'System.Collections.Generic.HashSet[string]' ([StringComparer]::OrdinalIgnoreCase)
        foreach ($entry in $zip.Entries) {
            if (-not [string]::IsNullOrWhiteSpace($entry.FullName)) {
                $trimmedPath = $entry.FullName.TrimEnd("/", "\")
                if ([string]::IsNullOrWhiteSpace($trimmedPath)) {
                    continue
                }
                $relativePath = ConvertTo-SafeRelativePath -Path $trimmedPath
                if (-not $archivePaths.Add($relativePath)) {
                    throw "Tester tools archive contains a duplicate path: $relativePath"
                }
            }
        }
    }
    finally {
        $zip.Dispose()
    }
    Expand-Archive -LiteralPath $archivePath -DestinationPath $extractRoot

    $manifestPath = Join-Path $extractRoot "fetcher-tester-tools.json"
    if (-not (Test-Path -LiteralPath $manifestPath -PathType Leaf)) {
        throw "Tester tools archive does not contain fetcher-tester-tools.json."
    }
    $manifest = Get-Content -Raw -LiteralPath $manifestPath | ConvertFrom-Json
    if ([int]$manifest.schemaVersion -ne 1 -or
        [string]$manifest.channel -ne "fetcher-simulator-test" -or
        [string]$manifest.sourceCommit -notmatch "^[0-9a-fA-F]{40}$" -or
        $null -eq $manifest.PSObject.Properties["files"] -or
        @($manifest.files).Count -eq 0) {
        throw "Unsupported Fetcher tester tools manifest."
    }
    $manifestPaths = New-Object 'System.Collections.Generic.HashSet[string]' ([StringComparer]::OrdinalIgnoreCase)
    $optionalUnavailable = New-Object 'System.Collections.Generic.HashSet[string]' ([StringComparer]::OrdinalIgnoreCase)
    foreach ($record in @($manifest.files | ForEach-Object { $_ })) {
        $relativePath = ConvertTo-SafeRelativePath -Path ([string]$record.path)
        if ($relativePath.Equals("fetcher-tester-tools.json", [StringComparison]::OrdinalIgnoreCase) -or
            -not $manifestPaths.Add($relativePath)) {
            throw "Tester tools manifest contains a duplicate or reserved path: $relativePath"
        }
        $expectedHash = [string]$record.sha256
        if ([int64]$record.size -lt 0 -or $expectedHash -notmatch "^[0-9a-fA-F]{64}$") {
            throw "Tester tools manifest contains an invalid record: $relativePath"
        }
        $optional = Test-TesterToolOptional -Record $record
        $source = Join-Path $extractRoot $relativePath.Replace("/", "\")
        if (-not (Test-Path -LiteralPath $source -PathType Leaf)) {
            if ($optional) {
                [void]$optionalUnavailable.Add($relativePath)
                Write-OptionalTesterToolWarning -RelativePath $relativePath -Details "The file disappeared after extraction."
                continue
            }
            throw "Required tester tool is missing after extraction: $relativePath"
        }
        $sourceItem = Get-Item -LiteralPath $source
        if ($sourceItem.Length -ne [int64]$record.size) {
            throw "Tester tool failed manifest size validation: $relativePath"
        }
        try {
            $actualHash = (Get-FileHash -LiteralPath $source -Algorithm SHA256).Hash.ToLowerInvariant()
        }
        catch {
            if ($optional) {
                [void]$optionalUnavailable.Add($relativePath)
                Write-OptionalTesterToolWarning -RelativePath $relativePath -Details $_.Exception.Message
                continue
            }
            throw
        }
        if ($actualHash -ne $expectedHash.ToLowerInvariant()) {
            throw "Tester tool failed manifest hash validation: $relativePath"
        }
    }
    $payloadPaths = @(Get-ChildItem -LiteralPath $extractRoot -File -Recurse | ForEach-Object {
        $_.FullName.Substring($extractRoot.Length).TrimStart("\", "/").Replace("\", "/")
    } | Where-Object { -not $_.Equals("fetcher-tester-tools.json", [StringComparison]::OrdinalIgnoreCase) })
    foreach ($payloadPath in $payloadPaths) {
        if (-not $manifestPaths.Contains($payloadPath)) {
            throw "Tester tools archive contains an unmanifested payload: $payloadPath"
        }
    }
    foreach ($record in @($manifest.files | ForEach-Object { $_ })) {
        $relativePath = ConvertTo-SafeRelativePath -Path ([string]$record.path)
        if ($optionalUnavailable.Contains($relativePath)) { continue }
        $source = Join-Path $extractRoot $relativePath.Replace("/", "\")
        $destination = Join-Path $root $relativePath.Replace("/", "\")
        $optional = Test-TesterToolOptional -Record $record
        if (-not (Test-Path -LiteralPath $source -PathType Leaf)) {
            if ($optional) {
                Write-OptionalTesterToolWarning -RelativePath $relativePath -Details "The file became unavailable before installation."
                continue
            }
            throw "Required tester tool became unavailable before installation: $relativePath"
        }
        New-Item -ItemType Directory -Force -Path (Split-Path -Parent $destination) | Out-Null
        try {
            Copy-Item -LiteralPath $source -Destination $destination -Force
        }
        catch {
            if ($optional) {
                Write-OptionalTesterToolWarning -RelativePath $relativePath -Details $_.Exception.Message
                continue
            }
            throw
        }
    }
    Copy-Item -LiteralPath $manifestPath -Destination (Join-Path $root "fetcher-tester-tools.json") -Force
}
finally {
    if (Test-Path -LiteralPath $workRoot -PathType Container) {
        Remove-Item -LiteralPath $workRoot -Recurse -Force
    }
}

Write-Host "Fetcher tester tools installed to: $root"
if (-not $SkipClientModBundle) {
    $bundleInstaller = Join-Path $root "Install-Fetcher-Client-Mod-Bundle.ps1"
    if (-not (Test-Path -LiteralPath $bundleInstaller -PathType Leaf)) {
        throw "Fetcher client mod bundle installer was not found: $bundleInstaller"
    }
    $bundleParameters = @{
        InstallRoot = $root
        Repository = $ClientModBundleRepository
        ReleaseTag = $ClientModBundleReleaseTag
        AssetName = $ClientModBundleAssetName
        GitHubApiBaseUrl = $GitHubApiBaseUrl
        GitHubDownloadBaseUrl = $GitHubDownloadBaseUrl
        SkipIfCurrent = $QuickCheck
    }
    if (-not [string]::IsNullOrWhiteSpace($ClientModBundleArchivePath)) {
        $bundleParameters.BundleArchivePath = $ClientModBundleArchivePath
    }
    & $bundleInstaller @bundleParameters
    if (-not $?) {
        throw "Fetcher client mod bundle installation failed."
    }
}
$modCompatibilityScript = Join-Path $root "Apply-Fetcher-ZHI-Compatibility.ps1"
if (Test-Path -LiteralPath $modCompatibilityScript -PathType Leaf) {
    & $modCompatibilityScript -InstallRoot $root
    if (-not $?) {
        throw "Fetcher client mod compatibility fixes failed."
    }
}
$managedModCompatibilityScript = Join-Path $root "Apply-Fetcher-Mod-Compatibility.ps1"
if (Test-Path -LiteralPath $managedModCompatibilityScript -PathType Leaf) {
    & $managedModCompatibilityScript -InstallRoot $root
    if (-not $?) {
        throw "Fetcher managed mod compatibility patches failed."
    }
}
if (-not $SkipUpdater) {
    & (Join-Path $root "Update-Fetcher-Simulator.ps1") -InstallRoot $root
}
