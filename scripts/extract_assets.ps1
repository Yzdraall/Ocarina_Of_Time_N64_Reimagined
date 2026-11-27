[CmdletBinding()]
param(
    [string]$RomPath = '',
    [string]$BuildConfig = 'RelWithDebInfo'
)

$ErrorActionPreference = 'Stop'

$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$romsDir = Join-Path $repoRoot 'roms'
$runtimeAssetsDir = Join-Path $repoRoot 'runtime_assets'
$stagingDir = Join-Path $runtimeAssetsDir '.staging'
$shipwrightRoot = Join-Path $repoRoot 'external\Shipwright'
$configYmlPath = Join-Path $shipwrightRoot 'soh\assets\yml\config.yml'

if (-not (Test-Path -LiteralPath $configYmlPath -PathType Leaf)) {
    throw "Shipwright assets config.yml not found at '$configYmlPath'. Ensure external/Shipwright is initialized."
}

# Synchronized 1:1 from external/Shipwright/soh/assets/yml/config.yml
$supportedRoms = @{}
$currentHash = $null
$currentName = $null
$currentOut = 'oot.o2r'
foreach ($line in [System.IO.File]::ReadAllLines($configYmlPath)) {
    if ($line -match '^\s*([0-9a-fA-F]{40})\s*:\s*$') {
        if ($currentHash) {
            $supportedRoms[$currentHash.ToUpperInvariant()] = @{ Name = $currentName; Out = $currentOut }
        }
        $currentHash = $matches[1].ToUpperInvariant()
        $currentName = ''
        $currentOut = 'oot.o2r'
    } elseif ($currentHash -and $line -match '^\s+name:\s*(.+?)\s*$') {
        $currentName = $matches[1]
    } elseif ($currentHash -and $line -match '^\s+binary:\s*(.+?)\s*$') {
        $currentOut = $matches[1]
    }
}
if ($currentHash) {
    $supportedRoms[$currentHash.ToUpperInvariant()] = @{ Name = $currentName; Out = $currentOut }
}

function Convert-N64RomToBigEndian([string]$SourcePath, [string]$DestPath) {
    $bytes = [System.IO.File]::ReadAllBytes($SourcePath)
    if ($bytes.Length -lt 4) {
        throw "ROM file too small: $SourcePath"
    }
    $m0 = $bytes[0]; $m1 = $bytes[1]; $m2 = $bytes[2]; $m3 = $bytes[3]
    if ($m0 -eq 0x4D -and $m1 -eq 0x5A) {
        throw "SECURITY ALERT: Windows PE 'MZ' header detected in '$SourcePath'."
    } elseif ($m0 -eq 0x80 -and $m1 -eq 0x37 -and $m2 -eq 0x12 -and $m3 -eq 0x40) {
        return $SourcePath
    } elseif ($m0 -eq 0x37 -and $m1 -eq 0x80 -and $m2 -eq 0x40 -and $m3 -eq 0x12) {
        for ($i = 0; $i + 1 -lt $bytes.Length; $i += 2) {
            $tmp = $bytes[$i]; $bytes[$i] = $bytes[$i + 1]; $bytes[$i + 1] = $tmp
        }
    } elseif ($m0 -eq 0x40 -and $m1 -eq 0x12 -and $m2 -eq 0x37 -and $m3 -eq 0x80) {
        for ($i = 0; $i + 3 -lt $bytes.Length; $i += 4) {
            $b0 = $bytes[$i]; $b1 = $bytes[$i + 1]; $b2 = $bytes[$i + 2]; $b3 = $bytes[$i + 3]
            $bytes[$i] = $b3; $bytes[$i + 1] = $b2; $bytes[$i + 2] = $b1; $bytes[$i + 3] = $b0
        }
    } else {
        throw ("Unrecognized N64 ROM magic bytes in '{0}': 0x{1:X2}{2:X2}{3:X2}{4:X2}" -f $SourcePath,$m0,$m1,$m2,$m3)
    }
    New-Item -ItemType Directory -Force -Path ([IO.Path]::GetDirectoryName($DestPath)) | Out-Null
    [System.IO.File]::WriteAllBytes($DestPath, $bytes)
    return $DestPath
}

if ([string]::IsNullOrWhiteSpace($RomPath)) {
    if (Test-Path -LiteralPath $romsDir -PathType Container) {
        $found = Get-ChildItem -LiteralPath $romsDir -File | Where-Object {
            @('.z64', '.n64', '.v64', '.rom') -contains $_.Extension.ToLowerInvariant()
        } | Select-Object -First 1
        if ($found) {
            $RomPath = $found.FullName
        }
    }
}

if ([string]::IsNullOrWhiteSpace($RomPath) -or -not (Test-Path -LiteralPath $RomPath -PathType Leaf)) {
    Write-Host "[extract_assets] MISSING_BASE_ROM: No supported OoT N64/GC ROM found in 'roms/'." -ForegroundColor Yellow
    Write-Host "Place your legally dumped ROM (.z64 / .n64 / .v64) inside: roms/"
    Write-Host "Supported SHA-1 hashes (big-endian .z64):"
    foreach ($kv in ($supportedRoms.GetEnumerator() | Sort-Object { $_.Value.Name })) {
        Write-Host ("  - {0,-54} SHA-1: {1}" -f $kv.Value.Name, $kv.Key.ToLowerInvariant())
    }
    exit 2
}

New-Item -ItemType Directory -Force -Path $runtimeAssetsDir, $stagingDir | Out-Null

$stagedZ64 = Join-Path $stagingDir 'base_rom.z64'
$normalizedRom = Convert-N64RomToBigEndian $RomPath $stagedZ64
$sha1 = (Get-FileHash -LiteralPath $normalizedRom -Algorithm SHA1).Hash.ToUpperInvariant()

if (-not $supportedRoms.ContainsKey($sha1)) {
    Write-Host "[extract_assets] UNSUPPORTED_ROM_HASH: SHA-1 $($sha1.ToLowerInvariant()) is not in Shipwright 9.3.1 config.yml." -ForegroundColor Red
    exit 3
}

$romMeta = $supportedRoms[$sha1]
Write-Host "[extract_assets] Verified ROM: $($romMeta.Name) (SHA-1: $($sha1.ToLowerInvariant())) -> $($romMeta.Out)"

& (Join-Path $PSScriptRoot 'apply_patches.ps1')
& (Join-Path $PSScriptRoot 'ensure_vcpkg.ps1')
. (Join-Path $PSScriptRoot 'toolchain_env.ps1')

$preset = $BuildConfig.ToLowerInvariant()
$buildDir = Join-Path $repoRoot "build\$preset"

& cmake -S $repoRoot -B $buildDir -G Ninja "-DCMAKE_BUILD_TYPE=$BuildConfig" "-DCMAKE_C_COMPILER=cl" "-DCMAKE_CXX_COMPILER=cl" "-DOOT_BUILD_ENGINE=ON"
if ($LASTEXITCODE -ne 0) {
    throw "CMake configure with OOT_BUILD_ENGINE=ON failed."
}

& cmake --build $buildDir --target soh-torch GenerateSohOtr
if ($LASTEXITCODE -ne 0) {
    throw "Building soh-torch / GenerateSohOtr failed."
}

$sohTorch = Get-ChildItem -Path $buildDir -Filter 'soh-torch.exe' -Recurse -ErrorAction SilentlyContinue | Select-Object -First 1
if (-not $sohTorch) {
    throw "soh-torch.exe not found under $buildDir."
}

Write-Host "[extract_assets] Running soh-torch extractor..."
$ymlSrc = Join-Path $shipwrightRoot 'soh\assets\yml'
& $sohTorch.FullName --src $ymlSrc --dest $runtimeAssetsDir --version 9.3.1 $normalizedRom
if ($LASTEXITCODE -ne 0) {
    throw "Asset extraction failed with exit code $LASTEXITCODE."
}

Remove-Item -LiteralPath (Join-Path $runtimeAssetsDir 'torch.hash.yml') -Force -ErrorAction SilentlyContinue
Remove-Item -LiteralPath $stagingDir -Recurse -Force -ErrorAction SilentlyContinue

$sohO2r = Get-ChildItem -Path $buildDir -Filter 'soh.o2r' -Recurse -ErrorAction SilentlyContinue | Select-Object -First 1
if (-not $sohO2r) {
    throw "Generated soh.o2r not found under $buildDir."
}
Copy-Item -LiteralPath $sohO2r.FullName -Destination (Join-Path $runtimeAssetsDir 'soh.o2r') -Force

$runtimeYmlDir = Join-Path $runtimeAssetsDir 'assets'
New-Item -ItemType Directory -Force -Path $runtimeYmlDir | Out-Null
Copy-Item -Path (Join-Path $ymlSrc '*') -Destination $runtimeYmlDir -Recurse -Force

Write-Host "[extract_assets] Assets extracted cleanly into runtime_assets/ (outside Git):"
Get-ChildItem -LiteralPath $runtimeAssetsDir -Filter '*.o2r' | Select-Object Name, Length | Format-Table -AutoSize
exit 0
