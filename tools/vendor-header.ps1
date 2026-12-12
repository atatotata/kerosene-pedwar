<#
.SYNOPSIS
    Refresh the vendored Kerosene addon header from a trainer include directory.

.DESCRIPTION
    Copies kerosene_addon.h from a Kerosene checkout into include\ and rewrites
    include\VENDORED.md with the source repository, branch, commit and date.

    Run this from a machine that has the trainer checkout when the upstream
    header changes. The build itself never needs the checkout.

.PARAMETER From
    The trainer include directory that holds kerosene_addon.h,
    e.g. C:\src\kerosene\include.

.PARAMETER Repo
    Source repository URL recorded in VENDORED.md. Defaults to the git origin
    of the checkout that contains -From, or the public Kerosene URL.

.PARAMETER Branch
    Source branch recorded in VENDORED.md. Defaults to the current git branch.

.PARAMETER Commit
    Source commit recorded in VENDORED.md. Defaults to the checkout's HEAD.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string]$From,

    [string]$Repo,
    [string]$Branch,
    [string]$Commit
)

$ErrorActionPreference = 'Stop'

$From = (Resolve-Path -LiteralPath $From).Path
$sourceHeader = Join-Path $From 'kerosene_addon.h'
if (-not (Test-Path -LiteralPath $sourceHeader)) {
    throw "Can't find $sourceHeader"
}

# Best-effort git lookups; fall back to sensible defaults when -From is not in a repo.
if (-not $Repo) {
    try {
        $url = (& git -C $From remote get-url origin 2>$null)
        if ($LASTEXITCODE -eq 0 -and $url) {
            $Repo = $url
        }
    } catch { }
}
if (-not $Repo) { $Repo = 'https://github.com/ACDevkit/Kerosene' }

if (-not $Branch) {
    try {
        $name = (& git -C $From rev-parse --abbrev-ref HEAD 2>$null)
        if ($LASTEXITCODE -eq 0 -and $name) { $Branch = $name.Trim() }
    } catch { }
}
if (-not $Branch) { $Branch = 'unknown' }

if (-not $Commit) {
    try {
        $sha = (& git -C $From rev-parse HEAD 2>$null)
        if ($LASTEXITCODE -eq 0 -and $sha) { $Commit = $sha.Trim() }
    } catch { }
}
if (-not $Commit) { $Commit = 'unknown' }

$root = Split-Path -Parent $PSScriptRoot
$destDir = Join-Path $root 'include'
$destHeader = Join-Path $destDir 'kerosene_addon.h'
New-Item -ItemType Directory -Force -Path $destDir | Out-Null

Copy-Item -LiteralPath $sourceHeader -Destination $destHeader -Force

# Read the ABI straight from the header so the note can't drift.
$abi = 'unknown'
$m = Select-String -LiteralPath $destHeader -Pattern 'KEROSENE_ADDON_ABI_MAJOR\s+(\d+)u' | Select-Object -First 1
$n = Select-String -LiteralPath $destHeader -Pattern 'KEROSENE_ADDON_ABI_MINOR\s+(\d+)u' | Select-Object -First 1
if ($m -and $n) { $abi = "$($m.Matches[0].Groups[1].Value).$($n.Matches[0].Groups[1].Value)" }

$shortCommit = if ($Commit -ne 'unknown' -and $Commit.Length -ge 7) { $Commit.Substring(0, 7) } else { $Commit }
$today = Get-Date -Format 'yyyy-MM-dd'

$lines = @(
    '# Vendored header',
    '',
    '`include/kerosene_addon.h` is a verbatim copy of the Kerosene addon API header.',
    'It is vendored so Ped War builds without a Kerosene trainer checkout.',
    '',
    "- **Source repo:** $Repo",
    "- **Branch:** ``$Branch``",
    "- **Commit:** ``$Commit`` (``$shortCommit``)",
    "- **Addon ABI:** $abi (World API)",
    "- **Vendored:** $today",
    '- **License:** MIT (same as Kerosene; see `../LICENSE`)',
    '',
    'Do not edit the header by hand. Refresh it with `tools/vendor-header.ps1`, which',
    'copies a current header from a trainer include directory and rewrites this file.',
    ''
)

$stamp = Join-Path $destDir 'VENDORED.md'
Set-Content -LiteralPath $stamp -Value $lines -Encoding utf8

Write-Host "Vendored $sourceHeader -> $destHeader"
Write-Host "Updated $stamp (ABI $abi, $shortCommit)"
