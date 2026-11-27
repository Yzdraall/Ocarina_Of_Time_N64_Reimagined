[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'

$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
if (-not (Test-Path -LiteralPath $vswhere -PathType Leaf)) {
    throw "vswhere.exe not found at '$vswhere'. Install Visual Studio 2022/2026 Build Tools with C++ workload."
}

$vsInstall = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1
if ([string]::IsNullOrWhiteSpace($vsInstall)) {
    throw "No Visual Studio installation with Microsoft.VisualStudio.Component.VC.Tools.x86.x64 was found."
}

$vsDevCmd = Join-Path $vsInstall 'Common7\Tools\VsDevCmd.bat'
if (-not (Test-Path -LiteralPath $vsDevCmd -PathType Leaf)) {
    throw "VsDevCmd.bat not found under '$vsInstall'."
}

$envLines = cmd /c "`"$vsDevCmd`" -arch=x64 -host_arch=x64 -no_logo >nul && set"
if ($LASTEXITCODE -ne 0) {
    throw "VsDevCmd.bat failed with exit code $LASTEXITCODE."
}

foreach ($line in $envLines) {
    $eq = $line.IndexOf('=')
    if ($eq -gt 0) {
        $name = $line.Substring(0, $eq)
        $value = $line.Substring($eq + 1)
        [Environment]::SetEnvironmentVariable($name, $value, 'Process')
    }
}

$extraToolDirs = @(
    (Join-Path $vsInstall 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin'),
    (Join-Path $vsInstall 'Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja')
)

if (-not [string]::IsNullOrWhiteSpace($env:WindowsSdkDir) -and -not [string]::IsNullOrWhiteSpace($env:WindowsSDKVersion)) {
    $sdkVer = $env:WindowsSDKVersion.TrimEnd('\')
    $extraToolDirs += (Join-Path $env:WindowsSdkDir "bin\$sdkVer\x64")
}

foreach ($dir in $extraToolDirs) {
    if ((Test-Path -LiteralPath $dir -PathType Container) -and ($env:PATH -notlike "*$dir*")) {
        $env:PATH = "$dir;$env:PATH"
    }
}

foreach ($requiredCmd in @('cl.exe', 'cmake.exe', 'ninja.exe', 'dxc.exe')) {
    $cmd = Get-Command $requiredCmd -ErrorAction SilentlyContinue
    if (-not $cmd) {
        throw "Required toolchain binary '$requiredCmd' not found on PATH after VS environment setup."
    }
}

Write-Host "[toolchain_env] VS Install : $vsInstall"
Write-Host "[toolchain_env] cl.exe     : $((Get-Command cl.exe).Source)"
Write-Host "[toolchain_env] cmake.exe  : $((Get-Command cmake.exe).Source)"
Write-Host "[toolchain_env] ninja.exe  : $((Get-Command ninja.exe).Source)"
Write-Host "[toolchain_env] dxc.exe    : $((Get-Command dxc.exe).Source)"
