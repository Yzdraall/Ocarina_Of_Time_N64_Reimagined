<#
.SYNOPSIS
    Dot-sourced helper: runs soh.exe with a hard wall-clock timeout (default 180 s).

.DESCRIPTION
    soh.exe is a GUI-subsystem binary: a Windows message box (missing ROM / asset popup, assert) blocks it forever
    with no console output. Every test script launches it through Invoke-SohTimed, which kills the whole process
    tree once the timeout is reached and returns exit code 124 (like coreutils `timeout`).
    Arguments must use the single-token form --flag=value.
#>

$script:SohTimeoutExitCode = 124

function Invoke-SohTimed {
    [CmdletBinding()]
    param(
        [Parameter(Mandatory)] [string]$Exe,
        [string[]]$Arguments = @(),
        [Parameter(Mandatory)] [string]$Log,
        [int]$TimeoutSec = 180,
        [hashtable]$Environment = @{},
        [string]$WorkingDirectory = ''
    )
    # Flags taking a value must be one token (--flag=value): a split value lands as a positional argument, which
    # soh.exe treats as a ROM path and answers with a blocking popup.
    foreach ($a in $Arguments) {
        if ($a -notmatch '^--[A-Za-z0-9-]+(=.*)?$') { throw "Invoke-SohTimed: argument '$a' must be --flag or --flag=value" }
    }
    $saved = @{}
    foreach ($k in $Environment.Keys) {
        $saved[$k] = [Environment]::GetEnvironmentVariable($k, 'Process')
        [Environment]::SetEnvironmentVariable($k, [string]$Environment[$k], 'Process')
    }
    try {
        $sp = @{
            FilePath = $Exe; ArgumentList = $Arguments; NoNewWindow = $true; PassThru = $true
            RedirectStandardOutput = $Log; RedirectStandardError = "$Log.err"
        }
        if ($WorkingDirectory) { $sp.WorkingDirectory = $WorkingDirectory }
        $p = Start-Process @sp
        $null = $p.Handle # cache the handle now, or ExitCode stays empty once the process has exited
        $t0 = Get-Date
        if (-not $p.WaitForExit($TimeoutSec * 1000)) {
            Write-Warning ("Invoke-SohTimed: {0} still running after {1} s (popup / hang?) -> killing process tree" -f
                [IO.Path]::GetFileName($Exe), $TimeoutSec)
            & taskkill.exe /PID $p.Id /T /F 2>&1 | Out-Null
            $null = $p.WaitForExit(10000)
            Add-Content -LiteralPath $Log -Value "[Invoke-SohTimed] TIMEOUT after $TimeoutSec s: process tree killed"
            return [pscustomobject]@{ ExitCode = $script:SohTimeoutExitCode; TimedOut = $true; Seconds = $TimeoutSec }
        }
        $p.WaitForExit()
        return [pscustomobject]@{ ExitCode = $p.ExitCode; TimedOut = $false; Seconds = ((Get-Date) - $t0).TotalSeconds }
    } finally {
        foreach ($k in $saved.Keys) { [Environment]::SetEnvironmentVariable($k, $saved[$k], 'Process') }
    }
}
