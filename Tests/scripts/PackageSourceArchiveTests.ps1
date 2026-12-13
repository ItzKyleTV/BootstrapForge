[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string]$RepositoryRoot
)
$ErrorActionPreference = 'Stop'

function Assert-True {
    param([Parameter(Mandatory = $true)][bool]$Condition, [Parameter(Mandatory = $true)][string]$Message)
    if (-not $Condition) { throw $Message }
}
function Write-Utf8NoBom {
    param([Parameter(Mandatory = $true)][string]$Path, [Parameter(Mandatory = $true)][string]$Text)
    $parent = Split-Path -Parent $Path
    if (-not (Test-Path -LiteralPath $parent -PathType Container)) { New-Item -ItemType Directory -Path $parent -Force | Out-Null }
    [System.IO.File]::WriteAllText($Path, $Text, [System.Text.UTF8Encoding]::new($false))
}
function Invoke-FixtureGit {
    param([Parameter(Mandatory = $true)][string]$FixtureRepository, [Parameter(Mandatory = $true)][string[]]$Arguments)
    $output = @(& git -C $FixtureRepository @Arguments 2>&1)
    $exitCode = $LASTEXITCODE
    if ($exitCode -ne 0) { throw "Fixture git $($Arguments -join ' ') failed with exit code $exitCode. $($output -join [Environment]::NewLine)" }
    return $output
}
function Assert-PackagingRefusal {
    param(
        [Parameter(Mandatory = $true)][string]$FixtureRepository,
        [Parameter(Mandatory = $true)][string]$PackagerPath,
        [Parameter(Mandatory = $true)][string]$OutputPath,
        [Parameter(Mandatory = $true)][string]$ExpectedMessage
    )
    $commitOutput = @(Invoke-FixtureGit -FixtureRepository $FixtureRepository -Arguments @('rev-parse', 'HEAD'))
    $commit = ([string]$commitOutput[0]).Trim()
    $refused = $false
    try {
        & $PackagerPath -RepositoryRoot $FixtureRepository -Commit $commit -OutputDirectory $OutputPath | Out-Null
    }
    catch {
        if ($_.Exception.Message -like "*$ExpectedMessage*") { $refused = $true } else { throw }
    }
    Assert-True -Condition $refused -Message "Packager did not reject $ExpectedMessage."
    Assert-True -Condition (-not (Test-Path -LiteralPath $OutputPath)) -Message 'Rejected package attempt created an output directory.'
}

$resolvedRepositoryRoot = (Resolve-Path -LiteralPath $RepositoryRoot).Path
$packagerPath = Join-Path $resolvedRepositoryRoot 'Scripts\Package-SourceArchive.ps1'
if (-not (Test-Path -LiteralPath $packagerPath -PathType Leaf)) { throw "Package script not found: $packagerPath" }

$fixtureRoot = Join-Path ([System.IO.Path]::GetTempPath()) ("BootstrapForge source package test " + [guid]::NewGuid().ToString('N'))
$fixtureRepository = Join-Path $fixtureRoot 'fixture repository with spaces'
$outputDirectory = Join-Path $fixtureRoot 'source artifacts with spaces'
$completed = $false
try {
    New-Item -ItemType Directory -Path $fixtureRepository -Force | Out-Null
    [void](Invoke-FixtureGit -FixtureRepository $fixtureRepository -Arguments @('init', '--quiet'))
    [void](Invoke-FixtureGit -FixtureRepository $fixtureRepository -Arguments @('config', 'user.name', 'Package Test'))
    [void](Invoke-FixtureGit -FixtureRepository $fixtureRepository -Arguments @('config', 'user.email', 'package-test@example.invalid'))
    [void](Invoke-FixtureGit -FixtureRepository $fixtureRepository -Arguments @('config', 'core.autocrlf', 'false'))

    Write-Utf8NoBom -Path (Join-Path $fixtureRepository 'CMakeLists.txt') -Text "cmake_minimum_required(VERSION 3.28)`nproject(PackageFixture LANGUAGES CXX)`n"
    Write-Utf8NoBom -Path (Join-Path $fixtureRepository 'README.md') -Text "# Fixture`n"
    Write-Utf8NoBom -Path (Join-Path $fixtureRepository 'BUILD-AND-RUN.txt') -Text "Build instructions`n"
    Write-Utf8NoBom -Path (Join-Path $fixtureRepository 'CMakePresets.json') -Text '{"version":6}'
    Write-Utf8NoBom -Path (Join-Path $fixtureRepository 'src\main.cpp') -Text 'int main() { return 0; }'
    Write-Utf8NoBom -Path (Join-Path $fixtureRepository 'CMakeUserPresets.json') -Text '{"version":6,"configurePresets":[{"name":"developer-only"}]}'
    Write-Utf8NoBom -Path (Join-Path $fixtureRepository 'build\CMakeCache.txt') -Text 'generated cache'
    Write-Utf8NoBom -Path (Join-Path $fixtureRepository '.vs\BootstrapForge.sln') -Text 'generated solution'
    Write-Utf8NoBom -Path (Join-Path $fixtureRepository 'bin\BootstrapForge.exe') -Text 'generated executable'

    [void](Invoke-FixtureGit -FixtureRepository $fixtureRepository -Arguments @('add', '--', 'CMakeLists.txt', 'README.md', 'BUILD-AND-RUN.txt', 'CMakePresets.json', 'src/main.cpp'))
    [void](Invoke-FixtureGit -FixtureRepository $fixtureRepository -Arguments @('commit', '--quiet', '-m', 'source fixture'))
    $commitOutput = @(Invoke-FixtureGit -FixtureRepository $fixtureRepository -Arguments @('rev-parse', 'HEAD'))
    $commit = ([string]$commitOutput[0]).Trim()

    $expectedFiles = @('BUILD-AND-RUN.txt', 'CMakeLists.txt', 'CMakePresets.json', 'README.md', 'src/main.cpp')
    $packageResult = & $packagerPath -RepositoryRoot $fixtureRepository -Commit $commit -OutputDirectory $outputDirectory
    $archiveName = "BootstrapForge-source-$($commit.Substring(0, 12)).zip"
    $archivePath = Join-Path $outputDirectory $archiveName
    $checksumPath = "$archivePath.sha256"

    Assert-True -Condition (Test-Path -LiteralPath $archivePath -PathType Leaf) -Message 'Versioned source ZIP was not created.'
    Assert-True -Condition (Test-Path -LiteralPath $checksumPath -PathType Leaf) -Message 'SHA-256 manifest was not created.'
    Assert-True -Condition ($packageResult.Commit -eq $commit) -Message 'Package did not bind to the requested commit.'
    Assert-True -Condition ($packageResult.TrackedFileCount -eq $expectedFiles.Count) -Message 'Package tracked-file count differs from fixture.'

    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $zip = [System.IO.Compression.ZipFile]::OpenRead($archivePath)
    try {
        $prefix = "BootstrapForge-source-$($commit.Substring(0, 12))/"
        $entries = @($zip.Entries | Where-Object { -not $_.FullName.EndsWith('/') })
        Assert-True -Condition ($entries.Count -eq $expectedFiles.Count) -Message 'ZIP contains an unexpected number of files.'
        $actualFiles = @(
            $entries |
                ForEach-Object {
                    Assert-True -Condition $_.FullName.StartsWith($prefix, [System.StringComparison]::Ordinal) -Message "Unexpected ZIP root: $($_.FullName)"
                    $_.FullName.Substring($prefix.Length)
                } |
                Sort-Object -CaseSensitive
        )
        $sortedExpected = @($expectedFiles | Sort-Object -CaseSensitive)
        $delta = @(Compare-Object -ReferenceObject $sortedExpected -DifferenceObject $actualFiles -CaseSensitive)
        Assert-True -Condition ($delta.Count -eq 0) -Message "ZIP entries differ from tracked fixture source: $($delta -join ', ')"
        Assert-True -Condition ($actualFiles -notcontains 'CMakeUserPresets.json') -Message 'Developer CMakeUserPresets.json leaked into the source ZIP.'
        Assert-True -Condition (@($actualFiles | Where-Object { $_ -match '(^|/)(build|out|\.vs|CMakeFiles|Testing|bin)(/|$)' }).Count -eq 0) -Message 'Generated build state leaked into the source ZIP.'
        Assert-True -Condition (@($actualFiles | Where-Object { $_ -match '\.(exe|dll|lib|obj|pdb|pch|ilk|msi|msix|appx)$' }).Count -eq 0) -Message 'Compiled binary leaked into the source ZIP.'
    }
    finally { $zip.Dispose() }

    $checksumLine = (Get-Content -LiteralPath $checksumPath -Raw).Trim()
    if ($checksumLine -notmatch '^([0-9a-f]{64})  (.+)$') { throw 'SHA-256 manifest does not use the expected checksum format.' }
    $expectedHash = $Matches[1]
    $manifestName = $Matches[2]
    $actualHash = (Get-FileHash -LiteralPath $archivePath -Algorithm SHA256).Hash.ToLowerInvariant()
    Assert-True -Condition ($manifestName -eq $archiveName) -Message 'Checksum manifest names the wrong archive.'
    Assert-True -Condition ($expectedHash -eq $actualHash) -Message 'Checksum manifest does not match the archive bytes.'

    [void](Invoke-FixtureGit -FixtureRepository $fixtureRepository -Arguments @('add', '--', 'CMakeUserPresets.json'))
    [void](Invoke-FixtureGit -FixtureRepository $fixtureRepository -Arguments @('commit', '--quiet', '-m', 'tracked developer preset'))
    Assert-PackagingRefusal -FixtureRepository $fixtureRepository -PackagerPath $packagerPath -OutputPath (Join-Path $fixtureRoot 'reject developer preset') -ExpectedMessage 'CMakeUserPresets.json'

    [void](Invoke-FixtureGit -FixtureRepository $fixtureRepository -Arguments @('rm', '--quiet', '--', 'CMakeUserPresets.json'))
    [void](Invoke-FixtureGit -FixtureRepository $fixtureRepository -Arguments @('add', '--', 'build/CMakeCache.txt'))
    [void](Invoke-FixtureGit -FixtureRepository $fixtureRepository -Arguments @('commit', '--quiet', '-m', 'tracked generated build state'))
    Assert-PackagingRefusal -FixtureRepository $fixtureRepository -PackagerPath $packagerPath -OutputPath (Join-Path $fixtureRoot 'reject generated build state') -ExpectedMessage 'build/CMakeCache.txt'

    [void](Invoke-FixtureGit -FixtureRepository $fixtureRepository -Arguments @('rm', '--quiet', '--', 'build/CMakeCache.txt'))
    [void](Invoke-FixtureGit -FixtureRepository $fixtureRepository -Arguments @('add', '--', 'bin/BootstrapForge.exe'))
    [void](Invoke-FixtureGit -FixtureRepository $fixtureRepository -Arguments @('commit', '--quiet', '-m', 'tracked compiled binary'))
    Assert-PackagingRefusal -FixtureRepository $fixtureRepository -PackagerPath $packagerPath -OutputPath (Join-Path $fixtureRoot 'reject compiled binary') -ExpectedMessage 'bin/BootstrapForge.exe'

    $completed = $true
    [pscustomobject]@{
        Result = 'passed'
        SourceEntries = $expectedFiles.Count
        VersionedArchive = $archiveName
        ChecksumsVerified = $true
        UntrackedBuildStateExcluded = $true
        TrackedDeveloperPresetRejected = $true
        TrackedGeneratedBuildStateRejected = $true
        TrackedBinaryRejected = $true
        PathsWithSpacesCovered = $true
    }
}
catch {
    throw "Package source archive test failed. Fixture preserved at '$fixtureRoot'. $($_.Exception.Message)"
}
finally {
    if ($completed -and (Test-Path -LiteralPath $fixtureRoot -PathType Container)) {
        Remove-Item -LiteralPath $fixtureRoot -Recurse -Force
    }
}
