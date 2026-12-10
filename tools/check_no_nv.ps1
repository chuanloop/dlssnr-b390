<#
.SYNOPSIS
  Source-only release guard: fails if a directory or zip archive contains NVIDIA runtime
  artifacts, model weights, derived shaders, or compiled third-party binaries.

.DESCRIPTION
  This repository publishes source code and documentation only. Run this script before
  committing or publishing a release archive:

    .\tools\check_no_nv.ps1 -Path .
    .\tools\check_no_nv.ps1 -Path .\release-source.zip

  Exit code 0 = clean, 1 = forbidden file(s) detected.
#>
param(
    [string]$Path = '.',
    [switch]$Quiet
)

$ErrorActionPreference = 'Stop'

$rules = @(
    @{ Name = 'NVIDIA runtime (nvngx*.dll)';            Rule = '(^|[/\\])nvngx[^/\\]*\.dll$' }
    @{ Name = 'NVIDIA-derived shader (__small-*.spv)';  Rule = '__small-[0-9a-f]{6,}' }
    @{ Name = 'Compiled SPIR-V shader (*.spv)';         Rule = '\.spv$' }
    @{ Name = 'Compiled ESIMD AOT kernel (*.zebin)';    Rule = '\.zebin$' }
    @{ Name = 'Refit weight delta (*.delta)';           Rule = '\.delta$' }
    @{ Name = 'Weight binary (*.bin)';                  Rule = '\.bin$' }
    @{ Name = 'Model container';                        Rule = '\.(safetensors|npz|npy|onnx|pt|cubin)$' }
    @{ Name = 'Compiled binary (*.dll/*.exe/*.asi)';    Rule = '\.(dll|exe|asi|addon|addon32|addon64)$' }
)

function Test-Entry {
    param([string]$Name, [long]$Length)

    $hits = @()
    foreach ($r in $rules) {
        if ($Name -match $r.Rule) { $hits += $r.Name }
    }
    return [pscustomobject]@{ Path = $Name; Size = $Length; Hits = ($hits -join ' / ') }
}

if (-not (Test-Path -LiteralPath $Path)) { throw "Path not found: $Path" }
$full = (Resolve-Path -LiteralPath $Path).Path

$entries = @()
if ((Get-Item -LiteralPath $full).PSIsContainer) {
    $entries = Get-ChildItem -LiteralPath $full -Recurse -File -Force |
        Where-Object { $_.FullName -notmatch '[/\\]\.git[/\\]' } |
        ForEach-Object { Test-Entry -Name $_.FullName.Substring($full.Length).TrimStart('\', '/') -Length $_.Length }
}
elseif ($full -match '\.zip$') {
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $archive = [System.IO.Compression.ZipFile]::OpenRead($full)
    try {
        $entries = $archive.Entries |
            Where-Object { $_.Name -ne '' } |
            ForEach-Object { Test-Entry -Name $_.FullName -Length $_.Length }
    }
    finally { $archive.Dispose() }
}
else { throw "Unsupported target (expected directory or .zip): $full" }

$bad = @($entries | Where-Object { $_.Hits })
$total = @($entries).Count

if (-not $Quiet) {
    Write-Host ''
    Write-Host "=== Release Guard Scan: $full ($total files) ===" -ForegroundColor Cyan
}

if ($bad.Count -eq 0) {
    if (-not $Quiet) {
        Write-Host 'PASS: No NVIDIA runtime, weights, derived shaders, or compiled binaries found.' -ForegroundColor Green
    }
    exit 0
}

Write-Host "FAIL: Found $($bad.Count) forbidden file(s):" -ForegroundColor Red
$bad | Group-Object Hits | ForEach-Object {
    Write-Host ("  [{0}] {1} file(s)" -f $_.Name, $_.Count) -ForegroundColor Yellow
    $_.Group | Select-Object -First 10 | ForEach-Object { Write-Host ('      ' + $_.Path) }
    if ($_.Count -gt 10) { Write-Host ('      ... and {0} more' -f ($_.Count - 10)) }
}
exit 1
