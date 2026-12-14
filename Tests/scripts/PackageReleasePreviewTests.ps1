[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string]$RepositoryRoot
)

$ErrorActionPreference = 'Stop'
$packageScript = Join-Path (Resolve-Path -LiteralPath $RepositoryRoot).Path 'Scripts\Package-ReleasePreview.ps1'
if (-not (Test-Path -LiteralPath $packageScript -PathType Leaf)) {
    throw "Release preview package script not found: $packageScript"
}

$testRoot = Join-Path ([IO.Path]::GetTempPath()) ("BootstrapForge release preview tests with spaces " + [Guid]::NewGuid().ToString('N'))
$commit = 'a' * 40
$encoding = [Text.UTF8Encoding]::new($false)

function Write-FixtureFile {
    param(
        [Parameter(Mandatory = $true)][string]$Root,
        [Parameter(Mandatory = $true)][string]$RelativePath,
        [Parameter(Mandatory = $true)][string]$Text
    )
    $path = Join-Path $Root ($RelativePath.Replace('/', [IO.Path]::DirectorySeparatorChar))
    $parent = Split-Path -Parent $path
    New-Item -ItemType Directory -Path $parent -Force | Out-Null
    [IO.File]::WriteAllText($path, $Text, $encoding)
}

function Write-FixtureManifest {
    param([Parameter(Mandatory = $true)][string]$Root)

    $rootPath = (Resolve-Path -LiteralPath $Root).Path.TrimEnd('\', '/')
    $paths = @(
        Get-ChildItem -LiteralPath $rootPath -Recurse -File |
            Where-Object { $_.Name -cne 'SHA256SUMS.txt' -and $_.Name -cne 'Q23-WORKFLOW-COMMIT.txt' } |
            ForEach-Object { $_.FullName.Substring($rootPath.Length + 1).Replace('\', '/') } |
            Sort-Object -CaseSensitive
    )
    $lines = @(
        foreach ($relativePath in $paths) {
            $path = Join-Path $rootPath ($relativePath.Replace('/', [IO.Path]::DirectorySeparatorChar))
            $hash = (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant()
            "$hash  $relativePath"
        }
    )
    [IO.File]::WriteAllLines((Join-Path $rootPath 'SHA256SUMS.txt'), [string[]]$lines, $encoding)
}

function New-ValidFixture {
    param(
        [Parameter(Mandatory = $true)][string]$Root,
        [string]$MarkerCommit = $commit
    )
    New-Item -ItemType Directory -Path $Root -Force | Out-Null
    $files = [ordered]@{
        'BootstrapForge.exe' = 'launcher executable fixture'
        'README.txt' = 'Preview build fixture.'
        'RUN-ALL-TESTS.txt' = 'Install the Microsoft Visual C++ x64 Redistributable.'
        'bin/Release/BootstrapForgeCLI.exe' = 'CLI executable fixture'
        'client-package/Release/BootstrapForge.Client.exe' = 'Qt client executable fixture'
        'client-package/Release/qt.conf' = ("[Paths]" + [Environment]::NewLine + "Prefix=." + [Environment]::NewLine + "Plugins=." + [Environment]::NewLine)
        'client-package/Release/Qt6Core.dll' = 'Qt Core fixture'
        'client-package/Release/Qt6Gui.dll' = 'Qt Gui fixture'
        'client-package/Release/Qt6Widgets.dll' = 'Qt Widgets fixture'
        'client-package/Release/Qt6Network.dll' = 'Qt Network fixture'
        'client-package/Release/platforms/qwindows.dll' = 'Qt platform fixture'
        'client-package/Release/imageformats/qjpeg.dll' = 'Qt image plugin fixture'
    }
    foreach ($entry in $files.GetEnumerator()) {
        Write-FixtureFile -Root $Root -RelativePath $entry.Key -Text $entry.Value
    }
    Write-FixtureFile -Root $Root -RelativePath 'Q23-WORKFLOW-COMMIT.txt' -Text $MarkerCommit
    Write-FixtureManifest -Root $Root
}

function Assert-Refused {
    param(
        [Parameter(Mandatory = $true)][string]$Root,
        [Parameter(Mandatory = $true)][string]$Output,
        [Parameter(Mandatory = $true)][string]$ExpectedMessage
    )
    $refused = $false
    try {
        & $packageScript -StagingDirectory $Root -Commit $commit -OutputDirectory $Output | Out-Null
    }
    catch {
        if ($_.Exception.Message -like "*$ExpectedMessage*") {
            $refused = $true
        }
        else {
            throw
        }
    }
    if (-not $refused) {
        throw "Release preview packager did not reject $ExpectedMessage."
    }
    if (Test-Path -LiteralPath $Output) {
        throw "Rejected Release preview package attempt created output: $Output"
    }
}

New-Item -ItemType Directory -Path $testRoot -Force | Out-Null
try {
    $validStage = Join-Path $testRoot 'valid staged payload with spaces'
    $validOutput = Join-Path $testRoot 'valid output with spaces'
    New-ValidFixture -Root $validStage
    $result = & $packageScript -StagingDirectory $validStage -Commit $commit -OutputDirectory $validOutput
    $version = $commit.Substring(0, 12)
    $archiveName = "BootstrapForge-preview-$version.zip"
    $archivePath = Join-Path $validOutput $archiveName
    $checksumPath = "$archivePath.sha256"
    if (-not (Test-Path -LiteralPath $archivePath -PathType Leaf) -or
        -not (Test-Path -LiteralPath $checksumPath -PathType Leaf)) {
        throw 'Versioned Release preview ZIP or checksum was not created.'
    }
    if ($result.Commit -cne $commit -or $result.Version -cne $version -or
        -not $result.IncludesQtRuntime -or $result.IncludesDeveloperRuntime -or
        $result.IncludesVcRedistributableInstaller) {
        throw 'Release preview package receipt has unexpected commit or payload flags.'
    }

    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $zip = [IO.Compression.ZipFile]::OpenRead($archivePath)
    try {
        $actualEntries = @(
            $zip.Entries |
                Where-Object { -not $_.FullName.EndsWith('/') } |
                ForEach-Object { $_.FullName.Replace('\', '/') } |
                Sort-Object -CaseSensitive
        )
        $expectedEntries = @(
            'BootstrapForge.exe',
            'README.txt',
            'RUN-ALL-TESTS.txt',
            'SHA256SUMS.txt',
            'SOURCE-COMMIT.txt',
            'bin/Release/BootstrapForgeCLI.exe',
            'client-package/Release/BootstrapForge.Client.exe',
            'client-package/Release/qt.conf',
            'client-package/Release/Qt6Core.dll',
            'client-package/Release/Qt6Gui.dll',
            'client-package/Release/Qt6Widgets.dll',
            'client-package/Release/Qt6Network.dll',
            'client-package/Release/platforms/qwindows.dll',
            'client-package/Release/imageformats/qjpeg.dll'
        ) | Sort-Object -CaseSensitive
        $delta = @(Compare-Object -ReferenceObject $expectedEntries -DifferenceObject $actualEntries -CaseSensitive)
        if ($delta.Count -ne 0 -or $expectedEntries.Count -ne $actualEntries.Count) {
            throw "Release preview ZIP entries differ from the allowlist: $($delta -join ', ')"
        }
        if ($actualEntries -contains 'bin/Release/BootstrapForge.Runtime.exe' -or
            $actualEntries -contains 'client-package/Release/vc_redist.x64.exe') {
            throw 'Release preview ZIP contains a forbidden developer runtime or redistributable installer.'
        }
        $commitEntry = $zip.GetEntry('SOURCE-COMMIT.txt')
        $reader = [IO.StreamReader]::new($commitEntry.Open())
        try {
            if ($reader.ReadToEnd().Trim() -cne $commit) {
                throw 'SOURCE-COMMIT.txt does not match the expected tested commit.'
            }
        }
        finally {
            $reader.Dispose()
        }
    }
    finally {
        $zip.Dispose()
    }

    $checksumLine = (Get-Content -LiteralPath $checksumPath -Raw).Trim()
    if ($checksumLine -cnotmatch '^([0-9a-f]{64})  (.+)$' -or $Matches[2] -cne $archiveName) {
        throw 'Release preview ZIP checksum manifest is malformed or names the wrong file.'
    }
    $actualHash = (Get-FileHash -LiteralPath $archivePath -Algorithm SHA256).Hash.ToLowerInvariant()
    if ($Matches[1] -cne $actualHash -or $result.Sha256 -cne $actualHash) {
        throw 'Release preview ZIP checksum does not match the archive bytes.'
    }

    $wrongCommit = Join-Path $testRoot 'wrong workflow commit'
    New-ValidFixture -Root $wrongCommit -MarkerCommit ('b' * 40)
    Assert-Refused -Root $wrongCommit -Output (Join-Path $testRoot 'reject wrong commit') -ExpectedMessage 'does not match workflow commit'

    $missingPlugin = Join-Path $testRoot 'missing Qt plugin'
    New-ValidFixture -Root $missingPlugin
    Remove-Item -LiteralPath (Join-Path $missingPlugin 'client-package/Release/platforms/qwindows.dll') -Force
    Write-FixtureManifest -Root $missingPlugin
    Assert-Refused -Root $missingPlugin -Output (Join-Path $testRoot 'reject missing Qt plugin') -ExpectedMessage 'missing a required file'

    $developerRuntime = Join-Path $testRoot 'developer runtime'
    New-ValidFixture -Root $developerRuntime
    Write-FixtureFile -Root $developerRuntime -RelativePath 'bin/Release/BootstrapForge.Runtime.exe' -Text 'forbidden developer runtime'
    Write-FixtureManifest -Root $developerRuntime
    Assert-Refused -Root $developerRuntime -Output (Join-Path $testRoot 'reject developer runtime') -ExpectedMessage 'forbidden or unexpected file'

    $redistributableInstaller = Join-Path $testRoot 'redistributable installer'
    New-ValidFixture -Root $redistributableInstaller
    Write-FixtureFile -Root $redistributableInstaller -RelativePath 'client-package/Release/vc_redist.x64.exe' -Text 'forbidden redistributable installer'
    Write-FixtureManifest -Root $redistributableInstaller
    Assert-Refused -Root $redistributableInstaller -Output (Join-Path $testRoot 'reject redistributable installer') -ExpectedMessage 'forbidden or unexpected file'

    $checksumMismatch = Join-Path $testRoot 'checksum mismatch'
    New-ValidFixture -Root $checksumMismatch
    Write-FixtureFile -Root $checksumMismatch -RelativePath 'client-package/Release/Qt6Core.dll' -Text 'changed after checksum'
    Assert-Refused -Root $checksumMismatch -Output (Join-Path $testRoot 'reject checksum mismatch') -ExpectedMessage 'checksum mismatch'

    [pscustomobject]@{
        Result = 'passed'
        Archive = $archiveName
        EntryCount = $actualEntries.Count
        ChecksumsVerified = $true
        WorkflowCommitBindingChecked = $true
        ExactAllowlistChecked = $true
        QtRuntimeRequiredFilesChecked = $true
        ForbiddenRuntimeRejected = $true
        VcRedistributableInstallerRejected = $true
        MissingPayloadRejected = $true
        ChecksumMismatchRejected = $true
        PathsWithSpacesCovered = $true
    }
}
finally {
    if (Test-Path -LiteralPath $testRoot -PathType Container) {
        Remove-Item -LiteralPath $testRoot -Recurse -Force
    }
}
