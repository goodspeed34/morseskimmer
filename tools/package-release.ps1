# SPDX-License-Identifier: GPL-3.0-or-later
param(
    [Parameter(Mandatory)] [string]$BuildDirectory,
    [Parameter(Mandatory)] [string]$WinpthreadsLicense,
    [Parameter(Mandatory)] [string]$VcRedistX64,
    [string]$MakeNsis = 'makensis.exe'
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$build = (Resolve-Path -LiteralPath $BuildDirectory).Path
$program = Get-Item -LiteralPath (Join-Path $build 'MorseSkimmer.exe')
$version = $program.VersionInfo.ProductVersion
if ($version -notmatch '^\d+\.\d+\.\d+(?:-rc\.\d+)?$') {
    throw "The executable does not have a release version."
}
if ((Get-Content -Raw -LiteralPath (Join-Path $root 'meson.build')) -notmatch
        ("version: '" + [regex]::Escape($version) + "'")) {
    throw "The executable and source have different versions."
}

$files = [ordered]@{
    'MorseSkimmer.exe' = $program.FullName
    'MorseSkimmerSdrConsole.dll' = Join-Path $build 'MorseSkimmerSdrConsole.dll'
    'README.md' = Join-Path $root 'README.md'
    'CHANGELOG.md' = Join-Path $root 'CHANGELOG.md'
    'LICENSE' = Join-Path $root 'LICENSE'
    'THIRD-PARTY.md' = Join-Path $root 'THIRD-PARTY.md'
    'WINPTHREADS-COPYING' = (Resolve-Path -LiteralPath $WinpthreadsLicense).Path
}
$files['locale/zh_CN/LC_MESSAGES/morseskimmer.mo'] = Join-Path $build 'morseskimmer.mo'
$redist = (Resolve-Path -LiteralPath $VcRedistX64).Path
$mfc = @(Get-ChildItem -LiteralPath $redist -Directory -Filter 'Microsoft.VC*.MFC')
$crt = @(Get-ChildItem -LiteralPath $redist -Directory -Filter 'Microsoft.VC*.CRT')
if ($mfc.Count -ne 1 -or $crt.Count -ne 1) {
    throw 'Supply the matching Visual Studio VC/Redist/MSVC/<version>/x64 directory.'
}
$files['mfc140u.dll'] = Join-Path $mfc[0].FullName 'mfc140u.dll'
foreach ($name in 'msvcp140.dll', 'vcruntime140.dll', 'vcruntime140_1.dll') {
    $files[$name] = Join-Path $crt[0].FullName $name
}
foreach ($path in $files.Values) {
    if (!(Test-Path -LiteralPath $path -PathType Leaf)) { throw "Missing $path" }
}
Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem
$stem = "MorseSkimmer-v$version-windows-x64"
$dist = Join-Path $root 'dist'
$work = Join-Path $build ([guid]::NewGuid().ToString())
$stage = Join-Path $work 'payload'
New-Item -ItemType Directory -Path $stage | Out-Null
try {
    $zip = Join-Path $work "$stem.zip"
    $archive = [System.IO.Compression.ZipFile]::Open($zip, 'Create')
    try {
        foreach ($entry in $files.GetEnumerator()) {
            $target = Join-Path $stage $entry.Key
            New-Item -ItemType Directory -Path (Split-Path -Parent $target) -Force | Out-Null
            Copy-Item -LiteralPath $entry.Value -Destination $target
            [System.IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
                $archive, $target, $entry.Key, 'Optimal') | Out-Null
        }
    } finally {
        $archive.Dispose()
    }
    $setup = Join-Path $work "$stem-setup.exe"
    $numericVersion = $version.Split('-')[0] + '.0'
    & $MakeNsis /WX "/DPRODUCT_VERSION=$version" "/DNUMERIC_VERSION=$numericVersion" "/DPAYLOAD=$stage" "/DSETUP=$setup" (Join-Path $root 'packaging/windows.nsi')
    if ($LASTEXITCODE -ne 0 -or !(Test-Path -LiteralPath $setup -PathType Leaf)) {
        throw 'MakeNSIS failed to build the installer.'
    }
    New-Item -ItemType Directory -Path $dist -Force | Out-Null
    foreach ($artifact in $setup, $zip) {
        $name = Split-Path -Leaf $artifact
        $output = Join-Path $dist $name
        Move-Item -LiteralPath $artifact -Destination $output -Force
        $digest = (Get-FileHash -LiteralPath $output -Algorithm SHA256).Hash.ToLowerInvariant()
        Set-Content -LiteralPath "$output.sha256" -Value "$digest  $name" -Encoding ascii
        Get-Item -LiteralPath $output
    }
} finally {
    $resolvedWork = (Resolve-Path -LiteralPath $work).Path
    if ($resolvedWork -eq $work) { Remove-Item -LiteralPath $resolvedWork -Recurse -Force }
}
