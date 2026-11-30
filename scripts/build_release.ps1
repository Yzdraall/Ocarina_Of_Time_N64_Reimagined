<#
.SYNOPSIS
    Incremental build of the single iteration tree (build\release: Release, no LTCG, OOT_FAST_LINK) into
    x64\Release\soh.exe. The full compiler output goes to build\release_build.log; errors are echoed.
#>
$ErrorActionPreference = 'Continue'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
. (Join-Path $PSScriptRoot 'toolchain_env.ps1') | Out-Null
$ErrorActionPreference = 'Continue'
$log = Join-Path $repo 'build\release_build.log'
# The soh target records no header dependencies in this tree (ninja -t deps reports 0 for its objects), so a change
# to one of our src/ headers would not recompile the soh sources that include it (ODR mismatch at link time). Touch
# every soh-side source that includes them when any src/ header is newer than its object.
$newestHeader = (Get-ChildItem (Join-Path $repo 'src') -Recurse -Include *.h |
    Sort-Object LastWriteTime | Select-Object -Last 1).LastWriteTime
$sohSources = @(Get-ChildItem (Join-Path $repo 'src\testing'), (Join-Path $repo 'src\game') -Filter *.cpp |
    ForEach-Object { $_.FullName })
$sohSources += Join-Path $repo 'src\core\ModSettings.cpp'
$shipwright = Join-Path $repo 'external\Shipwright'
$sohSources += @(git -C $shipwright grep -l -E '#include "(gpu|core|testing|anim|cli|game)/' -- soh |
    ForEach-Object { Join-Path $shipwright $_ })
$sohObjs = @(Get-ChildItem (Join-Path $repo 'build\release\external\Shipwright\soh\CMakeFiles\soh.dir') -Recurse -Filter *.obj)
foreach ($src in $sohSources) {
    $name = [IO.Path]::GetFileName($src)
    $obj = $sohObjs | Where-Object { $_.Name -eq "$name.obj" } | Select-Object -First 1
    if ($obj -and $obj.LastWriteTime -lt $newestHeader) {
        (Get-Item $src).LastWriteTime = Get-Date
        Write-Host "[build_release] src header changed -> recompiling $name"
    }
}

& cmake --build (Join-Path $repo 'build\release') *> $log
$code = $LASTEXITCODE
Get-Content $log | Where-Object { $_ -match 'error|FAILED|Linking|warning C4(700|701|703)' } | Select-Object -Last 40 |
    ForEach-Object { Write-Host $_ }
if ($code -eq 0) {
    # soh.exe reads the Fast3D shader templates from runtime_assets/soh.o2r: keep it in sync with the build.
    $built = Join-Path $repo 'build\release\soh\soh.o2r'
    $runtime = Join-Path $repo 'runtime_assets\soh.o2r'
    if ((Test-Path $built) -and (-not (Test-Path $runtime) -or
            (Get-Item $built).LastWriteTime -gt (Get-Item $runtime).LastWriteTime)) {
        Copy-Item -LiteralPath $built -Destination $runtime -Force
        Write-Host "[build_release] soh.o2r -> runtime_assets"
    }
}
Write-Host "[build_release] exit=$code"
exit $code
