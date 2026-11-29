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

# git writes the patch itself (--output): capturing `git diff` through PowerShell would decode it with the console
# code page and corrupt every non-ASCII byte (e.g. the Japanese debug strings in Shipwright's C sources).
function Export-SubmoduleDiff([string]$repo, [string]$patchPath, [string[]]$extraArgs) {
    $tmp = "$patchPath.tmp"
    # New files are untracked, so `git diff` would leave them out (and -ResetSubmodules would then delete them):
    # mark them intent-to-add for the diff, then restore the index.
    & git -C $repo add --intent-to-add --all
    if ($LASTEXITCODE -ne 0) { throw "git add --intent-to-add failed in $repo" }
    & git -C $repo diff --binary @extraArgs "--output=$tmp"
    $diffExit = $LASTEXITCODE
    & git -C $repo reset --quiet
    if ($diffExit -ne 0) { throw "git diff failed in $repo" }
    if ((Get-Item -LiteralPath $tmp).Length -eq 0) {
        Remove-Item -LiteralPath $tmp -Force
        return
    }
    Move-Item -LiteralPath $tmp -Destination $patchPath -Force
    Write-Host "[export_patches] Wrote patches/$(Split-Path $patchPath -Leaf) ($(([IO.FileInfo]$patchPath).Length) bytes)"
}

Export-SubmoduleDiff $shipRepo (Join-Path $patchesDir '01-shipwright.patch') @('--ignore-submodules')
Export-SubmoduleDiff $lusRepo (Join-Path $patchesDir '02-libultraship.patch') @()

if ($ResetSubmodules) {
    & git -C $lusRepo checkout -- .
    & git -C $lusRepo clean -fd
    & git -C $shipRepo checkout -- .
    & git -C $shipRepo clean -fd
    Write-Host "[export_patches] Reset submodules to pristine pinned state."
}
