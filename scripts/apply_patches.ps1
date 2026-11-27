[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'

$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$patchesDir = Join-Path $repoRoot 'patches'

$targets = @(
    @{ Name = 'Shipwright'; Repo = (Join-Path $repoRoot 'external\Shipwright'); Patch = (Join-Path $patchesDir '01-shipwright.patch') },
    @{ Name = 'libultraship'; Repo = (Join-Path $repoRoot 'external\Shipwright\libultraship'); Patch = (Join-Path $patchesDir '02-libultraship.patch') }
)

foreach ($t in $targets) {
    if (-not (Test-Path -LiteralPath $t.Patch -PathType Leaf)) {
        continue
    }
    $patchInfo = [IO.FileInfo]::new($t.Patch)
    if ($patchInfo.Length -eq 0) {
        continue
    }

    # Check if already applied
    $prevEap = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    & git -C $t.Repo apply --reverse --check $t.Patch 2>&1 | Out-Null
    $isApplied = ($LASTEXITCODE -eq 0)
    $ErrorActionPreference = $prevEap
    if ($isApplied) {
        Write-Host "[apply_patches] $($t.Name): patch already applied."
        continue
    }

    & git -C $t.Repo apply --check $t.Patch
    if ($LASTEXITCODE -ne 0) {
        throw "[apply_patches] $($t.Name): patch '$($t.Patch)' cannot apply cleanly!"
    }
    & git -C $t.Repo apply $t.Patch
    if ($LASTEXITCODE -ne 0) {
        throw "[apply_patches] $($t.Name): git apply failed."
    }
    Write-Host "[apply_patches] $($t.Name): applied $([IO.Path]::GetFileName($t.Patch))."
}
