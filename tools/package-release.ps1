# SPDX-License-Identifier: GPL-3.0-or-later
param(
    [Parameter(Mandatory)] [string]$BuildDirectory,
    [Parameter(Mandatory)] [string]$WinpthreadsLicense
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$build = (Resolve-Path -LiteralPath $BuildDirectory).Path
$program = Get-Item -LiteralPath (Join-Path $build 'MorseSkimmer.exe')
$version = $program.VersionInfo.ProductVersion
if ($version -notmatch '^\d+\.\d+\.\d+$') {
    throw "The executable does not have a release version."
}
if ((Get-Content -Raw -LiteralPath (Join-Path $root 'meson.build')) -notmatch
        ("version: '" + [regex]::Escape($version) + "'")) {
    throw "The executable and source have different versions."
}

$files = [ordered]@{
    'MorseSkimmer.exe' = $program.FullName
    'README.md' = Join-Path $root 'README.md'
    'CHANGELOG.md' = Join-Path $root 'CHANGELOG.md'
    'LICENSE' = Join-Path $root 'LICENSE'
    'THIRD-PARTY.md' = Join-Path $root 'THIRD-PARTY.md'
    'WINPTHREADS-COPYING' = (Resolve-Path -LiteralPath $WinpthreadsLicense).Path
}
$catalog = Join-Path $build 'locale\zh_CN\LC_MESSAGES\morseskimmer.mo'
if (!(Test-Path -LiteralPath $catalog -PathType Leaf)) {
    throw "Missing Simplified Chinese translation catalog: $catalog"
}
$files['locale/zh_CN/LC_MESSAGES/morseskimmer.mo'] = $catalog
foreach ($path in $files.Values) {
    if (!(Test-Path -LiteralPath $path -PathType Leaf)) { throw "Missing $path" }
}
$bridge = Join-Path $build 'MorseSkimmerSdrConsole.dll'
if (Test-Path -LiteralPath $bridge -PathType Leaf) {
    $files['MorseSkimmerSdrConsole.dll'] = $bridge
}

Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem
$name = "MorseSkimmer-v$version-windows-x64.zip"
$output = Join-Path $build $name
$temporary = Join-Path $build ([guid]::NewGuid().ToString() + '.zip')
try {
    $archive = [System.IO.Compression.ZipFile]::Open($temporary, 'Create')
    try {
        foreach ($entry in $files.GetEnumerator()) {
            [System.IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
                $archive, $entry.Value, $entry.Key, 'Optimal') | Out-Null
        }
    } finally {
        $archive.Dispose()
    }
    Move-Item -LiteralPath $temporary -Destination $output -Force
} finally {
    if (Test-Path -LiteralPath $temporary) { Remove-Item -LiteralPath $temporary }
}
$digest = (Get-FileHash -LiteralPath $output -Algorithm SHA256).Hash.ToLowerInvariant()
Set-Content -LiteralPath "$output.sha256" -Value "$digest  $name" -Encoding ascii
Get-Item -LiteralPath $output
