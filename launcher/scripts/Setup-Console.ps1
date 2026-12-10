[CmdletBinding()]
param([string]$GameExe, [string]$PackageRoot)
$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$worker = Join-Path $here 'intel-worker.ps1'

function Invoke-Worker([hashtable]$reqObj) {
    $work = Join-Path $env:TEMP ('IntelNR-console-' + [Guid]::NewGuid().ToString('N').Substring(0,8))
    New-Item -ItemType Directory -Force -Path $work | Out-Null
    $reqPath = Join-Path $work 'req.json'
    $evPath = Join-Path $work 'events.jsonl'
    $resPath = Join-Path $work 'result.json'
    [IO.File]::WriteAllText($reqPath, ($reqObj | ConvertTo-Json -Depth 8), (New-Object Text.UTF8Encoding($false)))
    & powershell.exe -NoProfile -NonInteractive -ExecutionPolicy Bypass -File $worker -RequestJson $reqPath -EventsJsonl $evPath -ResultJson $resPath
    $res = if (Test-Path -LiteralPath $resPath) { Get-Content -LiteralPath $resPath -Raw -Encoding UTF8 | ConvertFrom-Json } else { $null }
    Remove-Item -LiteralPath $work -Recurse -Force -ErrorAction SilentlyContinue
    return $res
}

Write-Host '=== Intel NR (Arc BMG) Console Installer ===' -ForegroundColor Cyan
if (-not $GameExe) {
    Add-Type -AssemblyName System.Windows.Forms
    $dlg = New-Object System.Windows.Forms.OpenFileDialog
    $dlg.Title = 'Select actual DX12 game EXE'
    $dlg.Filter = 'Game Executable (*.exe)|*.exe'
    if ($dlg.ShowDialog() -ne [Windows.Forms.DialogResult]::OK) { exit 0 }
    $GameExe = $dlg.FileName
}

$ins = Invoke-Worker @{ schema = 1; requestId = 'con1'; action = 'inspect'; gameExe = $GameExe; proxyChoice = 'auto'; packageRoot = $PackageRoot }
if (-not $ins -or $ins.status -ne 'success') {
    Write-Host "Inspect failed: $($ins.error)" -ForegroundColor Red
    exit 1
}
Write-Host ("Game Dir: {0}" -f $ins.effectiveGameDir)
Write-Host ("Recommended Proxy: {0} | Full={1} ({2}) | Small={3} ({4})" -f $ins.recommend, $ins.intel.fullState, $ins.intel.fullSource, $ins.intel.smallState, $ins.intel.smallSource)
$proxyIn = Read-Host "Proxy DLL [Enter for $($ins.resolvedProxy)]"
$proxy = if ($proxyIn.Trim()) { $proxyIn.Trim() } else { $ins.resolvedProxy }
$modelsIn = Read-Host 'Models: both / full / small [Enter for both]'
$models = if ($modelsIn.Trim() -in @('full','small')) { $modelsIn.Trim() } else { 'both' }

$needFull = ($models -in @('both','full')) -and ($ins.intel.fullState -eq 'missing')
$needSmall = ($models -in @('both','small')) -and ($ins.intel.smallState -eq 'missing')
if ($needFull -or $needSmall) {
    Write-Host 'Selected model weights are not cached locally (no-weights package).' -ForegroundColor Yellow
    $dllIn = Read-Host 'Enter full path to nvngx_dlssnr.dll (310.9.16.0 for Full+Small, 310.8.0.0 for Full) or press Enter to browse'
    $dllPath = $dllIn.Trim().Trim('"')
    if (-not $dllPath) {
        Add-Type -AssemblyName System.Windows.Forms
        $fd = New-Object System.Windows.Forms.OpenFileDialog
        $fd.Title = 'Select nvngx_dlssnr.dll (310.9.16.0 or 310.8.0.0)'
        $fd.Filter = 'nvngx_dlssnr.dll|nvngx_dlssnr.dll|DLL files (*.dll)|*.dll'
        if ($fd.ShowDialog() -ne [Windows.Forms.DialogResult]::OK) { exit 0 }
        $dllPath = $fd.FileName
    }
    Write-Host 'Extracting weights offline (no Python required)...' -ForegroundColor Cyan
    $extRes = Invoke-Worker @{
        schema = 1; requestId = 'con-ext'; action = 'extractModel'; packageRoot = $PackageRoot
        explicitDecisions = @{ modelSourceDll = $dllPath }
    }
    if (-not $extRes -or $extRes.status -ne 'success') {
        Write-Host "Model extraction failed: $($extRes.error)" -ForegroundColor Red
        exit 1
    }
}

$opIn = Read-Host 'Install OptiPatcher (DLSS spoof)? (y/N)'
$opti = if ($opIn.Trim() -match '^(y|yes)$') { 'install' } else { 'skip' }

$res = Invoke-Worker @{
    schema = 1; requestId = 'con2'; action = 'install'; gameExe = $GameExe; proxyChoice = $proxy; packageRoot = $PackageRoot
    explicitDecisions = @{ existingInstall = 'uninstall'; existingIni = 'keep'; intelModels = $models; optiPatcher = $opti; foreignProxy = @{ $proxy = 'backup' } }
}
if (-not $res -or $res.status -ne 'success') {
    Write-Host "Install failed: $($res.error)" -ForegroundColor Red
    exit 1
}
Write-Host "Installed Intel NR cleanly into $($res.effectiveGameDir)" -ForegroundColor Green
