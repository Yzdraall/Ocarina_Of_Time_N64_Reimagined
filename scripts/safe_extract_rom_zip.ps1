[CmdletBinding()]
param(
    [string]$OutputRomPath = ''
)

$ErrorActionPreference = 'Stop'

$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$romsDir = Join-Path $repoRoot 'roms'
if ([string]::IsNullOrWhiteSpace($OutputRomPath)) {
    $OutputRomPath = Join-Path $romsDir 'oot_base.z64'
}

$configYmlPath = Join-Path $repoRoot 'external\Shipwright\soh\assets\yml\config.yml'
if (-not (Test-Path -LiteralPath $configYmlPath -PathType Leaf)) {
    throw "Shipwright config.yml not found at '$configYmlPath'."
}

# Parse authoritative SHA-1 table from external/Shipwright/soh/assets/yml/config.yml
$supportedRoms = @{}
$currentHash = $null
$currentName = $null
$currentOut = 'oot.o2r'
foreach ($line in [System.IO.File]::ReadAllLines($configYmlPath)) {
    if ($line -match '^\s*([0-9a-fA-F]{40})\s*:\s*$') {
        if ($currentHash) {
            $supportedRoms[$currentHash] = @{ Name = $currentName; Out = $currentOut }
        }
        $currentHash = $matches[1].ToLowerInvariant()
        $currentName = ''
        $currentOut = 'oot.o2r'
    } elseif ($currentHash -and $line -match '^\s+name:\s*(.+?)\s*$') {
        $currentName = $matches[1]
    } elseif ($currentHash -and $line -match '^\s+binary:\s*(.+?)\s*$') {
        $currentOut = $matches[1]
    }
}
if ($currentHash) {
    $supportedRoms[$currentHash] = @{ Name = $currentName; Out = $currentOut }
}

# 1. Locate Downloads folder via KnownFolder GUID {374DE290-123F-4565-9164-39C4925E467B} (non-recursive)
$regPath = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Explorer\User Shell Folders'
$knownDownloads = (Get-ItemProperty -Path $regPath -Name '{374DE290-123F-4565-9164-39C4925E467B}' -ErrorAction SilentlyContinue).'{374DE290-123F-4565-9164-39C4925E467B}'
if (-not [string]::IsNullOrWhiteSpace($knownDownloads)) {
    $knownDownloads = [Environment]::ExpandEnvironmentVariables($knownDownloads)
}

$candidateDirs = [System.Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
foreach ($d in @($knownDownloads, (Join-Path $env:USERPROFILE 'Downloads'), 'D:\Downloads')) {
    if (-not [string]::IsNullOrWhiteSpace($d) -and (Test-Path -LiteralPath $d -PathType Container)) {
        [void]$candidateDirs.Add([IO.Path]::GetFullPath($d))
    }
}

$zips = @()
foreach ($dir in $candidateDirs) {
    $zips += Get-ChildItem -LiteralPath $dir -Filter '*.zip' -File -ErrorAction SilentlyContinue
}
$zips = $zips | Sort-Object LastWriteTime -Descending

if ($zips.Count -eq 0) {
    throw "No .zip file found in active Downloads folder(s)."
}

# Pick most recent zip matching OoT/Zelda or simply the most recent zip
$targetZip = $zips | Where-Object { $_.Name -match '(?i)zelda|ocarina|oot' } | Select-Object -First 1
if (-not $targetZip) {
    $targetZip = $zips[0]
}

Write-Host "============================================================"
Write-Host "[SECURITY AUDIT] Target Archive: $($targetZip.Name)"
Write-Host "  Size          : $($targetZip.Length) bytes"
Write-Host "  LastWriteTime : $($targetZip.LastWriteTime.ToString('o'))"
Write-Host "============================================================"

# Check 1: Microsoft Defender CLI Scan
$mpCmd = Join-Path $env:ProgramFiles 'Windows Defender\MpCmdRun.exe'
if (-not (Test-Path -LiteralPath $mpCmd -PathType Leaf)) {
    $platDir = Get-ChildItem "$env:ProgramData\Microsoft Visual Studio" -ErrorAction SilentlyContinue | Out-Null
    $defPlat = Get-ChildItem "$env:ProgramData\Microsoft\Windows Defender\Platform" -Directory -ErrorAction SilentlyContinue | Sort-Object Name -Descending | Select-Object -First 1
    if ($defPlat) {
        $mpCmd = Join-Path $defPlat.FullName 'MpCmdRun.exe'
    }
}
if (-not (Test-Path -LiteralPath $mpCmd -PathType Leaf)) {
    throw "Microsoft Defender CLI (MpCmdRun.exe) not found. Refusing to extract without AV scan."
}

$defOut = & $mpCmd -Scan -ScanType 3 -File $targetZip.FullName 2>&1
$defExit = $LASTEXITCODE
if ($defExit -ne 0) {
    Write-Host "[CHECK 1/4] Microsoft Defender CLI : FAIL (exit=$defExit)" -ForegroundColor Red
    $defOut | ForEach-Object { Write-Host "  $_" }
    throw "SECURITY ALERT: Microsoft Defender flagged or failed scanning '$($targetZip.FullName)'."
}
Write-Host "[CHECK 1/4] Microsoft Defender CLI : PASS (exit=0, 0 threats)"

# Check 2, 3, 4: In-memory ZipArchive inspection (zero disk extraction)
Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem

$blacklistedExts = @('.exe','.dll','.scr','.bat','.cmd','.ps1','.vbs','.js','.hta','.lnk','.msi','.com','.jar')
$allowedSizes = @(33554432L, 67108864L)

$normalizedBytes = $null
$detectedFormat = $null
$internalTitle = $null
$gameId = $null
$sha1Hex = $null
$romEntryName = $null

$fs = [System.IO.File]::OpenRead($targetZip.FullName)
try {
    $archive = [System.IO.Compression.ZipArchive]::new($fs, [System.IO.Compression.ZipArchiveMode]::Read)
    foreach ($entry in $archive.Entries) {
        $fullName = $entry.FullName
        if ($fullName.Contains('..') -or $fullName.Contains(':') -or $fullName.StartsWith('/') -or $fullName.StartsWith('\')) {
            throw "SECURITY ALERT: Zip Slip path detected in entry '$fullName'."
        }
        $fileName = [System.IO.Path]::GetFileName($fullName)
        if (-not [string]::IsNullOrEmpty($fileName)) {
            $parts = $fileName.Split('.')
            for ($i = 1; $i -lt $parts.Length; $i++) {
                $ext = '.' + $parts[$i].ToLowerInvariant()
                if ($blacklistedExts -contains $ext) {
                    throw "SECURITY ALERT: Blacklisted executable/script extension '$ext' found in '$fullName'."
                }
            }
        }
        if ($entry.Length -gt 0 -and -not ($allowedSizes -contains $entry.Length)) {
            $ext = [System.IO.Path]::GetExtension($fileName).ToLowerInvariant()
            if (@('.z64', '.n64', '.v64', '.rom') -contains $ext) {
                throw "SECURITY ALERT: Suspicious ROM size $($entry.Length) bytes in '$fullName' (expected 32 MB or 64 MB)."
            }
        }
    }

    $romEntries = @($archive.Entries | Where-Object { $_.Length -gt 0 -and ($allowedSizes -contains $_.Length) })
    if ($romEntries.Count -ne 1) {
        throw "SECURITY ALERT: Expected exactly 1 32MB/64MB ROM entry, found $($romEntries.Count)."
    }

    $romEntry = $romEntries[0]
    $romEntryName = $romEntry.FullName
    Write-Host "[CHECK 2/4] In-memory Zip Audit     : PASS (1 entry '$romEntryName', $($romEntry.Length) bytes, 0 ZipSlip, 0 blacklisted ext)"

    $stream = $romEntry.Open()
    try {
        $buf = New-Object byte[] ($romEntry.Length)
        $readTotal = 0
        while ($readTotal -lt $buf.Length) {
            $n = $stream.Read($buf, $readTotal, $buf.Length - $readTotal)
            if ($n -le 0) { break }
            $readTotal += $n
        }
        if ($readTotal -ne $buf.Length) {
            throw "SECURITY ALERT: Incomplete zip stream read ($readTotal / $($buf.Length))."
        }

        $b0 = $buf[0]; $b1 = $buf[1]; $b2 = $buf[2]; $b3 = $buf[3]
        if ($b0 -eq 0x4D -and $b1 -eq 0x5A) {
            throw "SECURITY ALERT: Windows PE 'MZ' header detected inside ROM candidate!"
        }

        if ($b0 -eq 0x80 -and $b1 -eq 0x37 -and $b2 -eq 0x12 -and $b3 -eq 0x40) {
            $detectedFormat = '.z64 (Big-Endian)'
        } elseif ($b0 -eq 0x37 -and $b1 -eq 0x80 -and $b2 -eq 0x40 -and $b3 -eq 0x12) {
            $detectedFormat = '.v64 (Byte-Swapped -> normalized to .z64)'
            for ($i = 0; $i + 1 -lt $buf.Length; $i += 2) {
                $t = $buf[$i]; $buf[$i] = $buf[$i + 1]; $buf[$i + 1] = $t
            }
        } elseif ($b0 -eq 0x40 -and $b1 -eq 0x12 -and $b2 -eq 0x37 -and $b3 -eq 0x80) {
            $detectedFormat = '.n64 (Little-Endian -> normalized to .z64)'
            for ($i = 0; $i + 3 -lt $buf.Length; $i += 4) {
                $t0 = $buf[$i]; $t1 = $buf[$i + 1]; $t2 = $buf[$i + 2]; $t3 = $buf[$i + 3]
                $buf[$i] = $t3; $buf[$i + 1] = $t2; $buf[$i + 2] = $t1; $buf[$i + 3] = $t0
            }
        } else {
            throw ("SECURITY ALERT: Invalid N64 magic bytes: {0:X2} {1:X2} {2:X2} {3:X2}" -f $b0, $b1, $b2, $b3)
        }

        $internalTitle = [System.Text.Encoding]::ASCII.GetString($buf, 0x20, 20).TrimEnd([char]0, ' ')
        $gameId = [System.Text.Encoding]::ASCII.GetString($buf, 0x3B, 4)
        if ($internalTitle -notmatch 'THE LEGEND OF ZELDA') {
            throw "SECURITY ALERT: Unexpected N64 internal header @ 0x20: '$internalTitle'"
        }
        Write-Host ("[CHECK 3/4] Magic Bytes & Header    : PASS ({0:X2} {1:X2} {2:X2} {3:X2}, {4}, Title='{5}', GameID='{6}')" -f $b0,$b1,$b2,$b3,$detectedFormat,$internalTitle,$gameId)

        $sha1Obj = [System.Security.Cryptography.SHA1]::Create()
        try {
            $hashBytes = $sha1Obj.ComputeHash($buf)
            $sha1Hex = ([BitConverter]::ToString($hashBytes) -replace '-', '').ToLowerInvariant()
        } finally {
            $sha1Obj.Dispose()
        }

        if (-not $supportedRoms.ContainsKey($sha1Hex)) {
            Write-Host "[CHECK 4/4] SHA-1 Verification      : UNSUPPORTED REVISION ($sha1Hex)" -ForegroundColor Yellow
            exit 3
        }
        $romMeta = $supportedRoms[$sha1Hex]
        Write-Host "[CHECK 4/4] SHA-1 Verification      : PASS ($sha1Hex -> $($romMeta.Name) [$($romMeta.Out)])"
        $normalizedBytes = $buf
    } finally {
        $stream.Dispose()
    }
} finally {
    $fs.Dispose()
}

# Check 5: Write ONLY validated .z64 ROM into ignored roms/ directory
New-Item -ItemType Directory -Force -Path $romsDir | Out-Null
[System.IO.File]::WriteAllBytes($OutputRomPath, $normalizedBytes)
Write-Host "[CHECK 5/5] Safe Extraction         : PASS -> roms/$([IO.Path]::GetFileName($OutputRomPath)) ($($normalizedBytes.Length) bytes)"
exit 0
