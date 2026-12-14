[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string]$StagingDirectory,

    [Parameter(Mandatory = $true)]
    [string]$Commit,

    [Parameter(Mandatory = $true)]
    [string]$OutputDirectory
)

$ErrorActionPreference = 'Stop'

function Get-RelativeFilePaths {
    param([Parameter(Mandatory = $true)][string]$Root)

    $rootPath = [IO.Path]::GetFullPath($Root).TrimEnd('\', '/')
    return @(
        Get-ChildItem -LiteralPath $rootPath -Recurse -File |
            ForEach-Object { $_.FullName.Substring($rootPath.Length + 1).Replace('\', '/') }
    )
}

function Assert-AllowedPreviewPath {
    param([Parameter(Mandatory = $true)][string]$Path)

    $fixedPaths = @(
        'BootstrapForge.exe',
        'README.txt',
        'RUN-ALL-TESTS.txt',
        'SHA256SUMS.txt',
        'bin/Release/BootstrapForgeCLI.exe',
        'client-package/Release/BootstrapForge.Client.exe',
        'client-package/Release/qt.conf',
        'Q23-WORKFLOW-COMMIT.txt'
    )
    if ($fixedPaths -ccontains $Path -or
        $Path -cmatch '^client-package/Release/(?:[^/]+/)*[^/]+\.dll$') {
        return
    }
    throw "Release preview contains a forbidden or unexpected file: $Path"
}

if ($Commit -cnotmatch '^[0-9a-f]{40}$') {
    throw 'Commit must be the full lowercase 40-character workflow SHA.'
}
if (-not (Test-Path -LiteralPath $StagingDirectory -PathType Container)) {
    throw "Staging directory does not exist: $StagingDirectory"
}
$stageRoot = (Resolve-Path -LiteralPath $StagingDirectory).Path.TrimEnd('\', '/')
$outputRoot = [IO.Path]::GetFullPath($OutputDirectory).TrimEnd('\', '/')
if ([string]::Equals($stageRoot, $outputRoot, [StringComparison]::OrdinalIgnoreCase) -or
    $outputRoot.StartsWith($stageRoot + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase) -or
    $stageRoot.StartsWith($outputRoot + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)) {
    throw 'OutputDirectory and StagingDirectory must be separate trees.'
}
if (Test-Path -LiteralPath $outputRoot) {
    throw "OutputDirectory already exists; refusing to overwrite it: $outputRoot"
}

$markerPath = Join-Path $stageRoot 'Q23-WORKFLOW-COMMIT.txt'
if (-not (Test-Path -LiteralPath $markerPath -PathType Leaf)) {
    throw 'The staged payload is missing its workflow commit marker.'
}
$stagedCommit = (Get-Content -LiteralPath $markerPath -Raw).Trim()
if ($stagedCommit -cne $Commit) {
    throw "Staged payload commit $stagedCommit does not match workflow commit $Commit."
}

$allPaths = @(Get-RelativeFilePaths -Root $stageRoot)
foreach ($path in $allPaths) {
    Assert-AllowedPreviewPath -Path $path
}

$requiredPaths = @(
    'BootstrapForge.exe',
    'README.txt',
    'RUN-ALL-TESTS.txt',
    'SHA256SUMS.txt',
    'bin/Release/BootstrapForgeCLI.exe',
    'client-package/Release/BootstrapForge.Client.exe',
    'client-package/Release/qt.conf',
    'client-package/Release/Qt6Core.dll',
    'client-package/Release/Qt6Gui.dll',
    'client-package/Release/Qt6Widgets.dll',
    'client-package/Release/platforms/qwindows.dll',
    'Q23-WORKFLOW-COMMIT.txt'
)
foreach ($requiredPath in $requiredPaths) {
    if ($allPaths -cnotcontains $requiredPath) {
        throw "Release preview is missing a required file: $requiredPath"
    }
}
$clientDlls = @($allPaths | Where-Object { $_ -cmatch '^client-package/Release/(?:[^/]+/)*[^/]+\.dll$' })
if ($clientDlls.Count -lt 5 -or $clientDlls.Count -gt 128) {
    throw "Unexpected Qt/client DLL count: $($clientDlls.Count)"
}

$manifestPath = Join-Path $stageRoot 'SHA256SUMS.txt'
$manifestMap = @{}
$manifestLines = [IO.File]::ReadAllLines($manifestPath)
foreach ($line in $manifestLines) {
    if ($line -cnotmatch '^([0-9a-f]{64})  (.+)$') {
        throw 'Staged SHA256SUMS.txt contains a malformed line.'
    }
    $expectedHash = $Matches[1]
    $relativePath = $Matches[2].Replace('\', '/')
    if ($relativePath.StartsWith('/') -or $relativePath.Contains(':') -or
        $relativePath -cmatch '(^|/)\.\.?(/|$)' -or
        $relativePath -ceq 'SHA256SUMS.txt' -or
        $relativePath -ceq 'Q23-WORKFLOW-COMMIT.txt' -or
        $manifestMap.ContainsKey($relativePath)) {
        throw "Staged SHA256SUMS.txt contains an unsafe or duplicate path: $relativePath"
    }
    $filePath = Join-Path $stageRoot ($relativePath.Replace('/', [IO.Path]::DirectorySeparatorChar))
    if (-not (Test-Path -LiteralPath $filePath -PathType Leaf)) {
        throw "Staged checksum refers to a missing file: $relativePath"
    }
    $actualHash = (Get-FileHash -LiteralPath $filePath -Algorithm SHA256).Hash.ToLowerInvariant()
    if ($actualHash -cne $expectedHash) {
        throw "Staged checksum mismatch: $relativePath"
    }
    $manifestMap[$relativePath] = $expectedHash
}
$stagedPaths = @(
    $allPaths |
        Where-Object { $_ -cne 'SHA256SUMS.txt' -and $_ -cne 'Q23-WORKFLOW-COMMIT.txt' } |
        Sort-Object -CaseSensitive
)
$manifestPaths = @($manifestMap.Keys | Sort-Object -CaseSensitive)
$pathDelta = @(Compare-Object -ReferenceObject $stagedPaths -DifferenceObject $manifestPaths -CaseSensitive)
if ($pathDelta.Count -ne 0 -or $stagedPaths.Count -ne $manifestPaths.Count) {
    throw 'Staged SHA256SUMS.txt does not cover the exact payload file set.'
}

Add-Type -AssemblyName System.IO.Compression.FileSystem
$version = $Commit.Substring(0, 12)
$archiveName = "BootstrapForge-preview-$version.zip"
$checksumName = "$archiveName.sha256"

New-Item -ItemType Directory -Path $outputRoot -Force | Out-Null
try {
    Remove-Item -LiteralPath $markerPath -Force
    $sourceCommitPath = Join-Path $stageRoot 'SOURCE-COMMIT.txt'
    [IO.File]::WriteAllText($sourceCommitPath, $Commit + [Environment]::NewLine, [Text.UTF8Encoding]::new($false))

    $finalPaths = @(
        Get-RelativeFilePaths -Root $stageRoot |
            Where-Object { $_ -cne 'SHA256SUMS.txt' } |
            Sort-Object -CaseSensitive
    )
    $checksumLines = @(
        foreach ($relativePath in $finalPaths) {
            $filePath = Join-Path $stageRoot ($relativePath.Replace('/', [IO.Path]::DirectorySeparatorChar))
            $hash = (Get-FileHash -LiteralPath $filePath -Algorithm SHA256).Hash.ToLowerInvariant()
            "$hash  $relativePath"
        }
    )
    [IO.File]::WriteAllLines($manifestPath, [string[]]$checksumLines, [Text.UTF8Encoding]::new($false))

    $finalPaths = @((Get-RelativeFilePaths -Root $stageRoot) | Sort-Object -CaseSensitive)
    $archivePath = Join-Path $outputRoot $archiveName
    [IO.Compression.ZipFile]::CreateFromDirectory(
        $stageRoot,
        $archivePath,
        [IO.Compression.CompressionLevel]::Optimal,
        $false
    )

    $zip = [IO.Compression.ZipFile]::OpenRead($archivePath)
    try {
        $archivePaths = @(
            $zip.Entries |
                Where-Object { -not $_.FullName.EndsWith('/') } |
                ForEach-Object { $_.FullName.Replace('\', '/') } |
                Sort-Object -CaseSensitive
        )
    }
    finally {
        $zip.Dispose()
    }
    $archiveDelta = @(Compare-Object -ReferenceObject $finalPaths -DifferenceObject $archivePaths -CaseSensitive)
    if ($archiveDelta.Count -ne 0 -or $finalPaths.Count -ne $archivePaths.Count) {
        throw 'Release preview ZIP does not contain the exact audited staged file set.'
    }

    $archiveHash = (Get-FileHash -LiteralPath $archivePath -Algorithm SHA256).Hash.ToLowerInvariant()
    $checksumPath = Join-Path $outputRoot $checksumName
    [IO.File]::WriteAllText(
        $checksumPath,
        "$archiveHash  $archiveName" + [Environment]::NewLine,
        [Text.UTF8Encoding]::new($false)
    )

    [pscustomobject]@{
        Commit = $Commit
        Version = $version
        ArchivePath = $archivePath
        ChecksumPath = $checksumPath
        Sha256 = $archiveHash
        EntryCount = $archivePaths.Count
        ClientDllCount = $clientDlls.Count
        IncludesQtRuntime = $true
        IncludesDeveloperRuntime = $false
        IncludesVcRedistributableInstaller = $false
    }
}
catch {
    if (Test-Path -LiteralPath $outputRoot -PathType Container) {
        Remove-Item -LiteralPath $outputRoot -Recurse -Force
    }
    throw
}
