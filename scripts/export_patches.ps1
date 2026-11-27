[CmdletBinding()]
param(
    [switch]$ResetSubmodules
)

$ErrorActionPreference = 'Stop'

$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$patchesDir = Join-Path $repoRoot 'patches'
New-Item -ItemType Directory -Force -Path $patchesDir | Out-Null

$shipRepo = Join-Path $repoRoot 'external\Shipwright'
$lusRepo = Join-Path $repoRoot 'external\Shipwright\libultraship'

$shipDiff = & git -C $shipRepo diff --binary --ignore-submodules
if ($LASTEXITCODE -ne 0) { throw "git diff failed in external/Shipwright" }
$shipPatch = Join-Path $patchesDir '01-shipwright.patch'
if ($shipDiff) {
    [System.IO.File]::WriteAllText($shipPatch, (($shipDiff -join "`n") + "`n"), [System.Text.UTF8Encoding]::new($false))
    Write-Host "[export_patches] Wrote patches/01-shipwright.patch ($(([IO.FileInfo]$shipPatch).Length) bytes)"
}

$lusDiff = & git -C $lusRepo diff --binary
if ($LASTEXITCODE -ne 0) { throw "git diff failed in libultraship" }
$lusPatch = Join-Path $patchesDir '02-libultraship.patch'
if ($lusDiff) {
    [System.IO.File]::WriteAllText($lusPatch, (($lusDiff -join "`n") + "`n"), [System.Text.UTF8Encoding]::new($false))
    Write-Host "[export_patches] Wrote patches/02-libultraship.patch ($(([IO.FileInfo]$lusPatch).Length) bytes)"
}

if ($ResetSubmodules) {
    & git -C $lusRepo checkout -- .
    & git -C $lusRepo clean -fd
    & git -C $shipRepo checkout -- .
    & git -C $shipRepo clean -fd
    Write-Host "[export_patches] Reset submodules to pristine pinned state."
}
