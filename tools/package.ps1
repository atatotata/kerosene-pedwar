<#
.SYNOPSIS
    Build PedWar.asi and package the release zips.

.DESCRIPTION
    Runs build.bat, reads the version string out of src\pedwar.cpp (0.5.5 for
    this release), and writes
        dist\PedWar-<version>.zip            (PedWar-0.5.5.zip)
            PedWar.asi, README.md, INSTALL.txt, LICENSE
    and, when -KeroseneDir is given, also
        dist\PedWar-<version>-with-Kerosene-WorldAPI.zip
                                             (PedWar-0.5.5-with-Kerosene-WorldAPI.zip)
            the same files plus Kerosene.asi, Kerosene\ (its data folder) and
            LICENSE-Kerosene.

    The Kerosene tree must already be built (build\Kerosene.asi); this script does
    not build or modify it. The zip layout is the same one the release workflow
    builds on GitHub Actions.

.PARAMETER NoBuild
    Skip the Ped War build and package whatever PedWar.asi is already present.

.PARAMETER KeroseneDir
    Path to a built Kerosene checkout (the feat/ped-ammo branch). Its
    build\Kerosene.asi, data\ folder and LICENSE are bundled into the
    with-Kerosene zip. Omit it to make only the addon-only zip.
#>
[CmdletBinding()]
param(
    [switch]$NoBuild,
    [string]$KeroseneDir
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
    # `< nul` feeds EOF to build.bat's pause, so a scripted run never waits for a key.
    $buildBat = Join-Path $root 'build.bat'
    & cmd /c "`"$buildBat`" < nul"
    if ($LASTEXITCODE -ne 0) { throw "build.bat failed with exit code $LASTEXITCODE" }
}

if (-not (Test-Path -LiteralPath $asi)) {
    throw "PedWar.asi is missing; run the build first"
}

# Resolve and validate the optional Kerosene tree up front, so a typo fails
# before we spend time building zips.
$keroseneAsi = $null
$keroseneLicense = $null
$keroseneData = $null
if ($KeroseneDir) {
    $KeroseneDir = (Resolve-Path -LiteralPath $KeroseneDir).Path
    foreach ($candidate in @((Join-Path $KeroseneDir 'build\Kerosene.asi'), (Join-Path $KeroseneDir 'Kerosene.asi'))) {
        if (Test-Path -LiteralPath $candidate) { $keroseneAsi = $candidate; break }
    }
    if (-not $keroseneAsi) { throw "Kerosene.asi not found under $KeroseneDir; build that tree first" }
    $keroseneLicense = Join-Path $KeroseneDir 'LICENSE'
    if (-not (Test-Path -LiteralPath $keroseneLicense)) { throw "LICENSE not found under $KeroseneDir" }
    $keroseneData = Join-Path $KeroseneDir 'data'
    if (-not (Test-Path -LiteralPath $keroseneData)) { throw "data folder not found under $KeroseneDir" }
}

New-Item -ItemType Directory -Force -Path $dist | Out-Null

$pedwarFiles = @(
    $asi,
    (Join-Path $root 'README.md'),
    (Join-Path $root 'INSTALL.txt'),
    (Join-Path $root 'LICENSE')
)
foreach ($file in $pedwarFiles) {
    if (-not (Test-Path -LiteralPath $file)) { throw "Missing release file: $file" }
}

function New-ReleaseZip {
    param([string]$Name, [scriptblock]$Populate)

    $zip = Join-Path $dist $Name
    if (Test-Path -LiteralPath $zip) { Remove-Item -LiteralPath $zip -Force }

    $staging = Join-Path ([System.IO.Path]::GetTempPath()) ("pedwar-pkg-" + [Guid]::NewGuid().ToString('N'))
    New-Item -ItemType Directory -Force -Path $staging | Out-Null
    try {
        & $Populate $staging
        Compress-Archive -Path (Join-Path $staging '*') -DestinationPath $zip -Force
    }
    finally {
        Remove-Item -LiteralPath $staging -Recurse -Force -ErrorAction SilentlyContinue
    }

    $size = (Get-Item -LiteralPath $zip).Length
    Write-Host ("Packaged {0} ({1:N0} bytes)" -f $zip, $size)
    return $zip
}

$baseZip = New-ReleaseZip -Name "PedWar-$version.zip" -Populate {
    param($staging)
    foreach ($file in $pedwarFiles) { Copy-Item -LiteralPath $file -Destination $staging -Force }
}

if ($keroseneAsi) {
    New-ReleaseZip -Name "PedWar-$version-with-Kerosene-WorldAPI.zip" -Populate {
        param($staging)
        foreach ($file in $pedwarFiles) { Copy-Item -LiteralPath $file -Destination $staging -Force }
        Copy-Item -LiteralPath $keroseneAsi -Destination (Join-Path $staging 'Kerosene.asi') -Force
        Copy-Item -LiteralPath $keroseneLicense -Destination (Join-Path $staging 'LICENSE-Kerosene') -Force
        Copy-Item -LiteralPath $keroseneData -Destination (Join-Path $staging 'Kerosene') -Recurse -Force
    } | Out-Null
}
