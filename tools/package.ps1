<#
.SYNOPSIS
    Build PedWar.asi and package a release zip.

.DESCRIPTION
    Runs build.bat, reads the version string out of src\pedwar.cpp, and writes
    dist\PedWar-<version>.zip containing PedWar.asi, README.md and LICENSE.

.PARAMETER NoBuild
    Skip the build and package whatever PedWar.asi is already present.
#>
[CmdletBinding()]
param(
    [switch]$NoBuild
)

$ErrorActionPreference = 'Stop'

$root = Split-Path -Parent $PSScriptRoot
$asi = Join-Path $root 'PedWar.asi'
$source = Join-Path $root 'src\pedwar.cpp'
$dist = Join-Path $root 'dist'

# The version is the "x.y.z" string passed to snprintf for addon_info.version.
$version = $null
$m = Select-String -LiteralPath $source -Pattern 'snprintf\s*\([^)]*version[^;]*"([0-9]+\.[0-9]+\.[0-9]+)"' | Select-Object -First 1
if ($m) { $version = $m.Matches[0].Groups[1].Value }
if (-not $version) {
    throw "Could not read the version string from $source"
}

if (-not $NoBuild) {
    & (Join-Path $root 'build.bat')
    if ($LASTEXITCODE -ne 0) { throw "build.bat failed with exit code $LASTEXITCODE" }
}

if (-not (Test-Path -LiteralPath $asi)) {
    throw "PedWar.asi is missing; run the build first"
}

New-Item -ItemType Directory -Force -Path $dist | Out-Null
$zip = Join-Path $dist ("PedWar-$version.zip")
if (Test-Path -LiteralPath $zip) { Remove-Item -LiteralPath $zip -Force }

$staging = Join-Path ([System.IO.Path]::GetTempPath()) ("pedwar-pkg-" + [Guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Force -Path $staging | Out-Null
try {
    Copy-Item -LiteralPath $asi -Destination $staging -Force
    Copy-Item -LiteralPath (Join-Path $root 'README.md') -Destination $staging -Force
    Copy-Item -LiteralPath (Join-Path $root 'LICENSE') -Destination $staging -Force
    Compress-Archive -Path (Join-Path $staging '*') -DestinationPath $zip -Force
}
finally {
    Remove-Item -LiteralPath $staging -Recurse -Force -ErrorAction SilentlyContinue
}

$size = (Get-Item -LiteralPath $zip).Length
Write-Host ("Packaged {0} ({1:N0} bytes)" -f $zip, $size)
