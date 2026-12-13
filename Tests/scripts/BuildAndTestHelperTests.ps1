param(
    [Parameter(Mandatory = $true)][string]$Helper,
    [Parameter(Mandatory = $true)][string]$QtRoot
)

$ErrorActionPreference = 'Stop'
$QtRoot = [IO.Path]::GetFullPath($QtRoot)

function Assert-Condition {
    param([bool]$Condition, [string]$Message)
    if (-not $Condition) {
        throw $Message
    }
}

function Invoke-HelperCase {
    param(
        [Parameter(Mandatory = $true)][string]$PowerShellPath,
        [Parameter(Mandatory = $true)][string]$HelperPath,
        [Parameter(Mandatory = $true)][string]$QtInstall,
        [Parameter(Mandatory = $true)][string]$LogPath,
        [string]$RequestedBuildRoot,
        [string]$Configuration,
        [string]$FailStep = '',
        [int]$FailCode = 0
    )

    if (Test-Path -LiteralPath $LogPath) {
        Remove-Item -LiteralPath $LogPath -Force
    }
    $env:BFQ17_FAKE_LOG = $LogPath
    $env:BFQ17_FAKE_FAIL_STEP = $FailStep
    $env:BFQ17_FAKE_EXIT_CODE = [string]$FailCode

    $arguments = @(
        '-NoProfile',
        '-ExecutionPolicy', 'Bypass',
        '-File', $HelperPath,
        '-QtRoot', $QtInstall,
        '-Parallelism', '7'
    )
    if (-not [string]::IsNullOrWhiteSpace($Configuration)) {
        $arguments += @('-Configuration', $Configuration)
    }
    if (-not [string]::IsNullOrWhiteSpace($RequestedBuildRoot)) {
        $arguments += @('-BuildRoot', $RequestedBuildRoot)
    }

    $oldPreference = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        $output = (& $PowerShellPath @arguments 2>&1 | Out-String)
        $exitCode = $LASTEXITCODE
    } finally {
        $ErrorActionPreference = $oldPreference
    }
    $exitCode = $LASTEXITCODE
    return [pscustomobject]@{
        ExitCode = $exitCode
        Output = $output
        LogPath = $LogPath
        Log = if (Test-Path -LiteralPath $LogPath) { Get-Content -LiteralPath $LogPath -Raw } else { '' }
    }
}

$fixtureRoot = Join-Path ([IO.Path]::GetTempPath()) ('BootstrapForge-Helper-Tests-' + [Guid]::NewGuid().ToString('N'))
$sourceRoot = Join-Path $fixtureRoot 'Source Fixture With Spaces'
$fakeToolRoot = Join-Path $fixtureRoot 'Fake Tools With Spaces'
$localAppData = Join-Path $fixtureRoot 'Local App Data'
New-Item -ItemType Directory -Path $sourceRoot,$fakeToolRoot -Force | Out-Null

$oldPath = $env:PATH
$oldLocalAppData = $env:LOCALAPPDATA
$oldLog = $env:BFQ17_FAKE_LOG
$oldFailStep = $env:BFQ17_FAKE_FAIL_STEP
$oldFailCode = $env:BFQ17_FAKE_EXIT_CODE
try {
    $fixtureCMake = @(
        'cmake_minimum_required(VERSION 3.28)',
        'project(HelperFixture NONE)'
    ) -join [Environment]::NewLine
    Set-Content -LiteralPath (Join-Path $sourceRoot 'CMakeLists.txt') -Value $fixtureCMake -Encoding ascii
    Copy-Item -LiteralPath $Helper -Destination (Join-Path $sourceRoot 'Build-And-Test.ps1')

    $fakeSource = @(
        'using System;',
        'using System.IO;',
        'using System.Text;',
        'public class FAKE_TYPE {',
        '  public static int Main(string[] args) {',
        '    string label = "COMMAND_LABEL";',
        '    string log = Environment.GetEnvironmentVariable("BFQ17_FAKE_LOG");',
        '    File.AppendAllText(log, label + "|" + string.Join("|", args) + Environment.NewLine, Encoding.UTF8);',
        '    if (args.Length > 0 && args[0] == "--version") { Console.WriteLine("cmake version 3.31.6"); return 0; }',
        '    string failStep = Environment.GetEnvironmentVariable("BFQ17_FAKE_FAIL_STEP") ?? "";',
        '    int failCode; if (!int.TryParse(Environment.GetEnvironmentVariable("BFQ17_FAKE_EXIT_CODE"), out failCode)) failCode = 0;',
        '    if (label == "cmake" && args.Length > 0 && args[0] == "-S" && failStep == "configure") return failCode;',
        '    if (label == "cmake" && args.Length > 0 && args[0] == "--build" && failStep == "build") return failCode;',
        '    if (label == "ctest" && failStep == "ctest") return failCode;',
        '    return 0;',
        '  }',
        '}'
    ) -join [Environment]::NewLine
    $cmakeSource = $fakeSource.Replace('FAKE_TYPE', 'FakeCMake').Replace('COMMAND_LABEL', 'cmake')
    $ctestSource = $fakeSource.Replace('FAKE_TYPE', 'FakeCTest').Replace('COMMAND_LABEL', 'ctest')
    Add-Type -TypeDefinition $cmakeSource -OutputAssembly (Join-Path $fakeToolRoot 'cmake.exe') -OutputType ConsoleApplication
    Add-Type -TypeDefinition $ctestSource -OutputAssembly (Join-Path $fakeToolRoot 'ctest.exe') -OutputType ConsoleApplication

    $powerShellCommand = Get-Command -Name powershell.exe -ErrorAction Stop
    $powerShellPath = $powerShellCommand.Source
    $helperPath = Join-Path $sourceRoot 'Build-And-Test.ps1'
    $env:PATH = $fakeToolRoot + ';' + $oldPath
    $env:LOCALAPPDATA = $localAppData

    $explicitBuild = Join-Path $fixtureRoot 'Explicit Build Root With Spaces'
    $first = Invoke-HelperCase -PowerShellPath $powerShellPath -HelperPath $helperPath -QtInstall $QtRoot -LogPath (Join-Path $fixtureRoot 'success-explicit.log') -RequestedBuildRoot $explicitBuild -Configuration 'Debug'
    Assert-Condition ($first.ExitCode -eq 0) ("Explicit spaced-path success case failed. Exit=" + $first.ExitCode + [Environment]::NewLine + $first.Output)
    $configureFields = @($first.Log -split '\r?\n' | Where-Object { $_ -match '^cmake\|-S\|' } | Select-Object -First 1)[0].Split('|')
    $buildFields = @($first.Log -split '\r?\n' | Where-Object { $_ -match '^cmake\|--build\|' } | Select-Object -First 1)[0].Split('|')
    $ctestFields = @($first.Log -split '\r?\n' | Where-Object { $_ -match '^ctest\|--test-dir\|' } | Select-Object -First 1)[0].Split('|')
    Assert-Condition ($configureFields[2] -eq $sourceRoot) "Configure did not preserve the source path as one argument: $($configureFields -join ' | ')"
    Assert-Condition ($configureFields[4] -eq $explicitBuild) "Configure did not preserve the spaced build path as one argument: $($configureFields -join ' | ')"
    Assert-Condition ($configureFields -contains ('-DCMAKE_PREFIX_PATH=' + $QtRoot)) "Configure did not forward the Qt prefix path: $($configureFields -join ' | ')"
    Assert-Condition ($buildFields[2] -eq $explicitBuild) "Build did not preserve the spaced build path as one argument: $($buildFields -join ' | ')"
    Assert-Condition ($buildFields[3] -eq '--config' -and $buildFields[4] -eq 'Debug') "Build did not receive Debug configuration: $($buildFields -join ' | ')"
    Assert-Condition ($ctestFields[2] -eq $explicitBuild) "CTest did not preserve the spaced build path as one argument: $($ctestFields -join ' | ')"
    Assert-Condition ($ctestFields[3] -eq '--build-config' -and $ctestFields[4] -eq 'Debug') "CTest did not receive Debug configuration: $($ctestFields -join ' | ')"
    Assert-Condition ($ctestFields -contains '7') "CTest did not receive the selected parallel cap: $($ctestFields -join ' | ')"

    $explicitReleaseBuild = Join-Path $fixtureRoot 'Explicit Release Build Root With Spaces'
    $explicitRelease = Invoke-HelperCase -PowerShellPath $powerShellPath -HelperPath $helperPath -QtInstall $QtRoot -LogPath (Join-Path $fixtureRoot 'success-explicit-release.log') -RequestedBuildRoot $explicitReleaseBuild -Configuration 'Release'
    Assert-Condition ($explicitRelease.ExitCode -eq 0) ("Explicit Release case failed. Exit=" + $explicitRelease.ExitCode + [Environment]::NewLine + $explicitRelease.Output)
    $releaseBuildFields = @($explicitRelease.Log -split '\r?\n' | Where-Object { $_ -match '^cmake\|--build\|' } | Select-Object -First 1)[0].Split('|')
    $releaseCtestFields = @($explicitRelease.Log -split '\r?\n' | Where-Object { $_ -match '^ctest\|--test-dir\|' } | Select-Object -First 1)[0].Split('|')
    Assert-Condition ($releaseBuildFields[3] -eq '--config' -and $releaseBuildFields[4] -eq 'Release') "Build did not receive Release configuration: $($releaseBuildFields -join ' | ')"
    Assert-Condition ($releaseCtestFields[3] -eq '--build-config' -and $releaseCtestFields[4] -eq 'Release') "CTest did not receive Release configuration: $($releaseCtestFields -join ' | ')"

    $defaultOne = Invoke-HelperCase -PowerShellPath $powerShellPath -HelperPath $helperPath -QtInstall $QtRoot -LogPath (Join-Path $fixtureRoot 'success-default-one.log')
    $defaultTwo = Invoke-HelperCase -PowerShellPath $powerShellPath -HelperPath $helperPath -QtInstall $QtRoot -LogPath (Join-Path $fixtureRoot 'success-default-two.log')
    $defaultRelease = Invoke-HelperCase -PowerShellPath $powerShellPath -HelperPath $helperPath -QtInstall $QtRoot -LogPath (Join-Path $fixtureRoot 'success-default-release.log') -Configuration 'Release'
    Assert-Condition ($defaultOne.ExitCode -eq 0) ("First default-root case failed. Exit=" + $defaultOne.ExitCode + [Environment]::NewLine + $defaultOne.Output)
    Assert-Condition ($defaultTwo.ExitCode -eq 0) ("Second default-root case failed. Exit=" + $defaultTwo.ExitCode + [Environment]::NewLine + $defaultTwo.Output)
    Assert-Condition ($defaultRelease.ExitCode -eq 0) ("Default Release-root case failed. Exit=" + $defaultRelease.ExitCode + [Environment]::NewLine + $defaultRelease.Output)
    $defaultRootOne = [regex]::Match($defaultOne.Log, '(?im)^cmake\|-S\|[^|]+\|-B\|([^|]+)')
    $defaultRootTwo = [regex]::Match($defaultTwo.Log, '(?im)^cmake\|-S\|[^|]+\|-B\|([^|]+)')
    Assert-Condition $defaultRootOne.Success 'Could not identify the first unique default build root from CMake argv.'
    Assert-Condition $defaultRootTwo.Success 'Could not identify the second unique default build root from CMake argv.'
    $firstDefaultPath = [IO.Path]::GetFullPath($defaultRootOne.Groups[1].Value)
    $secondDefaultPath = [IO.Path]::GetFullPath($defaultRootTwo.Groups[1].Value)
    $defaultReleaseRoot = [regex]::Match($defaultRelease.Log, '(?im)^cmake\|-S\|[^|]+\|-B\|([^|]+)')
    Assert-Condition $defaultReleaseRoot.Success 'Could not identify the default Release build root from CMake argv.'
    $defaultReleasePath = [IO.Path]::GetFullPath($defaultReleaseRoot.Groups[1].Value)
    Assert-Condition (-not [string]::Equals($firstDefaultPath, $secondDefaultPath, [StringComparison]::OrdinalIgnoreCase)) 'Default build roots were not unique.'
    Assert-Condition (-not $firstDefaultPath.StartsWith(([IO.Path]::GetFullPath($sourceRoot).TrimEnd('\') + '\'), [StringComparison]::OrdinalIgnoreCase)) "Default build root was inside the source tree: $firstDefaultPath"
    Assert-Condition ($firstDefaultPath.StartsWith(([IO.Path]::GetFullPath($localAppData).TrimEnd('\') + '\'), [StringComparison]::OrdinalIgnoreCase)) "Default build root did not use the external LOCALAPPDATA location: $firstDefaultPath"
    Assert-Condition ([IO.Path]::GetFileName($firstDefaultPath) -like 'Debug-*') "Default Debug build root did not include its configuration: $firstDefaultPath"
    Assert-Condition ([IO.Path]::GetFileName($defaultReleasePath) -like 'Release-*') "Default Release build root did not include its configuration: $defaultReleasePath"
    $defaultOneBuildFields = @($defaultOne.Log -split '\r?\n' | Where-Object { $_ -match '^cmake\|--build\|' } | Select-Object -First 1)[0].Split('|')
    $defaultOneCtestFields = @($defaultOne.Log -split '\r?\n' | Where-Object { $_ -match '^ctest\|--test-dir\|' } | Select-Object -First 1)[0].Split('|')
    Assert-Condition ($defaultOneBuildFields[3] -eq '--config' -and $defaultOneBuildFields[4] -eq 'Debug') "Omitted configuration did not default the build to Debug: $($defaultOneBuildFields -join ' | ')"
    Assert-Condition ($defaultOneCtestFields[3] -eq '--build-config' -and $defaultOneCtestFields[4] -eq 'Debug') "Omitted configuration did not default CTest to Debug: $($defaultOneCtestFields -join ' | ')"

    $invalidBuild = Join-Path $fixtureRoot 'Invalid Configuration Build Root'
    $invalid = Invoke-HelperCase -PowerShellPath $powerShellPath -HelperPath $helperPath -QtInstall $QtRoot -LogPath (Join-Path $fixtureRoot 'invalid-configuration.log') -RequestedBuildRoot $invalidBuild -Configuration 'RelWithDebInfo'
    Assert-Condition ($invalid.ExitCode -ne 0) 'An unsupported configuration was accepted.'
    Assert-Condition ($invalid.Output -match 'Configuration|Debug|Release') ("Unsupported configuration did not produce a useful validation error: " + $invalid.Output)
    Assert-Condition (-not (Test-Path -LiteralPath $invalidBuild)) 'The invalid configuration created its requested build root.'
    Assert-Condition ([string]::IsNullOrWhiteSpace($invalid.Log)) 'The invalid configuration invoked a fake build tool.'

    $occupiedBuild = Join-Path $fixtureRoot 'Occupied Build With Spaces'
    New-Item -ItemType Directory -Path $occupiedBuild -Force | Out-Null
    $markerPath = Join-Path $occupiedBuild 'keep-me.txt'
    Set-Content -LiteralPath $markerPath -Value 'preserve this file' -Encoding ascii
    $refused = Invoke-HelperCase -PowerShellPath $powerShellPath -HelperPath $helperPath -QtInstall $QtRoot -LogPath (Join-Path $fixtureRoot 'refusal.log') -RequestedBuildRoot $occupiedBuild
    Assert-Condition ($refused.ExitCode -ne 0) 'Non-empty build destination was not refused.'
    Assert-Condition ($refused.Output -match 'Refusing non-empty build root') ("Refusal did not identify the reason: " + $refused.Output)
    Assert-Condition ((Get-Content -LiteralPath $markerPath -Raw).Trim() -eq 'preserve this file') 'The marker in the non-empty destination was changed.'
    Assert-Condition ($refused.Log -notmatch '(?im)^cmake\|-S\||(?im)^cmake\|--build\||(?im)^ctest\|') 'The helper attempted configure/build/test in a non-empty destination.'

    foreach ($case in @(
        [pscustomobject]@{ Step = 'configure'; Code = 23; Build = 'Configure Failure Build With Spaces' },
        [pscustomobject]@{ Step = 'build'; Code = 29; Build = 'Build Failure Build With Spaces' },
        [pscustomobject]@{ Step = 'ctest'; Code = 31; Build = 'CTest Failure Build With Spaces' }
    )) {
        $failureBuild = Join-Path $fixtureRoot $case.Build
        $failure = Invoke-HelperCase -PowerShellPath $powerShellPath -HelperPath $helperPath -QtInstall $QtRoot -LogPath (Join-Path $fixtureRoot ($case.Step + '-failure.log')) -RequestedBuildRoot $failureBuild -FailStep $case.Step -FailCode $case.Code
        Assert-Condition ($failure.ExitCode -eq $case.Code) ("The " + $case.Step + " exit code was not propagated. Expected " + $case.Code + ", got " + $failure.ExitCode + "." + [Environment]::NewLine + $failure.Output)
        Assert-Condition ($failure.Output -match ("(?i)Step '" + [regex]::Escape($case.Step) + "' failed with exit code " + $case.Code)) ("The " + $case.Step + " failure was not named in the error message: " + $failure.Output)
        if ($case.Step -eq 'configure') {
            Assert-Condition ($failure.Log -notmatch '(?im)^cmake\|--build\||(?im)^ctest\|') 'The helper continued after configure failed.'
        } elseif ($case.Step -eq 'build') {
            Assert-Condition ($failure.Log -notmatch '(?im)^ctest\|') 'The helper continued after build failed.'
        } else {
            Assert-Condition ($failure.Log -match '(?im)^ctest\|') 'The expected failing CTest invocation was not logged.'
        }
    }

    Write-Output 'BuildAndTestHelperTests: PASS (Debug default, Debug/Release argv, invalid configuration refusal, configuration-tagged default roots, spaced argv, non-empty destination refusal, configure/build/CTest exit propagation)'
} finally {
    $env:PATH = $oldPath
    if ($null -eq $oldLocalAppData) { Remove-Item Env:LOCALAPPDATA -ErrorAction SilentlyContinue } else { $env:LOCALAPPDATA = $oldLocalAppData }
    if ($null -eq $oldLog) { Remove-Item Env:BFQ17_FAKE_LOG -ErrorAction SilentlyContinue } else { $env:BFQ17_FAKE_LOG = $oldLog }
    if ($null -eq $oldFailStep) { Remove-Item Env:BFQ17_FAKE_FAIL_STEP -ErrorAction SilentlyContinue } else { $env:BFQ17_FAKE_FAIL_STEP = $oldFailStep }
    if ($null -eq $oldFailCode) { Remove-Item Env:BFQ17_FAKE_EXIT_CODE -ErrorAction SilentlyContinue } else { $env:BFQ17_FAKE_EXIT_CODE = $oldFailCode }

    $tempRoot = [IO.Path]::GetFullPath([IO.Path]::GetTempPath()).TrimEnd('\') + '\'
    $fullFixtureRoot = [IO.Path]::GetFullPath($fixtureRoot)
    if ($fullFixtureRoot.StartsWith($tempRoot, [StringComparison]::OrdinalIgnoreCase) -and
        (Test-Path -LiteralPath $fixtureRoot -PathType Container)) {
        Remove-Item -LiteralPath $fixtureRoot -Recurse -Force
    }
}





