# Schema-1 Worker for Intel NR Launcher (Arc BMG / Level Zero + ESIMD).
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)][string]$RequestJson,
    [Parameter(Mandatory = $true)][string]$EventsJsonl,
    [Parameter(Mandatory = $true)][string]$ResultJson
)
$ErrorActionPreference = 'Stop'
[Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)
$OutputEncoding = [Console]::OutputEncoding
$here = $PSScriptRoot
. (Join-Path $here 'proxy-probe.ps1')

$script:ExpectedColdCounts = @{ full = 150; small = 70 }
$script:SupportedDll3109 = '2bc19bc09a7b89dd44f73e2ac0108fcc586e2154bdd0830f242f4f040e28789f'
$script:SupportedDll3108 = @('e16bcf15e16e13f527491cdf7845b2fe6521a738d8f7c9c721866a8496e1fc8e', '8270b350cd82de5ce89806872cdd6b6a9249b80836b91bbeb3573470744cc206')

function Write-Event([string]$stage, [string]$message) {
    if ($null -ne $message) { $message = [string]::new($message.ToCharArray()) }
    $line = (@{ schema = 1; requestId = $script:rid; stage = $stage; message = $message } | ConvertTo-Json -Compress)
    [IO.File]::AppendAllText($EventsJsonl, $line + [Environment]::NewLine)
}

function Write-Result($obj) {
    $tmp = $ResultJson + '.tmp'
    [IO.File]::WriteAllText($tmp, ($obj | ConvertTo-Json -Depth 8))
    [IO.File]::Copy($tmp, $ResultJson, $true)
    Remove-Item -LiteralPath $tmp -Force -ErrorAction SilentlyContinue
}

function New-Result([string]$status, [string]$error) {
    return @{
        schema = 1
        requestId = $script:rid
        status = $status
        effectiveGameDir = $script:gameDir
        resolvedProxy = $script:resolved
        candidates = $script:candidates
        conflicts = $script:conflicts
        requiredDecisions = $script:needed
        logPath = $EventsJsonl
        error = $error
        fingerprint = $script:fingerprint
        notes = $script:notes
        partial = $script:partial
        recommend = $script:recommend
        packageRoot = $script:packageRoot
        compatibility = $script:compatibility
        intel = $script:intel
        reportPath = $script:reportPath
    }
}

function Fail-Result([string]$status, [string]$error, [int]$code) {
    Write-Result (New-Result $status $error)
    exit $code
}

function Get-FileSha256Lower([string]$Path) {
    $stream = $null
    $sha = [Security.Cryptography.SHA256]::Create()
    try {
        $stream = [IO.File]::OpenRead($Path)
        return ([BitConverter]::ToString($sha.ComputeHash($stream))).Replace('-', '').ToLowerInvariant()
    } finally {
        if ($stream) { $stream.Dispose() }
        $sha.Dispose()
    }
}

function Find-PackageRoot([string]$requested) {
    $dirs = @()
    if ($requested) { $dirs += $requested }
    $dirs += @(
        $here,
        (Split-Path -Parent $here),
        (Join-Path (Split-Path -Parent $here) 'dist\Intel-NR-DX12-v0.8-bmg'),
        (Join-Path (Split-Path -Parent (Split-Path -Parent $here)) 'dist\Intel-NR-DX12-v0.8-bmg')
    )
    foreach ($d in $dirs) {
        if (-not $d) { continue }
        try { $full = [IO.Path]::GetFullPath($d) } catch { continue }
        if ((Test-Path -LiteralPath (Join-Path $full 'payload\OptiScaler.dll') -PathType Leaf) -and
            (Test-Path -LiteralPath (Join-Path $full 'PACKAGE-MANIFEST.json') -PathType Leaf)) {
            return $full
        }
    }
    return $null
}

function Resolve-IntelExtractor([string]$pkgRoot) {
    foreach ($d in @($pkgRoot, (Join-Path $pkgRoot 'tools'), $here, (Split-Path -Parent $here), (Join-Path (Split-Path -Parent $here) 'tools'))) {
        if (-not $d) { continue }
        $cand = Join-Path $d 'intel_nr_extract.exe'
        if (Test-Path -LiteralPath $cand -PathType Leaf) { return $cand }
    }
    return $null
}

function Get-IntelDataBase {
    if ($env:INTEL_NR_CACHE_ROOT -and $env:INTEL_NR_CACHE_ROOT.Trim()) {
        return $env:INTEL_NR_CACHE_ROOT.Trim()
    }
    return (Join-Path $env:LOCALAPPDATA 'IntelNR')
}

function Get-ColdFileCount([string]$dir) {
    if (-not $dir -or -not (Test-Path -LiteralPath $dir -PathType Container)) { return 0 }
    return @(Get-ChildItem -LiteralPath $dir -Filter '*.bin' -File -ErrorAction SilentlyContinue).Count
}

function Test-ValidSourceDll([string]$path, [string]$model) {
    if (-not $path -or -not (Test-Path -LiteralPath $path -PathType Leaf)) { return $false }
    try {
        $h = Get-FileSha256Lower $path
        if ($h -eq $script:SupportedDll3109) { return $true }
        if ($model -eq 'full' -and ($h -in $script:SupportedDll3108)) { return $true }
    } catch { }
    return $false
}

function Resolve-IntelModelSource([string]$model, [string]$pkgRoot, [string]$gameDir, [string]$cacheRoot, [string]$explicitDll, [string]$sourceDllCache) {
    $expected = $script:ExpectedColdCounts[$model]
    if ($pkgRoot) {
        $pkgCold = Join-Path $pkgRoot "payload\nr-intel\$model\assets\cold"
        if ((Get-ColdFileCount $pkgCold) -ge $expected) {
            return @{ state = 'ready'; source = 'package'; path = $pkgCold }
        }
    }
    $cacheCold = Join-Path $cacheRoot "$model\assets\cold"
    if ((Get-ColdFileCount $cacheCold) -ge $expected) {
        return @{ state = 'ready'; source = 'cache'; path = $cacheCold }
    }
    if ($gameDir) {
        $gameCold = Join-Path $gameDir "nr-intel\$model\assets\cold"
        if ((Get-ColdFileCount $gameCold) -ge $expected) {
            return @{ state = 'ready'; source = 'game'; path = $gameCold }
        }
    }
    $extractor = Resolve-IntelExtractor $pkgRoot
    foreach ($dllCand in @($explicitDll, $sourceDllCache, $(if ($pkgRoot) { Join-Path $pkgRoot 'nvngx_dlssnr.dll' }), $(if ($gameDir) { Join-Path $gameDir 'nvngx_dlssnr.dll' }))) {
        if ($dllCand -and (Test-ValidSourceDll $dllCand $model)) {
            if ($extractor) {
                return @{ state = 'preparable'; source = 'dll'; path = $dllCand; extractor = $extractor }
            }
        }
    }
    return @{ state = 'missing'; source = 'none'; path = '' }
}

function Get-IntelEnvironmentStatus([string]$pkgRoot, [string]$gameDir, [string]$explicitDll) {
    $zeOk = Test-Path -LiteralPath (Join-Path $env:WINDIR 'System32\ze_loader.dll') -PathType Leaf
    $vc = Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\VisualStudio\14.0\VC\Runtimes\x64' -ErrorAction SilentlyContinue
    $vcOk = $false
    if ($vc -and $vc.Installed -eq 1) {
        try { $vcOk = ([version]$vc.Version.TrimStart('v') -ge [version]'14.44.35207') } catch { }
    }
    $gpuName = ''
    try {
        $gpus = @(Get-CimInstance Win32_VideoController -ErrorAction SilentlyContinue | Select-Object -ExpandProperty Name)
        $intelGpu = $gpus | Where-Object { $_ -match 'Intel' } | Select-Object -First 1
        $gpuName = if ($intelGpu) { [string]$intelGpu } elseif ($gpus.Count -gt 0) { [string]$gpus[0] } else { '' }
    } catch { }

    $dataBase = Get-IntelDataBase
    $cacheRoot = Join-Path $dataBase 'Models'
    $sourceDllCache = Join-Path $dataBase 'Sources\nvngx_dlssnr.dll'
    $fullRes = Resolve-IntelModelSource 'full' $pkgRoot $gameDir $cacheRoot $explicitDll $sourceDllCache
    $smallRes = Resolve-IntelModelSource 'small' $pkgRoot $gameDir $cacheRoot $explicitDll $sourceDllCache

    $instVer = ''
    $instProxy = ''
    if ($gameDir) {
        $rec = Join-Path $gameDir 'intel-nr-install.json'
        if (Test-Path -LiteralPath $rec -PathType Leaf) {
            try {
                $j = Get-Content -LiteralPath $rec -Raw -Encoding UTF8 | ConvertFrom-Json
                $instVer = [string]$j.version
                $instProxy = [string]$j.proxy
            } catch { }
        }
    }
    $pkgVer = ''
    if ($pkgRoot) {
        try { $pkgVer = [string](Get-Content -LiteralPath (Join-Path $pkgRoot 'PACKAGE-MANIFEST.json') -Raw -Encoding UTF8 | ConvertFrom-Json).version } catch { }
    }
    return @{
        runtimeReady = [bool]($zeOk -and $pkgRoot)
        zeLoaderReady = [bool]$zeOk
        vcReady = [bool]$vcOk
        gpuName = $gpuName
        fullState = $fullRes.state
        fullSource = $fullRes.source
        smallState = $smallRes.state
        smallSource = $smallRes.source
        extractorReady = [bool](Resolve-IntelExtractor $pkgRoot)
        modelCacheDir = $cacheRoot
        sourceDllReady = [bool](Test-Path -LiteralPath $sourceDllCache -PathType Leaf)
        installedVersion = $instVer
        installedProxy = $instProxy
        packageVersion = $pkgVer
        fullResolved = $fullRes
        smallResolved = $smallRes
    }
}

$req = Get-Content -LiteralPath $RequestJson -Raw -Encoding UTF8 | ConvertFrom-Json
if ([int]$req.schema -ne 1) { throw "Unsupported schema $($req.schema)" }
$script:rid = [string]$req.requestId
$script:gameDir = ''
$script:resolved = $null
$script:candidates = @()
$script:conflicts = @()
$script:needed = @()
$script:notes = @()
$script:fingerprint = $null
$script:partial = $false
$script:recommend = $null
$script:compatibility = $null
$script:intel = $null
$script:reportPath = ''

$script:packageRoot = Find-PackageRoot ([string]$req.packageRoot)
$pkg = $script:packageRoot

$action = [string]$req.action
if ($action -eq 'scan') {
    Write-Event 'scan' 'Scanning game libraries...'
    $scanScript = Join-Path $here 'library-scan.ps1'
    if (-not (Test-Path -LiteralPath $scanScript -PathType Leaf)) { Fail-Result 'failed' 'library-scan.ps1 missing' 1 }
    . $scanScript
    $games = @(Get-OptScalerGameLibrary)
    $obj = New-Result 'success' $null
    $obj.games = $games
    Write-Result $obj
    Write-Event 'done' "Scan complete ($($games.Count) games)"
    exit 0
}

if ($action -eq 'extractModel') {
    $src = if ($req.explicitDecisions -and $req.explicitDecisions.modelSourceDll) { [string]$req.explicitDecisions.modelSourceDll } else { '' }
    if (-not $src -or -not (Test-Path -LiteralPath $src -PathType Leaf)) { Fail-Result 'failed' 'Selected model DLL not found.' 1 }
    Write-Event 'prepare-model' "Checking SHA-256 of $([IO.Path]::GetFileName($src))..."
    $sha = Get-FileSha256Lower $src
    if ($sha -ne $script:SupportedDll3109 -and ($sha -notin $script:SupportedDll3108)) {
        Fail-Result 'failed' "Unsupported nvngx_dlssnr.dll SHA-256 ($sha). Need 310.9.16.0 or 310.8.0.0." 1
    }
    $dataBase = Get-IntelDataBase
    $sourceDir = Join-Path $dataBase 'Sources'
    New-Item -ItemType Directory -Force -Path $sourceDir | Out-Null
    $cachedDll = Join-Path $sourceDir 'nvngx_dlssnr.dll'
    Copy-Item -LiteralPath $src -Destination $cachedDll -Force
    Write-Event 'prepare-model' "Cached validated source DLL (sha256 $($sha.Substring(0,8))...)"

    $extractor = Resolve-IntelExtractor $pkg
    if (-not $extractor) {
        Fail-Result 'failed' 'intel_nr_extract.exe not found in tools\.' 1
    }
    $cacheRoot = Join-Path $dataBase 'Models'
    New-Item -ItemType Directory -Force -Path $cacheRoot | Out-Null
    $profile = if ($sha -eq $script:SupportedDll3109) { 'both' } else { 'full' }
    Write-Event 'prepare-model' "Extracting $profile B580 weights offline..."
    & $extractor --dll $cachedDll --out $cacheRoot --profile $profile
    if ($LASTEXITCODE -ne 0) { Fail-Result 'failed' "intel_nr_extract.exe exited with $LASTEXITCODE" 1 }
    $checkModels = if ($profile -eq 'both') { @('full','small') } else { @('full') }
    foreach ($cm in $checkModels) {
        $cnt = Get-ColdFileCount (Join-Path $cacheRoot "$cm\assets\cold")
        if ($cnt -ne $script:ExpectedColdCounts[$cm]) {
            Fail-Result 'failed' "Extracted count mismatch for $cm ($cnt vs $($script:ExpectedColdCounts[$cm]))" 1
        }
    }
    Write-Event 'done' "Offline model extraction verified ($profile)."
    Write-Result (New-Result 'success' $null)
    exit 0
}

$exe = [string]$req.gameExe
if (-not $exe -or -not [IO.Path]::IsPathRooted($exe)) { Fail-Result 'failed' 'gameExe must be an absolute path' 1 }
if (-not (Test-Path -LiteralPath $exe -PathType Leaf)) {
    $pdir = [IO.Path]::GetDirectoryName($exe)
    if (-not $pdir -or -not (Test-Path -LiteralPath $pdir -PathType Container)) { Fail-Result 'failed' 'gameExe not found' 1 }
}

$probe = Get-ProxyRecommendation $exe
$script:gameDir = [string]$probe.gameDir
$script:candidates = @($probe.candidates)
$script:conflicts = @($probe.conflicts)
$script:fingerprint = $probe.fingerprint
$script:partial = [bool]$probe.partial
$script:recommend = $probe.recommend

$choice = [string]$req.proxyChoice
if (-not $choice -or $choice -eq 'auto') {
    $script:resolved = if ($probe.recommend) { [string]$probe.recommend } else { 'dxgi.dll' }
} elseif ($CandidateNames -contains $choice) {
    $script:resolved = $choice
} else {
    Fail-Result 'failed' "Invalid proxyChoice: $choice" 1
}

$explicitDll = if ($req.explicitDecisions -and $req.explicitDecisions.modelSourceDll) { [string]$req.explicitDecisions.modelSourceDll } else { '' }
$intelStatus = Get-IntelEnvironmentStatus $pkg $script:gameDir $explicitDll
$script:intel = @{
    runtimeReady = $intelStatus.runtimeReady
    zeLoaderReady = $intelStatus.zeLoaderReady
    vcReady = $intelStatus.vcReady
    gpuName = $intelStatus.gpuName
    fullState = $intelStatus.fullState
    fullSource = $intelStatus.fullSource
    smallState = $intelStatus.smallState
    smallSource = $intelStatus.smallSource
    extractorReady = $intelStatus.extractorReady
    modelCacheDir = $intelStatus.modelCacheDir
    sourceDllReady = $intelStatus.sourceDllReady
    installedVersion = $intelStatus.installedVersion
    installedProxy = $intelStatus.installedProxy
    packageVersion = $intelStatus.packageVersion
}

$compatScript = Join-Path $here 'xess-compat.ps1'
if (Test-Path -LiteralPath $compatScript -PathType Leaf) {
    . $compatScript
    try { $script:compatibility = Get-XessCompatibility $script:gameDir $pkg }
    catch { $script:compatibility = @{ error = $_.Exception.Message; groups = @(); active = $false } }
}

if ($action -eq 'inspect') {
    Write-Result (New-Result 'success' $null)
    exit 0
}

if ($action -eq 'collectLogs') {
    Write-Event 'done' 'Collecting diagnostic logs...'
    $logRoot = Join-Path (Get-IntelDataBase) 'InstallerLogs'
    New-Item -ItemType Directory -Force -Path $logRoot | Out-Null
    $report = Join-Path $logRoot ('report-' + (Get-Date -Format 'yyyyMMdd-HHmmss'))
    New-Item -ItemType Directory -Force -Path $report | Out-Null
    foreach ($rel in @('OptiScaler.log','OptiScaler.1.log','OptiScaler.ini','intel-nr-install.json','nr-intel/status.json','nr-intel/nr_stall.log','nr-intel/nr_frame.log')) {
        $src = Join-Path $script:gameDir $rel
        if (Test-Path -LiteralPath $src -PathType Leaf) {
            Copy-Item -LiteralPath $src -Destination (Join-Path $report ($rel.Replace('/', '_'))) -Force
        }
    }
    try { Get-CimInstance Win32_VideoController | Select-Object Name,DriverVersion,AdapterRAM | ConvertTo-Json | Set-Content (Join-Path $report 'gpu.json') } catch { }
    $zip = $report + '.zip'
    Compress-Archive -Path "$report\*" -DestinationPath $zip -Force
    $script:reportPath = $zip
    Write-Result (New-Result 'success' $null)
    exit 0
}

if ($action -in @('repairXess','restoreXess','keepXess')) {
    if (-not (Test-Path -LiteralPath $compatScript -PathType Leaf)) { Fail-Result 'failed' 'xess-compat.ps1 missing' 1 }
    if ($action -eq 'repairXess') {
        Repair-XessCompatibility $script:gameDir $pkg @($req.explicitDecisions.xessGroups) ([string]$req.compatibilityFingerprint)
    } elseif ($action -eq 'restoreXess') {
        Restore-XessCompatibility $script:gameDir ([string]$script:compatibility.transaction)
    } else {
        Complete-XessCompatibility $script:gameDir ([string]$script:compatibility.transaction)
    }
    $script:compatibility = Get-XessCompatibility $script:gameDir $pkg
    Write-Result (New-Result 'success' $null)
    exit 0
}

$exeName = [IO.Path]::GetFileNameWithoutExtension($exe)
if (Get-Process $exeName -ErrorAction SilentlyContinue) {
    Fail-Result 'failed' "Please close $exeName.exe before installing or uninstalling." 1
}

function Invoke-SafeUninstall([string]$gameDir) {
    $recPath = Join-Path $gameDir 'intel-nr-install.json'
    if (-not (Test-Path -LiteralPath $recPath -PathType Leaf)) { return }
    Write-Event 'backup' 'Removing previous Intel NR installation and restoring backups...'
    $receipt = Get-Content -LiteralPath $recPath -Raw -Encoding UTF8 | ConvertFrom-Json
    foreach ($f in $receipt.files) {
        $rel = [string]$f.path
        $p = [IO.Path]::GetFullPath((Join-Path $gameDir $rel))
        if (-not $p.StartsWith($gameDir.TrimEnd('\') + '\', [StringComparison]::OrdinalIgnoreCase)) { continue }
        if ((Test-Path -LiteralPath $p -PathType Leaf) -and $f.PSObject.Properties['sha256'] -and
            ((Get-FileHash -LiteralPath $p -Algorithm SHA256).Hash -ine [string]$f.sha256)) {
            continue # Preserve user-modified file (e.g. OptiScaler.ini)
        }
        if (Test-Path -LiteralPath $p -PathType Leaf) { Remove-Item -LiteralPath $p -Force }
        if ($f.existed -and $receipt.backup) {
            $bakFile = Join-Path $receipt.backup $rel
            if (Test-Path -LiteralPath $bakFile -PathType Leaf) {
                New-Item -ItemType Directory -Force -Path (Split-Path -Parent $p) | Out-Null
                Copy-Item -LiteralPath $bakFile -Destination $p -Force
            }
        }
    }
    Remove-Item -LiteralPath $recPath -Force -ErrorAction SilentlyContinue
}

if ($action -eq 'uninstall') {
    Invoke-SafeUninstall $script:gameDir
    Write-Event 'done' 'Uninstalled Intel NR cleanly.'
    Write-Result (New-Result 'success' $null)
    exit 0
}

if ($action -in @('install','update')) {
    if (-not $pkg) { Fail-Result 'failed' 'Intel NR package root not found. Configure it in Settings.' 1 }
    if ($probe.blockInstall) { Fail-Result 'failed' $probe.hint 1 }
    if (-not $intelStatus.zeLoaderReady) { Fail-Result 'failed' 'ze_loader.dll missing. Install Intel Arc graphics driver.' 1 }

    $proxyTarget = Join-Path $script:gameDir $script:resolved
    if (Test-Path -LiteralPath $proxyTarget -PathType Leaf) {
        $isOpti = $false
        try {
            $vi = (Get-Item -LiteralPath $proxyTarget).VersionInfo
            $isOpti = ($vi.ProductName -eq 'OptiScaler' -or $vi.FileDescription -eq 'OptiScaler')
        } catch { }
        $existingRec = Test-Path -LiteralPath (Join-Path $script:gameDir 'intel-nr-install.json') -PathType Leaf
        $foreignDec = $null
        if ($req.explicitDecisions -and $req.explicitDecisions.foreignProxy) {
            try { $foreignDec = $req.explicitDecisions.foreignProxy.($script:resolved) } catch { }
        }
        if (-not $isOpti -and -not $existingRec -and $foreignDec -ne 'backup') {
            $script:needed += @{
                id = 'foreignProxy'
                file = $script:resolved
                prompt = "Game folder already contains a third-party $($script:resolved). Backup and replace it?"
                options = @('backup','cancel')
            }
            Fail-Result 'needsInput' "Foreign proxy conflict on $($script:resolved)" 2
        }
    }

    $wantModels = if ($req.explicitDecisions -and $req.explicitDecisions.intelModels) { [string]$req.explicitDecisions.intelModels } else { 'both' }
    $selectedModels = switch ($wantModels) {
        'full' { @('full') }
        'small' { @('small') }
        default { @('full','small') }
    }
    foreach ($m in $selectedModels) {
        $resInfo = if ($m -eq 'full') { $intelStatus.fullResolved } else { $intelStatus.smallResolved }
        if ($resInfo.state -eq 'missing') {
            Fail-Result 'failed' "Missing weights for model '$m'. Import nvngx_dlssnr.dll or use full package." 1
        }
    }

    # Stash any game-resident cold assets before uninstalling old managed install, in case weights come from 'game'.
    $stashDir = $null
    $needGameStash = $false
    foreach ($m in $selectedModels) {
        $resInfo = if ($m -eq 'full') { $intelStatus.fullResolved } else { $intelStatus.smallResolved }
        if ($resInfo.source -eq 'game') { $needGameStash = $true }
    }
    if ($needGameStash) {
        $stashDir = Join-Path $env:TEMP ('IntelNR-stash-' + [Guid]::NewGuid().ToString('N'))
        foreach ($m in $selectedModels) {
            $gCold = Join-Path $script:gameDir "nr-intel\$m\assets\cold"
            if (Test-Path -LiteralPath $gCold -PathType Container) {
                $dstCold = Join-Path $stashDir $m
                New-Item -ItemType Directory -Force -Path $dstCold | Out-Null
                Copy-Item -Path "$gCold\*.bin" -Destination $dstCold -Force
            }
        }
    }

    try {
        Invoke-SafeUninstall $script:gameDir

        $manifest = Get-Content -LiteralPath (Join-Path $pkg 'PACKAGE-MANIFEST.json') -Raw -Encoding UTF8 | ConvertFrom-Json
        $payloadDir = Join-Path $pkg 'payload'
        $backupDir = Join-Path $script:gameDir ('intel-nr-backups\' + (Get-Date -Format 'yyyyMMdd-HHmmss'))
        New-Item -ItemType Directory -Force -Path $backupDir | Out-Null
        $actions = New-Object 'System.Collections.Generic.List[object]'
        $keepIni = (-not $req.explicitDecisions) -or ($req.explicitDecisions.existingIni -ne 'overwrite')
        $installOptiPatcher = $req.explicitDecisions -and ($req.explicitDecisions.optiPatcher -eq 'install')

        Write-Event 'install' "Deploying payload using $($script:resolved)..."
        foreach ($f in $manifest.files) {
            $srcRel = [string]$f.path
            # Skip non-selected model folders & cold assets (cold assets installed cleanly per resolved source below)
            if ($srcRel -match '^nr-intel/(full|small)/') {
                $m = $Matches[1]
                if ($m -notin $selectedModels) { continue }
                if ($srcRel -match '^nr-intel/(full|small)/assets/cold/') { continue }
            }
            $dstRel = if ($srcRel -eq 'OptiScaler.dll') { $script:resolved } else { $srcRel }
            $dstPath = Join-Path $script:gameDir $dstRel
            if ($dstRel -eq 'OptiScaler.ini' -and $keepIni -and (Test-Path -LiteralPath $dstPath -PathType Leaf)) {
                $oldIni = [IO.File]::ReadAllText($dstPath)
                $ini = [regex]::Replace($oldIni, '(?ims)(^\[DlssNr\][^\r\n]*\r?\n)(.*?)(?=^\[|\z)', [Text.RegularExpressions.MatchEvaluator]{ param($m2)
                    $body = $m2.Groups[2].Value
                    if ($body -match '(?im)^\s*NrBackend\s*=') { $body = [regex]::Replace($body, '(?im)^\s*NrBackend\s*=[^\r\n]*', 'NrBackend=intel') }
                    else { $body = "NrBackend=intel`r`n" + $body }
                    return $m2.Groups[1].Value + $body
                })
                if ($installOptiPatcher) {
                    $ini = [regex]::Replace($ini, '(?im)^\s*LoadAsiPlugins\s*=[^\r\n]*', 'LoadAsiPlugins=true')
                }
                if ($ini -ne $oldIni) {
                    $bak = Join-Path $backupDir $dstRel
                    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $bak) | Out-Null
                    Copy-Item -LiteralPath $dstPath -Destination $bak -Force
                    $actions.Add([pscustomobject]@{ path = $dstRel; existed = $true })
                    [IO.File]::WriteAllText($dstPath, $ini, (New-Object Text.UTF8Encoding($false)))
                }
                continue
            }

            $srcPath = Join-Path $payloadDir $srcRel
            if (-not (Test-Path -LiteralPath $srcPath -PathType Leaf)) { continue }
            $existed = Test-Path -LiteralPath $dstPath -PathType Leaf
            if ($existed) {
                $bak = Join-Path $backupDir $dstRel
                New-Item -ItemType Directory -Force -Path (Split-Path -Parent $bak) | Out-Null
                Copy-Item -LiteralPath $dstPath -Destination $bak -Force
            }
            $actions.Add([pscustomobject]@{ path = $dstRel; existed = $existed })
            New-Item -ItemType Directory -Force -Path (Split-Path -Parent $dstPath) | Out-Null
            Copy-Item -LiteralPath $srcPath -Destination $dstPath -Force
            if ($srcRel -eq 'OptiScaler.ini' -and $installOptiPatcher) {
                $ini = [IO.File]::ReadAllText($dstPath)
                if ($ini -match '(?im)^\s*LoadAsiPlugins\s*=') { $ini = [regex]::Replace($ini, '(?im)^\s*LoadAsiPlugins\s*=[^\r\n]*', 'LoadAsiPlugins=true') }
                else { $ini = $ini.Replace('[Plugins]', "[Plugins]`r`nLoadAsiPlugins=true") }
                [IO.File]::WriteAllText($dstPath, $ini, (New-Object Text.UTF8Encoding($false)))
            }
        }

        foreach ($m in $selectedModels) {
            Write-Event 'prepare-model' "Staging $m weights..."
            $resInfo = if ($m -eq 'full') { $intelStatus.fullResolved } else { $intelStatus.smallResolved }
            $weightSrc = $resInfo.path
            if ($resInfo.source -eq 'game' -and $stashDir) { $weightSrc = Join-Path $stashDir $m }
            elseif ($resInfo.state -eq 'preparable') {
                $cacheRoot = Join-Path (Get-IntelDataBase) 'Models'
                New-Item -ItemType Directory -Force -Path $cacheRoot | Out-Null
                & $resInfo.extractor --dll $resInfo.path --out $cacheRoot --profile $m
                if ($LASTEXITCODE -ne 0) { throw "Offline extraction failed for $m ($LASTEXITCODE)" }
                $weightSrc = Join-Path $cacheRoot "$m\assets\cold"
            }
            $dstColdDir = Join-Path $script:gameDir "nr-intel\$m\assets\cold"
            New-Item -ItemType Directory -Force -Path $dstColdDir | Out-Null
            foreach ($wf in (Get-ChildItem -LiteralPath $weightSrc -Filter '*.bin' -File)) {
                $rel = "nr-intel/$m/assets/cold/$($wf.Name)"
                $dstW = Join-Path $dstColdDir $wf.Name
                $actions.Add([pscustomobject]@{ path = $rel; existed = $false })
                Copy-Item -LiteralPath $wf.FullName -Destination $dstW -Force
            }
        }

        if ($installOptiPatcher) {
            $asiSrc = @((Join-Path $pkg 'assets\plugins\OptiPatcher.asi'), (Join-Path (Split-Path -Parent $here) 'assets\plugins\OptiPatcher.asi')) |
                Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } | Select-Object -First 1
            if ($asiSrc) {
                $asiRel = 'plugins/OptiPatcher.asi'
                $asiDst = Join-Path $script:gameDir $asiRel
                $ex = Test-Path -LiteralPath $asiDst -PathType Leaf
                if ($ex) {
                    $bak = Join-Path $backupDir $asiRel
                    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $bak) | Out-Null
                    Copy-Item -LiteralPath $asiDst -Destination $bak -Force
                }
                $actions.Add([pscustomobject]@{ path = $asiRel; existed = $ex })
                New-Item -ItemType Directory -Force -Path (Split-Path -Parent $asiDst) | Out-Null
                Copy-Item -LiteralPath $asiSrc -Destination $asiDst -Force
                Write-Event 'install' 'Installed plugins/OptiPatcher.asi and enabled LoadAsiPlugins=true'
            }
        }

        Write-Event 'verify' 'Writing install receipt and verifying hashes...'
        foreach ($act in $actions) {
            $tp = Join-Path $script:gameDir $act.path
            $act | Add-Member -NotePropertyName sha256 -NotePropertyValue (Get-FileSha256Lower $tp).ToUpperInvariant() -Force
        }
        $receipt = [ordered]@{
            version = [string]$manifest.version
            game = $exeName
            profile = $exeName
            attach_mode = 'Enhanced'
            proxy = $script:resolved
            backup = $backupDir
            models = $wantModels
            optiPatcher = [bool]$installOptiPatcher
            files = @($actions.ToArray())
            host_sha256 = (Get-FileSha256Lower (Join-Path $script:gameDir $script:resolved)).ToUpperInvariant()
        }
        $recPath = Join-Path $script:gameDir 'intel-nr-install.json'
        [IO.File]::WriteAllText($recPath, ($receipt | ConvertTo-Json -Depth 6), (New-Object Text.UTF8Encoding($false)))
    } finally {
        if ($stashDir -and (Test-Path -LiteralPath $stashDir)) { Remove-Item -LiteralPath $stashDir -Recurse -Force -ErrorAction SilentlyContinue }
    }

    Write-Event 'done' 'Intel NR installed successfully.'
    Write-Result (New-Result 'success' $null)
    exit 0
}
Fail-Result 'failed' "Unknown action: $action" 1
