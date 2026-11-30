[CmdletBinding()]
param(
    # Binary measured as the "before" state (same --mod-test=m3 harness, previous interpolation/culling code).
    [Parameter(Mandatory = $true)][string]$Before,
    # Binary under test.
    [Parameter(Mandatory = $true)][string]$After,
    [string]$Out = '',
    [string]$CaptureRoot = '',
    # Hard wall-clock limit per soh.exe launch (a blocking popup is killed, exit 124).
    [int]$TimeoutSec = 180
)
. (Join-Path $PSScriptRoot 'SohProcess.ps1')

# M3 audit: runs --mod-test=m3 (every reference scene at 20/60/120/240 Hz, teleport and scene-change cut tests,
# Hor+ edge-actor test at 16:9 and 21:9, pre-rendered room pillarbox, 20-room leak test at 120 Hz) on both binaries
# and merges the two reports into benchmarks/m3_interpolated.json. The "after" binary must pass the harness gate,
# and its last sub-frame of every tick must be pixel-identical to the 20 Hz frame (interpolation ends exactly on
# the simulated pose). Each rate of that identity check runs in its own process started from boot
# (--interp-fps=N), so every capture comes from the same simulated history.

$ErrorActionPreference = 'Stop'
[Threading.Thread]::CurrentThread.CurrentCulture = [Globalization.CultureInfo]::InvariantCulture
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$harnessJson = Join-Path $repoRoot 'benchmarks\m3_interpolated.json'
if ([string]::IsNullOrWhiteSpace($Out)) { $Out = $harnessJson }
if ([string]::IsNullOrWhiteSpace($CaptureRoot)) { $CaptureRoot = Join-Path $repoRoot 'captures\m3' }

# The engine saves its settings on exit; restoring the file keeps one binary's defaults out of the next run.
$config = Join-Path $repoRoot 'runtime_assets\shipofharkinian.json'
$configBackup = Join-Path ([IO.Path]::GetTempPath()) 'oot_m3_audit.shipofharkinian.json'
Copy-Item -LiteralPath $config -Destination $configBackup -Force

function Invoke-M3([string]$label, [string]$exe, [string[]]$extraArgs = @()) {
    if (-not [IO.Path]::IsPathRooted($exe)) { $exe = Join-Path $repoRoot $exe }
    $capDir = Join-Path $CaptureRoot $label
    if (Test-Path -LiteralPath $capDir) { Remove-Item -LiteralPath $capDir -Recurse -Force }
    if (Test-Path -LiteralPath $harnessJson) { Remove-Item -LiteralPath $harnessJson -Force }
    $log = Join-Path ([IO.Path]::GetTempPath()) "oot_m3_audit_$label.log"
    try {
        # 180 s hard timeout: a blocking popup must not hang the audit.
        $code = (Invoke-SohTimed -Exe $exe -Log $log -TimeoutSec $TimeoutSec -WorkingDirectory $repoRoot `
            -Arguments (@('--mod-test=m3', '--headless-bench', "--capture-dir=$capDir") + $extraArgs)).ExitCode
    } finally {
        Copy-Item -LiteralPath $configBackup -Destination $config -Force
    }
    Get-Content -LiteralPath $log | Where-Object { $_ -match '^\[MOD-TEST\]|^===|PASS|FAIL|^ *[0-9]+ \|' } |
        ForEach-Object { Write-Host "[$label] $_" }
    if (-not (Test-Path -LiteralPath $harnessJson)) { throw "$label ($exe) exited $code without writing a report (log: $log)" }
    $report = Get-Content -LiteralPath $harnessJson -Raw | ConvertFrom-Json
    Remove-Item -LiteralPath $harnessJson -Force
    return [pscustomobject]@{ label = $label; exit_code = $code; report = $report; captures = $capDir }
}

$runs = @((Invoke-M3 'before' $Before), (Invoke-M3 'after' $After))
$afterRun = $runs[1]

# Final sub-frame == simulated frame: the capture of each interpolated rate must equal the 20 Hz capture.
$single = @{}
foreach ($hz in @(20, 60, 120, 240)) {
    $single[$hz] = Invoke-M3 "after_only_hz$hz" $After @("--interp-fps=$hz")
}
$subframeIdentity = foreach ($hz in @(60, 120, 240)) {
    $diff = & (Join-Path $PSScriptRoot 'compare_captures.ps1') -DirA (Join-Path $single[20].captures 'hz20') `
        -DirB (Join-Path $single[$hz].captures "hz$hz")
    foreach ($d in $diff) {
        [pscustomobject]@{ hz = $hz; image = $d.image; status = $d.status; diff_pixels = $d.diff_pixels; max_delta = $d.max_delta }
    }
}
$identityOk = @($subframeIdentity).Count -gt 0 -and @($subframeIdentity | Where-Object { $_.status -ne 'IDENTICAL' }).Count -eq 0

$merged = [ordered]@{
    milestone = 'M3'
    generated = (Get-Date -Format 'yyyy-MM-ddTHH:mm:ssK')
    before = [ordered]@{ binary = $Before; exit_code = $runs[0].exit_code; report = $runs[0].report }
    after = [ordered]@{ binary = $After; exit_code = $afterRun.exit_code; report = $afterRun.report }
    final_subframe_matches_20hz = [ordered]@{ passed = $identityOk; images = @($subframeIdentity) }
}
$merged | ConvertTo-Json -Depth 12 | Set-Content -LiteralPath $Out -Encoding UTF8
Write-Host "[m3_audit] Report: $Out"
$subframeIdentity | Format-Table -AutoSize | Out-String -Width 160 | Write-Host
Write-Host ("[m3_audit] before exit={0} after exit={1} final-subframe identity={2}" -f $runs[0].exit_code, $afterRun.exit_code,
    $(if ($identityOk) { 'PASS' } else { 'FAIL' }))
if ($afterRun.exit_code -ne 0 -or -not $identityOk) { exit 1 }
exit 0
