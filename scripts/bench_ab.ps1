[CmdletBinding()]
param(
    # 'label=path[|VAR=val,VAR2=val];label2=path2...', e.g.
    # 'm1=build\bench\m1\soh.exe;m2=build\bench\m2\soh.exe' (env vars after '|' are set for that run only)
    [Parameter(Mandatory = $true)]
    [string]$Candidates,
    [int]$Runs = 5,
    [string]$OutCsv = '',
    # Captures land in <CaptureRoot>\<label>\round<N>\ for cross-run / cross-binary pixel diffs.
    [string]$CaptureRoot = '',
    # Optional gate: every other candidate must not regress vs this label (0 crashes, and the mean over scenes of
    # per-scene medians within tolerance). Run-to-run noise measured on the i5-1335U reference laptop is ~4 % on
    # avg/p99 frame time; the cpu_sim/gpu_submit split moves with driver wait placement, hence a wider band.
    [string]$GateBaseline = '',
    [double]$FrameTolerancePct = 5.0,
    [double]$SplitTolerancePct = 10.0,
    # Optional engine settings forced for every run of every candidate, e.g. to compare binaries with identical
    # settings when one of them ships different defaults: 'gEnhancements.DisableLOD=0,gEnhancements.Foo=1'.
    [string]$ConfigCVars = '',
    # Hard wall-clock limit per soh.exe launch (a blocking popup is killed, exit 124).
    [int]$TimeoutSec = 180
)
. (Join-Path $PSScriptRoot 'SohProcess.ps1')

# Interleaved A/B benchmark: runs every binary with the same --mod-test=m1 measurement path
# (identical scene list, warmup and sampling in M1 and M2 builds), alternating binaries on each
# round so thermal/turbo drift hits all candidates equally. Reports per-scene medians.

$ErrorActionPreference = 'Stop'
# Decimal points in the CSV and summaries regardless of the Windows locale.
[Threading.Thread]::CurrentThread.CurrentCulture = [Globalization.CultureInfo]::InvariantCulture
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$baselineJson = Join-Path $repoRoot 'benchmarks\m1_baseline.json'
$backup = Join-Path ([IO.Path]::GetTempPath()) 'oot_m1_baseline.bench_ab.backup.json'
$hadBaseline = Test-Path -LiteralPath $baselineJson
if ($hadBaseline) { Copy-Item -LiteralPath $baselineJson -Destination $backup -Force }

# The engine saves its settings on exit: every run starts from the same configuration file, so defaults
# registered by one binary never leak into another's run.
$config = Join-Path $repoRoot 'runtime_assets\shipofharkinian.json'
$configBackup = Join-Path ([IO.Path]::GetTempPath()) 'oot_bench_ab.shipofharkinian.json'
Copy-Item -LiteralPath $config -Destination $configBackup -Force
function Reset-EngineConfig {
    Copy-Item -LiteralPath $configBackup -Destination $config -Force
    if ([string]::IsNullOrWhiteSpace($ConfigCVars)) { return }
    $cfg = Get-Content -LiteralPath $config -Raw | ConvertFrom-Json
    foreach ($pair in $ConfigCVars.Split(',')) {
        $kv = $pair.Split('=', 2)
        $node = $cfg.CVars
        $path = $kv[0].Trim().Split('.')
        for ($i = 0; $i -lt $path.Count - 1; $i++) {
            if ($null -eq $node.($path[$i])) { $node | Add-Member -NotePropertyName $path[$i] -NotePropertyValue ([pscustomobject]@{}) }
            $node = $node.($path[$i])
        }
        $node | Add-Member -NotePropertyName $path[-1] -NotePropertyValue ([int]$kv[1]) -Force
    }
    $cfg | ConvertTo-Json -Depth 32 | Set-Content -LiteralPath $config -Encoding UTF8
}

if ([string]::IsNullOrWhiteSpace($OutCsv)) {
    $OutCsv = Join-Path $repoRoot ('benchmarks\bench_ab_{0}.csv' -f (Get-Date -Format 'yyyyMMdd_HHmmss'))
}

if ([string]::IsNullOrWhiteSpace($CaptureRoot)) {
    $CaptureRoot = Join-Path $repoRoot 'captures\bench_ab'
}

$Binaries = @{}
foreach ($entry in ($Candidates.Split(';') | Where-Object { -not [string]::IsNullOrWhiteSpace($_) })) {
    $kv = $entry.Split('=', 2)
    if ($kv.Count -ne 2) { throw "Invalid candidate '$entry' (expected label=path[|VAR=val,...])" }
    $Binaries[$kv[0].Trim()] = $kv[1].Trim()
}
$labels = @($Binaries.Keys | Sort-Object)
$rows = New-Object System.Collections.Generic.List[object]
$runLog = New-Object System.Collections.Generic.List[object]

try {
    for ($round = 1; $round -le $Runs; $round++) {
        # Rotate order each round (ABAB -> BABA) to cancel order effects.
        $order = [string[]]$labels.Clone()
        if ($round % 2 -eq 0) { [array]::Reverse($order) }
        foreach ($label in $order) {
            # Value: 'path\to\soh.exe' or 'path\to\soh.exe|VAR=1,VAR2=0' (env vars set for that run only).
            $spec = ([string]$Binaries[$label]).Split('|', 2)
            $exe = $spec[0]
            if (-not [IO.Path]::IsPathRooted($exe)) { $exe = Join-Path $repoRoot $exe }
            $envPairs = @()
            if ($spec.Count -gt 1 -and -not [string]::IsNullOrWhiteSpace($spec[1])) {
                $envPairs = @($spec[1].Split(',') | ForEach-Object { , $_.Split('=', 2) })
            }
            $capDir = Join-Path $CaptureRoot "$label\round$round"
            if (Test-Path -LiteralPath $baselineJson) { Remove-Item -LiteralPath $baselineJson -Force }
            Reset-EngineConfig
            foreach ($p in $envPairs) { [Environment]::SetEnvironmentVariable($p[0], $p[1], 'Process') }
            try {
                $runLogFile = Join-Path ([IO.Path]::GetTempPath()) "oot_bench_ab_$label.log"
                $code = (Invoke-SohTimed -Exe $exe -Log $runLogFile -TimeoutSec $TimeoutSec -WorkingDirectory $repoRoot `
                    -Arguments @('--mod-test=m1', '--headless-bench', "--capture-dir=$capDir")).ExitCode
            } finally {
                foreach ($p in $envPairs) { [Environment]::SetEnvironmentVariable($p[0], $null, 'Process') }
            }
            $runLog.Add([pscustomobject]@{ round = $round; binary = $label; exit_code = $code })
            if (-not (Test-Path -LiteralPath $baselineJson)) {
                Write-Host ("[bench_ab] round {0}/{1} {2}: exit={3} NO RESULTS (run aborted before writing JSON)" -f $round, $Runs, $label, $code)
                continue
            }
            $json = Get-Content -LiteralPath $baselineJson -Raw | ConvertFrom-Json
            foreach ($s in $json.scenes) {
                $rows.Add([pscustomobject]@{
                    round = $round; binary = $label; exit_code = $code; scene = $s.slug
                    avg_ms = [double]$s.avg_frame_ms; p99_ms = [double]$s.p99_frame_ms
                    cpu_ms = [double]$s.cpu_sim_ms; gpu_ms = [double]$s.gpu_submit_ms
                    draws = [double]$s.draw_calls; binds = [double]$s.gpu_state_binds
                })
            }
            Write-Host ("[bench_ab] round {0}/{1} {2}: exit={3}" -f $round, $Runs, $label, $code)
        }
    }
} finally {
    if ($hadBaseline) { Copy-Item -LiteralPath $backup -Destination $baselineJson -Force }
    Copy-Item -LiteralPath $configBackup -Destination $config -Force
}

$rows | Export-Csv -LiteralPath $OutCsv -NoTypeInformation -Encoding UTF8
Write-Host "[bench_ab] Raw samples: $OutCsv"

function Get-Median([double[]]$v) {
    $s = $v | Sort-Object
    $n = $s.Count
    if ($n -eq 0) { return [double]::NaN }
    if ($n % 2 -eq 1) { return $s[[int](($n - 1) / 2)] }
    return ($s[$n / 2 - 1] + $s[$n / 2]) / 2.0
}

$summary = foreach ($g in ($rows | Group-Object binary, scene)) {
    $f = $g.Group[0]
    [pscustomobject]@{
        binary = $f.binary; scene = $f.scene; runs = $g.Count
        med_avg_ms = [math]::Round((Get-Median ($g.Group | ForEach-Object { $_.avg_ms })), 3)
        med_p99_ms = [math]::Round((Get-Median ($g.Group | ForEach-Object { $_.p99_ms })), 3)
        med_cpu_ms = [math]::Round((Get-Median ($g.Group | ForEach-Object { $_.cpu_ms })), 3)
        med_gpu_ms = [math]::Round((Get-Median ($g.Group | ForEach-Object { $_.gpu_ms })), 3)
        draws = [math]::Round($f.draws, 1); binds = [math]::Round($f.binds, 1)
    }
}
$summary | Sort-Object scene, binary | Format-Table -AutoSize | Out-String -Width 200

$perBinary = foreach ($label in $labels) {
    $s = @($summary | Where-Object { $_.binary -eq $label })
    $runsOf = @($runLog | Where-Object { $_.binary -eq $label })
    [pscustomobject]@{
        binary = $label; runs = $runsOf.Count
        crashes = @($runsOf | Where-Object { $_.exit_code -ne 0 }).Count
        avg_ms = [math]::Round(($s | Measure-Object med_avg_ms -Average).Average, 3)
        p99_ms = [math]::Round(($s | Measure-Object med_p99_ms -Average).Average, 3)
        cpu_ms = [math]::Round(($s | Measure-Object med_cpu_ms -Average).Average, 3)
        gpu_ms = [math]::Round(($s | Measure-Object med_gpu_ms -Average).Average, 3)
    }
}
$perBinary | Format-Table -AutoSize | Out-String -Width 200

if ([string]::IsNullOrWhiteSpace($GateBaseline)) { exit 0 }
$base = $perBinary | Where-Object { $_.binary -eq $GateBaseline }
if ($null -eq $base) { throw "Gate baseline '$GateBaseline' is not one of the candidates" }
$failed = $false
foreach ($c in ($perBinary | Where-Object { $_.binary -ne $GateBaseline })) {
    $checks = @(
        @('crashes', ($c.crashes -eq 0), "$($c.crashes)/$($c.runs)"),
        @('avg_ms', ($c.avg_ms -le $base.avg_ms * (1 + $FrameTolerancePct / 100)), "$($c.avg_ms) vs $($base.avg_ms)"),
        @('p99_ms', ($c.p99_ms -le $base.p99_ms * (1 + $FrameTolerancePct / 100)), "$($c.p99_ms) vs $($base.p99_ms)"),
        @('cpu_ms', ($c.cpu_ms -le $base.cpu_ms * (1 + $SplitTolerancePct / 100)), "$($c.cpu_ms) vs $($base.cpu_ms)"),
        @('gpu_ms', ($c.gpu_ms -le $base.gpu_ms * (1 + $SplitTolerancePct / 100)), "$($c.gpu_ms) vs $($base.gpu_ms)")
    )
    foreach ($k in $checks) {
        Write-Host ("[bench_ab][gate] {0} {1}: {2} -> {3}" -f $c.binary, $k[0], $k[2], $(if ($k[1]) { 'PASS' } else { 'FAIL' }))
        if (-not $k[1]) { $failed = $true }
    }
}
if (@($perBinary | Where-Object { $_.binary -eq $GateBaseline -and $_.crashes -gt 0 }).Count -gt 0) {
    Write-Host "[bench_ab][gate] baseline $GateBaseline crashed: measurement environment is not trustworthy -> FAIL"
    $failed = $true
}
if ($failed) { exit 1 }
exit 0