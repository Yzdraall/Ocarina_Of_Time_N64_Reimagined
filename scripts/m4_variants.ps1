<#
.SYNOPSIS
    Short M4 dev loop: interleaved --mod-test=m1 runs of one soh.exe under several OOT_M4 setting variants.

.EXAMPLE
    scripts\m4_variants.ps1 -Variants 'perf=;msaa2=msaa=2;nopost=bloom=0,tonemap=0' -Rounds 2
    Prints, per variant, the mean over the 6 reference scenes of avg/p99/cpu/gpu frame times and of the GPU
    timeline (benchmarks\m1_baseline.json is restored afterwards). Each launch has the 180 s hard timeout.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)] [string]$Variants,   # 'label=OOT_M4 value;label2=...'
    [int]$Rounds = 1,
    [string]$Profile = 'perf',
    [string]$Exe = 'x64\Release\soh.exe',
    [int]$TimeoutSec = 180
)
$ErrorActionPreference = 'Stop'
[Threading.Thread]::CurrentThread.CurrentCulture = [Globalization.CultureInfo]::InvariantCulture
. (Join-Path $PSScriptRoot 'SohProcess.ps1')
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$json = Join-Path $repo 'benchmarks\m1_baseline.json'
$jsonBackup = Join-Path ([IO.Path]::GetTempPath()) 'oot_m4_variants.m1_baseline.json'
$hadJson = Test-Path $json
if ($hadJson) { Copy-Item $json $jsonBackup -Force }
$config = Join-Path $repo 'runtime_assets\shipofharkinian.json'
$configBackup = Join-Path ([IO.Path]::GetTempPath()) 'oot_m4_variants.shipofharkinian.json'
Copy-Item $config $configBackup -Force

$list = foreach ($v in $Variants.Split(';')) { $kv = $v.Split('=', 2); [pscustomobject]@{ Label = $kv[0]; M4 = $kv[1] } }
$rows = @()
try {
    for ($round = 1; $round -le $Rounds; $round++) {
        $order = @($list)
        if ($round % 2 -eq 0) { [array]::Reverse($order) }
        foreach ($v in $order) {
            if (Test-Path $json) { Remove-Item $json -Force }
            $log = Join-Path ([IO.Path]::GetTempPath()) "oot_m4_variants_$($v.Label).log"
            $envs = @{ OOT_M4 = $v.M4 }
            $r = Invoke-SohTimed -Exe (Join-Path $repo $Exe) -Log $log -TimeoutSec $TimeoutSec -WorkingDirectory $repo `
                -Environment $envs -Arguments @('--mod-test=m1', '--headless-bench', "--profile=$Profile",
                "--capture-dir=captures/m4dev/$($v.Label)")
            Copy-Item $configBackup $config -Force
            if (-not (Test-Path $json)) { Write-Host "[m4_variants] $($v.Label): exit=$($r.ExitCode) NO REPORT ($log)"; continue }
            $j = Get-Content $json -Raw | ConvertFrom-Json
            foreach ($s in $j.scenes) {
                $rows += [pscustomobject]@{ label = $v.Label; round = $round; scene = $s.slug; avg = [double]$s.avg_frame_ms
                    p99 = [double]$s.p99_frame_ms; cpu = [double]$s.cpu_sim_ms; gpu = [double]$s.gpu_submit_ms }
            }
            $gt = (Get-Content $log | Select-String 'gpu_timeline' -SimpleMatch | Select-Object -First 1)
            Write-Host ("[m4_variants] round {0} {1,-10} exit={2} ({3:N0} s)" -f $round, $v.Label, $r.ExitCode, $r.Seconds)
            Get-Content $log | Where-Object { $_ -match '^\S+\s+\|.*\|' } | ForEach-Object { Write-Host "    $_" }
        }
    }
} finally {
    Copy-Item $configBackup $config -Force
    if ($hadJson) { Copy-Item $jsonBackup $json -Force }
}
$rows | Group-Object label | ForEach-Object {
    [pscustomobject]@{
        variant = $_.Name; samples = $_.Count
        avg_ms = [math]::Round(($_.Group | Measure-Object avg -Average).Average, 3)
        p99_ms = [math]::Round(($_.Group | Measure-Object p99 -Average).Average, 3)
        cpu_ms = [math]::Round(($_.Group | Measure-Object cpu -Average).Average, 3)
        gpu_ms = [math]::Round(($_.Group | Measure-Object gpu -Average).Average, 3)
    }
} | Format-Table -AutoSize | Out-String -Width 200 | Write-Host
