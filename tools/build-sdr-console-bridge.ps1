# SPDX-License-Identifier: GPL-3.0-or-later
param([Parameter(Mandatory)] [string]$BuildDirectory)

$ErrorActionPreference = 'Stop'
$build = (Resolve-Path -LiteralPath $BuildDirectory).Path
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
if (!(Test-Path -LiteralPath $vswhere -PathType Leaf)) {
    throw 'Visual Studio with the C++ MFC component is required to build the optional SDR Console bridge.'
}
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.ATLMFC -property installationPath
if (!$vs) { throw 'Install the Visual Studio C++ MFC component to build the SDR Console bridge.' }
& (Join-Path $vs 'Common7/Tools/Launch-VsDevShell.ps1') -Arch amd64 -HostArch amd64 -SkipAutomaticLocation
$source = Join-Path $PSScriptRoot '../src/sdr_console_bridge.cpp'
Push-Location -LiteralPath $build
try {
    & cl.exe /nologo /std:c++17 /O2 /EHsc /MD /LD /D_AFXDLL /D_WINDLL /DUNICODE /D_UNICODE $source /link /OUT:MorseSkimmerSdrConsole.dll
    if ($LASTEXITCODE -ne 0) { throw 'Could not build the SDR Console bridge.' }
    Get-Item -LiteralPath 'MorseSkimmerSdrConsole.dll'
} finally {
    Pop-Location
}
