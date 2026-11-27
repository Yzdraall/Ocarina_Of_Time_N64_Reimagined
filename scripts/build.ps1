[CmdletBinding()]
param(
    [ValidateSet('RelWithDebInfo', 'Release', 'Both')]
    [string]$Config = 'RelWithDebInfo',
    [string]$Target = '',
    [switch]$BuildEngine,
    [switch]$SkipEngine,
    [switch]$Clean
)

$ErrorActionPreference = 'Stop'

$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$useEngine = -not $SkipEngine
if ($BuildEngine) { $useEngine = $true }

if ($useEngine) {
    & (Join-Path $PSScriptRoot 'apply_patches.ps1')
    & (Join-Path $PSScriptRoot 'ensure_vcpkg.ps1')
}

. (Join-Path $PSScriptRoot 'toolchain_env.ps1')

$configs = if ($Config -eq 'Both') { @('RelWithDebInfo', 'Release') } else { @($Config) }

foreach ($cfg in $configs) {
    $preset = $cfg.ToLowerInvariant()
    $buildDir = Join-Path $repoRoot "build\$preset"

    if ($Clean -and (Test-Path -LiteralPath $buildDir)) {
        Remove-Item -LiteralPath $buildDir -Recurse -Force
    }

    $engineFlag = if ($useEngine) { 'ON' } else { 'OFF' }
    Write-Host "[build] Configuring $cfg (OOT_BUILD_ENGINE=$engineFlag)..."
    & cmake -S $repoRoot -B $buildDir -G Ninja "-DCMAKE_BUILD_TYPE=$cfg" "-DCMAKE_C_COMPILER=cl" "-DCMAKE_CXX_COMPILER=cl" "-DOOT_BUILD_ENGINE=$engineFlag"
    if ($LASTEXITCODE -ne 0) {
        throw "CMake configure failed for $cfg."
    }

    Write-Host "[build] Building $cfg..."
    if ([string]::IsNullOrWhiteSpace($Target)) {
        & cmake --build $buildDir
    } else {
        & cmake --build $buildDir --target $Target
    }
    if ($LASTEXITCODE -ne 0) {
        throw "CMake build failed for $cfg."
    }
}

Write-Host "[build] Completed successfully."
