[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string]$RepositoryRoot,

    [Parameter(Mandatory = $true)]
    [string]$Commit,

    [Parameter(Mandatory = $true)]
    [string]$OutputDirectory
)

$ErrorActionPreference = 'Stop'

function Invoke-GitLines {
    param([Parameter(Mandatory = $true)][string[]]$GitArguments)
    $output = @(& git -C $script:ResolvedRepositoryRoot @GitArguments 2>&1)
    $exitCode = $LASTEXITCODE
    if ($exitCode -ne 0) {
        $details = $output -join [Environment]::NewLine
        throw "git $($GitArguments -join ' ') failed with exit code $exitCode. $details"
    }
    return $output
}

if (-not (Test-Path -LiteralPath $RepositoryRoot -PathType Container)) {
    throw "Repository root does not exist: $RepositoryRoot"
}
$script:ResolvedRepositoryRoot = (Resolve-Path -LiteralPath $RepositoryRoot).Path

$resolvedCommitOutput = @(Invoke-GitLines -GitArguments @('rev-parse', '--verify', "$Commit^{commit}"))
if ($resolvedCommitOutput.Count -ne 1) {
    throw "Could not resolve the requested commit: $Commit"
}
$resolvedCommit = ([string]$resolvedCommitOutput[0]).Trim()
$headOutput = @(Invoke-GitLines -GitArguments @('rev-parse', 'HEAD'))
$currentHead = ([string]$headOutput[0]).Trim()
if ($currentHead -ne $resolvedCommit) {
    throw "Repository HEAD $currentHead does not match the requested workflow-tested commit $resolvedCommit."
}

$trackedPaths = @(Invoke-GitLines -GitArguments @('ls-tree', '-r', '--name-only', $resolvedCommit) |
    ForEach-Object { ([string]$_).TrimEnd([char]13) } |
    Where-Object { -not [string]::IsNullOrWhiteSpace($_) })
if ($trackedPaths.Count -eq 0) {
    throw "The requested commit contains no tracked source files: $resolvedCommit"
}
foreach ($requiredPath in @('CMakeLists.txt', 'README.md', 'BUILD-AND-RUN.txt')) {
    if ($trackedPaths -cnotcontains $requiredPath) {
        throw "The requested commit is missing required project file: $requiredPath"
    }
}

$generatedDirectoryPattern = '(^|/)(build|out|\.vs|CMakeFiles|Testing|client-package|client-bin|bin|obj)(/|$)'
$generatedFilePattern = '(^|/)(CMakeCache\.txt|CMakeConfigureLog\.yaml|CTestTestfile\.cmake|cmake_install\.cmake|ZERO_CHECK\.vcxproj|.*\.(sln|suo|vcxproj|vcxproj\.filters|vcxproj\.user|user|tlog|lastbuildstate))$'
$compiledFilePattern = '\.(exe|dll|lib|obj|pdb|pch|ilk|msi|msix|appx|zip|7z)$'
foreach ($path in $trackedPaths) {
    $fileName = [System.IO.Path]::GetFileName($path)
    if ($path -cmatch $generatedDirectoryPattern -or
        $path -cmatch $generatedFilePattern -or
        $fileName -ieq 'CMakeUserPresets.json' -or
        $path -cmatch $compiledFilePattern) {
        throw "Refusing to package generated state, developer presets, or compiled binaries tracked at: $path"
    }
}

$repositoryFullPath = [System.IO.Path]::GetFullPath($script:ResolvedRepositoryRoot).TrimEnd('\', '/')
$outputFullPath = [System.IO.Path]::GetFullPath($OutputDirectory)
$repositoryPrefix = $repositoryFullPath + [System.IO.Path]::DirectorySeparatorChar
if ($outputFullPath.StartsWith($repositoryPrefix, [System.StringComparison]::OrdinalIgnoreCase) -or
    $outputFullPath.Equals($repositoryFullPath, [System.StringComparison]::OrdinalIgnoreCase)) {
    throw 'OutputDirectory must be outside the source repository.'
}
if (Test-Path -LiteralPath $outputFullPath) {
    throw "OutputDirectory already exists; refusing to overwrite it: $outputFullPath"
}

$shortCommit = $resolvedCommit.Substring(0, 12)
$archiveName = "BootstrapForge-source-$shortCommit.zip"
$archivePrefix = "BootstrapForge-source-$shortCommit"
$archivePath = Join-Path $outputFullPath $archiveName
$checksumPath = "$archivePath.sha256"
New-Item -ItemType Directory -Path $outputFullPath -Force | Out-Null

$archiveArguments = @(
    '-C', $script:ResolvedRepositoryRoot,
    'archive',
    '--format=zip',
    "--prefix=$archivePrefix/",
    '-o', $archivePath,
    $resolvedCommit
)
$archiveOutput = @(& git @archiveArguments 2>&1)
$archiveExitCode = $LASTEXITCODE
if ($archiveExitCode -ne 0) {
    $details = $archiveOutput -join [Environment]::NewLine
    throw "git archive failed with exit code $archiveExitCode. $details"
}
if (-not (Test-Path -LiteralPath $archivePath -PathType Leaf)) {
    throw "git archive succeeded without creating the expected ZIP: $archivePath"
}

Add-Type -AssemblyName System.IO.Compression.FileSystem
$zip = [System.IO.Compression.ZipFile]::OpenRead($archivePath)
try {
    $entryPaths = @(
        $zip.Entries |
            Where-Object { -not $_.FullName.EndsWith('/') } |
            ForEach-Object {
                if (-not $_.FullName.StartsWith("$archivePrefix/", [System.StringComparison]::Ordinal)) {
                    throw "ZIP entry is outside the expected package root: $($_.FullName)"
                }
                $_.FullName.Substring($archivePrefix.Length + 1)
            }
    )
}
finally {
    $zip.Dispose()
}

$expectedPaths = @($trackedPaths | Sort-Object -CaseSensitive)
$actualPaths = @($entryPaths | Sort-Object -CaseSensitive)
$differences = @(Compare-Object -ReferenceObject $expectedPaths -DifferenceObject $actualPaths -CaseSensitive)
if ($differences.Count -ne 0 -or $expectedPaths.Count -ne $actualPaths.Count) {
    $details = $differences | ForEach-Object { "$($_.SideIndicator) $($_.InputObject)" }
    throw "ZIP entries do not match the tracked source tree exactly: $($details -join '; ')"
}

$archiveHash = (Get-FileHash -LiteralPath $archivePath -Algorithm SHA256).Hash.ToLowerInvariant()
$checksumText = "$archiveHash  $archiveName`n"
[System.IO.File]::WriteAllText($checksumPath, $checksumText, [System.Text.UTF8Encoding]::new($false))

[pscustomobject]@{
    Commit = $resolvedCommit
    Version = $shortCommit
    ArchivePath = $archivePath
    ChecksumPath = $checksumPath
    Sha256 = $archiveHash
    TrackedFileCount = $trackedPaths.Count
}
