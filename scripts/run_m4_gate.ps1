<#
.SYNOPSIS
    M4.1 gate: runs --mod-test=m4 as Vanilla / Profile_Perf / Profile_Ultra, compares the reference captures
    against Vanilla, then re-runs the M1 / M2 / M3 suites as non-regression.

.DESCRIPTION
    Every run happens in the real soh.exe (x64\Release). "Vanilla" is the same binary with every M4 feature
    switched off through OOT_M4 (forward depth, 8-bit scene, no MSAA / aniso / mips / post / emissive).
    Reports: benchmarks\m4_<profile>[_vanilla].json, captures\m4\<variant>\*.png, and a summary printed here.
    Exit code 0 only when every suite passes.
#>
[CmdletBinding()]
param(
    [switch]$SkipNonRegression,
    # Short dev loop: only these runs (e.g. -Only perf or -Only vanilla,perf). Default: all.
    [string[]]$Only = @(),
    [string]$Exe = 'x64\Release\soh.exe',
    [int]$TimeoutSec = 180,
    # Dev only: extra OOT_M4 overrides appended to every selected run (e.g. -M4Extra 'points=8').
    [string]$M4Extra = ''
)

$ErrorActionPreference = 'Continue'
. (Join-Path $PSScriptRoot 'SohProcess.ps1')
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
Set-Location $repo
$logDir = Join-Path $repo 'benchmarks\m4_gate_logs'
New-Item -ItemType Directory -Force -Path $logDir | Out-Null

$vanillaM4 = 'rz=0,hdr=0,msaa=1,a2c=0,aniso=1,mips=0,bloom=0,tonemap=0,cas=0,emissive=1'
$runs = @(
    @{ Name = 'vanilla'; Suite = 'm4'; Profile = 'perf'; M4 = $vanillaM4; Tag = 'vanilla' },
    @{ Name = 'perf'; Suite = 'm4'; Profile = 'perf'; M4 = ''; Tag = '' },
    @{ Name = 'ultra'; Suite = 'm4'; Profile = 'ultra'; M4 = ''; Tag = '' }
)
if (-not $SkipNonRegression) {
    $runs += @(
        @{ Name = 'm1'; Suite = 'm1'; Profile = 'perf'; M4 = ''; Tag = '' },
        @{ Name = 'm2'; Suite = 'm2'; Profile = 'perf'; M4 = ''; Tag = '' },
        # M3 runs one process per interpolation rate (--interp-fps): with the M4 renderer the four rates no longer
        # fit in one 180 s launch. Each process runs the full M3 verdict (teleport, cut, culling, leak, 20 Hz).
        @{ Name = 'm3_20'; Suite = 'm3'; Profile = 'perf'; M4 = ''; Tag = ''; Extra = @('--interp-fps=20') },
        @{ Name = 'm3_60'; Suite = 'm3'; Profile = 'perf'; M4 = ''; Tag = ''; Extra = @('--interp-fps=60') },
        @{ Name = 'm3_120'; Suite = 'm3'; Profile = 'perf'; M4 = ''; Tag = ''; Extra = @('--interp-fps=120') },
        @{ Name = 'm3_240'; Suite = 'm3'; Profile = 'perf'; M4 = ''; Tag = ''; Extra = @('--interp-fps=240') }
    )
}

$Only = @($Only | ForEach-Object { $_ -split ',' } | Where-Object { $_ })
if ($Only.Count -gt 0) {
    $runs = @($runs | Where-Object { $Only -contains $_.Name -or ($Only -contains 'm3' -and $_.Name -like 'm3_*') })
}
if ($runs.Count -eq 0) { Write-Host 'M4 gate: no run selected'; exit 2 }
# The engine saves its settings on exit: restore them after every run so no run leaks into the next.
$config = Join-Path $repo 'runtime_assets\shipofharkinian.json'
$configBackup = Join-Path ([IO.Path]::GetTempPath()) 'oot_m4_gate.shipofharkinian.json'
if (Test-Path $config) { Copy-Item -LiteralPath $config -Destination $configBackup -Force }

$results = @()
foreach ($r in $runs) {
    $m4 = (@($r.M4, $M4Extra) | Where-Object { $_ }) -join ','
    if ($m4) { $env:OOT_M4 = $m4 } else { Remove-Item Env:OOT_M4 -ErrorAction SilentlyContinue }
    if ($r.Tag) { $env:OOT_M4_TAG = $r.Tag } else { Remove-Item Env:OOT_M4_TAG -ErrorAction SilentlyContinue }
    $capDir = if ($r.Suite -eq 'm4') { "captures/m4/$($r.Name)" } else { "captures/$($r.Suite)" }
    $log = Join-Path $logDir "$($r.Name).log"
    $res = Invoke-SohTimed -Exe (Join-Path $repo $Exe) -Log $log -TimeoutSec $TimeoutSec -WorkingDirectory $repo `
        -Arguments (@("--mod-test=$($r.Suite)", '--headless-bench', "--profile=$($r.Profile)", "--capture-dir=$capDir") + @($r.Extra | Where-Object { $_ }))
    $p = [pscustomobject]@{ ExitCode = $res.ExitCode }
    if (Test-Path $configBackup) { Copy-Item -LiteralPath $configBackup -Destination $config -Force }
    $dur = $res.Seconds
    Write-Host ("=== {0,-8} suite={1} profile={2} exit={3} ({4:N0} s)" -f $r.Name, $r.Suite, $r.Profile, $p.ExitCode, $dur)
    Get-Content $log | Where-Object {
        $_ -match '^\S+\s+\|.*\|' -or $_ -match '(PASS|FAIL|SKIPPED|STABLE|GROWING)\s*$' -or $_ -match '^  (fx|lava):'
    } | ForEach-Object { Write-Host "  $_" }
    $results += [pscustomobject]@{ Run = $r.Name; Suite = $r.Suite; Exit = $p.ExitCode }
}
Remove-Item Env:OOT_M4, Env:OOT_M4_TAG -ErrorAction SilentlyContinue

Write-Host "`n=== Captures vs Vanilla (reference scenes, frame 150) ==="
$scenes = 'kokiri_forest', 'hyrule_field', 'market_day', 'fire_temple', 'water_temple', 'ganons_castle', 'back_alley', 'market_21x9'
foreach ($v in 'perf', 'ultra') {
    $a = Join-Path $repo 'captures\m4\vanilla'
    $b = Join-Path $repo "captures\m4\$v"
    if ((Test-Path $a) -and (Test-Path $b)) {
        Write-Host "--- vanilla vs $v"
        & (Join-Path $PSScriptRoot 'compare_captures.ps1') -DirA $a -DirB $b |
            Where-Object { $scenes -contains [IO.Path]::GetFileNameWithoutExtension($_.image) } |
            Format-Table -AutoSize | Out-String -Width 200 | Write-Host
    }
}

Write-Host '=== Gate ==='
$results | Format-Table -AutoSize | Out-String | Write-Host
$failed = @($results | Where-Object { $_.Exit -ne 0 })
if ($failed.Count -gt 0) {
    Write-Host "M4.1 gate: FAIL ($($failed.Run -join ', '))"
    exit 1
}
Write-Host 'M4.1 gate: PASS'
exit 0
