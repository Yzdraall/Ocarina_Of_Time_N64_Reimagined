[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'

$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$vcpkgRoot = Join-Path $repoRoot 'build\.vcpkg'
$depsMarker = Join-Path $vcpkgRoot '.oot_deps_installed_9_3_1'
$vcpkgExe = Join-Path $vcpkgRoot 'vcpkg.exe'

$packages = @(
    'zlib', 'bzip2', 'libzip', 'libpng', 'sdl2', 'sdl2-net',
    'glew', 'glfw3', 'nlohmann-json', 'tinyxml2', 'spdlog',
    'libogg', 'libvorbis', 'opus', 'opusfile'
)

if ((Test-Path -LiteralPath $vcpkgExe -PathType Leaf) -and (Test-Path -LiteralPath $depsMarker -PathType Leaf)) {
    Write-Host "[ensure_vcpkg] Shared vcpkg cache ready at $vcpkgRoot"
    exit 0
}

. (Join-Path $PSScriptRoot 'toolchain_env.ps1')

if ((Test-Path -LiteralPath (Join-Path $vcpkgRoot '.git') -PathType Container) -and -not (Test-Path -LiteralPath $vcpkgExe -PathType Leaf)) {
    Write-Host "[ensure_vcpkg] Healing existing vcpkg checkout at $vcpkgRoot..."
    & git -C $vcpkgRoot reset --hard HEAD
    if ($LASTEXITCODE -eq 0) {
        & git -C $vcpkgRoot clean -fd
    } else {
        Write-Host "[ensure_vcpkg] Checkout repair failed, removing and re-cloning..."
        Remove-Item -LiteralPath $vcpkgRoot -Recurse -Force -ErrorAction SilentlyContinue
    }
}

if (-not (Test-Path -LiteralPath (Join-Path $vcpkgRoot '.git') -PathType Container)) {
    Write-Host "[ensure_vcpkg] Cloning microsoft/vcpkg into build/.vcpkg..."
    New-Item -ItemType Directory -Force -Path (Split-Path $vcpkgRoot -Parent) | Out-Null
    & git clone --depth 1 https://github.com/microsoft/vcpkg.git $vcpkgRoot
    if ($LASTEXITCODE -ne 0) {
        throw "Failed to clone vcpkg."
    }
}

if (-not (Test-Path -LiteralPath $vcpkgExe -PathType Leaf)) {
    Write-Host "[ensure_vcpkg] Bootstrapping vcpkg..."
    Push-Location $vcpkgRoot
    try {
        & cmd /c "bootstrap-vcpkg.bat -disableMetrics"
        if ($LASTEXITCODE -ne 0) {
            throw "bootstrap-vcpkg.bat failed with exit code $LASTEXITCODE."
        }
    } finally {
        Pop-Location
    }
}

Write-Host "[ensure_vcpkg] Installing Shipwright x64-windows-static dependencies..."
$env:VCPKG_DEFAULT_TRIPLET = 'x64-windows-static'
Push-Location $vcpkgRoot
try {
    & $vcpkgExe install --triplet x64-windows-static @packages
    if ($LASTEXITCODE -ne 0) {
        throw "vcpkg install failed with exit code $LASTEXITCODE."
    }
} finally {
    Pop-Location
}

Set-Content -LiteralPath $depsMarker -Value "ok" -NoNewline
Write-Host "[ensure_vcpkg] Dependencies installed and cached cleanly."
