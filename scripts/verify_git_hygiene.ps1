[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'

$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
Push-Location $repoRoot
try {
    $maxBytes = 5 * 1024 * 1024
    $forbiddenExts = @(
        '.z64', '.n64', '.v64', '.rom', '.ndd', '.wad', '.iso', '.rvz', '.gcm', '.tgc', '.cci', '.nsp',
        '.otr', '.o2r',
        '.exe', '.dll', '.pdb', '.ilk', '.exp', '.obj', '.o', '.lib', '.a', '.so', '.dylib', '.dxil', '.cso', '.spv'
    )
    $textCheckExts = @(
        '.c', '.cc', '.cpp', '.cxx', '.h', '.hh', '.hpp', '.inl', '.inc',
        '.hlsl', '.hlsli', '.glsl', '.cmake', '.txt', '.json', '.md', '.yml', '.yaml', '.toml', '.py', '.ps1', '.sh'
    )
    $machinePathRegex = [regex]::new('(?i)(?:[a-z]:[/\\]users[/\\]|/home/[^/\s]+/)')

    # Verify critical paths are ignored by Git
    foreach ($ignoredSample in @('roms/test.z64', 'runtime_assets/oot.o2r', 'runtime_assets/soh.o2r', 'build/test.exe', 'x64/test.exe')) {
        git check-ignore -q $ignoredSample
        if ($LASTEXITCODE -ne 0) {
            throw "Git ignore rule missing for '$ignoredSample'."
        }
    }

    # Verify external/Shipwright and nested submodules are pristine on tag 9.3.1
    $expectedSubmodules = @(
        @{ Path = 'external\Shipwright'; Sha = 'f0599f96f8d442f26d0fa1c5cedafddacd56633f' },
        @{ Path = 'external\Shipwright\libultraship'; Sha = 'da6daf1a50a5e46d6641408d52227e31e85e46df' },
        @{ Path = 'external\Shipwright\torch'; Sha = '2ab12fe9660aec04e02ee89fe81baed304a1a1d6' }
    )
    foreach ($sm in $expectedSubmodules) {
        $smDir = Join-Path $repoRoot $sm.Path
        $actualSha = (git -C $smDir rev-parse HEAD).Trim()
        if ($actualSha -ne $sm.Sha) {
            throw "$($sm.Path) HEAD is '$actualSha' (expected '$($sm.Sha)' @ 9.3.1)."
        }
        $subStatus = git -C $smDir status --porcelain
        if (-not [string]::IsNullOrWhiteSpace(($subStatus -join ''))) {
            throw "$($sm.Path) has uncommitted changes! Run scripts/export_patches.ps1 -ResetSubmodules before committing."
        }
    }

    # Collect tracked + staged files (excluding gitlink submodule directories)
    $trackedEntries = git ls-files --stage
    if ($LASTEXITCODE -ne 0) {
        throw "git ls-files --stage failed."
    }

    $stagedEntries = git diff --cached --name-only --diff-filter=ACMR
    if ($LASTEXITCODE -ne 0) {
        throw "git diff --cached failed."
    }

    $filesToCheck = [System.Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)

    foreach ($line in $trackedEntries) {
        if ([string]::IsNullOrWhiteSpace($line)) { continue }
        # Format: "<mode> <hash> <stage>\t<path>"
        $tabIdx = $line.IndexOf("`t")
        if ($tabIdx -lt 0) { continue }
        $meta = $line.Substring(0, $tabIdx)
        $relPath = $line.Substring($tabIdx + 1)
        if ($meta.StartsWith('160000 ')) {
            # Git submodule pointer (gitlink)
            continue
        }
        [void]$filesToCheck.Add($relPath)
    }

    foreach ($relPath in $stagedEntries) {
        if (-not [string]::IsNullOrWhiteSpace($relPath)) {
            $full = Join-Path $repoRoot $relPath
            if (Test-Path -LiteralPath $full -PathType Leaf) {
                [void]$filesToCheck.Add($relPath)
            }
        }
    }

    $violations = [System.Collections.Generic.List[string]]::new()

    foreach ($relPath in $filesToCheck) {
        $fullPath = Join-Path $repoRoot $relPath
        if (-not (Test-Path -LiteralPath $fullPath -PathType Leaf)) {
            continue
        }

        $ext = [IO.Path]::GetExtension($relPath).ToLowerInvariant()
        if ($forbiddenExts -contains $ext) {
            $violations.Add("Forbidden extension tracked/staged: $relPath")
        }
        if ($ext -eq '.png' -and -not ($relPath -replace '\\', '/').StartsWith('docs/assets/', [StringComparison]::OrdinalIgnoreCase)) {
            $violations.Add("Forbidden PNG outside docs/assets/: $relPath")
        }

        $info = [IO.FileInfo]::new($fullPath)
        if ($info.Length -gt $maxBytes) {
            $violations.Add("File exceeds 5 MB limit ($($info.Length) bytes): $relPath")
        }

        $fileName = [IO.Path]::GetFileName($relPath)
        if (($textCheckExts -contains $ext) -or ($fileName -eq 'CMakeLists.txt') -or ($fileName -eq 'CMakePresets.json')) {
            if ($relPath -ne 'scripts/verify_git_hygiene.ps1') {
                $content = [IO.File]::ReadAllText($fullPath)
                if ($machinePathRegex.IsMatch($content)) {
                    $violations.Add("Machine-specific user path detected in: $relPath")
                }
            }
        }
    }

    if ($violations.Count -gt 0) {
        Write-Host "[verify_git_hygiene] FAILED with $($violations.Count) violation(s):" -ForegroundColor Red
        foreach ($v in $violations) {
            Write-Host "  - $v" -ForegroundColor Red
        }
        exit 1
    }

    Write-Host "[verify_git_hygiene] PASSED ($($filesToCheck.Count) tracked/staged file(s) checked, ignore rules verified)."
    exit 0
}
finally {
    Pop-Location
}
