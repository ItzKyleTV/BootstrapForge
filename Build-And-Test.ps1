[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [ValidateNotNullOrEmpty()]
    [string]$QtRoot,

    [ValidateSet('Debug', 'Release')]
    [string]$Configuration = 'Debug',

    [string]$BuildRoot,

    [ValidateRange(1, 256)]
    [int]$Parallelism = 8
)

$ErrorActionPreference = 'Stop'

function Stop-BuildAndTest {
    param(
        [Parameter(Mandatory = $true)][string]$Message,
        [int]$ExitCode = 2
    )

    [Console]::Error.WriteLine($Message)
    exit $ExitCode
}

function Get-ExecutablePath {
    param([Parameter(Mandatory = $true)][string]$Name)

    $command = Get-Command -Name $Name -ErrorAction SilentlyContinue |
        Where-Object { $_.CommandType -eq 'Application' -or $_.CommandType -eq 'ExternalScript' } |
        Select-Object -First 1
    if ($null -eq $command) {
        return $null
    }

    if (-not [string]::IsNullOrWhiteSpace($command.Path)) {
        return $command.Path
    }
    return $command.Source
}

function Test-IsInsideSource {
    param([Parameter(Mandatory = $true)][string]$Path)

    $fullPath = [IO.Path]::GetFullPath($Path).TrimEnd('\')
    if ([string]::Equals($fullPath, $script:SourceRoot, [StringComparison]::OrdinalIgnoreCase)) {
        return $true
    }
    return $fullPath.StartsWith($script:SourceRootPrefix, [StringComparison]::OrdinalIgnoreCase)
}

function Get-VisualStudioInstallations {
    $programFilesX86 = [Environment]::GetFolderPath('ProgramFilesX86')
    $vswhere = Join-Path $programFilesX86 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (-not (Test-Path -LiteralPath $vswhere -PathType Leaf)) {
        Stop-BuildAndTest "Visual Studio 2022 discovery failed: vswhere.exe was not found at '$vswhere'. Install Visual Studio 2022 with the Desktop development with C++ workload."
    }

    $found = @(& $vswhere -products '*' -version '[17.0,18.0)' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath 2>$null)
    $valid = New-Object 'System.Collections.Generic.List[string]'
    foreach ($entry in $found) {
        if ([string]::IsNullOrWhiteSpace([string]$entry)) {
            continue
        }
        $vcTools = Join-Path ([string]$entry) 'VC\Tools\MSVC'
        if (-not (Test-Path -LiteralPath $vcTools -PathType Container)) {
            continue
        }
        $toolchains = @(Get-ChildItem -LiteralPath $vcTools -Directory -ErrorAction SilentlyContinue |
            Where-Object { $_.Name -match '^14\.' -and (Test-Path -LiteralPath (Join-Path $_.FullName 'bin\Hostx64\x64\cl.exe') -PathType Leaf) })
        if ($toolchains.Count -gt 0) {
            $valid.Add(([string]$entry).TrimEnd('\'))
        }
    }
    if ($valid.Count -eq 0) {
        Stop-BuildAndTest 'Visual Studio 2022 x64 C++ tools with the v143 toolset were not found. Install Visual Studio 2022 Desktop development with C++, including MSVC v143 x64/x86 build tools.'
    }
    return $valid.ToArray()
}

function Test-WindowsSdk {
    $programFilesX86 = [Environment]::GetFolderPath('ProgramFilesX86')
    $kitsRoot = Join-Path $programFilesX86 'Windows Kits\10'
    $includeRoot = Join-Path $kitsRoot 'Include'
    $libraryRoot = Join-Path $kitsRoot 'Lib'
    if (-not (Test-Path -LiteralPath $includeRoot -PathType Container) -or
        -not (Test-Path -LiteralPath $libraryRoot -PathType Container)) {
        Stop-BuildAndTest "Windows SDK was not found under '$kitsRoot'. Install a Windows 10/11 SDK through Visual Studio Installer."
    }

    $sdk = Get-ChildItem -LiteralPath $includeRoot -Directory -ErrorAction SilentlyContinue |
        Sort-Object Name -Descending |
        Where-Object {
            (Test-Path -LiteralPath (Join-Path $_.FullName 'um\Windows.h') -PathType Leaf) -and
            (Test-Path -LiteralPath (Join-Path $_.FullName 'shared\minwindef.h') -PathType Leaf) -and
            (Test-Path -LiteralPath (Join-Path (Join-Path $libraryRoot $_.Name) 'um\x64\kernel32.lib') -PathType Leaf) -and
            (Test-Path -LiteralPath (Join-Path (Join-Path $libraryRoot $_.Name) 'ucrt\x64\ucrt.lib') -PathType Leaf)
        } |
        Select-Object -First 1

    if ($null -eq $sdk) {
        Stop-BuildAndTest 'A usable Windows 10/11 SDK x64 installation was not found. Install the Windows SDK component through Visual Studio Installer.'
    }
    return $sdk.Name
}

function Get-CMake {
    param([string[]]$VisualStudioPaths)

    $candidates = New-Object 'System.Collections.Generic.List[string]'
    $onPath = Get-ExecutablePath 'cmake'
    if (-not [string]::IsNullOrWhiteSpace($onPath)) {
        $candidates.Add($onPath)
    }

    foreach ($installation in $VisualStudioPaths) {
        $bundled = Join-Path $installation 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
        if ((Test-Path -LiteralPath $bundled -PathType Leaf) -and -not $candidates.Contains($bundled)) {
            $candidates.Add($bundled)
        }
    }

    foreach ($candidate in $candidates) {
        try {
            $output = @(& $candidate --version 2>&1)
            $code = $LASTEXITCODE
        } catch {
            continue
        }

        $text = $output -join [Environment]::NewLine
        if ($code -eq 0 -and $text -match 'cmake version\s+(?<version>\d+\.\d+(?:\.\d+)?)') {
            $version = [Version]::Parse($matches['version'])
            if ($version -ge [Version]'3.28.0') {
                return [pscustomobject]@{ Path = $candidate; Version = $version.ToString() }
            }
        }
    }

    Stop-BuildAndTest 'CMake 3.28 or newer was not found on PATH or in Visual Studio 2022. Install the CMake component for Windows or add a current CMake installation to PATH.'
}

function Get-CtestPath {
    param([Parameter(Mandatory = $true)][string]$CMakePath)

    $directory = Split-Path -Parent $CMakePath
    foreach ($name in @('ctest.exe', 'ctest.cmd', 'ctest.bat')) {
        $candidate = Join-Path $directory $name
        if (Test-Path -LiteralPath $candidate -PathType Leaf) {
            return $candidate
        }
    }

    $onPath = Get-ExecutablePath 'ctest'
    if (-not [string]::IsNullOrWhiteSpace($onPath)) {
        return $onPath
    }
    Stop-BuildAndTest 'CTest was not found beside the selected CMake or on PATH. Install the CMake component for Windows.'
}

$script:SourceRoot = [IO.Path]::GetFullPath($PSScriptRoot).TrimEnd('\')
$script:SourceRootPrefix = $script:SourceRoot + '\'
if (-not (Test-Path -LiteralPath (Join-Path $script:SourceRoot 'CMakeLists.txt') -PathType Leaf)) {
    Stop-BuildAndTest "Source folder '$script:SourceRoot' does not contain CMakeLists.txt. Run this script from the extracted BootstrapForge source package."
}

try {
    $QtRoot = [IO.Path]::GetFullPath($QtRoot)
} catch {
    Stop-BuildAndTest "Qt root '$QtRoot' is not a valid path. Pass the root of the installed MSVC x64 Qt package."
}
if (-not (Test-Path -LiteralPath $QtRoot -PathType Container)) {
    Stop-BuildAndTest "Qt root '$QtRoot' does not exist. Pass the root of the installed MSVC x64 Qt package."
}

$qtConfigDirectory = Join-Path $QtRoot 'lib\cmake\Qt6'
$qtVersionImpl = Join-Path $qtConfigDirectory 'Qt6ConfigVersionImpl.cmake'
if (-not (Test-Path -LiteralPath (Join-Path $qtConfigDirectory 'Qt6Config.cmake') -PathType Leaf) -or
    -not (Test-Path -LiteralPath $qtVersionImpl -PathType Leaf)) {
    Stop-BuildAndTest "Qt 6 CMake package files were not found under '$qtConfigDirectory'. Install Qt 6.11 or newer for MSVC 2022 x64 and pass that installation root."
}
$qtVersionContent = Get-Content -LiteralPath $qtVersionImpl -Raw
if ($qtVersionContent -notmatch 'set\(PACKAGE_VERSION\s+"(?<version>\d+\.\d+(?:\.\d+)?)"\)') {
    Stop-BuildAndTest "Could not read the Qt version from '$qtVersionImpl'. Install a complete Qt 6.11 or newer MSVC x64 package."
}
$qtVersion = [Version]::Parse($matches['version'])
if ($qtVersion -lt [Version]'6.11.0') {
    Stop-BuildAndTest "Qt $qtVersion is too old. BootstrapForge requires Qt 6.11 or newer."
}
foreach ($component in @('Core', 'Gui', 'Widgets')) {
    $componentConfig = Join-Path $QtRoot ("lib\cmake\Qt6{0}\Qt6{0}Config.cmake" -f $component)
    if (-not (Test-Path -LiteralPath $componentConfig -PathType Leaf)) {
        Stop-BuildAndTest "Required Qt component '$component' was not found at '$componentConfig'. Install Qt 6.11 or newer with Core, Gui, and Widgets for MSVC 2022 x64."
    }
}

$visualStudioPaths = @(Get-VisualStudioInstallations)
$visualStudioPath = $visualStudioPaths[0]
$windowsSdkVersion = Test-WindowsSdk
$cmake = Get-CMake -VisualStudioPaths $visualStudioPaths
$ctest = Get-CtestPath -CMakePath $cmake.Path

if ([string]::IsNullOrWhiteSpace($BuildRoot)) {
    $baseDirectory = $env:LOCALAPPDATA
    if ([string]::IsNullOrWhiteSpace($baseDirectory)) {
        $baseDirectory = [Environment]::GetFolderPath('LocalApplicationData')
    }
    if ([string]::IsNullOrWhiteSpace($baseDirectory)) {
        $baseDirectory = [IO.Path]::GetTempPath()
    }
    $defaultParent = Join-Path $baseDirectory 'BootstrapForge\Builds'
    if (Test-IsInsideSource $defaultParent) {
        $baseDirectory = [IO.Path]::GetTempPath()
        $defaultParent = Join-Path $baseDirectory 'BootstrapForge-Builds'
    }
    if (Test-IsInsideSource $defaultParent) {
        $driveRoot = [IO.Path]::GetPathRoot($script:SourceRoot)
        $defaultParent = Join-Path $driveRoot 'BootstrapForge-Builds'
    }
    if (Test-IsInsideSource $defaultParent) {
        Stop-BuildAndTest 'Could not choose a default build folder outside the source tree. Pass -BuildRoot with a fresh external directory.'
    }
    $BuildRoot = Join-Path $defaultParent ($Configuration + '-' + (Get-Date -Format 'yyyyMMdd-HHmmss') + '-' + [Guid]::NewGuid().ToString('N'))
}

try {
    $BuildRoot = [IO.Path]::GetFullPath($BuildRoot)
} catch {
    Stop-BuildAndTest "Build root '$BuildRoot' is not a valid path."
}
if (Test-IsInsideSource $BuildRoot) {
    Stop-BuildAndTest "Build root '$BuildRoot' is inside the source tree. Choose an external build directory so generated CMake/Visual Studio files stay out of the portable source."
}
if (Test-Path -LiteralPath $BuildRoot) {
    if (-not (Test-Path -LiteralPath $BuildRoot -PathType Container)) {
        Stop-BuildAndTest "Build root '$BuildRoot' is an existing file. Choose a new empty external directory."
    }
    if (Test-Path -LiteralPath (Join-Path $BuildRoot 'CMakeCache.txt') -PathType Leaf) {
        Stop-BuildAndTest "Refusing to reuse configured build root '$BuildRoot' because CMakeCache.txt already exists. Choose a new empty external directory; this script never deletes old build files."
    }
    $existingEntries = @(Get-ChildItem -LiteralPath $BuildRoot -Force -ErrorAction Stop)
    if ($existingEntries.Count -gt 0) {
        Stop-BuildAndTest "Refusing non-empty build root '$BuildRoot'. Choose a new empty external directory; existing files were left untouched."
    }
}

try {
    New-Item -ItemType Directory -Path $BuildRoot -Force -ErrorAction Stop | Out-Null
} catch {
    Stop-BuildAndTest "Could not create build root '$BuildRoot': $($_.Exception.Message)"
}

Write-Host "Source: $script:SourceRoot"
Write-Host "Qt: $QtRoot (version $qtVersion; required components Core, Gui, Widgets)"
Write-Host "Visual Studio 2022: $visualStudioPath (v143 x64; Windows SDK $windowsSdkVersion)"
Write-Host "CMake: $($cmake.Path) (version $($cmake.Version))"
Write-Host "Build directory: $BuildRoot"
Write-Host "Configuration: $Configuration"
Write-Host "Parallelism: $Parallelism"

$configureArguments = @(
    '-S', $script:SourceRoot,
    '-B', $BuildRoot,
    '-G', 'Visual Studio 17 2022',
    '-A', 'x64',
    '-T', 'v143',
    "-DCMAKE_PREFIX_PATH=$QtRoot",
    "-DQt6_DIR=$qtConfigDirectory"
)

Write-Host ('Configure argv: ' + (ConvertTo-Json -InputObject $configureArguments -Compress))
Write-Host 'Step: CMake configure'
& $cmake.Path @configureArguments
$stepExitCode = $LASTEXITCODE
if ($stepExitCode -ne 0) {
    Stop-BuildAndTest "Step 'configure' failed with exit code $stepExitCode." $stepExitCode
}

$buildArguments = @('--build', $BuildRoot, '--config', $Configuration, '--parallel', [string]$Parallelism)
Write-Host ('Build argv: ' + (ConvertTo-Json -InputObject $buildArguments -Compress))
Write-Host "Step: $Configuration build"
& $cmake.Path @buildArguments
$stepExitCode = $LASTEXITCODE
if ($stepExitCode -ne 0) {
    Stop-BuildAndTest "Step 'build' failed with exit code $stepExitCode." $stepExitCode
}

$testArguments = @('--test-dir', $BuildRoot, '--build-config', $Configuration, '--parallel', [string]$Parallelism, '--output-on-failure')
Write-Host ('CTest argv: ' + (ConvertTo-Json -InputObject $testArguments -Compress))
Write-Host 'Step: CTest'
& $ctest @testArguments
$stepExitCode = $LASTEXITCODE
if ($stepExitCode -ne 0) {
    Stop-BuildAndTest "Step 'CTest' failed with exit code $stepExitCode." $stepExitCode
}

Write-Host 'Build and all registered tests completed successfully.'
exit 0




