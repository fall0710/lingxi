[CmdletBinding()]
param(
    [string] $Qt6Prefix = $env:QT6_PREFIX,
    [switch] $CheckQtConfigure
)

$ErrorActionPreference = 'Stop'
$repository = Split-Path -Parent $PSScriptRoot
$programFilesX86 = [Environment]::GetFolderPath('ProgramFilesX86')
$vswhere = Join-Path $programFilesX86 'Microsoft Visual Studio/Installer/vswhere.exe'
if (-not (Test-Path -LiteralPath $vswhere)) {
    throw 'vswhere.exe is missing. Check the Visual Studio 2022 installation.'
}
$components = @('Microsoft.VisualStudio.Component.VC.Tools.x86.x64', 'Microsoft.VisualStudio.Component.VC.CMake.Project')
$visualStudio = & $vswhere -latest -version '[17,18)' -products '*' -requires $components -property installationPath
if ($LASTEXITCODE -ne 0 -or -not $visualStudio) {
    throw 'Visual Studio 2022 with x64 MSVC and CMake was not found.'
}
Import-Module (Join-Path $visualStudio 'Common7/Tools/Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $visualStudio -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64'

Get-Command cl, cmake, ctest, ninja | Format-Table Name, Source
& cmake --version
& ninja --version
$sdkVersion = $env:WindowsSDKVersion.TrimEnd('\')
$sdkInclude = Join-Path $env:WindowsSdkDir "Include/$sdkVersion"
if (-not (Test-Path -LiteralPath (Join-Path $sdkInclude 'um/UIAutomationClient.h')) -or
    -not (Test-Path -LiteralPath (Join-Path $sdkInclude 'cppwinrt/winrt/Windows.Data.Json.h'))) {
    throw "Windows SDK $sdkVersion is missing UI Automation or C++/WinRT JSON headers."
}

$python = Get-Command python -ErrorAction SilentlyContinue
$pythonVersion = if ($python) { & $python.Source --version } else { 'not on PATH' }
$qmake = Get-Command qmake -ErrorAction SilentlyContinue
$pathQt = if ($qmake) { & $qmake.Source -query QT_VERSION } else { 'not on PATH' }
$roots = @(
    $Qt6Prefix
    (Join-Path $env:SystemDrive 'Qt')
    (Join-Path $env:ProgramFiles 'Qt')
    (Join-Path ([Environment]::GetFolderPath('UserProfile')) 'Qt')
    (Join-Path (Split-Path -Qualifier $repository) 'Qt')
)
if ($qmake) {
    $roots += (Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $qmake.Source)))
}
$qtConfigs = @(
    $roots | Where-Object { $_ -and (Test-Path -LiteralPath $_ -PathType Container) } |
        Select-Object -Unique | ForEach-Object {
            Get-ChildItem -LiteralPath $_ -Recurse -File -Filter 'Qt6Config.cmake' -ErrorAction SilentlyContinue
        } | Select-Object -ExpandProperty FullName -Unique
)
if (-not $Qt6Prefix) {
    $msvcConfigs = @($qtConfigs | Where-Object { $_ -match '[\\/]msvc2022_64[\\/]' })
    if ($msvcConfigs.Count -eq 1) {
        $configDirectory = Split-Path -Parent $msvcConfigs[0]
        $Qt6Prefix = [System.IO.Path]::GetFullPath((Join-Path $configDirectory '../../..'))
    }
}
[pscustomobject]@{
    WindowsVersion = [Environment]::OSVersion.Version.ToString()
    Architecture = [System.Runtime.InteropServices.RuntimeInformation]::OSArchitecture
    VisualStudio = $visualStudio
    Toolset = $env:VCToolsVersion
    Target = $env:VSCMD_ARG_TGT_ARCH
    WindowsSdk = $sdkVersion
    Python = $pythonVersion
    QtOnPath = $pathQt
    Qt6Configurations = if ($qtConfigs.Count) { $qtConfigs -join [Environment]::NewLine } else { 'none in searched roots' }
    Qt6Prefix = $Qt6Prefix
} | Format-List

if ($Qt6Prefix) {
    $kitPath = (Resolve-Path -LiteralPath $Qt6Prefix).Path
    $kitItems = @(
        'lib/cmake/Qt6/Qt6Config.cmake'
        'lib/cmake/Qt6Widgets/Qt6WidgetsConfig.cmake'
        'lib/cmake/Qt6Sql/Qt6SqlConfig.cmake'
        'lib/cmake/Qt6Test/Qt6TestConfig.cmake'
        'bin/Qt6Core.dll'
        'bin/windeployqt.exe'
        'plugins/platforms/qwindows.dll'
        'plugins/sqldrivers/qsqlite.dll'
    )
    foreach ($item in $kitItems) {
        if (-not (Test-Path -LiteralPath (Join-Path $kitPath $item) -PathType Leaf)) {
            throw "Missing Qt kit component: $item"
        }
    }
    $reader = [System.IO.BinaryReader]::new([System.IO.File]::OpenRead((Join-Path $kitPath 'bin/Qt6Core.dll')))
    try {
        $reader.BaseStream.Position = 0x3c
        $reader.BaseStream.Position = $reader.ReadInt32()
        if ($reader.ReadUInt32() -ne 0x4550 -or $reader.ReadUInt16() -ne 0x8664) {
            throw 'Qt6Core.dll is not an x64 PE binary.'
        }
    } finally {
        $reader.Dispose()
    }
    & (Join-Path $kitPath 'bin/qmake.exe') -query QT_VERSION
    if ($LASTEXITCODE) { throw 'Could not query the Qt kit version.' }
}

if ($CheckQtConfigure) {
    $previousPrefix = $env:QT6_PREFIX
    Push-Location -LiteralPath $repository
    try {
        $env:QT6_PREFIX = $Qt6Prefix
        & cmake --preset windows-msvc
        $configureResult = $LASTEXITCODE
    } finally {
        $env:QT6_PREFIX = $previousPrefix
        Pop-Location
    }
    exit $configureResult
}
